# DaliNira M3-B6 — final validation

2026-10-15 (Europe/Istanbul). **M3-B6 verdict: PASS for the implemented experimental scope and documented limits.** The overlay blocker is resolved in native X11 validation. This is not a production-readiness or complete Firefox-feature-parity verdict.

No commit/push, Gecko source/runtime change or rebuild, dng-poc edit, Settings/onboarding/default-engine change, or M3-B7 work. All intentional existing work and personal .vscode changes remain. HEAD is `0370bb44c44f636eef96a66e083e83412d47e2c3`; the validation run did not stage files. This portable report was prepared for commit review on 2026-10-16; no tests were rerun for that review.

## Evidence availability and final review

Only this final report is included as validation documentation. Raw logs, monitor
CSV files, JSON audits, screenshots and intermediate reports remain preserved as
ignored local evidence under `scratch/m3-b6-overlay-fix-20261015/` and the earlier
M3-B6 scratch directories. They are not available in a fresh checkout. References
below are repository-relative local evidence locations, rather than links that
would break outside that development workspace.

The final review matched all 34 code/test files and both excluded personal IDE
files against their recorded validation hashes. Added text was checked for
credentials, user-specific absolute paths, binary payloads and unrelated changes;
only deliberate test fixture cookie/credential values were found. Gecko source
status remained clean, and all 9,243 runtime entries and six key hashes matched
the original integrity baseline. No production code changed during this review.
The proposed index is limited to the files listed below; personal configuration,
build outputs and temporary evidence are excluded. Commit/push remains pending
explicit instruction.

## Final authorized X11 execution

The user approved the following command at its then-absolute workspace path; it ran **once**, both tests sequentially **once each**, without retries:

```sh
# Historical execution, from the repository root; not authorization to rerun.
bash scratch/m3-b6-overlay-fix-20261015/run-x11-on-approval.sh
```

Start 23:46:54 +03, finish 23:47:14 +03, safety-runner exit **0**. Source and script hashes matched approval before launch and remain unchanged afterward. A read-only watcher preserved both full CTest logs before later invocations could overwrite them; it did not modify the command, environment or tests. Execution record (local evidence: `scratch/m3-b6-overlay-fix-20261015/authorized-x11-20261015-234654.json`).

| Native X11 test | Result | Time | Full diagnostic log |
|---|---|---:|---|
| browser-gecko-newtab-x11 | **PASS** | 7.62 s | New Tab (local evidence: `scratch/m3-b6-overlay-fix-20261015/gui-authorized-run/browser-gecko-newtab-x11-CTest.log`) |
| browser-gecko-x11-embedding | **PASS** | 5.65 s | Embedding / overlays (local evidence: `scratch/m3-b6-overlay-fix-20261015/gui-authorized-run/browser-gecko-x11-embedding-CTest.log`) |

The existing X11 mapping probe mapped in 10 ms. No timeout, safety stop, orphan cleanup failure, retry or additional real-display test occurred.

### What the native run proves

- **New Tab:** shared real DOM/assets, unprivileged content, public URL/title, malformed/forbidden bundle and URL rejection, configured custom-provider search with encoding, speed dial in the source tab, back/forward/stop/reload, appearance updates preserving drafts, unsupported-provider rejection and persistent two-tab state/activation.
- **Native keyboard:** page/address-bar X focus handoff, active-window retention, tab switching and native input routing. Ctrl+T creates one tab and **Ctrl+W closes only that tab**, retaining both original web tabs. Typing, Ctrl+C and Escape reach the page. Keys use Gecko's native test-input path, not physical desktop injection.
- **Original overlay regression:** the unchanged native sibling-order assertion passes after Alpha → Beta → Alpha. It was not replaced with a headless check or given a larger timeout.
- **Late/rapid updates:** four rapid Beta/Alpha cycles retain final acknowledged Alpha presentation. An inactive stale presentation call is refused. The test deliberately raises the verified test-owned native Gecko window; the production native-event reconciliation restores the find bar above it.
- **Permission overlay:** hides on Beta and returns above Alpha; find and permission overlays can both be visible above Gecko. Hiding find leaves permission visible/above; explicit dismissal yields native geolocation denial.
- **Lifecycle:** native beforeunload denial and exact confirmed close pass. Both GUI tests reach guarded window shutdown and verify host/process-tree exit. This is normal accepted shutdown evidence, not forced cleanup used to hide a failure.
- **Rendering/security facts:** native `runtime.json` reports sandbox **6**, Fission/e10s enabled, **WebRender**, hardware compositing **available**. Cross-site content processes retain Seccomp 2 / NoNewPrivs 1. Intel i915 activity is measured; NVIDIA is not opened.

