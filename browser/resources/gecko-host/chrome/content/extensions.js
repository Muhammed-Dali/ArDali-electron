/* WebExtensions in the DaliNira Gecko host: the curated, signed extension
 * only (DaliNiraExtensionPolicy.sys.mjs; there is no add-on store).
 *
 * - Every install or update of an extension the policy does not allow is
 *   cancelled before it is written (onInstallStarted returning false).
 * - At startup, an active extension the policy does not allow is disabled
 *   (a profile edited outside DaliNira). Built-in and system add-ons are
 *   Gecko's own and are left alone.
 * - Signatures are verified by Gecko's AddonManager against the AMO root
 *   (xpinstall.signatures.required); an install is accepted only once Gecko
 *   reports the add-on as signed.
 * - On first launch of a new or migrating profile, the bundled Mozilla-signed
 *   uBlock Origin XPI (<app>/distribution/extensions/uBlock0@raymondhill.net.xpi)
 *   is installed into the profile through AddonManager's signed install path
 *   so Gecko's automatic update mechanism can upgrade it in place while
 *   preserving user settings and filter lists.
 */
"use strict";
const DngExtensions = (() => {
  const { DaliNiraExtensionPolicy, UBLOCK_ORIGIN_ID } = ChromeUtils.importESModule(
    "chrome://dng/content/DaliNiraExtensionPolicy.sys.mjs"
  );
  const { DaliNiraHostRegistry } = ChromeUtils.importESModule("chrome://dng/content/DaliNiraHostRegistry.sys.mjs");
  const { AddonManager } = ChromeUtils.importESModule("resource://gre/modules/AddonManager.sys.mjs");
  const { ExtensionPermissions } = ChromeUtils.importESModule("resource://gre/modules/ExtensionPermissions.sys.mjs");
  const SIGNED = new Set([AddonManager.SIGNEDSTATE_SIGNED, AddonManager.SIGNEDSTATE_PRELIMINARY]);
  const PREINSTALLED_PREF = "dalinira.extensions.preinstalled." + UBLOCK_ORIGIN_ID;
  const PRIVATE_BROWSING_PERMS = { permissions: ["internal:privateBrowsingAllowed"], origins: [] };

  // A uBlock Origin version the user chose to install from an update notice:
  // kept even though it differs from the bundled one (pinBundledVersion).
  const APPROVED_PREF = "dalinira.extensions.approvedVersion." + UBLOCK_ORIGIN_ID;
  const UPDATE_FIRST_CHECK_MS = 60 * 1000;
  const UPDATE_CHECK_INTERVAL_MS = 24 * 60 * 60 * 1000;

  let uboState = { id: UBLOCK_ORIGIN_ID, active: false, version: "", installed: false, userDisabled: false };
  let initializing = true;
  let changingAddon = false;
  let stateRevision = 0;
  // Manual update notices are used when Gecko is not applying updates in
  // the background. The last notice is re-sent when the embedder connects.
  let pendingUpdate = null;  // AddonInstall for the offered version
  let lastUpdateNotice = null;

  function note(text) {
    dump("DNG-EXTENSIONS " + text + "\n");
  }
  function isTorProfileMode() {
    return Services.prefs.getBoolPref("dalinira.tor.mode", false) &&
           Services.prefs.getBoolPref("dalinira.tor.disableBundledExtensions", true);
  }
  function isExtension(addon) {
    return addon?.type === "extension" && !addon.isBuiltin && !addon.isSystem;
  }
  function isSignedUbo(addon) {
    return !!(isExtension(addon) && addon.id === UBLOCK_ORIGIN_ID && SIGNED.has(addon.signedState));
  }
  function isSignedActiveUbo(addon) {
    return isSignedUbo(addon) && addon.isActive;
  }
  function sendState() {
    if (DngIpc.connected && DngIpc.protocol === 3) {
      DngIpc.send("extension-state", uboState);
    }
  }
  function serializeAddon(addon) {
    const allowed = DaliNiraExtensionPolicy.allowed(addon.id);
    const signed = SIGNED.has(addon.signedState);
    const perms = [];
    try {
      const up = addon.userPermissions;
      if (Array.isArray(up?.permissions)) {
        for (const p of up.permissions) {
          if (typeof p === "string" && perms.length < 32) perms.push(p.slice(0, 160));
        }
      }
      if (Array.isArray(up?.origins)) {
        for (const o of up.origins) {
          if (typeof o === "string" && perms.length < 32) perms.push(o.slice(0, 160));
        }
      }
    } catch (e) {}
    const updateAvailable = (addon.id === UBLOCK_ORIGIN_ID && pendingUpdate)
      ? shortVersion(pendingUpdate.version) : "";
    const optionsUrl = typeof addon.optionsURL === "string" ? addon.optionsURL : "";
    return {
      id: String(addon.id || "").slice(0, 128),
      name: String(addon.name || addon.id || "").slice(0, 128),
      version: String(addon.version || "").slice(0, 64),
      description: String(addon.description || "").slice(0, 256),
      installed: true,
      active: !!addon.isActive,
      userDisabled: addon.userDisabled === true,
      signedState: Number.isFinite(Number(addon.signedState)) ? Number(addon.signedState) : -1,
      signedVerified: signed,
      policyAllowed: allowed,
      hasOptions: optionsUrl.startsWith("moz-extension://"),
      canToggle: allowed && signed,
      canUninstall: !!(addon.permissions & AddonManager.PERM_CAN_UNINSTALL),
      updateAvailable,
      permissions: perms,
    };
  }
  async function listExtensions() {
    const addons = await AddonManager.getAddonsByTypes(["extension"]);
    const extensions = addons.filter(isExtension).slice(0, 32).map(serializeAddon);
    if (DngIpc.connected && DngIpc.protocol === 3) {
      DngIpc.send("extensions-list", { extensions });
    }
    return extensions;
  }
  function sendExtensionsList() {
    if (DngIpc.connected && DngIpc.protocol === 3) {
      listExtensions().catch(e => note("list failed: " + String(e).slice(0, 120)));
    }
  }
  function publishState(addon) {
    const installed = isSignedUbo(addon);
    const active = isSignedActiveUbo(addon);
    const userDisabled = installed && addon.userDisabled === true;
    const version = active && typeof addon.version === "string" ? addon.version.slice(0, 64) : "";
    if (uboState.active === active && uboState.version === version &&
        uboState.installed === installed && uboState.userDisabled === userDisabled) return;
    uboState = { id: UBLOCK_ORIGIN_ID, active, version, installed, userDisabled };
    ++stateRevision;
    pendingUpdate = null;
    if (lastUpdateNotice?.state === "available") lastUpdateNotice = null;
    sendState();
    sendExtensionsList();
  }
  async function refreshState() {
    publishState(await AddonManager.getAddonByID(UBLOCK_ORIGIN_ID));
  }

  async function changeState(operation) {
    if (!["enable", "disable", "uninstall"].includes(operation)) throw new Error("invalid-argument");
    if (initializing || changingAddon) throw new Error("extension-unavailable");
    changingAddon = true;
    try {
      const addon = await AddonManager.getAddonByID(UBLOCK_ORIGIN_ID);
      if (!isSignedUbo(addon)) throw new Error("extension-unavailable");
      if (operation === "enable") await addon.enable();
      else if (operation === "disable") await addon.disable();
      else {
        // Record the choice before uninstall. Startup must not undo it even
        // for an installation that predates the preinstall marker.
        if (!Services.prefs.prefHasUserValue(PREINSTALLED_PREF))
          Services.prefs.setStringPref(PREINSTALLED_PREF, String(addon.version));
        await addon.uninstall();
      }
      await refreshState();
      DaliNiraHostRegistry.browserAction?.updateOnChange();
    } finally {
      changingAddon = false;
    }
  }

  async function manageExtension(id, operation) {
    if (typeof id !== "string" || !id || id.length > 128 ||
        !["enable", "disable", "uninstall", "open_options", "check_update"].includes(operation)) {
      throw new Error("invalid-argument");
    }
    if (initializing || changingAddon) throw new Error("extension-unavailable");
    if (id === UBLOCK_ORIGIN_ID && ["enable", "disable", "uninstall"].includes(operation)) {
      await changeState(operation);
      return { extensions: await listExtensions() };
    }
    const addon = await AddonManager.getAddonByID(id);
    if (!isExtension(addon)) throw new Error("extension-unavailable");
    if (operation === "open_options") {
      if (!addon.isActive || typeof addon.optionsURL !== "string" || !addon.optionsURL.startsWith("moz-extension://")) {
        throw new Error("extension-options-unavailable");
      }
      const tabId = DngTabs.openExtensionTab(addon.optionsURL);
      return { tabId };
    }
    if (operation === "check_update") {
      if (!DaliNiraExtensionPolicy.allowed(id) || !SIGNED.has(addon.signedState)) {
        throw new Error("extension-not-allowed");
      }
      let availableVersion = "";
      let updateError = "";
      await new Promise(resolve => {
        try {
          addon.findUpdates({
            onUpdateAvailable(found, install) {
              if (install && Services.vc.compare(install.version, found.version) > 0) {
                availableVersion = shortVersion(install.version);
                if (id === UBLOCK_ORIGIN_ID) {
                  pendingUpdate = install;
                  sendUpdateNotice({
                    state: "available",
                    currentVersion: shortVersion(found.version),
                    availableVersion,
                  });
                }
              }
            },
            onNoUpdateAvailable() {},
            onCompatibilityUpdateAvailable() {},
            onNoCompatibilityUpdateAvailable() {},
            onUpdateFinished(_found, error) {
              if (error && error !== AddonManager.UPDATE_STATUS_NO_ERROR) {
                updateError = "update-status-" + String(error);
              }
              resolve();
            },
          }, AddonManager.UPDATE_WHEN_USER_REQUESTED);
        } catch (e) {
          updateError = String(e?.message || e).slice(0, 120);
          resolve();
        }
      });
      const extensions = await listExtensions();
      return { checked: true, availableVersion, error: updateError, extensions };
    }
    changingAddon = true;
    try {
      if (operation === "enable") {
        if (!DaliNiraExtensionPolicy.allowed(id) || !SIGNED.has(addon.signedState)) {
          throw new Error("extension-not-allowed");
        }
        await addon.enable();
      } else if (operation === "disable") {
        await addon.disable();
      } else if (operation === "uninstall") {
        if (!(addon.permissions & AddonManager.PERM_CAN_UNINSTALL)) throw new Error("extension-unavailable");
        await addon.uninstall();
      }
      DaliNiraHostRegistry.browserAction?.updateOnChange();
      return { extensions: await listExtensions() };
    } finally {
      changingAddon = false;
    }
  }

  AddonManager.addInstallListener({
    onInstallStarted(install) {
      const addon = install.addon;
      if (addon?.type !== "extension") return true;
      if (DaliNiraExtensionPolicy.allowed(addon.id) && SIGNED.has(addon.signedState)) return true;
      note("install refused: " + String(addon.id).slice(0, 128));
      return false;
    },
  });

  AddonManager.addAddonListener({
    onEnabled(addon) { if (!initializing) { if (addon?.id === UBLOCK_ORIGIN_ID) publishState(addon); else if (isExtension(addon)) sendExtensionsList(); } },
    onDisabled(addon) { if (!initializing) { if (addon?.id === UBLOCK_ORIGIN_ID) publishState(addon); else if (isExtension(addon)) sendExtensionsList(); } },
    onInstalled(addon) { if (!initializing) { if (addon?.id === UBLOCK_ORIGIN_ID) publishState(addon); else if (isExtension(addon)) sendExtensionsList(); } },
    onUninstalled(addon) { if (!initializing) { if (addon?.id === UBLOCK_ORIGIN_ID) publishState(null); else if (isExtension(addon)) sendExtensionsList(); } },
    onOperationCancelled(addon) { if (!initializing) { if (addon?.id === UBLOCK_ORIGIN_ID) publishState(addon); else if (isExtension(addon)) sendExtensionsList(); } },
  });

  // If a future automatic update requests new permissions, never leave
  // AddonManagerInternal.updatePromptHandler's promise hanging and never
  // silently escalate permissions without review.
  const updatePromptObserver = {
    observe(subject) {
      const info = subject?.wrappedJSObject;
      if (!info) return;
      note("update permission prompt refused: " + String(info.addon?.id || "unknown").slice(0, 128));
      try { info.reject?.(); } catch (e) {}
    },
  };
  Services.obs.addObserver(updatePromptObserver, "webextension-update-permission-prompt");
  Services.obs.addObserver(function removeObserver() {
    Services.obs.removeObserver(removeObserver, "quit-application");
    try { Services.obs.removeObserver(updatePromptObserver, "webextension-update-permission-prompt"); } catch (e) {}
  }, "quit-application");

  async function sweep() {
    const torMode = isTorProfileMode();
    for (const addon of await AddonManager.getAddonsByTypes(["extension"])) {
      if (isExtension(addon) && addon.isActive && (torMode || !DaliNiraExtensionPolicy.allowed(addon.id))) {
        note("disabled" + (torMode ? " (tor profile policy): " : ": ") + String(addon.id).slice(0, 128));
        await addon.disable();
      }
    }
  }

  function bundledUboFile() {
    try {
      const file = Services.dirsvc.get("XCurProcD", Ci.nsIFile);
      file.append("distribution");
      file.append("extensions");
      file.append(UBLOCK_ORIGIN_ID + ".xpi");
      return file;
    } catch (e) {
      note("bundled path error: " + String(e).slice(0, 160));
      return null;
    }
  }

  // While automatic updates are off, the profile runs the bundled version: the
  // one verified with this host. A different installed version (e.g. an AMO
  // update that left every page load hanging, uBO 1.76.6 on 2026-11-20) is
  // replaced through AddonManager as a version change, never an uninstall, so
  // uBlock Origin's settings, filters and enabled state are kept.
  async function pinBundledVersion(existing) {
    if (Services.prefs.getBoolPref("extensions.update.enabled", true)) return null;
    if (existing.version && existing.version === Services.prefs.getStringPref(APPROVED_PREF, "")) return null;
    const file = bundledUboFile();
    if (!file || !file.exists() || !file.isFile()) return null;
    let install = null;
    try {
      install = await AddonManager.getInstallForFile(file, null, { source: "internal" });
      if (!install || install.state !== AddonManager.STATE_DOWNLOADED || !install.addon ||
          install.addon.id !== UBLOCK_ORIGIN_ID || !SIGNED.has(install.addon.signedState)) {
        note("pin skipped: bundled xpi not installable (state " + install?.state + ")");
        install?.cancel();
        return null;
      }
      if (Services.vc.compare(install.addon.version, existing.version) === 0) {
        install.cancel();
        return null;
      }
      note("pinning bundled " + install.addon.version + " over installed " + existing.version);
      const addon = await install.install();
      if (addon) note("pinned: " + addon.id + " " + addon.version + " active " + addon.isActive);
      return addon || null;
    } catch (e) {
      note("pin failed: " + String(e).slice(0, 160));
      try { install?.cancel(); } catch (e2) {}
      return null;
    }
  }

  // Install the bundled, Mozilla-signed uBlock Origin into the profile once on
  // first launch (new profiles and existing profiles that do not have it yet).
  // Existing installations, newer AMO updates, user settings and explicit user
  // removal/disabling are preserved.
  async function preinstallBundled() {
    if (isTorProfileMode()) {
      note("preinstall skipped: Tor profile disables bundled uBlock Origin by default");
      publishState(null);
      return;
    }
    const existing = await AddonManager.getAddonByID(UBLOCK_ORIGIN_ID);
    if (existing) {
      if (!Services.prefs.prefHasUserValue(PREINSTALLED_PREF)) {
        Services.prefs.setStringPref(PREINSTALLED_PREF, String(existing.version || "existing"));
      }
      publishState((await pinBundledVersion(existing)) || existing);
      return;
    }
    if (Services.prefs.prefHasUserValue(PREINSTALLED_PREF)) {
      note("preinstall skipped: previously installed and removed by user");
      publishState(null);
      return;
    }
    const file = bundledUboFile();
    if (!file || !file.exists() || !file.isFile()) {
      note("bundled xpi missing: " + (file ? file.path : "<none>"));
      publishState(null);
      return;
    }
    const install = await AddonManager.getInstallForFile(file, null, { source: "internal" });
    if (!install || install.state !== AddonManager.STATE_DOWNLOADED || !install.addon) {
      note("preinstall failed: state " + install?.state + " error " + install?.error);
      publishState(null);
      return;
    }
    const { id, version, signedState } = install.addon;
    if (id !== UBLOCK_ORIGIN_ID || !SIGNED.has(signedState)) {
      install.cancel();
      note("preinstall refused: " + String(id).slice(0, 128) + " signedState " + signedState);
      publishState(null);
      return;
    }
    try {
      await ExtensionPermissions.add(UBLOCK_ORIGIN_ID, PRIVATE_BROWSING_PERMS);
    } catch (e) {
      note("private browsing permission pre-grant skipped: " + String(e).slice(0, 120));
    }
    const addon = await install.install();
    if (addon) {
      Services.prefs.setStringPref(PREINSTALLED_PREF, String(addon.version || version));
      try {
        const policy = WebExtensionPolicy.getByID(addon.id);
        if (!policy?.privateBrowsingAllowed) {
          await ExtensionPermissions.add(addon.id, PRIVATE_BROWSING_PERMS, policy?.extension);
        }
      } catch (e) {
        note("private browsing permission skipped: " + String(e).slice(0, 120));
      }
      note("preinstalled: " + addon.id + " " + addon.version + " signedState " + addon.signedState + " active " + addon.isActive);
      publishState(addon);
      DaliNiraHostRegistry.browserAction?.updateOnChange();
    } else {
      await refreshState();
    }
  }

  // <dng-test-hooks>
  function hasTestExtensionOverride() {
    return Services.env.get("DNG_TEST_INPUT") === "1" && !!Services.env.get("DNG_TEST_EXTENSION_XPI");
  }
  function testProfileMarker(name) {
    const marker = Services.dirsvc.get("ProfD", Ci.nsIFile);
    marker.append(name);
    return marker.exists() && marker.isFile();
  }
  const backgroundUpdateFixture = Services.env.get("DNG_TEST_INPUT") === "1" &&
    testProfileMarker("dng-test-background-update");
  async function testXpiInstall() {
    const path = Services.env.get("DNG_TEST_EXTENSION_XPI");
    const file = Cc["@mozilla.org/file/local;1"].createInstance(Ci.nsIFile);
    file.initWithPath(path);
    return AddonManager.getInstallForFile(file, null, { source: "internal" });
  }
  // Test hosts only: install the supplied XPI through the normal signed path.
  async function testInstall() {
    const install = await testXpiInstall();
    if (!install || install.state !== AddonManager.STATE_DOWNLOADED || !install.addon) {
      note("test install failed: state " + install?.state + " error " + install?.error);
      return;
    }
    const { id, version, signedState } = install.addon;
    note("test install candidate: " + id + " " + version + " signedState " + signedState);
    const existing = await AddonManager.getAddonByID(id);
    if (existing?.version === version) {
      install.cancel();
      if (!existing.isActive) await existing.enable();
      note("test install: already installed " + id + " " + version);
      publishState(existing);
      DaliNiraHostRegistry.browserAction?.updateOnChange();
      return;
    }
    const addon = await install.install();
    if (addon && !Services.prefs.prefHasUserValue(PREINSTALLED_PREF)) {
      Services.prefs.setStringPref(PREINSTALLED_PREF, String(addon.version || version));
    }
    note("test install done: " + addon?.id + " " + addon?.version + " active " + addon?.isActive);
    publishState(addon);
    DaliNiraHostRegistry.browserAction?.updateOnChange();
  }
  // Seed fixed synthetic responses so Gecko and the signed extension exercise
  // normal document and image requests without needing a server.
  async function seedBlockingFixture(control, cookies = false) {
    const host = cookies ? "lang-password-cookie.invalid" :
      control ? "lang-password-ubo-control.invalid" : "lang-password-ubo.invalid";
    const site = "http://" + host;
    const query = "?run=" + Services.uuid.generateUUID().toString().slice(1, -1);
    const paths = ["/content/probe.svg" + query, "/ads/image/probe.svg" + query];
    const context = { partitionKey: "(http," + host + ")" };
    const cache = Services.cache2.diskCacheStorage(Services.loadContextInfo.custom(false, context));
    const { OPEN_TRUNCATE } = Ci.nsICacheStorage;
    const page = cookies ? `<!doctype html><script>
      document.cookie = "dng_fixture=1; path=/";
      document.title = "cookie-fixture:" + Number(document.cookie.includes("dng_fixture=1"));
      </script>` : `<!doctype html><title>ubo-fixture</title><script>
      const image = path => new Promise(resolve => {
        const element = new Image();
        element.onload = () => resolve(true);
        element.onerror = () => resolve(false);
        element.src = path;
      });
      Promise.all(${JSON.stringify(paths)}.map(image))
        .then(([content, ad]) => { document.title = "ubo-fixture:" + Number(content) + ":" + Number(ad); });
      </script>`;
    const image = '<svg xmlns="http://www.w3.org/2000/svg" width="1" height="1"/>';
    const seed = (path, type, body, storage = cache) => new Promise((resolve, reject) => {
      storage.asyncOpenURI(Services.io.newURI(site + path), "", OPEN_TRUNCATE, {
        onCacheEntryAvailable(entry, isNew, status) {
          if (!Components.isSuccessCode(status)) {
            reject(Components.Exception("fixture cache entry", status));
            return;
          }
          try {
            entry.setMetaDataElement("request-method", "GET");
            entry.setMetaDataElement("response-head", [
              "HTTP/1.1 200 OK", "Content-Type: " + type, "Content-Length: " + body.length,
              "Cache-Control: max-age=600", "Date: " + new Date().toUTCString(), "", "",
            ].join("\r\n"));
            entry.setExpirationTime(Math.floor(Date.now() / 1000) + 600);
            const stream = entry.openOutputStream(0, body.length);
            stream.write(body, body.length);
            stream.close();
            resolve();
          } catch (e) {
            reject(e);
          }
        },
      });
    });
    const resources = [seed("/" + query, "text/html", page)];
    if (cookies) {
      const anonymous = Services.cache2.diskCacheStorage(Services.loadContextInfo.custom(true, context));
      resources.push(seed("/" + query, "text/html", page, anonymous));
    } else {
      resources.push(...paths.map(path => seed(path, "image/svg+xml", image)));
    }
    await Promise.all(resources);
    return { url: site + "/" + query };
  }

  let fixtureListVersion = 0;
  let fixtureListRequests = 0;
  function serveFixtureList(subject) {
    const channel = subject.QueryInterface(Ci.nsIHttpChannel);
    const uri = channel.URI;
    if (!uri.schemeIs("https") || uri.host !== "lang-password-ubo.invalid" ||
        uri.filePath !== "/dng-fixture-list.txt" ||
        !DaliNiraExtensionPolicy.isOwnRequest(channel, channel.loadInfo.loadingPrincipal)) return;
    const rule = fixtureListVersion === 1 ? "/unused-fixture.svg" : "/content/probe.svg";
    const body = "! Title: DaliNira fixture list\n||lang-password-ubo.invalid" + rule + "$image\n";
    channel.redirectTo(Services.io.newURI("data:text/plain;charset=utf-8," + encodeURIComponent(body)));
    ++fixtureListRequests;
  }

  async function testInspect(operation) {
    if (operation === "stage-signed-update") {
      if (!hasTestExtensionOverride() || initializing || changingAddon) throw new Error("invalid-argument");
      const existing = await AddonManager.getAddonByID(UBLOCK_ORIGIN_ID);
      const install = await testXpiInstall();
      if (install?.error === AddonManager.ERROR_SIGNEDSTATE_REQUIRED) return { signatureRequired: true };
      if (!isSignedActiveUbo(existing) || install?.state !== AddonManager.STATE_DOWNLOADED ||
          !isSignedUbo(install.addon) || Services.vc.compare(install.addon.version, existing.version) <= 0) {
        install?.cancel();
        throw new Error("invalid-argument");
      }
      pendingUpdate = install;
      return { version: install.addon.version };
    }
    if (operation === "enable-bundled-rollback") {
      Services.prefs.setBoolPref("extensions.update.enabled", false);
      Services.prefs.clearUserPref(APPROVED_PREF);
      return {};
    }
    if (["seed-blocking-fixture", "seed-blocking-control", "seed-cookie-fixture"].includes(operation))
      return seedBlockingFixture(operation === "seed-blocking-control", operation === "seed-cookie-fixture");
    if (operation === "fixture-list-v1" || operation === "fixture-list-v2") {
      if (!fixtureListVersion) Services.obs.addObserver(serveFixtureList, "http-on-modify-request");
      fixtureListVersion = operation === "fixture-list-v1" ? 1 : 2;
      fixtureListRequests = 0;
      return {};
    }
    if (operation === "fixture-list-requests") return { count: fixtureListRequests };
    if (operation === "addon") {
      const addon = await AddonManager.getAddonByID(UBLOCK_ORIGIN_ID);
      const policy = WebExtensionPolicy.getByID(UBLOCK_ORIGIN_ID);
      return {
        installed: !!addon,
        id: addon?.id ?? "",
        version: addon?.version ?? "",
        signedState: addon?.signedState ?? -1,
        active: !!addon?.isActive,
        canUpgrade: !!(addon && (addon.permissions & AddonManager.PERM_CAN_UPGRADE)),
        shouldAutoUpdate: !!(addon && AddonManager.shouldAutoUpdate(addon)),
        privateBrowsingAllowed: !!policy?.privateBrowsingAllowed,
        preinstalledPref: Services.prefs.getStringPref(PREINSTALLED_PREF, ""),
        approvedVersion: Services.prefs.getStringPref(APPROVED_PREF, ""),
        updateEnabled: Services.prefs.getBoolPref("extensions.update.enabled", false),
        autoUpdateDefault: Services.prefs.getBoolPref("extensions.update.autoUpdateDefault", false),
        appVersion: Services.appinfo.version,
      };
    }
    if (operation === "disable") {
      await changeState(operation);
      return { active: uboState.active, version: uboState.version };
    }
    if (operation === "uninstall") {
      await changeState(operation);
      return { installed: !!(await AddonManager.getAddonByID(UBLOCK_ORIGIN_ID)), preinstalledPref: Services.prefs.getStringPref(PREINSTALLED_PREF, "") };
    }
    if (operation === "check-update") {
      const { AddonManagerPrivate } = ChromeUtils.importESModule("resource://gre/modules/AddonManager.sys.mjs");
      const before = await AddonManager.getAddonByID(UBLOCK_ORIGIN_ID);
      if (!backgroundUpdateFixture || !AddonManager.updateEnabled || !isSignedActiveUbo(before) ||
          !AddonManager.shouldAutoUpdate(before)) throw new Error("invalid-argument");
      const beforeVersion = before?.version ?? "";
      let installDone = null;
      let updateObserved = false;
      let installError = 0;
      let postponed = null;
      const listener = {
        onNewInstall(install) {
          if (install?.existingAddon?.id === UBLOCK_ORIGIN_ID) updateObserved = true;
        },
        onDownloadEnded(install) {
          if (install?.addon?.id === UBLOCK_ORIGIN_ID) updateObserved = true;
        },
        onInstallEnded(install) {
          if (install?.addon?.id === UBLOCK_ORIGIN_ID && installDone) installDone();
        },
        onInstallPostponed(install) {
          if (install?.addon?.id !== UBLOCK_ORIGIN_ID) return;
          postponed = {
            version: install.addon.version,
            signedState: install.addon.signedState,
          };
          if (installDone) installDone();
        },
        onInstallFailed(install) {
          if (install?.addon?.id === UBLOCK_ORIGIN_ID || install?.existingAddon?.id === UBLOCK_ORIGIN_ID) {
            installError = install?.error ?? -1;
            if (installDone) installDone();
          }
        },
        onDownloadFailed(install) {
          if (install?.existingAddon?.id === UBLOCK_ORIGIN_ID) {
            installError = install?.error ?? -2;
            if (installDone) installDone();
          }
        },
        onInstallCancelled(install) {
          if (install?.addon?.id === UBLOCK_ORIGIN_ID || install?.existingAddon?.id === UBLOCK_ORIGIN_ID) {
            installError = install?.error ?? -3;
            if (installDone) installDone();
          }
        },
      };
      const waitInstall = new Promise(resolve => { installDone = resolve; });
      AddonManager.addInstallListener(listener);
      try {
        await AddonManagerPrivate.backgroundUpdateCheck();
        if (updateObserved) {
          await Promise.race([waitInstall, new Promise(resolve => setTimeout(resolve, 45000))]);
        }
      } finally {
        AddonManager.removeInstallListener(listener);
      }
      const after = await AddonManager.getAddonByID(UBLOCK_ORIGIN_ID);
      publishState(after);
      return {
        beforeVersion,
        afterVersion: after?.version ?? "",
        upgraded: !!after && Services.vc.compare(after.version, beforeVersion) > 0,
        signedState: after?.signedState ?? -1,
        active: !!after?.isActive,
        updateObserved,
        installError,
        postponed,
      };
    }
    throw new Error("invalid-argument");
  }
  // </dng-test-hooks>

  // Gecko starts the background page of an already installed extension only
  // after the browser announces its start-up (ExtensionParent's
  // browserPaintedPromise / browserStartupPromise). Firefox's browser window
  // and session store send these; this host has neither, so uBlock Origin's
  // background never started after a restart while its primed blocking
  // webRequest listeners held every page load forever (a fresh install
  // starts at once, which is why only restarts hung). As GeckoView does, the
  // host announces it once, after its own extension set-up.
  let startupAnnounced = false;
  function announceBrowserStartup() {
    if (startupAnnounced) return;
    startupAnnounced = true;
    let window = null;
    try { window = typeof DngDisplays !== "undefined" ? DngDisplays.primary?.window || null : null; } catch (e) {}
    for (const topic of ["browser-delayed-startup-finished", "extensions-late-startup"]) {
      try { Services.obs.notifyObservers(window, topic); } catch (e) { note("startup notice " + topic + ": " + String(e).slice(0, 120)); }
    }
    note("browser start-up announced");
  }

  AddonManager.readyPromise.then(async () => {
    try {
      await sweep();
      let handledByTest = false;
      // <dng-test-hooks>
      if (hasTestExtensionOverride() && !testProfileMarker("dng-test-stage-signed-update")) {
        handledByTest = true;
        await testInstall();
      }
      // </dng-test-hooks>
      if (!handledByTest) {
        await preinstallBundled();
      }
    } finally {
      initializing = false;
      announceBrowserStartup();
    }
  }).catch(e => {
    initializing = false;
    note("startup " + String(e).slice(0, 200));
    announceBrowserStartup();
  });

  function sendUpdateNotice(notice) {
    lastUpdateNotice = notice;
    if (DngIpc.connected && DngIpc.protocol === 3)
      DngIpc.send("extension-update", { id: UBLOCK_ORIGIN_ID, ...notice });
  }
  const shortVersion = v => (typeof v === "string" ? v.slice(0, 64) : "");

  // Asks AMO (Gecko's VersionCheck, signed updates only) whether a newer
  // uBlock Origin exists. Nothing is downloaded or installed here.
  async function checkForUpdate() {
    try {
      const revision = stateRevision;
      const addon = await AddonManager.getAddonByID(UBLOCK_ORIGIN_ID);
      if (changingAddon || !isSignedActiveUbo(addon) || revision !== stateRevision) return;
      if (AddonManager.updateEnabled && AddonManager.shouldAutoUpdate(addon)) return;
      await new Promise(resolve => {
        addon.findUpdates({
          onUpdateAvailable(found, install) {
            if (changingAddon || revision !== stateRevision || !install ||
                Services.vc.compare(install.version, found.version) <= 0) return;
            pendingUpdate = install;
            note("update available: " + found.version + " -> " + install.version);
            sendUpdateNotice({ state: "available", currentVersion: shortVersion(found.version),
              availableVersion: shortVersion(install.version) });
          },
          onUpdateFinished() { resolve(); },
        }, AddonManager.UPDATE_WHEN_USER_REQUESTED);
      });
    } catch (e) {
      note("update check failed: " + String(e).slice(0, 160));
    }
  }

  // The user accepted the notice: install that version (AddonManager verifies
  // its Mozilla signature and ID; DaliNiraExtensionPolicy still applies).
  async function installUpdate() {
    const install = pendingUpdate;
    if (!install || changingAddon || !uboState.active) throw new Error("no-update");
    changingAddon = true;
    pendingUpdate = null;
    const available = shortVersion(install.version);
    sendUpdateNotice({ state: "installing", availableVersion: available });
    try {
      const addon = await install.install();
      if (!addon || addon.id !== UBLOCK_ORIGIN_ID || !SIGNED.has(addon.signedState)) throw new Error("not-installed");
      Services.prefs.setStringPref(APPROVED_PREF, String(addon.version));
      note("updated by user: " + addon.version);
      publishState(addon);
      DaliNiraHostRegistry.browserAction?.updateOnChange();
      sendUpdateNotice({ state: "installed", currentVersion: shortVersion(addon.version) });
    } catch (e) {
      note("update install failed: " + String(e).slice(0, 160));
      sendUpdateNotice({ state: "failed", availableVersion: available, error: String(e?.message || e).slice(0, 120) });
    } finally {
      changingAddon = false;
    }
  }

  if (!isTorProfileMode()) {
    setTimeout(() => {
      checkForUpdate();
      setInterval(checkForUpdate, UPDATE_CHECK_INTERVAL_MS);
    }, UPDATE_FIRST_CHECK_MS);
  }

  function welcomed() {
    sendState();
    sendExtensionsList();
    if (lastUpdateNotice && lastUpdateNotice.state === "available" && pendingUpdate) sendUpdateNotice(lastUpdateNotice);
    DaliNiraHostRegistry.browserAction?.updateOnChange();
  }

  return {
    welcomed,
    installUpdate,
    changeState,
    listExtensions,
    manageExtension,
    get active() { return uboState.active; },
    // <dng-test-hooks>
    testInspect,
    // </dng-test-hooks>
  };
})();
