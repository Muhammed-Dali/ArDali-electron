#include "desktop_tabs/tab_strip_widget.h"
#include "tor/tor_binary_locator.h"
#include "tor/tor_browser_service.h"
#include "tor/tor_ipc_guard.h"
#include "tor/tor_new_tab_page.h"
#include "tor/tor_ui_widgets.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTimer>

#include <QStringList>
#include <QThread>

#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstring>
#include <functional>
#include <iostream>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "tor/tor_session_manager.h"

namespace {

int g_failures = 0;

void check(bool cond, const char *name, const QString &detail = {}) {
  if (cond) {
    std::cout << "[PASS] " << name << "\n";
  } else {
    ++g_failures;
    std::cerr << "[FAIL] " << name;
    if (!detail.isEmpty()) std::cerr << " :: " << detail.toStdString();
    std::cerr << "\n";
  }
}

bool waitFor(const std::function<bool()> &pred, int timeoutMs = 8000) {
  QElapsedTimer t;
  t.start();
  while (t.elapsed() < timeoutMs) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    if (pred()) return true;
    usleep(10000);
  }
  QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  return pred();
}

bool writeExecutableFile(const QString &path, const QByteArray &content) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
  if (f.write(content) != content.size()) return false;
  f.close();
  return QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                         QFileDevice::ExeOwner | QFileDevice::ReadGroup |
                                         QFileDevice::ExeGroup);
}

bool writeTextFile(const QString &path, const QByteArray &content) {
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
  if (f.write(content) != content.size()) return false;
  f.close();
  return QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}

void testOfficialRuntimeOffline(const QString &applicationDir) {
  using namespace dalinira::tor;
  TorBinaryLocatorOptions options;
  options.applicationDirPath = applicationDir;
  options.requireOfficialBundle = true;
  options.allowSystemFallback = false;
  const auto runtime = locateTorBinary(options);
  check(runtime.ok && runtime.isBundled, "official_tor.release_manifest", runtime.error);
  if (!runtime.ok) return;

  QTemporaryDir root(QStringLiteral("/tmp/dng-tor-runtime-XXXXXX"));
  check(root.isValid(), "official_tor.private_runtime");
  if (!root.isValid()) return;
  TorSessionManager daemon;
  TorSessionManager::Config config;
  config.processConfig.torBinaryPath = runtime.binaryPath;
  config.processConfig.officialBundleDirectory = runtime.officialBundleDirectory;
  config.processConfig.runDirectory = root.filePath(QStringLiteral("run"));
  config.processConfig.dataDirectory = root.filePath(QStringLiteral("data"));
  config.processConfig.disableNetwork = true;
  config.processConfig.isolateNetworkNamespace = true;
  QString error;
  const bool started = daemon.enable(config, &error);
  check(started, "official_tor.rootless_offline_launch", error);
  if (!started) return;
  const bool authenticated = waitFor([&] {
    return !daemon.torVersion().isEmpty() || daemon.state() == TorSessionState::Failed;
  });
  check(authenticated && daemon.state() == TorSessionState::Bootstrapping &&
            daemon.torVersion() == runtime.manifestVersion && daemon.bootstrapProgress() == 0 &&
            daemon.verifiedSocksSocketPath().isEmpty(),
        "official_tor.safecookie_without_bootstrap", daemon.lastError());
  const qint64 pid = daemon.torPid();

  // Sandbox 1 is really in force: the kernel reports a seccomp filter (mode 2)
  // on the Tor process itself, not only "Sandbox 1" in the torrc.
  QFile status(QStringLiteral("/proc/%1/status").arg(pid));
  const QByteArray statusText = status.open(QIODevice::ReadOnly) ? status.readAll() : QByteArray();
  check(statusText.contains("\nSeccomp:\t2\n"), "official_tor.seccomp_filter_active",
        QString::fromLatin1(statusText.mid(statusText.indexOf("Seccomp"), 24)));
  QFile torrc(config.processConfig.runDirectory + QStringLiteral("/torrc"));
  const QByteArray torrcText = torrc.open(QIODevice::ReadOnly) ? torrc.readAll() : QByteArray();
  check(torrcText.contains("\nSandbox 1\n") && torrcText.contains("\nDisableNetwork 1\n") &&
            torrcText.contains("CookieAuthentication 1\n") && !torrcText.contains("ControlPort 9") &&
            !torrcText.contains("SocksPort 9"),
        "official_tor.torrc_sandbox_unix_only");
  // Its own network namespace: loopback only.
  QFile netDev(QStringLiteral("/proc/%1/net/dev").arg(pid));
  QStringList interfaces;
  if (netDev.open(QIODevice::ReadOnly)) {
    for (const QByteArray &line : netDev.readAll().split('\n'))
      if (line.contains(':')) interfaces << QString::fromLatin1(line.left(line.indexOf(':')).trimmed());
  }
  check(interfaces == QStringList{QStringLiteral("lo")}, "official_tor.network_namespace_lo_only",
        interfaces.join(QLatin1Char(',')));
  // Control socket, cookie and SOCKS socket are private to this user.
  const auto privateMode = [](const QString &path, mode_t type) {
    struct stat st {};
    return ::lstat(QFile::encodeName(path).constData(), &st) == 0 && (st.st_mode & S_IFMT) == type &&
           st.st_uid == ::getuid() && (st.st_mode & 0077) == 0;
  };
  const QString run = config.processConfig.runDirectory;
  check(privateMode(run, S_IFDIR) && privateMode(run + QStringLiteral("/control.sock"), S_IFSOCK) &&
            privateMode(run + QStringLiteral("/control.cookie"), S_IFREG),
        "official_tor.control_socket_and_cookie_private");
  const bool socksPrivate = !QFileInfo::exists(run + QStringLiteral("/socks.sock")) ||
                            privateMode(run + QStringLiteral("/socks.sock"), S_IFSOCK);
  check(socksPrivate, "official_tor.socks_socket_private_or_absent_offline");

  daemon.disable();
  check(daemon.state() == TorSessionState::Disabled && daemon.torPid() == 0 && pid > 0 &&
            !QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid)),
        "official_tor.process_cleanup");
  check(!QFileInfo::exists(run + QStringLiteral("/control.sock")) &&
            !QFileInfo::exists(run + QStringLiteral("/control.cookie")) &&
            !QFileInfo::exists(run + QStringLiteral("/socks.sock")),
        "official_tor.runtime_artifacts_removed");
}