The embedding log contains two transient below-page samples inside bounded waitUntil checks, including the deliberately induced late-raise scenario. Reconciliation converges and all native assertions pass within their original 5-second limits. This is not an atomic/flicker-free stacking guarantee.

## Root cause and completed correction

Qt 6.12's QWidget::raise returns early when an already-created overlay is last in its QWidget sibling list. QWindowContainer raises the foreign Gecko QWindow during presentation without updating that owner-level QWidget order. Thus repeated QWidget::raise could leave native Gecko above the overlay. The earlier native run recorded `page 1, overlay 0` indefinitely after switching tabs.

The Gecko embedder now queries actual X11 parents and order and lowers only its existing window below visible marked native siblings of the exact same Qt owner. Qt overlay relative order is preserved. No root/foreign window is restacked and no extra presentation window is created. Map/reparent/configure and relevant overlay widget events schedule one coalesced correction; current pointers are resolved when it runs, not captured from an earlier selection. Inactive stale presentation is refused. Already-native Qt overlays receive the marker too. Native keyboard focus functions and the complete guarded requestClose implementation are unchanged.

Overlay fix report (local evidence: `scratch/m3-b6-overlay-fix-20261015/M3-B6-OVERLAY-FIX-REPORT.md`) contains Qt source/binary evidence, exact production behavior and the eight-file correction scope. Prior failed X11 logs remain in `scratch/m3-b6-resume-20261015-223155/`; they were not erased or relabeled. The new native PASS closes that blocker.

## Implemented M3-B6 feature scope

| Feature | Implemented behavior / evidence |
|---|---|
| Downloads | Existing Qt profile policy/destination picker/sanitizer/manager reused. Native Gecko transfers cancelled and HTTP(S) handed off. Real HttpOnly-cookie download, path/Secure scope, cross-host redirects, no retained Gecko payload, unsupported blob refusal; manager cancellation/failure/task isolation/restart ownership tested. |
| Favicons | Document-bound native actor; bounded fetch/decode/scaling in content process, 32x32 PNG transfer; native parent current-context checks and predecode Qt dimension bounds. Real icon pixels and tab-strip propagation tested headlessly. |
| Page zoom | Native fullZoom, existing controls, per-tab 30–500%, native devicePixelRatio and navigation retention tested. |
| Find in page | Native Finder counts/next/previous/wrap/case and stale-query/document rejection tested headlessly; actual Qt overlay stacking across switches and late native updates now passes X11. |
| Site permissions | Existing Qt prompt/profile/visit policy reused for geolocation/notifications. Document identity, cancellation, state-before-request ordering and stale-UI rejection tested; native prompt stacking/dismissal now passes X11. Other permissions denied. |

One authenticated IPC-v3 Gecko parent, multiple persistent tabs and one active native surface remain. Explicit core-features-v1 negotiation and strict bounded event schemas are retained. New Tab actor/principal/CSP/source bindings, sandbox/Fission, certificate validation preferences, updater isolation, Ctrl+W document binding and M3-B4.1 fail-closed closure/shutdown are preserved. No privileged host API or page-readable authorization secret is introduced.

## Build and automated regression results

