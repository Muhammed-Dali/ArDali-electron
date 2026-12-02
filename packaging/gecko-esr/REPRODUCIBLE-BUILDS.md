# Gecko ESR 153.7.0esr — Reproducible Build Investigation and Attestations

Date: 2026-11-11.
Source: Mozilla Firefox ESR 153.7.0esr (unmodified upstream source archive).
Archive SHA-256: `7f8715ee7de2cf36a156216a9b1c7f26d1653010e65793bb2fce66e12edb6ea0`
Mercurial SourceStamp: `a9effd9e521653405f0ffd311e8edf90bde92237`

## Status: full bit-for-bit reproducibility is NOT proven

Two local builds (Build A and Build B) are **not** bit-identical: 38 of 43 runtime files match and 5 differ (see below). Both builds ran on the same host with the same toolchain, one after the other, so they are not independent builders. Until the differences are removed, `packaging/gecko-release.json` keeps `"productionEligible": false` and `tools/check_gecko_release.py` compares the runtime tree hashes recorded in the two attestation files with the manifest's runtime file list. It does not itself re-hash Build B's output.

## Next independent builds

Provision two independent Linux x86_64 workers with the same pinned toolchain
and dependencies. On each worker use the same canonical absolute work path.
Place the verified Mozilla archive under `WORKDIR/upstream/`, the pinned WASI
trees under `WORKDIR/wasi-toolchain/` and `WORKDIR/wasi-bin/`, and the pinned
Rust toolchain under
`WORKDIR/rustup/toolchains/stable-x86_64-unknown-linux-gnu/`. Use the same
reviewed DaliNira revision on both workers. Keep each worker's actual identity
and environment record with its output.

Run `tools/build_gecko_esr.sh --release a WORKDIR` on the first worker and
`tools/build_gecko_esr.sh --release b WORKDIR` on the second under the applicable
health guard. The labels identify the results and both builds use
`WORKDIR/build/` for compilation and packaging. A build refuses an existing
output directory. Preserve the runtime files, logs and build records from both
workers and compare them with `tools/attest_gecko_build.py compare`.
For each `tools/attest_gecko_build.py build` invocation, set
`DALINIRA_GECKO_BUILDER_ID` and `DALINIRA_GECKO_ENVIRONMENT_ID` from the actual
worker and provisioned environment records. The build labels alone carry no
evidence of independence.
The fixed paths address the differences found below. Reproducibility is
established by matching outputs from the independent builds.

## Build Architecture & Pinned Inputs

Two builds (Build A and Build B) were executed sequentially on the same host under `scripts/system-health-guard.py` using `tools/build_gecko_esr.sh`:
- Each build extracted the verified upstream source tarball afresh into a dedicated root directory (`scratch/gecko-esr-20261110/build-a` and `build-b`).
- Clean environment (`env -i PATH=/usr/bin:/bin HOME=$root/home LANG=C LC_ALL=C TZ=UTC`).
- Fixed build timestamp: `MOZ_BUILD_DATE=20261103000000`, `SOURCE_DATE_EPOCH=1793731867`.
- Source/object path remapping: `--enable-path-remapping=c,rust`.
- Toolchain: Clang 23.1.4, lld 23.1.4, Rust 1.99.0, Python 3.14.9, cbindgen 0.29.4, nasm 3.02.
- WASI Sysroot: Locally assembled from official `wasi-libc`, `wasi-compiler-rt`, `wasi-libc++`, and `wasi-libc++abi` packages with SHA-256 hashes recorded in toolchain attestation.
- Resource bounds: `-j4`, `nice -n 10`, `ionice -c3`, memory floor (min 1536 MiB available) and disk floor (min 25 GiB free) watchdog.
- No automatic retries, no parallel builds, no network access.

## Execution Timeline & System Health

1. **Build A**:
   - Started: `2026-11-10T21:26:52Z`
   - Finished: `2026-11-10T22:28:33Z` (Duration: 1h 01m 41s)
   - Status: Exit 0
   - Health Guard: `command passed; journal clean through final check` (0 errors)

2. **Build B**:
   - Started: `2026-11-10T22:30:23Z`
   - Finished: `2026-11-10T23:30:38Z` (Duration: 1h 00m 15s)
   - Status: Exit 0
   - Health Guard: `command passed; journal clean through final check` (0 errors, 2 firewall broadcast drops logged)

## Detailed File-by-File Comparison

Comparison performed via `tools/attest_gecko_build.py compare`:
- Total runtime files per build: 43
- Bit-for-bit identical files: **38 / 43 (88.4%)**
- Files with differences: **5 / 43 (11.6%)**

