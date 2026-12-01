#!/usr/bin/env bash
# Build DaliNira's dedicated Gecko runtime (Firefox ESR, unmodified upstream
# source) from the pinned, signature-verified source archive.
#
#   tools/build_gecko_esr.sh LABEL WORKDIR
#
# LABEL names one independent build (a, b). Each build extracts the archive
# afresh, uses its own HOME, mozbuild state and object directory, and runs in a
# scrubbed environment (env -i). It never touches the network: bootstrap and
# toolchain downloads are disabled in packaging/gecko-esr/mozconfig, and an
# archive whose SHA-256 differs from the pin is refused.
#
# Resource bounds (this is a shared desktop): -j JOBS (default 4) at nice 10 /
# idle IO class, and a watchdog that stops the build when available memory or
# free disk falls below a floor. There are no automatic retries.
#
# Wrap this script in scripts/system-health-guard.py for journal monitoring:
#   python3 scripts/system-health-guard.py --state STATE --timeout SECONDS -- \
#       tools/build_gecko_esr.sh a WORKDIR
set -euo pipefail

label="${1:?usage: build_gecko_esr.sh LABEL WORKDIR}"
work="$(realpath -m "${2:?usage: build_gecko_esr.sh LABEL WORKDIR}")"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
recipe="$repo/packaging/gecko-esr"
jobs="${DALINIRA_GECKO_JOBS:-4}"
min_mem_mib="${DALINIRA_GECKO_MIN_AVAILABLE_MIB:-1536}"
min_disk_gib="${DALINIRA_GECKO_MIN_FREE_GIB:-25}"
# wasi-toolchain/ and wasi-bin/ for the recipe's RLBox wasm sandboxing
# (packaging/gecko-esr/mozconfig).
wasi_root="$(realpath -m "${DALINIRA_WASI_ROOT:-$work}")"

[[ "$label" =~ ^[a-z0-9]+$ ]] || { echo "invalid label" >&2; exit 2; }
archive="$work/upstream/firefox-153.7.0esr.source.tar.xz"
expected="$(tr -d ' \n' < "$recipe/source.sha256")"
actual="$(sha256sum "$archive" | cut -d' ' -f1)"
[ "$actual" = "$expected" ] || { echo "source archive hash differs from the pin" >&2; exit 3; }

root="$work/build-$label"
[ ! -e "$root" ] || { echo "$root exists: builds start from nothing" >&2; exit 4; }
mkdir -p "$root/home" "$root/state"
tar -C "$root" -xf "$archive"
src="$root/firefox-153.7.0"
cp "$recipe/mozconfig" "$root/mozconfig.recipe"
printf '%s\n' ". $recipe/mozconfig" "mk_add_options MOZ_OBJDIR=$root/obj" > "$root/mozconfig"

watchdog() {
  while sleep 20; do
    avail="$(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo)"
    free_gib="$(df --output=avail -BG "$root" | tail -1 | tr -dc 0-9)"
    if [ "$avail" -lt "$min_mem_mib" ] || [ "$free_gib" -lt "$min_disk_gib" ]; then
      echo "WATCHDOG STOP: MemAvailable=${avail}MiB free=${free_gib}GiB" | tee "$root/WATCHDOG-STOP"
      pkill -TERM -P "$1" 2>/dev/null || true
      kill -TERM "$1" 2>/dev/null || true
      return
    fi
  done
}

env_cmd=(env -i
  PATH=/usr/bin:/bin HOME="$root/home" LANG=C LC_ALL=C TZ=UTC
  MOZBUILD_STATE_PATH="$root/state" MOZCONFIG="$root/mozconfig" DALINIRA_WASI_ROOT="$wasi_root"
  MOZ_BUILD_DATE=20261103000000 SOURCE_DATE_EPOCH=1793731867
  MACH_NO_TELEMETRY=1 PIP_NO_INDEX=1 PIP_DISABLE_PIP_VERSION_CHECK=1
  CARGO_HOME="$root/cargo" RUSTUP_HOME="$HOME/.rustup" RUSTUP_TOOLCHAIN=stable
  CARGO_NET_OFFLINE=true)

cd "$src"
started="$(date -u +%FT%TZ)"
set +e
nice -n 10 ionice -c3 "${env_cmd[@]}" ./mach --no-interactive build -j"$jobs" > "$root/build.log" 2>&1 &
pid=$!
watchdog "$pid" &
wd=$!
wait "$pid"; status=$?
kill "$wd" 2>/dev/null; wait "$wd" 2>/dev/null

if [ "$status" -eq 0 ]; then
  echo "Build successful, generating package..." >> "$root/build.log"
  nice -n 10 ionice -c3 "${env_cmd[@]}" ./mach --no-interactive package >> "$root/build.log" 2>&1 || true
  if [ -d "$root/obj/dist/firefox" ]; then
    cp -a "$root/obj/dist/firefox" "$root/runtime"
    if [ -f "$root/obj/dist/bin/plugin-container" ] && [ ! -f "$root/runtime/plugin-container" ]; then
      cp -p "$root/obj/dist/bin/plugin-container" "$root/runtime/"
    fi
    if [ -f "$root/obj/dist/bin/modules/AppConstants.sys.mjs" ] && [ ! -f "$root/runtime/modules/AppConstants.sys.mjs" ]; then
      mkdir -p "$root/runtime/modules"
      cp -p "$root/obj/dist/bin/modules/AppConstants.sys.mjs" "$root/runtime/modules/"
    fi
  elif [ -d "$root/obj/dist/bin" ]; then
    cp -a "$root/obj/dist/bin" "$root/runtime"
  fi
fi
set -e
finished="$(date -u +%FT%TZ)"
printf '{"label":"%s","started":"%s","finished":"%s","status":%d,"jobs":%d}\n' \
  "$label" "$started" "$finished" "$status" "$jobs" > "$root/build-result.json"
[ ! -e "$root/WATCHDOG-STOP" ] || { echo "stopped by watchdog" >&2; exit 5; }
exit "$status"

