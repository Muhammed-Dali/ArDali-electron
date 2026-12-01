# Firefox ESR 153.7.0esr — upstream selection and source verification

Recorded 2026-11-11 from measurements made in this session. Raw files:
`scratch/gecko-esr-20261110/upstream/` (not edited).

## Version selection

`https://product-details.mozilla.org/1.0/firefox_versions.json` (fetched
2026-11-10 23:59 +03, SHA-256 `13dd74ce…0a2f3`): `FIREFOX_ESR` = `153.7.0esr`,
`FIREFOX_ESR_NEXT` = empty, older line `FIREFOX_ESR115` = `115.45.0esr`. ESR 140
is no longer published as an ESR line (the repository's earlier "ESR 140"
placeholder pin is obsolete). A secondary web summary gave 153 as supported
until 2027-09-21; that date is **not** from a Mozilla primary source and is
not relied on. The support window must be confirmed against Mozilla's release
calendar by the reviewer.

## Source integrity (measured)

| Item | Result |
| --- | --- |
| Archive | `firefox-153.7.0esr.source.tar.xz`, 800,080,060 bytes |
| SHA-256 | `7f8715ee7de2cf36a156216a9b1c7f26d1653010e65793bb2fce66e12edb6ea0` |
| SHA-512 | `40eaa789…ca0d3` (full value in `upstream/SHA512SUMS`) |
| Both equal the signed `SHA256SUMS` / `SHA512SUMS` entries | yes |
| Detached signature on the archive | GOODSIG, VALIDSIG |
| Signed sums files (SHA256SUMS, SHA512SUMS) | GOODSIG, VALIDSIG |
| Signing subkey | `827E658608679618CD349F93678E455D76767AA3` (signature date 2026-11-03) |
| Primary key | `14F26682D0916CDD81E37B6D61B7B526D98F0353`, "Mozilla Software Releases <release@mozilla.com>" |

Verified in an isolated, temporary GnuPG home (the user's keyring was not
used). The key file came from the same Mozilla server; the primary
fingerprint was additionally corroborated by an independent web search
(secondary sources). A reviewer should confirm that fingerprint out of band.
The signing subkey is recent (a rotation following a revoked subkey was
reported in the same search); no revocation or expiry flag was raised for the
subkey that signed this release.

## Toolchain facts for this source (measured at configure)

- Rust minimum 1.90.0 (`python/mozboot/mozboot/util.py`); installed 1.99.0 (rustup `stable`, a moving channel — pinned here only by recorded binary hashes).
- Python: `mach` documents 3.9–3.12 as known-good; only 3.14.9 is installed. Configure and the build virtualenv worked with 3.14.9 (offline). Optional accelerators (glean-sdk, orjson, psutil, rtoml, zstandard, pyyaml native) could not be installed offline and are skipped.
- Clang 23.1.4 / lld 23.1.4 are far newer than the toolchain Mozilla builds ESR 153 with; configure passed, compile success is **not yet established**.
- `--disable-bootstrap`: no toolchain or sysroot downloads. No wasi sysroot is present, so RLBox/wasm sandboxed libraries are disabled (`--without-wasm-sandboxed-libraries`): an accepted-for-now deviation from Mozilla's official builds that the reviewer must assess.
- 617 vendored crates ship in the archive (`third_party/rust`); cargo runs offline.
- Wayland (`MOZ_WAYLAND`) and X11 (`MOZ_X11`) are both enabled in the resolved configuration.

## Findings that change DaliNira's host/validator (not yet applied)

1. `browser.policies.alternatePath` is honoured only when `Cu.isInAutomation || AppConstants.NIGHTLY_BUILD` (`toolkit/components/enterprisepolicies/EnterprisePoliciesParent.sys.mjs`). An ESR can never satisfy `GeckoRuntime::validate`'s Nightly requirement, and the host's update policy would not be read. The recipe instead builds with `--disable-updater` (no updater at all); the validators must then check `MOZ_UPDATER: false` rather than `NIGHTLY_BUILD: true`. This replaces the mechanism, not the invariant (updates disabled), and is a reviewable change to `gecko_runtime.cpp`, `tools/check_gecko_release.py` and their tests.
2. Host `application.ini` pins `MinVersion=160.0a1` / `MaxVersion=160.*`. A 153 runtime needs `153.0` / `153.*`; Gecko refuses an out-of-range host. The host range must be selectable per runtime.
3. The validators require a loose `modules/AppConstants.sys.mjs`. A packaged ESR keeps it inside `omni.ja`; the verifier must read it from the archive (or the recipe must use flat packaging).
4. The host's chrome JS was written against 160.0a1; 7 major versions of Gecko API drift are unverified until a real, authorised run.

