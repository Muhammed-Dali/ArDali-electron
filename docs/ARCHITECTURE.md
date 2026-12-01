# DaliNira Browser Architecture Guide

This document describes the software architecture, component relationships, lifecycle ownership, and security models of DaliNira Browser.

---

## 1. System Overview

DaliNira Browser is an independent desktop web browser built with **C++20** and **Qt 6**. **Mozilla Gecko**, the engine of Firefox, is its only browser engine: web content runs in a separate, sandboxed Gecko host process that DaliNira's Qt interface embeds and drives over an authenticated local IPC channel. Around it, DaliNira adds native C++ subsystems: an adaptive parallel download engine, a studio-grade 32-band Web Audio DSP equalizer, an encrypted zero-cloud credential vault, an ad/tracker privacy shield, and real-time audio recognition.

```mermaid
graph TD
    Main[main.cpp: Application Entry] --> Init[Early Memory & GPU Init]
    Init --> App[QApplication & LanguageManager]
    App --> BPS[BrowserProfileService\nProfile-Wide State & Services]
    App --> SS[SessionStore\ntabs.session.json]
    App --> TM[TabManager\nTab State & Scheduler]
    App --> Audio[WebAudioEffectsController\n& EqPresetRepository]
    App --> Pulse[SongRecognitionService\n& SongFinderSettings]
    App --> Media[MediaDownloadService\n& GeneralDownloadManager]

    BPS --> Services[BrowserServices Bundle]
    SS --> Services
    TM --> Services
    Audio --> Services
    Pulse --> Services
    Media --> Services

    Services --> BW[BrowserWindow\nDesktop Window & UI Frame]
    BW --> TabStrip[Desktop Tab Strip & TabDragController]
    BW --> Omni[Smart Omnibox & Candidate Resolver]
    BW --> Tabs[Tab Instances: GeckoEngineView / Native Pages]
    Tabs --> Host[Gecko host process\nfixed actors, authenticated IPC]

    Tabs --> ExtPages[Web Content: HTTPS / HTTP]
    Tabs --> NativePages[Native dalinira:// Pages:\nsettings, passwords, downloads, etc.]
    Tabs --> NewTab[New Tab: about:dalinira-newtab\nGeckoNewTabController]
```

---

## 2. Startup Sequence (`browser/native/main.cpp`)

Application initialization follows a strict order so that the display, the Gecko runtime and the security schemes are settled before any Gecko process starts:

1. **Display plan:** Chooses the Qt platform (X11, or XWayland on Wayland sessions) that the Gecko X11 embedder needs (`engine/display_platform.cpp`), and refuses an unsupported display instead of forcing one.
2. **Gecko runtime validation (`GeckoRuntime::validate`):** Checks the dedicated runtime (trusted paths, version, required host files, update policy). Without a usable runtime DaliNira stops with a clear message: there is no other engine to fall back to.
3. **Retired engine choice:** A stored Chromium/WebKit choice from older releases is retired once, and that workspace's New Tab and interface data seed Gecko's (`core/retired_engine_migration.cpp`, copy-only).
4. **GIO proxy resolver:** DaliNira's own GIO network paths answer from its proxy decision (`core/gio_proxy_resolver.cpp`).
5. **GUI Application Construction:** Instantiates `QApplication`, applies application identity metadata, sets application version, and initializes `LanguageManager`.
6. **Theme & Palette:** Sets Qt `Fusion` style with an audiophile-dark palette (`#202124` background, `#18191c` base).
7. **Policy Loading:** Loads `browser_policy.json` (defining navigation restrictions, popup rules, and download policies).
8. **Core Services Instantiation:**
   - `BrowserProfileService`: Manages bookmarks, history, site permissions, and the ad blocker.
   - `GeckoBackend`: Starts and supervises the Gecko host (`engine/gecko/`): launch, IPC readiness handshake, feature negotiation, content-crash recovery and clean shutdown.
   - `TabManager`: Tracks active/dormant tabs, discard/restore policies, and memory pressure.
   - `SessionStore`: Loads and saves tab state to `tabs.session.json`.
   - `WebAudioEffectsController` & `EqPresetRepository`: Prepares Web Audio DSP graphs and 1,757 AutoEQ curves.
   - `SongRecognitionService`: Initializes Pulse audio capture and Shazam fingerprinting.
   - `MediaDownloadService`: Prepares download engines and local media management.
