<p align="center">
  <img src="docs/images/dalinira-icon.png" width="192" height="192" alt="DaliNira Browser logo">
</p>

<h1 align="center">DaliNira Browser</h1>

<p align="center">
  A native Linux desktop browser built on Mozilla Gecko, with built-in content blocking,
  a local password vault, isolated Tor tabs and installable web apps.
</p>

<p align="center">
  <a href="https://github.com/Muhammed-Dali/DaliNira-Browser/releases/latest"><img src="https://img.shields.io/github/v/release/Muhammed-Dali/DaliNira-Browser?style=flat-square&color=007ACC&label=release" alt="Latest release"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0--only-success.svg?style=flat-square" alt="License GPL-3.0-only"></a>
  <img src="https://img.shields.io/badge/platform-Linux%20x86__64-FCC624.svg?style=flat-square&logo=linux&logoColor=black" alt="Platform: Linux x86_64">
  <img src="https://img.shields.io/badge/engine-Mozilla%20Gecko-E66000.svg?style=flat-square&logo=firefoxbrowser&logoColor=white" alt="Engine: Mozilla Gecko">
  <img src="https://img.shields.io/badge/Qt-6-41CD52.svg?style=flat-square&logo=qt" alt="Qt 6">
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C.svg?style=flat-square&logo=c%2B%2B" alt="C++20">
</p>

<p align="center">
  <a href="https://github.com/Muhammed-Dali/DaliNira-Browser/releases">Releases</a> ·
  <a href="https://muhammed-dali.github.io/DaliNira-Browser/">Website</a> ·
  <a href="https://github.com/Muhammed-Dali/DaliNira-Browser/releases/latest">Release notes</a> ·
  <a href="CHANGELOG.md">Changelog</a>
</p>

<p align="center">
  <img src="docs/images/dalinira-new-tab.png" width="100%" alt="DaliNira Browser New Tab page with the search box, shortcuts, analog clock and toolbar">
</p>

## What is DaliNira?

DaliNira is an independent desktop browser for Linux, written in C++20 and Qt 6.
Web pages are rendered by **Mozilla Gecko**, which runs in a dedicated,
sandboxed host process. The native Qt interface around it provides tabs,
settings, downloads, a password vault, content blocking, audio tools and
installable web apps. There is no account and no built-in telemetry; your data
stays in your profile on your computer.

DaliNira uses Gecko as its only engine. The Chromium (QtWebEngine) and
WebKitGTK engines of earlier releases have been removed.

## Highlights

- **Gecko-only browser:** one engine, a dedicated Gecko host and fixed native actors.
- **Native Wayland presentation** with an X11 fallback.
- **Smart Quick Access** for installed web apps: a curved shortcut ring with
  downloads, Pulse, sound effects, settings and platform switching.
- **Installable web apps** with their own window, icon and taskbar identity.
- **Isolated Tor tabs** with a bundled C Tor runtime.
- **uBlock Origin** bundled for ad and tracker blocking, with Gecko's Enhanced
  Tracking Protection in Strict mode by default.
- **Lang Password**, the local password vault, with a recovery key.

