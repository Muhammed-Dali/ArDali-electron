#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 2 ]; then
  echo "Usage: $0 PACKAGE.rpm VERIFIED_TOR_RUNTIME_DIRECTORY" >&2
  exit 2
fi

rpm_path="$(realpath -e -- "$1")"
original_tor="$(realpath -e -- "$2")"
repo="$(cd "$(dirname "$0")/../.." && pwd)"
payload="$(mktemp -d)"
trap 'rm -rf -- "$payload"' EXIT

rpm2cpio "$rpm_path" | (
  cd "$payload"
  cpio --quiet --extract --make-directories --no-absolute-filenames \
    './usr/lib/dalinira-browser/tor/*' './usr/lib/dalinira-browser/gecko/*'
)

runtime_dir="$payload/usr/lib/dalinira-browser"
cmp -- "$original_tor/tor-manifest.json" "$runtime_dir/tor/tor-manifest.json"
python3 -I "$repo/tools/package_tor_runtime.py" verify "$runtime_dir/tor"
python3 -I "$repo/tools/check_gecko_release.py" "$runtime_dir/gecko"
