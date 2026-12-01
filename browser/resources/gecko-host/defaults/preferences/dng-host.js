/* DaliNira Gecko Host default preferences (M0 prototype).
 *
 * Loaded from $app/defaults/preferences/ (modules/libpref/Preferences.cpp).
 * Firefox's browser/defaults/preferences/firefox.js is NOT loaded for this
 * application, so every security default it carries must be restated here.
 * See artifacts/pref-audit.md for the full comparison.
 */

// --- Application shell -----------------------------------------------------
// Opened by toolkit/components/DefaultCLH.sys.mjs at startup.
pref("toolkit.defaultChromeURI", "chrome://dng/content/display.xhtml");
pref("toolkit.defaultChromeFeatures", "chrome,dialog=no,all");
pref("toolkit.singletonWindowType", "dalinira:geckohost");
// Qt owns context popups. Generate Gecko's context-menu intent after the
// native button release, when GTK no longer owns an implicit pointer grab.
pref("ui.context_menus.after_mouseup", true);

// Full tab sleep keeps sessionStorage in the native in-memory snapshot.
// Gecko's 2 KiB session-restore collection default would silently omit whole
// origins above that size. Match its normal 5 MiB per-origin storage quota.
pref("browser.sessionstore.dom_storage_limit", 5242880);

// --- Security: Linux sandbox (verbatim from firefox.js, Linux block) --------
// The GRE default is 0 (modules/libpref/init/StaticPrefList.yaml) and Linux
// enforces no minimum (security/sandbox/common/SandboxSettings.cpp), so
// without these lines content processes would run unsandboxed.
pref("security.sandbox.content.level", 6);
pref("security.sandbox.content.write_path_whitelist", "");
pref("security.sandbox.content.read_path_whitelist", "");
pref("security.sandbox.content.syscall_whitelist", "");
pref("security.sandbox.socket.process.level", 2);

// --- Security: other firefox.js defaults restated (see pref-audit.md) -------
pref("security.allow_parent_unrestricted_js_loads", false);
pref("browser.tabs.remote.separatePrivilegedContentProcess", true);
pref("browser.tabs.remote.separatePrivilegedMozillaWebContentProcess", true);
pref("extensions.webextensions.remote", true);
pref("dom.disable_open_during_load", true);
pref("security.mixed_content.block_active_content", true);
pref("network.cookie.cookieBehavior", 5);
pref("network.cookie.cookieBehavior.pbmode", 5);
pref("xpinstall.signatures.required", true);
pref("extensions.langpacks.signatures.required", true);
pref("extensions.experiments.enabled", false);
pref("extensions.autoDisableScopes", 15);
// WebExtensions (curated uBlock Origin only, DaliNiraExtensionPolicy.sys.mjs).
// This Gecko is built without MOZ_REQUIRE_SIGNING (ESR), so the pref above
// decides signing; installs and updates also require the certificates built
// into Gecko (the ESR default is false).
pref("extensions.install.requireBuiltInCerts", true);
pref("extensions.update.requireBuiltInCerts", true);
// No unsolicited AMO metadata cache or Mozilla system add-on downloads.
pref("extensions.getAddons.cache.enabled", false);
pref("extensions.systemAddon.update.enabled", false);
// Automatic updates for the curated, AMO-signed extension (uBlock Origin)
// through Gecko's AddonManager + UpdateTimerManager. Uses Mozilla's HTTPS
// VersionCheck endpoint with Firefox Desktop's appID so AMO serves signed
// Gecko updates; TLS requires Gecko's built-in root certificates above, and
// AddonManager + DaliNiraExtensionPolicy enforce signature and ID checks.
pref("extensions.update.enabled", true);
pref("extensions.update.autoUpdateDefault", true);
pref("extensions.update.interval", 86400);
pref("extensions.update.url", "https://versioncheck.addons.mozilla.org/update/VersionCheck.php?reqVersion=%REQ_VERSION%&id=%ITEM_ID%&version=%ITEM_VERSION%&maxAppVersion=%ITEM_MAXAPPVERSION%&status=%ITEM_STATUS%&appID=%7Bec8030f7-c20a-464f-9b0e-13a3a9e97384%7D&appVersion=%APP_VERSION%&appOS=%APP_OS%&appABI=%APP_ABI%&locale=%APP_LOCALE%&currentAppVersion=%CURRENT_APP_VERSION%&updateType=%UPDATE_TYPE%&compatMode=%COMPATIBILITY_MODE%");
pref("extensions.update.background.url", "https://versioncheck-bg.addons.mozilla.org/update/VersionCheck.php?reqVersion=%REQ_VERSION%&id=%ITEM_ID%&version=%ITEM_VERSION%&maxAppVersion=%ITEM_MAXAPPVERSION%&status=%ITEM_STATUS%&appID=%7Bec8030f7-c20a-464f-9b0e-13a3a9e97384%7D&appVersion=%APP_VERSION%&appOS=%APP_OS%&appABI=%APP_ABI%&locale=%APP_LOCALE%&currentAppVersion=%CURRENT_APP_VERSION%&updateType=%UPDATE_TYPE%&compatMode=%COMPATIBILITY_MODE%");
pref("privacy.authPromptSpoofingProtection", true);
pref("privacy.trackingprotection.cryptomining.enabled", true);
pref("privacy.trackingprotection.fingerprinting.enabled", true);
pref("privacy.trackingprotection.harmfuladdon.enabled", true);
pref("privacy.globalprivacycontrol.pbmode.enabled", true);

