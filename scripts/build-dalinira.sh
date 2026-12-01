#!/usr/bin/env bash
# Build the Gecko-only application in build/.
# Usage: build-dalinira.sh [--yes] [--build-dir DIR]
# A configured build keeps its Gecko runtime and other cached options.
# Set DALINIRA_GECKO_DEVELOPMENT_RUNTIME for a fresh development checkout.
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
JOBS="${DALINIRA_BUILD_JOBS:-2}"
while [ $# -gt 0 ]; do
  case "$1" in
    --yes|-y) ;; # Retained for existing build callers.
    --build-dir)
      [ $# -ge 2 ] || { echo "--build-dir needs a directory" >&2; exit 2; }
      case "$2" in /*) BUILD_DIR="$2" ;; *) BUILD_DIR="${ROOT_DIR}/$2" ;; esac
      shift ;;
    -h|--help) sed -n '2,5s/^# //p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
  shift
done
case "$JOBS" in 1|2|3) ;; *) echo "DALINIRA_BUILD_JOBS must be 1, 2, or 3" >&2; exit 2 ;; esac
# The native Wayland transport is built by default so DALINIRA_NATIVE_WAYLAND=1
# (or =force) can opt in at run time without a rebuild; the X11 transport is
# the default. DALINIRA_NATIVE_WAYLAND=0 builds X11 only.
case "${DALINIRA_NATIVE_WAYLAND:-1}" in
  0) native_wayland_preview=OFF ;;
  1|force) native_wayland_preview=ON ;;
  *) echo "DALINIRA_NATIVE_WAYLAND must be 0 or 1" >&2; exit 2 ;;
esac
configure_args=("-DDALINIRA_NATIVE_WAYLAND_PREVIEW=$native_wayland_preview")
if [ -n "${DALINIRA_GECKO_DEVELOPMENT_RUNTIME:-}" ]; then
  configure_args+=("-DDALINIRA_GECKO_DEVELOPMENT_RUNTIME=${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}")
fi
cmake -S "$ROOT_DIR" -B "$BUILD_DIR" -G Ninja -DCMAKE_BUILD_TYPE=Release "${configure_args[@]}"
cmake --build "$BUILD_DIR" --target dalinira-browser --parallel "$JOBS"
echo "[build] complete: $BUILD_DIR/dalinira-browser (Mozilla Gecko)"
