#include "tor/tor_process.h"
#include "tor/torrc_writer.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QProcessEnvironment>
#include <QSet>
#include <QThread>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

namespace dalinira::tor {

namespace {

// Async-signal-safe helper used in child process before execve when
// isolateNetworkNamespace is requested.
bool writeProcFileSmall(const char *path, const char *data, size_t len) {
  const int fd = ::open(path, O_WRONLY | O_CLOEXEC);
  if (fd < 0) return false;
  const ssize_t n = ::write(fd, data, len);
  const int rc = ::close(fd);
  return n == static_cast<ssize_t>(len) && rc == 0;
}

size_t formatSingleIdMap(char *buf, size_t cap, unsigned long id) {
  // Formats "<id> <id> 1\n" without heap allocation or locale dependency.
  char digits[32];
  size_t dlen = 0;
  unsigned long v = id;
  do {
    digits[dlen++] = static_cast<char>('0' + (v % 10));
    v /= 10;
  } while (v > 0 && dlen < sizeof(digits));
  size_t pos = 0;
  auto emitNum = [&] {
    for (size_t i = dlen; i > 0 && pos < cap; --i) {
      buf[pos++] = digits[i - 1];
    }
  };
  emitNum();
  if (pos < cap) buf[pos++] = ' ';
  emitNum();
  const char suffix[] = " 1\n";
  for (size_t i = 0; i < 3 && pos < cap; ++i) buf[pos++] = suffix[i];
  return pos;
}

struct ProcStat {
  qint64 ppid = 0;
  quint64 startTime = 0;
  bool zombie = false;
  bool valid = false;
};

ProcStat readProcStat(qint64 pid) {
  ProcStat out;
  if (pid <= 0) return out;
  QFile f(QStringLiteral("/proc/%1/stat").arg(pid));
  if (!f.open(QIODevice::ReadOnly)) return out;
  const QByteArray data = f.readAll();
  const qsizetype close = data.lastIndexOf(')');
  if (close < 0) return out;
  const QList<QByteArray> fields = data.mid(close + 2).split(' ');
  if (fields.size() < 20) return out;
  out.zombie = (fields[0] == "Z");
  out.ppid = fields[1].toLongLong();
  out.startTime = fields[19].toULongLong();
  out.valid = true;
  return out;
}

bool stillSameProcess(qint64 pid, quint64 startTime) {
  if (pid <= 0 || startTime == 0) return false;
  const ProcStat st = readProcStat(pid);
  return st.valid && !st.zombie && st.startTime == startTime;
}

bool safeUnlinkOwnedArtifact(const QString &path) {
  if (path.isEmpty()) return true;
  const QByteArray enc = QFile::encodeName(path);
  struct stat st {};
  if (::lstat(enc.constData(), &st) != 0) {
    return errno == ENOENT;
  }
  if (st.st_uid != ::getuid()) return false;
  if (S_ISLNK(st.st_mode) || S_ISDIR(st.st_mode)) return false;
  return ::unlink(enc.constData()) == 0 || errno == ENOENT;
}

bool checkNoSymlinkPath(const QString &path, QString *error) {
  if (!isSafeTorPath(path, error)) return false;
  struct stat st {};
  if (::lstat(QFile::encodeName(path).constData(), &st) == 0 && S_ISLNK(st.st_mode)) {
    if (error) *error = QStringLiteral("symlink refused at path: %1").arg(path);
    return false;
  }
  return true;
}

}  // namespace

TorProcess::TorProcess(QObject *parent) : QObject(parent) {
  process_.setProcessChannelMode(QProcess::MergedChannels);
  connect(&process_, &QProcess::readyReadStandardOutput, this, &TorProcess::onReadyReadOutput);
  connect(&process_, &QProcess::finished, this, &TorProcess::onProcessFinished);
}

TorProcess::~TorProcess() {
  if (isRunning() || pid_ > 0) {
    stop(1000);
  }
}

bool TorProcess::validateBinaryPath(const QString &path, QString *error) {
  if (!checkNoSymlinkPath(path, error)) return false;
  struct stat st {};
  const QByteArray enc = QFile::encodeName(path);
  if (::lstat(enc.constData(), &st) != 0) {
    if (error) *error = QStringLiteral("Tor binary not found: %1").arg(path);
    return false;
  }
  if (!S_ISREG(st.st_mode)) {
    if (error) *error = QStringLiteral("Tor binary must be a regular file: %1").arg(path);
    return false;
  }
  if (st.st_uid != 0 && st.st_uid != ::getuid()) {
    if (error) *error = QStringLiteral("Tor binary has untrusted owner UID %1: %2").arg(st.st_uid).arg(path);
    return false;
  }
  if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
    if (error) *error = QStringLiteral("Tor binary must not be group/world writable: %1").arg(path);
    return false;
  }
  if (::access(enc.constData(), X_OK) != 0) {
    if (error) *error = QStringLiteral("Tor binary is not executable: %1").arg(path);
    return false;
  }
  return true;
}

