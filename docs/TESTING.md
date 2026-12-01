# Testing DaliNira Browser

DaliNira uses standalone C++ regression executables, CTest, and deterministic
local fixtures. Assertions remain enabled in Release test targets. The core
suite must not depend on public internet services or a real user profile.
Mozilla Gecko is the only engine; there are no Chromium or WebKit tests.

## Build and run

Use the single build directory `build/` (`docs/BUILDING.md`):

```bash
./scripts/build-dalinira.sh
cmake --build build --parallel 2
```

### Engine-free tests (default)

These need no display, no network and no Gecko runtime. Tests that start the
real Gecko runtime are excluded by name:

```bash
ctest --test-dir build --output-on-failure -LE 'gui|live' \
  -E 'real-|contained|-headless|socks|developer-picker|x11|^browser-gecko-host$|tabmove|local-media-delivery|settings-opening|focus-handoff|newtab-security'
```

Engine-free tests may validate the Gecko IPC contract with a fake host. Their
result is never a real-engine verification.

Run a subsystem by test-name regex or label:

```bash
ctest --test-dir build -R 'password|credential-vault' --output-on-failure
ctest --test-dir build -R 'tab|step5' --output-on-failure
ctest --test-dir build -L security --output-on-failure
```

Do not encode the current suite count in scripts; use `ctest --test-dir build
-N` when an inventory is needed.

### Real Gecko, GUI and live tests

Tests that start the real Gecko runtime (`--real-*`, `contained`, headless
proxy containment, X11) need a dedicated development runtime
(`DALINIRA_GECKO_DEVELOPMENT_RUNTIME`) and a test-hook build
(`-DDALINIRA_GECKO_TEST_HOOKS=ON`). They run only when authorized, and only
through `scripts/safe-gui-test.sh` with its health, sandbox and network guards.
Existing STOP states are reviewed through that workflow; they are never cleared
just to run a test.

| Tier | How to run | What it does |
|---|---|---|
| Engine-free | the `ctest` command above | Invisible (offscreen or no windows) and light. |
| GUI (label `gui`) | `scripts/safe-gui-test.sh [TEST...]` | Real windows on the desktop display, one test at a time. |
| Contained | `scripts/safe-gui-test.sh --contained TEST` | One real-Gecko test in its private namespace and storage. |
| Manual | `scripts/safe-gui-test.sh --manual TEST` | Window-manager cases: media fullscreen enter/exit. Not a release gate. |
| Live sites | `scripts/safe-gui-test.sh --live TEST` | DuckDuckGo / YouTube, with dedicated profiles. |

A plain `ctest` reports GUI-tier tests as "Skipped". They run through
`scripts/gui-test-gate.sh`, which only starts them with `DALINIRA_GUI_TESTS=1`.
On a desktop, use `safe-gui-test.sh`. The runner:

- refuses virtual displays and GPU override variables;
- runs one test at a time under a hard timeout, and waits for every engine
  process and any crash handling to finish before the next;
- disables core dumps (processing one browser-engine core dump has taken
  systemd-coredump several GB of memory and stalled the desktop). Crashes are
  still logged and detected; `--keep-cores` keeps the dumps for debugging;
- samples CPU, PSS/private memory, engine process and window counts, GPU engine
  time (DRM fdinfo), memory pressure and systemd-coredump once per second
  (`scripts/gui-test-monitor.py`). It writes the samples to
  `build/gui-test-logs/`, prints the peaks, and stops the test at a limit:
  too many web processes, under 1.5 GB available memory, over 3 GB PSS, or
  memory pressure above 20%. A test that legitimately opens several tabs
  declares its own budget in its ctest `ENVIRONMENT`
  (`DALINIRA_GUI_MAX_WEB_PROCESSES`, e.g. `browser-tab-memory-ux`);
- stops at the first failure, crash, kernel GPU/driver error or compositor
  stall report.

On a memory-limited workstation, also cap build parallelism (for example
`cmake --build build -j3`): each C++ compile job of this project can take
1–2 GB. A memory-capped scope fails the build instead of freezing the desktop:
`systemd-run --user --scope -p MemoryMax=6G -p MemorySwapMax=0 cmake --build build -j3`.

## Test categories

- Core/unit: policies, URL security, address resolution, application identity,
  new-tab assets/backgrounds, download models, media routing and platform
  registries.
- Component: vaults, password UI, translation providers, blocker rules,
  Web Audio, song recognition, media downloads, performance settings and tab
  lifecycle managers.
