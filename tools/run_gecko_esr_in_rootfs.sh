#!/usr/bin/env bash
# Run DaliNira's --release Gecko ESR 153.7.0esr build inside a SHA-256-verified
# Debian 12 (glibc 2.36) rootfs using bubblewrap (--unshare-net), at an
# identical canonical path on both Build A (local PC) and Build B (GitHub Actions).
#
# Usage:
#   DALINIRA_GECKO_BUILDER_ID=... DALINIRA_GECKO_ENVIRONMENT_ID=... \
#   tools/run_gecko_esr_in_rootfs.sh \
#     --label <a|b> \
#     --rootfs-archive <path/to/gecko-esr-builder-debian12-x86_64.tar.zst> \
#     --rootfs-sha256 <64-hex> \
#     --source-archive <path/to/firefox-153.7.0esr.source.tar.xz> \
#     --workdir <new-host-staging-dir> \
#     --out-dir <new-host-output-dir> \
#     [--preflight-only]
#
# On the local PC (Build A), wrap this script under scripts/system-health-guard.py
# using an operator-reviewed, approved recovery successor state.
set -euo pipefail

CANONICAL_WORKDIR="/var/tmp/dalinira-gecko-release"
CANONICAL_REPO="/src/DaliNira"
SOURCE_REVISION="a9effd9e521653405f0ffd311e8edf90bde92237"

label=""
rootfs_archive=""
rootfs_sha256=""
source_archive=""
host_workdir=""
out_dir=""
preflight_only=false

while [[ "$#" -gt 0 ]]; do
  case "$1" in
    --label) label="${2:-}"; shift 2 ;;
    --rootfs-archive) rootfs_archive="${2:-}"; shift 2 ;;
    --rootfs-sha256) rootfs_sha256="${2:-}"; shift 2 ;;
    --source-archive) source_archive="${2:-}"; shift 2 ;;
    --workdir) host_workdir="${2:-}"; shift 2 ;;
    --out-dir) out_dir="${2:-}"; shift 2 ;;
    --preflight-only) preflight_only=true; shift ;;
    -h|--help)
      sed -n '2,20p' "$0"
      exit 0
      ;;
    *) echo "unknown option: $1" >&2; exit 2 ;;
  esac
done

die() { echo "STOP: $*" >&2; exit 2; }

[[ "$label" =~ ^[a-z0-9]+$ ]] || die "--label must match ^[a-z0-9]+$"
[[ "$rootfs_sha256" =~ ^[0-9a-f]{64}$ ]] || die "--rootfs-sha256 must be 64 lowercase hex digits"
[[ -f "$rootfs_archive" ]] || die "missing --rootfs-archive: $rootfs_archive"
[[ -f "$source_archive" ]] || die "missing --source-archive: $source_archive"
[[ -n "$host_workdir" && -n "$out_dir" ]] || die "--workdir and --out-dir are required"
[[ -n "${DALINIRA_GECKO_BUILDER_ID:-}" && -n "${DALINIRA_GECKO_ENVIRONMENT_ID:-}" ]] || \
  die "set real DALINIRA_GECKO_BUILDER_ID and DALINIRA_GECKO_ENVIRONMENT_ID"

for cmd in bwrap zstd tar sha256sum python3 realpath df awk; do
  command -v "$cmd" >/dev/null 2>&1 || die "required host tool missing: $cmd"
done

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
recipe="$repo/packaging/gecko-esr"
expected_source_sha="$(tr -d ' \n' < "$recipe/source.sha256")"
[[ "$expected_source_sha" =~ ^[0-9a-f]{64}$ ]] || die "invalid packaging/gecko-esr/source.sha256"

host_workdir="$(realpath -m "$host_workdir")"
out_dir="$(realpath -m "$out_dir")"
[[ ! -e "$host_workdir" ]] || die "--workdir must be a new directory: $host_workdir"
[[ ! -e "$out_dir" ]] || die "--out-dir must be a new directory: $out_dir"

min_mem_mib="${DALINIRA_GECKO_MIN_AVAILABLE_MIB:-1536}"
min_disk_gib="${DALINIRA_GECKO_MIN_FREE_GIB:-25}"
jobs="${DALINIRA_GECKO_JOBS:-4}"

