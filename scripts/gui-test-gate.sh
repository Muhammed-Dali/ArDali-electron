#!/bin/sh
# ctest wrapper for DaliNira tests that open real windows (the GUI tier).
#
# A plain `ctest` must stay invisible and light on a developer's desktop, so
# these tests only run when DALINIRA_GUI_TESTS=1 is set. That is done by
# scripts/safe-gui-test.sh (the desktop runner: one test at a time, resource
# monitor, crash checks) and by CI on a virtual display. Otherwise the test
# reports "Skipped" (exit 77, the tests' SKIP_RETURN_CODE).
#
# Core dumps are off for the test and every engine process it starts
# (RLIMIT_CORE is inherited): processing one browser-engine core dump has
# taken systemd-coredump about 5.5 GB of memory. Crashes are still logged.
# DALINIRA_GUI_KEEP_CORES=1 keeps them for debugging.

if [ "${DALINIRA_GUI_TESTS:-0}" != 1 ]; then
  echo "SKIPPED: this test opens real windows. Run it with scripts/safe-gui-test.sh"
  echo "(or set DALINIRA_GUI_TESTS=1 on a virtual display, as CI does)."
  exit 77
fi
[ "${DALINIRA_GUI_KEEP_CORES:-0}" = 1 ] || ulimit -c 0
# The user's home stays out of reach (scripts/isolated-test-run.py, Landlock),
# except for tests that build their own namespace sandbox: Landlock forbids
# the mount changes they need, and they contain themselves.
case " $* " in
  *" --contained-check "*|*security_netns_run.sh*|*gui-netns-exec.sh*) exec "$@" ;;
esac
# Tests whose engine builds its own sandbox in namespaces declare
# DALINIRA_GUI_NESTED_SANDBOX=1 in CMake: Landlock forbids the mounts that
# sandbox needs. They get the same home allow-list as locked
# mounts, a private PID namespace and /proc, loopback-only networking and a
# private runtime directory instead (gui-netns-exec.sh --nested-sandbox).
if [ "${DALINIRA_GUI_NESTED_SANDBOX:-0}" = 1 ]; then
  [ -n "${DALINIRA_TEST_ISOLATION_ROOT:-}" ] || { echo "GUI-ISOLATION-REFUSED: no private test directory" >&2; exit 2; }
  # Live-tier tests (DALINIRA_GUI_HOST_NETWORK=1 in CMake) keep the host
  # network; gui-netns-exec.sh refuses that outside safe-gui-test.sh --live.
  if [ "${DALINIRA_GUI_HOST_NETWORK:-0}" = 1 ]; then
    exec "$(dirname "$0")/gui-netns-exec.sh" --nested-sandbox --host-network "$DALINIRA_TEST_ISOLATION_ROOT/netns" "$@"
  fi
  exec "$(dirname "$0")/gui-netns-exec.sh" --nested-sandbox "$DALINIRA_TEST_ISOLATION_ROOT/netns" "$@"
fi
exec python3 -I "$(dirname "$0")/isolated-test-run.py" "$@"
