#pragma once

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>

#include "core/privacy_defaults.h"
#include "engine/gecko/gecko_runtime.h"

class QSettings;

namespace dalinira::engine {

class GeckoIpcServer;

// Launches the DaliNira Gecko Host (the validated runtime's `firefox` running
// the host application) and owns its whole process tree. Gecko never runs
// inside DaliNira.
//
// Each launch gets a private run directory (0700): the profile, a HOME and
// XDG directories, TMPDIR and the host's output log. The fresh profile points
// Gecko's policy engine at the host's update-disable policy. The environment
// is built from an allowlist (no LD_*, GTK_MODULES, QT_* or inherited MOZ_*
// variables reach Gecko). The child dies with DaliNira (PR_SET_PDEATHSIG),
// never writes core files, and inherits no file descriptors. Only processes
// verified to descend from the launched host (pid and start time) are ever
// signalled.
class GeckoHostProcess : public QObject {
  Q_OBJECT

 public:
  enum class Display {
    // The host's window on the X11 server DaliNira uses (XWayland on
    // Wayland sessions); it is embedded through GeckoX11Embedder.
    X11,
    // No display connection and no GPU access at all (MOZ_HEADLESS and
    // MOZ_AVOID_OPENGL_ALTOGETHER): for automated tests.
    Headless,
    // Explicit sealed-fixture mode: native X11 presentation, avoiding the
    // OpenGL probe. The caller must supply a private software-only X server
    // and enforce GPU exclusion; this is not selected by product defaults.
    SoftwareX11,
    // Explicit development transport: GTK software buffers, private nested
    // compositor only. Never selected by normal display planning.
    SoftwareWaylandPrototype,
    // Explicit Stage 1 experimental GPU transport: private nested compositor
    // with Intel i915 GBM/EGL + zwp_linux_dmabuf_v1, system Mesa EGL vendor
    // pinned and NVIDIA excluded. Never selected by normal display planning.
    IntelGpuWaylandPrototype,
  };

  struct Config {
    GeckoValidatedRuntime runtime;
    QString runDirectory;  // exists, private (0700); the launch's files go here
    QString socketPath;    // GeckoIpcServer
    QString tokenFile;     // GeckoIpcServer
    Display display = Display::X11;
    QString privateWaylandDisplay;  // absolute socket, private owned directory
    // The Gecko profile to keep across launches: created private (0700), or
    // an existing private directory of this user. Empty: a fresh profile in
    // the run directory. Its user.js is DaliNira's (marked) and rewritten at
    // every launch; a user.js DaliNira did not write is left alone and the
    // launch refused, as is a profile another Gecko holds.
    QString profileDirectory;
    // The host's output; empty: <run directory>/host-output.log. Private (0600).
    QString logFile;
    // Tests only: the host accepts "test_key", which types into its focused
    // page as a keyboard would (DNG_TEST_INPUT=1). Never set by the browser.
    bool testInput = false;
    // Tests only, and only with testInput: an AMO-signed extension the host
    // installs through Gecko's signed install path (DNG_TEST_EXTENSION_XPI,
    // extensions.js; the host's allowlist still applies). An absolute,
    // canonical path of a regular ".xpi" file; anything else refuses launch.
    QString testExtensionXpi;
    // The bundled standard font set (<root>/fonts, fonts.conf.in, MANIFEST.sha256);
    // empty: none. Used only when the persistent preferences turn on the
    // switch of a supported mode: Katı (privacy/resistFingerprinting with
    // privacy/standardFontsKati) or Sıkı (ETP strict, Katı off, with
    // privacy/standardFontsSiki); see dalinira::privacy::standardFontsWanted.
    QString standardFontsRoot;
    // Set by start() (or a test) once the bundle was validated and its
    // fontconfig file written: environmentFor() then sets FONTCONFIG_FILE and
    // prepends standardFontsRoot to XDG_DATA_DIRS (the content sandbox reads
    // fonts only from <XDG_DATA_DIRS entry>/fonts).
    QString standardFontsConfFile;
  };