bool TorProcess::ensurePrivateDirectory(const QString &path, QString *error) {
  if (!isSafeTorPath(path, error)) return false;
  const QByteArray enc = QFile::encodeName(path);
  struct stat st {};
  if (::lstat(enc.constData(), &st) != 0) {
    if (errno != ENOENT) {
      if (error) *error = QStringLiteral("cannot stat directory %1: %2").arg(path, QString::fromLocal8Bit(std::strerror(errno)));
      return false;
    }
    if (::mkdir(enc.constData(), 0700) != 0) {
      if (error) *error = QStringLiteral("cannot create private directory %1: %2").arg(path, QString::fromLocal8Bit(std::strerror(errno)));
      return false;
    }
    if (::lstat(enc.constData(), &st) != 0) {
      if (error) *error = QStringLiteral("cannot verify newly created directory %1").arg(path);
      return false;
    }
  }
  if (!S_ISDIR(st.st_mode)) {
    if (error) *error = QStringLiteral("path is not a real directory (symlink refused): %1").arg(path);
    return false;
  }
  if (st.st_uid != ::getuid()) {
    if (error) *error = QStringLiteral("directory is not owned by the current user: %1").arg(path);
    return false;
  }
  if ((st.st_mode & 0777) != 0700) {
    if (error) *error = QStringLiteral("directory must have strict 0700 permissions: %1").arg(path);
    return false;
  }
  return true;
}

bool TorProcess::isRunning() const {
  return process_.state() != QProcess::NotRunning;
}

bool TorProcess::isSameProcessAlive() const {
  return isRunning() && stillSameProcess(pid_, startTime_);
}

