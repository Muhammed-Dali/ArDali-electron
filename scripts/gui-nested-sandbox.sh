#!/bin/sh
# Test-only helper for `gui-netns-exec.sh --nested-sandbox` (GUI tests whose
# engine builds its own sandbox in user and mount namespaces, as Gecko's
# content-process sandbox does).
#
# Landlock (scripts/isolated-test-run.py) forbids mount(2) for everything it
# confines, so such an engine sandbox cannot set up its mounts. The engine
# sandbox must stay on. This mode therefore rebuilds the same allow-list with mounts instead:
# beneath the user's home only the repository (read-write) and the Gecko
# development runtime (read-only) stay visible. It adds a private PID
# namespace and /proc, so /proc/<host pid>/root cannot lead back to the home.
# The mounts are made by the outer user namespace. Copied into the test's
# nested user namespace, they are locked (MNT_LOCKED): the test cannot unmount
# them to uncover the home. `exec` proves that before COMMAND starts.
#
#   gui-nested-sandbox.sh mounts      (outer userns root, before COMMAND)
#   gui-nested-sandbox.sh exec CMD... (the calling user, nested userns)
set -eu
fail() { echo "GUI-ISOLATION-REFUSED: $*" >&2; exit 1; }
home=${DNG_HOME:?}
top=${home#/}
top=/${top%%/*}
[ "$top" != / ] && [ "$top" != "$home" ] || fail "unexpected home layout: $home"

# Fail closed unless only the kept directories are visible (both modes:
# `exec` outside this setup must refuse, not run with the home in reach).
assert_hidden() {
  kept=$(for p in ${DNG_KEEP_RW:?} ${DNG_KEEP_RO:-}; do q=${p#"$home"/}; echo "${q%%/*}"; done | LC_ALL=C sort -u | tr '\n' ' ')
  seen=$(ls -A "$home" | LC_ALL=C sort | tr '\n' ' ')
  # Never print what else is there: names under a real home are private.
  [ "$seen" = "$kept" ] || fail "the home shows $(printf '%s\n' $seen | wc -l) entries, expected only [$kept]"
  [ "$(ls -A "$top")" = "${home#"$top"/}" ] || fail "other entries remain under $top"
  for n in .config .local .cache .ssh .gnupg .mozilla .bashrc .zshrc; do
    [ ! -e "$home/$n" ] || fail "$home/$n is visible"
  done
  [ "$(cat /proc/1/comm)" != systemd ] || fail "host processes visible (no private PID namespace)"
  [ "$(ls -d /proc/[0-9]* | wc -l)" -lt 16 ] || fail "too many processes visible in the private PID namespace"
}

case "${1:-}" in
mounts)
  stage=/run/user/${DNG_UID:?}
  [ -d "$stage" ] && [ -z "$(ls -A "$stage")" ] || fail "no empty private runtime directory to stage mounts"
  mkdir "$stage/keep"
  i=0
  for p in ${DNG_KEEP_RW:?} ${DNG_KEEP_RO:-}; do
    case "$p" in "$home"/?*) ;; *) fail "kept path is not beneath the home: $p" ;; esac
    [ -d "$p" ] || fail "kept path missing: $p"
    i=$((i + 1)); mkdir "$stage/keep/$i"; mount --rbind "$p" "$stage/keep/$i"
  done
  mount -t tmpfs -o mode=0755,size=1m,nosuid,nodev none "$top"
  # As Landlock: /root denied. Mounted personal volumes are hidden too.
  if [ -d /root ]; then mount -t tmpfs -o mode=0700,size=1m,nosuid,nodev none /root 2>/dev/null || [ ! -r /root ] || fail "/root stays readable"; fi
  for v in /media /run/media; do [ ! -d "$v" ] || mount -t tmpfs -o mode=0755,size=1m,nosuid,nodev none "$v"; done
  i=0
  for p in ${DNG_KEEP_RW} ${DNG_KEEP_RO:-}; do
    i=$((i + 1)); mkdir -p "$p"; mount --move "$stage/keep/$i" "$p"
  done
  for p in ${DNG_KEEP_RO:-}; do mount -o remount,bind,ro "$p"; done
  rmdir "$stage/keep"/* "$stage/keep"
  # The test's runtime directory: this private tmpfs, not a path under the
  # per-test directory. Unix socket paths are limited to 107 bytes, and an
  # engine IPC socket under the per-test directory exceeds that.
  chmod 0700 "$stage"
  assert_hidden
  echo "GUI-NESTED-SANDBOX-OK home=[$seen] read-only=[${DNG_KEEP_RO:-}] pid=private proc=private"
  ;;
exec)
  shift
  [ "$#" -gt 0 ] || fail "no command"
  [ "$(id -u)" = "${DNG_UID:?}" ] || fail "not the calling user"
  assert_hidden
  runtime=/run/user/$DNG_UID
  [ -d "$runtime" ] && [ -O "$runtime" ] && [ -z "$(ls -A "$runtime")" ] || fail "private runtime directory not ready"
  [ "$(stat -c %a "$runtime")" = 700 ] || fail "runtime directory is not 0700"
  # A new user + mount namespace gets copies of these mounts, locked.
  if unshare --user --map-root-user --mount umount -l "$top" 2>/dev/null; then fail "the home mount can be lifted"; fi
  if unshare --user --map-root-user --mount sh -c 'umount -l "$1" 2>/dev/null && [ -e "$2/.config" ]' sh "$top" "$home"; then
    fail "the home is reachable after an unmount"
  fi
  for p in ${DNG_KEEP_RO:-}; do
    if touch "$p/.dalinira-ro-probe" 2>/dev/null; then rm -f "$p/.dalinira-ro-probe"; fail "$p is writable"; fi
  done
  # The test's own settings pass; HOME/XDG/TMPDIR and sockets do not.
  # CUDA_VISIBLE_DEVICES and LIBVA_DRIVER_NAME only narrow video decode to
  # the integrated GPU (the dGPU incident of 2026-10-30); they never widen it.
  # LC_ALL=C: in a Turkish locale [A-Z] does not match "I".
  for n in $(env | LC_ALL=C sed -n 's/^\(DALINIRA_[A-Z0-9_]*\|QT_QPA_PLATFORM\|GDK_BACKEND\|CUDA_VISIBLE_DEVICES\|LIBVA_DRIVER_NAME\|GST_REGISTRY_1_0\|LC_ALL\)=.*/\1/p' | sort -u); do
    eval "v=\${$n}"
    set -- "$n=$v" "$@"
  done
  echo "GUI-NESTED-SANDBOX-EXEC unlift=checked landlock=none engine-sandbox=allowed"
  exec env -i PATH=/usr/bin:/bin LANG="${DNG_LANG:-C.UTF-8}" DISPLAY="${DNG_DISPLAY:-}" XAUTHORITY="${DNG_XAUTH:-}" \
    HOME="$DNG_ROOT/home" XDG_CONFIG_HOME="$DNG_ROOT/home/.config" XDG_CACHE_HOME="$DNG_ROOT/home/.cache" \
    XDG_DATA_HOME="$DNG_ROOT/home/.local/share" XDG_STATE_HOME="$DNG_ROOT/home/.local/state" XDG_RUNTIME_DIR="$runtime" \
    TMPDIR="$DNG_ROOT/tmp" DBUS_SESSION_BUS_ADDRESS=disabled: NO_AT_BRIDGE=1 DALINIRA_GUI_NETNS=1 \
    DALINIRA_GUI_NESTED_SANDBOX=1 DALINIRA_ISOLATED_TEST_RUN=1 "$@"
  ;;
*) fail "usage: $0 mounts | exec COMMAND..." ;;
esac
