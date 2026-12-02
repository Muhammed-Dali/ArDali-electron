#include "engine/gecko/gecko_host_process.h"
#include "engine/gecko/gecko_ipc_server.h"

#include "core/application_identity.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QLoggingCategory>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QUrl>

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <dirent.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

Q_LOGGING_CATEGORY(lcGeckoHost, "dalinira.gecko.host")

namespace dalinira::engine {

namespace {

struct ProcStat {
  qint64 ppid = 0;
  quint64 startTime = 0;
  bool zombie = false;
  bool valid = false;
};

ProcStat readStat(qint64 pid) {
  ProcStat result;
  QFile file(QStringLiteral("/proc/%1/stat").arg(pid));
  if (!file.open(QIODevice::ReadOnly)) return result;
  const QByteArray data = file.readAll();
  const qsizetype close = data.lastIndexOf(')');
  if (close < 0) return result;
  const QList<QByteArray> fields = data.mid(close + 2).split(' ');
  if (fields.size() < 20) return result;
  result.zombie = fields[0] == "Z";
  result.ppid = fields[1].toLongLong();
  result.startTime = fields[19].toULongLong();
  result.valid = true;
  return result;
}

#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
// Qt before 6.6 does not expose QProcess::CloseFileDescriptors. Preserve the
// launcher's internal exec handshake descriptors, but mark every descriptor
// in the child CLOEXEC so none survive into Gecko after exec.
void markChildDescriptorsCloseOnExec() {
  DIR *directory = ::opendir("/proc/self/fd");
  if (!directory) return;
  const int directoryFd = ::dirfd(directory);
  while (const dirent *entry = ::readdir(directory)) {
    char *end = nullptr;
    const long descriptor = std::strtol(entry->d_name, &end, 10);
    if (!end || *end != '\0' || descriptor < 3 || descriptor == directoryFd) continue;
    const int flags = ::fcntl(static_cast<int>(descriptor), F_GETFD);
    if (flags >= 0) ::fcntl(static_cast<int>(descriptor), F_SETFD, flags | FD_CLOEXEC);
  }
  ::closedir(directory);
}
#endif

bool stillSameProcess(const GeckoHostProcess::ProcessId &id) {
  const ProcStat stat = readStat(id.pid);
  return stat.valid && !stat.zombie && stat.startTime == id.startTime;
}

bool makePrivateDirectory(const QString &path) {
  return ::mkdir(QFile::encodeName(path).constData(), 0700) == 0;
}

// A profile kept across launches: created private, or an existing private
// directory of this user (Gecko's own profiles are 0700).
bool preparePersistentProfile(const QString &path, QString *error) {
  struct stat st {};
  if (::lstat(QFile::encodeName(path).constData(), &st) != 0) {
    if (errno == ENOENT && makePrivateDirectory(path)) return true;
    *error = QStringLiteral("cannot create the Gecko profile %1").arg(path);
    return false;
  }
  if (!S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 0077) != 0) {
    *error = QStringLiteral("the Gecko profile %1 is not a private directory of this user").arg(path);
    return false;
  }
  return true;
}

// Another process holds Gecko's profile lock (a running Gecko). Only asks:
// nothing is locked or written.
bool profileInUse(const QString &profile) {
  const int fd = ::open(QFile::encodeName(profile + QStringLiteral("/.parentlock")).constData(),
                        O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return false;
  struct flock lock {};
  lock.l_type = F_WRLCK;
  lock.l_whence = SEEK_SET;
  const bool held = ::fcntl(fd, F_GETLK, &lock) == 0 && lock.l_type != F_UNLCK;
  ::close(fd);
  return held;
}

// Replaces <profile>/user.js atomically, unless a user.js DaliNira did not
// write is there.
bool writeUserJs(const QString &profile, const QByteArray &content, QString *error) {
  const QString path = profile + QStringLiteral("/user.js");
  const QByteArray marker(GeckoHostProcess::kUserJsMarker);
  struct stat st {};
  if (::lstat(QFile::encodeName(path).constData(), &st) == 0) {
    QFile existing(path);
    if (!S_ISREG(st.st_mode) || st.st_uid != ::getuid() || !existing.open(QIODevice::ReadOnly) ||
        existing.read(marker.size()) != marker) {
      *error = QStringLiteral("%1 was not written by DaliNira; it is left as it is").arg(path);
      return false;
    }
  }
  const QString temporary = path + QStringLiteral(".dalinira-new");
  ::unlink(QFile::encodeName(temporary).constData());  // a leftover of an interrupted launch
  const int fd = ::open(QFile::encodeName(temporary).constData(),
                        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  const QByteArray data = marker + content;
  const bool written = fd >= 0 && ::write(fd, data.constData(), data.size()) == data.size() && ::fsync(fd) == 0;
  if (fd >= 0) ::close(fd);
  if (!written || ::rename(QFile::encodeName(temporary).constData(), QFile::encodeName(path).constData()) != 0) {
    ::unlink(QFile::encodeName(temporary).constData());
    *error = QStringLiteral("cannot write %1").arg(path);
    return false;
  }
  return true;
}

// A loader's list of manifest files (':'-separated), each a regular file in
// one of `directories`, owned by root and writable by no one else.
bool systemManifests(const QString &value, const QStringList &directories) {
  const QStringList files = value.split(QLatin1Char(':'));
  if (files.size() > 4) return false;
  for (const QString &file : files) {
    struct stat st {};
    if (!file.startsWith(QLatin1Char('/')) || !file.endsWith(QLatin1String(".json")) || file.contains(QLatin1String("/.")) ||
        !directories.contains(QFileInfo(file).absolutePath()) ||
        ::lstat(QFile::encodeName(file).constData(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
        (st.st_mode & (S_IWGRP | S_IWOTH)))
      return false;
  }
  return true;
}

// Variables the host may inherit: locale, the session's display, D-Bus,
// audio, input method, fonts and proxies; GPU selection only with a checked
// value (gpuSelectionAllowed). Anything else (LD_*, GTK_MODULES, GIO/GST
// module paths, LIBVA_DRIVERS_PATH, QT_*, MOZ_*) is dropped.
bool inheritable(const QString &name) {
  static const QSet<QString> names = {
      QStringLiteral("PATH"), QStringLiteral("USER"), QStringLiteral("LOGNAME"), QStringLiteral("LANG"),
      QStringLiteral("LANGUAGE"), QStringLiteral("TZ"), QStringLiteral("DISPLAY"), QStringLiteral("XAUTHORITY"),
      QStringLiteral("XDG_RUNTIME_DIR"), QStringLiteral("DBUS_SESSION_BUS_ADDRESS"),
      QStringLiteral("XDG_CURRENT_DESKTOP"), QStringLiteral("XDG_SESSION_DESKTOP"), QStringLiteral("DESKTOP_SESSION"),
      QStringLiteral("GTK_IM_MODULE"), QStringLiteral("XMODIFIERS"), QStringLiteral("GTK_THEME"),
      QStringLiteral("PULSE_SERVER"), QStringLiteral("FONTCONFIG_FILE"), QStringLiteral("FONTCONFIG_PATH"),
      QStringLiteral("http_proxy"), QStringLiteral("https_proxy"), QStringLiteral("ftp_proxy"),
      QStringLiteral("no_proxy"), QStringLiteral("all_proxy"), QStringLiteral("HTTP_PROXY"),
      QStringLiteral("HTTPS_PROXY"), QStringLiteral("FTP_PROXY"), QStringLiteral("NO_PROXY"),
      QStringLiteral("ALL_PROXY")};
  return names.contains(name) || name.startsWith(QLatin1String("LC_"));
}

QByteArray jsonQuoted(const QString &value) {
  return QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact).mid(1).chopped(1);
}

void appendPrefBool(QByteArray &out, const char *key, bool value) {
  out += "user_pref(\"";
  out += key;
  out += "\", ";
  out += value ? "true" : "false";
  out += ");\n";
}

void appendPrefInt(QByteArray &out, const char *key, int value) {
  out += "user_pref(\"";
  out += key;
  out += "\", ";
  out += QByteArray::number(value);
  out += ");\n";
}

void appendPrefString(QByteArray &out, const char *key, const QString &value) {
  out += "user_pref(\"";
  out += key;
  out += "\", ";
  out += jsonQuoted(value);
  out += ");\n";
}

bool isValidDohTemplate(const QString &candidate) {
  if (candidate.isEmpty() || candidate.size() > 512) return false;
  for (const QChar ch : candidate) {
    if (ch.isSpace() || ch.unicode() < 0x21 || ch.unicode() > 0x7e) return false;
  }
  const QUrl url(candidate, QUrl::StrictMode);
  return url.isValid() && url.scheme() == QLatin1String("https") && !url.host().isEmpty() &&
         url.userInfo().isEmpty();
}

bool isValidLocaleTag(const QString &tag) {
  static const QRegularExpression pattern(QStringLiteral("\\A[A-Za-z]{2,3}(?:[-_][A-Za-z0-9]{2,8}){0,3}\\z"));
  return pattern.match(tag).hasMatch();
}

bool environmentHasProxy(const QProcessEnvironment &env) {
  static const char *const kProxyVars[] = {
      "http_proxy", "https_proxy", "all_proxy", "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY"};
  for (const char *name : kProxyVars) {
    if (!env.value(QString::fromLatin1(name)).trimmed().isEmpty()) return true;
  }
  return false;
}

bool iniHasProxy(const QString &preferencesIniPath) {
  if (preferencesIniPath.isEmpty() || !QFileInfo::exists(preferencesIniPath)) return false;
  const QSettings prefs(preferencesIniPath, QSettings::IniFormat);
  const QString mode = prefs.value(QStringLiteral("network/proxyMode"), QStringLiteral("system")).toString().trimmed().toLower();
  if (mode == QLatin1String("manual")) return true;
  if (prefs.value(QStringLiteral("network/requireProxy"), false).toBool()) return true;
  return false;
}

}  // namespace

GeckoHostProcess::GeckoHostProcess(QObject *parent) : QObject(parent) {
  connect(&process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
    qCDebug(lcGeckoHost) << "host" << pid_ << "exited, code" << code << "crashed" << (status == QProcess::CrashExit)
                         << "expected" << stopping_;
    emit exited(code, status);
  });
}

GeckoHostProcess::~GeckoHostProcess() {
  if (isRunning()) stop(0);
}

bool GeckoHostProcess::gpuSelectionAllowed(const QString &name, const QString &value) {
  // Whole-value matches (\A...\z: a trailing newline does not pass).
  static const QRegularExpression vendorName(QStringLiteral("\\A[A-Za-z0-9_]{1,32}\\z"));
  static const QRegularExpression driPrime(QStringLiteral("\\A(?:[0-9]{1,2}|pci-[0-9a-f]{4}_[0-9a-f]{2}_[0-9a-f]{2}_[0-9a-f]!?)\\z"));
  static const QRegularExpression cudaDevices(QStringLiteral("\\A(?:|-1|[0-9]{1,2}(?:,[0-9]{1,2}){0,7})\\z"));
  if (name == QLatin1String("__GLX_VENDOR_LIBRARY_NAME")) return vendorName.match(value).hasMatch();
  if (name == QLatin1String("DRI_PRIME")) return driPrime.match(value).hasMatch();
  if (name == QLatin1String("__NV_PRIME_RENDER_OFFLOAD")) return value == QLatin1String("0") || value == QLatin1String("1");
  if (name == QLatin1String("__VK_LAYER_NV_optimus"))
    return value == QLatin1String("NVIDIA_only") || value == QLatin1String("non_NVIDIA_only");
  if (name == QLatin1String("CUDA_VISIBLE_DEVICES")) return cudaDevices.match(value).hasMatch();
  // EGL vendor and Vulkan driver manifests name the library their loader
  // opens: only the system's own, root-owned and not writable by anyone else.
  if (name == QLatin1String("__EGL_VENDOR_LIBRARY_FILENAMES"))
    return systemManifests(value, {QStringLiteral("/usr/share/glvnd/egl_vendor.d"), QStringLiteral("/etc/glvnd/egl_vendor.d")});
  if (name == QLatin1String("VK_DRIVER_FILES") || name == QLatin1String("VK_ICD_FILENAMES"))
    return systemManifests(value, {QStringLiteral("/usr/share/vulkan/icd.d"), QStringLiteral("/etc/vulkan/icd.d")});
  return false;
}

QProcessEnvironment GeckoHostProcess::environmentFor(const QProcessEnvironment &system, const Config &config,
                                                     const QString &homeDirectory, QString *error) {
  QProcessEnvironment env;
  for (const QString &name : system.keys()) {
    if (inheritable(name) || gpuSelectionAllowed(name, system.value(name))) env.insert(name, system.value(name));
  }
  if (!config.standardFontsConfFile.isEmpty() && !config.standardFontsRoot.isEmpty()) {
    // Only the bundled fonts: the system's fontconfig settings are replaced,
    // and the bundle's directory comes first in the data dirs (the content
    // sandbox reads fonts from <entry>/fonts of each entry).
    env.remove(QStringLiteral("FONTCONFIG_PATH"));
    env.insert(QStringLiteral("FONTCONFIG_FILE"), config.standardFontsConfFile);
    env.insert(QStringLiteral("XDG_DATA_DIRS"),
               config.standardFontsRoot + QStringLiteral(":/usr/local/share:/usr/share"));
  }
  // The launch's own HOME and XDG directories: nothing Gecko keeps outside
  // its profile lands in the user's home.
  env.insert(QStringLiteral("HOME"), homeDirectory);
  env.insert(QStringLiteral("XDG_CONFIG_HOME"), homeDirectory + QStringLiteral("/.config"));
  env.insert(QStringLiteral("XDG_CACHE_HOME"), homeDirectory + QStringLiteral("/.cache"));
  env.insert(QStringLiteral("XDG_DATA_HOME"), homeDirectory + QStringLiteral("/.local/share"));
  env.insert(QStringLiteral("XDG_STATE_HOME"), homeDirectory + QStringLiteral("/.local/state"));
  env.insert(QStringLiteral("TMPDIR"), QFileInfo(homeDirectory).path() + QStringLiteral("/tmp"));
  env.insert(QStringLiteral("MOZ_CRASHREPORTER_DISABLE"), QStringLiteral("1"));
  // Native pending-update processing (the policy disables the update service).
  env.insert(QStringLiteral("MOZ_DISABLE_UPDATE_PROCESSING"), QStringLiteral("1"));
  // A crashing development build exits instead of waiting for a debugger.
  env.insert(QStringLiteral("MOZ_GDB_SLEEP"), QStringLiteral("0"));
  // Linux PulseAudio / PipeWire audio identity: report DaliNira and its icon
  // in system volume mixers instead of the underlying Gecko runtime's Firefox icon.
  const QString pulseProps = dalinira::application_identity::pulseAudioPropertiesValue();
  env.insert(QStringLiteral("PULSE_PROP"), pulseProps);
  env.insert(QStringLiteral("PULSE_PROP_OVERRIDE"), pulseProps);
  env.insert(QStringLiteral("PIPEWIRE_PROPS"), dalinira::application_identity::pipeWirePropertiesValue());
  env.insert(QStringLiteral("DNG_START_URL"), QStringLiteral("about:blank"));
  env.insert(QStringLiteral("DNG_NEW_TAB_ROOT"), config.runDirectory + QStringLiteral("/newtab"));
  // Page exports (PDF, screenshot) the host writes for DaliNira to move.
  env.insert(QStringLiteral("DNG_EXPORT_ROOT"), config.runDirectory + QStringLiteral("/exports"));
  env.insert(QStringLiteral("DNG_IPC_SOCKET"), config.socketPath);
  env.insert(QStringLiteral("DNG_IPC_TOKEN_FILE"), config.tokenFile);
  if (config.testInput) env.insert(QStringLiteral("DNG_TEST_INPUT"), QStringLiteral("1"));
  if (!config.testExtensionXpi.isEmpty()) {
    const QFileInfo xpi(config.testExtensionXpi);
    if (!config.testInput || QDir::isRelativePath(config.testExtensionXpi) || !xpi.isFile() || xpi.isSymLink() ||
        xpi.canonicalFilePath() != config.testExtensionXpi || !config.testExtensionXpi.endsWith(QLatin1String(".xpi")) ||
        xpi.size() <= 0 || xpi.size() > 64 * 1024 * 1024) {
      if (error) *error = QStringLiteral("invalid test extension (tests only: an absolute, canonical .xpi file)");
      return {};
    }
    env.insert(QStringLiteral("DNG_TEST_EXTENSION_XPI"), config.testExtensionXpi);
  }
  if (config.display == Display::Headless) {
    env.remove(QStringLiteral("DISPLAY"));
    env.remove(QStringLiteral("XAUTHORITY"));
    env.insert(QStringLiteral("MOZ_HEADLESS"), QStringLiteral("1"));
    // The graphics probe exits before touching any GPU, EGL or GLX.
    env.insert(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER"), QStringLiteral("1"));
  } else if (config.display == Display::SoftwareWaylandPrototype ||
             config.display == Display::IntelGpuWaylandPrototype) {
    const QString path = config.privateWaylandDisplay;
    const QString directory = QFileInfo(path).absolutePath();
    struct stat socket {}, parent {};
    if (path.isEmpty() || QDir::isRelativePath(path) || QFileInfo(path).canonicalFilePath() != path ||
        ::lstat(QFile::encodeName(path).constData(), &socket) != 0 || !S_ISSOCK(socket.st_mode) || socket.st_uid != ::getuid() ||
        ::lstat(QFile::encodeName(directory).constData(), &parent) != 0 || !S_ISDIR(parent.st_mode) ||
        parent.st_uid != ::getuid() || (parent.st_mode & 0777) != 0700) {
      if (error) *error = QStringLiteral("native Wayland requires an owned socket in a private canonical directory");
      return {};
    }
    env.remove(QStringLiteral("DISPLAY"));
    env.remove(QStringLiteral("XAUTHORITY"));
    for (const QString &name : env.keys()) if (gpuSelectionAllowed(name, env.value(name))) env.remove(name);
    env.insert(QStringLiteral("WAYLAND_DISPLAY"), path);
    env.insert(QStringLiteral("GDK_BACKEND"), QStringLiteral("wayland"));
    env.insert(QStringLiteral("MOZ_ENABLE_WAYLAND"), QStringLiteral("1"));
    env.insert(QStringLiteral("MOZ_GTK_TITLEBAR_DECORATION"), QStringLiteral("none"));
    env.insert(QStringLiteral("GTK_CSD"), QStringLiteral("0"));
    if (config.display == Display::SoftwareWaylandPrototype) {
      env.insert(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER"), QStringLiteral("1"));
    } else {
      const QString mesaManifest = QStringLiteral("/usr/share/glvnd/egl_vendor.d/50_mesa.json");
      if (!gpuSelectionAllowed(QStringLiteral("__EGL_VENDOR_LIBRARY_FILENAMES"), mesaManifest)) {
        if (error) *error = QStringLiteral("native Wayland Intel GPU requires a verified root-owned system Mesa EGL manifest");
        return {};
      }
      env.insert(QStringLiteral("EGL_PLATFORM"), QStringLiteral("wayland"));
      env.insert(QStringLiteral("MOZ_WEBRENDER"), QStringLiteral("1"));
      env.insert(QStringLiteral("__EGL_VENDOR_LIBRARY_FILENAMES"), mesaManifest);
      const QString intelVkIcd = QStringLiteral("/usr/share/vulkan/icd.d/intel_icd.json");
      if (gpuSelectionAllowed(QStringLiteral("VK_DRIVER_FILES"), intelVkIcd))
        env.insert(QStringLiteral("VK_DRIVER_FILES"), intelVkIcd);
    }
  } else {
    if (env.value(QStringLiteral("DISPLAY")).isEmpty()) {
      if (error) *error = QStringLiteral("the Gecko host needs an X11 display (XWayland on Wayland sessions)");
      return {};
    }
    // The host's window lives on the X11 server DaliNira embeds it from.
    // WAYLAND_DISPLAY is not inherited: with it, both EGL vendors take their
    // Wayland path for the X11 display and crash or fall back to software.
    env.insert(QStringLiteral("GDK_BACKEND"), QStringLiteral("x11"));
    env.insert(QStringLiteral("EGL_PLATFORM"), QStringLiteral("x11"));
    if (config.display == Display::SoftwareX11)
      env.insert(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER"), QStringLiteral("1"));
  }
  return env;
}

QStringList GeckoHostProcess::argumentsFor(const Config &config, const QString &profileDirectory) {
  // -app must be the first argument (nsBrowserApp.cpp). --new-instance with
  // a profile of its own never talks to another Gecko instance.
  return {QStringLiteral("-app"), config.runtime.applicationIni, QStringLiteral("--new-instance"),
          QStringLiteral("-profile"), profileDirectory};
}

QJsonObject GeckoHostProcess::livePreferencesFor(const QString &preferencesIniPath,
                                                 const QSettings *appSettings,
                                                 bool proxyConfigured) {
  QJsonObject out;
  if (!preferencesIniPath.isEmpty() && QFileInfo::exists(preferencesIniPath)) {
    const QSettings prefs(preferencesIniPath, QSettings::IniFormat);
    const bool effectiveProxy = proxyConfigured || iniHasProxy(preferencesIniPath);

    // Secure DNS (DoH): never bypass a configured proxy.
    const QString dnsMode =
        prefs.value(dalinira::privacy::secureDnsModeKey(), dalinira::privacy::defaultSecureDnsMode()).toString().trimmed().toLower();
    const QString dnsTemplate =
        prefs.value(dalinira::privacy::secureDnsTemplateKey(), dalinira::privacy::defaultSecureDnsTemplate())
            .toString()
            .trimmed();
    if (!effectiveProxy && (dnsMode == QLatin1String("secure") || dnsMode == QLatin1String("fallback")) &&
        isValidDohTemplate(dnsTemplate)) {
      out.insert(QStringLiteral("network.trr.mode"), dnsMode == QLatin1String("secure") ? 3 : 2);
      out.insert(QStringLiteral("network.trr.uri"), dnsTemplate);
      out.insert(QStringLiteral("network.trr.custom_uri"), dnsTemplate);
    } else {
      out.insert(QStringLiteral("network.trr.mode"), 5);
    }

    // Content & media preferences (verified against Firefox StaticPrefList.yaml & dng-host.js).
    // Note: content/autoplayPolicy maps to media.autoplay.default (0=allow, 1=block audio, 5=block all);
    // content/soundAllowed is tab-level sound muting and intentionally NOT mapped to autoplay.
    out.insert(QStringLiteral("javascript.enabled"),
               prefs.value(QStringLiteral("content/javascriptEnabled"), true).toBool());
    out.insert(QStringLiteral("permissions.default.image"),
               prefs.value(QStringLiteral("content/autoLoadImages"), true).toBool() ? 1 : 2);
    out.insert(QStringLiteral("dom.disable_open_during_load"),
               !prefs.value(QStringLiteral("content/popupsAllowed"), false).toBool());
    const QString autoplay =
        prefs.value(QStringLiteral("content/autoplayPolicy"), QStringLiteral("block_audio")).toString().trimmed().toLower();
    const int autoplayDefault = autoplay == QLatin1String("allow") ? 0
                              : autoplay == QLatin1String("block_all") ? 5 : 1;
    out.insert(QStringLiteral("media.autoplay.default"), autoplayDefault);
    out.insert(QStringLiteral("media.eme.enabled"),
               prefs.value(QStringLiteral("content/protectedContentEnabled"), true).toBool());
    const QString insecurePolicy =
        prefs.value(dalinira::privacy::insecureContentPolicyKey(), dalinira::privacy::defaultInsecureContentPolicy()).toString().trimmed().toLower();
    out.insert(QStringLiteral("security.mixed_content.block_active_content"), insecurePolicy != QLatin1String("allow"));
    const QString siteDataPolicy =
        prefs.value(dalinira::privacy::siteDataPolicyKey(), dalinira::privacy::defaultSiteDataPolicy()).toString().trimmed().toLower();
    const bool clearOnExit = (siteDataPolicy == QLatin1String("delete_on_exit"));
    out.insert(QStringLiteral("privacy.sanitize.sanitizeOnShutdown"), clearOnExit);
    out.insert(QStringLiteral("privacy.clearOnShutdown_v2.cookiesAndStorage"), clearOnExit);
    out.insert(QStringLiteral("full-screen-api.allow-trusted-requests-only"),
               !prefs.value(QStringLiteral("content/autoFullscreenAllowed"), false).toBool());

    // Enhanced Tracking Protection (Firefox Nightly ContentBlockingPrefs.sys.mjs & firefox.js).
    // Note: network.cookie.cookieBehavior is applied via set_cookie_policy, and normal-window
    // privacy.fingerprintingProtection + granularOverrides are managed by privacy.js so startup
    // and runtime never have competing owners.
    // The default (key never stored) is shared with BrowserProfileService::etpMode().
    const QString etpMode = dalinira::privacy::etpModeFrom(prefs);
    const bool stripTracking = prefs.value(dalinira::privacy::stripTrackingParametersKey(), dalinira::privacy::kDefaultStripTrackingParameters).toBool();
    out.insert(QStringLiteral("browser.contentblocking.category"), etpMode);
    if (etpMode == QLatin1String("strict")) {
      out.insert(QStringLiteral("privacy.trackingprotection.enabled"), true);
      out.insert(QStringLiteral("privacy.trackingprotection.pbmode.enabled"), true);
      out.insert(QStringLiteral("privacy.trackingprotection.socialtracking.enabled"), true);
      out.insert(QStringLiteral("privacy.trackingprotection.cryptomining.enabled"), true);
      out.insert(QStringLiteral("privacy.trackingprotection.fingerprinting.enabled"), true);
      out.insert(QStringLiteral("privacy.trackingprotection.emailtracking.enabled"), true);
      out.insert(QStringLiteral("privacy.trackingprotection.emailtracking.pbmode.enabled"), true);
      out.insert(QStringLiteral("privacy.annotate_channels.strict_list.enabled"), true);
      out.insert(QStringLiteral("privacy.query_stripping.enabled"), stripTracking);
      out.insert(QStringLiteral("privacy.query_stripping.enabled.pbmode"), stripTracking);
      out.insert(QStringLiteral("privacy.fingerprintingProtection.pbmode"), true);
      out.insert(QStringLiteral("privacy.bounceTrackingProtection.mode"), 1);  // MODE_ENABLED
      out.insert(QStringLiteral("network.http.referer.disallowCrossSiteRelaxingDefault"), true);
      out.insert(QStringLiteral("network.http.referer.disallowCrossSiteRelaxingDefault.top_navigation"), true);
    } else if (etpMode == QLatin1String("custom")) {
      const QString customTrackers =
          prefs.value(dalinira::privacy::etpCustomTrackersKey(), dalinira::privacy::defaultEtpCustomTrackers())
              .toString()
              .trimmed()
              .toLower();
      const bool trackersAll = (customTrackers == QLatin1String("all"));
      const bool trackersPbm = trackersAll || (customTrackers != QLatin1String("off"));
      const bool cryptominers = prefs.value(dalinira::privacy::etpCustomCryptominersKey(), dalinira::privacy::kDefaultEtpCustomCryptominers).toBool();
      const bool knownFp = prefs.value(dalinira::privacy::etpCustomKnownFingerprintersKey(), dalinira::privacy::kDefaultEtpCustomKnownFingerprinters).toBool();
      const QString suspectedFp =
          prefs.value(dalinira::privacy::etpCustomSuspectedFingerprintersKey(), dalinira::privacy::defaultEtpCustomSuspectedFingerprinters())
              .toString()
              .trimmed()
              .toLower();
      out.insert(QStringLiteral("privacy.trackingprotection.enabled"), trackersAll);
      out.insert(QStringLiteral("privacy.trackingprotection.pbmode.enabled"), trackersPbm);
      out.insert(QStringLiteral("privacy.trackingprotection.socialtracking.enabled"), trackersAll);
      out.insert(QStringLiteral("privacy.trackingprotection.cryptomining.enabled"), cryptominers);
      out.insert(QStringLiteral("privacy.trackingprotection.fingerprinting.enabled"), knownFp);
      out.insert(QStringLiteral("privacy.trackingprotection.emailtracking.enabled"), trackersAll);
      out.insert(QStringLiteral("privacy.trackingprotection.emailtracking.pbmode.enabled"), trackersPbm);
      out.insert(QStringLiteral("privacy.annotate_channels.strict_list.enabled"), trackersAll);
      out.insert(QStringLiteral("privacy.query_stripping.enabled"), trackersAll && stripTracking);
      out.insert(QStringLiteral("privacy.query_stripping.enabled.pbmode"), trackersPbm && stripTracking);
      out.insert(QStringLiteral("privacy.fingerprintingProtection.pbmode"), suspectedFp != QLatin1String("off"));
      out.insert(QStringLiteral("privacy.bounceTrackingProtection.mode"), trackersAll ? 1 : 3);
      out.insert(QStringLiteral("network.http.referer.disallowCrossSiteRelaxingDefault"), trackersAll);
      out.insert(QStringLiteral("network.http.referer.disallowCrossSiteRelaxingDefault.top_navigation"), trackersAll);
    } else {
      // Standard mode: balanced compatibility matching Firefox Nightly defaults.
      out.insert(QStringLiteral("privacy.trackingprotection.enabled"), false);
      out.insert(QStringLiteral("privacy.trackingprotection.pbmode.enabled"), true);
      out.insert(QStringLiteral("privacy.trackingprotection.socialtracking.enabled"), false);
      out.insert(QStringLiteral("privacy.trackingprotection.cryptomining.enabled"), true);
      out.insert(QStringLiteral("privacy.trackingprotection.fingerprinting.enabled"), true);
      out.insert(QStringLiteral("privacy.trackingprotection.emailtracking.enabled"), false);
      out.insert(QStringLiteral("privacy.trackingprotection.emailtracking.pbmode.enabled"), true);
      out.insert(QStringLiteral("privacy.annotate_channels.strict_list.enabled"), false);
      out.insert(QStringLiteral("privacy.query_stripping.enabled"), false);
      out.insert(QStringLiteral("privacy.query_stripping.enabled.pbmode"), stripTracking);
      out.insert(QStringLiteral("privacy.fingerprintingProtection.pbmode"), true);
      out.insert(QStringLiteral("privacy.bounceTrackingProtection.mode"), 3);  // MODE_ENABLED_DRY_RUN
      out.insert(QStringLiteral("network.http.referer.disallowCrossSiteRelaxingDefault"), false);
      out.insert(QStringLiteral("network.http.referer.disallowCrossSiteRelaxingDefault.top_navigation"), false);
    }

    // Gecko native HTTPS-Only mode ("off", "pbm_only", "all").
    const QString httpsOnly =
        prefs.value(dalinira::privacy::httpsOnlyModeKey(), dalinira::privacy::defaultHttpsOnlyMode()).toString().trimmed().toLower();
    out.insert(QStringLiteral("dom.security.https_only_mode"), httpsOnly == QLatin1String("all"));
    out.insert(QStringLiteral("dom.security.https_only_mode_pbm"),
               httpsOnly == QLatin1String("all") || httpsOnly == QLatin1String("pbm_only"));

    // Global Privacy Control (Sec-GPC: 1).
    out.insert(QStringLiteral("privacy.globalprivacycontrol.enabled"),
               prefs.value(dalinira::privacy::globalPrivacyControlKey(), dalinira::privacy::kDefaultGlobalPrivacyControl).toBool());

    // Anti-fingerprinting surface reductions (Gecko 153.7.0 ESR compatible):
    //  - Font visibility: Standard uses LangPack (2) to hide user-installed fonts;
    //    Strict / opt-in RFP uses BaseSystem (1) for stronger entropy reduction.
    //  - WebGL debug renderer info: kept at Gecko's default (true). RFP and the FPP
    //    WebGLRenderInfo/Vendor/Renderer targets return "Mozilla"; removing the
    //    extension would make DaliNira stand out (sites see "None").
    //  - Strict RFP + letterboxing: explicit opt-in because UTC timezone, rounded
    //    viewport, and standardized screen/theme properties can affect some sites.
    const bool strictRfp = dalinira::privacy::resistFingerprintingFrom(prefs);
    const QString customSuspectedFp =
        prefs.value(dalinira::privacy::etpCustomSuspectedFingerprintersKey(), dalinira::privacy::defaultEtpCustomSuspectedFingerprinters())
            .toString()
            .trimmed()
            .toLower();
    const bool customFpOff = (etpMode == QLatin1String("custom") && customSuspectedFp == QLatin1String("off"));
    const bool strongFpSurface = strictRfp || etpMode == QLatin1String("strict") ||
                                 (etpMode == QLatin1String("custom") && customSuspectedFp == QLatin1String("all"));
    out.insert(QStringLiteral("layout.css.font-visibility.standard"),
               strongFpSurface ? 1 : (customFpOff ? 3 : 2));
    out.insert(QStringLiteral("layout.css.font-visibility.private"), customFpOff && !strictRfp ? 2 : 1);
    out.insert(QStringLiteral("layout.css.font-visibility.trackingprotection"), 1);
    out.insert(QStringLiteral("webgl.enable-debug-renderer-info"), true);
    out.insert(QStringLiteral("privacy.baselineFingerprintingProtection"), !customFpOff || strictRfp);
    out.insert(QStringLiteral("privacy.resistFingerprinting"), strictRfp);
    out.insert(QStringLiteral("privacy.resistFingerprinting.letterboxing"), strictRfp);
  }

  if (appSettings) {
    const bool spellEnabled = appSettings->value(QStringLiteral("spellcheck/enabled"), true).toBool();
    out.insert(QStringLiteral("layout.spellcheckDefault"), spellEnabled ? 1 : 0);

    const QStringList rawDicts = appSettings->value(QStringLiteral("spellcheck/languages")).toStringList();
    QStringList validDicts;
    for (const QString &entry : rawDicts) {
      const QString trimmed = entry.trimmed();
      if (isValidLocaleTag(trimmed) && !validDicts.contains(trimmed)) validDicts.append(trimmed);
    }
    if (!validDicts.isEmpty()) {
      out.insert(QStringLiteral("spellchecker.dictionary"), validDicts.join(QLatin1Char(',')));
    }

    const QStringList rawLangs = appSettings->value(QStringLiteral("language/preferredLanguages")).toStringList();
    QStringList validLangs;
    for (const QString &entry : rawLangs) {
      const QString trimmed = entry.trimmed();
      if (isValidLocaleTag(trimmed) && !validLangs.contains(trimmed)) validLangs.append(trimmed);
    }
    if (!validLangs.isEmpty()) {
      out.insert(QStringLiteral("intl.accept_languages"), validLangs.join(QStringLiteral(", ")));
    }
  }
  return out;
}

QByteArray GeckoHostProcess::buildUserJs(const QString &updatePolicyFile,
                                         const QString &preferencesIniPath,
                                         const QSettings *appSettings,
                                         bool proxyConfigured) {
  QByteArray userJs;
  // Gecko's policy engine reads the host's update-disable policy from here
  // before the update service starts (profile-after-change).
  appendPrefString(userJs, "browser.policies.alternatePath", updatePolicyFile);
  appendPrefBool(userJs, "toolkit.policies.perUserDir", false);

  const QJsonObject live = livePreferencesFor(preferencesIniPath, appSettings, proxyConfigured);
  QStringList keys = live.keys();
  keys.sort();
  for (const QString &key : keys) {
    const QJsonValue val = live.value(key);
    const QByteArray keyUtf8 = key.toUtf8();
    if (val.isBool()) appendPrefBool(userJs, keyUtf8.constData(), val.toBool());
    else if (val.isDouble()) appendPrefInt(userJs, keyUtf8.constData(), val.toInt());
    else if (val.isString()) appendPrefString(userJs, keyUtf8.constData(), val.toString());
  }

  // Restart-only SpiderMonkey JIT options (read at JS runtime/process init).
  if (!preferencesIniPath.isEmpty() && QFileInfo::exists(preferencesIniPath)) {
    const QSettings prefs(preferencesIniPath, QSettings::IniFormat);
    const bool jitEnabled = prefs.value(QStringLiteral("content/jsOptimizationEnabled"), true).toBool();
    appendPrefBool(userJs, "javascript.options.baselinejit", jitEnabled);
    appendPrefBool(userJs, "javascript.options.ion", jitEnabled);
  }

  return userJs;
}

QString GeckoHostProcess::standardFontsStateName(StandardFontsState state) {
  switch (state) {
    case StandardFontsState::Off: return QStringLiteral("off");
    case StandardFontsState::Active: return QStringLiteral("active");
    case StandardFontsState::UnavailableUnsupportedMode: return QStringLiteral("unavailable-unsupported-mode");
    case StandardFontsState::UnavailableBundleMissing: return QStringLiteral("unavailable-bundle-missing");
  }
  return QStringLiteral("off");
}

namespace {

QString xmlEscaped(const QString &text) {
  QString out;
  for (const QChar c : text) {
    if (c == QLatin1Char('&')) out += QStringLiteral("&amp;");
    else if (c == QLatin1Char('<')) out += QStringLiteral("&lt;");
    else if (c == QLatin1Char('>')) out += QStringLiteral("&gt;");
    else if (c == QLatin1Char('"')) out += QStringLiteral("&quot;");
    else if (c == QLatin1Char('\'')) out += QStringLiteral("&apos;");
    else out += c;
  }
  return out;
}

bool isRegularFile(const QString &path) {
  struct stat st {};
  return ::stat(QFile::encodeName(path).constData(), &st) == 0 && S_ISREG(st.st_mode);
}

// Root, template and every manifest entry present as regular files.
bool standardFontsBundleUsable(const QString &root) {
  struct stat st {};
  if (root.isEmpty() || QDir::isRelativePath(root) ||
      ::stat(QFile::encodeName(root).constData(), &st) != 0 || !S_ISDIR(st.st_mode))
    return false;
  if (!isRegularFile(root + QStringLiteral("/fonts.conf.in"))) return false;
  QFile manifest(root + QStringLiteral("/MANIFEST.sha256"));
  if (!isRegularFile(manifest.fileName()) || !manifest.open(QIODevice::ReadOnly)) return false;
  int entries = 0;
  while (!manifest.atEnd()) {
    const QString line = QString::fromUtf8(manifest.readLine()).trimmed();
    if (line.isEmpty()) continue;
    const qsizetype space = line.indexOf(QLatin1Char(' '));
    if (space != 64) return false;
    const QString relative = line.mid(space).trimmed();
    if (relative.isEmpty() || relative.startsWith(QLatin1Char('/')) || relative.contains(QStringLiteral("..")))
      return false;
    if (!isRegularFile(root + QLatin1Char('/') + relative)) return false;
    ++entries;
  }
  return entries > 0;
}

bool writePrivateFile(const QString &path, const QByteArray &data) {
  const int fd = ::open(QFile::encodeName(path).constData(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return false;
  bool ok = true;
  qsizetype done = 0;
  while (done < data.size()) {
    const ssize_t n = ::write(fd, data.constData() + done, size_t(data.size() - done));
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) { ok = false; break; }
    done += n;
  }
  ::fchmod(fd, 0600);
  return ::close(fd) == 0 && ok;
}

}  // namespace

GeckoHostProcess::StandardFontsResult GeckoHostProcess::prepareStandardFonts(const QString &root,
                                                                           const QString &runDirectory,
                                                                           const dalinira::privacy::StandardFontsInputs &inputs) {
  StandardFontsResult result;
  result.root = root;
  // Active iff the bundle is usable and the switch of a supported mode is on:
  // Katı (resist fingerprinting) with the Katı switch, or Sıkı (ETP strict,
  // Katı off) with the Sıkı switch. Standard/Custom ETP without Katı: never.
  if (dalinira::privacy::standardFontsMode(inputs) == dalinira::privacy::StandardFontsMode::Unsupported) {
    result.state = StandardFontsState::UnavailableUnsupportedMode;
    return result;
  }
  if (!dalinira::privacy::standardFontsWanted(inputs)) return result;
  result.state = StandardFontsState::UnavailableBundleMissing;
  if (!standardFontsBundleUsable(root)) return result;
  QFile templateFile(root + QStringLiteral("/fonts.conf.in"));
  if (!templateFile.open(QIODevice::ReadOnly)) return result;
  QString conf = QString::fromUtf8(templateFile.readAll());
  const QString directory = runDirectory + QStringLiteral("/fontconfig");
  const QString cache = directory + QStringLiteral("/cache");
  conf.replace(QStringLiteral("@DALINIRA_STANDARD_FONTS_DIR@"), xmlEscaped(root + QStringLiteral("/fonts")));
  conf.replace(QStringLiteral("@DALINIRA_STANDARD_FONTS_CACHE@"), xmlEscaped(cache));
  for (const QString &dir : {directory, cache}) {
    if (!makePrivateDirectory(dir) && errno != EEXIST) return result;
  }
  const QString file = directory + QStringLiteral("/fonts.conf");
  if (!writePrivateFile(file, conf.toUtf8())) return result;
  result.state = StandardFontsState::Active;
  result.confFile = file;
  return result;
}

dalinira::privacy::StandardFontsInputs GeckoHostProcess::standardFontsInputsFor(const QString &preferencesIniPath) {
  const QSettings prefs(preferencesIniPath, QSettings::IniFormat);
  return dalinira::privacy::standardFontsInputsFrom(prefs);
}

bool GeckoHostProcess::start(const Config &requested, QString *error) {
  Config config = requested;
  if (isRunning()) {
    *error = QStringLiteral("the Gecko host is already running");
    return false;
  }
  if (!config.runtime.isValid()) {
    *error = QStringLiteral("the Gecko runtime was not validated");
    return false;
  }
  const QString run = config.runDirectory;
  const QString home = run + QStringLiteral("/home");
  const bool persistent = !config.profileDirectory.isEmpty();
  profileDirectory_ = persistent ? config.profileDirectory : run + QStringLiteral("/profile");
  if (persistent) {
    if (!preparePersistentProfile(profileDirectory_, error)) return false;
    if (profileInUse(profileDirectory_)) {
      *error = QStringLiteral("the Gecko profile %1 is in use by another Gecko").arg(profileDirectory_);
      return false;
    }
  }
  QStringList directories{home, home + QStringLiteral("/.config"), home + QStringLiteral("/.cache"),
                          home + QStringLiteral("/.local"), home + QStringLiteral("/.local/share"),
                          home + QStringLiteral("/.local/state"), run + QStringLiteral("/tmp"), run + QStringLiteral("/exports")};
  if (!persistent) directories.prepend(profileDirectory_);
  for (const QString &dir : std::as_const(directories)) {
    if (!makePrivateDirectory(dir)) {
      *error = QStringLiteral("cannot create %1").arg(dir);
      return false;
    }
  }

  // Gecko's policy engine reads the host's update-disable policy from here
  // before the update service starts (profile-after-change). Persistent
  // profiles also project DaliNira's persisted browser preferences into user.js.
  QString preferencesIniPath;
  if (persistent) {
    const QString candidate = QDir::cleanPath(profileDirectory_ + QStringLiteral("/../../browser-preferences.ini"));
    if (QFileInfo::exists(candidate)) preferencesIniPath = candidate;
  }
  {
    // No persistent preferences (a test's fresh profile): Off.
    if (preferencesIniPath.isEmpty()) {
      standardFonts_ = StandardFontsResult{};
      standardFonts_.root = config.standardFontsRoot;
    } else {
      standardFonts_ = prepareStandardFonts(config.standardFontsRoot, run, standardFontsInputsFor(preferencesIniPath));
    }
    config.standardFontsConfFile = standardFonts_.confFile;
    qCInfo(lcGeckoHost).noquote() << "standard fonts:" << standardFontsStateName(standardFonts_.state)
                                  << standardFonts_.root;
  }
  QByteArray userJs;
  if (!preferencesIniPath.isEmpty()) {
    const QSettings appSettings;
    const bool proxyConfigured =
        environmentHasProxy(QProcessEnvironment::systemEnvironment()) || iniHasProxy(preferencesIniPath);
    userJs = buildUserJs(config.runtime.updatePolicyFile, preferencesIniPath, &appSettings, proxyConfigured);
  } else {
    userJs = buildUserJs(config.runtime.updatePolicyFile);
  }
  if (!writeUserJs(profileDirectory_, userJs, error)) return false;

  const QString log = config.logFile.isEmpty() ? run + QStringLiteral("/host-output.log") : config.logFile;
  const int logFd = ::open(QFile::encodeName(log).constData(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (logFd < 0) {
    *error = QStringLiteral("cannot create the host log %1").arg(log);
    return false;
  }
  ::close(logFd);

  const QProcessEnvironment env = environmentFor(QProcessEnvironment::systemEnvironment(), config, home, error);
  if (env.isEmpty()) return false;
  process_.setProcessEnvironment(env);
  process_.setProgram(config.runtime.executable);
  process_.setArguments(argumentsFor(config, profileDirectory_));
  process_.setWorkingDirectory(run);
  process_.setProcessChannelMode(QProcess::MergedChannels);
  process_.setStandardOutputFile(log);
  process_.setStandardInputFile(QProcess::nullDevice());
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  process_.setUnixProcessParameters(QProcess::UnixProcessFlag::CloseFileDescriptors |
                                    QProcess::UnixProcessFlag::ResetSignalHandlers);
#endif
  // The host never outlives this process, even if it is SIGKILLed: the
  // parent-death signal, checked against a parent that already exited
  // before prctl ran. No core files (a Gecko core dump costs gigabytes).
  const pid_t parent = ::getpid();
  process_.setChildProcessModifier([parent] {
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
    markChildDescriptorsCloseOnExec();
#endif
    ::prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (::getppid() != parent) ::_exit(127);
    const rlimit noCore{0, 0};
    ::setrlimit(RLIMIT_CORE, &noCore);
  });
  stopping_ = false;
  process_.start();
  if (!process_.waitForStarted(10000)) {
    *error = process_.errorString();
    return false;
  }
  pid_ = process_.processId();
  qCDebug(lcGeckoHost) << "started host" << pid_ << "in" << run;
  return true;
}

void GeckoHostProcess::admitPeer(GeckoIpcServer &ipc) const { ipc.setExpectedPeerPid(pid()); }

QList<GeckoHostProcess::ProcessId> GeckoHostProcess::descendants() const { return descendantsOf(pid_); }

bool GeckoHostProcess::isSameProcess(const ProcessId &id) { return stillSameProcess(id); }

QList<GeckoHostProcess::ProcessId> GeckoHostProcess::descendantsOf(qint64 root) {
  const qint64 pid_ = root;  // the scan below reads the root as before
  QList<ProcessId> result;
  if (pid_ <= 0) return result;
  QHash<qint64, ProcStat> table;
  for (const QString &entry : QDir(QStringLiteral("/proc")).entryList(QDir::Dirs)) {
    bool numeric = false;
    const qint64 pid = entry.toLongLong(&numeric);
    if (!numeric) continue;
    const ProcStat stat = readStat(pid);
    if (stat.valid) table.insert(pid, stat);
  }
  QList<qint64> frontier{pid_};
  QSet<qint64> seen{pid_};
  while (!frontier.isEmpty()) {
    const qint64 parent = frontier.takeFirst();
    for (auto it = table.cbegin(); it != table.cend(); ++it) {
      if (it.value().ppid == parent && !seen.contains(it.key())) {
        seen.insert(it.key());
        frontier.append(it.key());
        result.append({it.key(), it.value().startTime});
      }
    }
  }
  return result;
}

QJsonObject GeckoHostProcess::stop(int graceMs) {
  stopping_ = true;
  const QList<ProcessId> tree = descendants();
  QJsonArray treePids;
  for (const ProcessId &id : tree) treePids.append(id.pid);
  QString how = QStringLiteral("already-exited");
  if (isRunning()) {
    how = QStringLiteral("graceful");
    if (graceMs <= 0 || !process_.waitForFinished(graceMs)) {
      how = QStringLiteral("sigterm");
      signalled_ = true;
      ::kill(static_cast<pid_t>(pid_), SIGTERM);
      if (!process_.waitForFinished(5000)) {
        how = QStringLiteral("sigkill");
        ::kill(static_cast<pid_t>(pid_), SIGKILL);
        process_.waitForFinished(5000);
      }
    }
  }
  // Content processes exit by themselves once the parent's channels close.
  QElapsedTimer timer;
  timer.start();
  QList<ProcessId> leftovers;
  do {
    leftovers.clear();
    for (const ProcessId &id : tree) {
      if (stillSameProcess(id)) leftovers.append(id);
    }
    if (leftovers.isEmpty()) break;
    QThread::msleep(100);
  } while (timer.elapsed() < 10000);
  QJsonArray killed;
  for (const ProcessId &id : std::as_const(leftovers)) {
    if (stillSameProcess(id)) {
      ::kill(static_cast<pid_t>(id.pid), SIGKILL);
      killed.append(id.pid);
    }
  }
  const QJsonObject result{{"hostPid", pid_}, {"how", how}, {"descendantsAtStop", treePids}, {"leftoversKilled", killed}};
  qCDebug(lcGeckoHost) << "stopped host" << result;
  return result;
}

}  // namespace dalinira::engine