// --- Network: a configured proxy is never bypassed --------------------------
// Gecko lets its own services go DIRECT when a proxy fails: Remote Settings
// retries a failed proxied request with bypassProxy (services/settings/
// Utils.sys.mjs, honoured while network.proxy.allow_bypass is true), and
// "be conservative" system requests fail over to DIRECT
// (nsHttpChannel::ProxyFailover, network.proxy.failover_direct). With a proxy
// configured, every host request now uses it or fails; with no proxy neither
// pref has any effect.
pref("network.proxy.allow_bypass", false);
pref("network.proxy.failover_direct", false);

// --- Prototype: no data upload, no background updates ----------------------
pref("datareporting.healthreport.uploadEnabled", false);
pref("datareporting.policy.dataSubmissionEnabled", false);
pref("toolkit.telemetry.enabled", false);
// app.update.enabled is ignored by this Gecko. DisableAppUpdate is applied
// by the stock policy engine using our application policy modules; the
// launcher supplies its profile-local alternatePath before engine startup.

// --- Prototype diagnostics (logging only; no security effect) ---------------
pref("browser.dom.window.dump.enabled", true);
pref("devtools.console.stdout.chrome", true);

// Route content window requests into the host's native browserDOMWindow tab
// implementation. Gecko still enforces its popup/user-activation policy.
pref("browser.link.open_newwindow", 3);
pref("browser.link.open_newwindow.restriction", 0);

// M3-B6 downloads: Gecko never saves or opens a download itself. Every
// download asks the helper-app dialog, which the host replaces (core.js) to
// hand it to DaliNira's download manager; no type is saved or opened
// silently, PDFs are not handled internally, and the transfer's temporary
// file stays in the host's private TMPDIR.
pref("browser.download.always_ask_before_handling_new_types", true);
pref("browser.download.start_downloads_in_tmp_dir", true);
pref("browser.download.useDownloadDir", false);
pref("browser.download.open_pdf_attachments_inline", false);
pref("browser.helperApps.neverAsk.saveToDisk", "");
pref("browser.helperApps.neverAsk.openFile", "");
pref("pdfjs.disabled", true);

// M3-B6 find in page: results go to DaliNira's find bar; no system sound.
pref("accessibility.typeaheadfind.enablesound", false);

// M3-B6 permissions: decided by DaliNira (core.js), never granted without
// asking; camera/microphone/screen capture are denied.
pref("media.navigator.permission.disabled", false);
pref("geo.prompt.testing", false);
pref("geo.prompt.testing.allow", false);
// No network location service: Gecko's default is Google's, which needs an
// API key DaliNira does not ship (and would receive Wi-Fi scans). A granted
// geolocation request uses the system's location service, if any.
pref("geo.provider.network.url", "");

// Element fullscreen (fullscreen-v1, fullscreen.js): the display window is a
// native child of DaliNira's window, so Gecko never resizes its widget
// itself. The page's document and the host's chrome document enter DOM
// fullscreen only, and DaliNira takes its own window fullscreen.
pref("full-screen-api.ignore-widgets", true);
pref("full-screen-api.transition-duration.enter", "0 0");
pref("full-screen-api.transition-duration.leave", "0 0");
// DIAGNOSTIC 2026-11-21 (remove after the uBO start-up hang is found): page
// and extension console messages (uBlock Origin background) in host-output.log.
pref("devtools.console.stdout.content", true);