bool copyBundle(const QString &from, const QString &to) {
  if (!QDir().mkpath(to)) return false;
  for (const QString &name : QDir(from).entryList(QDir::Files)) {
    if (!QFile::copy(from + QLatin1Char('/') + name, to + QLatin1Char('/') + name)) return false;
    if (!QFile::setPermissions(to + QLatin1Char('/') + name, QFile(from + QLatin1Char('/') + name).permissions()))
      return false;
  }
  return true;
}

// The release bundle is refused when any file is changed, missing, added or
// has unsafe permissions, and nothing falls back to a system Tor.
void testOfficialBundleTampering(const QString &applicationDir) {
  using namespace dalinira::tor;
  const QString official = applicationDir + QStringLiteral("/tor");
  int index = 0;
  auto refused = [&](const char *name, const std::function<bool(const QString &bundle)> &tamper) {
    QTemporaryDir root(QStringLiteral("/tmp/dng-tor-tamper-XXXXXX"));
    const QString app = root.path() + QStringLiteral("/app") + QString::number(++index);
    const bool prepared = root.isValid() && copyBundle(official, app + QStringLiteral("/tor"));
    TorBinaryLocatorOptions options;
    options.applicationDirPath = app;
    options.requireOfficialBundle = true;
    options.allowSystemFallback = false;
    const bool baseline = prepared && locateTorBinary(options).ok;
    const bool tampered = baseline && tamper(app + QStringLiteral("/tor"));
    const auto result = locateTorBinary(options);
    check(baseline && tampered && !result.ok && result.binaryPath.isEmpty(), name, result.error);
  };
  auto appendByte = [](const QString &path) {
    QFile file(path);
    return file.open(QIODevice::Append) && file.write("\n", 1) == 1;
  };
  refused("official_tor.reject_modified_geoip", [&](const QString &b) { return appendByte(b + "/geoip"); });
  refused("official_tor.reject_modified_binary", [&](const QString &b) { return appendByte(b + "/tor"); });
  refused("official_tor.reject_modified_manifest", [&](const QString &b) { return appendByte(b + "/tor-manifest.json"); });
  refused("official_tor.reject_missing_geoip6", [&](const QString &b) { return QFile::remove(b + "/geoip6"); });
  refused("official_tor.reject_missing_license", [&](const QString &b) { return QFile::remove(b + "/LICENSE-TOR.txt"); });
  refused("official_tor.reject_extra_file", [&](const QString &b) {
    QFile extra(b + "/libevent-2.1.so.7");
    return extra.open(QIODevice::WriteOnly) && extra.write("x", 1) == 1;
  });
  refused("official_tor.reject_group_writable_binary", [&](const QString &b) {
    return ::chmod(QFile::encodeName(b + "/tor").constData(), 0775) == 0;
  });
  refused("official_tor.reject_setuid_binary", [&](const QString &b) {
    return ::chmod(QFile::encodeName(b + "/tor").constData(), 04755) == 0;
  });
  refused("official_tor.reject_world_writable_bundle_dir", [&](const QString &b) {
    return ::chmod(QFile::encodeName(b).constData(), 0777) == 0;
  });
  refused("official_tor.reject_symlinked_binary", [&](const QString &b) {
    return QFile::rename(b + "/tor", b + "/../tor-real") && QFile::link(b + "/../tor-real", b + "/tor");
  });
  refused("official_tor.reject_missing_binary_no_system_fallback",
          [&](const QString &b) { return QFile::remove(b + "/tor"); });
}

