#include "tor/tor_network_jail.h"
#include "tor/tor_session_manager.h"
#include "tor/torrc_writer.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef SYS_close_range
#if defined(__x86_64__)
#define SYS_close_range 436
#elif defined(__aarch64__)
#define SYS_close_range 436
#endif
#endif

namespace dalinira::tor {

namespace {

bool ensureOwnedPrivateDir(const QString &path, QString *error) {
  if (!isSafeTorPath(path, error)) return false;
  const QByteArray enc = QFile::encodeName(path);
  struct stat st {};
  if (::lstat(enc.constData(), &st) != 0) {
    if (errno != ENOENT) {
      if (error) *error = QStringLiteral("cannot stat private directory %1").arg(path);
      return false;
    }
    if (::mkdir(enc.constData(), 0700) != 0 || ::chmod(enc.constData(), 0700) != 0) {
      if (error) *error = QStringLiteral("cannot create 0700 directory %1").arg(path);
      return false;
    }
    if (::lstat(enc.constData(), &st) != 0) return false;
  }
  if (!S_ISDIR(st.st_mode) || st.st_uid != ::getuid() || (st.st_mode & 0777) != 0700) {
    if (error) *error = QStringLiteral("directory must be operator-owned 0700 (symlink refused): %1").arg(path);
    return false;
  }
  return true;
}

bool verifyOwnedPrivateUnixSocket(const QString &socketPath, const char *label, QString *error) {
  if (!isSafeUnixSocketPath(socketPath, error)) return false;
  const QString parentDir = QFileInfo(socketPath).absolutePath();
  struct stat pst {};
  if (::lstat(QFile::encodeName(parentDir).constData(), &pst) != 0 || !S_ISDIR(pst.st_mode) ||
      pst.st_uid != ::getuid() || (pst.st_mode & 0777) != 0700) {
    if (error) *error = QStringLiteral("%1 parent directory must be operator-owned 0700").arg(QString::fromLatin1(label));
    return false;
  }
  struct stat sst {};
  if (::lstat(QFile::encodeName(socketPath).constData(), &sst) != 0 || !S_ISSOCK(sst.st_mode) ||
      sst.st_uid != ::getuid() || (sst.st_mode & 0077) != 0) {
    if (error) *error = QStringLiteral("%1 must be an existing operator-owned 0600 Unix socket: %2")
                            .arg(QString::fromLatin1(label), socketPath);
    return false;
  }
  return true;
}

bool writeEmptyResolvConf(const QString &path, QString *error) {
  const QByteArray enc = QFile::encodeName(path);
  ::unlink(enc.constData());
  const int fd = ::open(enc.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0444);
  if (fd < 0) {
    if (error) *error = QStringLiteral("cannot create empty jailed resolv.conf: %1").arg(path);
    return false;
  }
  const char banner[] = "# DaliNira TorNetworkJail: direct OS DNS disabled\n";
  const ssize_t n = ::write(fd, banner, sizeof(banner) - 1);
  ::fchmod(fd, 0444);
  const int rc = ::close(fd);
  if (n != static_cast<ssize_t>(sizeof(banner) - 1) || rc != 0) {
    ::unlink(enc.constData());
    if (error) *error = QStringLiteral("failed to write empty jailed resolv.conf");
    return false;
  }
  return true;
}

bool fdInSortedList(int fd, const int *sorted, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    if (sorted[i] == fd) return true;
    if (sorted[i] > fd) return false;
  }
  return false;
}

// Async-signal-safe integer parser for /proc/self/fd entries.
bool parseNonNegativeInt(const char *s, int *out) {
  if (!s || *s == '\0') return false;
  unsigned long val = 0;
  for (const char *p = s; *p; ++p) {
    if (*p < '0' || *p > '9') return false;
    val = val * 10 + static_cast<unsigned long>(*p - '0');
    if (val > static_cast<unsigned long>(std::numeric_limits<int>::max())) return false;
  }
  *out = static_cast<int>(val);
  return true;
}

// Fallback when SYS_close_range returns ENOSYS/EINVAL.
bool closeUnlistedViaProcFd(const int *sortedAllowFds, size_t allowCount) {
  DIR *dir = ::opendir("/proc/self/fd");
  if (!dir) return false;
  const int dirFd = ::dirfd(dir);
  bool ok = true;
  while (struct dirent *ent = ::readdir(dir)) {
    int fd = -1;
    if (!parseNonNegativeInt(ent->d_name, &fd)) continue;
    if (fd < 3 || fd == dirFd) continue;
    if (fdInSortedList(fd, sortedAllowFds, allowCount)) continue;
    if (::close(fd) != 0 && errno != EBADF) {
      ok = false;
    }
  }
  if (::closedir(dir) != 0) ok = false;
  return ok;
}

bool isRootOwnedReadableFile(const QString &path) {
  struct stat st {};
  if (::lstat(QFile::encodeName(path).constData(), &st) != 0) return false;
  return S_ISREG(st.st_mode) && st.st_uid == 0 && (st.st_mode & (S_IWGRP | S_IWOTH)) == 0;
}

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

bool prepareJailedStandardFontsConf(const QString &fontsRoot, const QString &torRunDir,
                                    QString *confPathOut, QString *error) {
  if (!isSafeTorPath(fontsRoot, error)) return false;
  const QString templatePath = fontsRoot + QStringLiteral("/fonts.conf.in");
  const QString fontsDir = fontsRoot + QStringLiteral("/fonts");
  struct stat st {};
  if (::stat(QFile::encodeName(fontsDir).constData(), &st) != 0 || !S_ISDIR(st.st_mode) ||
      ::stat(QFile::encodeName(templatePath).constData(), &st) != 0 || !S_ISREG(st.st_mode)) {
    if (error) *error = QStringLiteral("invalid standardFontsRoot bundle: %1").arg(fontsRoot);
    return false;
  }
  const QString fcDir = torRunDir + QStringLiteral("/fontconfig");
  const QString fcCache = fcDir + QStringLiteral("/cache");
  if (!ensureOwnedPrivateDir(fcDir, error) || !ensureOwnedPrivateDir(fcCache, error)) return false;

  QFile tmpl(templatePath);
  if (!tmpl.open(QIODevice::ReadOnly)) {
    if (error) *error = QStringLiteral("cannot read standard fonts template: %1").arg(templatePath);
    return false;
  }
  QString conf = QString::fromUtf8(tmpl.readAll());
  conf.replace(QStringLiteral("@DALINIRA_STANDARD_FONTS_DIR@"), xmlEscaped(fontsDir));
  conf.replace(QStringLiteral("@DALINIRA_STANDARD_FONTS_CACHE@"), xmlEscaped(fcCache));

  const QString confPath = fcDir + QStringLiteral("/fonts.conf");
  const QByteArray enc = QFile::encodeName(confPath);
  ::unlink(enc.constData());
  const int fd = ::open(enc.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  const QByteArray data = conf.toUtf8();
  const bool ok = fd >= 0 && ::write(fd, data.constData(), static_cast<size_t>(data.size())) == data.size();
  if (fd >= 0) {
    ::fchmod(fd, 0600);
    ::close(fd);
  }
  if (!ok) {
    ::unlink(enc.constData());
    if (error) *error = QStringLiteral("cannot write jailed standard fonts.conf");
    return false;
  }
  if (confPathOut) *confPathOut = confPath;
  return true;
}

}  // namespace

TorNetworkJail::TorNetworkJail(QObject *parent) : QObject(parent) {
  process_.setProcessChannelMode(QProcess::MergedChannels);
  connect(&process_, &QProcess::readyReadStandardOutput, this, [this] {
    bufferedOutput_.append(process_.readAllStandardOutput());
    if (bufferedOutput_.size() > 2 * 1024 * 1024) {
      bufferedOutput_ = bufferedOutput_.right(1024 * 1024);
    }
  });
  connect(&process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
    bufferedOutput_.append(process_.readAllStandardOutput());
    lastExitCode_ = code;
    lastExitStatus_ = status;
    pid_ = 0;
    emit exited(code, status);
  });
}