avail_mib="$(awk '/MemAvailable/ {print int($2/1024)}' /proc/meminfo)"
parent_dir="$(dirname "$host_workdir")"
mkdir -p "$parent_dir"
free_gib="$(df --output=avail -BG "$parent_dir" | tail -1 | tr -dc 0-9)"
[[ "$avail_mib" -ge "$min_mem_mib" ]] || die "insufficient MemAvailable: ${avail_mib}MiB < ${min_mem_mib}MiB"
[[ "$free_gib" -ge "$min_disk_gib" ]] || die "insufficient free disk under $parent_dir: ${free_gib}GiB < ${min_disk_gib}GiB"

echo "Verifying rootfs archive SHA-256..."
actual_rootfs_sha="$(sha256sum "$rootfs_archive" | cut -d' ' -f1)"
[[ "$actual_rootfs_sha" == "$rootfs_sha256" ]] || \
  die "rootfs SHA-256 mismatch: expected $rootfs_sha256 got $actual_rootfs_sha"

echo "Verifying Mozilla ESR 153.7.0esr source archive SHA-256..."
actual_source_sha="$(sha256sum "$source_archive" | cut -d' ' -f1)"
[[ "$actual_source_sha" == "$expected_source_sha" ]] || \
  die "source archive SHA-256 mismatch: expected $expected_source_sha got $actual_source_sha"

mkdir -m 0700 -p "$host_workdir/rootfs" "$host_workdir/gecko-work/upstream" "$host_workdir/gecko-work/home" "$out_dir"

echo "Extracting verified Debian 12 builder rootfs..."
tar --zstd --no-same-owner --delay-directory-restore -C "$host_workdir/rootfs" -xf "$rootfs_archive"

[[ -d "$host_workdir/rootfs/opt/dalinira-toolchains/wasi-toolchain/usr/share/wasi-sysroot" ]] || \
  die "rootfs is missing /opt/dalinira-toolchains/wasi-toolchain/usr/share/wasi-sysroot"
[[ -x "$host_workdir/rootfs/opt/dalinira-toolchains/wasi-bin/wasm-cc" ]] || \
  die "rootfs is missing /opt/dalinira-toolchains/wasi-bin/wasm-cc"
[[ -x "$host_workdir/rootfs/opt/dalinira-toolchains/rustup/toolchains/stable-x86_64-unknown-linux-gnu/bin/rustc" ]] || \
  die "rootfs is missing pinned Rust toolchain"

echo "Staging canonical WORKDIR inputs..."
cp -p "$source_archive" "$host_workdir/gecko-work/upstream/firefox-153.7.0esr.source.tar.xz"
cp -a "$host_workdir/rootfs/opt/dalinira-toolchains/wasi-toolchain" "$host_workdir/gecko-work/wasi-toolchain"
cp -a "$host_workdir/rootfs/opt/dalinira-toolchains/wasi-bin" "$host_workdir/gecko-work/wasi-bin"
cp -a "$host_workdir/rootfs/opt/dalinira-toolchains/rustup" "$host_workdir/gecko-work/rustup"

# Record the real host worker identity & kernel outside the container namespace
# so independent worker provenance (host kernel, OS, CI metadata) is preserved
# separately from the shared toolchain-record.json.
worker_env_file="$out_dir/worker-${label}-environment.json"
DALINIRA_GECKO_ISOLATION_RUNTIME="bwrap-unshare-net" \
DALINIRA_GECKO_ROOTFS_SHA256="$rootfs_sha256" \
  python3 -I "$repo/tools/attest_gecko_build.py" worker-env "$label" "$worker_env_file"
worker_env_sha="$(sha256sum "$worker_env_file" | cut -d' ' -f1)"
recipe_sha="$(sha256sum "$recipe/mozconfig" | cut -d' ' -f1)"

bwrap_args=(
  --ro-bind "$host_workdir/rootfs" /
  --proc /proc
  --dev /dev
  --tmpfs /dev/shm
  --tmpfs /tmp
  --ro-bind "$repo" "$CANONICAL_REPO"
  --bind "$host_workdir/gecko-work" "$CANONICAL_WORKDIR"
  --unshare-net
  --unshare-ipc
  --unshare-uts
  --hostname dalinira-gecko-builder
  --unshare-user
  --uid 1000
  --gid 1000
  --clearenv
  --setenv PATH /usr/bin:/bin
  --setenv HOME "$CANONICAL_WORKDIR/home"
  --setenv LANG C
  --setenv LC_ALL C
  --setenv TZ UTC
  --setenv DALINIRA_WASI_ROOT "$CANONICAL_WORKDIR"
  --setenv RUSTUP_HOME "$CANONICAL_WORKDIR/rustup"
  --setenv RUSTUP_TOOLCHAIN "$CANONICAL_WORKDIR/rustup/toolchains/stable-x86_64-unknown-linux-gnu"
  --setenv DALINIRA_GECKO_ROOTFS_SHA256 "$rootfs_sha256"
  --setenv DALINIRA_GECKO_JOBS "$jobs"
  --setenv DALINIRA_GECKO_MIN_AVAILABLE_MIB "$min_mem_mib"
  --setenv DALINIRA_GECKO_MIN_FREE_GIB "$min_disk_gib"
  --setenv DALINIRA_GECKO_BUILDER_ID "$DALINIRA_GECKO_BUILDER_ID"
  --setenv DALINIRA_GECKO_ENVIRONMENT_ID "$DALINIRA_GECKO_ENVIRONMENT_ID"
  --setenv DALINIRA_GECKO_WORKER_ENV_SHA256 "$worker_env_sha"
)

