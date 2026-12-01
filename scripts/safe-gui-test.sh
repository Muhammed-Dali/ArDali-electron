#!/usr/bin/env bash
# DaliNira safe GUI / engine test runner.
#
# GUI tests create real windows and start real Gecko host/content processes that use the GPU. On a workstation — in
# particular a hybrid Intel + NVIDIA laptop — they must run under these rules:
#
#   * only the real desktop display; never Xvfb or another virtual display,
#     and no GPU vendor / driver override variables;
#   * one GUI test at a time, guarded by a lock across all sessions;
#   * a hard timeout per test that terminates the whole process tree
#     (the test runs in its own session; every Gecko child
#     process in it is terminated as well);
#   * no retries and no stress loops: every test runs exactly once;
#   * before the next test, all child processes and any core dump processing
#     have finished;
#   * stop immediately when a test fails, times out, or when the kernel log
#     shows a new segfault or GPU driver error, a process crashed, or the
#     compositor reported a stall — even if the test itself reported success;
#   * the journal is watched for the whole session, not only while a test
#     runs: checks are contiguous from journal cursors taken when the session
#     starts, before every test (the gap since the previous check), after it,
#     and when the runner exits by any path. A warning in a gap between tests
#     stops the batch before the next test starts. Each window and every
#     problem line is recorded in gui-test-logs/session-*.log;
#   * no core dumps: processing one WebKit core dump takes systemd-coredump
#     ~5.5 GB of memory and stalled the desktop. Crashes are still logged and
#     detected (--keep-cores keeps them for debugging);
#   * a 1 Hz resource monitor (scripts/gui-test-monitor.py) records CPU,
#     PSS/private memory, content process and window counts, GPU engine time
#     and memory pressure to build/gui-test-logs/, and stops the test when
#     it exceeds a limit (e.g. more than one view's web processes, low
#     available memory, memory pressure);
#   * --contained: private storage (HOME and the XDG config/cache/data/state
#     directories) for the whole run, removed afterwards; the map probe runs
#     with no network route (scripts/gui-netns-exec.sh); exactly one named
#     test, which sees DALINIRA_GUI_CONTAINED=1 and may refuse without it;
#   * the user's home is out of a test's reach: every test has private
#     HOME/XDG directories (CMake) and runs under Landlock through
#     scripts/gui-test-gate.sh (under the home only this repository and the
#     Gecko development runtime, read-only, are granted);
#   * local deterministic pages by default. Opt-in tiers, only on request:
#       --manual           window-manager cases (media fullscreen)
#       --live             live sites (DuckDuckGo, YouTube)
#
# Usage:
#   scripts/safe-gui-test.sh [--build-dir DIR] [--manual] [--live] [--keep-cores] [TEST...]
#   scripts/safe-gui-test.sh [--build-dir DIR] --contained TEST
#   scripts/safe-gui-test.sh --list
#   --verbose streams CTest child output for crash diagnosis.
#
# Without TEST names, every ctest test labelled "gui" runs, in order.
# A plain `ctest --test-dir build` skips the GUI tier (it stays invisible).

set -u
ORIGINAL_ARGS=("$@")

BUILD_DIR="${DALINIRA_BUILD_DIR:-build}"
LIVE=0
MANUAL=0
KEEP_CORES=0
LIST_ONLY=0
VERBOSE=0
CONTAINED=0
TESTS=()
DEFAULT_TIMEOUT=300       # seconds, per test, when ctest has no TIMEOUT
CLEANUP_WAIT=10           # seconds for engine processes to follow a finished test out
COREDUMP_WAIT=180         # seconds for systemd-coredump to finish

die() { echo "safe-gui-test: STOP: $*" >&2; exit 2; }
note() { echo "safe-gui-test: $*"; }

while [ $# -gt 0 ]; do
  case "$1" in
    --build-dir) BUILD_DIR="$2"; shift 2 ;;
    --live) LIVE=1; shift ;;
    --manual) MANUAL=1; shift ;;
    --keep-cores) KEEP_CORES=1; shift ;;
    --contained) CONTAINED=1; shift ;;
    --list) LIST_ONLY=1; shift ;;
    --verbose) VERBOSE=1; shift ;;
    -h|--help) sed -n '2,49p' "$0"; exit 0 ;;
    -*) die "unknown option $1" ;;
    *) TESTS+=("$1"); shift ;;
  esac