9. **Window Construction & Session Restore:** Creates the primary `BrowserWindow(services)`, restores geometry from `QSettings`, restores saved tabs if enabled, and connects `QCoreApplication::aboutToQuit` for atomic session saving.

---

## 3. Major Subsystems & Directory Layout

### Core Foundation (`browser/native/core/`)
- `application_identity.h/.cpp`: Application branding, user-agent formatting, and desktop window class naming (`StartupWMClass=DaliNiraBrowser`).
- `browser_profile_service.h/.cpp`: Profile-level owner of browsing data (history SQLite, bookmarks JSON, site permissions JSON, search engine providers).
- `address_input_resolver.h/.cpp`: Omnibox parser classifying user input as URL, search query, or internal scheme.

### Desktop Tabs & Windowing (`browser/native/desktop_tabs/` & `browser_window.cpp`)
- `browser_window.h/.cpp`: Primary desktop frame owning the toolbar, tab strip, omnibox, bookmark bar, status overlays, and tab views.
- `browser_window_menus.cpp`: Native menus (main menu, history menu, downloads menu, tab and bookmark context menus).
- `browser_window_page_actions.cpp`: Page-level action coordination (find bar, print/PDF, screenshot capture, Reader Mode).
- `tab_drag_controller.h/.cpp`: Tab drag-and-drop controller supporting tab reordering, detaching into new windows, and cross-window tab transfers.
- `tab_hover_card.h/.cpp`: Memory-aware tab preview cards displaying page title, domain, memory consumption, and audio state.
- `tab_manager.h/.cpp`: Tab lifecycle coordinator implementing memory pressure monitoring and background tab discard/reload.

### Browser Settings (`browser/native/settings/`)
- `settings_page.h/.cpp`: Primary settings shell, categories navigation, and base configuration sections.
- `settings_ui_helpers.h`: Shared UI construction components, design cards, and section builders.
- `settings_content_section.cpp`: Content, font, and zoom configuration section.
- `settings_languages_section.cpp`: Multi-language selection, preferred order, and spell check dialogs.
- `settings_performance_section.cpp`: Memory saver, battery saver, and background tab throttling controls.
- `settings_privacy_section.cpp`: Enhanced tracking protection, ad blocker levels, and site permission subpages.

### Password Manager & Vault (`browser/native/passwords/`)
- `credential_vault.h/.cpp`: AES-256-GCM encrypted vault record management (Schema v3) with PBKDF2-HMAC-SHA256 (600,000 iterations).
- `credential_vault_manager.h/.cpp`: Multi-vault disk coordinator managing atomic writes via `QSaveFile`, backup rotations (`.bak`), tamper detection, and auto-lock timers.
- `device_keyring.h/.cpp`: Linux FreeDesktop Secret Service (`org.freedesktop.secrets` / `libsecret-1`) integration binding vault wrap keys to local machine session credentials.
- Login-form filling and saving into pages is **not available yet**: the Gecko host has no login-form actor (Main menu → Fill password is visible and disabled).
- `password_manager_page.h/.cpp`: Native Qt UI (`dalinira://passwords`) for searching, editing, copying, revealing, importing, and deleting credentials.

### Audio DSP & AutoEQ (`browser/native/audio/` & `browser/native/eq/`)
- `web_audio_effects_controller.h/.cpp`: Injects DALI Web Audio DSP nodes into media-playing pages: 32-band peaking equalizer, compressor, limiter, stereo widener, reverb, and noise gate.
- `eq_preset_repository.h/.cpp`: High-performance JSON parser loading and caching 1,757 factory-calibrated AutoEQ headphone profiles.
- `eq_preset_page.h/.cpp`: Native UI (`dalinira://eq-presets`) for searching, auditioning, and applying headphone compensation profiles.