echo "Recording shared toolchain attestation inside isolated rootfs..."
bwrap "${bwrap_args[@]}" \
  python3 -I "$CANONICAL_REPO/tools/attest_gecko_build.py" toolchain \
  "$CANONICAL_WORKDIR/toolchain-record.json"

cp -p "$host_workdir/gecko-work/toolchain-record.json" "$out_dir/toolchain-record.json"
toolchain_sha="$(sha256sum "$out_dir/toolchain-record.json" | cut -d' ' -f1)"
echo "Toolchain record SHA-256: $toolchain_sha"

if [[ "$preflight_only" == true ]]; then
  echo "Running offline bwrap preflight checks (no Gecko build started)..."
  bwrap "${bwrap_args[@]}" bash -euo pipefail -c '
    clang --version | head -n 2
    ld.lld --version | head -n 1
    rustc --version
    cbindgen --version
    nasm --version | head -n 1
    node --version
    python3 --version
    command -v ionice nice pkill perl make ninja pkg-config >/dev/null
    "$DALINIRA_WASI_ROOT/wasi-bin/wasm-cc" --version | head -n 1
    test -d "$DALINIRA_WASI_ROOT/wasi-toolchain/usr/share/wasi-sysroot"
    test -f /var/tmp/dalinira-gecko-release/upstream/firefox-153.7.0esr.source.tar.xz
    printf "#include <vector>\nint main() { return 0; }\n" | clang++ -x c++ - -fsyntax-only
    pkg-config --exists gtk+-3.0 gtk+-wayland-3.0 xkbcommon x11 xcb xcb-shm x11-xcb xext xfixes xrandr xcomposite xcursor xdamage xi ice sm dbus-1 alsa libpulse pango fontconfig freetype2
    python3 -c "import multiprocessing; q = multiprocessing.Queue(); q.put(42); assert q.get() == 42"
    echo "PREFLIGHT PASS inside bwrap (--unshare-net)"
  '
  exit 0
fi

echo "Starting offline --release Gecko ESR build ($label) inside bwrap..."
bwrap "${bwrap_args[@]}" \
  "$CANONICAL_REPO/tools/build_gecko_esr.sh" --release "$label" "$CANONICAL_WORKDIR"

echo "Emitting build attestation..."
bwrap "${bwrap_args[@]}" \
  python3 -I "$CANONICAL_REPO/tools/attest_gecko_build.py" build \
    "$CANONICAL_WORKDIR/build/runtime" \
    "$CANONICAL_WORKDIR/build" \
    "$label" \
    "$recipe_sha" \
    "$toolchain_sha" \
    "$SOURCE_REVISION" \
    "$expected_source_sha" \
    "$CANONICAL_WORKDIR/build-${label}-attestation.json"

cp -p "$host_workdir/gecko-work/build-${label}-attestation.json" "$out_dir/build-${label}-attestation.json"
cp -p "$host_workdir/gecko-work/build/build-result.json" "$out_dir/build-result.json"
cp -p "$host_workdir/gecko-work/build/build.log" "$out_dir/build.log"
cp -a "$host_workdir/gecko-work/build/runtime" "$out_dir/runtime"

echo "Packing deterministic Gecko runtime archive..."
tar --sort=name --mtime=@1793731867 --owner=0 --group=0 --numeric-owner \
  -C "$out_dir/runtime" -cf - . \
  | zstd -T1 -19 -o "$out_dir/dalinira-gecko-runtime-153.7.0esr-x86_64.tar.zst"
(cd "$out_dir" && sha256sum dalinira-gecko-runtime-153.7.0esr-x86_64.tar.zst > SHA256SUMS)

echo "Done: outputs written to $out_dir"
