# Security Maintenance and Vulnerability Tracking — Gecko ESR Runtime

Runtime Version: Firefox ESR 153.7.0esr
Update Model: Package-managed (in-application updater disabled via `--disable-updater`)

## 1. Upstream ESR Maintenance Lifecycle

Mozilla's Extended Support Release (ESR) provides enterprise-grade stability with security-only updates:
- **Major Branch**: Firefox ESR 153.
- **Security Updates**: Point releases are published roughly every 4 weeks in synchronization with major release cycles, plus out-of-band security dot-releases for high-severity or actively exploited vulnerabilities.
- **Upstream Advisory Feed**: Monitored via Mozilla Foundation Security Advisories (MFSA) at `https://www.mozilla.org/en-US/security/advisories/` and upstream release versions at `https://product-details.mozilla.org/1.0/firefox_versions.json`.

## 2. In-Application Updater Security Model

DaliNira deliberately compiles Gecko with `--disable-updater`:
- **Risk Prevention**: Prevents self-modification, background code downloads, or unauthenticated binary replacement inside `/usr/lib/dalinira-browser/gecko/`.
- **Package Integrity**: All engine updates are intended to be distributed through standard operating system package managers (Pacman, APT, RPM) with verified file manifests. Signed-package distribution (GPG) is an intended target and is NOT yet in place (see Open items).
- **Enforcement**: the release gate (`check_gecko_release.py`) requires the runtime's `modules/AppConstants.sys.mjs` to contain either `MOZ_UPDATER: false,` or `NIGHTLY_BUILD: true,` (the latter accepted for the Nightly development runtime), and rejects a runtime that ships `distribution/policies.json`.

## 3. Vulnerability Response Targets & Update Procedure

The response targets below are intended goals, NOT commitments currently in place: no owner, MFSA tracking process or release pipeline backs them yet (see Open items).

When upstream Mozilla publishes a security advisory affecting ESR 153, the intended procedure is:
1. **Assessment**:
   - **Critical / Actively Exploited (CVSS >= 9.0)**: target is an emergency release packaged, validated, and published within 48 hours (not yet in place).
   - **High / Moderate**: target is a scheduled release on a monthly ESR cadence (not yet in place).
2. **Source Verification**:
   - Upstream source archive (`firefox-153.X.Yesr.source.tar.xz`) downloaded and verified against Mozilla GPG release keys (Primary Key `14F26682D0916CDD81E37B6D61B7B526D98F0353`).
   - SHA-512 and SHA-256 integrity verified against Mozilla `SHA512SUMS` and `SHA256SUMS`.
3. **Pinned Compilation (reproducibility not yet proven)**:
   - Compiled using the pinned recipe (`packaging/gecko-esr/mozconfig`) and verified toolchain (`packaging/gecko-esr/toolchain-record.json`).
   - Two sequential same-host builds were executed under `scripts/system-health-guard.py` to produce Build A and Build B attestations. They are not bit-identical (38/43 runtime files match; see `REPRODUCIBLE-BUILDS.md`), so full reproducibility is not proven and `productionEligible` stays false.
4. **Offline and Staged Verification**:
   - Release inputs validated via `tools/check_gecko_release.py`.
   - Staged package validated via `packaging/linux/validate-installed-package.sh --production`.
   - No test hooks or development fixtures packaged (`tools/check_gecko_host_package.py`).


## 4. Open items

- The OpenPGP key fingerprint still needs out-of-band confirmation (see `UPSTREAM-VERIFICATION.md`).
- No named owner and no MFSA tracking process exist yet.
- No human review record exists yet.
- Bit-for-bit build reproducibility is unproven (see `REPRODUCIBLE-BUILDS.md`).
- GPG-signed package distribution and the 48-hour / monthly response targets in section 3 are not yet in place.