bool TorProcess::start(const Config &config, QString *error) {
  if (isRunning()) {
    if (error) *error = QStringLiteral("Tor process is already running");
    return false;
  }
  if (!validateBinaryPath(config.torBinaryPath, error)) return false;
  if (!ensurePrivateDirectory(config.runDirectory, error)) return false;
  if (!ensurePrivateDirectory(config.dataDirectory, error)) return false;

  const QString homeDir = config.runDirectory + QStringLiteral("/home");
  const QString tmpDir = config.runDirectory + QStringLiteral("/tmp");
  if (!ensurePrivateDirectory(homeDir, error)) return false;
  if (!ensurePrivateDirectory(tmpDir, error)) return false;

  const QString torrc = config.runDirectory + QStringLiteral("/torrc");
  const QString socksSock = config.runDirectory + QStringLiteral("/socks.sock");
  const QString controlSock = config.runDirectory + QStringLiteral("/control.sock");
  const QString cookieFile = config.runDirectory + QStringLiteral("/control.cookie");

  // Clear stale runtime sockets/cookie safely before starting a new daemon.
  for (const QString &stale : {socksSock, controlSock, cookieFile}) {
    if (!safeUnlinkOwnedArtifact(stale)) {
      if (error) *error = QStringLiteral("refusing to remove unsafe stale artifact: %1").arg(stale);
      return false;
    }
  }

  TorrcConfig rc;
  rc.dataDirectory = config.dataDirectory;
  rc.socksSocketPath = socksSock;
  rc.controlSocketPath = controlSock;
  rc.cookieAuthFile = cookieFile;
  rc.owningControllerPid = static_cast<qint64>(::getpid());
  rc.disableNetwork = config.disableNetwork;
  rc.sandbox = config.sandbox;
  rc.avoidDiskWrites = config.avoidDiskWrites;
  rc.clientOnly = config.clientOnly;
  rc.isolateSocksAuth = config.isolateSocksAuth;
  rc.bridgeLines = config.bridgeLines;
  if (!config.officialBundleDirectory.isEmpty()) {
    rc.geoipFile = config.officialBundleDirectory + QStringLiteral("/geoip");
    rc.geoip6File = config.officialBundleDirectory + QStringLiteral("/geoip6");
  }

  if (!writeTorrcFile(torrc, rc, error)) return false;

  // Sanitized minimal environment: no proxy vars, no LD_*, no D-Bus.
  QProcessEnvironment env;
  env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
  env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
  env.insert(QStringLiteral("HOME"), homeDir);
  env.insert(QStringLiteral("TMPDIR"), tmpDir);
  if (config.allowTestEnv) {
    for (auto it = config.testEnvironment.cbegin(); it != config.testEnvironment.cend(); ++it) {
      env.insert(it.key(), it.value());
    }
  }

  process_.setProcessEnvironment(env);
  process_.setProgram(config.torBinaryPath);
  process_.setArguments({QStringLiteral("-f"), torrc});
  process_.setWorkingDirectory(config.runDirectory);
  process_.setStandardInputFile(QProcess::nullDevice());
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
  process_.setUnixProcessParameters(QProcess::UnixProcessFlag::CloseFileDescriptors |
                                    QProcess::UnixProcessFlag::ResetSignalHandlers);
#endif
  const pid_t parentPid = ::getpid();
  const bool isolateNet = config.isolateNetworkNamespace;
  const uid_t hostUid = ::getuid();
  const gid_t hostGid = ::getgid();
  process_.setChildProcessModifier([parentPid, isolateNet, hostUid, hostGid] {
    ::umask(0077);
    ::prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (::getppid() != parentPid) ::_exit(127);
    const rlimit noCore{0, 0};
    ::setrlimit(RLIMIT_CORE, &noCore);
    if (isolateNet) {
      if (::unshare(CLONE_NEWUSER | CLONE_NEWNET) != 0) ::_exit(126);
      if (!writeProcFileSmall("/proc/self/setgroups", "deny", 4)) ::_exit(126);
      char mapBuf[80];
      const size_t ulen = formatSingleIdMap(mapBuf, sizeof(mapBuf), static_cast<unsigned long>(hostUid));
      if (!writeProcFileSmall("/proc/self/uid_map", mapBuf, ulen)) ::_exit(126);
      const size_t glen = formatSingleIdMap(mapBuf, sizeof(mapBuf), static_cast<unsigned long>(hostGid));
      if (!writeProcFileSmall("/proc/self/gid_map", mapBuf, glen)) ::_exit(126);
    }
  });

  runDirectory_ = config.runDirectory;
  torrcPath_ = torrc;
  socksSocketPath_ = socksSock;
  controlSocketPath_ = controlSock;
  cookieAuthFile_ = cookieFile;
  logPartial_.clear();
  stopping_ = false;
  pid_ = 0;
  startTime_ = 0;

  process_.start();
  if (!process_.waitForStarted(10000)) {
    if (error) *error = QStringLiteral("failed to start Tor binary: %1").arg(process_.errorString());
    cleanupRuntimeArtifacts();
    return false;
  }

  pid_ = process_.processId();
  const ProcStat st = readProcStat(pid_);
  startTime_ = st.valid ? st.startTime : 0;
  emit started(pid_);
  return true;
}

