#pragma once

#include <QMap>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

namespace dalinira::tor {

// Manages the lifecycle of a single C tor daemon process with strict directory
// ownership (0700), sanitized environment, PR_SET_PDEATHSIG, RLIMIT_CORE=0,
// start-time-bound PID tracking, and deterministic socket/cookie/process cleanup.
class TorProcess : public QObject {
  Q_OBJECT

 public:
  struct Config {
    // Default: system tor package (Decision D1).
    QString torBinaryPath = QStringLiteral("/usr/bin/tor");
    QString officialBundleDirectory;
    QString runDirectory;
    QString dataDirectory;

    // Fail-closed default: offline until caller explicitly enables networking.
    bool disableNetwork = true;
    bool sandbox = true;
    bool avoidDiskWrites = true;
    bool clientOnly = true;
    bool isolateSocksAuth = true;
    // Optional kernel-level network isolation (CLONE_NEWUSER | CLONE_NEWNET) for
    // strictly offline verification or sealed launches with zero external interfaces.
    bool isolateNetworkNamespace = false;
    QStringList bridgeLines;

    // Test-only: extra environment variables (only honored when allowTestEnv is true).
    bool allowTestEnv = false;
    QMap<QString, QString> testEnvironment;
  };

  struct StopReport {
    qint64 pid = 0;
    QString how;
    QList<qint64> leftoversKilled;
    bool cleanedRuntimeFiles = false;
  };

  explicit TorProcess(QObject *parent = nullptr);
  ~TorProcess() override;

  static bool validateBinaryPath(const QString &path, QString *error = nullptr);
  static bool ensurePrivateDirectory(const QString &path, QString *error = nullptr);

  bool start(const Config &config, QString *error = nullptr);
  StopReport stop(int gracefulWaitMs = 4000);

  bool isRunning() const;
  qint64 pid() const { return pid_; }
  quint64 processStartTime() const { return startTime_; }
  bool isSameProcessAlive() const;

  QString torrcPath() const { return torrcPath_; }
  QString socksSocketPath() const { return socksSocketPath_; }
  QString controlSocketPath() const { return controlSocketPath_; }
  QString cookieAuthFile() const { return cookieAuthFile_; }
  QString runDirectory() const { return runDirectory_; }

 signals:
  void started(qint64 pid);
  void exited(int exitCode, QProcess::ExitStatus status, bool expected);
  void logLine(const QString &line);

 private:
  struct ProcessId {
    qint64 pid = 0;
    quint64 startTime = 0;
  };

  QList<ProcessId> descendants() const;
  bool cleanupRuntimeArtifacts();
  void onReadyReadOutput();
  void onProcessFinished(int exitCode, QProcess::ExitStatus status);

  QProcess process_;
  QString runDirectory_;
  QString torrcPath_;
  QString socksSocketPath_;
  QString controlSocketPath_;
  QString cookieAuthFile_;

  qint64 pid_ = 0;
  quint64 startTime_ = 0;
  bool stopping_ = false;
  QByteArray logPartial_;
};

}  // namespace dalinira::tor
