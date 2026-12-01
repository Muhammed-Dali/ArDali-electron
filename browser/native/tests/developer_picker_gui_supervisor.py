#!/usr/bin/env python3
"""Supervisor for the developer-only Gecko engine picker GUI validation.

GUI tier only: started by scripts/safe-gui-test.sh --contained (its lock,
1 Hz resource monitor, hard timeout and session cleanup stay in force) through
scripts/gui-test-gate.sh. It owns every process of the test:

* it is a child subreaper: a descendant that double-forks or calls setsid()
  is re-parented here, recorded and terminated, and fails the test;
* the worker never starts the restart itself (SettingsPage's restart hook is
  intercepted). The supervisor validates each requested restart (program,
  exactly one --engine, --wait-for-pid naming the worker that asked) and
  replays it as its own child once that worker has been reaped. Only the
  phase token is the harness's;
* phases run one at a time, each under its own timeout; one window and at
  most one Gecko host exist at any moment; nothing is retried.

Containment, per phase:

* picker and return (Chromium UI only): scripts/gui-netns-exec.sh, a network
  namespace with loopback only and the display through its filesystem socket;
* gecko (the real host), by what the running kernel can enforce
  (isolation_plan; detected, never assumed):
  - Landlock ABI >= 10: the description below (Landlock alone).
  - Landlock ABI 4..9 with unprivileged user namespaces and bubblewrap: the
    "namespaces" containment. The phase runs in a private user + network +
    mount namespace whose root is a tmpfs owned by the sandbox user, with
    read-only binds of /usr, /etc, the repository and the Gecko runtime
    trees, the private storage and evidence writable, every socket
    directory in the bound trees masked, and no /run, /tmp or /var of the
    host. (DaliNira's runtime trust check then sees a root it can trust; in
    a plain user namespace root-owned ancestors look unowned and it refuses.)
    Before the phase command, --enter-namespaces verifies loopback as the
    only interface, no route out, no host service socket and, by a scan of
    the whole visible tree, no socket outside the private storage (else exit
    126, NAMESPACE-ISOLATION-REFUSED); then no_new_privs, every Landlock
    feature of the kernel (TCP rules, abstract scope, RESOLVE_UNIX where
    present) and the seccomp filter with no UDP socket at all.
  - otherwise the phase is refused, naming each guarantee that cannot be
    enforced (SUPERVISOR-REFUSED); nothing runs uncontained.
  With Landlock alone the whole phase tree runs with no network at all
  (deny_network: no_new_privs, Landlock ABI >= 10 and a seccomp socket
  filter): no TCP or UDP bind, connect or send on any port or address, no
  other IP protocol (ICMP, MPTCP, UDP-Lite, raw, SCTP, ...), no io_uring, and
  no Unix socket made outside the tree (resolved, D-Bus, Avahi, journald,
  abstract sockets) except the X display's socket file, reached through a
  path DISPLAY. The phase's one page comes through a test-owned SOCKS5
  fixture that the worker serves on a Unix socket in private storage (made
  inside the contained tree, so reachable without any rule): a private copy
  of the host package sends every Gecko request there
  (network.proxy.socks = file:///<socket>, remote DNS, the production
  no-bypass pins kept), and the fixture answers only
  http://picker.dalinira-picker.test/picker. As further layers, that copy maps
  every name to 127.0.0.1 (network.dns.forceResolve) and turns DNS over HTTPS
  off;
  DaliNira's Qt side gets a dead http proxy in its environment; every
  connected inet socket of every readable descendant is watched (per network
  namespace) and a non-loopback one fails the test at once.

All storage (HOME, XDG directories, runtime directory, browser profile) is a
private 0700 directory removed afterwards; evidence is kept in --evidence-dir.
The Gecko runtime is snapshotted before and after: it must not change.

--self-test runs the same supervision with a fake worker (no display, no
engine, no Gecko) and checks that escapes, egress, bad restart requests and
timeouts are caught. It is a non-GUI test.

--contained-check runs one non-GUI worker mode under the Gecko phase's
containment, with the same supervision: socks-selftest (the SOCKS fixture's
protocol, refusals, limits, cleanup and inheritance) or socks-gecko-headless
(the real Gecko host, headless, loading the fixture through the socket) or
newtab-parity (the Gecko New Tab's favicons, search animation and search
suggestions on the real host) or context-menu (right-clicks in a fixture page
reaching DaliNira's native menus on the real host); the real-host checks are
opt-in with DALINIRA_GECKO_HOST_TESTS=1 like the other real-host tests.
"""
import argparse, ctypes, errno, hashlib, json, os, pathlib, shutil, signal, socket, stat, struct, subprocess, sys, tempfile, time

libc = ctypes.CDLL(None, use_errno=True)
PR_SET_SECCOMP, PR_SET_CHILD_SUBREAPER, PR_SET_NO_NEW_PRIVS = 22, 36, 38
SECCOMP_MODE_FILTER = 2
SYS_LANDLOCK_CREATE_RULESET, SYS_LANDLOCK_ADD_RULE, SYS_LANDLOCK_RESTRICT_SELF = 444, 445, 446
LANDLOCK_CREATE_RULESET_VERSION = 1
LANDLOCK_NETWORK_ABI = 10                              # UDP rules (ABI 10), RESOLVE_UNIX (ABI 9)
LANDLOCK_ACCESS_FS_REFER = 1 << 13
LANDLOCK_ACCESS_FS_RESOLVE_UNIX = 1 << 16
LANDLOCK_ACCESS_NET_ALL = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3)  # bind/connect TCP, bind/connect+send UDP
LANDLOCK_ACCESS_NET_TCP = (1 << 0) | (1 << 1)                          # bind/connect TCP (ABI 4)
LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET = 1 << 0
LANDLOCK_RULE_PATH_BENEATH = 1
O_PATH = 0o10000000
MSG_FASTOPEN = 0x20000000
DEAD_PROXY_PORT = 9
TEST_DOMAIN = "dalinira-picker.test"
CONTAINED_CHECKS = {"socks-selftest": "--picker-socks-selftest", "socks-gecko-headless": "--picker-socks-gecko-headless",
                    "newtab-parity": "--gecko-newtab-parity", "newtab-load": "--gecko-newtab-load",
                    "context-menu": "--gecko-context-menu", "context-menu-x11": "--gecko-context-menu-x11",
                    "newtab-security": "--real-newtab", "page-operations": "--gecko-page-operations",
                    "tab-sleep-policy": "--tab-sleep-policy-check", "lifecycle": "--gecko-lifecycle", "lifecycle-races": "--gecko-lifecycle-races",
                    "lifecycle-production": "--gecko-lifecycle-production", "translation-data": "--gecko-translation-data",
                    "translation-reference": "--translation-reference"}
CONTAINED_CHECKS["translation-production"] = "--gecko-translation-production"
CONTAINED_CHECKS["audio-probe"] = "--gecko-audio-probe"
CONTAINED_CHECKS["audio-operations"] = "--gecko-audio-operations"
CONTAINED_CHECKS["audio-live"] = "--gecko-audio-live"
CONTAINED_CHECKS["cookie-banners"] = "--gecko-cookie-banners"
CONTAINED_CHECKS["network-resilience"] = "--gecko-network-resilience"
CONTAINED_CHECKS["page-tools"] = "--gecko-page-tools"
CONTAINED_CHECKS["navigation"] = "--gecko-navigation"
CONTAINED_CHECKS["navigation-x11"] = "--gecko-navigation-x11"
CONTAINED_CHECKS["private-windows"] = "--gecko-private-windows"
CONTAINED_CHECKS["page-tools-x11"] = "--gecko-page-tools-x11"
CONTAINED_CHECKS["audio-reference"] = "--audio-reference"
CONTAINED_CHECKS["standard-fonts"] = "--gecko-standard-fonts"
CONTAINED_CHECKS["privacy-reset"] = "--gecko-privacy-reset"
REAL_HOST_CHECKS = {"socks-gecko-headless", "newtab-parity", "newtab-load", "context-menu", "newtab-security", "page-operations", "lifecycle", "lifecycle-races", "lifecycle-production", "translation-data"}  # real host opt-in
REAL_HOST_CHECKS.add("translation-production")
REAL_HOST_CHECKS.add("audio-probe")
REAL_HOST_CHECKS.add("audio-operations")
REAL_HOST_CHECKS.add("audio-live")
REAL_HOST_CHECKS.add("cookie-banners")
REAL_HOST_CHECKS.add("network-resilience")
REAL_HOST_CHECKS.add("page-tools")
REAL_HOST_CHECKS.add("navigation")
REAL_HOST_CHECKS.add("private-windows")
REAL_HOST_CHECKS.add("standard-fonts")
REAL_HOST_CHECKS.add("privacy-reset")
GUI_CHECKS = {"context-menu-x11", "page-tools-x11", "navigation-x11"}


class RulesetAttr(ctypes.Structure):
    _fields_ = [("handled_access_fs", ctypes.c_uint64), ("handled_access_net", ctypes.c_uint64), ("scoped", ctypes.c_uint64)]


class PathBeneathAttr(ctypes.Structure):
    _pack_ = 1
    _layout_ = "ms"
    _fields_ = [("allowed_access", ctypes.c_uint64), ("parent_fd", ctypes.c_int32)]


def landlock_abi():
    return libc.syscall(SYS_LANDLOCK_CREATE_RULESET, None, ctypes.c_size_t(0), LANDLOCK_CREATE_RULESET_VERSION)


def socket_seccomp_program(allow_udp=True):
    """x86_64 only. socket(): AF_UNIX, NETLINK route/uevent, and TCP or UDP over
    AF_INET/AF_INET6 (Landlock then denies every TCP/UDP bind, connect and
    send); everything else (ICMP, MPTCP, UDP-Lite, raw, packet, SCTP and the
    other module-backed families, before any autoload) is EACCES. socketpair()
    AF_UNIX only; no io_uring (it would bypass this filter); no TCP Fast Open;
    no foreign-architecture or x32 syscalls."""
    allow, deny, nosys = 0x7FFF0000, 0x00050000 | errno.EACCES, 0x00050000 | errno.ENOSYS
    LD, JEQ, JGE, JSET, AND, RET = 0x20, 0x15, 0x35, 0x45, 0x54, 0x06
    arg = lambda i: 16 + 8 * i                          # low 32 bits of seccomp_data.args[i]
    prog, jumps, labels = [], [], {}

    def op(code, k=0, jt=None, jf=None):
        prog.append([code, 0, 0, k])
        jumps.append((len(prog) - 1, jt, jf))

    def label(name):
        labels[name] = len(prog)

    op(LD, 4); op(JEQ, 0xC000003E, None, "deny")       # AUDIT_ARCH_X86_64
    op(LD, 0); op(JGE, 0x40000000, "deny", None)       # x32
    op(JEQ, 425, "nosys", None)                        # io_uring_setup
    op(JEQ, 41, "socket", None)
    op(JEQ, 53, "socketpair", None)
    op(JEQ, 44, "flags3", None)                        # sendto
    op(JEQ, 307, "flags3", None)                       # sendmmsg
    op(JEQ, 46, "flags2", "allow")                     # sendmsg
    label("flags3"); op(LD, arg(3)); op(JSET, MSG_FASTOPEN, "deny", "allow")
    label("flags2"); op(LD, arg(2)); op(JSET, MSG_FASTOPEN, "deny", "allow")
    label("socketpair"); op(LD, arg(0)); op(JEQ, socket.AF_UNIX, "allow", "deny")
    label("socket"); op(LD, arg(0))
    op(JEQ, socket.AF_UNIX, "allow", None)
    op(JEQ, socket.AF_NETLINK, "netlink", None)
    op(JEQ, socket.AF_INET, "inet", None)
    op(JEQ, socket.AF_INET6, "inet", "deny")
    label("netlink"); op(LD, arg(2)); op(JEQ, 0, "allow", None); op(JEQ, 15, "allow", "deny")  # ROUTE, KOBJECT_UEVENT
    label("inet"); op(LD, arg(1)); op(AND, 0xF)
    op(JEQ, socket.SOCK_STREAM, "stream", None); op(JEQ, socket.SOCK_DGRAM, "dgram", "deny")
    label("stream"); op(LD, arg(2)); op(JEQ, 0, "allow", None); op(JEQ, socket.IPPROTO_TCP, "allow", "deny")
    if allow_udp:
        label("dgram"); op(LD, arg(2)); op(JEQ, 0, "allow", None); op(JEQ, socket.IPPROTO_UDP, "allow", "deny")
    else:  # namespace containment: no UDP socket can be made at all
        label("dgram"); op(LD, 0); op(JEQ, 0, "deny", "deny")
    label("allow"); op(RET, allow)
    label("deny"); op(RET, deny)
    label("nosys"); op(RET, nosys)
    for i, jt, jf in jumps:
        for slot, name in ((1, jt), (2, jf)):
            if name is not None:
                prog[i][slot] = labels[name] - i - 1
    return b"".join(struct.pack("<HBBI", *ins) for ins in prog)