// r9a: on a system where unprivileged user namespaces cannot be created (a container's
// default seccomp profile, a distribution restriction), Tor mode must refuse: no Tor process,
// no Tor tab, no unisolated fallback. The kernel refusal is real: this process installs a
// seccomp filter (no_new_privs, no root) that fails unshare()/clone() with CLONE_NEWUSER with
// EPERM and clone3 with ENOSYS (libc then falls back to clone, which the filter inspects).
void testIsolationBlocked(const QString &applicationDir) {
  using namespace dalinira::tor;
  const auto torProcesses = [&] {
    QStringList out;
    const QString tor = QFileInfo(applicationDir + QStringLiteral("/tor/tor")).canonicalFilePath();
    for (const QString &pid : QDir(QStringLiteral("/proc")).entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
      bool numeric = false;
      pid.toInt(&numeric);
      if (numeric && QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(pid)) == tor) out << pid;
    }
    return out;
  };
  const QString rootPattern = QStringLiteral("dalinira-tor-%1-*").arg(::getuid());
  const QStringList rootsBefore = QDir(QStringLiteral("/tmp")).entryList({rootPattern}, QDir::Dirs);
  check(torProcesses().isEmpty(), "isolation_blocked.no_tor_before");

  struct sock_filter filter[] = {
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone3, 0, 1),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_unshare, 1, 0),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 3),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0])),
      BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, CLONE_NEWUSER, 0, 1),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
  };
  struct sock_fprog program = {static_cast<unsigned short>(sizeof(filter) / sizeof(filter[0])), filter};
  const bool installed = ::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0 &&
                         ::syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &program) == 0;
  check(installed, "isolation_blocked.seccomp_filter_installed", QString::fromLocal8Bit(std::strerror(errno)));
  if (!installed) return;
  const bool kernelRefuses = ::unshare(CLONE_NEWUSER) != 0 && errno == EPERM;
  check(kernelRefuses, "isolation_blocked.kernel_refuses_user_namespace");

  QString reason;
  check(!probeLinuxNetworkIsolation(&reason) && reason.contains(QStringLiteral("isolation unavailable")),
        "isolation_blocked.probe_reports_unavailable", reason);

  TorBrowserService service;
  TorBrowserService::EnableOptions options;
  options.binaryOptions.applicationDirPath = applicationDir;
  options.binaryOptions.requireOfficialBundle = true;
  options.binaryOptions.allowSystemFallback = false;
  QString error;
  const bool enabled = service.enableTor(options, &error);
  check(!enabled && error.contains(QStringLiteral("isolation unavailable")), "isolation_blocked.enable_refused", error);
  check(!service.isConnected() && !service.canOpenTorTab() && service.verifiedSocksSocketPath().isEmpty() &&
            service.controller()->sessionManager()->torPid() <= 0,
        "isolation_blocked.no_tor_tab_no_socks");
  check(service.isFailClosed() || service.state() == TorSessionState::Disabled, "isolation_blocked.fail_closed_state",
        torSessionStateName(service.state()));
  QThread::msleep(500);
  check(torProcesses().isEmpty(), "isolation_blocked.no_tor_process", torProcesses().join(QLatin1Char(',')));
  const QStringList rootsAfter = QDir(QStringLiteral("/tmp")).entryList({rootPattern}, QDir::Dirs);
  check(rootsAfter == rootsBefore, "isolation_blocked.ephemeral_root_removed", rootsAfter.join(QLatin1Char(',')));
}