TorNetworkJail::~TorNetworkJail() {
  if (isRunning()) stop(1000);
}

bool TorNetworkJail::validateBwrapBinary(const QString &path, QString *error) {
  if (!isSafeTorPath(path, error)) return false;
  struct stat st {};
  const QByteArray enc = QFile::encodeName(path);
  if (::lstat(enc.constData(), &st) != 0) {
    if (error) *error = QStringLiteral("bwrap binary not found: %1").arg(path);
    return false;
  }
  if (!S_ISREG(st.st_mode)) {
    if (error) *error = QStringLiteral("bwrap binary must be a regular file (symlink refused): %1").arg(path);
    return false;
  }
  if (st.st_uid != 0) {
    if (error) *error = QStringLiteral("bwrap binary must be owned by root (uid 0): %1").arg(path);
    return false;
  }
  if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
    if (error) *error = QStringLiteral("bwrap binary must not be group/world writable: %1").arg(path);
    return false;
  }
  if (::access(enc.constData(), X_OK) != 0) {
    if (error) *error = QStringLiteral("bwrap binary is not executable: %1").arg(path);
    return false;
  }
  return true;
}

bool TorNetworkJail::parseLocalX11Display(const QString &display, int *displayNumberOut, QString *error) {
  static const QRegularExpression kLocalDisplay(QStringLiteral(R"(\A:([0-9]{1,4})(?:\.[0-9]{1,2})?\z)"));
  const auto match = kLocalDisplay.match(display.trimmed());
  if (!match.hasMatch()) {
    if (error) *error = QStringLiteral("X11 DISPLAY must be a local Unix display (:<N>), TCP hosts refused: %1").arg(display);
    return false;
  }
  bool ok = false;
  const int num = match.captured(1).toInt(&ok);
  if (!ok || num < 0 || num > 9999) {
    if (error) *error = QStringLiteral("invalid X11 display number: %1").arg(display);
    return false;
  }
  if (displayNumberOut) *displayNumberOut = num;
  return true;
}

