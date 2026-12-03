# Security Maintenance and Vulnerability Tracking — Gecko ESR Runtime

Runtime Version: Firefox ESR 153.7.0esr
Update Model: Package-managed (in-application updater disabled via `--disable-updater`)
Maintainer / Security Contact: Muhammed Dali (DaliNira Browser project maintainer)

## 1. Upstream ESR Maintenance Lifecycle

Mozilla's Extended Support Release (ESR) provides enterprise-grade stability with security-only updates:
- **Major Branch**: Firefox ESR 153.
- **Security Updates**: Point releases are published roughly every 4 weeks in synchronization with major release cycles, plus out-of-band security dot-releases for high-severity or actively exploited vulnerabilities.
- **Upstream Advisory Feed**: Monitored manually by the project maintainer via Mozilla Foundation Security Advisories (MFSA) at `https://www.mozilla.org/en-US/security/advisories/` and upstream release versions at `https://product-details.mozilla.org/1.0/firefox_versions.json`.

## 2. In-Application Updater Security Model

DaliNira deliberately compiles Gecko with `--disable-updater`:
- **Risk Prevention**: Prevents self-modification, background code downloads, or unauthenticated binary replacement inside `/usr/lib/dalinira-browser/gecko/`.
- **Package Integrity**: Engine updates are distributed through DaliNira's Linux package releases (Pacman repository, AUR, Debian `.deb`, Ubuntu `.deb`, Fedora `.rpm`, and portable `.tar.zst`) verified by SHA-256 manifests and the `tools/check_gecko_release.py` integrity gate. The DaliNira Pacman repository publishes GPG-signed packages and databases (`BC741FD0AC804351B0DDBB86FDFEC60C11202588`); detached GPG signatures for `.deb`/`.rpm` packages are not yet implemented.
- **Enforcement**: The release gate (`tools/check_gecko_release.py`) requires `modules/AppConstants.sys.mjs` to contain `MOZ_UPDATER: false,` (or `NIGHTLY_BUILD: true,` for development builds) and rejects any runtime containing `distribution/policies.json`.

## 3. Vulnerability Response Targets and Update Procedure

The response targets below are operational maintainer goals (there is no automated MFSA bot or formal third-party SLA).

When upstream Mozilla publishes a security advisory affecting ESR 153:
1. **Assessment**:
   - **Critical / Actively Exploited (CVSS >= 9.0)**: Goal is an emergency runtime rebuild, independent verification, and package release within 48 hours.
   - **High / Moderate**: Goal is a scheduled release aligned with Mozilla's monthly ESR point-release cadence.
2. **Source Verification**:
   - Upstream source archive (`firefox-153.X.Yesr.source.tar.xz`) is downloaded and verified against Mozilla's OpenPGP release signing key (`14F26682D0916CDD81E37B6D61B7B526D98F0353`, signing subkey `827E658608679618CD349F93678E455D76767AA3`).
   - SHA-512 and SHA-256 digests are verified against Mozilla's signed `SHA512SUMS` and `SHA256SUMS` files, and the SHA-256 is pinned in `packaging/gecko-esr/source.sha256`.
3. **Independent Reproducible Compilation**:
   - Compiled offline inside the pinned Debian 12 (`glibc 2.36`) rootfs (`builderRootfsSha256: 99765392b7a2f13de05bd2f37483745db5c9727ced269cd789f3375a243476f7`) using `packaging/gecko-esr/mozconfig` and `tools/run_gecko_esr_in_rootfs.sh` (`bubblewrap --unshare-net`).
   - Two independent workers (Build A local workstation and Build B GitHub Actions runner) must produce 43/43 bit-for-bit identical runtime files and identical `runtimeTreeSha256`, `toolchainSha256`, and `.tar.zst` archive SHA-256 (proven for 153.7.0esr on 2026-12-03; see `REPRODUCIBLE-BUILDS.md`).
4. **Offline and Staged Verification**:
   - Release inputs validated via `tools/check_gecko_release.py`.
   - Packaged outputs validated via `packaging/linux/validate-installed-package.sh` (including `--production` in release checks) inside fresh distribution containers.
   - No test hooks or development fixtures packaged (`tools/check_gecko_host_package.py`).

## 4. Ongoing Maintenance Notes

- **Completed for 153.7.0esr**: Independent bit-for-bit build reproducibility (43/43 files + `.tar.zst`), GLIBC 2.36 ABI ceiling verification (`GLIBC_2.35` max), RLBox WASI sandboxing, disabled in-app updater (`MOZ_UPDATER: false`), and maintainer production approval (`2026-12-03`).
- **Remaining operational improvements**:
  - Automating upstream MFSA / `firefox_versions.json` monitoring notifications.
  - Adding GPG signing for `.deb` and `.rpm` artifacts (Pacman repository packages and databases are already GPG-signed).
  - Independent out-of-band confirmation of Mozilla's OpenPGP primary fingerprint on future key rotations.