  enum class StandardFontsState {
    Off,                         // the governing switch is off (or no persistent preferences)
    Active,                      // the host was started with the bundled fonts only
    UnavailableUnsupportedMode,  // neither Katı nor Sıkı: Standard or Custom ETP with Katı off
    UnavailableBundleMissing     // the governing switch is on, but the bundle is unusable
  };
  struct StandardFontsResult {
    StandardFontsState state = StandardFontsState::Off;
    QString root;
    QString confFile;  // Active only
  };
  static QString standardFontsStateName(StandardFontsState state);
  // Decides and, when Active, writes <runDirectory>/fontconfig/fonts.conf
  // (dirs 0700, file 0600) from <root>/fonts.conf.in. The bundle must have
  // its root, template and every MANIFEST.sha256 entry as regular files
  // (hashes are not rechecked here).
  static StandardFontsResult prepareStandardFonts(const QString &root, const QString &runDirectory,
                                                  const dalinira::privacy::StandardFontsInputs &inputs);
  // The decision inputs start() reads from browser-preferences.ini (defaults
  // for absent keys, the legacy Katı key honoured).
  static dalinira::privacy::StandardFontsInputs standardFontsInputsFor(const QString &preferencesIniPath);
  StandardFontsResult standardFonts() const { return standardFonts_; }

  static constexpr char kUserJsMarker[] = "// Written by DaliNira for its Gecko host at every launch.\n";

  struct ProcessId {
    qint64 pid = 0;
    quint64 startTime = 0;
  };

  explicit GeckoHostProcess(QObject *parent = nullptr);
  ~GeckoHostProcess() override;

  // The lifecycle a GeckoSession relies on. Virtual so that a host launched
  // inside a sandbox launcher (TorJailedGeckoHost: bwrap) keeps the same
  // contract; this class is the direct, unsandboxed launch.
  virtual bool start(const Config &config, QString *error);
  virtual qint64 pid() const { return pid_; }
  virtual bool isRunning() const { return process_.state() != QProcess::NotRunning; }
  // Whether stop() had to signal the host (SIGTERM, SIGKILL) itself.
  virtual bool wasSignalled() const { return signalled_; }
  QString profileDirectory() const { return profileDirectory_; }

  // Processes descending from the host right now.
  virtual QList<ProcessId> descendants() const;
  // Verified descendants of `root` (pid and start time), from /proc.
  static QList<ProcessId> descendantsOf(qint64 root);
  // Whether `id` is still that process (same start time, not a zombie).
  static bool isSameProcess(const ProcessId &id);

  // Waits up to `graceMs` for the host to exit (after an IPC shutdown), then
  // SIGTERM, then SIGKILL; finally SIGKILLs any verified descendant left.
  virtual QJsonObject stop(int graceMs);

  // Which connecting process the session's IPC server may accept as this
  // host: here exactly the launched process.
  virtual void admitPeer(GeckoIpcServer &ipc) const;

  // The host's environment: an allowlist of `system` plus the launch's own
  // settings. Empty with `error` set when the display is unusable.
  static QProcessEnvironment environmentFor(const QProcessEnvironment &system, const Config &config,
                                            const QString &homeDirectory, QString *error);
  // Whether a GPU selection variable of the session (glvnd vendor, Vulkan
  // driver, PRIME offload, CUDA devices) may pass to the host with this
  // value: only values that choose among the system's installed drivers.
  static bool gpuSelectionAllowed(const QString &name, const QString &value);
  static QStringList argumentsFor(const Config &config, const QString &profileDirectory);
  // Builds DaliNira's user.js preference lines from the update policy path and
  // persisted browser/application settings. When `proxyConfigured` is true, DoH
  // (network.trr.mode) is kept off (5) so DNS never bypasses the proxy.
  static QByteArray buildUserJs(const QString &updatePolicyFile,
                                const QString &preferencesIniPath = QString(),
                                const QSettings *appSettings = nullptr,
                                bool proxyConfigured = false);
  // Single-source-of-truth projection of live-applicable Gecko preferences
  // (excludes restart-only SpiderMonkey JIT flags). Used both by buildUserJs()
  // and live `set_preferences` updates so startup and runtime never diverge.
  static QJsonObject livePreferencesFor(const QString &preferencesIniPath,
                                        const QSettings *appSettings = nullptr,
                                        bool proxyConfigured = false);

 signals:
  void exited(int exitCode, QProcess::ExitStatus status);

 protected:
  // For a subclass's own start(): the profile it launched with.
  void setProfileDirectory(const QString &directory) { profileDirectory_ = directory; }

 private:
  QProcess process_;
  QString profileDirectory_;
  qint64 pid_ = 0;
  bool stopping_ = false;
  bool signalled_ = false;
  StandardFontsResult standardFonts_;
};

}  // namespace dalinira::engine
