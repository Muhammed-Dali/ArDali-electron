# Pinned Debian 12 (`glibc 2.36`) Reproducible Builder for Gecko ESR 153.7.0esr

Both independent builders (**Build A** on the operator's local Linux `x86_64` workstation and **Build B** on GitHub Actions `ubuntu-24.04`) compile Firefox ESR 153.7.0esr inside the **exact same SHA-256-verified Debian 12 rootfs archive** (`gecko-esr-builder-debian12-x86_64.tar.zst`) using `bubblewrap` (`bwrap --unshare-net`) at the identical canonical path `/var/tmp/dalinira-gecko-release`.

## Why Debian 12 (`glibc 2.36`) + `bwrap`
1. **Cross-distro ABI compatibility:** `.github/workflows/packages.yml` packages the same single Gecko runtime into Debian 12 (`glibc 2.36`), Ubuntu 24.04 (`glibc 2.39`), Fedora, and Arch Linux. Building on Debian 12 guarantees every ELF binary requires `GLIBC <= 2.36` and resolves cleanly across all four distributions.
2. **Bit-for-bit toolchain parity without installing Docker/Podman locally:** The operator's workstation already has `/usr/bin/bwrap`. Extracting the exact SHA-256-verified rootfs archive and running `tools/run_gecko_esr_in_rootfs.sh` gives Build A and Build B identical compiler, linker, WASI sysroot, Rust toolchain, paths, UID/GID (`1000:1000`), hostname, and offline network namespace (`--unshare-net`).
3. **Preserved worker independence:** Shared compiler/package pins live in `toolchain-record.json` (which excludes host kernel version so distinct kernels on independent workers agree on `toolchainSha256`). Each worker's real `builderId`, `environmentId`, host `kernel`, `osRelease`, and CI metadata are preserved separately in `worker-a-environment.json` and `worker-b-environment.json`, bound into `build-*-attestation.json` via `workerEnvironmentSha256`.

## Procedure (operator-controlled)

### Stage 0 — Export the pinned Debian 12 rootfs once
Run **Actions → Gecko ESR Independent Build B → Run workflow** with `mode: build-rootfs`.
Download the resulting `gecko-esr-builder-debian12-x86_64` artifact (`gecko-esr-builder-debian12-x86_64.tar.zst` + `.sha256` + `toolchain-record.json`) and verify its SHA-256 locally.

### Stage 1 — Local Build A (under `scripts/system-health-guard.py`)
1. Confirm the active health-guard state through the approved `scripts/health_recovery.py` chain (never delete or bypass existing STOP records).
2. Run a fast offline preflight first (`--preflight-only`) before starting the ~1 hour build:
   ```bash
   DALINIRA_GECKO_BUILDER_ID="local-cachyos-i5-9300h" \
   DALINIRA_GECKO_ENVIRONMENT_ID="local-$(date -u +%Y%m%dT%H%M%SZ)" \
   tools/run_gecko_esr_in_rootfs.sh \
     --label a \
     --rootfs-archive /var/tmp/gecko-esr-builder-debian12-x86_64.tar.zst \
     --rootfs-sha256 "<ROOTFS_SHA256>" \
     --source-archive scratch/gecko-esr-20261110/upstream/firefox-153.7.0esr.source.tar.xz \
     --workdir /var/tmp/gecko-build-a-preflight \
     --out-dir /var/tmp/gecko-build-a-preflight-out \
     --preflight-only
   ```
3. Run Build A wrapped in `scripts/system-health-guard.py` (drop `--preflight-only` and use a fresh `--workdir` and `--out-dir`).

### Stage 2 — Independent Build B (GitHub Actions)
Run **Actions → Gecko ESR Independent Build B → Run workflow** with:
- `mode: build-b`
- `rootfs_run_id: <Stage 0 run ID>` (or `rootfs_url`)
- `rootfs_sha256: <exact Stage 0 SHA-256>`

### Stage 3 — Compare & verify 43/43 bit-for-bit equality
Download the Build B artifact, extract both runtime trees, and verify:
```bash
sha256sum <build-a-out>/toolchain-record.json <build-b-out>/toolchain-record.json
python3 tools/attest_gecko_build.py compare <build-a-out>/runtime <build-b-out>/runtime
```
Only after **all runtime files match bit-for-bit**, `toolchain-record.json` matches identically, and both independent `worker-*-environment.json` + `build-*-attestation.json` records are reviewed may `packaging/gecko-release.json` be updated with `"productionEligible": true`.
