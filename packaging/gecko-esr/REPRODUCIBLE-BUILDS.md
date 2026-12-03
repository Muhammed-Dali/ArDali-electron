# Gecko ESR 153.7.0esr — Reproducible Build Verification and Attestations

Date: 2026-12-03.
Source: Mozilla Firefox ESR 153.7.0esr (unmodified upstream source archive).
Archive SHA-256: `7f8715ee7de2cf36a156216a9b1c7f26d1653010e65793bb2fce66e12edb6ea0`
Mercurial SourceStamp: `a9effd9e521653405f0ffd311e8edf90bde92237`

## Status: full bit-for-bit reproducibility PROVEN (43 / 43 files + archive)

Two independent Linux x86_64 workers (**Build A** on a local CachyOS workstation and **Build B** on a GitHub Actions `ubuntu-24.04` Azure runner) built the Gecko ESR 153.7.0esr runtime offline inside the exact same SHA-256-verified Debian 12 (`glibc 2.36`) rootfs using `bubblewrap --unshare-net` at the identical canonical work path `/var/tmp/dalinira-gecko-release`.

Comparison with `tools/attest_gecko_build.py compare` confirmed:
- **Runtime files**: `43 / 43` bit-for-bit identical (`onlyInA: []`, `onlyInB: []`, `differing: []`).
- **Runtime tree hash (`runtimeTreeSha256`)**: `73a076a89e08a70ec4986a31ca8fdbc7bbe88dd76ca27568c47c922ca62bee78` (identical across Build A, Build B, and `packaging/gecko-release.json`).
- **Deterministic runtime archive (`dalinira-gecko-runtime-153.7.0esr-x86_64.tar.zst`)**: `84,015,907` bytes, SHA-256 `9d369344825f670eec8762e410c0746a228f06c25cc2794c8b0d0b4ba39f95c2` (byte-for-byte identical between Build A and Build B).
- **Shared toolchain record (`toolchain-record.json`)**: SHA-256 `46929fd5682693325e6da602042c6ec5e90bb758c099dd3c023ab917dbf87793` (byte-for-byte identical between Build A and Build B).
- **GLIBC ABI ceiling**: Maximum symbol version across all 27 ELF binaries is `GLIBC_2.35` (`libmozavutil.so`, `libxul.so`), compatible with Debian 12 (`glibc 2.36`) and newer Linux distributions.

## Build Architecture and Pinned Inputs

Both independent builds executed `tools/run_gecko_esr_in_rootfs.sh` wrapping `tools/build_gecko_esr.sh --release <a|b> /var/tmp/dalinira-gecko-release` from DaliNira commit `3499365e03c6c36a986c647e496a9a2ec7c46f75`:

- **Builder rootfs**: Pinned Debian 12 (`bookworm`, `libc6 2.36-9+deb12u14`) exported deterministically as `gecko-esr-builder-debian12-x86_64.tar.zst` (SHA-256 `99765392b7a2f13de05bd2f37483745db5c9727ced269cd789f3375a243476f7`).
- **Isolation**: `bubblewrap` (`bwrap-unshare-net`) with `--unshare-net --unshare-ipc --unshare-uts --unshare-user --clearenv`, fixed hostname `dalinira-gecko-builder`, canonical workdir `/var/tmp/dalinira-gecko-release`, and canonical repo mount `/src/DaliNira`.
- **Clean environment**: `PATH=/usr/bin:/bin`, `LANG=C`, `LC_ALL=C`, `TZ=UTC`, `MOZ_BUILD_DATE=20261103000000`, `SOURCE_DATE_EPOCH=1793731867`.
- **Recipe**: `packaging/gecko-esr/mozconfig` (SHA-256 `1736b95a3e229bbcd27a2041d69922bdc6c27e3bf0f292c1b7381b717e135967`) with `--enable-release`, `--enable-optimize`, `--enable-hardening`, `--disable-updater`, `--disable-crashreporter`, `--enable-path-remapping=c,rust`, and RLBox WASI sandboxing enabled.
- **Pinned toolchain inside rootfs**: Debian Clang/LLVM/LLD `20.1.8`, Rust/Cargo `1.99.0`, `cbindgen 0.29.4`, `nasm 2.16.01`, Node.js `v22.14.0`, Python `3.11.2`, GNU Make `4.3`, Ninja `1.11.1`, WASI SDK archive SHA-256 `52640dde13599bf127a95499e61d6d640256119456d1af8897ab6725bcf3d89c`.
- **Archive determinism**: `tar --sort=name --mtime=@1793731867 --owner=0 --group=0 --numeric-owner | zstd -T1 -19`.

## Independent Worker Provenance