Release details are in
[GitHub Releases](https://github.com/Muhammed-Dali/DaliNira-Browser/releases/latest)
and the [changelog](CHANGELOG.md).

## Engine and display

### Mozilla Gecko

The Qt interface talks to a dedicated Gecko host over an authenticated local
IPC connection. Page operations go through fixed, reviewed actors; DaliNira does
not evaluate arbitrary privileged scripts in pages. Gecko's own content
sandbox stays enabled. At startup DaliNira validates the dedicated Gecko
runtime (trusted paths, version, host files and update policy) and reports a
failed validation instead of starting. `dalinira-browser --check-gecko-runtime`
runs these checks without starting an engine.

### Native Wayland, X11 fallback and GPU presentation

- **Native Wayland:** when the nested compositor is built and a Wayland display
  is available, DaliNira selects Qt's Wayland platform automatically and
  presents Gecko pages as native surfaces inside the Qt window. The build
  requires Qt 6.5+ with Wayland compositor and private development components,
  wayland-server 1.26+ and the required protocols.
- **X11 fallback:** a build without native Wayland uses Qt's XCB platform on
  native X11 or XWayland. The Debian 12 portable build and the two Arch binary
  channels that reuse it inherit this build limitation. The stock Debian 12
  and Ubuntu 24.04 build environments do not meet the native Wayland build
  requirements. Fedora and Arch source builds can enable it when their
  toolchain meets those requirements. `DALINIRA_NATIVE_WAYLAND=0` selects the
  X11 path explicitly.
- **GPU presentation:** native Wayland can use DMA-BUF on compatible setups
  with a GPU-enabled build (`-DDALINIRA_NATIVE_WAYLAND_GPU=ON`) and
  `DALINIRA_NATIVE_WAYLAND_GPU=1` at runtime. Other native Wayland setups use
  shared memory. Tor tabs keep their separate Gecko host and display isolation.

## Smart Quick Access and web apps

<p align="center">
  <img src="docs/images/smart-quick-access-icon.png" width="94" alt="The Smart Quick Access button: a round DaliNira-branded button on the edge of a web app window">
</p>

<p align="center">
  <img src="docs/images/smart-quick-access-youtube.png" width="100%" alt="A YouTube web app window with the Smart Quick Access ring open: downloads, sound effects, Pulse, YouTube and settings">
</p>

### Installable web apps

Sites that offer a web app manifest, such as YouTube, can be installed from
the address bar. An installed app opens in its own window without tabs or an
address bar and gets a launcher in the desktop menu. Installed apps are
managed under **Settings → Web apps**.

### Smart Quick Access

A small DaliNira button waits on the edge of a web app window. It appears when
the pointer comes near and opens a curved ring of shortcuts with one click.

- **Animated circular shortcut carousel:** a DaliNira-branded ring that follows
  the window edge, can be dragged along it and turns to show more shortcuts
  than fit at once.
- **Platform shortcuts:** add installed web apps to the ring.
- **Single-window platform switching:** every platform opens in the same app
  window. Each one keeps its own page and history, so switching back returns
  to where you left off.
- **Intelligent media-aware switching:** when you move from one media platform
  to another, the platform you leave is paused, so two sources never play at
  once.
- **Integrated media downloads:** download the video or audio you are watching.
- **Pulse song recognition:** identify the song that is playing.
- **Live audio effects and equalizer:** apply effects to the app's media while
  it plays.
- **In-window feature and settings panels:** downloads, Pulse, sound effects
  and DaliNira's settings open as panels over the page, inside the app window.
  The page keeps playing underneath and the back button returns to it.
- **Dynamic taskbar identity:** each web app appears in the taskbar with its own
  name and icon, grouped separately from the browser (Wayland app ID and X11
  window class).

The ring's items, their order, its edge, its gesture and its auto-hide timing
are configured under **Settings → Web apps → Quick Access**.

## Security and privacy

<p align="center">
  <img src="browser/assets/side-widget-icons/lang-password.png" width="96" alt="DaliNira security shield">
</p>

### Content blocking

- **uBlock Origin:** uBlock Origin 1.76.4 is bundled with the Gecko host as an
  extension. It blocks ads and trackers with its own filter lists and is
  opened from the toolbar, like in Firefox.
- **Enhanced Tracking Protection:** Gecko's tracking protection runs in Strict
  mode by default and blocks trackers, cross-site cookies, fingerprinters and
  cryptominers. It can be set to Standard or Custom.
- **Adult content protection:** an optional domain list that blocks pages
  classified as adult content.

DaliNira no longer includes the native filter engine of earlier releases;
ad and tracker blocking is provided by uBlock Origin and Gecko's
tracking protection.

### Privacy protections

- **Tracking-parameter stripping:** parameters such as `utm_*`, `fbclid` and
  `gclid` are removed from URLs.
- **Fingerprinting resistance:** an optional Strict Fingerprinting Resistance
  mode, with a bundled standard font set so installed fonts do not identify
  the system.
- **HTTPS-Only Mode** for all windows or private windows only (off by default).
- **Secure DNS:** optional DNS over HTTPS with preset or custom resolvers.
- **Global Privacy Control:** the `Sec-GPC` signal.
- **Cookie and site controls:** third-party cookies are blocked by default,
  insecure (mixed) content is blocked, and per-site permissions and site data
  can be managed.
- **Private windows** use a separate profile that is not written to disk.

### Lang Password

Lang Password is an opt-in local password vault (`dalinira://passwords`).
Records are encrypted with AES-256-GCM using a PBKDF2-HMAC-SHA256 key
(600,000 iterations), and the wrap key can be bound to the desktop keyring
(Secret Service). A one-time recovery key restores access if the master
password is forgotten. The vault is never synchronized to a server. Filling
saved logins into Gecko pages is not available yet.

### Tor network integration

<p align="center">
  <img src="docs/images/dalinira-tor-tab.png" width="100%" alt="A DaliNira Tor tab connected to the Tor network, with the isolation banner and DuckDuckGo search">
</p>

DaliNira can open **Tor tabs** that route their traffic through a bundled C Tor
client:

- Tor tabs use a separate Gecko host and profile, isolated from the normal
  profile and from the Lang Password vault.
- The Tor Gecko host runs in a bubblewrap jail without direct network access.
  It can only reach Tor's SOCKS5 Unix socket; host D-Bus, `/run/user`, `/home`
  and the system resolver are hidden from it.
- **New Identity** stops the Tor Gecko host, wipes its temporary profile,
  requests new Tor circuits and starts a fresh session.
- The bundled `tor` binary is checked against the SHA-256 in its shipped
  manifest before it runs.

Tor tabs are **not** Tor Browser and do not provide Tor Browser-equivalent
anonymity: DaliNira does not ship Tor Browser's patches and anti-fingerprinting
uniformity. The Tor tab banner states this as well. Use Tor Browser when you
need its protections.

See [SECURITY.md](SECURITY.md) for the security model and how to report
vulnerabilities.

## Features

### Browser customization

- **Layouts:** classic tabs, vertical side tabs on the left or right, or a
  floating sidebar, with optional auto-hiding.
- **Themes and appearance:** light, dark or system theme, and a customizable
  New Tab page with backgrounds, shortcuts and an analog clock.
- **Bookmarks bar:** several visibility modes, including a floating bar.
- **Keyboard shortcuts:** customizable bindings with conflict detection and
  reset (**Settings → Keyboard Shortcuts**).
- **Tab sleeping:** inactive tabs sleep in two stages to save memory; tabs with
  unsaved form input are never released automatically.

### Downloads, media and audio

- **Downloads:** segmented parallel downloads with resume and retries, plus
  media analysis and downloads for supported sites (`dalinira://downloads`).
  Media downloads use `yt-dlp` and `ffmpeg` when they are installed.
- **Audio effects:** a 32-band equalizer, compressor, limiter, stereo widener,
  reverb and AutoEQ headphone presets, applied to web media on supported sites
  (`dalinira://audio-effects`).
- **Pulse:** identifies the song playing on your computer. Pulse builds an audio
  fingerprint locally and sends only that fingerprint to Shazam's recognition
  service.

### Translation, find and page tools

- **Page translation** with Google, Google Cloud, DeepL and LibreTranslate.
- **Find in page** (**Ctrl+F**), printing and saving pages.

### Settings and languages

All settings are on one page (`dalinira://settings`). The interface is
available in English, Turkish, Arabic and French, and the language can be
changed without restarting. On first launch, onboarding walks through the
language, layout, theme, search engine, privacy options and importing data from
other browsers.

## Installation

DaliNira packages target Linux x86_64. Open the latest published DaliNira
Browser release on [GitHub Releases][browser-releases] and choose the asset
for your distribution. Gecko runtime releases provide engine files for
packaging and development.

For Debian, Ubuntu and Fedora, place the selected package in a separate
download directory and run the matching command from that directory. Download
`SHA256SUMS-native-packages` from the same release to verify the package:

```bash
sha256sum --ignore-missing --check SHA256SUMS-native-packages
```

### Debian 12

Download the DEB ending in `.debian12_amd64.deb`.

```bash
sudo apt install ./dalinira-browser_*.debian12_amd64.deb
```

### Ubuntu 24.04 LTS

Download the DEB ending in `.ubuntu2404_amd64.deb`.

```bash
sudo apt install ./dalinira-browser_*.ubuntu2404_amd64.deb
```

### Fedora

Download the x86_64 RPM whose `fc` suffix matches your Fedora version.

```bash
sudo dnf install ./dalinira-browser-*.fc*.x86_64.rpm
```

### Arch Linux, CachyOS, EndeavourOS and Manjaro

The project's [signed pacman repository][pacman-install] distributes
`dalinira`. Your distribution's repositories must provide its runtime
dependencies. Use either this repository or the AUR package below for a
given installation.

Download the signing key and verify its full primary fingerprint before
adding it to the pacman keyring.

```bash
curl -fsSLo dalinira.gpg https://muhammed-dali.github.io/DaliNira-Browser/dalinira.gpg &&
  test "$(gpg --batch --with-colons --show-keys ./dalinira.gpg |
    awk -F: '$1 == "pub" { primary = 1 } $1 == "fpr" && primary { print $10; primary = 0 }')" = \
    BC741FD0AC804351B0DDBB86FDFEC60C11202588 &&
  sudo pacman-key --add ./dalinira.gpg &&
  sudo pacman-key --lsign-key BC741FD0AC804351B0DDBB86FDFEC60C11202588
```

Use `sudoedit /etc/pacman.conf` to add the following block once, or check
the existing block against the [published configuration][pacman-config].

```ini
[dalinira]
SigLevel = Required DatabaseOptional
Server = https://muhammed-dali.github.io/DaliNira-Browser/x86_64
```

Synchronize the package databases, upgrade the system and install the package.
After the first install, normal full system upgrades update it.

```bash
sudo pacman -Syu dalinira/dalinira
# Subsequent updates
sudo pacman -Syu
```

### AUR

Install [`dalinira-bin`][aur-package] with one of these helpers.

```bash
yay -S dalinira-bin
```

```bash
paru -S dalinira-bin
```

The merge request for the older AUR `dalinira` entry is pending. To move from that
entry or switch from the signed repository, explicitly install `dalinira-bin`
and review the package manager's conflict-removal prompt. Users staying on the
signed repository continue receiving updates under the existing `dalinira` name.

### Portable Linux

Download the browser archive ending in `-linux-x86_64.tar.zst` and
`SHA256SUMS` from the same [GitHub release][browser-releases]. For an archive
with bundled Gecko, keep the extracted directory tree together and run the
following from the download directory. The archive uses the host's runtime
dependencies. For older archives that use a fixed `/usr` prefix, follow the
installation instructions shipped with that release.

```bash
read -r -p 'Downloaded archive filename: ' archive &&
  awk -v archive="$archive" '$2 == archive { print }' SHA256SUMS | sha256sum --check - &&
  stage="$(mktemp -d "$HOME/dalinira-portable.XXXXXXXX")" &&
  tar --zstd -xf "$archive" -C "$stage" &&
  "$stage/usr/bin/dalinira-browser" --check-gecko-runtime &&
  "$stage/usr/bin/dalinira-browser"
```

[browser-releases]: https://github.com/Muhammed-Dali/DaliNira-Browser/releases
[pacman-install]: https://muhammed-dali.github.io/DaliNira-Browser/pacman.html
[pacman-config]: https://muhammed-dali.github.io/DaliNira-Browser/dalinira.repo
[aur-package]: https://aur.archlinux.org/packages/dalinira-bin

### Build from Source

DaliNira builds on Linux with CMake. See [Building](docs/BUILDING.md) for the
complete list of dependencies (Qt 6.4+, CMake 3.20+, a C++20 compiler, Ninja,
Python 3, Node.js, SQLite3, OpenSSL, libpsl, xcb and, for native Wayland, Qt
Wayland Compositor and wayland-server 1.26+).

The Gecko runtime is **not** part of this repository. A development build needs
a dedicated Gecko runtime directory, selected once when the build is
configured:

```bash
git clone https://github.com/Muhammed-Dali/DaliNira-Browser.git
cd DaliNira-Browser
export DALINIRA_GECKO_DEVELOPMENT_RUNTIME=/absolute/path/to/dedicated/gecko/runtime
./scripts/build-dalinira.sh
```

This builds `build/dalinira-browser` without starting it. `npm start` builds
and starts the development application; `DALINIRA_DEV_DRY_RUN=1 npm start`
prints its plan without starting anything.

Tests run with private HOME/XDG directories and Landlock or namespace
containment. See [Testing](docs/TESTING.md).

## Architecture

- **Native UI and services:** Qt Widgets interface, tabs and layouts,
  bookmarks, history, downloads, Lang Password, privacy settings,
  audio effects, Pulse and web apps.
- **Gecko adapter:** `EngineBackend`, `EngineView` and the authenticated IPC
  session connect native actions to the dedicated Gecko host.
- **Gecko host:** fixed actors implement page operations, networking,
  presentation, media and lifecycle integration inside Gecko's sandbox.
- **Display:** a nested Wayland compositor for native Wayland and an X11
  embedder for the X11 transport.
- **Tor:** a bundled C Tor client and a jailed Gecko host for Tor tabs.

More detail is in [Architecture](docs/ARCHITECTURE.md).

## AI-Assisted Development

DaliNira Browser was started approximately three years ago, before AI tools became part of its development workflow.
In recent development, AI tools have played a significant role in code generation, debugging, refactoring, security analysis, automated testing, and solving complex technical problems.
AI-generated code is not blindly accepted. Code changes are reviewed by the developer, test results are examined, and changes are evaluated before integration.
AI serves as a development assistant, while responsibility for technical decisions, code review, testing, and project maintenance remains with the developer.

## Documentation

- [Architecture](docs/ARCHITECTURE.md): subsystems, startup sequence, ownership
- [Building](docs/BUILDING.md): dependencies and build options
- [Testing](docs/TESTING.md): test tiers and how to run them
- [Debugging](docs/DEBUGGING.md): diagnostics and logging
- [Release notes](https://github.com/Muhammed-Dali/DaliNira-Browser/releases/latest) · [Changelog](CHANGELOG.md)
- [Contributing](CONTRIBUTING.md) · [Security policy](SECURITY.md)

## Contact

Bug reports and feature requests are welcome on
[GitHub Issues](https://github.com/Muhammed-Dali/DaliNira-Browser/issues).
To email the project, use **Settings → About DaliNira → Feedback → Send
Email**, which opens a draft addressed to the project in your own mail
application.

## License

DaliNira Browser is licensed under the [GNU General Public License v3.0](LICENSE).

The dedicated Gecko runtime contains Mozilla and third-party components with
their own licenses and source notices. Keep the corresponding runtime source,
patches, licenses and notices with any distribution.

uBlock Origin is bundled under its GPL-3.0 license; its filter lists come from
their own community projects. The bundled C Tor
client is distributed under its own BSD-style license. The bundled fonts are
under the SIL Open Font License (Noto) and the Liberation fonts license (see
`browser/resources/fonts-standard/LICENSES`). The AutoEQ presets come from the
AutoEQ project by Jaakko Pasanen.