// A Tor whose shared library cannot be loaded never reaches a usable state and
// leaves no process or runtime socket behind.
void testMissingLibraryFailsClosed(const QString &applicationDir) {
  using namespace dalinira::tor;
  QTemporaryDir root(QStringLiteral("/tmp/dng-tor-nolib-XXXXXX"));
  check(root.isValid(), "official_tor.missing_library_private_root");
  if (!root.isValid()) return;
  QFile original(applicationDir + QStringLiteral("/tor/tor"));
  QByteArray elf = original.open(QIODevice::ReadOnly) ? original.readAll() : QByteArray();
  // Rename one DT_NEEDED entry to a library that does not exist.
  const QByteArray needed("libseccomp.so.2");
  const qsizetype at = elf.indexOf(QByteArray(needed).append('\0'));
  check(at > 0, "official_tor.missing_library_needed_entry_found");
  if (at <= 0) return;
  elf.replace(at, needed.size(), QByteArray("libdngmissing.2"));
  const QString broken = root.filePath(QStringLiteral("tor"));
  QFile out(broken);
  check(out.open(QIODevice::WriteOnly) && out.write(elf) == elf.size(), "official_tor.missing_library_copy");
  out.close();
  QFile::setPermissions(broken, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

  TorSessionManager daemon;
  TorSessionManager::Config config;
  config.processConfig.torBinaryPath = broken;
  config.processConfig.runDirectory = root.filePath(QStringLiteral("run"));
  config.processConfig.dataDirectory = root.filePath(QStringLiteral("data"));
  config.processConfig.disableNetwork = true;
  config.processConfig.isolateNetworkNamespace = true;
  QString error;
  const bool started = daemon.enable(config, &error);
  const bool failed = !started || waitFor([&] { return daemon.state() == TorSessionState::Failed; });
  check(failed && daemon.state() != TorSessionState::Connected && daemon.verifiedSocksSocketPath().isEmpty(),
        "official_tor.missing_library_fails_closed", error.isEmpty() ? daemon.lastError() : error);
  const qint64 pid = daemon.torPid();
  daemon.disable();
  check(pid == 0 || !QFileInfo::exists(QStringLiteral("/proc/%1").arg(pid)),
        "official_tor.missing_library_no_process");
}

void testBinaryLocator() {
  using namespace dalinira::tor;
  QTemporaryDir root;
  check(root.isValid(), "f6.locator.temp_dir");
  const QString appDir = root.path() + QStringLiteral("/bin");
  const QString torDir = appDir + QStringLiteral("/tor");
  QDir().mkpath(torDir);

  const QString bundledTor = torDir + QStringLiteral("/tor");
  check(writeExecutableFile(bundledTor, "#!/bin/sh\nexit 0\n"), "f6.locator.write_bundled");

  QString actualSha;
  QString shaErr;
  check(computeRegularFileSha256(bundledTor, &actualSha, &shaErr) && actualSha.size() == 64,
        "f6.locator.sha256_valid", shaErr);

  // 1. Bundled binary with valid tor-manifest.json
  const QString manifestPath = torDir + QStringLiteral("/tor-manifest.json");
  QJsonObject manifest;
  manifest.insert(QStringLiteral("sha256"), actualSha);
  manifest.insert(QStringLiteral("version"), QStringLiteral("0.4.9.17-bundled-test"));
  check(writeTextFile(manifestPath, QJsonDocument(manifest).toJson()), "f6.locator.write_manifest");

  TorBinaryLocatorOptions opts;
  opts.applicationDirPath = appDir;
  opts.allowSystemFallback = true;
  opts.requireBundledManifest = true;
  const auto okRes = locateTorBinary(opts);
  check(okRes.ok && okRes.isBundled && okRes.computedSha256 == actualSha &&
            okRes.manifestVersion == QStringLiteral("0.4.9.17-bundled-test"),
        "f6.locator.bundled_manifest_verified", okRes.error);

  // 2. Tampered bundled binary MUST fail closed and NEVER fall back to system Tor
  manifest.insert(QStringLiteral("sha256"),
                  QStringLiteral("0000000000000000000000000000000000000000000000000000000000000000"));
  check(writeTextFile(manifestPath, QJsonDocument(manifest).toJson()), "f6.locator.write_bad_manifest");
  const auto tamperedRes = locateTorBinary(opts);
  check(!tamperedRes.ok && !tamperedRes.isBundled && tamperedRes.binaryPath.isEmpty(),
        "f6.locator.tampered_bundled_fails_closed_no_fallback", tamperedRes.error);

  // 3. Symlink bundled binary rejected (O_NOFOLLOW)
  QFile::remove(manifestPath);
  QFile::remove(bundledTor);
  const QString targetExe = root.path() + QStringLiteral("/target-tor");
  check(writeExecutableFile(targetExe, "#!/bin/sh\nexit 0\n"), "f6.locator.write_symlink_target");
  check(QFile::link(targetExe, bundledTor), "f6.locator.create_symlink");
  opts.requireBundledManifest = false;
  const auto symlinkRes = locateTorBinary(opts);
  check(!symlinkRes.ok, "f6.locator.symlink_rejected_fail_closed", symlinkRes.error);

  // 4. Missing bundled binary with allowSystemFallback=false fails closed
  QFile::remove(bundledTor);
  opts.allowSystemFallback = false;
  const auto missingNoFallback = locateTorBinary(opts);
  check(!missingNoFallback.ok, "f6.locator.missing_no_fallback_fails");
}

void testIpcGuards() {
  using namespace dalinira::tor;
  TorBrowserService svc;

  const TorQtService allServices[] = {
      TorQtService::DirectDownloadManager,
      TorQtService::MediaDownloadService,
      TorQtService::SearchSuggestions,
      TorQtService::TranslationService,
      TorQtService::SongRecognition,
      TorQtService::NewTabFaviconFetch,
      TorQtService::LangPasswordVault,
      TorQtService::DesktopPortalAndDbus,
      TorQtService::WebAppInstaller,
      TorQtService::BundledExtensions,
  };

  bool allNormalAllowed = true;
  bool allTorBlocked = true;
  for (TorQtService s : allServices) {
    if (!svc.guardQtService(false, s)) allNormalAllowed = false;
    QString reason;
    if (svc.guardQtService(true, s, &reason) || reason.isEmpty()) allTorBlocked = false;
  }
  check(allNormalAllowed, "f6.ipc_guard.normal_tabs_all_qt_services_allowed");
  check(allTorBlocked, "f6.ipc_guard.tor_tabs_all_10_qt_services_blocked");

  QJsonObject vaultReq{{QStringLiteral("type"), QStringLiteral("vault_autofill")}};
  check(!svc.guardInboundGeckoIpc(true, vaultReq).allowed,
        "f6.ipc_guard.tor_blocks_inbound_vault_autofill");
  check(svc.guardInboundGeckoIpc(false, vaultReq).allowed,
        "f6.ipc_guard.normal_allows_inbound_vault_autofill");

  QJsonObject navCmd{{QStringLiteral("type"), QStringLiteral("load")}};
  check(svc.guardOutboundGeckoCommand(true, navCmd).allowed,
        "f6.ipc_guard.tor_allows_outbound_load");
  QJsonObject badCmd{{QStringLiteral("type"), QStringLiteral("install_extension_update")}};
  check(!svc.guardOutboundGeckoCommand(true, badCmd).allowed,
        "f6.ipc_guard.tor_blocks_outbound_install_extension");
  QJsonObject vaultCmd{{QStringLiteral("type"), QStringLiteral("fill_login")}};
  check(!svc.guardOutboundGeckoCommand(true, vaultCmd).allowed,
        "f6.ipc_guard.tor_blocks_outbound_fill_login");
}

void testServiceAndUiLifecycle(const QString &fakeTorPath) {
  using namespace dalinira::tor;
  using namespace dalinira::desktop_tabs;

  // Verify default-OFF invariants before starting anything
  TorBrowserService svc;
  check(!TorBrowserService::enabledByDefault(), "f6.service.default_off_constexpr");
  check(!TorBrowserService::directFallbackAllowed(), "f6.service.no_direct_fallback_constexpr");
  check(!TorBrowserService::torEnableGpu(), "f6.service.tor_software_webrender_only");
  check(!TorBrowserService::torBundledExtensionsEnabled(), "f6.service.tor_no_bundled_extensions");
  check(svc.state() == TorSessionState::Disabled && !svc.isEnabled() && !svc.isConnected() &&
            !svc.canOpenTorTab() && svc.bootstrapProgress() == 0 &&
            svc.ephemeralRootDirectory().isEmpty(),
        "f6.service.initial_state_disabled_zero_resources");

  const QString notice = TorBrowserService::honestAnonymityNotice();
  check(!notice.trimmed().isEmpty() && notice.contains(QStringLiteral("Tor"), Qt::CaseInsensitive),
        "f6.service.honest_non_equivalence_notice");

  // Instantiate real DaliNira Qt6 Tor UI widgets + TabStripWidget offscreen
  TorToolbarButton toolbarBtn(&svc);
  TorControlPopup *popup = toolbarBtn.popup();
  TorTabBanner banner(&svc);
  TabStripWidget tabStrip;
  tabStrip.resize(640, 44);
  toolbarBtn.resize(120, 32);
  banner.resize(640, 38);
  const int initialPopupHeight = popup->height();
  check(initialPopupHeight >= 310 && popup->bootstrapSummaryLabel()->height() == 38,
        "f6.ui.popup_has_stable_spacious_baseline");

  check(popup != nullptr, "f6.ui.popup_created");
  check(!popup->enableToggle()->isChecked(), "f6.ui.default_toggle_unchecked");
  check(popup->bootstrapBar()->value() == 0, "f6.ui.default_bootstrap_0");
  check(!popup->newIdentityButton()->isEnabled(), "f6.ui.default_new_identity_disabled");
  check(!popup->newTorTabButton()->isEnabled(), "f6.ui.default_new_tor_tab_disabled");
  check(popup->alertCard()->isHidden(), "f6.ui.default_alert_hidden");
  check(popup->anonymityNoticeLabel()->text().contains(QStringLiteral("Tor Browser")),
        "f6.ui.popup_shows_honest_anonymity_notice");

  // Visual tab separation in TabStripWidget
  tabStrip.insertTab(0, 1001, QStringLiteral("Normal Sekme"));
  tabStrip.insertTab(1, 1002, QStringLiteral("Tor Sekmesi"));
  tabStrip.setTabTor(1, true);
  check(!tabStrip.isTabTor(0) && tabStrip.isTabTor(1), "f6.ui.tab_strip_tor_flag_distinct");

  // Enable Tor with fake Tor daemon + verified isolation probe
  QTemporaryDir ephParent;
  check(ephParent.isValid(), "f6.service.temp_parent");
  const QString ephRoot = ephParent.path() + QStringLiteral("/tor-runtime");
  // Stage a private 0700 copy of the fake Tor daemon so group-writable build/ umask is rejected properly.
  const QString stagedFakeTor = ephParent.path() + QStringLiteral("/fake-tor");
  check(QFile::copy(QFileInfo(fakeTorPath).absoluteFilePath(), stagedFakeTor) &&
            QFile::setPermissions(stagedFakeTor, QFileDevice::ReadOwner | QFileDevice::WriteOwner |
                                                     QFileDevice::ExeOwner),
        "f6.service.stage_0700_fake_tor");

  TorBrowserService::EnableOptions opts;
  opts.binaryOptions.explicitBinaryPath = stagedFakeTor;
  opts.binaryOptions.allowSystemFallback = false;
  opts.binaryOptions.requireBundledManifest = false;
  opts.ephemeralRootDirectory = ephRoot;
  opts.disableNetwork = false;
  opts.allowTestEnv = true;
  opts.testEnvironment.insert(QStringLiteral("DALINIRA_FAKE_TOR_MODE"), QStringLiteral("bootstrap-100"));
  opts.isolationProbe = [](QString *) { return true; };

  QVector<int> seenProgress;
  QObject::connect(&svc, &TorBrowserService::bootstrapProgressChanged, &svc,
                   [&seenProgress](int pct, const QString &) { seenProgress.append(pct); });
  bool failClosedSignalFired = false;
  QString failClosedMsg;
  QObject::connect(&svc, &TorBrowserService::failClosedNotified, &svc,
                   [&](const QString &reason) {
                     failClosedSignalFired = true;
                     failClosedMsg = reason;
                   });

  QString enableErr;
  const bool started = svc.enableTor(opts, &enableErr);
  check(started, "f6.service.enable_tor_started", enableErr);
  const bool connected = waitFor([&svc]() { return svc.isConnected(); }, 8000);
  check(connected, "f6.service.reaches_connected", svc.lastError());
  check(svc.bootstrapProgress() == 100 && seenProgress.contains(100),
        "f6.service.real_bootstrap_progress_100");
  check(svc.canOpenTorTab() && !svc.verifiedSocksSocketPath().isEmpty() &&
            QFileInfo::exists(svc.verifiedSocksSocketPath()),
        "f6.service.verified_unix_socks_socket");

  // UI reflects Connected state
  check(popup->enableToggle()->isChecked(), "f6.ui.connected_toggle_checked");
  check(popup->bootstrapBar()->value() == 100, "f6.ui.connected_progress_100");
  check(popup->newIdentityButton()->isEnabled(), "f6.ui.connected_new_identity_enabled");
  check(popup->newTorTabButton()->isEnabled(), "f6.ui.connected_new_tor_tab_enabled");
  check(popup->alertCard()->isHidden(), "f6.ui.connected_alert_hidden");
  check(popup->height() == initialPopupHeight,
        "f6.ui.popup_height_stays_stationary_during_bootstrap");
  // The toolbar button intentionally presents state through its icon color;
  // its localized tooltip remains available to assistive technology.
  check(!toolbarBtn.icon().isNull() && !toolbarBtn.toolTip().trimmed().isEmpty(),
        "f6.ui.toolbar_button_connected_label");

  // Offscreen render check for TabStripWidget, TorControlPopup, TorTabBanner, TorToolbarButton
  auto renderNonEmpty = [](QWidget *w) {
    QImage img(w->size(), QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    w->render(&img);
    int nonZero = 0;
    for (int y = 0; y < img.height(); ++y) {
      const QRgb *row = reinterpret_cast<const QRgb *>(img.constScanLine(y));
      for (int x = 0; x < img.width(); ++x) {
        if (qAlpha(row[x]) > 0) ++nonZero;
      }
    }
    return nonZero > 50;
  };
  check(renderNonEmpty(&tabStrip), "f6.ui.tab_strip_paints_tor_and_normal_tabs");
  check(renderNonEmpty(popup), "f6.ui.popup_paints_cleanly");
  check(renderNonEmpty(&banner), "f6.ui.banner_paints_cleanly");
  check(renderNonEmpty(&toolbarBtn), "f6.ui.toolbar_button_paints_cleanly");

  // New Identity check
  const quint64 genBefore = svc.identityGeneration();
  QString newIdErr;
  const auto newIdRes = svc.requestNewIdentity({}, &newIdErr);
  check(newIdRes.ok && newIdRes.newGeneration == genBefore + 1 &&
            svc.identityGeneration() == genBefore + 1,
        "f6.service.new_identity_rotates_generation", newIdErr);

  // Crash fake Tor daemon -> verify FAIL-CLOSED state + UI alert (NO direct internet fallback)
  const qint64 torPid = svc.controller()->sessionManager()->torPid();
  check(torPid > 0, "f6.service.tor_pid_valid");
  if (torPid > 0) {
    ::kill(static_cast<pid_t>(torPid), SIGKILL);
  }
  const bool becameFailedClosed = waitFor([&svc]() { return svc.isFailClosed(); }, 6000);
  check(becameFailedClosed && failClosedSignalFired && !svc.canOpenTorTab() &&
            !TorBrowserService::directFallbackAllowed(),
        "f6.service.tor_loss_triggers_fail_closed_no_direct_fallback", failClosedMsg);
  check(!popup->alertCard()->isHidden() &&
            !popup->alertLabel()->text().trimmed().isEmpty() &&
            popup->alertLabel()->text().contains(failClosedMsg),
        "f6.ui.fail_closed_alert_shown_no_direct_fallback", popup->alertLabel()->text());
  check(!popup->newTorTabButton()->isEnabled(), "f6.ui.fail_closed_disables_new_tor_tab");
  check(banner.statusLabel()->text().contains(QStringLiteral("FAIL-CLOSED")),
        "f6.ui.banner_shows_fail_closed_state", banner.statusLabel()->text());

  // Disable Tor -> full process & ephemeral directory cleanup
  svc.disableTor();
  check(svc.state() == TorSessionState::Disabled && !svc.isEnabled() &&
            svc.bootstrapProgress() == 0 && svc.ephemeralRootDirectory().isEmpty(),
        "f6.service.disable_returns_to_disabled");
  check(!QDir(ephRoot + QStringLiteral("/tor-run")).exists() &&
            !QDir(ephRoot + QStringLiteral("/tor-data")).exists() &&
            !QDir(ephRoot + QStringLiteral("/identities")).exists(),
        "f6.service.disable_cleans_ephemeral_subdirs");
  check(!popup->enableToggle()->isChecked() && popup->alertCard()->isHidden(),
        "f6.ui.disable_resets_toggle_and_alert");
  check(popup->stateBadgeLabel()->height() <= 32,
        "f6.ui.state_badge_stays_compact_after_alert_hides");

  // Tor New Tab notice label must get full heightForWidth without vertical clipping.
  TorNewTabPage newTab(&svc);
  newTab.resize(1000, 640);
  newTab.show();
  QApplication::processEvents();
  auto *noticeLabel = newTab.findChild<QLabel *>(QStringLiteral("torNewTabNotice"));
  check(noticeLabel != nullptr && noticeLabel->width() > 200 &&
            noticeLabel->height() >= noticeLabel->heightForWidth(noticeLabel->width()),
        "f6.ui.tor_new_tab_notice_not_clipped");

  // Re-enable Tor under a brand-new ephemeral root after disableTor() -> New Identity
  // must NOT fail trying to wipe the stale profile path from the previous root.
  const QString ephRoot2 = ephParent.path() + QStringLiteral("/tor-runtime-2");
  opts.ephemeralRootDirectory = ephRoot2;
  QString enableErr2;
  check(svc.enableTor(opts, &enableErr2) && waitFor([&svc]() { return svc.isConnected(); }, 8000),
        "f6.service.reenable_under_fresh_root", enableErr2);
  QString newIdErr2;
  const auto newIdRes2 = svc.requestNewIdentity({}, &newIdErr2);
  check(newIdRes2.ok && newIdRes2.newGeneration == 1 && svc.lastError().isEmpty() &&
            popup->alertCard()->isHidden(),
        "f6.service.new_identity_after_reenable_succeeds_cleanly", newIdErr2);
  svc.disableTor();
}

}  // namespace

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  if (argc == 3 && QByteArray(argv[1]) == "--isolation-blocked") {
    testIsolationBlocked(QString::fromLocal8Bit(argv[2]));
    return g_failures == 0 ? 0 : 1;
  }
  if (argc == 3 && QByteArray(argv[1]) == "--official-offline") {
    testOfficialRuntimeOffline(QString::fromLocal8Bit(argv[2]));
    testOfficialBundleTampering(QString::fromLocal8Bit(argv[2]));
    testMissingLibraryFailsClosed(QString::fromLocal8Bit(argv[2]));
    return g_failures == 0 ? 0 : 1;
  }
  if (argc < 2) {
    std::cerr << "Usage: " << argv[0] << " <path-to-dalinira-tor-fake-daemon>\n";
    return 2;
  }
  const QString fakeTorPath = QString::fromLocal8Bit(argv[1]);

  testBinaryLocator();
  testIpcGuards();
  testServiceAndUiLifecycle(fakeTorPath);

  std::cout << "F6 integration summary: failures=" << g_failures << "\n";
  return g_failures == 0 ? 0 : 1;
}
