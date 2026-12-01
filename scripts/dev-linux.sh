#!/usr/bin/env bash
set -e

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# The standard application build uses Mozilla Gecko only.
BUILD_DIR="$ROOT_DIR/build"

# Isolated development profile, kept outside the disposable build trees. The
# profile that used to live in build-dalinira/dev-profile is copied once (and
# left where it was).
DEV_CONFIG_DIR="${XDG_CONFIG_HOME:-$HOME/.config}/dalinira-dev-profile"
LEGACY_DEV_CONFIG_DIR="$ROOT_DIR/build-dalinira/dev-profile/config"

if [ "${DALINIRA_DEV_DRY_RUN:-}" = 1 ]; then  # checks only: what would start, nothing built or run
  display_policy="on Wayland sessions: native Wayland software preview with X11 fallback"
  case "${DALINIRA_NATIVE_WAYLAND:-1}" in
    0) display_policy="X11 transport (XWayland on a Wayland session)" ;;
  esac
  echo "[DRY-RUN] build: $BUILD_DIR; run: $BUILD_DIR/dalinira-browser $*; engine: gecko; profile: $DEV_CONFIG_DIR; display policy: $display_policy"
  exit 0
fi

"$ROOT_DIR/scripts/build-dalinira.sh" --build-dir "$BUILD_DIR"

if [ ! -e "$DEV_CONFIG_DIR" ] && [ -d "$LEGACY_DEV_CONFIG_DIR" ]; then
  mkdir -p "$(dirname "$DEV_CONFIG_DIR")"
  cp -a "$LEGACY_DEV_CONFIG_DIR" "$DEV_CONFIG_DIR"
  chmod 700 "$DEV_CONFIG_DIR"
fi
mkdir -p -m 700 "$DEV_CONFIG_DIR"
if [ -d "$HOME/.config/DaliNira" ] && [ ! -d "$DEV_CONFIG_DIR/DaliNira" ]; then
  cp -r "$HOME/.config/DaliNira" "$DEV_CONFIG_DIR/" 2>/dev/null || true
fi
export XDG_CONFIG_HOME="$DEV_CONFIG_DIR"

echo "[START] Tarayıcı başlatılıyor: $BUILD_DIR/dalinira-browser"
cd "$BUILD_DIR"
exec "$BUILD_DIR/dalinira-browser" "$@"