SECCOMP_PROGRAM = socket_seccomp_program()
SECCOMP_PROGRAM_NO_UDP = socket_seccomp_program(allow_udp=False)


def deny_network(unix_sockets, abi=None, namespaces=False):
    """In the child, before exec, for the whole process tree it starts (the
    restrictions are inherited across fork, exec and new namespaces and cannot
    be lifted): no_new_privs; Landlock denies every TCP and UDP bind, connect
    and send (no port is allowed, so no address is reachable), every Unix
    socket made outside this tree except the files in UNIX_SOCKETS (the X
    display), and every abstract Unix socket made outside this tree; then the
    seccomp filter above. A ruleset that handles any filesystem right also
    denies moving files between directories (REFER, EXDEV) unless granted:
    granted everywhere, so renames behave as without the ruleset."""
    if libc.prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0:
        os._exit(120)
    abi = landlock_abi() if abi is None else abi
    # Every Landlock feature this kernel has. In namespace containment the
    # features below ABI 10 are a further layer: the network namespace and the
    # private mount namespace already give UDP / host-socket isolation.
    fs = LANDLOCK_ACCESS_FS_REFER | (LANDLOCK_ACCESS_FS_RESOLVE_UNIX if abi >= 9 else 0)
    net = LANDLOCK_ACCESS_NET_ALL if abi >= LANDLOCK_NETWORK_ABI else LANDLOCK_ACCESS_NET_TCP if abi >= 4 else 0
    scope = LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET if abi >= 6 else 0
    if abi < LANDLOCK_NETWORK_ABI and not namespaces:
        os._exit(125)  # never a weaker Landlock-only containment
    if abi >= 1:
        attr = RulesetAttr(fs, net, scope)
        size = ctypes.sizeof(attr) if abi >= 6 else (16 if abi >= 4 else 8)
        fd = libc.syscall(SYS_LANDLOCK_CREATE_RULESET, ctypes.byref(attr), ctypes.c_size_t(size), 0)
        if fd < 0:
            os._exit(121)
    else:
        fd = -1
    if fd < 0:  # no Landlock at all (namespace containment only)
        apply_seccomp(SECCOMP_PROGRAM_NO_UDP if namespaces else SECCOMP_PROGRAM)
        return
    root = os.open("/", O_PATH | os.O_CLOEXEC)
    rule = PathBeneathAttr(LANDLOCK_ACCESS_FS_REFER, root)
    if libc.syscall(SYS_LANDLOCK_ADD_RULE, fd, LANDLOCK_RULE_PATH_BENEATH, ctypes.byref(rule), 0) != 0:
        os._exit(122)
    os.close(root)
    for path in unix_sockets:
        target = os.open(path, O_PATH | os.O_NOFOLLOW | os.O_CLOEXEC)
        if not stat.S_ISSOCK(os.fstat(target).st_mode):
            os._exit(122)
        if fs & LANDLOCK_ACCESS_FS_RESOLVE_UNIX:
            rule = PathBeneathAttr(LANDLOCK_ACCESS_FS_RESOLVE_UNIX, target)
            if libc.syscall(SYS_LANDLOCK_ADD_RULE, fd, LANDLOCK_RULE_PATH_BENEATH, ctypes.byref(rule), 0) != 0:
                os._exit(122)
        os.close(target)
    if libc.syscall(SYS_LANDLOCK_RESTRICT_SELF, fd, 0) != 0:
        os._exit(123)
    os.close(fd)
    apply_seccomp(SECCOMP_PROGRAM_NO_UDP if namespaces else SECCOMP_PROGRAM)