**28 headless/logic CTest executions PASS plus 2 authorized X11 CTest executions PASS.** No failed/skipped case in these final selections. Headless machine-readable results (local evidence: `scratch/m3-b6-overlay-fix-20261015/test-summary.json`), combined final result (local evidence: `scratch/m3-b6-overlay-fix-20261015/final-validation-results.json`).

- Gecko adapter/IPC, BrowserWindow/lifecycle/Ctrl+W, real host, real core features, New Tab and security: **6 PASS**.
- Chromium/WebKit and shared download regressions: **11 PASS with Gecko ON**, **11 PASS with Gecko OFF**. These are offscreen/logic tests, not new Chromium/WebKit desktop-rendering claims.
- ON/OFF applications and affected targets: **PASS**. Expanded native GUI target compilation: **PASS**. Build commands/results (local evidence: `scratch/m3-b6-overlay-fix-20261015/build-results.json`).
- OFF source graph: no Gecko adapter/controller sources. Private patched WebKit retained; system-WebKit override OFF.
- `git diff --check`: **PASS**. All approved source hashes unchanged through GUI execution.

Exact case/command lists and per-run process/resource/write observations are in test-summary.json, result.json files and the earlier implementation reports. No successful build was used as a substitute for a test result.

## Safety and integrity

| Sampled resource | New Tab | Embedding |
|---|---:|---:|
| Peak PSS | 692 MiB | 696 MiB |
| Lowest available memory | 9,362 MiB | 9,165 MiB |
| Peak GPU engine busy | 5.0% i915 | 1.8% i915 |
| NVIDIA device opened | No | No |
| Memory PSI avg10 peak | 0% | 0% |
| systemd-coredump observed | No | No |

Private HOME, XDG config/cache/data/state, TMP and D-Bus paths and zero soft/hard core limits were retained. Desktop XDG_RUNTIME_DIR remains available to the outer runner/shared lock and the embedding Qt test; the New Tab fixture remaps its own runtime directory privately. Test profile/storage/settings paths remain private. Original GPU selection, cross-session lock, PSS 1,800 MiB limit, available-memory floor 2,500 MiB, PSI 10% and timeout/process protections remained enabled. Monitor window counts happened to be zero in these samples despite native X window assertions; these counters are not independent proof of the window/process bound. Web-process counting is WebKit-specific. Test source/queries establish the actual native presentation scope.

All **9,243 runtime entries and six key hashes remain unchanged**. Gecko source remains clean. No Gecko test/runtime process remains. Kernel audit has no matching GPU/OOM/segfault record; coredumpctl reports no coredumps since the run began. Post-run integrity (local evidence: `scratch/m3-b6-overlay-fix-20261015/gui-authorized-run/post-run-audit.json`), safety (local evidence: `scratch/m3-b6-overlay-fix-20261015/gui-authorized-run/post-run-safety.json`). No installed browser/real profile or unrelated process was targeted. These are snapshots and sampled observations, not an exhaustive OS-wide syscall trace.

Full stdout: authorized run (local evidence: `scratch/m3-b6-overlay-fix-20261015/authorized-x11-20261015-234654.log`). Monitor CSV/summary pairs are preserved in gui-authorized-run/:

- browser-gecko-newtab-x11_-20261015-234654.csv / .summary
- browser-gecko-x11-embedding_-20261015-234705.csv / .summary

The transient full CTest snapshots and their SHA-256 index remain in ctest-snapshots-20261015-234654 (local evidence: `scratch/m3-b6-overlay-fix-20261015/ctest-snapshots-20261015-234654/index.json`). Native rendering/security facts and screenshots are also preserved in gui-authorized-run/.

## Remaining limitations