bool TorNetworkJail::closeUnlistedFileDescriptors(const int *sortedAllowFds, size_t allowCount, bool forceFailure) {
  if (forceFailure) return false;

#ifdef SYS_close_range
  auto invokeCloseRange = [](unsigned int lo, unsigned int hi, bool *needFallback) -> bool {
    if (lo > hi) return true;
    const long rc = ::syscall(SYS_close_range, lo, hi, 0U);
    if (rc == 0) return true;
    if (errno == ENOSYS || errno == EINVAL) {
      *needFallback = true;
      return false;
    }
    return false;
  };

  bool needFallback = false;
  unsigned int cursor = 3U;
  for (size_t i = 0; i < allowCount; ++i) {
    const int keep = sortedAllowFds[i];
    if (keep < 3) continue;
    const unsigned int ukeep = static_cast<unsigned int>(keep);
    if (ukeep > cursor) {
      if (!invokeCloseRange(cursor, ukeep - 1U, &needFallback)) {
        if (needFallback) return closeUnlistedViaProcFd(sortedAllowFds, allowCount);
        return false;
      }
    }
    if (ukeep == std::numeric_limits<unsigned int>::max()) {
      return true;
    }
    cursor = ukeep + 1U;
  }
  if (!invokeCloseRange(cursor, ~0U, &needFallback)) {
    if (needFallback) return closeUnlistedViaProcFd(sortedAllowFds, allowCount);
    return false;
  }
  return true;
#else
  return closeUnlistedViaProcFd(sortedAllowFds, allowCount);
#endif
}

