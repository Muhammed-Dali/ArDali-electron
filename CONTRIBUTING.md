# Contributing to DaliNira Browser

Thank you for your interest in contributing to DaliNira Browser. This document outlines practical guidelines to help you understand the codebase, build and test changes, and submit high-quality contributions.

---

## 1. Development Environment

DaliNira Browser is a native C++20 desktop browser built on Qt 6, powered by Mozilla Gecko (a separate, sandboxed Gecko host process):

- **Operating System:** Linux (x86_64, Wayland / X11).
- **C++ Standard:** C++20 (`gcc >= 11` or `clang >= 14`).
- **Build System:** CMake 3.20+ with Ninja.
- **Framework:** Qt 6.4+ (Core, Gui, Widgets, PrintSupport, Network, Svg, Concurrent, DBus, Qml for the PAC sandbox helper).
- **Engine:** a dedicated Gecko runtime (`DALINIRA_GECKO_DEVELOPMENT_RUNTIME`, see [docs/BUILDING.md](docs/BUILDING.md)); a system Firefox is not used.
- **Tooling:** Node.js (for DALI DSP JavaScript generation), OpenSSL, libpsl, pkg-config.
- **Optional:** `libsecret-1` (for Linux FreeDesktop Secret Service vault key binding), `ffmpeg` (media downloads/playback), `pulseaudio`/`pipewire-pulse` (Pulse song recognition).

For distribution-specific package installation commands and dependencies, refer to [docs/BUILDING.md](docs/BUILDING.md).

---

## 2. Quick Start: Clone, Build, and Run

```bash
# Clone the repository
git clone https://github.com/Muhammed-Dali/DaliNira-Browser.git
cd DaliNira-Browser

# Point the build at the dedicated Gecko development runtime, then build
# into the single build directory build/.
export DALINIRA_GECKO_DEVELOPMENT_RUNTIME=/absolute/path/to/dedicated/gecko/runtime
./scripts/build-dalinira.sh

# Launch the browser
./build/dalinira-browser
```

Install the dependencies listed in [docs/BUILDING.md](docs/BUILDING.md) first.
After the first build, `./scripts/build-dalinira.sh` rebuilds DaliNira
incrementally, with at most 3 parallel jobs.

To check the Gecko runtime without starting an engine:
```bash
./build/dalinira-browser --check-gecko-runtime
```

---

## 3. Workflow & Contribution Rules

### Keep Changes Focused
- Address **one specific issue or feature per pull request**.
- Avoid massive unrelated refactorings or reformatting lines outside your feature area.
- Do not mix stylistic changes with functional bug fixes.

### Preserve Architecture & Avoid Duplication
- **Do not reinvent existing systems.** Check existing subsystems before implementing new managers:
  - Download handling belongs in `GeneralDownloadManager` / `MediaDownloadService` (`browser/native/downloads/`).
  - History, bookmarks, and site permissions belong in `BrowserProfileService` (`browser/native/core/`).
  - Audio processing belongs in `WebAudioEffectsController` and `EqPresetRepository` (`browser/native/audio/` and `browser/native/eq/`).
  - Passwords belong in `CredentialVaultManager` and `CredentialAutofillController` (`browser/native/passwords/`).
- Refer to [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) to understand current ownership and lifecycles.

### Code Style & Conventions
- **C++ Standard:** Modern C++20 with standard RAII idiom.
- **Indentation:** 2 spaces, no tabs.
- **Qt Conventions:** Use `QStringLiteral`, `QLatin1String`, `QLatin1Char`, and `QPointer` for safe widget/page tracking.
- **Naming:** CamelCase for classes (`BrowserWindow`, `CredentialVault`), lowerCamelCase for methods (`addNewTab()`, `canonicalHttpsOrigin()`), trailing underscore for private members (`view_`, `vaultManager_`).
- **No Sensitive Logging:** Never write passwords, master passwords, crypto keys, device secrets, fill tokens, or raw microphone data to logs, stderr, stdout, or crash dumps.

---

## 4. Testing Your Changes

Every change must be validated against automated tests before opening a pull request.

### Targeted Testing
While developing, run only the targeted test executable for the affected subsystem:
```bash
# Example: Running password manager tests
./build/dalinira-browser-credential-vault-test

# Example: Running download manager tests
./build/dalinira-browser-general-download-manager-test
```

CTest regexes and labels are also available, for example `ctest --test-dir
build -L security --output-on-failure` and `ctest --test-dir build -R
'tab|step5' --output-on-failure`. Tests must use temporary settings/profile
paths and deterministic local fixtures; they must never modify a contributor's
normal DaliNira profile or require public internet access.

### Engine-free CTest Suite
Before submitting, run the engine-free suite (no display, no network, no Gecko
session; see [docs/TESTING.md](docs/TESTING.md) for the real-Gecko tiers, which
run only through `scripts/safe-gui-test.sh`):
```bash
ctest --test-dir build --output-on-failure -LE 'gui|live' \
  -E 'real-|contained|-headless|socks|developer-picker|x11|^browser-gecko-host$|tabmove|local-media-delivery|settings-opening|focus-handoff|newtab-security'
```
All registered test suites must pass. For detailed testing practices, CI headless environments, and test categories, read [docs/TESTING.md](docs/TESTING.md).

---

## 5. Security-Sensitive Areas

Changes to the following subsystems receive heightened security scrutiny:

1. **Password Manager & Vault (`browser/native/passwords/`):**
   - Must never weaken AES-256-GCM encryption or PBKDF2-HMAC-SHA256 (600k) key derivation.
   - Master wrap keys must use `DeviceKeyring` binding when available.
   - Passwords in memory must be wiped with `CredentialSecret::wipe()` immediately after use.
   - Never persist plaintext passwords to disk or temporary files.
2. **Gecko Host & Page Access (`browser/native/engine/gecko/`, `browser/resources/gecko-host/`):**
   - Pages are reached only through DaliNira's fixed actors; never add a general script-execution command.
   - IPC messages are accepted only after token authentication; a page-chosen value must never end or redirect the IPC session.
   - Never lower Gecko's content sandbox level or widen the host's environment allow-list.
   - Any future login-form filling must require a verified, single-use user action and an exact canonical origin match (`https://` only, never `http://`).
3. **Private Browsing Isolation:**
   - Private windows must use ephemeral, isolated directories for storage.
   - Normal profile data (history, bookmarks, persistent passwords) must never leak into or out of a private browsing session.
4. **Engine View Lifetime:**
   - A `GeckoEngineView` and its host-side tab end asynchronously. Use `QPointer` guards and never dereference a view in a deferred callback or IPC reply without checking it.

---

## 6. Reporting Issues

### Bug Reports
When submitting a bug report via [GitHub Issues](https://github.com/Muhammed-Dali/DaliNira-Browser/issues), please include:
- Exact DaliNira Browser version / Git commit hash.
- Linux distribution, desktop environment (KDE Plasma, GNOME, etc.), and display server (Wayland / X11).
- Clear, numbered reproduction steps.
- Expected behavior vs actual behavior observed.
- Relevant terminal logs (with all personal information and credentials redacted).

### Performance Reports
For reporting performance issues (CPU spikes, memory leaks, GPU frame drops):
- Hardware specs (CPU, RAM, GPU, graphics driver).
- Measurement method (e.g. `htop`, `ps`, `nvidia-smi`, `radeontop`).
- Specific URLs or workloads where the issue occurs.
