# DaliNira Browser 9.0.0

Released on 3 December 2026.

DaliNira Browser 9.0.0 is a major release. DaliNira is now a single-engine
browser built on **Mozilla Gecko**, presented natively on Wayland. It adds
installable web apps with Smart Quick Access, isolated Tor tabs and a bundled
uBlock Origin.

## One engine: Mozilla Gecko

- Gecko runs in a dedicated, sandboxed host process. The Qt interface reaches
  pages only through fixed, reviewed actors over an authenticated local IPC
  connection; there is no general privileged script execution.
- The Chromium (QtWebEngine) and WebKitGTK engines of the 8.0 series, the
  private WebKitGTK runtime and their packaging were removed. Settings and
  onboarding no longer offer an engine choice; existing engine preferences are
  migrated and other settings and data are kept.
- At startup DaliNira validates the dedicated Gecko runtime (trusted paths,
  version, host files and update policy). `dalinira-browser
  --check-gecko-runtime` runs the checks without starting an engine.

## Native Wayland and X11

- On Wayland sessions, Gecko pages are presented through DaliNira's nested
  Wayland compositor as native surfaces inside the Qt window. Browser overlays
  stay above the page.
- The X11 transport (XWayland on Wayland sessions) is the fallback, and is
  selected with `DALINIRA_NATIVE_WAYLAND=0`.
- An optional dmabuf GPU presentation path is available at build time with
  `-DDALINIRA_NATIVE_WAYLAND_GPU=ON`.

## Installable web apps and Smart Quick Access

- Install a site that offers a web app manifest from the address bar. It opens
  in its own window, with its own launcher, name and icon in the taskbar.
- Smart Quick Access: a curved, animated shortcut ring on the edge of a web app
  window. It holds platform shortcuts (other installed apps), downloads, Pulse
  song recognition, live sound effects and settings.
- Platforms switch inside one window and keep their own page and history. When
  you move from one media platform to another, the one you leave is paused.
- Downloads, Pulse, sound effects and settings open as panels over the page;
  the page keeps playing and the back button returns to it.
- The ring is configured under **Settings → Web apps → Quick Access**.

## Tor tabs

- Tor tabs route their traffic through a bundled C Tor client whose binary is
  checked against its manifest.
- Each Tor session uses a separate Gecko host and profile in a bubblewrap jail
  that can reach only Tor's SOCKS5 Unix socket. The normal profile and the Lang
  Password vault are not visible to it.
- New Identity stops the Tor Gecko host, wipes its temporary profile, requests
  new circuits and starts a fresh session.
- Tor tabs are not Tor Browser and do not provide Tor Browser-equivalent
  anonymity.

## Privacy and security

- uBlock Origin 1.76.4 is bundled with the Gecko host for ad and tracker
  blocking, and Gecko's Enhanced Tracking Protection runs in Strict mode by
  default. The native DaliNira filter engine of the 8.0 series and its
  bundled rulesets were removed.
- Lang Password, the local vault, gains a recovery key for a forgotten master
  password. Filling saved logins into Gecko pages is not available yet.

## Fixes

- The Gecko "Leave page?" dialog's buttons are localized.
- Going back on a same-document navigation (for example from a YouTube video
  page to its home feed) no longer leaves a native Wayland page frozen.
- Native overlays stay above the Gecko page on native Wayland.

The full list of changes is in the [changelog](../CHANGELOG.md).