bool TorNetworkJail::buildBwrapArguments(const Config &config,
                                         const QString &targetExecutable,
                                         const QStringList &targetArguments,
                                         const QString &emptyResolvConfPath,
                                         QStringList *bwrapArgsOut,
                                         QString *jailedSocksPathOut,
                                         QString *error) {
  // 1. Fail-closed if Linux kernel network/user/mount namespaces are unavailable.
  QString isoReason;
  const bool isolated = config.isolationProbe ? config.isolationProbe(&isoReason)
                                              : probeLinuxNetworkIsolation(&isoReason);
  if (!isolated) {
    if (error) *error = isoReason.isEmpty() ? QStringLiteral("kernel network isolation unavailable") : isoReason;
    return false;
  }

  // 2. Validate bwrap, target executable, SOCKS socket, and disjoint private dirs.
  if (!validateBwrapBinary(config.bwrapBinaryPath, error)) return false;
  if (!isSafeTorPath(targetExecutable, error)) return false;
  if (!verifyOwnedPrivateUnixSocket(config.torSocksSocketPath, "Tor SOCKS5 socket", error)) return false;
  if (!isSafeTorPath(config.torRunDirectory, error)) return false;
  if (!isSafeTorPath(config.torProfileDirectory, error)) return false;
  if (!isSafeTorPath(emptyResolvConfPath, error)) return false;

  for (const QString &forbidden : config.forbiddenNormalDirectories) {
    if (forbidden.isEmpty()) continue;
    if (!areDisjointDirectories(config.torProfileDirectory, forbidden) ||
        !areDisjointDirectories(config.torRunDirectory, forbidden)) {
      if (error) {
        *error = QStringLiteral("Tor jail directories overlap normal DaliNira directory: %1").arg(forbidden);
      }
      return false;
    }
  }

  const QString socksName = QFileInfo(config.torSocksSocketPath).fileName();
  const QString jailedSocksPath = QString::fromLatin1(kJailedSocksMountDir) + QLatin1Char('/') + socksName;
  if (!isSafeUnixSocketPath(jailedSocksPath, error)) return false;

  // 3. Build strict bwrap isolation arguments (no host net, no host D-Bus,
  //    no host /run/user, no host /home, no host /etc/resolv.conf).
  QStringList args;
  args << QStringLiteral("--unshare-user")
       << QStringLiteral("--unshare-net")
       << QStringLiteral("--unshare-ipc")
       << QStringLiteral("--unshare-uts")
       << QStringLiteral("--unshare-cgroup-try")
       << QStringLiteral("--die-with-parent")
       << QStringLiteral("--new-session")
       << QStringLiteral("--clearenv");

  // Minimal read-only OS root + empty /etc/resolv.conf shadow.
  args << QStringLiteral("--ro-bind") << QStringLiteral("/usr") << QStringLiteral("/usr")
       << QStringLiteral("--symlink") << QStringLiteral("usr/bin") << QStringLiteral("/bin")
       << QStringLiteral("--symlink") << QStringLiteral("usr/bin") << QStringLiteral("/sbin")
       << QStringLiteral("--symlink") << QStringLiteral("usr/lib") << QStringLiteral("/lib")
       << QStringLiteral("--symlink") << QStringLiteral("usr/lib") << QStringLiteral("/lib64")
       << QStringLiteral("--ro-bind") << QStringLiteral("/etc") << QStringLiteral("/etc")
       << QStringLiteral("--ro-bind") << emptyResolvConfPath << QStringLiteral("/etc/resolv.conf")
       << QStringLiteral("--ro-bind") << QStringLiteral("/sys") << QStringLiteral("/sys")
       << QStringLiteral("--proc") << QStringLiteral("/proc")
       << QStringLiteral("--dev") << QStringLiteral("/dev")
       << QStringLiteral("--tmpfs") << QStringLiteral("/tmp")
       << QStringLiteral("--tmpfs") << QStringLiteral("/run")
       << QStringLiteral("--tmpfs") << QStringLiteral("/var")
       << QStringLiteral("--dir") << QStringLiteral("/var/tmp")
       << QStringLiteral("--symlink") << QStringLiteral("../run") << QStringLiteral("/var/run")
       << QStringLiteral("--tmpfs") << QStringLiteral("/home")
       << QStringLiteral("--dir") << QString::fromLatin1(kJailedRuntimeDir);

  if (QFileInfo::exists(QStringLiteral("/var/cache/fontconfig"))) {
    args << QStringLiteral("--ro-bind") << QStringLiteral("/var/cache/fontconfig")
         << QStringLiteral("/var/cache/fontconfig");
  }
  if (QFileInfo::exists(QStringLiteral("/var/lib/dbus/machine-id"))) {
    args << QStringLiteral("--ro-bind") << QStringLiteral("/var/lib/dbus/machine-id")
         << QStringLiteral("/var/lib/dbus/machine-id");
  }

  // Tor's run directory also holds the control socket and configuration.
  // Expose only the validated SOCKS5 endpoint to the jail.
  args << QStringLiteral("--dir") << QString::fromLatin1(kJailedSocksMountDir)
       << QStringLiteral("--ro-bind") << config.torSocksSocketPath << jailedSocksPath;

  // Bind-mount Tor run directory and Tor profile directory.
  args << QStringLiteral("--bind") << config.torRunDirectory << config.torRunDirectory;
  if (areDisjointDirectories(config.torProfileDirectory, config.torRunDirectory)) {
    args << QStringLiteral("--bind") << config.torProfileDirectory << config.torProfileDirectory;
  }

  // Optional read-only mounts for Gecko runtime & DaliNira host app.
  if (!config.geckoRuntimeDirectory.isEmpty()) {
    if (!isSafeTorPath(config.geckoRuntimeDirectory, error)) return false;
    args << QStringLiteral("--ro-bind") << config.geckoRuntimeDirectory << config.geckoRuntimeDirectory;
  }
  if (!config.geckoHostAppDirectory.isEmpty()) {
    if (!isSafeTorPath(config.geckoHostAppDirectory, error)) return false;
    args << QStringLiteral("--ro-bind") << config.geckoHostAppDirectory << config.geckoHostAppDirectory;
  }
  if (!config.standardFontsRoot.isEmpty()) {
    if (!isSafeTorPath(config.standardFontsRoot, error)) return false;
    args << QStringLiteral("--ro-bind") << config.standardFontsRoot << config.standardFontsRoot;
  }

  // Optional private Gecko IPC socket directory (0700, operator-owned).
  if (!config.geckoIpcDirectory.isEmpty()) {
    struct stat ist {};
    if (!isSafeTorPath(config.geckoIpcDirectory, error) ||
        ::lstat(QFile::encodeName(config.geckoIpcDirectory).constData(), &ist) != 0 ||
        !S_ISDIR(ist.st_mode) || ist.st_uid != ::getuid() || (ist.st_mode & 0777) != 0700) {
      if (error) *error = QStringLiteral("geckoIpcDirectory must be an operator-owned 0700 directory");
      return false;
    }
    args << QStringLiteral("--bind") << config.geckoIpcDirectory << QString::fromLatin1(kJailedIpcMountDir);
  }

  // Sanitized environment inside jail (explicitly NO DBUS_SESSION_BUS_ADDRESS,
  // NO http_proxy/https_proxy/all_proxy, NO LD_*, NO QT_*).
  const QString jailedHome = config.torRunDirectory + QStringLiteral("/home");
  const QString jailedTmp = config.torRunDirectory + QStringLiteral("/tmp");
  args << QStringLiteral("--setenv") << QStringLiteral("PATH") << QStringLiteral("/usr/bin:/bin")
       << QStringLiteral("--setenv") << QStringLiteral("LANG") << QStringLiteral("C.UTF-8")
       << QStringLiteral("--setenv") << QStringLiteral("TZ") << QStringLiteral("UTC")
       << QStringLiteral("--setenv") << QStringLiteral("HOME") << jailedHome
       << QStringLiteral("--setenv") << QStringLiteral("XDG_CONFIG_HOME") << (jailedHome + QStringLiteral("/.config"))
       << QStringLiteral("--setenv") << QStringLiteral("XDG_CACHE_HOME") << (jailedHome + QStringLiteral("/.cache"))
       << QStringLiteral("--setenv") << QStringLiteral("XDG_DATA_HOME") << (jailedHome + QStringLiteral("/.local/share"))
       << QStringLiteral("--setenv") << QStringLiteral("XDG_STATE_HOME") << (jailedHome + QStringLiteral("/.local/state"))
       << QStringLiteral("--setenv") << QStringLiteral("XDG_RUNTIME_DIR") << QString::fromLatin1(kJailedRuntimeDir)
       << QStringLiteral("--setenv") << QStringLiteral("TMPDIR") << jailedTmp
       << QStringLiteral("--setenv") << QStringLiteral("NO_AT_BRIDGE") << QStringLiteral("1")
       << QStringLiteral("--setenv") << QStringLiteral("MOZ_CRASHREPORTER_DISABLE") << QStringLiteral("1")
       << QStringLiteral("--setenv") << QStringLiteral("MOZ_DISABLE_UPDATE_PROCESSING") << QStringLiteral("1")
       << QStringLiteral("--setenv") << QStringLiteral("MOZ_GDB_SLEEP") << QStringLiteral("0")
       << QStringLiteral("--setenv") << QStringLiteral("DNG_START_URL")
       << (config.startUrl.isEmpty() ? QStringLiteral("about:blank") : config.startUrl)
       << QStringLiteral("--setenv") << QStringLiteral("DNG_TOR_JAILED") << QStringLiteral("1");

  if (!config.artifactsDirectory.isEmpty()) {
    if (!isSafeTorPath(config.artifactsDirectory, error)) return false;
    args << QStringLiteral("--bind") << config.artifactsDirectory << config.artifactsDirectory
         << QStringLiteral("--setenv") << QStringLiteral("DNG_ARTIFACTS") << config.artifactsDirectory;
    if (!config.diagLabel.isEmpty()) {
      args << QStringLiteral("--setenv") << QStringLiteral("DNG_DIAG_LABEL") << config.diagLabel;
    }
  }

  if (!config.standardFontsRoot.isEmpty()) {
    const QString confPath = config.torRunDirectory + QStringLiteral("/fontconfig/fonts.conf");
    args << QStringLiteral("--setenv") << QStringLiteral("FONTCONFIG_FILE") << confPath
         << QStringLiteral("--setenv") << QStringLiteral("XDG_DATA_DIRS")
         << (config.standardFontsRoot + QStringLiteral(":/usr/local/share:/usr/share"));
  }

  if (!config.geckoIpcDirectory.isEmpty() && !config.geckoIpcSocketName.isEmpty()) {
    args << QStringLiteral("--setenv") << QStringLiteral("DNG_IPC_SOCKET")
         << (QString::fromLatin1(kJailedIpcMountDir) + QLatin1Char('/') + config.geckoIpcSocketName);
  }
  if (!config.geckoIpcDirectory.isEmpty() && !config.geckoIpcTokenFileName.isEmpty()) {
    args << QStringLiteral("--setenv") << QStringLiteral("DNG_IPC_TOKEN_FILE")
         << (QString::fromLatin1(kJailedIpcMountDir) + QLatin1Char('/') + config.geckoIpcTokenFileName);
  }

  // Display & GPU presentation preservation (Headless / NativeWayland / X11).
  if (config.displayMode == DisplayMode::Headless) {
    args << QStringLiteral("--setenv") << QStringLiteral("MOZ_HEADLESS") << QStringLiteral("1")
         << QStringLiteral("--setenv") << QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER") << QStringLiteral("1");
  } else if (config.displayMode == DisplayMode::NativeWayland) {
    if (!verifyOwnedPrivateUnixSocket(config.waylandSocketPath, "Wayland display socket", error)) return false;
    args << QStringLiteral("--dir") << QStringLiteral("/run/dng-wayland")
         << QStringLiteral("--bind") << config.waylandSocketPath << QString::fromLatin1(kJailedWaylandSocketPath)
         << QStringLiteral("--setenv") << QStringLiteral("WAYLAND_DISPLAY") << QString::fromLatin1(kJailedWaylandSocketPath)
         << QStringLiteral("--setenv") << QStringLiteral("GDK_BACKEND") << QStringLiteral("wayland")
         << QStringLiteral("--setenv") << QStringLiteral("MOZ_ENABLE_WAYLAND") << QStringLiteral("1")
         << QStringLiteral("--setenv") << QStringLiteral("MOZ_GTK_TITLEBAR_DECORATION") << QStringLiteral("none")
         << QStringLiteral("--setenv") << QStringLiteral("GTK_CSD") << QStringLiteral("0");
    if (config.enableGpu) {
      if (QFileInfo::exists(QStringLiteral("/dev/dri"))) {
        args << QStringLiteral("--dev-bind") << QStringLiteral("/dev/dri") << QStringLiteral("/dev/dri");
      }
      const QString mesaManifest = QStringLiteral("/usr/share/glvnd/egl_vendor.d/50_mesa.json");
      if (isRootOwnedReadableFile(mesaManifest)) {
        args << QStringLiteral("--setenv") << QStringLiteral("EGL_PLATFORM") << QStringLiteral("wayland")
             << QStringLiteral("--setenv") << QStringLiteral("MOZ_WEBRENDER") << QStringLiteral("1")
             << QStringLiteral("--setenv") << QStringLiteral("__EGL_VENDOR_LIBRARY_FILENAMES") << mesaManifest;
      }
    } else {
      args << QStringLiteral("--setenv") << QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER") << QStringLiteral("1");
    }
  } else {
    // X11 display: expose ONLY the local /tmp/.X11-unix/X<N> Unix socket and
    // optional read-only XAUTHORITY file (never host /tmp).
    int dispNum = -1;
    if (!parseLocalX11Display(config.x11Display, &dispNum, error)) return false;
    const QString x11Sock = QStringLiteral("/tmp/.X11-unix/X%1").arg(dispNum);
    struct stat xst {};
    if (::lstat(QFile::encodeName(x11Sock).constData(), &xst) != 0 || !S_ISSOCK(xst.st_mode)) {
      if (error) *error = QStringLiteral("X11 Unix socket does not exist: %1").arg(x11Sock);
      return false;
    }
    args << QStringLiteral("--dir") << QStringLiteral("/tmp/.X11-unix")
         << QStringLiteral("--bind") << x11Sock << x11Sock
         << QStringLiteral("--setenv") << QStringLiteral("DISPLAY") << config.x11Display.trimmed()
         << QStringLiteral("--setenv") << QStringLiteral("GDK_BACKEND") << QStringLiteral("x11")
         << QStringLiteral("--setenv") << QStringLiteral("EGL_PLATFORM") << QStringLiteral("x11");
    if (!config.x11AuthorityPath.isEmpty()) {
      if (!isSafeTorPath(config.x11AuthorityPath, error)) return false;
      const QString jailedXauth = QString::fromLatin1(kJailedRuntimeDir) + QStringLiteral("/Xauthority");
      args << QStringLiteral("--ro-bind") << config.x11AuthorityPath << jailedXauth
           << QStringLiteral("--setenv") << QStringLiteral("XAUTHORITY") << jailedXauth;
    }
    if (config.enableGpu) {
      if (QFileInfo::exists(QStringLiteral("/dev/dri"))) {
        args << QStringLiteral("--dev-bind") << QStringLiteral("/dev/dri") << QStringLiteral("/dev/dri");
      }
    } else {
      args << QStringLiteral("--setenv") << QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER") << QStringLiteral("1");
    }
  }

  args << QStringLiteral("--chdir") << config.torRunDirectory
       << QStringLiteral("--") << targetExecutable;
  args.append(targetArguments);

  if (bwrapArgsOut) *bwrapArgsOut = args;
  if (jailedSocksPathOut) *jailedSocksPathOut = jailedSocksPath;
  return true;
}