done

[ -d "$BUILD_DIR" ] || die "build directory '$BUILD_DIR' not found"
BUILD_DIR="$(cd "$BUILD_DIR" && pwd)"
SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
LOG_DIR="$BUILD_DIR/gui-test-logs"
mkdir -p "$LOG_DIR"

# The GUI tier runs only when enabled (scripts/gui-test-gate.sh), and never
# with core dumps unless asked for.
export DALINIRA_GUI_TESTS=1
if [ "$KEEP_CORES" = 1 ]; then
  export DALINIRA_GUI_KEEP_CORES=1
else
  ulimit -c 0
fi
# Keep the existing conservative content-process limits until an authorized
# real Gecko run establishes budgets. The manual tier has its own limit.
if [ "$MANUAL" = 1 ]; then
  export DALINIRA_GUI_MANUAL=1
  export DALINIRA_GUI_MAX_WEB_PROCESSES="${DALINIRA_GUI_MAX_WEB_PROCESSES:-4}"
fi

gui_tests() {
  ctest --test-dir "$BUILD_DIR" -L '^gui$' --show-only=json-v1 2>/dev/null |
    python3 -c 'import json,sys; [print(t["name"]) for t in json.load(sys.stdin)["tests"]]'
}

# A test may declare its own content process budget in its ctest
# ENVIRONMENT (DALINIRA_GUI_MAX_WEB_PROCESSES), e.g. a two-tab test.
test_web_process_budget() {
  ctest --test-dir "$BUILD_DIR" -R "^$1\$" --show-only=json-v1 2>/dev/null | python3 -c '
import json, sys
tests = json.load(sys.stdin)["tests"]
env = [p["value"] for p in tests[0].get("properties", []) if p["name"] == "ENVIRONMENT"] if tests else []
for item in (env[0] if env else []):
    if item.startswith("DALINIRA_GUI_MAX_WEB_PROCESSES="):
        print(item.split("=", 1)[1])'
}

test_timeout() {
  ctest --test-dir "$BUILD_DIR" -R "^$1\$" --show-only=json-v1 2>/dev/null | python3 -c '
import json, sys
tests = json.load(sys.stdin)["tests"]
t = [p["value"] for p in tests[0].get("properties", []) if p["name"] == "TIMEOUT"] if tests else []
print(int(float(t[0])) if t else 0)'
}

if [ "$LIST_ONLY" = 1 ]; then gui_tests; exit 0; fi

# Cover the display probe, running tests and gaps with the same persistent
# guard used for headless security tests/builds. A STOP survives runner exits.
if [ "${DALINIRA_HEALTH_GUARDED:-0}" != 1 ]; then
  exec python3 -I "$SCRIPT_DIR/system-health-guard.py" \
    --state "$SCRIPT_DIR/../scratch/system-health-guard.json" --timeout 86400 -- \
    env DALINIRA_HEALTH_GUARDED=1 bash "$0" "${ORIGINAL_ARGS[@]}"
fi

# ---------------------------------------------------------------------------
# Environment checks: real desktop only, no GPU overrides.
# ---------------------------------------------------------------------------
for var in __EGL_VENDOR_LIBRARY_FILENAMES __EGL_VENDOR_LIBRARY_DIRS __GLX_VENDOR_LIBRARY_NAME \
           DRI_PRIME __NV_PRIME_RENDER_OFFLOAD __VK_LAYER_NV_optimus MESA_LOADER_DRIVER_OVERRIDE \
           LIBGL_ALWAYS_SOFTWARE GBM_BACKEND WEBKIT_DISABLE_DMABUF_RENDERER WEBKIT_DISABLE_COMPOSITING_MODE; do
  [ -n "${!var:-}" ] && die "GPU override $var is set; GUI tests run only with the desktop's own GPU selection"
done
[ -n "${DISPLAY:-}" ] || die "no DISPLAY: GUI tests need the real desktop session"
SESSION_DISPLAY="$(systemctl --user show-environment 2>/dev/null | sed -n 's/^DISPLAY=//p')"
if [ -n "$SESSION_DISPLAY" ] && [ "$DISPLAY" != "$SESSION_DISPLAY" ]; then
  die "DISPLAY=$DISPLAY is not the desktop session's display ($SESSION_DISPLAY)"
