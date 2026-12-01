#include "gecko_wayland_admission.h"

#include <QByteArray>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <cerrno>
#include <csignal>
#include <limits.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77
#endif

namespace dalinira::engine::wayland {

namespace {

QByteArray readSmallFile(const QString &path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return {};
  return file.read(64 * 1024);
}

QString readProcExeRaw(qint64 pid) {
  char buf[PATH_MAX + 32];
  const QByteArray linkPath = QFile::encodeName(QStringLiteral("/proc/%1/exe").arg(pid));
  const ssize_t n = ::readlink(linkPath.constData(), buf, sizeof(buf) - 1);
  if (n <= 0) return {};
  buf[n] = '\0';
  return QFile::decodeName(QByteArray(buf, static_cast<int>(n)));
}

bool validCanonicalExecutable(const QString &path, QString *canonicalOut, QString *why) {
  if (path.isEmpty() || QDir::isRelativePath(path)) {
    if (why) *why = QStringLiteral("pinned executable must be an absolute path");
    return false;
  }
  const QString canonical = QFileInfo(path).canonicalFilePath();
  if (canonical.isEmpty() || canonical != path) {
    if (why) *why = QStringLiteral("pinned executable must be canonical: %1").arg(path);
    return false;
  }
  struct stat st {};
  if (::lstat(QFile::encodeName(canonical).constData(), &st) != 0 || !S_ISREG(st.st_mode) ||
      (st.st_mode & 0111) == 0) {
    if (why) *why = QStringLiteral("pinned executable is not a regular executable file: %1").arg(path);
    return false;
  }
  if (canonicalOut) *canonicalOut = canonical;
  return true;
}

bool verifiedJailedHostPeer(qint64 peerPid, const QByteArray &peerComm, const RegisteredHost &host,
                            const QList<qint64> &intermediateAncestors, QString *why) {
  QString pinnedExe;
  if (!validCanonicalExecutable(host.expectedExecutable, &pinnedExe, why)) return false;

  const QString peerExe = readProcExeRaw(peerPid);
  if (peerExe.isEmpty() || peerExe.endsWith(QLatin1String(" (deleted)"))) {
    if (why) *why = QStringLiteral("peer %1 executable link is unavailable or deleted").arg(peerPid);
    return false;
  }
  const QString peerCanonical = QFileInfo(peerExe).canonicalFilePath();
  if (peerCanonical.isEmpty() || peerCanonical != pinnedExe) {
    if (why) {
      *why = QStringLiteral("peer %1 executable '%2' does not match pinned '%3'")
                 .arg(peerPid)
                 .arg(peerExe, pinnedExe);
    }
    return false;
  }
  if (peerComm == "forkserver") {
    if (why) *why = QStringLiteral("peer %1 is a forkserver helper, not the jailed host").arg(peerPid);
    return false;
  }
  const QList<QByteArray> args = readSmallFile(QStringLiteral("/proc/%1/cmdline").arg(peerPid)).split('\0');
  for (const QByteArray &arg : args) {
    if (arg == "-contentproc") {
      if (why) *why = QStringLiteral("peer %1 is a Gecko content child (-contentproc)").arg(peerPid);
      return false;
    }
  }
  // No intermediate ancestor between peer and the registered sandbox launcher
  // may already execute the pinned GRE binary: only the top-level jailed host
  // process itself (never forkserver, Socket, RDD, or Web Content children it
  // spawns) may connect to the Tor compositor.
  for (qint64 ancPid : intermediateAncestors) {
    const QString ancExe = readProcExeRaw(ancPid);
    if (ancExe.isEmpty() || ancExe.endsWith(QLatin1String(" (deleted)"))) {
      if (why) *why = QStringLiteral("ancestor %1 executable link is unavailable").arg(ancPid);
      return false;
    }
    if (QFileInfo(ancExe).canonicalFilePath() == pinnedExe) {
      if (why) {
        *why = QStringLiteral("peer %1 descends from an already-jailed host process %2").arg(peerPid).arg(ancPid);
      }
      return false;
    }
  }
  return true;
}

bool pidfdAlive(int pidfd) {
  // Signal 0 checks existence only; a zombie still holds its pid, so "alive"
  // here means the pid has not been released for reuse.
  return syscall(SYS_pidfd_send_signal, pidfd, 0, nullptr, 0) == 0;
}

bool verifiedGlxtestChild(qint64 peerPid, const QByteArray &peerComm, qint64 hostPid, QString *why) {
  if (peerComm != "glxtest") {
    if (why) *why = QStringLiteral("child %1 comm is '%2', not glxtest").arg(peerPid).arg(QString::fromUtf8(peerComm));
    return false;
  }
  const QString peerExe = QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(peerPid));
  const QString hostExe = QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(hostPid));
  if (peerExe.isEmpty() || hostExe.isEmpty() || peerExe.endsWith(QLatin1String(" (deleted)")) ||
      hostExe.endsWith(QLatin1String(" (deleted)"))) {
    if (why) *why = QStringLiteral("child %1 executable link is unavailable").arg(peerPid);
    return false;
  }
  const QFileInfo peerInfo(peerExe), hostInfo(hostExe);
  struct stat st {};
  if (peerInfo.fileName() != QLatin1String("glxtest") || peerInfo.absolutePath() != hostInfo.absolutePath() ||
      ::lstat(QFile::encodeName(peerExe).constData(), &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0111) == 0) {
    if (why) *why = QStringLiteral("child %1 executable is not the host runtime's glxtest binary").arg(peerPid);
    return false;
  }
  QList<QByteArray> args = readSmallFile(QStringLiteral("/proc/%1/cmdline").arg(peerPid)).split('\0');
  while (!args.isEmpty() && args.last().isEmpty()) args.removeLast();
  if (args.size() < 2) {
    if (why) *why = QStringLiteral("child %1 has no glxtest Wayland arguments").arg(peerPid);
    return false;
  }
  bool waylandFlag = false;
  for (int i = 1; i < args.size(); ++i) {
    const QByteArray &arg = args[i];
    if (arg == "-w" || arg == "--wayland") {
      waylandFlag = true;
    } else if (arg == "-f" || arg == "--fd") {
      if (++i >= args.size()) {
        if (why) *why = QStringLiteral("child %1 glxtest -f missing descriptor").arg(peerPid);
        return false;
      }
      bool ok = false;
      const int fd = args[i].toInt(&ok);
      if (!ok || fd < 0) {
        if (why) *why = QStringLiteral("child %1 glxtest -f descriptor is invalid").arg(peerPid);
        return false;
      }
    } else {
      if (why) *why = QStringLiteral("child %1 has unexpected glxtest argument '%2'").arg(peerPid).arg(QString::fromUtf8(arg));
      return false;
    }
  }
  if (!waylandFlag) {
    if (why) *why = QStringLiteral("child %1 glxtest is not in Wayland mode (-w)").arg(peerPid);
    return false;
  }
  return true;
}

}  // namespace

