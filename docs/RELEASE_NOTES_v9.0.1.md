# DaliNira Browser 9.0.1

Released on 5 December 2026.

DaliNira Browser 9.0.1 is a maintenance release. It restores Tor tabs and
native Wayland in the Arch Linux binary packages, makes Lang Password vault
backups binary and encrypted end to end, and fixes Lang Password, Tor and
Smart Quick Access issues found in 9.0.0.

## Arch Linux packages: native Wayland and Tor

- In 9.0.0 the Arch binary packages (`dalinira-bin` on the AUR and the
  `dalinira` pacman repository) repacked the generic Debian 12 archive. That
  build has no native Wayland transport (Qt 6.4), so Tor tabs could not start
  and the Quick Access overlay used the X11 path on Wayland desktops.
- The Arch binary packages are now built from the Arch source recipe with the
  native Wayland transport and published as
  `dalinira-browser-9.0.1-arch-x86_64.tar.zst`. The Arch recipe requires the
  transport (`-DDALINIRA_NATIVE_WAYLAND_PREVIEW=ON`) and the package build and
  install test fail if the binary does not link the Wayland compositor.
- The `.deb` packages (Debian 12, Ubuntu 24.04) and the generic archive keep
  the X11 transport because those distributions ship Qt 6.4; Tor tabs need
  native Wayland and are not available there.

## Lang Password

- Vault backups use a new binary `.dlvault` format: AES-256-GCM with the
  header authenticated, an scrypt-derived key, and padding that hides the
  number of entries. No vault names, sites or user names are readable in the
  file. Backups in the previous format can still be imported.
- New backup, import and re-authentication dialogs replace the small password
  prompts: backup location, password confirmation, live password rules and a
  strength meter, and inline errors.
- `.dlvault` files have their own MIME type (`application/x-dalinira-vault`)
  and file icon in file managers.
- Unlock errors are specific: a wrong master password, a locked system keyring
  and an unreadable vault file are reported separately.
- The auto-lock time defaults to 60 seconds and can be set up to 3 minutes;
  longer values from earlier versions are reduced to 3 minutes.
- Login forms with hidden decoy fields (for example GitHub's) are detected
  again; the key appears when a login field is clicked, not on page load.
- No fill offer on sites without a saved login or when already signed in;
  the save prompt appears only after a login form is submitted; account names
  are masked in choosers.
- The key in the login field unlocks the vault and fills the form in one step.

## Tor

- When Tor is switched on and reaches 100%, one Tor tab opens automatically.
- The Tor popup keeps a fixed size and position while connecting.
- When Tor tabs are unavailable (DaliNira running on X11/XWayland), the Tor
  popup shows the reason and the switch is disabled instead of silently
  turning back off.
- Tor tabs use the regular tab accent line in Tor colour instead of an extra
  line; the Tor New Tab notice text is readable in light and dark themes.

## Smart Quick Access and search

- On X11 and XWayland the Quick Access ring and buttons are drawn as smooth,
  anti-aliased translucent overlays instead of jagged clipped shapes.
- Settings show each search engine's icon; for an added custom engine the
  site's icon is fetched (without cookies, size-limited) and also used in the
  address bar and its suggestions.