| Field | Build A (Local Worker) | Build B (GitHub Actions Worker #2) |
| --- | --- | --- |
| `buildId` | `build-a-c83a9cc0f25e3596` | `build-b-cc2ab128c391151d` |
| `builderId` | `local-cachyos-i5-9300h` | `github-actions-ubuntu-24.04-run-47004266931-attempt-1` |
| `environmentId` | `local-97a43360-20261203T0140Z` | `gha-47004266931-1-3499365e03c6c36a986c647e496a9a2ec7c46f75` |
| Host OS / Kernel | CachyOS / `7.3.6-3-cachyos` | Ubuntu 24.04.5 LTS / `7.0.0-1020-azure` |
| Workflow Run | Local isolated rootfs execution | `Muhammed-Dali/DaliNira-Browser` Run `47004266931` (attempt 1) |
| Started (UTC) | `2026-12-02T22:42:36Z` | `2026-12-03T00:35:57Z` |
| Finished (UTC) | `2026-12-03T00:07:08Z` | `2026-12-03T02:28:49Z` |
| Exit status / release flag | `0` / `release: true` | `0` / `release: true` |
| `workerEnvironmentSha256` | `f79791cc21679866a9dca7f3d67ea54a1cc724070148049e04d6a378fafbc578` | `afd017e649d3cad83967c92975da93a10a70ad9b678edd9b399391d06399bf13` |
| `runtimeTreeSha256` | `73a076a89e08a70ec4986a31ca8fdbc7bbe88dd76ca27568c47c922ca62bee78` | `73a076a89e08a70ec4986a31ca8fdbc7bbe88dd76ca27568c47c922ca62bee78` |

## Resolution of Previous Non-Reproducibility (2026-11-11 Investigation)

An earlier same-host prototype investigation (2026-11-11) matched 38 of 43 files and differed on `omni.ja`, `libxul.so`, `libgkcodecs.so`, `libmozavcodec.so`, and `libmozavutil.so` because Build A and Build B used distinct working directory names (`build-a` vs `build-b`), causing `buildconfig.html`, `RFPTargetConstants.sys.mjs`, and `ld.lld` ELF Build IDs (hashed over unstripped assembly debug paths) to diverge.

Using an identical canonical work path (`/var/tmp/dalinira-gecko-release`) inside an identical SHA-256-verified Debian 12 rootfs eliminated all 5 differences completely, achieving 43/43 bit-for-bit equality and identical compressed `.tar.zst` archives across independent machines and kernels.

## Verification Summary and Operator Review

1. **Bit-for-bit comparison**: `tools/attest_gecko_build.py compare` returned `identical: true` (`43 / 43` files) between Build A's runtime directory and Build B's archive-extracted runtime, as well as between Build A's directory and Build A's archive-extracted runtime.
2. **Archive integrity**: `sha256sum -c SHA256SUMS`, `cmp -s`, and `zstd -t` confirmed identical, uncorrupted archives (`9d369344825f670eec8762e410c0746a228f06c25cc2794c8b0d0b4ba39f95c2`).
3. **Update policy and security invariants**: `modules/AppConstants.sys.mjs` contains `MOZ_UPDATER: false,` (in-application updater disabled); `distribution/policies.json` is absent from the runtime; no symlinks or special files exist; no retired engine libraries (QtWebEngine / WebKitGTK) are linked.
4. **Release gate**: `tools/check_gecko_release.py` passed against both Build A and Build B runtimes with `packaging/gecko-release.json`.
5. **Operator approval**: Reviewed and approved for `productionEligible: true` by the project maintainer (Muhammed Dali) on `2026-12-03` after verifying independent Build A and Build B outputs.

## Tracked Evidence Files

- `packaging/gecko-esr/source.sha256` (SHA-256 `b84dbea06f985f33dcd0ebc527af78a50e898d9c56d00c96cde1ef33ac3bc4af`)
- `packaging/gecko-esr/mozconfig` (SHA-256 `1736b95a3e229bbcd27a2041d69922bdc6c27e3bf0f292c1b7381b717e135967`)
- `packaging/gecko-esr/toolchain-record.json` (SHA-256 `46929fd5682693325e6da602042c6ec5e90bb758c099dd3c023ab917dbf87793`)
- `packaging/gecko-esr/build-a-attestation.json` (SHA-256 `cd2f3cb487e0b4fd5dc693222f809c83ff78722bfdbe2d2c86f3fcbdddcc2b7e`)
- `packaging/gecko-esr/build-b-attestation.json` (SHA-256 `65b3e6143b18f8c5ca5248de7c823810a329ee9830964b25d7c019f022add40c`)
- `packaging/gecko-esr/worker-a-environment.json` (SHA-256 `f79791cc21679866a9dca7f3d67ea54a1cc724070148049e04d6a378fafbc578`)
- `packaging/gecko-esr/worker-b-environment.json` (SHA-256 `afd017e649d3cad83967c92975da93a10a70ad9b678edd9b399391d06399bf13`)
