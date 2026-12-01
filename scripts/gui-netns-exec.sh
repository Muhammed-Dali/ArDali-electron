#!/bin/sh
# Runs one GUI-tier command on the real desktop display with no network route
# off the machine and private storage (test-only; used by safe-gui-test.sh
# --contained for its map probe, and by GUI test supervisors).
#
# Unprivileged user + network + mount namespaces:
# - interfaces: lo only (no route at all);
# - names: a private /etc/hosts (localhost only), nsswitch.conf "hosts: files"
#   and a resolv.conf naming a closed loopback port;
# - hidden by tmpfs: systemd-resolved's sockets (its NSS module crosses network
#   namespaces through a path socket), the system D-Bus, nscd and the user's
#   runtime directory (session bus, audio, portals);
# - the display: X11 through its filesystem socket (/tmp/.X11-unix/X<n>; the
#   abstract one belongs to the host network namespace) and a private copy of
#   the X authority file. GPU devices and their selection are left untouched.
# The isolation is checked before COMMAND starts; it is refused otherwise.
# COMMAND then runs as the calling user (a nested user namespace) with a
# cleared environment: PATH, LANG, DISPLAY, XAUTHORITY and the private
# HOME/XDG directories under PRIVATE_ROOT, under Landlock (beneath the user's
# home only this repository and the Gecko runtime are reachable). Prefix
# COMMAND with "env K=V" for anything else it needs.
#
# Usage: gui-netns-exec.sh [--no-display] [--nested-sandbox] PRIVATE_ROOT COMMAND [ARGS...]
#   --no-display      for non-GUI self-tests: no DISPLAY or X socket needed.
#   --nested-sandbox  for engines that build their own sandbox in namespaces
#                     (which Landlock's mount ban breaks): the same
#                     home allow-list made with locked mounts plus a private
#                     PID namespace and /proc, instead of Landlock
#                     (scripts/gui-nested-sandbox.sh). Fails closed.
#   --host-network    with --nested-sandbox only, for the live tier
#                     (DALINIRA_LIVE_TESTS=1): the host's network and name
#                     service, as the Landlock tier has; the home, PID, /proc,
#                     runtime-directory and D-Bus isolation stay.
set -eu
need_display=1
nested=0
host_net=0
while :; do
  case "${1:-}" in
    --no-display) need_display=0; shift ;;
    --nested-sandbox) nested=1; shift ;;
    --host-network) host_net=1; shift ;;
    *) break ;;
  esac
done
[ "$#" -ge 2 ] || { echo "usage: $0 [--no-display] [--nested-sandbox [--host-network]] PRIVATE_ROOT COMMAND [ARGS...]" >&2; exit 2; }
if [ "$host_net" = 1 ]; then
  [ "$nested" = 1 ] || { echo "GUI-ISOLATION-REFUSED: --host-network needs --nested-sandbox" >&2; exit 2; }
  [ "${DALINIRA_LIVE_TESTS:-0}" = 1 ] || { echo "GUI-ISOLATION-REFUSED: --host-network is for the live tier only" >&2; exit 2; }
fi
root=$1; shift
command -v unshare >/dev/null && command -v ip >/dev/null || { echo "GUI-ISOLATION-REFUSED: unshare/ip missing" >&2; exit 2; }
uid=$(id -u); gid=$(id -g)
x_socket=""
if [ "$need_display" = 1 ]; then
  case "${DISPLAY:-}" in
    :[0-9]*) n=${DISPLAY#:}; n=${n%%.*}; x_socket=/tmp/.X11-unix/X$n ;;
    *) echo "GUI-ISOLATION-REFUSED: DISPLAY must be a local display (:N), got '${DISPLAY:-}'" >&2; exit 2 ;;
  esac
  [ -S "$x_socket" ] || { echo "GUI-ISOLATION-REFUSED: no X socket $x_socket" >&2; exit 2; }
  [ -n "${XAUTHORITY:-}" ] && [ -r "$XAUTHORITY" ] || { echo "GUI-ISOLATION-REFUSED: XAUTHORITY unreadable" >&2; exit 2; }
fi
mkdir -p "$root/home/.config" "$root/home/.cache" "$root/home/.local/share" "$root/home/.local/state" "$root/runtime" "$root/tmp" "$root/etc"
chmod 700 "$root" "$root/home" "$root/runtime" "$root/tmp"
printf '127.0.0.1 localhost\n::1 localhost\n' > "$root/etc/hosts"
printf 'nameserver 127.0.0.1\noptions timeout:1 attempts:1\n' > "$root/etc/resolv.conf"
printf 'passwd: files\ngroup: files\nshadow: files\nhosts: files\nnetworks: files\n' > "$root/etc/nsswitch.conf"
xauth_copy=""
if [ "$need_display" = 1 ]; then
  xauth_copy=$root/runtime/Xauthority
  cp "$XAUTHORITY" "$xauth_copy" && chmod 600 "$xauth_copy"
fi

