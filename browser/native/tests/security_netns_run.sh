#!/bin/sh
# Runs a security-baseline test with no route off the machine (test-only).
#
# Unprivileged user + network + mount namespaces:
# - interfaces: lo, and dummy0 holding 198.51.100.1/24 (TEST-NET-2, never routed) and the default route; a
#   dummy device has no peer, so anything not addressed to a local address is
#   discarded;
# - names: a private /etc/hosts mapping the fixture names to 198.51.100.1, an
#   nsswitch.conf with "hosts: files", and a resolv.conf pointing at a closed
#   loopback port;
# - GPU device nodes are hidden (an empty directory over /dev/dri and any
#   /dev/nvidia* directory, /dev/null over the /dev/nvidia* devices);
# - path sockets that would reach the host's network stack are hidden by
#   tmpfs: systemd-resolved (its NSS module and varlink socket cross network
#   namespaces), the system D-Bus, nscd and the user's runtime directory.
# The isolation is checked before the test starts; it is refused if any check
# fails. The test then runs as the calling user (a nested user namespace) with
# a private HOME and no proxy variables from outside, under Landlock: beneath
# the user's home only this repository and the Gecko runtime are reachable.
#
# Usage: security_netns_run.sh COMMAND [ARGS...]
set -eu
[ "$#" -ge 1 ] || { echo "usage: $0 COMMAND [ARGS...]" >&2; exit 2; }
command -v unshare >/dev/null && command -v ip >/dev/null || { echo "SKIP unshare/ip missing" >&2; exit 77; }
unshare --user --map-root-user true 2>/dev/null || { echo "SKIP unprivileged user namespaces unavailable" >&2; exit 77; }

outer_uid=$(id -u)
outer_gid=$(id -g)
work=$(mktemp -d "${TMPDIR:-/tmp}/dng-netns-XXXXXX")
trap 'rm -rf "$work"' EXIT
names="site service page adult adult-cdn safe stun suggest filters translate pulse ytdlp remote-settings"
{
  echo "127.0.0.1 localhost"
  echo "::1 localhost"
  for n in $names; do echo "198.51.100.1 $n.dalinira-egress.test"; done
  # A real service name (search suggestions): it resolves to the fixture only.
  echo "198.51.100.1 duckduckgo.com"
} > "$work/hosts"
printf 'nameserver 127.0.0.1\noptions timeout:1 attempts:1\n' > "$work/resolv.conf"
printf 'passwd: files\ngroup: files\nshadow: files\nhosts: files\nnetworks: files\n' > "$work/nsswitch.conf"
mkdir -p "$work/home/.config" "$work/home/.cache" "$work/home/.local/share" "$work/runtime" "$work/tmp"
chmod 700 "$work/home" "$work/runtime" "$work/tmp"

# The last step: the test runs under Landlock (scripts/isolated-test-run.py):
# beneath the user's home, only the repository and the Gecko runtime.
runner="$(cd "$(dirname "$0")/../../.." && pwd)/scripts/isolated-test-run.py"
[ -f "$runner" ] || { echo "isolated-test-run.py missing" >&2; exit 1; }
status=0
DNG_NETNS_WORK="$work" DNG_OUTER_UID="$outer_uid" DNG_OUTER_GID="$outer_gid" DNG_LANDLOCK_RUNNER="$runner" \
unshare --user --map-root-user --net --mount --propagation private sh -c '
set -eu
w="$DNG_NETNS_WORK"
ip link set lo up
ip link add dummy0 type dummy
ip link set dummy0 up
ip addr add 198.51.100.1/24 dev dummy0
ip route add default dev dummy0
# Fixture servers may listen on 80/443 (this namespace only).
sysctl -qw net.ipv4.ip_unprivileged_port_start=0 2>/dev/null || echo 0 > /proc/sys/net/ipv4/ip_unprivileged_port_start
mount -t sysfs none /sys 2>/dev/null || true
for f in hosts resolv.conf nsswitch.conf; do mount --bind "$w/$f" "/etc/$f"; done
for d in /run/systemd/resolve /run/dbus /run/nscd /var/run/nscd "/run/user/$DNG_OUTER_UID"; do
  [ -d "$d" ] && mount -t tmpfs -o mode=0755 none "$d"
done
# No GPU device either: the tests render nothing, and a GPU stack must not
# be initialised on the development machine.
mkdir -p "$w/empty"
[ -d /dev/dri ] && mount --bind "$w/empty" /dev/dri
# /dev/null over every NVIDIA device node, the empty directory over its
# directories (nvidia-caps appears once the driver tools have run).
for g in /dev/nvidia*; do
  if [ -c "$g" ]; then mount --bind /dev/null "$g"
  elif [ -d "$g" ]; then mount --bind "$w/empty" "$g"
  fi
done
fail() { echo "ISOLATION-REFUSED: $*" >&2; exit 1; }
links=$(ip -o link | cut -d: -f2 | tr -d " " | sort | tr "\n" " ")
[ "$links" = "dummy0 lo " ] || fail "interfaces: $links"
routes=$(ip route | tr "\n" ";")
[ "$routes" = "default dev dummy0 scope link ;198.51.100.0/24 dev dummy0 proto kernel scope link src 198.51.100.1 ;" ] || fail "routes: $routes"
[ -z "$(ip -6 route | grep -v "^fe80\|^::1\|^multicast\|^local\|^ff00" || true)" ] || fail "ipv6 routes"
grep -qx "hosts: files" /etc/nsswitch.conf || fail "nsswitch"
[ -z "$(ls -A /run/systemd/resolve 2>/dev/null)" ] || fail "resolved socket visible"
[ -z "$(ls -A /run/dbus 2>/dev/null)" ] || fail "system bus visible"
getent hosts example.com >/dev/null 2>&1 && fail "a real name resolved"
getent hosts site.dalinira-egress.test | grep -q "^198.51.100.1 " || fail "fixture names"
[ -z "$(ls -A /dev/dri 2>/dev/null)" ] || fail "GPU render nodes visible"
for g in /dev/nvidia*; do
  [ -e "$g" ] || continue
  if [ -c "$g" ]; then [ "$(stat -c %t:%T "$g")" = "1:3" ] || fail "NVIDIA device visible: $g"
  elif [ -d "$g" ]; then [ -z "$(ls -A "$g")" ] || fail "NVIDIA device directory visible: $g"
  else fail "unexpected NVIDIA node: $g"
  fi
done
echo "ISOLATION-OK interfaces=[$links] routes=[$routes] hosts=files resolved=hidden gpu=hidden"
exec unshare --user --map-user="$DNG_OUTER_UID" --map-group="$DNG_OUTER_GID" -- \
  env -i PATH=/usr/bin:/bin LANG=C.UTF-8 HOME="$w/home" XDG_CONFIG_HOME="$w/home/.config" \
  XDG_CACHE_HOME="$w/home/.cache" XDG_DATA_HOME="$w/home/.local/share" XDG_RUNTIME_DIR="$w/runtime" \
  TMPDIR="$w/tmp" QT_QPA_PLATFORM=offscreen DBUS_SESSION_BUS_ADDRESS=disabled: GSETTINGS_BACKEND=memory \
  NO_AT_BRIDGE=1 DALINIRA_SECURITY_NETNS=1 DALINIRA_UI_LANGUAGE="${DALINIRA_UI_LANGUAGE:-}" \
  DALINIRA_LANDLOCK_ONLY=1 python3 -I "$DNG_LANDLOCK_RUNNER" "$@"
' sh "$@" || status=$?
exit "$status"
