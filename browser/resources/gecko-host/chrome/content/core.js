/* Core browser features of the host (M3-B6): downloads, favicons, page zoom,
 * find in page and site permissions, each reported to DaliNira, which owns
 * the browser UI and every decision. Web content never receives this object
 * or IPC.
 *
 * Fail-closed until DaliNira negotiated "core-features-v1": downloads are
 * cancelled, permission requests denied and nothing is reported.
 *
 * Downloads: Gecko never writes or opens a downloaded file. Every download
 * reaches the helper-app dialog, which this module replaces: the transfer is
 * cancelled (its temporary part file, in the host's private TMPDIR, removed)
 * and an http(s) download is handed to DaliNira's download manager, which
 * asks where to save it. Anything that reached Gecko's own download list
 * anyway is cancelled and its partial data removed.
 *
 * Permissions: only geolocation and notifications are offered, through
 * DaliNira's prompt, and only to the tab's current top-level document. Every
 * other request (camera, microphone, screen capture, storage, MIDI, ...) is
 * denied.
 */
"use strict";
const DngCore = (() => {
  const FEATURE = "core-features-v1";
  const PERMISSION_KINDS = { geolocation: "geolocation", "desktop-notification": "notifications" };
  const MAX_PENDING_PER_TAB = 4;
  const MAX_FAVICONS_PER_DOCUMENT = 8;
  const MAX_FAVICON_BYTES = 16384;
  const MAX_COOKIE_BYTES = 24000;
  let enabled = false;
  let installed = false;
  const permissions = new Map();  // permissionId -> { request, tabId, documentId, principal, kind }
  const confirmedNavigations = new WeakMap(); // browser -> exact current WindowGlobal, one use
  const checkingUnloads = new WeakSet();
  let originalPrompts = null;
  function retireNavigation(t) { if (t?.browser) confirmedNavigations.delete(t.browser); }
  function confirmNavigation(t) {
    if (!enabled || !t?.browser?.browsingContext?.currentWindowGlobal) throw Error("stale-document");
    confirmedNavigations.set(t.browser, {
      tab: t, windowGlobal: t.browser.browsingContext.currentWindowGlobal,
      document: DngTabs.documentId(t), expires: performance.now() + 3000,
    });
  }
  async function permitUnload(t, discard = false) {
    if (!t?.browser || DngTabs.tabForBrowser(t.browser) !== t) throw Error("stale-document");
    if (t.crashed || t.lifecycleDiscarded) return true;
    if (!t.browser.hasBeforeUnload) return true;
    if (!enabled) throw Error("unload-refused");
    const browser = t.browser, windowGlobal = browser.browsingContext?.currentWindowGlobal;
    const document = DngTabs.documentId(t);
    if (!windowGlobal || !document) throw Error("stale-document");
    // Registration is only an optimisation. Gecko dispatches the real event
    // and enforces sticky activation/sandbox rules before reporting a blocker.
    // Never dispatch a synthetic event or infer unsaved work from a listener.
    if (checkingUnloads.has(browser)) throw Error("tab-busy");
    checkingUnloads.add(browser);
    let result;
    try { result = await browser.asyncPermitUnload(discard ? "unload" : "dontUnload"); }
    finally { checkingUnloads.delete(browser); }
    if (!enabled) throw Error("unload-refused");
    if (DngTabs.tabForBrowser(browser) !== t || t.browser !== browser || t.crashed || t.lifecycleDiscarded ||
        browser.browsingContext?.currentWindowGlobal !== windowGlobal || DngTabs.documentId(t) !== document)
      throw Error("stale-document");
    if (typeof result?.permitUnload !== "boolean") throw Error("unload-refused");
    return result.permitUnload;
  }
  const navigationPrompts = {
    QueryInterface: ChromeUtils.generateQI(["nsIPromptCollection"]),
    asyncBeforeUnloadCheck(context) {
      const browser = context?.top?.embedderElement;
      const grant = browser && confirmedNavigations.get(browser);
      if (browser) confirmedNavigations.delete(browser);
      // A preflight permitUnload("unload") does not authorize the subsequent
      // real history/load check. Consume only the native-confirmed grant for
      // that still-current document; never accept an arbitrary page prompt.
      return Promise.resolve(!!(enabled && grant && grant.expires >= performance.now() &&
        DngTabs.tabForBrowser(browser) === grant.tab && grant.tab.browser === browser &&
        context.top.currentWindowGlobal === grant.windowGlobal &&
        DngTabs.documentId(grant.tab) === grant.document));
    },
    confirmRepost(context) { try { return !!originalPrompts?.confirmRepost(context); } catch (_) { return false; } },
    confirmFolderUpload(context, name) { try { return !!originalPrompts?.confirmFolderUpload(context, name); } catch (_) { return false; } },
  };

  function randomId() {
    return Services.uuid.generateUUID().toString().replace(/[{}-]/g, "");
  }
  function tabOf(browsingContext) {
    const top = browsingContext?.top;
    return top ? DngTabs.tabForBrowser(top.embedderElement) : null;
  }
  function webPrincipal(principal) {
    return !!principal && !principal.isSystemPrincipal && principal.isContentPrincipal &&
      (principal.schemeIs("https") || principal.schemeIs("http"));
  }
  function report(type, data) {
    return enabled && DngIpc.connected && DngIpc.protocol === 3 && DngIpc.send(type, data);
  }
  function isTorProfileMode() {
    return Services.prefs.getBoolPref("dalinira.tor.mode", false);
  }

  // ---- Downloads ----------------------------------------------------------

  function cookiesFor(uri, originAttributes) {
    const host = uri.host;
    const path = uri.filePath || "/";
    const secure = uri.schemeIs("https");
    const cookies = [];
    let budget = MAX_COOKIE_BYTES;
    let all = [];
    try { all = Services.cookies.getCookiesFromHost(host, originAttributes); } catch (e) {}
    for (const c of all) {
      if (c.isSecure && !secure) continue;
      const domain = c.host || "";
      const domainMatch = domain.startsWith(".")
        ? host === domain.slice(1) || host.endsWith(domain) : host === domain;
      const cookiePath = c.path || "/";
      const pathMatch = path === cookiePath ||
        path.startsWith(cookiePath.endsWith("/") ? cookiePath : cookiePath + "/");
      if (!domainMatch || !pathMatch || !c.name) continue;
      const size = c.name.length + c.value.length + domain.length + cookiePath.length + 64;
      if (cookies.length >= 64 || size > budget || c.name.length > 4096 || c.value.length > 4096 ||
          domain.length > 255 || cookiePath.length > 1024) continue;
      budget -= size;
      cookies.push({ name: c.name, value: c.value, domain, path: cookiePath, secure: c.isSecure,
        httpOnly: c.isHttpOnly });
    }
    return cookies;
  }
  function userAgent() {
    try {
      return Cc["@mozilla.org/network/protocol;1?name=http"].getService(Ci.nsIHttpProtocolHandler)
        .userAgent.slice(0, 512);
    } catch (e) {
      return "";
    }
  }
  // A download of tab `browsingContextId`: DaliNira's download manager fetches
  // http(s) URLs itself; other schemes (blob:, data:) cannot be handed over.
  function forwardDownload(uri, suggestedName, mimeType, totalBytes, browsingContextId) {
    let bc = null;
    try { bc = BrowsingContext.get(browsingContextId); } catch (e) {}
    const t = tabOf(bc);
    if (!t) return;
    if (isTorProfileMode()) {
      report("download-blocked", { tabId: t.id, reason: "tor-direct-download-blocked" });
      return;
    }
    if (!uri || !(uri.schemeIs("https") || uri.schemeIs("http")) || uri.spec.length > 8192) {
      report("download-blocked", { tabId: t.id, reason: "unsupported-scheme" });
      return;
    }
    const top = bc.top;
    const page = top.currentWindowGlobal?.documentURI;
    // The launcher does not expose the original channel/referrer policy.
    // Never invent a full Referer (which could disclose query credentials).
    const referrer = "";
    const sameOrigin = bc === top && webPrincipal(top.currentWindowGlobal?.documentPrincipal) &&
      page && page.scheme === uri.scheme && page.asciiHost === uri.asciiHost &&
      page.port === uri.port;
    // Cookie service enumeration cannot reproduce cross-site SameSite,
    // partition or redirect decisions. Only replay same-origin cookies;
    // cross-origin downloads are fetched anonymously, never with guessed credentials.
    if (uri.userPass) {
      report("download-blocked", { tabId: t.id, reason: "unsupported-scheme" });
      return;
    }
    report("download-request", {
      tabId: t.id, documentId: DngTabs.documentId(t), url: uri.spec, referrer,
      suggestedName: String(suggestedName || "").slice(0, 255), mimeType: String(mimeType || "").slice(0, 255),
      totalBytes: Number.isSafeInteger(totalBytes) && totalBytes >= 0 ? totalBytes : -1,
      cookies: sameOrigin ? cookiesFor(uri, top.originAttributes) : [], userAgent: userAgent(),
      private: top.originAttributes.privateBrowsingId > 0,
    });
  }
  // The transfer's temporary file: only a ".part" file directly in the
  // host's own temporary directory is ever removed.
  function removePartFile(file) {
    let tmp = null;
    try { tmp = Services.dirsvc.get("TmpD", Ci.nsIFile); } catch (e) {}
    if (!file || !tmp || !file.leafName.endsWith(".part") || !file.parent?.equals(tmp)) return;
    const remove = () => { try { if (file.exists()) file.remove(false); } catch (e) {} };
    remove();
    // The background saver may still be closing it.
    setTimeout(remove, 500);
    setTimeout(remove, 3000);
  }
  function intercept(launcher) {
    // Not from within the dialog call: the handler drops its dialog on cancel.
    Services.tm.dispatchToMainThread(() => {
      let details = null;
      let partFile = null;
      try {
        details = [launcher.source, launcher.suggestedFileName, launcher.MIMEInfo?.MIMEType,
          launcher.contentLength, launcher.browsingContextId];
        partFile = launcher.targetFile;
      } catch (e) {}
      try { launcher.cancel(Cr.NS_BINDING_ABORTED); } catch (e) {}
      removePartFile(partFile);
      if (details) forwardDownload(...details);
    });
  }
  const helperAppDialog = {
    QueryInterface: ChromeUtils.generateQI(["nsIHelperAppLauncherDialog"]),
    show(launcher) { intercept(launcher); },
    promptForSaveToFileAsync(launcher) { intercept(launcher); },
  };
  async function guardDownloadList() {
    const { Downloads } = ChromeUtils.importESModule("resource://gre/modules/Downloads.sys.mjs");
    const list = await Downloads.getList(Downloads.ALL);
    await list.addView({
      onDownloadAdded(download) {
        // Only the dialog above may start a download, and it never does.
        const running = !download.stopped;
        download.finalize(true).catch(() => {}).then(() => list.remove(download)).catch(() => {});
        if (!running) return;  // e.g. a stored entry of an earlier session
        let uri = null;
        try { uri = Services.io.newURI(download.source.url); } catch (e) {}
        forwardDownload(uri, PathUtils.filename(download.target.path || ""), download.contentType,
          download.totalBytes, download.source.browsingContextId);
      },
    });
  }

  // ---- Permissions --------------------------------------------------------

  function cancelPermission(id, notify) {
    const p = permissions.get(id);
    if (!p) return;
    permissions.delete(id);
    try { p.request.cancel(); } catch (e) {}
    if (notify) report("permission-cancelled", { tabId: p.tabId, permissionId: id });
  }
  function promptForPermission(request) {
    const types = request.types.QueryInterface(Ci.nsIArray);
    const type = types.length === 1 ? types.queryElementAt(0, Ci.nsIContentPermissionType).type : "";
    const kind = PERMISSION_KINDS[type];
    const t = request.element ? DngTabs.tabForBrowser(request.element) : null;
    const wg = t?.browser.browsingContext?.currentWindowGlobal;
    const principal = request.principal;
    // Only the tab's current top-level document (or a same-origin frame of
    // it); a notification only from a user gesture. Tor profiles deny host
    // geolocation/notification permissions fail-closed.
    if (isTorProfileMode() || !enabled || !kind || !t || !wg || t.crashed || request.isRequestDelegatedToUnsafeThirdParty ||
        !webPrincipal(principal) || !webPrincipal(wg.documentPrincipal) || !principal.equals(wg.documentPrincipal) ||
        (kind === "notifications" && !request.hasValidTransientUserGestureActivation) ||
        [...permissions.values()].filter(p => p.tabId === t.id).length >= MAX_PENDING_PER_TAB) {
      request.cancel();
      return;
    }
    // A page can request permission before the next 200 ms state poll.
    // Publish the authoritative native document first on the same ordered
    // IPC stream; Qt must never accept a mismatched/stale document ID.
    ipcReportState(pageState(t.browser), t);
    const id = randomId();
    const origin = principal.originNoSuffix;
    permissions.set(id, { request, tabId: t.id, documentId: String(wg.innerWindowId), principal, kind });
    if (!report("permission-request", { tabId: t.id, documentId: String(wg.innerWindowId), permissionId: id,
      kind, origin })) {
      cancelPermission(id, false);
      return;
    }
    try { request.notifyShown(); } catch (e) {}
  }
  const permissionPrompt = {
    QueryInterface: ChromeUtils.generateQI(["nsIContentPermissionPrompt"]),
    prompt(request) {
      try {
        promptForPermission(request);
      } catch (e) {
        try { request.cancel(); } catch (e2) {}
      }
    },
  };
  // DaliNira's answer; granted only for the very document that asked.
  function answerPermission(t, msg) {
    if (typeof msg.permissionId !== "string" || !/^[0-9a-f]{32}$/.test(msg.permissionId) ||
        typeof msg.grant !== "boolean" || typeof msg.remember !== "boolean") throw new Error("invalid-argument");
    const p = permissions.get(msg.permissionId);
    if (!p || p.tabId !== t.id) throw new Error("unknown-permission");
    permissions.delete(msg.permissionId);
    const wg = t.browser.browsingContext?.currentWindowGlobal;
    const current = wg && String(wg.innerWindowId) === p.documentId && webPrincipal(wg.documentPrincipal) &&
      p.principal.equals(wg.documentPrincipal);
    if (!msg.grant || !current) {
      // A block DaliNira remembers is "denied" to the page for this Gecko
      // session (else "default", as a dismissed prompt).
      if (current && msg.remember && p.kind === "notifications") {
        Services.perms.addFromPrincipal(p.principal, "desktop-notification", Services.perms.DENY_ACTION,
          Services.perms.EXPIRE_SESSION);
      }
      p.request.cancel();
      return false;
    }
    // A granted notification permission lasts this Gecko session; DaliNira
    // keeps the remembered decision (and asks again in the next session).
    if (p.kind === "notifications") {
      Services.perms.addFromPrincipal(p.principal, "desktop-notification", Services.perms.ALLOW_ACTION,
        Services.perms.EXPIRE_SESSION);
    }
    p.request.allow();
    return true;
  }

  // ---- Zoom and find ------------------------------------------------------

  function applyZoom(t) {
    const bc = t.browser.browsingContext;
    // A replaced browsing context (process switch) starts at 100 %.
    if (t.zoom && bc && Math.abs(bc.fullZoom - t.zoom) > 0.001) bc.fullZoom = t.zoom;
  }
  function setZoom(t, value) {
    if (typeof value !== "number" || !Number.isFinite(value) || value < 0.3 || value > 5) {
      throw new Error("invalid-argument");
    }
    t.zoom = value;
    applyZoom(t);
    return t.browser.browsingContext?.fullZoom ?? value;
  }
  function find(t, msg) {
    if (typeof msg.text !== "string" || !msg.text || msg.text.length > 1024 ||
        typeof msg.backwards !== "boolean" || typeof msg.caseSensitive !== "boolean" ||
        typeof msg.again !== "boolean" || !Number.isSafeInteger(msg.findSequence) || msg.findSequence < 1) {
      throw new Error("invalid-argument");
    }
    const finder = t.browser.finder;
    if (!t.findListener) {
      t.findListener = {
        onFindResult(result) {
          if (!t.find || t.find.documentId !== DngTabs.documentId(t) || result.searchString !== t.find.text) return;
          t.find.found = result.result !== Ci.nsITypeAheadFind.FIND_NOTFOUND;
          finder.requestMatchesCount(t.find.text, { linksOnly: false });
        },
        onMatchesCountResult(result) {
          if (!t.find || t.find.documentId !== DngTabs.documentId(t) || result.searchString !== t.find.text) return;
          const total = Math.min(Math.max(Number(result.total) || 0, 0), 1000000);
          // Gecko's own count after a search can lag the match it just found:
          // a found match is never reported as none (the next count follows).
          if (t.find.found && total === 0) return;
          const current = Math.min(Math.max(Number(result.current) || 0, 0), total);
          report("find-result", { tabId: t.id, documentId: t.find.documentId, findSequence: t.find.sequence,
            current, total, found: !!t.find.found && total > 0 });
        },
        onHighlightFinished() {},
        onCurrentSelection() {},
      };
      finder.addResultListener(t.findListener);
    }
    t.find = { text: msg.text, sequence: msg.findSequence, documentId: DngTabs.documentId(t), found: false };
    finder.caseSensitive = msg.caseSensitive;
    if (msg.again) finder.findAgain(msg.text, msg.backwards, false, false);
    else finder.fastFind(msg.text, false, false);
  }
  function clearFind(t) {
    t.find = null;
    try { t.browser.finder.removeSelection(false); } catch (e) {}
  }

  // ---- Favicons -----------------------------------------------------------

  // From the tab's current top-level document's own actor; its PNG was
  // fetched and scaled in its (sandboxed) content process.
  function receiveFavicon(actor, message) {
    const wg = actor.manager;
    const bc = wg?.browsingContext;
    const t = tabOf(bc);
    if (!enabled || !t || message.name !== "Favicon:Icon" || bc !== bc.top || bc !== t.browser.browsingContext ||
        bc.currentWindowGlobal !== wg || !webPrincipal(wg.documentPrincipal)) return;
    const png = message.data?.png;
    if (!ArrayBuffer.isView(png) || png.byteLength < 8 || png.byteLength > MAX_FAVICON_BYTES) return;
    const bytes = new Uint8Array(png.buffer, png.byteOffset, png.byteLength);
    const signature = [0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a];
    if (signature.some((b, i) => bytes[i] !== b)) return;
    const documentId = String(wg.innerWindowId);
    if (t.faviconDocument !== documentId) { t.faviconDocument = documentId; t.faviconCount = 0; }
    if (++t.faviconCount > MAX_FAVICONS_PER_DOCUMENT) return;
    let binary = "";
    for (let i = 0; i < bytes.length; i += 8192) binary += String.fromCharCode.apply(null, bytes.subarray(i, i + 8192));
    report("favicon", { tabId: t.id, documentId, png: btoa(binary) });
  }

  // ---- Lifecycle ----------------------------------------------------------

  function register(cid, description, contract, object) {
    const registrar = Components.manager.QueryInterface(Ci.nsIComponentRegistrar);
    registrar.registerFactory(Components.ID(cid), description, contract,
      { QueryInterface: ChromeUtils.generateQI(["nsIFactory"]), createInstance: iid => object.QueryInterface(iid) });
  }
  // At startup, before any page: denial and download interception do not
  // wait for DaliNira.
  function install() {
    if (installed) return;
    installed = true;
    try { originalPrompts = Cc["@mozilla.org/embedcomp/prompt-collection;1"].getService(Ci.nsIPromptCollection); } catch (_) {}
    register("{8c2440d9-5b29-49ac-88fe-327fae0b344b}", "DaliNira guarded navigation prompt",
      "@mozilla.org/embedcomp/prompt-collection;1", navigationPrompts);
    register("{8a7f5f61-0d0e-4c5e-9d6e-3f8d6b0f7a21}", "DaliNira download handoff",
      "@mozilla.org/helperapplauncherdialog;1", helperAppDialog);
    register("{4d1c0c5b-5d61-4e0e-a6a4-1f7b9e2c8d33}", "DaliNira permission prompt",
      "@mozilla.org/content-permission/prompt;1", permissionPrompt);
    // Camera, microphone and screen capture: denied in each content process,
    // where getUserMedia asks (DaliNiraMediaChild).
    ChromeUtils.registerProcessActor("DaliNiraMedia", {
      safeForUntrustedWebProcess: true, includeParent: false,
      child: { esModuleURI: "chrome://dng/content/DaliNiraMediaChild.sys.mjs", observers: ["getUserMedia:request"] },
    });
    guardDownloadList().catch(e => dump(`DNG-CORE download list guard failed: ${e}\n`));
    ChromeUtils.registerWindowActor("DaliNiraFavicon", {
      safeForUntrustedWebProcess: true, allFrames: false, includeChrome: false,
      messageManagerGroups: ["browsers"], matches: ["http://*/*", "https://*/*"],
      parent: { esModuleURI: "chrome://dng/content/DaliNiraFaviconParent.sys.mjs" },
      child: { esModuleURI: "chrome://dng/content/DaliNiraFaviconChild.sys.mjs",
        events: { pageshow: {}, DOMLinkAdded: {}, DOMLinkChanged: {} } },
    });
  }
  function negotiate(features) {
    enabled = Array.isArray(features) && features.includes(FEATURE);
  }
  // Every 200 ms per tab: zoom survives a replaced browsing context; a
  // permission request of a document that is gone is denied.
  function poll(t) {
    applyZoom(t);
    const documentId = DngTabs.documentId(t);
    const navigation = confirmedNavigations.get(t.browser);
    if (navigation && (navigation.document !== documentId || navigation.expires < performance.now())) retireNavigation(t);
    for (const [id, p] of permissions) {
      if (p.tabId === t.id && p.documentId !== documentId) cancelPermission(id, true);
    }
  }
  function retire(t) {
    retireNavigation(t);
    for (const [id, p] of permissions) if (p.tabId === t.id) cancelPermission(id, false);
    if (t.findListener) {
      try { t.browser.finder.removeResultListener(t.findListener); } catch (e) {}
      t.findListener = null;
    }
    t.find = null;
  }

  // A permission request of the tab waits for DaliNira's answer (it is bound
  // to the tab's browser element: a tab move waits for it).
  function hasPendingPermission(t) {
    for (const p of permissions.values()) if (p.tabId === t.id) return true;
    return false;
  }
  // Find in page ends with the browser element it ran in (a tab move).
  function endFind(t) {
    if (t.findListener) {
      try { t.browser.finder.removeResultListener(t.findListener); } catch (e) {}
      t.findListener = null;
    }
    clearFind(t);
  }
  // "Save link as" (page tools): a link of tab `t`'s page, handed over exactly
  // as a download the page starts itself.
  function saveLink(t, url) {
    let uri = null;
    try { uri = typeof url === "string" && url.length <= 8192 ? Services.io.newURI(url) : null; } catch (e) {}
    if (!uri || !(uri.schemeIs("https") || uri.schemeIs("http")) || uri.userPass) throw new Error("url-rejected");
    forwardDownload(uri, "", "", -1, t.browser.browsingContext.id);
  }
  return { feature: FEATURE, get enabled() { return enabled; }, install, negotiate, poll, retire,
    setZoom, find, clearFind, endFind, answerPermission, receiveFavicon, hasPendingPermission, saveLink,
    confirmNavigation, retireNavigation, permitUnload };
})();
// The favicon parent actor reaches it through its window (DngNewTab alike).
window.DngCore = DngCore;