std::optional<ProcStat> parseProcStat(const QByteArray &contents) {
  const int open = contents.indexOf('(');
  const int close = contents.lastIndexOf(')');
  if (open <= 0 || close < open) return std::nullopt;
  bool ok = false;
  ProcStat stat;
  stat.pid = contents.left(open).trimmed().toLongLong(&ok);
  if (!ok || stat.pid <= 0) return std::nullopt;
  stat.comm = contents.mid(open + 1, close - open - 1);
  const QList<QByteArray> fields = contents.mid(close + 1).simplified().split(' ');
  // fields[0] = state (field 3), fields[1] = ppid (4), fields[19] = starttime (22)
  if (fields.size() < 20 || fields[0].size() != 1) return std::nullopt;
  stat.state = fields[0].at(0);
  stat.ppid = fields[1].toLongLong(&ok);
  if (!ok) return std::nullopt;
  stat.startTime = fields[19].toULongLong(&ok);
  if (!ok) return std::nullopt;
  return stat;
}

std::optional<ProcStat> readProcStat(qint64 pid) {
  if (pid <= 0) return std::nullopt;
  const QByteArray contents = readSmallFile(QStringLiteral("/proc/%1/stat").arg(pid));
  if (contents.isEmpty()) return std::nullopt;
  auto stat = parseProcStat(contents);
  if (!stat || stat->pid != pid) return std::nullopt;
  return stat;
}