1. **Screenshots remain black under XWayland.** newtab.png was inspected. DOM, native geometry/stacking/focus and native WebRender assertions pass, but screenshots cannot establish visual-design parity. No screenshot was substituted or reconstructed.
2. **Input provenance:** native nsITextInputProcessor paths are tested; physical keyboard/mouse/assistive operation and full compromised-renderer protection are not claimed.
3. **Download handoff:** HTTP(S) GET refetch, not original-channel continuation. POST bodies, Authorization/client certificates and complete authenticated cross-origin/SameSite/partition parity are unsupported. Cross-origin export is anonymous; no invented Referer is sent. Cookies remain task-scoped/in-memory and are not persisted. Referrer/unsupported-auth-dependent downloads may fail safely. Temporary Gecko bytes can exist before cancellation; fixture cleanup is verified.
4. **Permissions:** geolocation/notification permission handling is supported; camera/mic/screen capture and other kinds are denied. Native notification permission has origin/session scope. Actual OS notification delivery or physical-location availability is not established. No cross-process atomic document/profile transaction is claimed.
5. **Experimental platform/session scope:** X11/XWayland, one active presentation surface; no simultaneous independent native EngineViews, full session restoration or measured 32-tab capacity. Content-process crash can affect shared tabs; recovery can lose unsaved state and stays explicit.
6. **New Tab carryovers:** managed-background import, cached New Tab card favicons and autocomplete remain unsupported; unsupported provider aliases are rejected, not silently substituted. Page favicon support does not enable those cached New Tab card assets.
7. **Overlay scope:** the native correction supports explicitly marked visible native siblings under the owned Qt top-level; other hierarchies are refused. Deferred repair is measured by bounded assertions, not an instantaneous/flicker-free contract. Real Chromium/WebKit GUI behavior was not rerun in this authorization.

## Exact changed files

The proposed commit contains 34 production/build/test files and this report (35 files). The two personal `.vscode` files remain modified and excluded from staging. No production file was changed by the final GUI execution. The overlay correction itself touched eight files, recorded in local evidence `scratch/m3-b6-overlay-fix-20261015/incremental-files.txt`.

```text
CMakeLists.txt
browser/native/browser_window.cpp
browser/native/browser_window.h
browser/native/browser_window_page_actions.cpp
browser/native/downloads/general_download_manager.cpp
browser/native/downloads/general_download_manager.h
browser/native/engine/gecko/gecko_backend.cpp
browser/native/engine/gecko/gecko_backend.h
browser/native/engine/gecko/gecko_engine_view.cpp
browser/native/engine/gecko/gecko_engine_view.h
browser/native/engine/gecko/gecko_ipc_server.cpp
browser/native/engine/gecko/gecko_ipc_server.h
browser/native/engine/gecko/gecko_presentation_surface.cpp
browser/native/engine/gecko/gecko_presentation_surface.h
browser/native/engine/gecko/gecko_session.cpp
browser/native/engine/gecko/gecko_session.h
browser/native/engine/gecko/gecko_x11_embedder.cpp
browser/native/engine/gecko/gecko_x11_embedder.h
browser/native/main.cpp
browser/native/tests/gecko_adapter_test.cpp
browser/native/tests/gecko_browser_window_test.cpp
browser/native/tests/gecko_fake_host.cpp
browser/native/tests/gecko_x11_embedding_test.cpp
browser/native/tests/general_download_manager_test.cpp
browser/resources/gecko-host/chrome/content/host.js
browser/resources/gecko-host/chrome/content/host.xhtml
browser/resources/gecko-host/chrome/content/ipc.js
browser/resources/gecko-host/chrome/content/tabs.js
browser/resources/gecko-host/defaults/preferences/dng-host.js
tools/test_gecko_newtab_security.py
browser/resources/gecko-host/chrome/content/DaliNiraFaviconChild.sys.mjs
browser/resources/gecko-host/chrome/content/DaliNiraFaviconParent.sys.mjs
browser/resources/gecko-host/chrome/content/DaliNiraMediaChild.sys.mjs
browser/resources/gecko-host/chrome/content/core.js
docs/research/gecko/m3-b6/M3-B6-FINAL-VALIDATION.md
```

**Stopped after M3-B6 validation.** No additional display test is authorized by this result. Any further real-display testing requires fresh explicit authorization. No commit/push or transition to M3-B7.
