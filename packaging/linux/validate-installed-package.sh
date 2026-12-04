#!/usr/bin/env bash
# Verify a staged or installed Gecko-only package without a GUI/engine session.
# Usage: validate-installed-package.sh --version VERSION [--root STAGE] [--no-start]
# Runtime checks use --version and --check-gecko-runtime only. Real runtime
# tests belong to scripts/safe-gui-test.sh and its health/sandbox guards.
set -euo pipefail
root=""
expected_version=""
production=0
require_native_wayland=0
while [ $# -gt 0 ]; do
  case "$1" in
    --root) [ $# -ge 2 ] || exit 2; root="${2%/}"; shift 2 ;;
    --version) [ $# -ge 2 ] || exit 2; expected_version="$2"; shift 2 ;;
    --no-start) shift ;;
    --production) production=1; shift ;;
    --require-native-wayland) require_native_wayland=1; shift ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done
[ -n "$expected_version" ] || { echo "--version is required" >&2; exit 2; }
fail() { echo "FAIL: $*" >&2; exit 1; }
pass() { echo "PASS: $*"; }
launcher="${root}/usr/bin/dalinira-browser"
appdir="${root}/usr/lib/dalinira-browser"
for file in "$launcher" "$appdir/dalinira-browser" "$appdir/dalinira-pac-sandbox" \
    "$appdir/browser_policy.json" "$appdir/gecko-host/application.ini" \
    "$appdir/gecko-host/omni.ja" "$appdir/gecko-host/distribution/policies.json" \
    "$appdir/gecko/firefox" "$appdir/gecko/libxul.so" "$appdir/gecko/plugin-container" \
    "${root}/usr/share/applications/dalinira.desktop" \
    "${root}/usr/share/icons/hicolor/256x256/apps/dalinira.png" \
    "${root}/usr/share/icons/hicolor/48x48/apps/dalinira.png"; do
  [ -s "$file" ] || fail "missing or empty: $file"
done
[ -x "$launcher" ] && [ -x "$appdir/gecko/firefox" ] || fail "non-executable launcher/runtime"
for retired in "$appdir/dalinira-webengine-process" "$appdir/webkit" "$appdir/webkit-extensions"; do
  [ ! -e "$retired" ] || fail "retired engine artifact: $retired"
done
desktop="${root}/usr/share/applications/dalinira.desktop"
grep -qx 'Exec=/usr/bin/dalinira-browser %U' "$desktop" || fail "desktop Exec"
grep -qx 'Icon=dalinira' "$desktop" || fail "desktop Icon"
grep -q '^MimeType=.*x-scheme-handler/https' "$desktop" || fail "desktop URL handlers"
if command -v desktop-file-validate >/dev/null; then
  desktop-file-validate "$desktop" || fail "desktop-file-validate"
fi
pass "layout, Gecko runtime, desktop entry and icons"
while IFS= read -r -d '' file; do
  [ "$(od -An -tx1 -N4 "$file" | tr -d ' \n')" = '7f454c46' ] || continue
  # Gecko loads its own libraries (and its media plugins, such as
  # gmp-clearkey/0.1/libclearkey.so, into processes that already hold them)
  # from the GRE directory: resolve GRE files with that directory first, so a
  # bundled library counts as present and is not mistaken for the system's.
  case "$file" in
    "$appdir/gecko/"*) libraries="$(LD_LIBRARY_PATH="$appdir/gecko" ldd "$file" 2>&1 || true)" ;;
    *) libraries="$(ldd "$file" 2>&1 || true)" ;;
  esac
  if grep -q 'not found' <<< "$libraries"; then
    fail "unresolved libraries: $file: $libraries"
  fi
  if grep -Eiq 'lib(Qt6WebEngine|webkit2gtk|javascriptcoregtk)' <<< "$libraries"; then
    fail "retired engine dependency: $file"
  fi