### Music Recognition / Pulse (`browser/native/pulse/`)
- `song_recognition_service.h/.cpp`: Captures live 16 kHz mono audio via PulseAudio/PipeWire monitor sources or ALSA microphones, computes audio fingerprints, and matches tracks via Shazam API.
- `song_finder_page.h/.cpp`: Native interface (`dalinira://pulse` or `dalinira://listen`) with spectrum visualizer and recognition history.

### Downloads Engine (`browser/native/downloads/`)
- `general_download_manager.h/.cpp`: Segmented parallel HTTP/HTTPS downloader dynamically scaling from 1 to 2, 4, or 8 connections with chunk pre-allocation, work-stealing, and resume capabilities.
- `media_download_service.h/.cpp`: Bounded `QProcess` wrapper executing `yt-dlp` and `ffmpeg` for media stream extraction, transcoding, and tagging.
- `local_media_player_page.h/.cpp`: Native internal media player (`dalinira://player`) routing downloaded files through the DALI audio DSP suite.

### Content blocking and site protection
- The native DaliNira filter engine (`browser/native/blocker/`) and its rulesets were removed in 9.0.0.
- uBlock Origin is bundled with the Gecko host (`browser/resources/gecko-host/distribution/extensions/`); the Gecko session installs and exposes it (`engine/gecko/gecko_session.*`).
- Gecko's Enhanced Tracking Protection, HTTPS-Only Mode, fingerprinting resistance and cookie policy are configured from DaliNira's privacy settings (`core/privacy_defaults.h`, `core/browser_profile_service.*`).
- `core/site_protection_service.h/.cpp`: per-request navigation decisions in DaliNira (tracking-parameter stripping, HTTPS upgrade fallback, per-site script policy); `core/adult_content_protection.*` holds the optional adult-content domain list.

### Internationalization (`browser/native/i18n/`)
- `language_manager.h/.cpp`: Central language manager supporting Turkish, English, and Arabic, runtime UI translation switching, locale detection, and RTL layout direction.

---

## 4. Ownership & Lifetime Model

Understanding which component owns what resource prevents memory leaks, dangling pointers, and crashes:

| Resource | Primary Owner | Lifetime Scope | Cleanup Trigger |
| -------- | ------------- | -------------- | --------------- |
| `QApplication` | `main.cpp` | Entire application run | Program exit |
| `BrowserProfileService` | `main.cpp` | Application lifetime | Destroyed after all windows close |
| Gecko host process + IPC server | `GeckoBackend` | Application lifetime | Clean shutdown on quit |
| Gecko profile (Normal) | `GeckoBackend` (`<AppData>/gecko/profile`) | Persistent | User data clearing |
| Gecko private profile | Private `BrowserWindow` | Window lifetime | Discarded when the private window closes |
| `BrowserWindow` | Window heap / Qt parent | Window lifetime | `close()` / user closes window |
| `GeckoEngineView` (Tab) | `BrowserWindow` (`tabs_`) | Tab lifetime | Tab close / window close |
| Native Pages (`SettingsPage`, etc.) | `BrowserWindow` (`tabs_`) | Tab lifetime | Tab close / window close |
| `CredentialVaultManager` | Password manager page / profile | Profile lifetime | Auto-lock timer / explicit lock |
| `SessionStore` | `main.cpp` | Application lifetime | Written on `aboutToQuit` or periodic save |
| Download Jobs | `GeneralDownloadManager` | Persisted to disk | Finished, cancelled, or cleared by user |