fi
display_number="${DISPLAY#*:}"; display_number="${display_number%%.*}"
if pgrep -a -x 'Xvfb|Xephyr|Xvnc|Xdummy' 2>/dev/null | grep -qE "(^| ):${display_number}( |$)"; then
  die "DISPLAY=$DISPLAY is served by a virtual X server"
fi

# One GUI test session at a time, across terminals and tools.
LOCK_FILE="${XDG_RUNTIME_DIR:-/tmp}/dalinira-gui-tests.lock"
exec 9>"$LOCK_FILE" || die "cannot open lock $LOCK_FILE"
flock -n 9 || die "another GUI test session holds $LOCK_FILE"

# ---------------------------------------------------------------------------
# Session-wide journal monitoring. Every check reads the journal from the
# cursor the previous check ended at, so the windows are contiguous: a
# problem logged between two tests (or before the first) is never outside
# every window. The new cursor comes from the same query that returned the
# entries, so nothing logged between a check and its cursor update is lost.
# ---------------------------------------------------------------------------
SESSION_LOG="$LOG_DIR/session-$(date +%Y%m%d-%H%M%S).log"
KERNEL_PROBLEMS='segfault|general protection|traps:|NVRM|Xid|nvidia.*(error|fail)|GPU HANG|gpu hang|i915.*(error|reset|hang)|amdgpu.*(error|fault|timeout)|drm.*(error|timeout)|xhci.*error|hung task|Out of memory'
COMPOSITOR_PROBLEMS='main thread was hanging|kwin.*(frozen|not responding)'
session_log() { echo "$(date '+%F %T%z') $*" >> "$SESSION_LOG"; }
journal_cursor() {  # cursor of the newest entry (args: journalctl filters)
  journalctl "$@" -n 1 --show-cursor -q --no-pager 2>/dev/null | sed -n 's/^-- cursor: //p' | tail -n 1
}
KERNEL_CURSOR="$(journal_cursor -k)"
JOURNAL_CURSOR="$(journal_cursor)"
[ -n "$KERNEL_CURSOR" ] && [ -n "$JOURNAL_CURSOR" ] ||
  die "cannot read the kernel journal (journalctl -k); GPU driver errors could not be detected"
LAST_CHECK_EPOCH="$(date +%s)"
SESSION_STOPPED=0
FINAL_CHECK_DONE=0
session_log "session start pid $$; build $BUILD_DIR; kernel $(uname -r); kernel cursor $KERNEL_CURSOR"
# Context only: matches from earlier in this boot, before the session. They
# are reported, not a stop condition; the stop window starts now.
earlier="$(journalctl -k -b 0 -o short-precise --no-pager -q 2>/dev/null | grep -iE "$KERNEL_PROBLEMS")"
if [ -n "$earlier" ]; then
  note "before this session, this boot logged $(echo "$earlier" | wc -l) kernel problem line(s); latest:"
  echo "$earlier" | tail -n 1 | sed 's/^/safe-gui-test:   /'
  echo "$earlier" | sed 's/^/  before-session: /' >> "$SESSION_LOG"
fi
note "session journal monitoring: $SESSION_LOG"

# Sets JOURNAL_ENTRIES to the entries after the cursor in variable $1 and
# advances that cursor. Runs in the current shell (never in $(...), which
# would lose the cursor update). Rest = journalctl filters.
journal_since_cursor() {
  local var="$1" out next; shift
  out="$(journalctl "$@" --after-cursor "${!var}" --show-cursor -o short-precise -q --no-pager)" ||
    die "journal read failed; cannot establish system health"
  next="$(printf '%s\n' "$out" | sed -n 's/^-- cursor: //p' | tail -n 1)"
  [ -n "$next" ] && printf -v "$var" '%s' "$next"
  JOURNAL_ENTRIES="$(printf '%s\n' "$out" | grep -v '^-- cursor: ')"
}

