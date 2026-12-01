#!/bin/sh
# Runs the Stage 1 native Wayland prototype suite, once per page device pixel
# ratio, through scripts/isolated-test-run.py (Landlock: no access to the
# user's home outside the repository).
#
#   run-isolated.sh <build dir> [scale ...]     (default scales: 1 2 1.5)
#   DNG_WL_TEST_FUNCTIONS="fn1 fn2"  run only these test functions
#   DNG_WL_CLIENT_DEBUG=1            WAYLAND_DEBUG=1 in the clients' logs
#   DNG_WL_ROOT_BASE=<dir>           where the private roots are created
#
# Both processes start from an empty environment: QT_QPA_PLATFORM=offscreen
# for the compositor, a private XDG_RUNTIME_DIR/HOME/TMPDIR under a fresh
# directory next to the build directory, no DISPLAY or WAYLAND_DISPLAY, and
# D-Bus addresses that point at a socket that does not exist. The client
# connects only to the private socket (absolute WAYLAND_DISPLAY) or to a
# pre-connected WAYLAND_SOCKET. Nothing is opened on the operator's desktop.
set -eu

BUILD=$(cd "$1" && pwd)
shift
SCALES=${*:-"1 2 1.5"}
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../../../../.." && pwd)
# Private roots go next to the build directory (short paths: sun_path holds
# 107 bytes), or under DNG_WL_ROOT_BASE (must exist), e.g. inside the build
# directory itself so nothing else is created beside it.
BASE=${DNG_WL_ROOT_BASE:-$(dirname "$BUILD")}
BASE=$(cd "$BASE" && pwd)
TEST="$BUILD/tst_gecko_wayland_compositor"
case "${DNG_WL_SUITE:-compositor}" in
  compositor) ;;
  host) TEST="$BUILD/tst_gecko_wayland_host" ;;
  ledger) TEST="$BUILD/tst_gecko_trusted_frame_ledger" ;;
  presenter) TEST="$BUILD/tst_gecko_wayland_presenter" ;;
  *) echo "unknown prototype suite" >&2; exit 2 ;;
esac
[ -x "$TEST" ] || { echo "run-isolated: $TEST not built" >&2; exit 2; }

ulimit -c 0   # no core files, from the suite or the clients
status=0
for scale in $SCALES; do
  ROOT=$(mktemp -d "$BASE/r.XXXX")   # short: sun_path is limited to 107 bytes
  chmod 700 "$ROOT"
  mkdir -m 700 "$ROOT/home" "$ROOT/xdg"
  echo "=== page DPR $scale (private root $ROOT) ==="
  set +e
  env -i \
    PATH=/usr/bin:/bin LANG=C.UTF-8 \
    HOME="$ROOT/home" XDG_RUNTIME_DIR="$ROOT/xdg" TMPDIR="$ROOT" \
    XDG_CONFIG_HOME="$ROOT/home/.config" XDG_CACHE_HOME="$ROOT/home/.cache" \
    DBUS_SESSION_BUS_ADDRESS="unix:path=$ROOT/no-bus" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$ROOT/no-bus" \
    QT_QPA_PLATFORM=offscreen QT_SCALE_FACTOR="$scale" \
    DNG_WL_TEST_ROOT="$ROOT" QTEST_DISABLE_CORE_DUMP=1 QTEST_DISABLE_STACK_DUMP=1 \
    ${DNG_WL_CLIENT_DEBUG:+DNG_WL_CLIENT_DEBUG=1} \
    ${DNG_PRESENTER_BASELINE:+DNG_PRESENTER_BASELINE=1} \
    python3 "$REPO/scripts/isolated-test-run.py" "$TEST" ${DNG_WL_TEST_FUNCTIONS:-} \
      -o "$ROOT/result.txt,txt" -o "-,txt"
  rc=$?
  set -e
  echo "=== page DPR $scale: exit $rc ==="
  [ $rc -eq 0 ] || status=$rc
  if [ $rc -eq 0 ] && [ "${DNG_WL_KEEP_ROOT:-0}" != 1 ]; then rm -rf "$ROOT"; else echo "kept $ROOT for inspection"; fi
done
exit $status