### 1. Bit-for-bit Identical Binaries and Assets (38 files)
- `firefox` (568,096 bytes) — **IDENTICAL**
- `firefox-bin` (568,096 bytes) — **IDENTICAL**
- `libfreeblpriv3.so` (1,060,128 bytes) — **IDENTICAL**
- `liblgpllibs.so` (152,704 bytes) — **IDENTICAL**
- `libmozgtk.so` (4,240 bytes) — **IDENTICAL**
- `libmozinference.so` (1,766,920 bytes) — **IDENTICAL**
- `libmozsandbox.so` (222,944 bytes) — **IDENTICAL**
- `libmozsqlite3.so` (1,544,640 bytes) — **IDENTICAL**
- `libmozwayland.so` (12,168 bytes) — **IDENTICAL**
- `libnspr4.so` (220,176 bytes) — **IDENTICAL**
- `libnss3.so` (712,688 bytes) — **IDENTICAL**
- `libnssutil3.so` (179,672 bytes) — **IDENTICAL**
- `libplc4.so` (16,696 bytes) — **IDENTICAL**
- `libplds4.so` (12,200 bytes) — **IDENTICAL**
- `libsmime3.so` (165,968 bytes) — **IDENTICAL**
- `libsoftokn3.so` (356,120 bytes) — **IDENTICAL**
- `libssl3.so` (394,672 bytes) — **IDENTICAL**
- `pingsender` (657,072 bytes) — **IDENTICAL**
- `platform.ini` (102 bytes) — **IDENTICAL**
- `application.ini` (501 bytes) — **IDENTICAL**
- `dependentlibs.list` (189 bytes) — **IDENTICAL**
- `modules/AppConstants.sys.mjs` (6,015 bytes) — **IDENTICAL**
- `fonts/` (Twemoji Mozilla font) — **IDENTICAL**
- `gmp-clearkey/` (Clearkey manifest and library) — **IDENTICAL**
- `glxtest`, `vaapitest`, `vulkantest` — **IDENTICAL**

### 2. Analysis of the 5 Differing Files

All 5 differing files have **exact identical byte sizes** between Build A and Build B:

1. **`omni.ja`** (43,162,415 bytes in both builds):
   - Contains 2,440 entries.
   - 2,438 entries are bit-for-bit identical with identical CRC32 checksums.
   - Only 2 entries differ:
     - `chrome/toolkit/content/global/buildconfig.html`: Embeds the literal configure invocation string, which recorded the build directory path (`MOZBUILD_STATE_PATH=.../build-a/state` vs `.../build-b/state`).
     - `modules/RFPTargetConstants.sys.mjs`: Generated file containing a comment referencing the build tree path (`build-a/.../RFPTargets.inc` vs `build-b/.../RFPTargets.inc`).

2. **`libxul.so`** (183,115,480 bytes in both builds):
   - The stripped shipped ELF contains no embedded build-root paths (confirmed via strings inspection).
   - Identical exported symbols and ELF section layout.
   - Differs only in the 20-byte `ld.lld` ELF `Build ID` note (`8f8d207310c6a33a...` vs `550084087d57018f...`).
   - Root cause: the unstripped `libxul.so` contains absolute build-root paths (debug paths of the `third_party/dav1d` and `media/libjpeg/simd` assembly sources, which `--enable-path-remapping=c,rust` does not cover). lld hashes them into the build-id before stripping, so the build-id, and therefore the output, depends on the build-root path.

3. **`libgkcodecs.so`** (9,024,264 bytes in both builds), **`libmozavcodec.so`** (4,125,984 bytes in both builds), and **`libmozavutil.so`** (621,056 bytes in both builds):
   - The stripped shipped ELF files contain no embedded build-root paths.
   - Differ only in the 20-byte `ld.lld` ELF `Build ID` note, for the same build-root-dependence reason as `libxul.so`.

Note: `omni.ja` does embed build-root paths (the two entries above), so "no embedded build paths" holds only for the stripped ELF files, not for the whole runtime.

## Attestation Files Generated

- `packaging/gecko-esr/mozconfig` (Recipe, SHA-256 `719787b8f2bb4e5b260f4b54d399cb669243f3bcfc28aceb362d642a819b790b`)
- `packaging/gecko-esr/toolchain-record.json` (Toolchain, the path the manifest uses; the copy under `scratch/gecko-esr-20261110/` is byte-identical; SHA-256 `e142c5786f7805fbcc2bcfff5ba33b40dc4a00ec237c29e6190e0dca1d1a75fc`)
- `packaging/gecko-esr/build-a-attestation.json` (Build 1 attestation)
- `packaging/gecko-esr/build-b-attestation.json` (Build 2 attestation)