### Tab Lifecycle
1. **Creation:** `BrowserWindow::addNewTab(url)` allocates a tab record, asks the Gecko host for a view (`GeckoEngineView`), hooks navigation signals, attaches the audio controller, and inserts a tab button.
2. **Active State:** The active tab's Gecko surface is shown in the central layout stack. Background tabs stay loaded until the sleep policy applies.
3. **Sleep / Memory Pressure:** `TabPerformanceManager` puts background tabs into light sleep (frozen) and full sleep (discarded) to free memory while retaining their URL, title, and state.
4. **Restoration:** Clicking a discarded tab instantly recreates the view and reloads the saved state.
5. **Destruction:** Closing a tab triggers `BrowserWindow::closeTab()`, which:
   - Detaches audio effects and song recognition observers.
   - Removes the tab button and calls `deleteLater()` on the view.

---

## 5. Source Map: "Where Do I Change X?"

Use this practical directory and file reference to quickly find the code responsible for a specific feature:

| Task | Primary Files to Edit |
| ---- | --------------------- |
| **Change tab behavior, layout, or dragging** | `browser/native/desktop_tabs/`, `browser/native/browser_window.cpp` (`addNewTab`, `closeTab`, `moveTab`) |
| **Change browser settings or preferences** | `browser/native/settings/` (`settings_page.cpp`, `settings_privacy_section.cpp`, `settings_languages_section.cpp`, `settings_performance_section.cpp`, `settings_content_section.cpp`) |
| **Change bookmarks or history handling** | `browser/native/core/browser_profile_service.cpp`, `browser/native/core/browser_profile_service.h` |
| **Change password manager or vault** | `browser/native/passwords/credential_vault_manager.cpp`, `password_manager_page.cpp` |
| **Change device keyring / OS secret integration** | `browser/native/passwords/device_keyring.cpp`, `browser/native/passwords/device_keyring.h` |
| **Change music recognition / Pulse** | `browser/native/pulse/song_recognition_service.cpp`, `browser/native/pulse/song_finder_page.cpp` |
| **Change download engine or media downloads** | `browser/native/downloads/general_download_manager.cpp`, `browser/native/downloads/media_download_service.cpp` |
| **Change Web Audio DSP, equalizer, or AutoEQ** | `browser/native/audio/web_audio_effects_controller.cpp`, `browser/native/eq/eq_preset_repository.cpp`, `browser/dali/` |
| **Change ad and tracker blocking** | `browser/native/core/site_protection_service.cpp`, `browser/native/core/privacy_defaults.h`, `browser/native/engine/gecko/gecko_session.cpp` (bundled uBlock Origin) |
| **Change internal `dalinira://` pages** | `browser/native/browser_window.cpp` (`showSettings`, `showPasswords`, etc.), `browser/native/newtab/` |
| **Change the Gecko host, IPC or actors** | `browser/native/engine/gecko/`, `browser/resources/gecko-host/` |
| **Change session restore behavior** | `browser/native/session/session_store.cpp`, `browser/native/browser_window.cpp` (`saveSessionNow`, `restoreSession`) |
| **Change language, translations, or RTL support** | `browser/native/i18n/language_manager.cpp`, `i18n/` catalogs |
| **Change Omnibox search suggestions or candidate ranking** | `browser/native/core/address_input_resolver.cpp`, `browser/native/browser_window.cpp` |

---

## 6. Internal `dalinira://` Page Mechanism

DaliNira routes internal URLs through two distinct mechanisms:

### 1. Native Qt Widget Pages (Maximum Security)
Pages containing sensitive settings or media playback controls are implemented as **native C++ `QWidget`s** rather than web pages:
- `dalinira://settings` -> `SettingsPage`
- `dalinira://passwords` -> `PasswordManagerPage`
- `dalinira://downloads` -> `MediaDownloadsPage`
- `dalinira://audio-effects` -> `WebAudioEffectsPanel`
- `dalinira://eq-presets` -> `EqPresetPage`
- `dalinira://pulse` / `dalinira://listen` -> `SongFinderPage`
- `dalinira://player` -> `LocalMediaPlayerPage`

**Security Benefit:** Web content runs in Gecko's sandboxed content processes and has no access to native widget internals, preventing DOM-based privilege escalation or cross-origin attacks against browser configuration.