done < <(find "$appdir" -type f -print0)
pass "shared libraries resolve; no Chromium/WebKit dependency"
# Run the staged binary directly: its launcher uses its own directory and
# resolves the staged /usr/lib tree, without changing the installed product.
reported="$("$launcher" --version)"
[ "$reported" = "DaliNira Browser ${expected_version}" ] || fail "unexpected version: $reported"
pass "$reported"
"$launcher" --check-gecko-runtime || fail "dedicated Gecko runtime validation"
pass "Gecko runtime validated without launching an engine"
if [ "$production" = 1 ] || [ -e "$appdir/tor" ]; then
  "$appdir/dalinira-browser" --check-tor-runtime || fail "bundled Tor runtime integrity"
  pass "C Tor package verified"
fi
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
if [ "$production" = 1 ]; then
  python3 "$repo/tools/check_gecko_release.py" "$appdir/gecko" || fail "production runtime integrity"
  pass "production runtime integrity (independent release review still required)"
fi
python3 "$repo/tools/check_gecko_host_package.py" "$appdir/gecko-host/omni.ja"
pass "Gecko host contains no test hooks"
# Verify runtime display plugins and libraries for Wayland, XWayland and X11
# without forcing QT_QPA_PLATFORM or launching an engine/GUI session.
qt_platforms_dir=""
for candidate in \
    /usr/lib/x86_64-linux-gnu/qt6/plugins/platforms \
    /usr/lib64/qt6/plugins/platforms \
    /usr/lib/qt6/plugins/platforms; do
  if [ -d "$candidate" ]; then
    qt_platforms_dir="$candidate"
    break
  fi
done
[ -n "$qt_platforms_dir" ] || fail "Qt6 platforms plugin directory not found"
[ -f "$qt_platforms_dir/libqxcb.so" ] || fail "Qt6 XCB (X11/XWayland) platform plugin missing in $qt_platforms_dir"
if ldd "$qt_platforms_dir/libqxcb.so" 2>&1 | grep -q 'not found'; then
  fail "Qt6 XCB plugin has unresolved libraries: $(ldd "$qt_platforms_dir/libqxcb.so" 2>&1)"
fi
wayland_plugins="$(find "$qt_platforms_dir" -maxdepth 1 -type f -name 'libqwayland*.so' | sort)"
[ -n "$wayland_plugins" ] || fail "Qt6 Wayland platform plugin missing in $qt_platforms_dir"
while IFS= read -r plugin; do
  [ -z "$plugin" ] && continue
  if ldd "$plugin" 2>&1 | grep -q 'not found'; then
    fail "Qt6 Wayland plugin has unresolved libraries: $plugin"
  fi
done <<< "$wayland_plugins"
ldconfig_cache="$(PATH="$PATH:/sbin:/usr/sbin" ldconfig -p)"
for req_lib in libX11.so.6 libxcb.so.1 libxcb-cursor.so.0 libwayland-client.so.0 libwayland-egl.so.1 libgtk-3.so.0 libgdk-3.so.0 libEGL.so.1 libGL.so.1; do
  grep -Fq "$req_lib" <<< "$ldconfig_cache" || fail "missing runtime display library: $req_lib"
done
pass "Qt6 Wayland + XCB (X11/XWayland) plugins and GTK3/EGL/OpenGL libraries resolved"
if ldd "$appdir/dalinira-browser" 2>&1 | grep -q 'libQt6WaylandCompositor'; then
  pass "binary links Qt6WaylandCompositor (Native Wayland + XWayland + X11 transport)"
elif [ "$require_native_wayland" = 1 ]; then
  fail "binary does not link Qt6WaylandCompositor (Native Wayland + Tor required)"
else
  pass "binary uses X11/XWayland Gecko transport on this baseline (Qt6 Wayland + XCB plugins ready)"
fi
echo "UNTESTED: real Native Wayland compositor, XWayland, and native X11 display sessions require separate authorization and guards (Xvfb is not a Native Wayland verification)"