QList<TorProcess::ProcessId> TorProcess::descendants() const {
  QList<ProcessId> out;
  if (pid_ <= 0) return out;
  QHash<qint64, ProcStat> table;
  for (const QString &entry : QDir(QStringLiteral("/proc")).entryList(QDir::Dirs)) {
    bool ok = false;
    const qint64 p = entry.toLongLong(&ok);
    if (!ok) continue;
    const ProcStat st = readProcStat(p);
    if (st.valid) table.insert(p, st);
  }
  QList<qint64> frontier{pid_};
  QSet<qint64> seen{pid_};
  while (!frontier.isEmpty()) {
    const qint64 cur = frontier.takeFirst();
    for (auto it = table.cbegin(); it != table.cend(); ++it) {
      if (it.value().ppid == cur && !seen.contains(it.key())) {
        seen.insert(it.key());
        frontier.append(it.key());
        out.append({it.key(), it.value().startTime});
      }
    }
  }
  return out;
}

bool TorProcess::cleanupRuntimeArtifacts() {
  bool ok = true;
  for (const QString &path : {socksSocketPath_, controlSocketPath_, cookieAuthFile_, torrcPath_}) {
    if (!safeUnlinkOwnedArtifact(path)) ok = false;
  }
  return ok;
}

TorProcess::StopReport TorProcess::stop(int gracefulWaitMs) {
  StopReport report;
  report.pid = pid_;
  stopping_ = true;

  const QList<ProcessId> tree = descendants();
  report.how = QStringLiteral("already-exited");

  if (isRunning()) {
    report.how = QStringLiteral("graceful");
    if (gracefulWaitMs <= 0 || !process_.waitForFinished(gracefulWaitMs)) {
      report.how = QStringLiteral("sigterm");
      if (stillSameProcess(pid_, startTime_)) {
        ::kill(static_cast<pid_t>(pid_), SIGTERM);
      } else {
        process_.terminate();
      }
      if (!process_.waitForFinished(3000)) {
        report.how = QStringLiteral("sigkill");
        if (stillSameProcess(pid_, startTime_)) {
          ::kill(static_cast<pid_t>(pid_), SIGKILL);
        } else {
          process_.kill();
        }
        process_.waitForFinished(3000);
      }
    }
  }

  // Reap/terminate any leftover child processes (e.g. pluggable transports).
  QElapsedTimer timer;
  timer.start();
  QList<ProcessId> leftovers;
  do {
    leftovers.clear();
    for (const ProcessId &id : tree) {
      if (stillSameProcess(id.pid, id.startTime)) leftovers.append(id);
    }
    if (leftovers.isEmpty()) break;
    QThread::msleep(50);
  } while (timer.elapsed() < 3000);

  for (const ProcessId &id : std::as_const(leftovers)) {
    if (stillSameProcess(id.pid, id.startTime)) {
      ::kill(static_cast<pid_t>(id.pid), SIGKILL);
      report.leftoversKilled.append(id.pid);
    }
  }

  report.cleanedRuntimeFiles = cleanupRuntimeArtifacts();
  pid_ = 0;
  startTime_ = 0;
  return report;
}

void TorProcess::onReadyReadOutput() {
  logPartial_.append(process_.readAllStandardOutput());
  if (logPartial_.size() > 64 * 1024) {
    logPartial_.clear();
    emit logLine(QStringLiteral("[tor log truncated: line exceeded 64 KiB]"));
    return;
  }
  while (true) {
    const qsizetype nl = logPartial_.indexOf('\n');
    if (nl < 0) break;
    QByteArray line = logPartial_.left(nl);
    logPartial_.remove(0, nl + 1);
    if (line.endsWith('\r')) line.chop(1);
    emit logLine(QString::fromUtf8(line));
  }
}

void TorProcess::onProcessFinished(int exitCode, QProcess::ExitStatus status) {
  const bool expected = stopping_;
  cleanupRuntimeArtifacts();
  pid_ = 0;
  startTime_ = 0;
  emit exited(exitCode, status, expected);
}

}  // namespace dalinira::tor