bool TorNetworkJail::startCommand(const Config &config,
                                  const QString &targetExecutable,
                                  const QStringList &targetArguments,
                                  QString *jailedSocksPathOut,
                                  QString *error) {
  if (isRunning()) {
    if (error) *error = QStringLiteral("TorNetworkJail process is already running");
    return false;
  }
  if (!ensureOwnedPrivateDir(config.torRunDirectory, error)) return false;
  if (!ensureOwnedPrivateDir(config.torProfileDirectory, error)) return false;

  const QString homeDir = config.torRunDirectory + QStringLiteral("/home");
  for (const QString &sub : {homeDir,
                             homeDir + QStringLiteral("/.config"),
                             homeDir + QStringLiteral("/.cache"),
                             homeDir + QStringLiteral("/.local"),
                             homeDir + QStringLiteral("/.local/share"),
                             homeDir + QStringLiteral("/.local/state"),
                             config.torRunDirectory + QStringLiteral("/tmp"),
                             config.torRunDirectory + QStringLiteral("/exports")}) {
    if (!ensureOwnedPrivateDir(sub, error)) return false;
  }

  const QString emptyResolv = config.torRunDirectory + QStringLiteral("/resolv.conf.empty");
  if (!writeEmptyResolvConf(emptyResolv, error)) return false;

  if (!config.standardFontsRoot.isEmpty()) {
    if (!prepareJailedStandardFontsConf(config.standardFontsRoot, config.torRunDirectory, nullptr, error)) {
      return false;
    }
  }

  QStringList bwrapArgs;
  QString jailedSocksPath;
  if (!buildBwrapArguments(config, targetExecutable, targetArguments, emptyResolv,
                           &bwrapArgs, &jailedSocksPath, error)) {
    return false;
  }

  // Sort & deduplicate explicit FD allowlist in parent (no heap work in child!).
  QVector<int> sortedAllow;
  for (int fd : config.allowlistedFds) {
    if (fd >= 3) sortedAllow.append(fd);
  }
  std::sort(sortedAllow.begin(), sortedAllow.end());
  sortedAllow.erase(std::unique(sortedAllow.begin(), sortedAllow.end()), sortedAllow.end());

  QProcessEnvironment minimalEnv;
  minimalEnv.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
  minimalEnv.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
  process_.setProcessEnvironment(minimalEnv);
  process_.setProgram(config.bwrapBinaryPath);
  process_.setArguments(bwrapArgs);
  process_.setWorkingDirectory(config.torRunDirectory);
  process_.setStandardInputFile(QProcess::nullDevice());

#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  if (sortedAllow.isEmpty()) {
    process_.setUnixProcessParameters(QProcess::UnixProcessFlag::CloseFileDescriptors |
                                      QProcess::UnixProcessFlag::ResetSignalHandlers);
  } else {
    // Preserve explicitly allowlisted IPC FDs so our close_range() sweep in
    // setChildProcessModifier() closes ONLY unlisted descriptors.
    process_.setUnixProcessParameters(QProcess::UnixProcessFlag::ResetSignalHandlers);
  }
