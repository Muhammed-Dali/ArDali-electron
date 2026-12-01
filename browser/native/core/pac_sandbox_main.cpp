// dalinira-pac-sandbox: evaluates one untrusted PAC script for DaliNira's
// proxy policy (core/proxy_policy.cpp, PacEvaluator), isolated from the
// browser process.
//
// A PAC is untrusted input (it comes from the network or the desktop's
// configuration). The JS engine has no memory limit of its own, so the script
// never runs inside DaliNira: here it runs with
// - resource limits: address space, CPU time, no file writes, no core dump,
//   few descriptors;
// - no inherited descriptors except the request channel (stdin/stdout);
// - no new privileges, not dumpable;
// - after the engine is built: Landlock (no filesystem access, no TCP, no
//   signals to other processes) and a seccomp filter (no socket, connect,
//   bind, exec);
// - watchdogs on loading (2 s) and on every query (1 s); the parent also
//   times out and kills this process.
// A crash or a limit hit only ends this process: the parent treats it as a
// failed evaluation (BLOCKED, never DIRECT).
//
// Protocol on stdin/stdout (one channel, a socket pair):
//   parent: "S <length>\n" followed by the script (UTF-8)
//   child:  "OK\n" | "E <message>\n"
//   parent: "Q <url>\t<host>\n"           (url fully encoded, no newline)
//   child:  "A <answer>\n" | "E <message>\n"
#include <QCoreApplication>
#include <QJSEngine>
#include <QJSValue>

#include <condition_variable>
#include <array>
#include <functional>
#include <initializer_list>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <errno.h>
#include <fcntl.h>
#include <linux/filter.h>
#include <linux/landlock.h>
#include <linux/seccomp.h>
#include <linux/audit.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace {

// The standard PAC environment. No DNS: dnsResolve() returns null and
// isResolvable() false, so a PAC never causes a name lookup.
const char *kPacHelpers = R"JS(
function isPlainHostName(host) { return host.indexOf('.') === -1; }
function dnsDomainIs(host, domain) { return host.length >= domain.length && host.substring(host.length - domain.length) === domain; }
function localHostOrDomainIs(host, hostdom) { return host === hostdom || hostdom.lastIndexOf(host + '.', 0) === 0; }
function isResolvable(host) { return false; }
function dnsResolve(host) { return null; }
function myIpAddress() { return '127.0.0.1'; }
function dnsDomainLevels(host) { return host.split('.').length - 1; }
function shExpMatch(str, shexp) {
  var re = new RegExp('^' + shexp.replace(/[.+^${}()|[\]\\]/g, '\\$&').replace(/\*/g, '.*').replace(/\?/g, '.') + '$');
  return re.test(str);
}
function convert_addr(ipchars) { var b = ipchars.split('.'); return ((b[0] & 0xff) << 24) | ((b[1] & 0xff) << 16) | ((b[2] & 0xff) << 8) | (b[3] & 0xff); }
function isInNet(ipaddr, pattern, maskstr) {
  if (!/^\d+\.\d+\.\d+\.\d+$/.test(String(ipaddr))) return false;
  return (convert_addr(ipaddr) & convert_addr(maskstr)) === (convert_addr(pattern) & convert_addr(maskstr));
}
function weekdayRange() { return false; }
function dateRange() { return false; }
function timeRange() { return false; }
)JS";

constexpr size_t kMaxScriptBytes = 512 * 1024;

void limit(int resource, rlim_t value) {
  const rlimit r{value, value};
  setrlimit(resource, &r);
}

// Before any PAC code: limits and a clean descriptor table.
void hygiene() {
  for (int fd = 3; fd < 1024; ++fd) close(fd);
  limit(RLIMIT_CORE, 0);
  limit(RLIMIT_FSIZE, 0);
  limit(RLIMIT_AS, rlim_t(1024) * 1024 * 1024);
  const rlimit cpu{30, 31};
  setrlimit(RLIMIT_CPU, &cpu);
  limit(RLIMIT_NOFILE, 16);
  prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
  prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
}

