#pragma once

#include "tor/tor_gecko_profile.h"

#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>

namespace dalinira::tor {

// Kernel-enforced network, mount, and file-descriptor jail for Tor Gecko.
//
// Architectural invariants:
// 1. Completely separate from C Tor's own network policy: C Tor may talk to the
//    Tor network (when enabled in F4), whereas Tor Gecko NEVER has direct IPv4/
//    IPv6 routes or interfaces (--unshare-user --unshare-net --unshare-ipc
//    --unshare-uts --die-with-parent).
// 2. Tor Gecko can reach the network ONLY via the verified Unix SOCKS5 socket
//    bind-mounted at /run/tor-socks/<basename>.
// 3. Before execve(), closes every file descriptor >= 3 not explicitly listed
//    in `allowlistedFds` using Linux close_range(3, ~0U, 0) (or safe /proc/self/fd
//    fallback on ENOSYS/EINVAL). Any FD-closure failure terminates the child
//    fail-closed (exit code 125) without executing the target.
// 4. Hides host /run/dbus, /run/user, /run/systemd/resolve, normal DaliNira
//    profiles, and Lang password vault via mount namespace (--tmpfs /home,
//    --tmpfs /run, --tmpfs /tmp) and shadows /etc/resolv.conf with an empty file.
// 5. Preserves Gecko Sandbox Level 6, nested seccomp, Native Wayland, X11, and
//    existing GPU presentation when requested.
class TorNetworkJail : public QObject {
  Q_OBJECT

 public:
  static constexpr int kFailClosedFdExitCode = 125;
  static constexpr char kJailedSocksMountDir[] = "/run/tor-socks";
  static constexpr char kJailedIpcMountDir[] = "/run/dng-ipc";
  static constexpr char kJailedRuntimeDir[] = "/run/tor-runtime";
  static constexpr char kJailedWaylandSocketPath[] = "/run/dng-wayland/wayland-0";

  enum class DisplayMode {
    Headless,
    NativeWayland,
    X11,
  };

  struct Config {
    QString bwrapBinaryPath = QStringLiteral("/usr/bin/bwrap");
    // Host-side verified Tor SOCKS5 Unix socket (must exist, operator-owned 0600
    // inside operator-owned 0700 dir). Refused if missing or unsafe!
    QString torSocksSocketPath;
    // Dedicated private 0700 Tor run directory (contains tor-home, tor-tmp,
    // empty resolv.conf, and optional exports).
    QString torRunDirectory;
    // Dedicated private 0700 Tor Gecko profile directory (must be disjoint from
    // forbiddenNormalDirectories).
    QString torProfileDirectory;
    QStringList forbiddenNormalDirectories;

    // Optional Gecko IPC socket directory (0700, operator-owned) to bind at /run/dng-ipc.
    QString geckoIpcDirectory;
    QString geckoIpcSocketName;
    QString geckoIpcTokenFileName;

    // Read-only mounts required to run Gecko ESR + DaliNira gecko-host app.
    QString geckoRuntimeDirectory;
    QString geckoHostAppDirectory;
    // Optional bundled standard font directory (<root>/fonts, fonts.conf.in, MANIFEST.sha256)
    // to prevent Arch/CachyOS host font enumeration when GfxInfoBase font-visibility is
    // unsupported on non-Ubuntu/Fedora /etc/os-release.
    QString standardFontsRoot;

    // Display & GPU presentation (preserves DaliNira Wayland/X11/GPU architecture).
    DisplayMode displayMode = DisplayMode::Headless;
    QString waylandSocketPath;     // Required for NativeWayland
    QString x11Display;            // Required for X11 (e.g. ":0" or ":99"; TCP refused)
    QString x11AuthorityPath;      // Optional XAUTHORITY file for X11 (mounted read-only)
    bool enableGpu = false;        // Exposes /dev/dri + verified Mesa/Vulkan env when true

    // Explicit allowlist of file descriptors >= 3 to preserve across execve().
    // Default empty: close_range(3, ~0U, 0) closes ALL non-stdio descriptors.
    QVector<int> allowlistedFds;

    // Optional isolation probe override for unit tests; defaults to
    // probeLinuxNetworkIsolation().
    std::function<bool(QString *reason)> isolationProbe;

    // Optional test-only diagnostic artifact mount & initial URL (unused in normal mode).
    QString startUrl;
    QString artifactsDirectory;
    QString diagLabel;

    // Test-only hook to verify fail-closed exit(125) when FD closure fails.
    bool forceCloseRangeFailureForTest = false;
  };

  explicit TorNetworkJail(QObject *parent = nullptr);
  ~TorNetworkJail() override;

  // Validates /usr/bin/bwrap (regular, executable, root-owned, non-symlink,
  // non-group/world-writable).
  static bool validateBwrapBinary(const QString &path, QString *error = nullptr);

  // Validates a Unix display string for X11 (":<N>" or ":<N>.<S>", no TCP host)
  // and extracts the numeric display number.
  static bool parseLocalX11Display(const QString &display, int *displayNumberOut, QString *error = nullptr);

  // Async-signal-safe FD sweep using Linux close_range() across every interval
  // outside `sortedAllowFds` (all >= 3), with /proc/self/fd fallback on ENOSYS/EINVAL.
  // Returns false on any error so callers fail-closed (::_exit(125)).
  static bool closeUnlistedFileDescriptors(const int *sortedAllowFds, size_t allowCount,
                                           bool forceFailure = false);

  // Validates all prerequisites (isolation probe, bwrap binary, SOCKS socket,
  // disjoint 0700 directories, display config) and computes the bwrap argument
  // list + jailed SOCKS socket path. Does not spawn a process.
  static bool buildBwrapArguments(const Config &config,
                                  const QString &targetExecutable,
                                  const QStringList &targetArguments,
                                  const QString &emptyResolvConfPath,
                                  QStringList *bwrapArgsOut,
                                  QString *jailedSocksPathOut,
                                  QString *error = nullptr);

  // Launches an arbitrary command inside the validated TorNetworkJail.
  bool startCommand(const Config &config,
                    const QString &targetExecutable,
                    const QStringList &targetArguments,
                    QString *jailedSocksPathOut = nullptr,
                    QString *error = nullptr);

  // Prepares the isolated Tor Gecko profile (`user.js`) and launches Gecko ESR
  // inside TorNetworkJail. Refuses launch if any isolation prerequisite fails.
  bool startTorGecko(const Config &config,
                     const TorGeckoProfileConfig &profileConfig,
                     const QString &geckoExecutable,
                     const QStringList &geckoArguments,
                     QString *error = nullptr);

  bool isRunning() const;
  qint64 pid() const { return pid_; }
  int lastExitCode() const { return lastExitCode_; }
  QProcess::ExitStatus lastExitStatus() const { return lastExitStatus_; }
  QByteArray readAllOutput();
  bool waitForFinished(int timeoutMs = 15000);
  void stop(int graceMs = 2000);

 signals:
  void started(qint64 pid);
  void exited(int exitCode, QProcess::ExitStatus status);

 private:
  QProcess process_;
  qint64 pid_ = 0;
  int lastExitCode_ = -1;
  QProcess::ExitStatus lastExitStatus_ = QProcess::NormalExit;
  QByteArray bufferedOutput_;
  bool stopping_ = false;
};

}  // namespace dalinira::tor