PeerCredentials peerCredentials(int socketFd) {
  PeerCredentials peer;
  ucred cred{};
  socklen_t len = sizeof(cred);
  if (getsockopt(socketFd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 && len == sizeof(cred)) {
    peer.pid = cred.pid;
    peer.uid = cred.uid;
  }
  int pidfd = -1;
  len = sizeof(pidfd);
  if (getsockopt(socketFd, SOL_SOCKET, SO_PEERPIDFD, &pidfd, &len) == 0 && len == sizeof(pidfd))
    peer.pidfd = pidfd;
  return peer;
}

qint64 pidOfPidfd(int pidfd) {
  if (pidfd < 0) return 0;
  const QByteArray info = readSmallFile(QStringLiteral("/proc/self/fdinfo/%1").arg(pidfd));
  for (const QByteArray &line : info.split('\n')) {
    if (line.startsWith("Pid:")) {
      bool ok = false;
      const qint64 pid = line.mid(4).trimmed().toLongLong(&ok);
      return ok ? pid : 0;
    }
  }
  return 0;
}

AdmissionResult decideAdmission(const PeerCredentials &peer, qint64 ourUid,
                                const QList<RegisteredHost> &hosts, AdmissionPolicy policy,
                                PidfdRequirement pidfd) {
  AdmissionResult result;
  if (peer.pid <= 0) {
    result.why = QStringLiteral("no peer credentials");
    return result;
  }
  if (peer.uid != ourUid) {
    result.why = QStringLiteral("peer uid %1 is not ours (%2)").arg(peer.uid).arg(ourUid);
    return result;
  }
  if (peer.pidfd < 0 && (pidfd == PidfdRequirement::Required || policy == AdmissionPolicy::JailedHost)) {
    result.why = policy == AdmissionPolicy::JailedHost
                     ? QStringLiteral("peer %1 has no SO_PEERPIDFD (required by JailedHost policy)").arg(peer.pid)
                     : QStringLiteral("peer %1 has no SO_PEERPIDFD (kernel without pidfd peer credentials); "
                                      "refused unless the weaker pid-only check is explicitly allowed")
                           .arg(peer.pid);
    return result;
  }
  if (hosts.isEmpty()) {
    result.why = QStringLiteral("no registered host");
    return result;
  }
  if (peer.pidfd >= 0) {
    const qint64 pidfdPid = pidOfPidfd(peer.pidfd);
    if (pidfdPid != peer.pid) {
      result.why = QStringLiteral("peer pidfd refers to pid %1, credentials say %2").arg(pidfdPid).arg(peer.pid);
      return result;
    }
  }

  auto current = readProcStat(peer.pid);
  if (!current) {
    result.why = QStringLiteral("peer %1 has no /proc entry").arg(peer.pid);
    return result;
  }
  const QByteArray peerComm = current->comm;
  int maxDepth = 64;
  if (policy == AdmissionPolicy::HostProcessOnly) {
    maxDepth = 0;
  } else if (policy == AdmissionPolicy::HostAndGlxtestChild) {
    maxDepth = 1;
  } else if (policy == AdmissionPolicy::JailedHost) {
    maxDepth = 0;
    for (const RegisteredHost &host : hosts) {
      maxDepth = qMax(maxDepth, qBound(1, host.maxDescendantDepth, 8));
    }
  }
  const RegisteredHost *matchedHost = nullptr;
  QList<qint64> intermediateAncestors;
  for (int depth = 0; depth <= maxDepth; ++depth) {
    for (const RegisteredHost &host : hosts) {
      if (host.pid == current->pid) {
        if (host.startTime != current->startTime) {
          result.why = QStringLiteral("pid %1 is registered but started at %2, not %3 (pid reused)")
                           .arg(host.pid).arg(current->startTime).arg(host.startTime);
          return result;
        }
        result.hostPid = host.pid;
        result.depth = depth;
        matchedHost = &host;
      }
    }
    if (result.depth >= 0) break;
    if (depth > 0) intermediateAncestors.append(current->pid);
    if (current->ppid <= 1) break;
    auto parent = readProcStat(current->ppid);
    if (!parent) break;
    if (parent->startTime > current->startTime) {
      result.why = QStringLiteral("ancestor %1 started after its child %2 (pid reused)")
                       .arg(parent->pid).arg(current->pid);
      return result;
    }
    current = parent;
  }
  if (result.depth < 0) {
    result.why = policy == AdmissionPolicy::HostProcessOnly
                     ? QStringLiteral("peer %1 is not a registered host process").arg(peer.pid)
                     : (policy == AdmissionPolicy::HostAndGlxtestChild
                            ? QStringLiteral("peer %1 is not a registered host or direct glxtest child").arg(peer.pid)
                            : (policy == AdmissionPolicy::JailedHost
                                   ? QStringLiteral("peer %1 does not descend from a registered jailed launcher")
                                         .arg(peer.pid)
                                   : QStringLiteral("peer %1 does not descend from a registered host").arg(peer.pid)));
    return result;
  }
  if (policy == AdmissionPolicy::HostAndGlxtestChild && result.depth == 1) {
    QString glxtestWhy;
    if (!verifiedGlxtestChild(peer.pid, peerComm, result.hostPid, &glxtestWhy)) {
      result.depth = -1;
      result.hostPid = 0;
      result.why = QStringLiteral("peer %1 refused under HostAndGlxtestChild: %2").arg(peer.pid).arg(glxtestWhy);
      return result;
    }
    result.glxtestProbe = true;
  }
  if (policy == AdmissionPolicy::JailedHost) {
    const int allowedDepth = matchedHost ? qBound(1, matchedHost->maxDescendantDepth, 8) : 0;
    if (!matchedHost || result.depth == 0 || result.depth > allowedDepth) {
      result.depth = -1;
      result.hostPid = 0;
      result.why = result.depth == -1 && matchedHost && allowedDepth > 0
                       ? QStringLiteral("peer %1 refused under JailedHost: depth must be in [1..%2]")
                             .arg(peer.pid)
                             .arg(allowedDepth)
                       : QStringLiteral("peer %1 refused under JailedHost: invalid launcher depth").arg(peer.pid);
      return result;
    }
    QString jailedWhy;
    if (!verifiedJailedHostPeer(peer.pid, peerComm, *matchedHost, intermediateAncestors, &jailedWhy)) {
      result.depth = -1;
      result.hostPid = 0;
      result.why = QStringLiteral("peer %1 refused under JailedHost: %2").arg(peer.pid).arg(jailedWhy);
      return result;
    }
  }
  if (peer.pidfd >= 0) {
    if (!pidfdAlive(peer.pidfd) || pidOfPidfd(peer.pidfd) != peer.pid) {
      result.depth = -1;
      result.hostPid = 0;
      result.glxtestProbe = false;
      result.why = QStringLiteral("peer %1 exited during the admission check").arg(peer.pid);
      return result;
    }
    result.pidfdChecked = true;
  } else {
    qWarning().noquote() << "gecko-wayland: admitting peer" << peer.pid
                         << "without SO_PEERPIDFD (explicit opt-in): pid + start time only, weaker";
  }
  result.admitted = true;
  result.why = QStringLiteral("peer %1 is %2 %3 at depth %4%5")
                   .arg(peer.pid)
                   .arg(result.glxtestProbe
                            ? QStringLiteral("glxtest probe of host")
                            : (policy == AdmissionPolicy::JailedHost ? QStringLiteral("jailed host of launcher")
                                                                     : QStringLiteral("host")))
                   .arg(result.hostPid)
                   .arg(result.depth)
                   .arg(result.pidfdChecked ? QStringLiteral(" (pidfd)") : QStringLiteral(" (no pidfd: weaker)"));
  return result;
}

}  // namespace dalinira::engine::wayland
