#!/usr/bin/env bash
# Build DaliNira's dedicated Gecko runtime (Firefox ESR, unmodified upstream
# source) from the pinned, signature-verified source archive.
#
#   tools/build_gecko_esr.sh [--release] LABEL WORKDIR
#
# LABEL identifies an individual build. Each build extracts the archive
# afresh, uses its own HOME, mozbuild state and object directory, and runs in a
# scrubbed environment (env -i). It never touches the network: bootstrap and
# toolchain downloads are disabled in packaging/gecko-esr/mozconfig, and an
# archive whose SHA-256 differs from the pin is refused.
# For --release, provision the same absolute WORKDIR on independent builders.
# The label appears in the result, while paths seen by the compiler are fixed.
#
# Resource bounds (this is a shared desktop): -j JOBS (default 4) at nice 19 /
# idle IO class, and a watchdog that stops the build when available memory or
# free disk falls below a floor. There are no automatic retries.
#
# Wrap this script in scripts/system-health-guard.py for journal monitoring:
#   python3 scripts/system-health-guard.py --state STATE --timeout SECONDS -- \
#       tools/build_gecko_esr.sh a WORKDIR
set -euo pipefail

release=false
if [[ "${1:-}" == --release ]]; then
  release=true
  shift
fi
if [[ "$#" -ne 2 ]]; then
  echo 'usage: build_gecko_esr.sh [--release] LABEL WORKDIR' >&2
  exit 2
fi
label="$1"
work="$(realpath -m "$2")"
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
recipe="$repo/packaging/gecko-esr"
jobs="${DALINIRA_GECKO_JOBS:-4}"
min_mem_mib="${DALINIRA_GECKO_MIN_AVAILABLE_MIB:-1536}"
min_disk_gib="${DALINIRA_GECKO_MIN_FREE_GIB:-25}"
# wasi-toolchain/ and wasi-bin/ for the recipe's RLBox wasm sandboxing
# (packaging/gecko-esr/mozconfig).
wasi_root="$(realpath -m "${DALINIRA_WASI_ROOT:-$work}")"
rustup_root="$HOME/.rustup"
rust_toolchain=stable
root="$work/build-$label"
if [[ "$release" == true ]]; then
  # Include WASI and rustup in the common root so their paths also match.
  root="$work/build"
  if [[ "$2" != "$work" || "$wasi_root" != "$work" ||
        "$(realpath -m "$work/rustup")" != "$work/rustup" ]]; then
    echo 'release builds require a canonical absolute WORKDIR with local WASI and rustup trees' >&2
    exit 2
  fi
  rustup_root="$work/rustup"
  rust_toolchain="$rustup_root/toolchains/stable-x86_64-unknown-linux-gnu"
  if [[ ! -d "$wasi_root/wasi-toolchain/usr/share/wasi-sysroot" ||
        ! -x "$wasi_root/wasi-bin/wasm-cc" || ! -x "$wasi_root/wasi-bin/wasm-cxx" ||
        ! -x "$rust_toolchain/bin/rustc" ]]; then
    echo 'install the pinned WASI and Rust toolchains under WORKDIR before a release build' >&2
    exit 3
  fi
fi

[[ "$label" =~ ^[a-z0-9]+$ ]] || { echo "invalid label" >&2; exit 2; }
archive="$work/upstream/firefox-153.7.0esr.source.tar.xz"
expected="$(tr -d ' \n' < "$recipe/source.sha256")"
actual="$(sha256sum "$archive" | cut -d' ' -f1)"
[ "$actual" = "$expected" ] || { echo "source archive hash differs from the pin" >&2; exit 3; }

mkdir -- "$root" || { echo "$root must be a new build directory" >&2; exit 4; }
mkdir -p "$root/home" "$root/state"
tar -C "$root" -xf "$archive"
src="$root/firefox-153.7.0"
cp "$recipe/mozconfig" "$root/mozconfig.recipe"
printf '. %q\nmk_add_options MOZ_OBJDIR=%q\n' "$root/mozconfig.recipe" "$root/obj" > "$root/mozconfig"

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
  CARGO_HOME="$root/cargo" RUSTUP_HOME="$rustup_root" RUSTUP_TOOLCHAIN="$rust_toolchain"
  CARGO_NET_OFFLINE=true)

cd "$src"
started="$(date -u +%FT%TZ)"
set +e
nice -n 19 ionice -c3 "${env_cmd[@]}" ./mach --no-interactive build -j"$jobs" > "$root/build.log" 2>&1 &
pid=$!
watchdog "$pid" &
wd=$!
wait "$pid"; status=$?
kill "$wd" 2>/dev/null; wait "$wd" 2>/dev/null
set -e

if [ "$status" -eq 0 ]; then
  echo "Build successful, generating package..." >> "$root/build.log"
  package_status=0
  nice -n 19 ionice -c3 "${env_cmd[@]}" ./mach --no-interactive package >> "$root/build.log" 2>&1 || package_status=$?
  if [[ "$release" == true && "$package_status" -ne 0 ]]; then
    status=$package_status
  elif [ -d "$root/obj/dist/firefox" ]; then
    cp -a "$root/obj/dist/firefox" "$root/runtime"
    if [ -f "$root/obj/dist/bin/plugin-container" ] && [ ! -f "$root/runtime/plugin-container" ]; then
      cp -p "$root/obj/dist/bin/plugin-container" "$root/runtime/"
    fi
    if [ -f "$root/obj/dist/bin/modules/AppConstants.sys.mjs" ] && [ ! -f "$root/runtime/modules/AppConstants.sys.mjs" ]; then
      mkdir -p "$root/runtime/modules"
      cp -p "$root/obj/dist/bin/modules/AppConstants.sys.mjs" "$root/runtime/modules/"
    fi
  elif [[ "$release" == true ]]; then
    echo 'release package did not produce a runtime directory' >> "$root/build.log"
    status=6
  elif [ -d "$root/obj/dist/bin" ]; then
    cp -a "$root/obj/dist/bin" "$root/runtime"
  fi
  if [[ "$release" == true && "$status" -eq 0 ]] &&
     [[ ! -x "$root/runtime/firefox" || ! -x "$root/runtime/plugin-container" ||
        ! -f "$root/runtime/libxul.so" || ! -f "$root/runtime/modules/AppConstants.sys.mjs" ]]; then
    echo 'release package is missing required runtime files' >> "$root/build.log"
    status=6
  fi
fi
finished="$(date -u +%FT%TZ)"
printf '{"label":"%s","started":"%s","finished":"%s","status":%d,"jobs":%d,"release":%s}\n' \
  "$label" "$started" "$finished" "$status" "$jobs" "$release" > "$root/build-result.json"
[ ! -e "$root/WATCHDOG-STOP" ] || { echo "stopped by watchdog" >&2; exit 5; }
exit "$status"

