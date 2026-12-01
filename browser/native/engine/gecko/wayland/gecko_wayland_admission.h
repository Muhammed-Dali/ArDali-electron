#pragma once

// Stage 1 prototype (engine-free, not part of the product build).
//
// Admission of a client of DaliNira's private Wayland endpoint: who connected,
// and whether that process is a registered Gecko host (or, by policy, a
// descendant of one). Pure functions over /proc and the peer's socket so they
// can be tested without a compositor.

#include <QList>
#include <QString>
#include <optional>

namespace dalinira::engine::wayland {

struct RegisteredHost {
  qint64 pid = 0;
  quint64 startTime = 0;  // /proc/<pid>/stat field 22 at registration
  // JailedHost only: canonical path of the pinned host executable (e.g. GRE
  // `firefox`) admitted as a descendant of the sandbox launcher (`pid`), and
  // maximum allowed descent depth (default 2, matching TorJailedGeckoHost).
  QString expectedExecutable;
  int maxDescendantDepth = 2;
};

enum class AdmissionPolicy {
  // The default: the peer must be the registered host process itself.
  HostProcessOnly,
  // Stage 1 GPU probe policy: the peer must be the registered host process
  // itself (depth 0) or its direct glxtest Wayland probe child (depth 1,
  // verified comm, sibling glxtest executable, and -w/--wayland argument).
  HostAndGlxtestChild,
  // Isolated Tor / jailed host policy: the registered host is the sandbox
  // launcher (bwrap). Only a verified descendant (1 <= depth <= maxDescendantDepth)
  // whose /proc/<pid>/exe exactly matches the pinned canonical
  // `expectedExecutable` (non-deleted, non-contentproc, non-forkserver, and with
  // no intermediate ancestor already running `expectedExecutable`) is admitted,
  // strictly requiring SO_PEERPIDFD (never pid-only fallback).
  JailedHost,
  // Explicit, weaker opt-in: the peer may also be any process descending
  // from a registered host (up to 64 generations). Any child the host
  // starts (a content process, a helper, something a compromised child
  // execs) can then connect as that host, so this is only for a host whose
  // Wayland connection is made by a known child process.
  HostOrDescendant,
};

// Without SO_PEERPIDFD (Linux < 6.5) the peer is known only by pid, which a
// process that exits during the check can hand over to an unrelated process.
enum class PidfdRequirement {
  Required,              // the default: refuse a peer without a pidfd
  AllowWeakerWithoutPidfd,  // explicit opt-in: pid + start time only, logged
};

struct PeerCredentials {
  qint64 pid = 0;
  qint64 uid = -1;
  int pidfd = -1;  // SO_PEERPIDFD of the connection, -1 when unavailable (owned)
};

struct AdmissionResult {
  bool admitted = false;
  qint64 hostPid = 0;     // the registered host the peer belongs to
  int depth = -1;         // 0: the host itself, 1: its child, ...
  bool pidfdChecked = false;
  bool glxtestProbe = false;  // depth-1 glxtest child under HostAndGlxtestChild
  QString why;            // refusal reason or how it was admitted
};

struct ProcStat {
  qint64 pid = 0;
  qint64 ppid = 0;
  quint64 startTime = 0;
  char state = '?';
  QByteArray comm;
};

// Parses /proc/<pid>/stat (comm may contain spaces and parentheses).
std::optional<ProcStat> readProcStat(qint64 pid);
std::optional<ProcStat> parseProcStat(const QByteArray &contents);

// SO_PEERCRED + SO_PEERPIDFD of a connected AF_UNIX socket. The pidfd is
// opened by the kernel at connect() time and refers to the connecting
// process, so it cannot be redirected to a process that reuses the pid later.
PeerCredentials peerCredentials(int socketFd);

// The pid a pidfd refers to (/proc/self/fdinfo), -1 when the process is gone,
// 0 when unknown.
qint64 pidOfPidfd(int pidfd);

// Decides admission. The walk is: peer -> ppid -> ... (at most 64 steps)
// until a registered host (pid and start time) is met. Every ancestor must
// have started no later than its child (a reused pid starts later and is
// rejected). With a pidfd, the peer must still be the same process after the
// walk (pidfd alive and pointing to the same pid), so the walk did not read a
// recycled pid's /proc entry. Without a pidfd the peer is refused unless
// `pidfd` is AllowWeakerWithoutPidfd (then admitted with a warning).
AdmissionResult decideAdmission(const PeerCredentials &peer, qint64 ourUid,
                                const QList<RegisteredHost> &hosts, AdmissionPolicy policy,
                                PidfdRequirement pidfd = PidfdRequirement::Required);

}  // namespace dalinira::engine::wayland