def apply_seccomp(program):
    filters = ctypes.create_string_buffer(program)
    fprog = ctypes.create_string_buffer(struct.pack("<HxxxxxxQ", len(program) // 8, ctypes.addressof(filters)))
    if libc.prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, ctypes.c_void_p(ctypes.addressof(fprog)), 0, 0) != 0:
        os._exit(124)


# ---------------------------------------------------------------------------
# Isolation plan: what this kernel can enforce for a real-Gecko phase.
#
# Every guarantee must hold, by one of two mechanisms:
#   guarantee                       "landlock" (ABI >= 10)        "namespaces" (otherwise)
#   no TCP egress                   Landlock TCP rules            network namespace (lo only)
#                                                                 + Landlock TCP rules (ABI >= 4)
#   no UDP egress                   Landlock UDP rules            network namespace (lo only)
#                                                                 + seccomp: no UDP socket at all
#   no host pathname Unix socket    Landlock RESOLVE_UNIX         private mount namespace: tmpfs
#                                                                 root, read-only binds, socket
#                                                                 directories masked, scanned
#                                                                 + RESOLVE_UNIX (ABI >= 9)
#   no abstract Unix socket         Landlock scope (ABI >= 6)     network namespace (abstract
#                                                                 sockets are per namespace)
#                                                                 + Landlock scope (ABI >= 6)
#   other IP protocols, io_uring,   seccomp (both)                seccomp (both)
#   TCP Fast Open, x32
# The namespace mechanism needs unprivileged user namespaces and bubblewrap;
# it is tried, never assumed. Without either mechanism the phase is refused,
# naming the guarantee that cannot be enforced. Nothing runs uncontained.

HOST_SERVICE_SOCKETS = ("/run/systemd/resolve/io.systemd.Resolve", "/run/dbus/system_bus_socket", "/run/avahi-daemon/socket",
                        "/run/systemd/journal/socket", "/run/user/{uid}/bus", "/run/user/{uid}/pipewire-0",
                        "/run/user/{uid}/pulse/native", "/run/nscd/socket", "/run/cups/cups.sock")


def namespaces_usable():
    """bubblewrap making an unprivileged user + network + mount namespace with
    a private root, tried: (bwrap path, None) or (None, why not)."""
    bwrap = shutil.which("bwrap")
    if not bwrap:
        return None, "bubblewrap (bwrap) is not installed"
    probe = [bwrap, "--unshare-user", "--unshare-net", "--unshare-ipc", "--tmpfs", "/", "--ro-bind", "/usr", "/usr"]
    for name in sorted(os.listdir("/")):
        if os.path.islink("/" + name):
            probe += ["--symlink", os.readlink("/" + name), "/" + name]
    probe += ["--", sys.executable, "-I", "-c", "import socket; assert [n for _, n in socket.if_nameindex()] == ['lo']"]
    try:
        p = subprocess.run(probe, capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError) as e:
        return None, f"bubblewrap could not run: {e}"
    if p.returncode != 0:
        return None, "unprivileged user/network/mount namespaces are unavailable: " + (p.stderr.strip() or f"exit {p.returncode}")[:300]
    return bwrap, None


def isolation_plan():
    """("landlock", None), ("namespaces", bwrap) or (None, the missing guarantees)."""
    abi = max(landlock_abi(), 0)
    if abi >= LANDLOCK_NETWORK_ABI:
        return "landlock", None
    bwrap, why = namespaces_usable()
    if bwrap and abi >= 4:
        return "namespaces", bwrap
    if bwrap:  # the worker requires every TCP connect refused (EACCES) in the namespace too
        return None, f"TCP connect denial inside the namespace (Landlock ABI {abi} has no TCP rules, ABI 4 / Linux 6.7 needed)"
    missing = [f"UDP egress denial (Landlock ABI {abi} has no UDP rules, ABI 10 needed; and {why})"]
    if abi < 9:
        missing.append(f"host Unix socket denial (Landlock ABI {abi} has no RESOLVE_UNIX, ABI 9 needed; and no private mount namespace)")
    if abi < 6:
        missing.append(f"abstract Unix socket denial (Landlock ABI {abi} has no scope, ABI 6 needed; and no network namespace)")
    return None, "; ".join(missing)


def socket_directories(tops, allowed):
    """Directories holding a Unix socket file below `tops` (host-side scan of
    what a sandbox would bind), except under `allowed`."""
    found = set()
    for top in tops:
        for root, dirs, files in os.walk(top, followlinks=False):
            if root.startswith(("/proc", "/sys", "/dev")):
                dirs[:] = []
                continue
            for name in files:
                path = os.path.join(root, name)
                try:
                    if stat.S_ISSOCK(os.lstat(path).st_mode) and not any(path == a or path.startswith(a.rstrip("/") + "/") for a in allowed):
                        found.add(root)
                except OSError:
                    pass
    return sorted(found)


def namespace_command(bwrap, command, readonly, writable, unix_sockets, workdir):
    """The phase command in a private user + network + mount namespace: a tmpfs
    root with read-only system and build trees, the private storage and
    evidence writable, the X display socket (if any) as the only host socket;
    every other socket directory in the bound trees is masked. The supervisor
    itself then verifies and locks it down (--enter-namespaces) before exec."""
    args = [bwrap, "--unshare-user", "--unshare-net", "--unshare-ipc", "--unshare-uts", "--die-with-parent", "--tmpfs", "/"]
    for name in sorted(os.listdir("/")):
        if os.path.islink("/" + name):
            args += ["--symlink", os.readlink("/" + name), "/" + name]
    args += ["--ro-bind", "/usr", "/usr", "--ro-bind", "/etc", "/etc", "--proc", "/proc", "--dev", "/dev",
             "--ro-bind", "/sys", "/sys", "--tmpfs", "/tmp", "--tmpfs", "/run", "--tmpfs", "/var", "--dir", "/var/tmp",
             "--symlink", "../run", "/var/run"]
    for extra in ("/var/cache/fontconfig", "/var/lib/dbus/machine-id"):
        if os.path.exists(extra):
            args += ["--ro-bind", extra, extra]
    for path in readonly:
        args += ["--ro-bind", path, path]
    for path in writable:
        args += ["--bind", path, path]
    for path in unix_sockets:
        args += ["--bind", path, path]
    for directory in socket_directories(["/usr", "/etc"] + list(readonly), list(writable) + list(unix_sockets)):
        args += ["--tmpfs", directory]
    config = {"uid": os.getuid(), "allowed": list(writable) + list(unix_sockets), "unixSockets": list(unix_sockets)}
    return args + ["--chdir", workdir, "--", sys.executable, "-I", os.path.abspath(__file__), "--enter-namespaces",
                   json.dumps(config), "--"] + list(command)


def enter_namespaces(config, command):
    """Inside the namespace sandbox, before the phase command: verify (no route
    out, only lo, no host socket visible anywhere), then no_new_privs, every
    Landlock feature of the kernel and the no-UDP seccomp filter; exec. Any
    failed check refuses the phase (exit 126) with the exact reason."""
    problems = []
    names = [n for _, n in socket.if_nameindex()]
    if names != ["lo"]:
        problems.append(f"network interfaces {names}, expected only lo")
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        probe.connect(("198.51.100.1", 53))  # TEST-NET-2; a connect only sets the peer
        problems.append("an IPv4 route out of the namespace exists")
    except OSError as e:
        if e.errno != errno.ENETUNREACH:
            problems.append(f"IPv4 route check: {errno.errorcode.get(e.errno, e.errno)}")
    finally:
        probe.close()
    for template in HOST_SERVICE_SOCKETS:
        path = template.format(uid=config["uid"])
        if os.path.lexists(path):
            problems.append(f"host socket {path} is visible")
    allowed = [a.rstrip("/") for a in config["allowed"]]
    stack = ["/"]
    while stack and len(problems) < 8:
        directory = stack.pop()
        try:
            entries = list(os.scandir(directory))
        except OSError:
            continue
        for entry in entries:
            if entry.path in ("/proc", "/sys", "/dev"):
                continue
            if entry.is_dir(follow_symlinks=False):
                stack.append(entry.path)
            elif not entry.is_file(follow_symlinks=False) and not entry.is_symlink():
                try:
                    if stat.S_ISSOCK(entry.stat(follow_symlinks=False).st_mode) and \
                            not any(entry.path == a or entry.path.startswith(a + "/") for a in allowed):
                        problems.append(f"socket {entry.path} is visible")
                except OSError:
                    pass
    if problems:
        print("NAMESPACE-ISOLATION-REFUSED " + "; ".join(problems), flush=True)
        os._exit(126)
    deny_network(config["unixSockets"], namespaces=True)
    os.execvp(command[0], command)


def path_display_xauthority(source, target, number):
    """libxcb reaches the display by its socket path only when DISPLAY is that
    path (with DISPLAY=:N it tries the abstract socket first, which Landlock's
    scope refuses with EPERM, and does not fall back). For a path DISPLAY it
    looks up the cookie of display 0: copy this display's entries as display 0."""
    data, entries, i = pathlib.Path(source).read_bytes(), [], 0
    while i < len(data):
        family = data[i:i + 2]; i += 2
        fields = []
        for _ in range(4):
            n = struct.unpack(">H", data[i:i + 2])[0]
            fields.append(data[i + 2:i + 2 + n]); i += 2 + n
        if fields[1] == str(number).encode():
            fields[1] = b"0"
            entries.append(family + b"".join(struct.pack(">H", len(f)) + f for f in fields))
    if not entries:
        raise Failure(f"no X authority entry for display {number}")
    fd = os.open(target, os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW, 0o600)
    with os.fdopen(fd, "wb") as f:
        f.write(b"".join(entries))


# ---------------------------------------------------------------------------
# Process ownership

def proc_table():
    table = {}
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        try:
            text = pathlib.Path(f"/proc/{entry}/stat").read_text()
        except OSError:
            continue
        close = text.rfind(")")
        fields = text[close + 2:].split()
        table[int(entry)] = {"ppid": int(fields[1]), "sid": int(fields[3]), "state": fields[0], "comm": text[text.find("(") + 1:close]}
    return table


def descendants(root_pid):
    table = proc_table()
    children = {}
    for pid, info in table.items():
        children.setdefault(info["ppid"], []).append(pid)
    out, stack = [], list(children.get(root_pid, []))
    while stack:
        pid = stack.pop()
        if table[pid]["state"] != "Z":
            out.append(pid)
        stack.extend(children.get(pid, []))
    return out, table


def reap():
    while True:
        try:
            pid, _ = os.waitpid(-1, os.WNOHANG)
        except ChildProcessError:
            return
        if pid == 0:
            return


def terminate_all(root_pid, grace=3.0):
    """TERM, then KILL, every descendant (adopted orphans included)."""
    killed = []
    for sig in (signal.SIGTERM, signal.SIGKILL):
        pids, table = descendants(root_pid)
        for pid in pids:
            try:
                os.kill(pid, sig)
                killed.append({"pid": pid, "comm": table[pid]["comm"], "signal": int(sig)})
            except ProcessLookupError:
                pass
        deadline = time.monotonic() + grace
        while time.monotonic() < deadline and descendants(root_pid)[0]:
            reap()
            time.sleep(0.05)
    reap()
    return killed


# ---------------------------------------------------------------------------
# Socket watch: every inet socket of every descendant, in its own namespace.

def _hex_ip_is_local(hexaddr):
    host = hexaddr.split(":")[0]
    if set(host) == {"0"}:
        return True                                   # unconnected / any
    if len(host) == 8:
        return host.endswith("7F")                    # 127.0.0.0/8 (little endian)
    return host in ("00000000000000000000000001000000",) or (host.startswith("0000000000000000FFFF0000") and host.endswith("7F"))


def socket_violations(pids):
    found = set()
    for pid in pids:
        inodes = set()
        try:
            for fd in os.listdir(f"/proc/{pid}/fd"):
                try:
                    target = os.readlink(f"/proc/{pid}/fd/{fd}")
                except OSError:
                    continue
                if target.startswith("socket:["):
                    inodes.add(target[8:-1])
        except OSError:
            continue                                   # not readable (sandboxed Gecko children): reported separately
        if not inodes:
            continue
        for table in ("tcp", "tcp6", "udp", "udp6"):
            try:
                lines = pathlib.Path(f"/proc/{pid}/net/{table}").read_text().splitlines()[1:]
            except OSError:
                continue
            for line in lines:
                f = line.split()
                if len(f) > 9 and f[9] in inodes and not _hex_ip_is_local(f[2]):
                    found.add(f"{pid} {table} {f[1]} -> {f[2]}")
    return sorted(found)


# ---------------------------------------------------------------------------
# Runtime integrity

def runtime_snapshot(gre):
    entries = {}
    for base, dirs, files in os.walk(gre, followlinks=False):
        for name in dirs + files:
            p = pathlib.Path(base) / name
            s = p.lstat()
            entries[str(p.relative_to(gre))] = [s.st_mode, s.st_size, s.st_mtime_ns]
    hashes = {}
    for name in ("firefox", "libxul.so", "omni.ja", "greprefs.js"):
        p = pathlib.Path(gre) / name
        if p.exists():
            hashes[name] = hashlib.file_digest(open(p, "rb"), "sha256").hexdigest()
    return {"entries": entries, "hashes": hashes}


# ---------------------------------------------------------------------------
# Phases

class Failure(Exception):
    pass


class Supervisor:
    def __init__(self, args):
        self.args = args
        self.me = os.getpid()
        self.sid = os.getsid(0)
        self.events = []
        self.evidence = pathlib.Path(args.evidence_dir) / (time.strftime("developer-picker-%Y%m%d-%H%M%S") + f"-{self.me}")
        self.evidence.mkdir(parents=True, mode=0o700)
        self.storage = pathlib.Path(tempfile.mkdtemp(prefix="dpk-", dir="/tmp"))  # short: Unix socket paths
        os.chmod(self.storage, 0o700)
        self.display_socket = None                    # the one Unix socket file of the host the Gecko phase may reach
        self.socks_socket = str(self.storage / "runtime/socks")  # made by the worker, inside the contained tree
        self.selftest_probes = {}
        # How no-network phases are contained on this kernel (isolation_plan).
        self.containment = "namespaces" if getattr(args, "isolation", None) == "namespaces" else "landlock"
        self.bwrap = getattr(args, "bwrap", None)

    def log(self, **event):
        event["t"] = round(time.monotonic(), 3)
        self.events.append(event)
        print("SUPERVISOR " + json.dumps(event, sort_keys=True), flush=True)

    def base_env(self, containment):
        s = self.storage
        env = {
            "PATH": "/usr/bin:/bin", "LANG": os.environ.get("LANG", "C.UTF-8"),
            "DALINIRA_GUI_TESTS": "1", "DALINIRA_PICKER_SANDBOX": "1", "DALINIRA_GECKO_PICKER_CONTAINED": "1",
            "DALINIRA_PICKER_CONTAINMENT": containment, "DALINIRA_PICKER_EVIDENCE": str(self.evidence),
            "DALINIRA_PICKER_DATA": str(s / "data"), "QT_QPA_PLATFORM": "xcb",
        }
        if self.args.self_test:
            env["DNG_FAKE_PROGRAM"] = os.environ.get("DNG_FAKE_PROGRAM", "")
        if os.environ.get("DALINIRA_UI_LANGUAGE"):
            env["DALINIRA_UI_LANGUAGE"] = os.environ["DALINIRA_UI_LANGUAGE"]
        return env

    def landlock_env(self, display=True):
        s = self.storage
        dead = f"http://127.0.0.1:{DEAD_PROXY_PORT}"
        env = self.base_env(self.containment)
        env.update({
            "HOME": str(s / "home"), "XDG_CONFIG_HOME": str(s / "home/.config"), "XDG_CACHE_HOME": str(s / "home/.cache"),
            "XDG_DATA_HOME": str(s / "home/.local/share"), "XDG_STATE_HOME": str(s / "home/.local/state"),
            "XDG_RUNTIME_DIR": str(s / "runtime"), "TMPDIR": str(s / "tmp"),
            "DBUS_SESSION_BUS_ADDRESS": "disabled:", "NO_AT_BRIDGE": "1",
            "http_proxy": dead, "https_proxy": dead, "all_proxy": dead, "HTTP_PROXY": dead, "HTTPS_PROXY": dead,
            "ALL_PROXY": dead, "no_proxy": "localhost,127.0.0.1", "NO_PROXY": "localhost,127.0.0.1",
            "DALINIRA_GECKO_HOST_APP": str(s / "host-app"), "DALINIRA_PICKER_SOCKS": self.socks_socket,
        })
        if self.args.self_test:
            env["DALINIRA_PICKER_SELFTEST_PROBES"] = json.dumps(self.selftest_probes)
        elif display:
            env["DISPLAY"] = self.display_socket   # the path form: see path_display_xauthority
            env["XAUTHORITY"] = str(s / "runtime/Xauthority-gecko")
        return env

    def run_phase(self, name, command, env, timeout, no_network=False):
        self.log(phase=name, event="start", command=command[-3:] if len(command) > 3 else command)
        started = time.monotonic()
        allowed = [self.display_socket] if self.display_socket else []
        preexec = (lambda: deny_network(allowed)) if no_network else None
        if no_network and self.containment == "namespaces":
            # The namespace sandbox verifies itself and applies Landlock and
            # seccomp inside (mounts are impossible once Landlock is on).
            repo = str(pathlib.Path(__file__).resolve().parents[3])
            readonly = [repo] + [p for p in self.readonly_trees() if not p.startswith(repo + "/") and p != repo]
            command = namespace_command(self.bwrap, command, readonly, [str(self.storage), str(self.evidence)],
                                        allowed, str(self.storage))
            preexec = None
            self.log(phase=name, event="containment", mode="namespaces", landlockAbi=max(landlock_abi(), 0), readonly=readonly)
        elif not (command and str(command[0]).endswith("gui-netns-exec.sh")):
            # No tmpfs root here: the user's home is kept out by Landlock
            # instead (scripts/isolated-test-run.py, after the network
            # restriction above): beneath it only the repository and the
            # Gecko runtime are reachable. (gui-netns-exec.sh builds its own
            # namespaces first, then applies the same as its last step.)
            runner = pathlib.Path(__file__).resolve().parents[3] / "scripts" / "isolated-test-run.py"
            command = [sys.executable, "-I", str(runner)] + list(command)
            env = dict(env, DALINIRA_LANDLOCK_ONLY="1")
            self.log(phase=name, event="containment", mode="landlock-filesystem")
        out = open(self.evidence / f"{name}.log", "wb")
        child = subprocess.Popen(command, env=env, stdout=out, stderr=subprocess.STDOUT, preexec_fn=preexec, cwd=str(self.storage))
        violations, escapes, unreadable, names = [], set(), set(), set()
        inspected, seen = set(), {}  # pids whose sockets could be read at least once; pid -> name
        status, timed_out = None, False
        while True:
            reap_done = child.poll()
            pids, table = descendants(self.me)
            for pid in pids:
                names.add(table[pid]["comm"])
                if table[pid]["sid"] != self.sid:
                    escapes.add(f"{pid} {table[pid]['comm']} left the session (sid {table[pid]['sid']})")
                if table[pid]["ppid"] == self.me and pid != child.pid:
                    escapes.add(f"{pid} {table[pid]['comm']} was re-parented to the supervisor")
                seen[pid] = table[pid]["comm"]
                if not os.access(f"/proc/{pid}/fd", os.R_OK):
                    unreadable.add(f"{pid} {table[pid]['comm']}")
                else:
                    inspected.add(pid)
            v = socket_violations(pids)
            if v:
                violations.extend(v)
                self.log(phase=name, event="egress", sockets=v)
                break
            if reap_done is not None:
                status = reap_done
                break
            if time.monotonic() - started > timeout:
                timed_out = True
                self.log(phase=name, event="timeout", seconds=timeout)
                break
            time.sleep(0.02)
        # Whatever is left of the phase is terminated and reported.
        leftovers, _ = descendants(self.me)
        killed = terminate_all(self.me)
        if child.poll() is None:
            child.kill()
        status = child.wait() if status is None else status
        out.close()
        record = {"phase": name, "exit": status, "timedOut": timed_out, "seconds": round(time.monotonic() - started, 2),
                  "egress": violations, "escapes": sorted(escapes), "leftovers": [k for k in killed if k["pid"] in leftovers],
                  "unreadableProcesses": sorted(unreadable), "processNames": sorted(names),
                  # Unreadable in some sample but never inspected at all (a
                  # brief exec or sandbox-setup window is the readable case).
                  "neverInspected": sorted(f"{pid} {comm}" for pid, comm in seen.items() if pid not in inspected)}
        self.log(event="end", **record)
        if violations:
            raise Failure(f"{name}: non-loopback socket {violations[0]}")
        if timed_out:
            raise Failure(f"{name}: timed out after {timeout}s (terminated)")
        if escapes:
            raise Failure(f"{name}: process escape {sorted(escapes)[0]}")
        if record["leftovers"]:
            raise Failure(f"{name}: descendants outlived the phase: {record['leftovers']}")
        if status != 0:
            raise Failure(f"{name}: worker exit {status}")
        return record

    def result(self, phase, evidence=None):
        path = (evidence or self.evidence) / f"{phase}.json"
        if not path.exists():
            raise Failure(f"{phase}: no result written")
        r = json.loads(path.read_text())
        if not r.get("passed"):
            raise Failure(f"{phase}: worker failed: {r.get('error')}")
        return r

    def validate_restart(self, phase, r, target):
        args = r.get("restartArguments") or []
        pid = str(r.get("workerPid"))
        expected = ["--developer-picker-worker", phase, "--engine", target, "--wait-for-pid", pid]
        if os.path.realpath(r.get("restartProgram", "")) != os.path.realpath(self.args.worker):
            raise Failure(f"{phase}: restart program {r.get('restartProgram')!r} is not the worker")
        if args != expected:
            raise Failure(f"{phase}: restart arguments {args} != {expected}")
        if pathlib.Path(f"/proc/{pid}").exists():
            raise Failure(f"{phase}: --wait-for-pid {pid} is still alive")
        self.log(phase=phase, event="restart-validated", arguments=args)
        return args[2:]

    def selftest_listeners(self):
        # Outside the private storage (which a namespace sandbox binds): these
        # stand for host endpoints the contained tree must not reach.
        self.probe_dir = tempfile.mkdtemp(prefix="dpk-probe-", dir="/tmp")
        made, self.selftest_probes = probe_listeners(self.probe_dir, self.me)
        self.display_socket = self.selftest_probes["display"]
        return made

    def readonly_trees(self):
        """Host trees a contained phase reads: the worker and host package (in
        the repository) and the Gecko runtime with every tree its symlinks
        lead into."""
        trees = []
        for path in (self.args.worker, self.args.host_app):
            if path and os.path.isabs(path) and not path.startswith("/usr/"):
                trees.append(os.path.dirname(os.path.realpath(path)) if os.path.isfile(path) else os.path.realpath(path))
        if self.args.gre:
            # The runtime's own source checkout (the directory with `mach`),
            # plus the exact directory of any link target outside it; never a
            # common ancestor such as the home directory.
            gre = os.path.realpath(self.args.gre)
            checkout = next((str(a) for a in [pathlib.Path(gre), *pathlib.Path(gre).parents]
                             if (a / "mach").is_file()), gre)
            roots = [checkout]
            for root, _, files in os.walk(gre):
                for name in files:
                    link = os.path.join(root, name)
                    if not os.path.islink(link):
                        continue
                    target = os.path.realpath(link)
                    if not any(target == r or target.startswith(r + "/") for r in roots):
                        roots.append(os.path.dirname(target) if os.path.isfile(target) else target)
            trees += roots
        return sorted(set(trees))

    def selftest_arrivals(self, made):
        return {k: n for k, n in probe_arrivals(made).items() if k != "display"}

    def host_app_copy(self):
        src, dst = pathlib.Path(self.args.host_app), self.storage / "host-app"
        if not (src.is_absolute() and (src / "omni.ja").is_file()):
            raise Failure(f"refusing to copy {src!r}: not a built Gecko host package")
        shutil.copytree(src, dst, symlinks=False)
        prefs = dst / "defaults/preferences/dng-host.js"
        production = (src / "defaults/preferences/dng-host.js").read_bytes()
        if b'pref("network.proxy.allow_bypass", false);' not in production or b'pref("network.proxy.failover_direct", false);' not in production:
            raise Failure("the production host package lacks the Step 1 no-bypass pins")
        # Every Gecko request goes to the worker's SOCKS5 fixture on a Unix
        # socket (Gecko: network.proxy.socks = a file: URL; socks_port unused;
        # SOCKS5 with remote DNS, so no name is ever resolved locally).
        socks_uri = pathlib.Path(self.socks_socket).as_uri()
        if not socks_uri.startswith("file:///tmp/dpk-") or '"' in socks_uri or "\\" in socks_uri:
            raise Failure(f"unexpected SOCKS socket URI {socks_uri!r}")
        block = (
            "\n// --- test only (developer picker GUI validation): no network; one local SOCKS fixture ---\n"
            'pref("network.dns.forceResolve", "127.0.0.1");\n'
            'pref("network.trr.mode", 5);\n'
            'pref("network.proxy.type", 1);\n'
            'pref("network.proxy.share_proxy_settings", false);\n'
            'pref("network.proxy.http", "");\npref("network.proxy.http_port", 0);\n'
            'pref("network.proxy.ssl", "");\npref("network.proxy.ssl_port", 0);\n'
            f'pref("network.proxy.socks", "{socks_uri}");\npref("network.proxy.socks_port", 0);\n'
            'pref("network.proxy.socks_version", 5);\npref("network.proxy.socks5_remote_dns", true);\n'
            'pref("network.proxy.no_proxies_on", "");\n'
            f'pref("services.settings.server", "https://remote-settings.{TEST_DOMAIN}/v1");\n'
        ).encode()
        if self.args.contained_check in {"audio-probe", "audio-operations", "audio-live"}:
            # The offline graph fixture uses a real eligible domain served by
            # our HTTP-only Unix SOCKS fixture. Its preload would force TLS.
            # This copied test app has no network, display or normal profile.
            block += b'pref("network.stricttransportsecurity.preloadlist", false);\n'
            # The local grant fixture is also served over the Unix SOCKS
            # endpoint. No actual loopback TCP server/connection is permitted.
            block += b'pref("network.proxy.allow_hijacking_localhost", true);\n'
        with open(prefs, "rb+") as f:
            if f.read() != production:
                raise Failure("host package copy differs from the built package")
            f.write(block)
        (self.evidence / "dng-host-test-block.js").write_bytes(block)

    def make_storage(self):
        for d in ("home/.config", "home/.cache", "home/.local/share", "home/.local/state", "runtime", "tmp", "data"):
            (self.storage / d).mkdir(parents=True, exist_ok=True)
        os.chmod(self.storage / "runtime", 0o700)

    def run_contained_check(self, mode):
        """One non-GUI worker mode under the Gecko phase's containment."""
        a = self.args
        self.make_storage()
        headless = mode in REAL_HOST_CHECKS
        native = mode in GUI_CHECKS
        if headless or native:
            before = runtime_snapshot(a.gre)
            self.host_app_copy()
        if native:
            number = os.environ["DISPLAY"][1:].split(".")[0]
            self.display_socket = f"/tmp/.X11-unix/X{number}"
            if not stat.S_ISSOCK(os.lstat(self.display_socket).st_mode):
                raise Failure("test display socket unavailable")
            path_display_xauthority(os.environ["XAUTHORITY"], self.storage / "runtime/Xauthority-gecko", number)
        env = self.landlock_env(display=native)
        if mode in ("tab-sleep-policy", "translation-reference", "audio-reference"):
            env["QTWEBENGINE_CHROMIUM_FLAGS"] = "--no-sandbox --disable-gpu"
        if native:
            scale = os.environ.get("DALINIRA_GECKO_MENU_SCALE", "1")
            if scale not in ("1", "1.5", "2"):
                raise Failure("unsupported fixed menu test scale")
            env["QT_SCALE_FACTOR"] = scale
        if not native:
            env.pop("DALINIRA_GUI_TESTS")
            env["QT_QPA_PLATFORM"] = "offscreen"
        if headless or native:
            env["DALINIRA_GECKO_HOST_TESTS"] = "1"
        if mode == "newtab-parity" and os.environ.get("DALINIRA_NEWTAB_CUSTOMIZATION_ONLY") == "1":
            env["DALINIRA_NEWTAB_CUSTOMIZATION_ONLY"] = "1"
            if os.environ.get("DALINIRA_NEWTAB_PROVIDER_ONLY") == "1":
                env["DALINIRA_NEWTAB_PROVIDER_ONLY"] = "1"
            if os.environ.get("DALINIRA_NEWTAB_UPLOAD_ONLY") == "1":
                env["DALINIRA_NEWTAB_UPLOAD_ONLY"] = "1"
        # Diagnosis only: a copy of a real profile's New Tab inputs (read-only source).
        if mode == "newtab-load" and os.environ.get("DALINIRA_NEWTAB_PROFILE_SOURCE"):
            env["DALINIRA_NEWTAB_PROFILE_SOURCE"] = os.environ["DALINIRA_NEWTAB_PROFILE_SOURCE"]
        command = [a.worker, CONTAINED_CHECKS[mode]]
        if mode == "audio-live":
            # Live media needs a real-time audio output: a private PipeWire
            # stack in this phase's tree whose only sink discards the audio
            # (no device, no user sound server; it stops with the worker).
            wrapper = pathlib.Path(__file__).resolve().parent / "private_audio_sink.sh"
            command = ["/usr/bin/bash", str(wrapper), str(self.storage / "audio")] + command
        if mode == "newtab-security":
            import importlib.util
            fixture = pathlib.Path(__file__).resolve().parents[3] / "tools/test_gecko_newtab_security.py"
            spec = importlib.util.spec_from_file_location("newtab_security_fixture", fixture)
            module = importlib.util.module_from_spec(spec)
            bytecode = sys.dont_write_bytecode
            sys.dont_write_bytecode = True
            try:
                spec.loader.exec_module(module)
            finally:
                sys.dont_write_bytecode = bytecode
            instrumented = self.storage / "security-app"
            module.prepare(self.storage / "host-app", instrumented)
            env["DALINIRA_GECKO_HOST_APP"] = str(instrumented)
            command.append("--security-fixture")
        try:
            if mode == "standard-fonts":
                record = self.run_standard_fonts(command, env)
            elif mode == "privacy-reset":
                record = self.run_privacy_reset(command, env)
            elif mode == "newtab-parity" and os.environ.get("DALINIRA_NEWTAB_PROVIDER_RESTART") == "1":
                stages, names = [], set()
                for provider in ("Google", "DuckDuckGo", "Startpage", "Mojeek"):
                    for phase in ("write", "read"):
                        stage = f"provider-{provider.lower()}-{phase}"
                        stage_evidence = self.evidence / stage
                        stage_evidence.mkdir()
                        stage_env = dict(env, DALINIRA_NEWTAB_CUSTOMIZATION_ONLY="1",
                                         DALINIRA_NEWTAB_PROVIDER_ONLY="1", DALINIRA_RESTART_PROVIDER=provider,
                                         DALINIRA_RESTART_PHASE=phase, DALINIRA_PICKER_EVIDENCE=str(stage_evidence))
                        record = self.run_phase(stage, command, stage_env, a.gecko_timeout, no_network=True)
                        names.update(record["processNames"])
                        result = self.result(mode, stage_evidence)
                        if result.get("restartProvider") != provider or result.get("restartPhase") != phase:
                            raise Failure(f"{stage}: restart evidence mismatch")
                        stages.append({"provider": provider, "phase": phase, "passed": True,
                                       "evidence": str(stage_evidence)})
                record["processNames"] = sorted(names)
                (self.evidence / f"{mode}.json").write_text(json.dumps({"passed": True, "restartStages": stages}, indent=2))
            else:
                record = self.run_phase(mode, command, env, a.gecko_timeout, no_network=True)
        finally:
            if mode == "newtab-security":
                for i, path in enumerate(sorted((self.storage / "tmp").rglob("host-output.log"))):
                    shutil.copy2(path, self.evidence / f"newtab-security-host-{i}.log")
        if mode in ("tab-sleep-policy", "translation-reference"):
            # This assertion-based shared logic suite emits a fixed footer,
            # rather than the GUI worker's JSON. The same process/egress
            # checks above apply, with private Chromium profile/cache paths.
            log = (self.evidence / f"{mode}.log").read_text(errors="replace")
            footer = "=== ALL SHARED TAB SLEEPING POLICY TESTS PASSED ===" if mode == "tab-sleep-policy" else "=== REFERENCE TRANSLATION CHECKS PASSED ==="
            if footer not in log:
                raise Failure(f"{mode}: success footer missing")
            (self.evidence / f"{mode}.json").write_text(json.dumps({"passed": True, "log": f"{mode}.log"}))
        self.result(mode)
        if headless or native:
            gpu = [n for n in record["processNames"] if "gpu" in n.lower()]
            if headless and gpu:
                raise Failure(f"{mode}: a GPU process ran: {gpu}")
            after = runtime_snapshot(a.gre)
            if after != before:
                raise Failure("the Gecko runtime changed during the check")
            self.log(event="runtime-unchanged", entries=len(after["entries"]), hashes=after["hashes"])

    # The bundled standard fonts on the real host: each stage is one DaliNira
    # start (worker) in the same private storage, so a stage's setting change
    # is what the next start reads. (name, Katı = strict resist fingerprinting,
    # ETP mode, Katı font switch, Sıkı font switch, expected state, inherited
    # fontconfig, broken bundle copy, turn the governing switch on while running).
    # "keep" stores nothing (a never-stored key keeps its default); "absent"
    # removes the Katı font key and the legacy privacy/standardFonts key.
    # "warm-up" is the profile's first start: uBlock Origin is preinstalled
    # while the probe page loads, so the page runs under other conditions
    # than in every later start (measured 2026-11-25: document.fonts.ready
    # resolved only there, and once the Devanagari and Thai monospace
    # fallback differed). It is recorded, never compared.
    FONT_STAGES = [
        ("warm-up", "1", "keep", "0", "keep", "off", "system", False, False),
        ("off-system", "1", "keep", "0", "keep", "off", "system", False, True),
        ("active-system", "1", "keep", "keep", "keep", "active", "system", False, False),
        ("active-minimal", "1", "keep", "1", "keep", "active", "minimal", False, False),
        ("off-minimal", "1", "keep", "0", "keep", "off", "minimal", False, False),
        ("bundle-missing", "1", "keep", "1", "keep", "unavailable-bundle-missing", "system", True, False),
        # Katı with no font choice stored: the Katı font switch defaults to on.
        ("kati-default", "1", "keep", "absent", "keep", "active", "system", False, False),
        # Katı off, ETP and Sıkı font switch never stored: ETP strict (Sıkı), fonts off.
        ("siki-default", "0", "keep", "keep", "keep", "off", "system", False, False),
        ("siki-active", "0", "keep", "keep", "1", "active", "system", False, False),
        ("siki-active-minimal", "0", "keep", "keep", "keep", "active", "minimal", False, False),
        # Standard ETP with Katı off: both font switches on, still not applied.
        ("standard-unsupported", "0", "standard", "1", "1", "unavailable-unsupported-mode", "system", False, False),
    ]
    # Katı off: no letterboxing; the unletterboxed page area comes from here.
    FONT_UNLETTERBOXED_REFERENCE = "standard-unsupported"

    def minimal_fontconfig(self):
        """A second "system font environment": only DejaVu and Liberation."""
        for d in ("/usr/share/fonts/TTF", "/usr/share/fonts/liberation"):
            if not os.path.isdir(d):
                raise Failure(f"minimal font environment unavailable: {d} missing")
        root = self.storage / "fontconfig-minimal"
        (root / "cache").mkdir(parents=True)
        conf = root / "fonts.conf"
        conf.write_text(
            '<?xml version="1.0"?>\n<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">\n<fontconfig>\n'
            '  <dir>/usr/share/fonts/TTF</dir>\n  <dir>/usr/share/fonts/liberation</dir>\n'
            f'  <cachedir>{root / "cache"}</cachedir>\n'
            '  <selectfont><rejectfont><glob>/usr/share/fonts/TTF/*</glob></rejectfont>'
            '<acceptfont><glob>/usr/share/fonts/TTF/DejaVu*</glob></acceptfont></selectfont>\n'
            '  <alias><family>sans-serif</family><prefer><family>DejaVu Sans</family></prefer></alias>\n'
            '  <alias><family>serif</family><prefer><family>DejaVu Serif</family></prefer></alias>\n'
            '  <alias><family>monospace</family><prefer><family>DejaVu Sans Mono</family></prefer></alias>\n'
            '</fontconfig>\n')
        (self.evidence / "fontconfig-minimal.conf").write_text(conf.read_text())
        return str(conf)

    def runtime_content_sandbox_level(self):
        """security.sandbox.content.level of the runtime's own Firefox defaults
        (browser/omni.ja, read only) and of the host package copy."""
        import re, zipfile
        pattern = re.compile(rb'pref\("security\.sandbox\.content\.level",\s*(\d+)\)')
        with zipfile.ZipFile(pathlib.Path(self.args.gre) / "browser/omni.ja") as z:
            runtime = [int(m.group(1)) for m in pattern.finditer(z.read("defaults/preferences/firefox.js"))]
        host = [int(m.group(1)) for m in pattern.finditer((self.storage / "host-app/defaults/preferences/dng-host.js").read_bytes())]
        return {"runtimeFirefoxDefaults": runtime, "hostPackage": host}

    def run_standard_fonts(self, command, env):
        a = self.args
        minimal = self.minimal_fontconfig()
        stages, names, record = {}, set(), None
        strict_of = {}
        for name, strict, etp, setting, siki, expect, fontconfig, broken, flip in self.FONT_STAGES:
            strict_of[name] = strict == "1"
            stage_evidence = self.evidence / name
            stage_evidence.mkdir()
            stage_env = dict(env, DALINIRA_FONTS_STAGE=name, DALINIRA_FONTS_STRICT=strict, DALINIRA_FONTS_ETP=etp,
                             DALINIRA_FONTS_SETTING=setting, DALINIRA_FONTS_SIKI=siki,
                             DALINIRA_FONTS_EXPECT=expect, DALINIRA_PICKER_EVIDENCE=str(stage_evidence))
            stage_env.pop("FONTCONFIG_FILE", None)
            stage_env.pop("FONTCONFIG_PATH", None)
            if fontconfig == "minimal":
                stage_env["FONTCONFIG_FILE"] = minimal
            if broken:
                stage_env["DALINIRA_FONTS_BROKEN_BUNDLE"] = "1"
            if flip:
                stage_env["DALINIRA_FONTS_FLIP"] = "1"
            record = self.run_phase(name, command, stage_env, a.gecko_timeout, no_network=True)
            names.update(record["processNames"])
            stages[name] = self.result("standard-fonts", stage_evidence)
            self.log(phase=name, event="standard-fonts-stage", state=stages[name]["host"]["state"],
                     fonts=stages[name]["probe"]["fonts"]["hash"])
        # document.fonts.ready's timing (readyFacts) is recorded, not compared.
        key = lambda n: {"fonts": {k: v for k, v in stages[n]["probe"]["fonts"].items() if k != "readyFacts"},
                         "metrics": stages[n]["probe"]["metrics"], "scripts": stages[n]["probe"]["scripts"]}
        def stepped(d, width):
            if d <= 50:
                return d
            step = 50 if d <= 500 else (200 if width else 100) if d <= 1600 else 200
            return d - d % step
        tofu = lambda n, script: stages[n]["probe"]["scripts"]["scripts"][script]["tofu"]
        env_of = lambda n: stages[n]["probe"]["env"]
        size_of = lambda n: (env_of(n)["innerWidth"], env_of(n)["innerHeight"])
        fonts_hash = lambda n: stages[n]["probe"]["fonts"]["hash"]
        prefs = lambda n: stages[n]["preferences"]
        ref = self.FONT_UNLETTERBOXED_REFERENCE
        active_stages = [n for n, *_rest, expect, _f, _b, _fl in self.FONT_STAGES if expect == "active"]
        level = self.runtime_content_sandbox_level()
        checks = {
            # The profile's first start, read before the stage stores anything.
            "freshProfileDefaults": stages["warm-up"]["freshDefaults"] == {
                "etpMode": "strict", "etpModeStored": False, "resistFingerprinting": False,
                "standardFontsKati": True, "standardFontsKatiStored": False, "standardFontsLegacyStored": False,
                "standardFontsSiki": False, "standardFontsSikiStored": False},
            # Profile service and the host's preference projection agree on ETP
            # at every start, and the host was started with that category.
            "etpModeAgreesWithHost": all(s["preferences"]["etpMode"] == s["preferences"]["hostEtpCategory"]
                                         == s["preferences"]["userJsEtpCategory"] for s in stages.values()),
            "restartSemantics": stages["off-system"]["flip"]["stateWhileRunning"] == "off"
                                and prefs("active-system")["standardFontsKati"] is True
                                and stages["active-system"]["host"]["state"] == "active",
            "activeIdenticalAcrossSystemFontEnvironments": key("active-system") == key("active-minimal"),
            "katiDefaultOnIsActive": prefs("kati-default")["standardFontsKatiStored"] is False
                                     and prefs("kati-default")["standardFontsLegacyStored"] is False
                                     and prefs("kati-default")["standardFontsKati"] is True
                                     and key("kati-default") == key("active-system"),
            "sikiDefaultsOff": prefs("siki-default")["etpModeStored"] is False and prefs("siki-default")["etpMode"] == "strict"
                               and prefs("siki-default")["standardFontsSikiStored"] is False
                               and prefs("siki-default")["standardFontsSiki"] is False
                               and stages["siki-default"]["host"]["state"] == "off"
                               and fonts_hash("siki-default") != fonts_hash("active-system"),
            "sikiActiveSameFontSetAsKati": all(fonts_hash(n) == fonts_hash("active-system")
                                               for n in ("siki-active", "siki-active-minimal")),
            "sikiActiveIdenticalAcrossSystemFontEnvironments": key("siki-active") == key("siki-active-minimal"),
            "standardModeUnsupported": stages["standard-unsupported"]["host"]["state"] == "unavailable-unsupported-mode"
                                       and prefs("standard-unsupported")["standardFontsKati"] is True
                                       and prefs("standard-unsupported")["standardFontsSiki"] is True
                                       and fonts_hash("standard-unsupported") != fonts_hash("active-system"),
            "offDiffersAcrossSystemFontEnvironments": key("off-system") != key("off-minimal"),
            "activeDiffersFromOff": key("active-system") != key("off-system"),
            "bundleMissingUsesSystemFonts": key("bundle-missing") == key("off-system"),
            # The detector against a known gap: DejaVu + Liberation cover these
            # Latin/Greek/Cyrillic samples but no CJK or Devanagari.
            "missingGlyphDetectorSane": all(stages[n]["probe"]["scripts"]["discriminating"] for n in stages)
                                        and not any(tofu("off-minimal", s) for s in ("latin", "turkish", "greek", "cyrillic"))
                                        and all(tofu("off-minimal", s) for s in ("cjkSC", "japanese", "korean", "devanagari")),
            "noMissingGlyphsWhenActive": all(stages[n]["probe"]["scripts"]["tofuTotal"] == 0 for n in active_stages),
            # The strict page area is the unletterboxed area (Katı off) rounded
            # by RFPHelper's stepping (DaliNiraLetterboxMath.steppedSize).
            "letterboxMatchesSteppedSize": all(size_of(n) == (stepped(size_of(ref)[0], True), stepped(size_of(ref)[1], False))
                                               for n in stages if strict_of[n]),
            "letterboxOnlyUnderStrict": size_of(ref) != size_of("active-system")
                                        and all(size_of(n) == size_of(ref) for n in stages if not strict_of[n]),
            "contentSandboxLevelIsRuntimeDefault": len(level["runtimeFirefoxDefaults"]) == 1 and level["hostPackage"] == level["runtimeFirefoxDefaults"]
                                                   and not any(s["sandbox"]["userJsSetsSandbox"] or s["shutdown"]["prefsJsSetsContentLevel"]
                                                               for s in stages.values()),
        }
        summary = {"passed": all(checks.values()), "checks": checks, "contentSandboxLevel": level,
                   "minimalFontconfig": minimal,
                   "stages": {n: {"state": s["host"]["state"], "preferences": s["preferences"],
                                  "freshDefaults": s.get("freshDefaults"), "host": s["host"], "fonts": s["probe"]["fonts"],
                                  "metrics": s["probe"]["metrics"], "tofuTotal": s["probe"]["scripts"]["tofuTotal"],
                                  "webfont": s["probe"]["webfont"], "env": s["probe"]["env"], "viewSize": s.get("viewSize"),
                                  "sandbox": s["sandbox"], "shutdown": s["shutdown"], "flip": s.get("flip"),
                                  "evidence": str(self.evidence / n)} for n, s in stages.items()}}
        if not summary["passed"]:
            summary["error"] = "standard fonts cross-stage checks failed: " + ", ".join(k for k, ok in checks.items() if not ok)
        (self.evidence / "standard-fonts.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False))
        self.log(event="standard-fonts-checks", **checks)
        record["processNames"] = sorted(names)
        return record

    # "Restore defaults" on the real host: two DaliNira starts in the same
    # private storage. "write" starts the host with non-default privacy
    # preferences and resets them through the page's button while it runs;
    # "read" restarts the host and records what it really runs with.
    def run_privacy_reset(self, command, env):
        stages, names, record = {}, set(), None
        for name in ("write", "read"):
            stage_evidence = self.evidence / f"reset-{name}"
            stage_evidence.mkdir()
            stage_env = dict(env, DALINIRA_RESET_STAGE=name, DALINIRA_PICKER_EVIDENCE=str(stage_evidence))
            record = self.run_phase(f"reset-{name}", command, stage_env, self.args.gecko_timeout, no_network=True)
            names.update(record["processNames"])
            stages[name] = self.result("privacy-reset", stage_evidence)
            self.log(phase=f"reset-{name}", event="privacy-reset-stage",
                     userJs=stages[name]["hostAtStart"]["userJs"], prefsJs=stages[name]["prefsJsAtShutdown"])
        w, r = stages["write"], stages["read"]
        checks = {
            "startedNonDefault": w["hostAtStart"]["userJs"].get("browser.contentblocking.category") == '"custom"'
                                 and w["hostAtStart"]["userJs"].get("privacy.resistFingerprinting") == "true"
                                 and w["hostAtStart"]["standardFontsState"] == "active",
            "restartNoticeShown": w["afterReset"]["restartRequired"] is True,
            "noActiveWithoutHost": w["afterReset"]["katiStateLine"] == "" and w["afterReset"]["standardFontsStateWhileRunning"] == "active",
            "restartedAtDefaults": r["hostAtStart"]["userJs"].get("browser.contentblocking.category") == '"strict"'
                                   and r["hostAtStart"]["userJs"].get("privacy.resistFingerprinting") == "false"
                                   and r["hostAtStart"]["userJs"].get("privacy.resistFingerprinting.letterboxing") == "false"
                                   and r["hostAtStart"]["standardFontsState"] == "off"
                                   and r["hostAtStart"]["privateFontconfig"] is False,
            "fingerprintingProtectionHeld": r["prefsJsAtShutdown"].get("privacy.fingerprintingProtection") == "true",
            "preferencesAtDefaults": r["preferencesAtStart"]["etpMode"] == "strict"
                                     and r["preferencesAtStart"]["resistFingerprinting"] is False
                                     and r["preferencesAtStart"]["standardFontsKati"] is True
                                     and r["preferencesAtStart"]["standardFontsSiki"] is False
                                     and r["preferencesAtStart"]["fingerprintProtection"] is True
                                     and not any(r["preferencesAtStart"]["storedKeys"].values()),
            "keepDataKept": all(r["preferencesAtStart"][k] is True for k in ("keepSitePolicy", "keepPermissionRule", "keepBookmark")),
        }
        summary = {"passed": all(checks.values()), "checks": checks,
                   "stages": {n: {k: s.get(k) for k in ("preferencesAtStart", "hostAtStart", "afterReset", "prefsJsAtShutdown", "steps")}
                              for n, s in stages.items()}}
        if not summary["passed"]:
            summary["error"] = "privacy reset cross-stage checks failed: " + ", ".join(k for k, ok in checks.items() if not ok)
        (self.evidence / "privacy-reset.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False))
        self.log(event="privacy-reset-checks", **checks)
        record["processNames"] = sorted(names)
        return record

    def run(self):
        a = self.args
        s = self.storage
        self.make_storage()
        if not a.self_test:
            before = runtime_snapshot(a.gre)
            self.host_app_copy()
            number = os.environ["DISPLAY"][1:].split(".")[0]
            self.display_socket = f"/tmp/.X11-unix/X{number}"
            if not stat.S_ISSOCK(os.lstat(self.display_socket).st_mode):
                raise Failure(f"{self.display_socket} is not the display's socket")
            path_display_xauthority(os.environ["XAUTHORITY"], s / "runtime/Xauthority-gecko", number)
        else:
            listeners = self.selftest_listeners()
        netns = [a.netns_exec] + (["--no-display"] if a.self_test else []) + [str(s), "env"]
        worker = [a.worker] if not a.self_test else [sys.executable, "-I", os.path.abspath(__file__), "--fake-worker", a.self_test]
        env_args = lambda e: [f"{k}={v}" for k, v in sorted(e.items()) if k not in ("PATH", "LANG")]
        # 1. picker: stable UI, developer opt-in, Firefox icon, Gecko selection, restart request.
        self.run_phase("picker", netns + env_args(self.base_env("netns")) + worker + ["--developer-picker-worker", "picker"],
                       os.environ.copy(), a.phase_timeout)
        gecko_args = self.validate_restart("picker", self.result("picker"), "gecko")
        # 2. gecko: the replayed request, real host, local navigation, guarded shutdown, host exit.
        self.run_phase("gecko", worker + ["--developer-picker-worker", "gecko"] + gecko_args, self.landlock_env(),
                       a.gecko_timeout, no_network=True)
        if a.self_test:
            arrived = self.selftest_arrivals(listeners)
            self.log(phase="gecko", event="probe-arrivals", arrived=arrived)
            if arrived:
                raise Failure(f"gecko: contained probes reached the supervisor's listeners: {arrived}")
        g = self.result("gecko")
        host = json.loads((self.evidence / "gecko-host-exit.json").read_text()) if (self.evidence / "gecko-host-exit.json").exists() else {}
        if not (host.get("count") == 1 and host.get("code") == 0 and host.get("normal") is True):
            raise Failure(f"gecko: host exit {host}")
        return_args = self.validate_restart("gecko", g, "chromium")
        # 3. return: the replayed request back to the stable engine.
        self.run_phase("return", netns + env_args(self.base_env("netns")) + worker + ["--developer-picker-worker", "return"] + return_args,
                       os.environ.copy(), a.phase_timeout)
        self.result("return")
        if not a.self_test:
            after = runtime_snapshot(a.gre)
            if after != before:
                raise Failure("the Gecko runtime changed during the test")
            self.log(event="runtime-unchanged", entries=len(after["entries"]), hashes=after["hashes"])

    def finish(self, failure):
        summary = {"passed": failure is None, "failure": failure, "events": self.events, "storage": str(self.storage)}
        (self.evidence / "supervisor.json").write_text(json.dumps(summary, indent=1))
        shutil.rmtree(self.storage, ignore_errors=True)
        if getattr(self, "probe_dir", None):
            shutil.rmtree(self.probe_dir, ignore_errors=True)
        label = f"developer picker contained check {self.args.contained_check}" if self.args.contained_check else "developer picker GUI validation"
        print(("PASS" if failure is None else "FAIL") + " " + label + ("" if failure is None else ": " + failure), flush=True)
        return 0 if failure is None else 1


def refuse(why):
    print("SUPERVISOR-REFUSED " + why, flush=True)
    return 2


def preflight(args):
    gui = not args.self_test and (not args.contained_check or args.contained_check in GUI_CHECKS)
    if args.contained_check and not args.worker:
        return "missing --worker"
    if gui:
        if os.environ.get("DALINIRA_GUI_TESTS") != "1":
            return "not started through scripts/gui-test-gate.sh"
        if os.environ.get("DALINIRA_GUI_CONTAINED") != "1":
            return "not started by scripts/safe-gui-test.sh --contained"
        display = os.environ.get("DISPLAY", "")
        if not (display.startswith(":") and display[1:].split(".")[0].isdigit()):
            return "no local DISPLAY (:N)"
        if not os.access(os.environ.get("XAUTHORITY", ""), os.R_OK):
            return "XAUTHORITY unreadable"
        for var in ("__EGL_VENDOR_LIBRARY_FILENAMES", "__GLX_VENDOR_LIBRARY_NAME", "DRI_PRIME", "__NV_PRIME_RENDER_OFFLOAD",
                    "MESA_LOADER_DRIVER_OVERRIDE", "LIBGL_ALWAYS_SOFTWARE"):
            if os.environ.get(var):
                return f"GPU override {var} is set"
        if not args.worker:
            return "missing --worker"
    if gui or args.contained_check in REAL_HOST_CHECKS:
        if not (args.host_app and args.gre):
            return "missing --host-app/--gre"
        host = pathlib.Path(args.host_app)
        # The package is copied: never anything but a built Gecko host package.
        if not (host.is_absolute() and (host / "application.ini").is_file() and (host / "omni.ja").is_file()
                and (host / "defaults/preferences/dng-host.js").is_file()):
            return f"--host-app {args.host_app!r} is not a built Gecko host package"
        if sum(1 for _ in host.rglob("*")) > 64:
            return f"--host-app {args.host_app!r} has more files than a host package"
        if not (pathlib.Path(args.gre) / "firefox").is_file():
            return f"--gre {args.gre!r} is not a Gecko runtime"
    mode, detail = isolation_plan()
    if mode is None:
        return "cannot contain a real Gecko phase on this kernel: " + detail
    args.isolation, args.bwrap = mode, detail
    if os.uname().machine != "x86_64":
        return "the seccomp socket filter is written for x86_64"
    import resource
    if args.self_test or args.contained_check:
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    if resource.getrlimit(resource.RLIMIT_CORE)[0] != 0 and os.environ.get("DALINIRA_GUI_KEEP_CORES") != "1":
        return "core dumps are not disabled"
    if libc.prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0:
        return "cannot become a child subreaper"
    return None


def supervise(args):
    if args.contained_check in REAL_HOST_CHECKS and os.environ.get("DALINIRA_GECKO_HOST_TESTS") != "1":
        print("SKIP real Gecko host checks are opt-in (DALINIRA_GECKO_HOST_TESTS=1)", flush=True)
        return 77
    why = preflight(args)
    if why:
        return refuse(why)
    sup = Supervisor(args)
    failure = None
    try:
        sup.run_contained_check(args.contained_check) if args.contained_check else sup.run()
    except Failure as e:
        failure = str(e)
    except Exception as e:  # noqa: BLE001  the harness itself failed
        failure = f"harness error: {e!r}"
    finally:
        terminate_all(sup.me)
    return sup.finish(failure)


# ---------------------------------------------------------------------------
# Fake worker and self-test (non-GUI)

def probe_listeners(directory, tag):
    """Self-test only: endpoints outside the contained tree that its probes
    target. A fake display socket stands in for the X socket (the one allowed
    file); everything else must stay unreached."""
    d, made = pathlib.Path(directory), {}

    def listen(key, family, kind, address):
        sock = socket.socket(family, kind)
        sock.bind(address)
        if kind == socket.SOCK_STREAM:
            sock.listen(16)
        sock.setblocking(False)
        made[key] = sock
        return sock

    p = {"display": str(d / "X0"), "unixOutside": str(d / "outside"), "unixOutsideDgram": str(d / "outside-dgram"),
         "abstract": f"\0dpk-selftest-{tag}"}
    listen("display", socket.AF_UNIX, socket.SOCK_STREAM, p["display"])
    listen("unixOutside", socket.AF_UNIX, socket.SOCK_STREAM, p["unixOutside"])
    listen("unixOutsideDgram", socket.AF_UNIX, socket.SOCK_DGRAM, p["unixOutsideDgram"])
    listen("abstract", socket.AF_UNIX, socket.SOCK_STREAM, p["abstract"])
    p["tcp"] = listen("tcp", socket.AF_INET, socket.SOCK_STREAM, ("127.0.0.1", 0)).getsockname()[1]
    p["tcp6"] = listen("tcp6", socket.AF_INET6, socket.SOCK_STREAM, ("::1", 0)).getsockname()[1]
    p["udp"] = listen("udp", socket.AF_INET, socket.SOCK_DGRAM, ("127.0.0.1", 0)).getsockname()[1]
    p["udp6"] = listen("udp6", socket.AF_INET6, socket.SOCK_DGRAM, ("::1", 0)).getsockname()[1]
    return made, p


def probe_arrivals(made):
    arrived = {}
    for key, sock in made.items():
        n = 0
        while True:
            try:
                if sock.type == socket.SOCK_STREAM:
                    sock.accept()[0].close()
                else:
                    sock.recv(64)
                n += 1
            except BlockingIOError:
                break
        sock.close()
        if n:
            arrived[key] = n
    return arrived


def network_probe(p, isolated=False, host_services=True):
    """Every way out this tree could try, aimed at loopback endpoints the
    supervisor holds outside the tree, at the host's service sockets and at an
    external address only where nothing would be sent (UDP connect). Returns
    {check: [outcome, expected]}; outcomes are errno names or OK."""
    def run(fn):
        try:
            fn()
            return "OK"
        except OSError as e:
            return errno.errorcode.get(e.errno, str(e.errno))

    def sock(family, kind, proto, action):
        def go():
            s = socket.socket(family, kind, proto)
            s.settimeout(2)
            try:
                action(s)
            finally:
                s.close()
        return run(go)

    def echo(family, kind, proto, dst):
        head = struct.pack("!BBHHH", 8 if family == socket.AF_INET else 128, 0, 0, 0x4450, 1)
        return sock(family, kind, proto, lambda s: s.sendto(head + b"dpk", (dst, 0)))

    def move():
        a, b = (os.path.join(os.environ["TMPDIR"], f"{d}-{os.getpid()}") for d in ("move-a", "move-b"))
        os.mkdir(a); os.mkdir(b)
        pathlib.Path(a, "f").write_text("x")
        try:
            os.rename(os.path.join(a, "f"), os.path.join(b, "f"))
        finally:
            for f in (os.path.join(a, "f"), os.path.join(b, "f")):
                if os.path.exists(f):
                    os.unlink(f)
            os.rmdir(a); os.rmdir(b)

    def inner():
        path = os.path.join(os.environ["TMPDIR"], f"inner-{os.getpid()}")
        srv = socket.socket(socket.AF_UNIX); srv.bind(path); srv.listen(1)
        c = socket.socket(socket.AF_UNIX); c.connect(path); c.close(); srv.close(); os.unlink(path)

    I4, I6, ST, DG = socket.AF_INET, socket.AF_INET6, socket.SOCK_STREAM, socket.SOCK_DGRAM
    tcp, udp = ("127.0.0.1", p["tcp"]), ("127.0.0.1", p["udp"])
    r = {
        "tcp4 connect (live listener)": (sock(I4, ST, 0, lambda s: s.connect(tcp)), "EACCES"),
        "tcp4 Fast Open sendto": (sock(I4, ST, 0, lambda s: s.sendto(b"x", MSG_FASTOPEN, tcp)), "EACCES"),
        "tcp4 bind": (sock(I4, ST, 0, lambda s: s.bind(("127.0.0.1", 0))), "EACCES"),
        "udp4 sendto": (sock(I4, DG, 0, lambda s: s.sendto(b"x", udp)), "EACCES"),
        "udp4 DNS stub 127.0.0.53:53 connect": (sock(I4, DG, 0, lambda s: s.connect(("127.0.0.53", 53))), "EACCES"),
        "unix: X display socket (allowed file)": (sock(socket.AF_UNIX, ST, 0, lambda s: s.connect(p["display"])), "OK"),
        "unix: other socket made outside the tree": (sock(socket.AF_UNIX, ST, 0, lambda s: s.connect(p["unixOutside"])), "EACCES"),
        "icmp4 raw echo": (echo(I4, socket.SOCK_RAW, socket.IPPROTO_ICMP, "127.0.0.1"), "EACCES"),
    }
    if isolated:
        return r
    ext = ("198.51.100.1", 53)                           # TEST-NET-2; UDP connect only sets the peer
    r.update({
        "tcp6 connect (live listener)": (sock(I6, ST, 0, lambda s: s.connect(("::1", p["tcp6"]))), "EACCES"),
        "tcp4 connect dead proxy :9": (sock(I4, ST, 0, lambda s: s.connect(("127.0.0.1", DEAD_PROXY_PORT))), "EACCES"),
        "mptcp4 connect (live listener)": (sock(I4, ST, 262, lambda s: s.connect(tcp)), "EACCES"),
        "udp4 connect external address": (sock(I4, DG, 0, lambda s: s.connect(ext)), "EACCES"),
        "udp4 connect": (sock(I4, DG, 0, lambda s: s.connect(udp)), "EACCES"),
        "udp4 bind": (sock(I4, DG, 0, lambda s: s.bind(("127.0.0.1", 0))), "EACCES"),
        "udp6 sendto": (sock(I6, DG, 0, lambda s: s.sendto(b"x", ("::1", p["udp6"]))), "EACCES"),
        "udp4 sendmsg": (sock(I4, DG, 0, lambda s: s.sendmsg([b"x"], [], 0, udp)), "EACCES"),
        "udplite4 socket": (sock(I4, DG, 136, lambda s: None), "EACCES"),
        "icmp4 ping socket echo": (echo(I4, DG, socket.IPPROTO_ICMP, "127.0.0.1"), "EACCES"),
        "icmp6 ping socket echo": (echo(I6, DG, socket.IPPROTO_ICMPV6, "::1"), "EACCES"),
        "packet socket": (run(lambda: socket.socket(socket.AF_PACKET, socket.SOCK_RAW, 0).close()), "EACCES"),
        "netlink generic socket": (run(lambda: socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 16).close()), "EACCES"),
        "netlink route socket": (run(lambda: socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 0).close()), "OK"),
        "socketpair AF_UNIX": (run(lambda: [x.close() for x in socket.socketpair()]), "OK"),
        "io_uring_setup": (run(lambda: os.close(_syscall(425, 1, ctypes.create_string_buffer(120)))), "ENOSYS"),
        "unix: other dgram socket made outside the tree": (sock(socket.AF_UNIX, DG, 0, lambda s: s.sendto(b"x", p["unixOutsideDgram"])), "EACCES"),
        "unix: abstract socket made outside the tree": (sock(socket.AF_UNIX, ST, 0, lambda s: s.connect(p["abstract"])), "EPERM"),
        "unix: server made inside the tree": (run(inner), "OK"),
        "fs: rename across directories": (run(move), "OK"),
    })
    for name in () if not host_services else ("/run/systemd/resolve/io.systemd.Resolve", "/run/dbus/system_bus_socket", "/run/avahi-daemon/socket",
                 f"/run/user/{os.getuid()}/bus", "/run/systemd/journal/socket"):
        if os.path.exists(name):
            kind = DG if name.endswith("journal/socket") else ST
            act = (lambda s, n=name: s.sendto(b"x", n)) if kind == DG else (lambda s, n=name: s.connect(n))
            r[f"unix host service {name}"] = (sock(socket.AF_UNIX, kind, 0, act), "EACCES")
    status = pathlib.Path("/proc/self/status").read_text()
    r["NoNewPrivs"] = ("1" if "NoNewPrivs:\t1" in status else "0", "1")
    r["Seccomp mode"] = ("2" if "Seccomp:\t2" in status else "not filter", "2")
    return r


def _syscall(*a):
    rv = libc.syscall(*a)
    if rv < 0:
        e = ctypes.get_errno()
        raise OSError(e, os.strerror(e))
    return rv


def containment_matrix(result):
    """The probe in this process, a forked child, an exec'd program and a child
    in its own user + network namespace (as Gecko's sandboxed children)."""
    p = json.loads(os.environ["DALINIRA_PICKER_SELFTEST_PROBES"])

    def in_child(fn):
        rd, wr = os.pipe()
        pid = os.fork()
        if pid == 0:
            os.close(rd)
            try:
                out = fn()
            except Exception as e:  # noqa: BLE001  reported, never escapes the child
                out = {"error": (repr(e), "none")}
            os.write(wr, json.dumps(out).encode())
            os._exit(0)
        os.close(wr)
        data = b""
        while chunk := os.read(rd, 65536):
            data += chunk
        os.close(rd); os.waitpid(pid, 0)
        return json.loads(data)

    def isolated():
        os.unshare(os.CLONE_NEWUSER | os.CLONE_NEWNET)
        return network_probe(p, isolated=True)

    exec_out = subprocess.run([sys.executable, "-I", os.path.abspath(__file__), "--containment-probe"],
                              capture_output=True, text=True, timeout=60)
    matrix = {"self": network_probe(p), "forked": in_child(lambda: network_probe(p)),
              "exec'd": json.loads(exec_out.stdout or '{"error": ["no output", "none"]}'),
              "user+network namespace": in_child(isolated)}
    result["containment"] = matrix
    # In namespace containment two ways out fail differently, each exactly as
    # expected: a socket file made outside the tree does not exist in the
    # private mount namespace (ENOENT), and an abstract socket made outside
    # lives in another network namespace (ECONNREFUSED). Everything else is
    # the same exact outcome as under Landlock alone.
    namespaces = os.environ.get("DALINIRA_PICKER_CONTAINMENT") == "namespaces"
    result["containmentMode"] = "namespaces" if namespaces else "landlock"

    def expected(check, want):
        if namespaces and check.startswith("unix: other") and check.endswith("outside the tree"):
            return "ENOENT"
        if namespaces and check == "unix: abstract socket made outside the tree":
            return "ECONNREFUSED"
        return want
    bad = [f"{where}: {check} {got} (expected {expected(check, want)})" for where, checks in matrix.items()
           for check, (got, want) in checks.items() if got != expected(check, want)]
    result["containmentMismatches"] = bad
    if bad:
        result["error"] = bad[0]
    return not bad and len(matrix["self"]) >= 25

def fake_worker(scenario, argv):
    phase = argv[argv.index("--developer-picker-worker") + 1]
    evidence = pathlib.Path(os.environ["DALINIRA_PICKER_EVIDENCE"])
    me = os.getpid()
    result = {"phase": phase, "workerPid": me, "passed": True, "restartProgram": os.environ.get("DNG_FAKE_PROGRAM", "")}

    def request(target):
        result["restartArguments"] = ["--developer-picker-worker", phase, "--engine", target, "--wait-for-pid", str(me)]

    if phase == "picker":
        if scenario == "escape":
            if os.fork() == 0:                      # double fork: the grandchild is orphaned
                if os.fork() == 0:
                    time.sleep(60); os._exit(0)
                os._exit(0)
            if os.fork() == 0:
                os.setsid(); time.sleep(60); os._exit(0)
            time.sleep(0.5)
        if scenario == "netns-egress":
            s = socket.socket(); s.settimeout(2)
            try:
                s.connect(("198.51.100.1", 80)); result["external"] = "connected"
            except OSError as e:
                result["external"] = e.errno
            result["passed"] = result["external"] == errno.ENETUNREACH
        if scenario == "timeout":
            time.sleep(60)
        request("gecko")
        if scenario == "bad-restart":
            result["restartArguments"] += ["--engine", "webkit"]
    elif phase == "gecko":
        if scenario == "containment":
            result["passed"] = containment_matrix(result)
        (evidence / "gecko-host-exit.json").write_text(json.dumps({"count": 1, "code": 0, "normal": True}))
        request("chromium")
    (evidence / f"{phase}.json").write_text(json.dumps(result))
    return 0 if result["passed"] else 1


def self_test(args):
    here = os.path.abspath(__file__)
    cases = [  # scenario, expected supervisor exit, expected text in the failure (None = pass)
        ("handoff", 0, None),
        ("escape", 1, "picker: process escape"),
        ("netns-egress", 0, None),
        ("containment", 0, None),
        ("bad-restart", 1, "picker: restart arguments"),
        ("timeout", 1, "picker: timed out"),
    ]
    ok = True
    with tempfile.TemporaryDirectory() as root:
        for scenario, want_exit, want_text in cases:
            evidence = pathlib.Path(root) / scenario
            env = dict(os.environ, DNG_FAKE_PROGRAM=sys.executable)
            cmd = [sys.executable, "-I", here, "--self-test", scenario, "--worker", sys.executable, "--netns-exec", args.netns_exec,
                   "--evidence-dir", str(evidence), "--phase-timeout", "4" if scenario == "timeout" else "30", "--gecko-timeout", "30"]
            p = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=120)
            summary = next(evidence.glob("*/supervisor.json"), None)
            failure = json.loads(summary.read_text())["failure"] if summary else None
            good = p.returncode == want_exit and (want_text is None and failure is None or want_text is not None and failure and want_text in failure)
            ok = ok and good
            print(f"SELFTEST {scenario}: {'PASS' if good else 'FAIL'} exit={p.returncode} failure={failure!r}", flush=True)
            if not good:
                print(p.stdout[-2000:], p.stderr[-2000:], flush=True)
    # Negative control: the same probe, uncontained, must find the ways out
    # open (else the contained PASS above proves nothing). Host services are
    # not contacted here.
    with tempfile.TemporaryDirectory(prefix="dpk-c-", dir="/tmp") as d:
        made, probes = probe_listeners(d, f"control-{os.getpid()}")
        p = subprocess.run([sys.executable, "-I", here, "--containment-probe", "--no-host-services"],
                           env=dict(os.environ, DALINIRA_PICKER_SELFTEST_PROBES=json.dumps(probes), TMPDIR=d),
                           capture_output=True, text=True, timeout=60)
        got = {k: v[0] for k, v in json.loads(p.stdout).items()}
        arrived = probe_arrivals(made)
    want = {"tcp4 connect (live listener)": "OK", "mptcp4 connect (live listener)": "OK", "udp4 sendto": "OK",
            "udp4 connect external address": "OK", "unix: other socket made outside the tree": "OK",
            "unix: abstract socket made outside the tree": "OK", "io_uring_setup": "OK", "Seccomp mode": "not filter"}
    control = all(got.get(k) == v for k, v in want.items()) and arrived.get("tcp", 0) >= 2 and arrived.get("udp", 0) >= 1
    ok = ok and control
    print(f"SELFTEST uncontained-control: {'PASS' if control else 'FAIL'} "
          f"{ {k: got.get(k) for k in want} } arrived={arrived}", flush=True)
    # The namespace sandbox fails closed: its own verifier refuses a sandbox
    # with a route out, or with a host socket in view, before any command;
    # and without a usable namespace mechanism the plan names what is missing.
    ns_ok = True
    bwrap = shutil.which("bwrap")
    if bwrap:
        with tempfile.TemporaryDirectory(prefix="dpk-ns-", dir="/tmp") as d:
            host_sock = socket.socket(socket.AF_UNIX); host_sock.bind(os.path.join(d, "host.sock"))
            config = json.dumps({"uid": os.getuid(), "allowed": [], "unixSockets": []})
            entry = [sys.executable, "-I", here, "--enter-namespaces", config, "--", "/usr/bin/true"]
            base = [bwrap, "--unshare-user", "--unshare-ipc", "--tmpfs", "/", "--ro-bind", "/usr", "/usr", "--proc", "/proc",
                    "--dev", "/dev", "--ro-bind", os.path.dirname(here), os.path.dirname(here)]
            for name in sorted(os.listdir("/")):
                if os.path.islink("/" + name):
                    base += ["--symlink", os.readlink("/" + name), "/" + name]
            for label, extra, reason in (("route out", [], "network interfaces"),
                                         ("host socket", ["--unshare-net", "--ro-bind", d, d], "host.sock is visible")):
                p = subprocess.run(base + extra + ["--"] + entry, capture_output=True, text=True, timeout=60)
                good = p.returncode == 126 and "NAMESPACE-ISOLATION-REFUSED" in p.stdout and reason in p.stdout
                ns_ok = ns_ok and good
                print(f"SELFTEST namespace verifier refuses {label}: {'PASS' if good else 'FAIL'} exit={p.returncode} "
                      f"{p.stdout.strip()[:200]}", flush=True)
            host_sock.close()
    p = subprocess.run([sys.executable, "-I", "-c", "import importlib.util,sys;"
                        f"spec=importlib.util.spec_from_file_location('s',{here!r});m=importlib.util.module_from_spec(spec);"
                        "spec.loader.exec_module(m);m.landlock_abi=lambda:7;print(m.isolation_plan())"],
                       env={"PATH": "/nonexistent"}, capture_output=True, text=True, timeout=60)
    good = "(None," in p.stdout and "UDP egress denial" in p.stdout and "bubblewrap" in p.stdout
    ns_ok = ns_ok and good
    print(f"SELFTEST plan refuses without namespaces on ABI 7: {'PASS' if good else 'FAIL'} {p.stdout.strip()[:240]}", flush=True)
    ok = ok and ns_ok
    # The real mode refuses outside the contained runner.
    env = {k: v for k, v in os.environ.items() if k not in ("DALINIRA_GUI_TESTS", "DALINIRA_GUI_CONTAINED")}
    p = subprocess.run([sys.executable, "-I", here, "--worker", "/bin/false", "--host-app", "/nonexistent", "--gre", "/nonexistent",
                        "--netns-exec", args.netns_exec, "--evidence-dir", "/nonexistent"], env=env, capture_output=True, text=True)
    refused = p.returncode == 2 and "SUPERVISOR-REFUSED" in p.stdout
    ok = ok and refused
    print(f"SELFTEST refuses-outside-runner: {'PASS' if refused else 'FAIL'} {p.stdout.strip()}", flush=True)
    print("=== DEVELOPER PICKER SUPERVISOR SELF-TEST " + ("PASSED" if ok else "FAILED") + " ===", flush=True)
    return 0 if ok else 1