// Landlock with no rules: every handled access is denied.
bool restrictLandlock() {
  const long abi = syscall(SYS_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
  if (abi < 1) return false;
  landlock_ruleset_attr attr{};
  attr.handled_access_fs = LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_READ_FILE |
                           LANDLOCK_ACCESS_FS_READ_DIR | LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE |
                           LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG |
                           LANDLOCK_ACCESS_FS_MAKE_SOCK | LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK |
                           LANDLOCK_ACCESS_FS_MAKE_SYM;
#if defined(LANDLOCK_ACCESS_FS_REFER)
  if (abi >= 2) attr.handled_access_fs |= LANDLOCK_ACCESS_FS_REFER;
#endif
#if defined(LANDLOCK_ACCESS_FS_TRUNCATE)
  if (abi >= 3) attr.handled_access_fs |= LANDLOCK_ACCESS_FS_TRUNCATE;
#endif
#if defined(LANDLOCK_ACCESS_FS_IOCTL_DEV)
  if (abi >= 5) attr.handled_access_fs |= LANDLOCK_ACCESS_FS_IOCTL_DEV;
#endif
#if defined(LANDLOCK_ACCESS_NET_CONNECT_TCP)
  if (abi >= 4) attr.handled_access_net = LANDLOCK_ACCESS_NET_BIND_TCP | LANDLOCK_ACCESS_NET_CONNECT_TCP;
#endif
#if defined(LANDLOCK_SCOPE_SIGNAL)
  if (abi >= 6) attr.scoped = LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET | LANDLOCK_SCOPE_SIGNAL;
#endif
  const int fd = int(syscall(SYS_landlock_create_ruleset, &attr, sizeof attr, 0));
  if (fd < 0) return false;
  const bool ok = syscall(SYS_landlock_restrict_self, fd, 0) == 0;
  close(fd);
  return ok;
}

// No new sockets and no exec: the engine needs neither.
bool restrictSyscalls(bool initializationOnly = false) {
#if defined(__x86_64__)
  constexpr unsigned kArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
  constexpr unsigned kArch = AUDIT_ARCH_AARCH64;
#else
  return false;
#endif
#if defined(__x86_64__) || defined(__aarch64__)
  const auto deny = [](unsigned nr) {
    return std::array<sock_filter, 2>{{BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, nr, 0, 1),
                                     BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM)}};
  };
  std::vector<sock_filter> program{
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
      BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, kArch, 1, 0),
      BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
      BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
  };
  // Qt's POSIX allocator tries ftruncate on a memfd even for its initial
  // allocation probe. RLIMIT_FSIZE=0 correctly rejects that with SIGXFSZ.
  // Deny memfd creation first so Qt uses its anonymous private mmap fallback;
  // keep the zero file-size limit and Qt's memory-protection checks intact.
  for (const sock_filter &f : deny(unsigned(__NR_memfd_create))) program.push_back(f);
  if (!initializationOnly) {
    for (unsigned nr : {unsigned(__NR_socket), unsigned(__NR_connect), unsigned(__NR_bind), unsigned(__NR_execve),
                        unsigned(__NR_execveat)})
      for (const sock_filter &f : deny(nr)) program.push_back(f);
  }
  program.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
  const sock_fprog prog{static_cast<unsigned short>(program.size()), program.data()};
  return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog, 0, 0) == 0;
#endif
}

bool readLine(std::string *line) {
  line->clear();
  char c;
  while (true) {
    const ssize_t n = read(0, &c, 1);
    if (n <= 0) return false;
    if (c == '\n') return true;
    if (line->size() > 64 * 1024) return false;
    line->push_back(c);
  }
}

bool readExact(size_t size, std::string *out) {
  out->resize(size);
  size_t got = 0;
  while (got < size) {
    const ssize_t n = read(0, out->data() + got, size - got);
    if (n <= 0) return false;
    got += size_t(n);
  }
  return true;
}

void writeLine(const QString &text) {
  QByteArray line = text.toUtf8();
  line.replace('\n', ' ');
  line.append('\n');
  size_t sent = 0;
  while (sent < size_t(line.size())) {
    const ssize_t n = write(1, line.constData() + sent, size_t(line.size()) - sent);
    if (n <= 0) _exit(1);
    sent += size_t(n);
  }
}