# The last step: COMMAND runs under Landlock (scripts/isolated-test-run.py):
# beneath the user's home, only the repository and the Gecko runtime.
# --nested-sandbox: the same allow-list as locked mounts (see above).
repo="$(cd "$(dirname "$0")/.." && pwd)"
runner="$repo/scripts/isolated-test-run.py"
[ -f "$runner" ] || { echo "GUI-ISOLATION-REFUSED: isolated-test-run.py missing" >&2; exit 2; }
helper="$(cd "$(dirname "$0")" && pwd)/gui-nested-sandbox.sh"
pid_flags=""
keep_ro=""
user_home=$(getent passwd "$uid" | cut -d: -f6)
if [ "$nested" = 1 ]; then
  [ -f "$helper" ] || { echo "GUI-ISOLATION-REFUSED: gui-nested-sandbox.sh missing" >&2; exit 2; }
  case "$repo" in "$user_home"/?*) ;; *) echo "GUI-ISOLATION-REFUSED: repository is not beneath the home" >&2; exit 2 ;; esac
  case "$root" in "$repo"/?*) ;; *) echo "GUI-ISOLATION-REFUSED: PRIVATE_ROOT must be inside the repository" >&2; exit 2 ;; esac
  # As isolated-test-run.py: the Gecko development runtime's top directory
  # beneath the home, read-only.
  for cache in "$repo"/*/CMakeCache.txt; do
    [ -f "$cache" ] || continue
    path=$(sed -n 's/^DALINIRA_GECKO_DEVELOPMENT_RUNTIME:PATH=//p' "$cache")
    case "$path" in "$user_home"/?*) ;; *) continue ;; esac
    top_dir="$user_home/$(printf %s "${path#"$user_home"/}" | cut -d/ -f1)"
    [ -d "$top_dir" ] && [ "$top_dir" != "$repo" ] || continue
    case " $keep_ro " in *" $top_dir "*) ;; *) keep_ro="$keep_ro $top_dir" ;; esac
  done
  pid_flags="--pid --fork --mount-proc --kill-child"
fi
net_flag="--net"
[ "$host_net" = 1 ] && net_flag=""
status=0
DNG_ROOT="$root" DNG_UID="$uid" DNG_GID="$gid" DNG_X_SOCKET="$x_socket" DNG_XAUTH="$xauth_copy" DNG_LANDLOCK_RUNNER="$runner" \
DNG_DISPLAY="$( [ "$need_display" = 1 ] && printf %s "${DISPLAY:-}" )" DNG_LANG="${LANG:-C.UTF-8}" \
DNG_NESTED="$nested" DNG_HOST_NET="$host_net" DNG_HOST_NETNS="$(readlink /proc/self/ns/net)" DNG_HELPER="$helper" DNG_HOME="$user_home" DNG_KEEP_RW="$repo" DNG_KEEP_RO="${keep_ro# }" \
unshare --user --map-root-user $net_flag --mount --propagation private $pid_flags sh -c '
set -eu
r="$DNG_ROOT"
if [ "$DNG_HOST_NET" = 1 ]; then
  # Live tier: the host network and name service stay; D-Bus and the user
  # runtime directory are still hidden.
  hidden="/run/dbus /run/user/$DNG_UID"
else
  ip link set lo up
  for f in hosts resolv.conf nsswitch.conf; do mount --bind "$r/etc/$f" "/etc/$f"; done
  hidden="/run/systemd/resolve /run/dbus /run/nscd /var/run/nscd /run/user/$DNG_UID"
fi
for d in $hidden; do
  [ -d "$d" ] && mount -t tmpfs -o mode=0755 none "$d"
done
[ "$DNG_NESTED" != 1 ] || sh "$DNG_HELPER" mounts
fail() { echo "GUI-ISOLATION-REFUSED: $*" >&2; exit 1; }
if [ "$DNG_HOST_NET" = 1 ]; then
  [ "$(readlink /proc/self/ns/net)" = "$DNG_HOST_NETNS" ] || fail "host network expected"
  links="host"
else
links=$(ip -o link | cut -d: -f2 | tr -d " " | tr "\n" " ")
[ "$links" = "lo " ] || fail "interfaces: $links"
[ -z "$(ip route)" ] || fail "IPv4 routes present"
[ -z "$(ip -6 route | grep -v "^::1 \|^fe80\|^local\|^multicast\|^ff00" || true)" ] || fail "IPv6 routes present"
grep -qx "hosts: files" /etc/nsswitch.conf || fail "nsswitch"
[ -z "$(ls -A /run/systemd/resolve 2>/dev/null)" ] || fail "resolved socket visible"
getent hosts example.com >/dev/null 2>&1 && fail "a real name resolved"
fi
[ -z "$(ls -A /run/dbus 2>/dev/null)" ] || fail "system bus visible"
[ -z "$(ls -A "/run/user/$DNG_UID" 2>/dev/null)" ] || fail "user runtime directory visible"
if [ -n "$DNG_X_SOCKET" ]; then [ -S "$DNG_X_SOCKET" ] || fail "X socket not visible"; fi
if [ "$DNG_HOST_NET" = 1 ]; then
  echo "GUI-ISOLATION-OK network=host (live tier) bus=hidden runtime=private display=${DNG_DISPLAY:-none}"
else
  echo "GUI-ISOLATION-OK interfaces=[$links] routes=none hosts=files resolved=hidden runtime=private display=${DNG_DISPLAY:-none}"
fi
if [ "$DNG_NESTED" = 1 ]; then
  exec unshare --user --map-user="$DNG_UID" --map-group="$DNG_GID" -- sh "$DNG_HELPER" exec "$@"
fi
exec unshare --user --map-user="$DNG_UID" --map-group="$DNG_GID" -- \
  env -i PATH=/usr/bin:/bin LANG="$DNG_LANG" DISPLAY="$DNG_DISPLAY" XAUTHORITY="$DNG_XAUTH" \
  HOME="$r/home" XDG_CONFIG_HOME="$r/home/.config" XDG_CACHE_HOME="$r/home/.cache" \
  XDG_DATA_HOME="$r/home/.local/share" XDG_STATE_HOME="$r/home/.local/state" XDG_RUNTIME_DIR="$r/runtime" \
  TMPDIR="$r/tmp" DBUS_SESSION_BUS_ADDRESS=disabled: NO_AT_BRIDGE=1 DALINIRA_GUI_NETNS=1 \
  DALINIRA_LANDLOCK_ONLY=1 python3 -I "$DNG_LANDLOCK_RUNNER" "$@"
' sh "$@" || status=$?
exit "$status"