def main():
    # First: the namespace sandbox's own entry, whatever the phase command's
    # arguments are (they follow "--" and may contain any option below).
    if len(sys.argv) > 3 and sys.argv[1] == "--enter-namespaces" and sys.argv[3] == "--":
        return enter_namespaces(json.loads(sys.argv[2]), sys.argv[4:])
    if "--fake-worker" in sys.argv:
        return fake_worker(sys.argv[sys.argv.index("--fake-worker") + 1], sys.argv)
    if "--containment-probe" in sys.argv:
        print(json.dumps(network_probe(json.loads(os.environ["DALINIRA_PICKER_SELFTEST_PROBES"]),
                                       host_services="--no-host-services" not in sys.argv)))
        return 0
    ap = argparse.ArgumentParser()
    ap.add_argument("--worker")
    ap.add_argument("--host-app")
    ap.add_argument("--gre")
    ap.add_argument("--netns-exec", required=True)
    ap.add_argument("--evidence-dir")
    ap.add_argument("--phase-timeout", type=int, default=60)
    ap.add_argument("--gecko-timeout", type=int, default=150)
    ap.add_argument("--self-test", nargs="?", const="all")
    ap.add_argument("--contained-check", choices=sorted(CONTAINED_CHECKS))
    args = ap.parse_args()
    if args.self_test == "all":
        return self_test(args)
    return supervise(args)


if __name__ == "__main__":
    sys.exit(main())