#endif

  const pid_t parentPid = ::getpid();
  const bool forceFdFail = config.forceCloseRangeFailureForTest;
  process_.setChildProcessModifier([parentPid, sortedAllow, forceFdFail] {
    ::umask(0077);
    ::prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (::getppid() != parentPid) ::_exit(127);
    const rlimit noCore{0, 0};
    ::setrlimit(RLIMIT_CORE, &noCore);
    if (!TorNetworkJail::closeUnlistedFileDescriptors(sortedAllow.constData(),
                                                      static_cast<size_t>(sortedAllow.size()),
                                                      forceFdFail)) {
      ::_exit(TorNetworkJail::kFailClosedFdExitCode);
    }
  });

  bufferedOutput_.clear();
  lastExitCode_ = -1;
  lastExitStatus_ = QProcess::NormalExit;
  stopping_ = false;
  pid_ = 0;

  process_.start();
  if (!process_.waitForStarted(10000)) {
    if (error) *error = QStringLiteral("failed to launch TorNetworkJail (bwrap): %1").arg(process_.errorString());
    return false;
  }
  pid_ = process_.processId();
  if (jailedSocksPathOut) *jailedSocksPathOut = jailedSocksPath;
  emit started(pid_);
  return true;
}

bool TorNetworkJail::startTorGecko(const Config &config,
                                   const TorGeckoProfileConfig &profileConfig,
                                   const QString &geckoExecutable,
                                   const QStringList &geckoArguments,
                                   QString *error) {
  TorGeckoProfileConfig effectiveProfile = profileConfig;
  effectiveProfile.profileDirectory = config.torProfileDirectory;
  for (const QString &f : config.forbiddenNormalDirectories) {
    if (!effectiveProfile.forbiddenNormalDirectories.contains(f)) {
      effectiveProfile.forbiddenNormalDirectories.append(f);
    }
  }
  const QString socksName = QFileInfo(config.torSocksSocketPath).fileName();
  effectiveProfile.jailedSocksSocketPath =
      QString::fromLatin1(kJailedSocksMountDir) + QLatin1Char('/') + socksName;

  if (!prepareTorGeckoProfile(effectiveProfile, error)) return false;

  QString jailedSocks;
  return startCommand(config, geckoExecutable, geckoArguments, &jailedSocks, error);
}

bool TorNetworkJail::isRunning() const {
  return process_.state() != QProcess::NotRunning;
}

QByteArray TorNetworkJail::readAllOutput() {
  bufferedOutput_.append(process_.readAllStandardOutput());
  return bufferedOutput_;
}

bool TorNetworkJail::waitForFinished(int timeoutMs) {
  return process_.waitForFinished(timeoutMs);
}

void TorNetworkJail::stop(int graceMs) {
  stopping_ = true;
  if (!isRunning()) return;
  if (pid_ > 0) ::kill(static_cast<pid_t>(pid_), SIGTERM);
  else process_.terminate();
  if (graceMs <= 0 || !process_.waitForFinished(graceMs)) {
    if (pid_ > 0) ::kill(static_cast<pid_t>(pid_), SIGKILL);
    else process_.kill();
    process_.waitForFinished(3000);
  }
  pid_ = 0;
}

}  // namespace dalinira::tor