- Integration: BrowserWindow commands, site permissions, menus, session
  restoration, fullscreen, omnibox behavior and the phase 22d browser bridge,
  driven through engine-neutral test views.
- Gecko contract: the adapter's IPC authentication and feature negotiation,
  the host package (no test hooks), cosmetic rules, navigation confirmation
  and the audio boundary, against fixtures or a fake host.
- Security: credential vault, origin canonicalization, private-mode
  boundaries, URL sanitization, encrypted translation secrets, and the
  network-isolated security baselines (`browser-security-baseline-*`).
- Golden/script checks: DALI generation and manifest scripts are invoked by
  their build targets and repository tooling.

## Registered standalone regressions

- `adaptive_audio_dsp_test.cpp` — adaptive audio state and persistence.
- `dalinira_blocker_test.cpp` — blocker policy, UI, rules, element picker
  driver and migrations.
- `blocker_filter_update_test.cpp` — remote filter-list updates against a
  loopback HTTP fixture: validation, ETag/Last-Modified, failures, crash
  recovery and scheduling.
- `blocker_filter_syntax_test.cpp` — `$removeparam`, `$redirect`/`$rewrite`
  and redirect exceptions, `$badfilter`, `$method` and the response-phase rules
  that cannot be enforced, through the shared rule model.
- `internal_tab_test.cpp` — native-tab/session and private-session isolation.
- `new_tab_background_store_test.cpp` — image validation and size limits.
- `translate_service_test.cpp` and `page_translator_engine_test.cpp` —
  provider behavior, vault-backed secrets and local fake replies.
- `performance_settings_test.cpp` — Settings performance controls and keys.
- `tab_audible_and_fullscreen_test.cpp` — audible metadata, hover data and
  fullscreen restoration.
- `tab_manager_test.cpp`, `tab_performance_manager_test.cpp`,
  `tab_scheduler_retry_test.cpp` and `tab_throbber_test.cpp` — ownership,
  cleanup, sleep scheduling and loading lifecycle.
- `yt_dlp_update_manager_test.cpp` — managed-tool updates using two local
  synthetic executables; no GitHub access is performed.

The `yt_dlp_version_fixture.cpp` program and `suggestion_test_transport.h` are
test helpers, not independent suites.

## Isolation and network policy

- CTest fixtures give every test a private HOME/XDG and verify afterwards that
  user data has not changed (`scripts/test_isolation.py`); keep the Landlock and
  namespace isolation intact.
- Put profile storage, vaults, histories, downloads, sessions and QSettings in
  `QTemporaryDir` paths. Set the QSettings format/path before constructing the
  first settings-backed object.
- Real Gecko tests use disposable Gecko profiles only.
- Never read or write the normal DaliNira profile, credential vault or desktop
  settings from a test.
- Use loopback servers, fake `QNetworkAccessManager` replies and checked-in
  fixtures. URLs such as `example.com` used only as values do not perform
  network access.
- Never print credential plaintext, master passwords, device secrets, fill
  tokens, encryption keys or raw private audio in failure diagnostics.

Offscreen widgets are not compositor-mapped. Prefer command results, model
state, signals and explicit hidden state over assuming `isVisible()` is true.
Use signals or bounded event loops for asynchronous behavior; do not add long
arbitrary sleeps.

## Optional sanitizers

GCC and Clang developer builds may opt in without changing normal Release
builds (in a separate, temporary build directory):

```bash
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DDALINIRA_ENABLE_ASAN=ON
```

ASan and UBSan flags apply to DaliNira targets only; the Gecko runtime is not
rebuilt with them. Begin with the engine-free suites. Treat sanitizer runs as a
developer diagnostic, not a mandatory CI gate.

## Manual desktop-only checks

Automation does not reliably prove compositor dialogs, a physical microphone
or system-audio capture, GPU/video decode, Secret Service integration, or live
third-party services. Before a release, limit manual testing to affected gaps:

- invoke Print and Save as PDF from a real desktop dialog and confirm the
  browser remains alive until asynchronous printing completes;
- enter/exit HTML5 fullscreen and capture a visible-page screenshot under the
  desktop compositor;
- perform one real microphone/system-audio recognition attempt when audio code
  changed;
- verify Secret Service unlock/persistence when keyring integration changed.

## Adding a regression

Place a case in the closest existing suite and name the broken contract. Drive
the real command boundary when practical, then assert the expected observable
state and the important negative state (for example, one Ctrl+W activation
reduces the tab count by exactly one). Add a new executable only when the test
has genuinely distinct dependencies or lifecycle requirements.