# Checks the journal and core dumps since the previous check.
# $1 = description of the window; $2 = "report" to record without stopping
# (used by the exit handler). Returns 1 when a problem was found.
check_system_health() {
  local window="$1" mode="${2:-stop}" since="@$LAST_CHECK_EPOCH" now problems found=0
  now="$(date +%s)"
  journal_since_cursor KERNEL_CURSOR -k
  problems="$(printf '%s\n' "$JOURNAL_ENTRIES" | grep -iE "$KERNEL_PROBLEMS")"
  if [ -n "$problems" ]; then
    # The exact one-frame i915 display-timing record is recorded, not a stop
    # (system-health-guard.py display_timing_event, the single authority; its
    # rate limit is the guard's, which watches the same journal). A failed or
    # incomplete classification keeps every line (fail closed).
    local classified
    if classified="$(printf '%s\n' "$problems" | python3 -I "$SCRIPT_DIR/health_display_timing_filter.py")" &&
       [ "$(printf '%s\n' "$classified" | grep -c .)" -eq "$(printf '%s\n' "$problems" | grep -c .)" ] &&
       ! printf '%s\n' "$classified" | grep -qvE $'^(TIMING|KEEP)\t'; then
      printf '%s\n' "$classified" | sed -n $'s/^TIMING\t/  display-timing (recorded, not a stop): /p' >> "$SESSION_LOG"
      problems="$(printf '%s\n' "$classified" | sed -n $'s/^KEEP\t//p')"
    fi
  fi
  if [ -n "$problems" ]; then
    echo "$problems" >&2
    echo "$problems" | sed 's/^/  kernel: /' >> "$SESSION_LOG"
    session_log "STOP: kernel crash or GPU/driver problem $window"
    [ "$mode" = report ] || die "kernel reported a crash or GPU/driver problem $window"
    found=1
  fi
  # Listed even when core dumps are disabled (COREFILE "none").
  problems="$(coredumpctl list --since "$since" --no-legend --no-pager 2>/dev/null | grep -v 'No coredumps')"
  if [ -n "$problems" ]; then
    echo "$problems" >&2
    echo "$problems" | sed 's/^/  coredump: /' >> "$SESSION_LOG"
    session_log "STOP: a process crashed $window"
    [ "$mode" = report ] || die "a process crashed $window"
    found=1
  fi
  # The desktop itself: KWin logs this when its main thread was blocked.
  journal_since_cursor JOURNAL_CURSOR
  problems="$(printf '%s\n' "$JOURNAL_ENTRIES" | grep -E "$COMPOSITOR_PROBLEMS")"
  if [ -n "$problems" ]; then
    echo "$problems" >&2
    echo "$problems" | sed 's/^/  compositor: /' >> "$SESSION_LOG"
    session_log "STOP: compositor stall $window"
    [ "$mode" = report ] || die "the compositor reported a stall $window"
    found=1
  fi
  LAST_CHECK_EPOCH="$now"
  [ $found = 0 ] && session_log "clean: $window"
  return $found
}

# Any exit (success, a stop, a signal) checks the tail since the last check.
final_health_check() {
  [ "$FINAL_CHECK_DONE" = 1 ] && return 0
  FINAL_CHECK_DONE=1
  if ! check_system_health "after the last check, at runner exit" report; then
    echo "safe-gui-test: STOP: a problem was logged after the last test check (see $SESSION_LOG)" >&2
    return 1
  fi
  return 0
}
on_exit() {
  local status=$?
  # The outer guard sends TERM on a live journal problem. Tests have their
  # own session, so terminate that session too before leaving this runner.
  if [ -n "${ACTIVE_TEST_PID:-}" ]; then
    kill -TERM -- "-$ACTIVE_TEST_PID" 2>/dev/null
    session_pids "$ACTIVE_TEST_PID" | xargs -r kill -TERM 2>/dev/null
    sleep 0.2
    kill -KILL -- "-$ACTIVE_TEST_PID" 2>/dev/null
    session_pids "$ACTIVE_TEST_PID" | xargs -r kill -KILL 2>/dev/null
  fi
  [ -n "${ACTIVE_MONITOR_PID:-}" ] && kill -TERM "$ACTIVE_MONITOR_PID" 2>/dev/null
  final_health_check || status=2
  session_log "session end (exit $status)"
  [ -n "${PRIVATE_ROOT:-}" ] && rm -rf "$PRIVATE_ROOT"
  exit $status
}
trap on_exit EXIT
trap 'exit 130' INT TERM
LAST_LABEL=""

