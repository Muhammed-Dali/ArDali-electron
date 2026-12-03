#!/usr/bin/env bash
# Every place that states DaliNira's version must agree: CMake (binary,
# --version, .deb/.rpm), package.json (release tag check), the Arch/AUR
# PKGBUILDs and all committed .SRCINFO files. Runs in CI on every push.
set -euo pipefail
cd "$(dirname "$0")/.."

cmake_version="$(sed -n 's/^project(DaliNiraBrowser VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)"
[ -n "$cmake_version" ] || { echo "cannot read the CMake project version" >&2; exit 1; }
status=0
check() {
  if [ "$2" != "$cmake_version" ]; then
    echo "version mismatch: $1 has '$2', CMakeLists.txt has '$cmake_version'" >&2
    status=1
  fi
}
check package.json "$(sed -n 's/^  "version": "\([^"]*\)".*/\1/p' package.json)"
shopt -s nullglob
aur_recipes=(packaging/aur/*/PKGBUILD)
aur_metadata=(packaging/aur/*/.SRCINFO)
shopt -u nullglob
if [[ "${aur_recipes[*]}" != packaging/aur/dalinira-bin/PKGBUILD ||
      "${aur_metadata[*]}" != packaging/aur/dalinira-bin/.SRCINFO ]]; then
  echo 'Only the dalinira-bin recipe and .SRCINFO belong under packaging/aur' >&2
  status=1
fi
for srcinfo in packaging/archlinux/.SRCINFO packaging/pacman/.SRCINFO packaging/aur/dalinira-bin/.SRCINFO; do
  pkgbuild="${srcinfo%/*}/PKGBUILD"
  check "$pkgbuild" "$(sed -n 's/^pkgver=//p' "$pkgbuild")"
  check "$srcinfo" "$(sed -n 's/^[[:space:]]*pkgver = //p' "$srcinfo")"
  # The metadata must describe the PKGBUILD next to it.
  case "$srcinfo" in
    packaging/archlinux/*) pkgname=dalinira-browser ;;
    packaging/pacman/*) pkgname=dalinira ;;
    packaging/aur/*) pkgname=dalinira-bin ;;
  esac
  if [[ "$(sed -n 's/^pkgname=//p' "$pkgbuild")" != "$pkgname" ||
        "$(sed -n 's/^pkgbase = //p' "$srcinfo")" != "$pkgname" ||
        "$(sed -n 's/^pkgname = //p' "$srcinfo")" != "$pkgname" ]]; then
    echo "$pkgbuild and $srcinfo must declare $pkgname" >&2
    status=1
  fi
  if [[ "$(sed -n 's/^pkgrel=//p' "$pkgbuild")" != "$(sed -n 's/^[[:space:]]*pkgrel = //p' "$srcinfo")" ]]; then
    echo "$srcinfo: pkgrel differs from its PKGBUILD" >&2
    status=1
  fi
  for field in depends optdepends makedepends provides conflicts replaces options source sha256sums; do
    from_pkgbuild="$(cd "$(dirname "$srcinfo")" && bash -c 'source ./PKGBUILD; printf "%s\n" "${'"$field"'[@]}"' | sort)"
    from_srcinfo="$(sed -n "s/^[[:space:]]*${field} = //p" "$srcinfo" | sort)"
    if [ "$from_pkgbuild" != "$from_srcinfo" ]; then
      echo "$srcinfo: '$field' differs from its PKGBUILD (regenerate with makepkg --printsrcinfo)" >&2
      status=1
    fi
  done
done
# Gecko is the only engine: the Arch source recipe must not build, depend on
# or bundle QtWebEngine (Chromium) or WebKitGTK.
retired_engine_lines="$(cd packaging/archlinux && bash -c 'source ./PKGBUILD; printf "%s\n" "${depends[@]}" "${makedepends[@]}" "${optdepends[@]}" "${source[@]}"' | grep -Ei 'webengine|webkit|javascriptcore|libsoup' || true)"
if [ -n "$retired_engine_lines" ]; then
  echo "packaging/archlinux/PKGBUILD: retired engine dependency or source:" >&2
  echo "$retired_engine_lines" >&2
  status=1
fi

# Packaged file names stay ASCII: makepkg's bsdtar cannot translate others
# (e.g. a zero-width space) under every locale, and they are invisible.
non_ascii="$(find browser/resources browser/assets i18n -print0 | LC_ALL=C grep -zP '[^\x20-\x7e]' | tr '\0' '\n' || true)"
if [ -n "$non_ascii" ]; then
  echo "non-ASCII file names in packaged directories:" >&2
  echo "$non_ascii" >&2
  status=1
fi

# Stage 1 pre-push contact audit. Keep real project contact data out of tests
# and keep sample identities out of release metadata.
project_contact='dali.nira.12.1453kerinyoli'"@gmail.com"
sample_email='user'"@example.com"

for retired_contact in \
  'muhammeddali1453'"@gmail.com" \
  'muhammet'"@gmail.com" \
  'support'"@dalinira.app"; do
  retired_matches="$(git grep -n -F -e "$retired_contact" -- . || true)"
  if [ -n "$retired_matches" ]; then
    echo "retired email address remains in release files: $retired_contact" >&2
    echo "$retired_matches" >&2
    status=1
  fi
done

expected_contact_files=(
  .github/workflows/aur-publish.yml
  packaging/archlinux/PKGBUILD
  packaging/aur/dalinira-bin/PKGBUILD
  packaging/linux/cpack.cmake
  packaging/pacman/PKGBUILD
)
for contact_file in "${expected_contact_files[@]}"; do
  if ! grep -Fq "$project_contact" "$contact_file"; then
    echo "$contact_file: missing the DaliNira project contact email" >&2
    status=1
  fi
done

while IFS= read -r contact_file; do
  [ -z "$contact_file" ] && continue
  case "$contact_file" in
    .github/workflows/aur-publish.yml|packaging/archlinux/PKGBUILD|packaging/aur/dalinira-bin/PKGBUILD|packaging/linux/cpack.cmake|packaging/pacman/PKGBUILD) ;;
    # Settings > About > Feedback > Send Email: the one in-app destination.
    browser/native/settings/feedback_links.cpp) ;;
    *)
      echo "$contact_file: real project email is outside approved contact metadata" >&2
      status=1
      ;;
  esac
done < <(git grep -l -F -e "$project_contact" -- . || true)

while IFS= read -r sample_file; do
  [ -z "$sample_file" ] && continue
  case "$sample_file" in
    SECURITY.md|browser/native/tests/*) ;;
    *)
      echo "$sample_file: sample email is outside tests or documentation examples" >&2
      status=1
      ;;
  esac
done < <(git grep -l -F -e "$sample_email" -- . || true)

# Shell scripts are run directly (README, CI, PKGBUILD check() through the GUI
# gate), and release tarballs carry the modes git records, not the working
# tree's. A repository with core.fileMode=false commits new files as 100644.
non_executable="$(git ls-files -s -- 'scripts/*.sh' 'packaging/*.sh' | awk '$1 != "100755" { print $4 }')"
if [ -n "$non_executable" ]; then
  echo "shell scripts not recorded as executable (git update-index --chmod=+x):" >&2
  echo "$non_executable" >&2
  status=1
fi

[ "$status" -eq 0 ] && echo "release metadata and contact email audit consistent: ${cmake_version}"
exit "$status"