// Runs `call` with the engine interrupted after `ms`.
QJSValue bounded(QJSEngine &js, int ms, const std::function<QJSValue()> &call) {
  bool done = false;
  std::mutex m;
  std::condition_variable cv;
  std::thread watchdog([&] {
    std::unique_lock<std::mutex> lock(m);
    if (!cv.wait_for(lock, std::chrono::milliseconds(ms), [&] { return done; })) js.setInterrupted(true);
  });
  const QJSValue result = call();
  {
    std::lock_guard<std::mutex> lock(m);
    done = true;
  }
  cv.notify_all();
  watchdog.join();
  return result;
}

}  // namespace

int main(int argc, char *argv[]) {
  hygiene();
  if (!restrictSyscalls(true)) return 3;
  QCoreApplication app(argc, argv);
  std::string header;
  if (!readLine(&header) || header.rfind("S ", 0) != 0) return 2;
  const size_t size = std::strtoul(header.c_str() + 2, nullptr, 10);
  if (size == 0 || size > kMaxScriptBytes) {
    writeLine(QStringLiteral("E PAC too large"));
    return 2;
  }
  std::string script;
  if (!readExact(size, &script)) return 2;

  QJSEngine js;  // a plain engine: no console, timers, modules or file access
  if (js.evaluate(QString::fromLatin1(kPacHelpers)).isError()) {
    writeLine(QStringLiteral("E PAC helpers failed"));
    return 2;
  }
  // Warm the engine (and the interrupt path) before the restrictions: lazily
  // loaded parts fail closed afterwards.
  bounded(js, 1000, [&] { return js.evaluate(QStringLiteral("shExpMatch('a.b', '*.b') && isInNet('1.2.3.4', '1.2.3.0', '255.255.255.0')")); });
  js.setInterrupted(false);
  const bool landlocked = restrictLandlock();
  const bool filtered = restrictSyscalls();
  if (!(landlocked && filtered)) {
    writeLine(QStringLiteral("E sandbox restrictions unavailable"));
    return 3;
  }

  const QJSValue loaded = bounded(js, 2000, [&] { return js.evaluate(QString::fromUtf8(script.data(), int(script.size())), QStringLiteral("proxy.pac")); });
  const bool loadInterrupted = js.isInterrupted();
  js.setInterrupted(false);
  if (loadInterrupted) {
    writeLine(QStringLiteral("E PAC loading timed out"));
    return 2;
  }
  if (loaded.isError()) {
    writeLine(QStringLiteral("E PAC script error: ") + loaded.property(QStringLiteral("message")).toString().left(120));
    return 2;
  }
  QJSValue function = js.globalObject().property(QStringLiteral("FindProxyForURL"));
  if (!function.isCallable()) {
    writeLine(QStringLiteral("E PAC has no FindProxyForURL function"));
    return 2;
  }
  writeLine(QStringLiteral("OK %1%2").arg(landlocked ? QStringLiteral("landlock") : QStringLiteral("no-landlock"),
                                           filtered ? QStringLiteral(" seccomp") : QStringLiteral(" no-seccomp")));

  std::string query;
  while (readLine(&query)) {
    if (query.rfind("Q ", 0) != 0) return 2;
    const size_t tab = query.find('\t', 2);
    if (tab == std::string::npos) return 2;
    const QString url = QString::fromUtf8(query.data() + 2, int(tab - 2));
    const QString host = QString::fromUtf8(query.data() + tab + 1, int(query.size() - tab - 1));
    const QJSValue result = bounded(js, 1000, [&] { return function.call({QJSValue(url), QJSValue(host)}); });
    const bool interrupted = js.isInterrupted();
    js.setInterrupted(false);
    if (interrupted) writeLine(QStringLiteral("E PAC evaluation timed out"));
    else if (result.isError() || !result.isString()) writeLine(QStringLiteral("E PAC evaluation failed"));
    else writeLine(QStringLiteral("A ") + result.toString().left(4096));
  }
  return 0;
}