# Informational: which GPU drives which render node on this boot (numbering
# is not stable across boots, so it is never assumed).
for node in /sys/class/drm/renderD*; do
  [ -e "$node/device" ] || continue
  note "GPU $(basename "$node"): driver=$(basename "$(readlink -f "$node/device/driver")") vendor=$(cat "$node/device/vendor")"
done

PROBE="$BUILD_DIR/dalinira-x11-map-probe"
[ -x "$PROBE" ] || die "$PROBE is missing (build target dalinira-x11-map-probe)"
PROBE_CMD=("$PROBE" 5000)
if [ "$CONTAINED" = 1 ]; then
  [ ${#TESTS[@]} -eq 1 ] || die "--contained runs exactly one named test"
  [ "$LIVE" = 0 ] && [ "$MANUAL" = 0 ] || die "--contained excludes --live and --manual"
  PRIVATE_ROOT="$(mktemp -d "${TMPDIR:-/tmp}/dng-gui-XXXXXX")" || die "cannot create private storage"
  chmod 700 "$PRIVATE_ROOT"   # removed by on_exit
  mkdir -p "$PRIVATE_ROOT/home/.config" "$PRIVATE_ROOT/home/.cache" "$PRIVATE_ROOT/home/.local/share" "$PRIVATE_ROOT/home/.local/state"
  export HOME="$PRIVATE_ROOT/home" XDG_CONFIG_HOME="$PRIVATE_ROOT/home/.config" XDG_CACHE_HOME="$PRIVATE_ROOT/home/.cache" \
         XDG_DATA_HOME="$PRIVATE_ROOT/home/.local/share" XDG_STATE_HOME="$PRIVATE_ROOT/home/.local/state"
  export DALINIRA_GUI_CONTAINED=1 DALINIRA_GUI_PRIVATE_ROOT="$PRIVATE_ROOT"
  PROBE_CMD=("$SCRIPT_DIR/gui-netns-exec.sh" "$PRIVATE_ROOT/probe" "$PROBE" 5000)
  note "contained run: private storage $PRIVATE_ROOT; the map probe has no network route"
fi
"${PROBE_CMD[@]}" || die "the desktop did not map a test window; GUI tests cannot run on this session"

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
session_pids() {  # every process still in session $1
  ps -eo sid=,pid= | awk -v s="$1" '$1 == s { print $2 }'
}

wait_for_coredumps() {
  local waited=0
  while pgrep -x systemd-coredum >/dev/null 2>&1 || pgrep -f 'systemd-coredump@' >/dev/null 2>&1; do
    [ $waited -ge $COREDUMP_WAIT ] && die "core dump processing did not finish within ${COREDUMP_WAIT}s"
    sleep 1; waited=$((waited + 1))
  done
}

run_guarded() {  # $1 = label, $2 = hard timeout (s), rest = command
  local label="$1" limit="$2"; shift 2
  wait_for_coredumps
  # The gap since the previous check (session start or the previous test):
  # a problem logged there stops the batch before this test starts.
  if [ -n "$LAST_LABEL" ]; then
    check_system_health "between tests (after $LAST_LABEL, before $label)"
  else
    check_system_health "before the first test (since the session started)"
  fi
  note "== $label (hard timeout ${limit}s)"
  session_log "test start: $label"
  # A new session per test: the test and every engine process it starts share
  # the session id, so the whole tree can be terminated together.
  setsid "$@" &
  local pid=$! status=0 elapsed=0 timed_out=0 stopped=""
  ACTIVE_TEST_PID=$pid
  local log_base; log_base="$LOG_DIR/$(echo "$label" | tr -c 'A-Za-z0-9_.-' '_')-$(date +%Y%m%d-%H%M%S)"
  rm -f "$log_base.stop"
  python3 "$SCRIPT_DIR/gui-test-monitor.py" --session "$pid" --out "$log_base.csv" --stop-file "$log_base.stop" \
    > "$log_base.summary" 2>&1 &
  local monitor=$!
  ACTIVE_MONITOR_PID=$monitor
  while kill -0 "$pid" 2>/dev/null; do
    if [ -s "$log_base.stop" ]; then
      stopped="$(cat "$log_base.stop")"
      note "$label: resource limit: $stopped; terminating its process tree"
      kill -TERM -- "-$pid" 2>/dev/null; session_pids "$pid" | xargs -r kill -TERM 2>/dev/null
      sleep 3
      kill -KILL -- "-$pid" 2>/dev/null; session_pids "$pid" | xargs -r kill -KILL 2>/dev/null
      break
    fi
    if [ $elapsed -ge "$limit" ]; then
      timed_out=1
      note "$label exceeded ${limit}s; terminating its process tree"
      kill -TERM -- "-$pid" 2>/dev/null; session_pids "$pid" | xargs -r kill -TERM 2>/dev/null
      sleep 5
      kill -KILL -- "-$pid" 2>/dev/null; session_pids "$pid" | xargs -r kill -KILL 2>/dev/null
      break
    fi
    sleep 1; elapsed=$((elapsed + 1))
  done
  wait "$pid" 2>/dev/null; status=$?
  # Gecko child processes (content/network/helpers) must follow the
  # test process out (their IPC connections close with it) before anything
  # else starts. Any that outlive it are orphans: terminate them and fail.
  local waited=0 orphans=""
  while [ -n "$(session_pids "$pid")" ]; do
    if [ $waited -ge $CLEANUP_WAIT ]; then
      orphans="$(session_pids "$pid" | xargs -r ps -o pid=,comm= -p 2>/dev/null | tr '\n' ' ')"
      note "$label left processes behind: $orphans; terminating them"
      session_pids "$pid" | xargs -r kill -KILL 2>/dev/null
      sleep 1
      break
    fi
    sleep 1; waited=$((waited + 1))
  done
  [ $waited -gt 0 ] && [ -z "$orphans" ] && note "$label: engine processes exited ${waited}s after the test"
  kill -TERM "$monitor" 2>/dev/null; wait "$monitor" 2>/dev/null
  ACTIVE_TEST_PID=""
  ACTIVE_MONITOR_PID=""
  sed 's/^/safe-gui-test: /' "$log_base.summary"
  wait_for_coredumps
  session_log "test end: $label (exit $status)"
  check_system_health "during $label (including its cleanup)"
  LAST_LABEL="$label"
  [ -n "$stopped" ] && die "$label exceeded a resource limit: $stopped"
  [ -n "$orphans" ] && [ $timed_out = 0 ] && die "$label left orphan engine processes: $orphans"
  [ $timed_out = 1 ] && die "$label timed out"
  [ $status -ne 0 ] && die "$label failed (exit $status)"
  note "$label passed in ${elapsed}s"
  sleep 3   # let the compositor and GPU settle before the next GUI test
}

# ---------------------------------------------------------------------------
# GUI tests, strictly one at a time
# ---------------------------------------------------------------------------
[ ${#TESTS[@]} -eq 0 ] && mapfile -t TESTS < <(gui_tests)
DEFAULT_WEB_PROCESS_BUDGET="${DALINIRA_GUI_MAX_WEB_PROCESSES:-2}"
CTEST_VERBOSE_ARGS=()
[ "$VERBOSE" = 1 ] && CTEST_VERBOSE_ARGS=(--verbose)
[ ${#TESTS[@]} -eq 0 ] && die "no GUI tests found (ctest label 'gui')"
LIVE_ENV=()
[ "$LIVE" = 1 ] && LIVE_ENV=(DALINIRA_LIVE_TESTS=1 DALINIRA_LIVE_MEDIA_TEST=1)

for name in "${TESTS[@]}"; do
  limit="$(test_timeout "$name")"
  [ "${limit:-0}" -gt 0 ] || limit=$DEFAULT_TIMEOUT
  # ctest enforces its own TIMEOUT first; this is the outer hard limit.
  budget="$(test_web_process_budget "$name")"
  [ -n "$budget" ] && note "$name declares a budget of $budget content processes"
  export DALINIRA_GUI_MAX_WEB_PROCESSES="${budget:-$DEFAULT_WEB_PROCESS_BUDGET}"
  run_guarded "$name" $((limit + 30)) \
    env "${LIVE_ENV[@]}" ctest --test-dir "$BUILD_DIR" -R "^${name}\$" --output-on-failure "${CTEST_VERBOSE_ARGS[@]}" --timeout "$limit"
done
final_health_check || exit 2
note "all ${#TESTS[@]} GUI test(s) passed; no crashes or GPU errors were logged during the session"