### 2. The New Tab page (`about:dalinira-newtab`)
The New Tab page is a Gecko page served by the host (`NewTabAbout.sys.mjs` and the `DaliNiraNewTab` actors), with its data supplied by `GeckoNewTabController`:
- Its HTML, CSS and JS are bundled in `browser/native/newtab/new_tab_html.cpp`.
- Search and tile actions are messages to DaliNira through the fixed New Tab actor; the page cannot run arbitrary commands.

---

## 7. Settings Storage Architecture

DaliNira Browser segregates user configuration based on sensitivity:

1. **`QSettings` (Standard Desktop INI / Config):**
   - Location: `~/.config/DaliNira/` or `~/.config/DaliNiraBrowser/`.
   - Stores non-sensitive window/application preferences: window geometry, default browser prompts, language preference, theme, search engine selection.
2. **Profile Application Data Directory (`~/.local/share/DaliNira/DaliNiraBrowser/`):**
   - Resolved via `QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)`.
   - `browser-preferences.ini`: Profile preferences, browsing history (`history/entries`, `history/frequentSites`), bookmarks (`bookmarks/items`), content settings, and origin permissions (`permissions/*`).
   - `tabs.session.json`: Window and tab state for session restore (v1 schema with active index, title, URL, pin state).
   - `gecko/profile/`: the persistent Gecko profile (cookies, storage, HTTP cache); `gecko/runtime/` holds per-run host files.
   - `downloads.json`: Active and completed download job metadata.
3. **Encrypted Vault Storage (`vaults/`):**
   - Multi-vault encrypted records restricted to owner-only permissions (`0600`).
   - Encrypted with AES-256-GCM and PBKDF2 key derivation. Never written in plaintext.

---

## 8. Private Browsing Architecture

Private browsing (Incognito / Off-the-Record) is strictly enforced:
- **Dedicated private Gecko profile:** A private window opens only when the host negotiated real private browsing (`EngineCapability::PrivateProfile`); otherwise DaliNira refuses it.
- **Ephemeral Storage:** An isolated temporary directory is provisioned at window startup and recursively wiped upon window close.
- **Zero Disk Persistence:** History is disabled, cookies and cache are held in memory only, and passwords are never automatically saved to the persistent profile vault.
- **Visual Distinction:** Window frames and new tab pages display an incognito badge and notice.

---

## 9. Gecko Host Architecture & Development Rules

DaliNira's Gecko integration lives in `browser/native/engine/gecko/` (Qt side) and `browser/resources/gecko-host/` (the host application the Gecko runtime runs):

1. **Separate host process:** `GeckoHostProcess` starts the dedicated Gecko runtime with DaliNira's host application and a profile directory (persistent, or a disposable per-run profile for tests).
2. **Authenticated local IPC:** `GeckoIpcServer` listens on a user-only local socket; the host proves itself with a random per-run token before any other message is accepted.
3. **Feature negotiation:** The host's `hello` lists its protocol versions and features; DaliNira enables a capability (private windows, page tools, translation, ...) only when it was negotiated, and shows unsupported controls disabled.
4. **Fixed actors, no arbitrary script:** Pages are reached only through DaliNira's fixed JSWindowActors (New Tab, context menu, picker, cosmetics, media, fullscreen, page operations). There is no general `runJavaScript`; a page-chosen URL can never end the IPC session.
5. **Sandboxing:** Gecko's own Linux content sandbox is enforced (`security.sandbox.content.level` 6 in `dng-host.js`); never lower it to make a runtime start.
6. **Lifecycle:** A crashed content process marks only its own tabs as crashed, and they can be recovered (`recover_tab`); an unexpected host exit is detected and reported; quitting shuts the host down cleanly.
7. **Testing:** Engine-free tests validate the IPC contract with a fake host; they are not real-engine verification. Real Gecko, GUI and live-network tests run only through `scripts/safe-gui-test.sh` with the health/sandbox guards, and only when authorized.
