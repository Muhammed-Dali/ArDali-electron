/* Native lifecycle mechanics; policy/UI remain in the shared Qt manager. */
"use strict";
const DngLifecycle = (() => {
  const feature = "lifecycle-freeze-v1";
  const discardFeature = "lifecycle-discard-v1";
  const { DaliNiraSessionState } = ChromeUtils.importESModule("chrome://dng/content/DaliNiraSessionState.sys.mjs");
  const { SessionHistory } = ChromeUtils.importESModule("resource://gre/modules/sessionstore/SessionHistory.sys.mjs");
  const { SessionStoreHelper } = ChromeUtils.importESModule("resource://gre/modules/sessionstore/SessionStoreHelper.sys.mjs");
  let enabled = false;
  let discardEnabled = false;
  function state(t) { return t.lifecycleDiscarded ? "discarded" : t.lifecycleFrozen ? "frozen" : "active"; }
  function cachedPage(t) {
    if (!t?.lifecycleSaved) return null;
    if (t.lifecycleDiscarded)
      return { ...t.lifecycleSaved.page, pid: null, loading: !!t.lifecycleWake };
    const live = livePageState(t.browser);
    if (!live.documentURI || live.documentURI === "about:blank") {
      // Retain the tab's display metadata while the restored entry loads,
      // but its native identity/principal/loading state belongs to the new
      // context. In particular, Stop must not leave a permanent spinner.
      return { ...live, uri: t.lifecycleSaved.page.uri, title: t.lifecycleSaved.page.title,
        loading: !!t.lifecycleRestoring || !!live.loading };
    }
    t.lifecycleRestoring = false;
    t.lifecycleSaved = null;
    return null;
  }
  function interruptRestore(t) {
    if (t.lifecycleRestore) t.lifecycleRestore.interrupted = true;
    t.lifecycleRestoring = false;
  }
  async function until(predicate) {
    const deadline = Date.now() + 2000;
    while (!predicate()) {
      if (Date.now() >= deadline) throw Error("lifecycle-timeout");
      await new Promise(resolve => setTimeout(resolve, 10));
    }
  }
  function tree(t) {
    const top = t.browser.browsingContext;
    const contexts = top?.getAllBrowsingContextsInSubtree() || [];
    if (!contexts.length || contexts.length > 128) throw Error("tab-busy");
    const globals = contexts.map(bc => bc.currentWindowGlobal);
    if (globals.some(wg => !wg || !wg.osPid || wg.documentPrincipal.isSystemPrincipal)) throw Error("tab-busy");
    // Suspend traverses ALL descendant contexts visible to its process,
    // including descendants below a remote hop (A -> B -> A). Query only
    // roots without a same-process ancestor, so no window is suspended twice.
    const roots = globals.filter(wg => {
      for (let bc = wg.browsingContext.parent; bc; bc = bc.parent)
        if (bc.currentWindowGlobal?.osPid === wg.osPid) return false;
      return true;
    });
    return { roots, signature: globals.map(wg => String(wg.innerWindowId)).join(":") };
  }
  async function bounded(promise) {
    let timer;
    try {
      return await Promise.race([promise, new Promise((_, reject) => {
        timer = setTimeout(() => reject(Error("lifecycle-timeout")), 2000);
      })]);
    } finally { clearTimeout(timer); }
  }
  async function apply(wg, state) {
    if (!wg.isCurrentGlobal) return;
    return wg.getActor("DaliNiraPage").sendQuery("Page:Lifecycle",
      { documentId: String(wg.innerWindowId), state });
  }
  function publish(t) {
    if (DngTabs.tabs.get(t.id) === t) ipcReportState(pageState(t.browser), t);
  }
  function resume(t) {
    if (t.lifecycleWake) return t.lifecycleWake;
    if (t.lifecycleDiscarded) return wake(t);
    if (t.lifecycleResume) return t.lifecycleResume;
    if (!t.lifecycleBusy && !t.lifecycleFrozen && !(t.lifecycleRoots?.length)) return Promise.resolve();
    t.lifecycleEpoch = (t.lifecycleEpoch || 0) + 1;
    t.lifecycleDesired = "active";
    let current = [];
    try { current = tree(t).roots; } catch (e) {}
    const roots = [...new Set([...(t.lifecycleRoots || []), ...current])];
    t.lifecycleResume = (async () => {
      await bounded(Promise.all(roots.map(wg => apply(wg, "active").catch(e => {
        if (wg.isCurrentGlobal) throw e;
      }))));
      t.lifecycleRoots = [];
      t.lifecycleFrozen = false;
      t.lifecycleDocument = "";
      publish(t);
    })().finally(() => { t.lifecycleResume = null; });
    return t.lifecycleResume;
  }
  function wake(t) {
    const saved = t.lifecycleSaved, dead = t.browser;
    t.lifecycleEpoch = (t.lifecycleEpoch || 0) + 1;
    t.lifecycleWake = (async () => {
      // Native session-store binds the permanent key when the context is
      // created; assigning it after insertion breaks the next flush cycle.
      const browser = createBrowser(saved.page.uri, { display: t.display, permanentKey: saved.key });
      t.browser = browser;
      if (t.audioBootstrap) DngPageOperations.configureAudio(t, t.audioBootstrap);
      const presented = DngTabs.isActive(t) && t.presented !== false;
      browser.style.visibility = presented ? "visible" : "hidden";
      browser.preserveLayers(presented);
      browser.docShellIsActive = presented;
      if (!presented) browser.removeAttribute("primary");
      attachProgressListener(browser, t);
      try {
        await until(() => !DngTabs.tabs.has(t.id) || t.browser !== browser ||
          (browser.browsingContext?.currentWindowGlobal && browser.browsingContext.sessionHistory));
        if (DngTabs.tabs.get(t.id) !== t || t.browser !== browser) throw Error("stale-document");
        const bc = browser.browsingContext;
        browser.stop();
        SessionHistory.restoreFromParent(bc.sessionHistory, saved.history);
        if (saved.data.storage) SessionStoreUtils.restoreSessionStorageFromParent(bc, saved.data.storage);
        await bounded(SessionStoreUtils.restoreDocShellState(bc, saved.page.uri, saved.data.disallow || ""));
        if (DngTabs.tabs.get(t.id) !== t || t.browser !== browser) throw Error("stale-document");
        bc.fullZoom = t.zoom || saved.zoom;
        DngNewTab.intent(t, "recover_tab");
        // The resource transition is complete once the new frame loader and
        // history exist and native restore has started. Page loading follows
        // the normal progress/error path, as it does after Chromium discard.
        const restore = { browser, interrupted: false };
        t.lifecycleRestore = restore;
        const restoring = SessionStoreUtils.initializeRestore(bc,
          SessionStoreHelper.buildRestoreData(saved.data.formdata, saved.data.scroll));
        t.lifecycleDiscarded = false;
        t.lifecycleRestoring = true;
        const complete = () => { if (t.lifecycleRestore === restore) t.lifecycleRestore = null; };
        restoring.then(complete, e => {
          if (DngTabs.tabs.get(t.id) === t && t.browser === browser && !restore.interrupted)
            ipcTabSend(t, "load-error", { error: "restore-failed", url: saved.page.uri });
          complete();
        });
        if (gBrowser === dead) gBrowser = browser;
        publish(t);
      } catch (e) {
        if (DngTabs.tabs.get(t.id) === t && t.browser === browser) {
          DngTabs.detach(t);
          unhookBrowser(browser);
          browser.remove();
          t.browser = dead;
          t.lifecycleDiscarded = true;
          t.lifecycleRestoring = false;
          t.lifecycleRestore = null;
          publish(t);
        }
        throw e;
      }
    })().finally(() => { t.lifecycleWake = null; });
    return t.lifecycleWake;
  }
  function canSleep(t, browser) {
    const principal = browser.browsingContext?.currentWindowGlobal?.documentPrincipal;
    const media = browser.browsingContext?.mediaController;
    return !(DngTabs.isActive(t) && t.presented !== false) && !t.recovering && !t.lifecycleRestoring &&
      !pageState(browser).loading && t.progress.phase === "stop" && !media?.isAudible && !media?.isPlaying &&
      !DngCore.hasPendingPermission(t) && principal?.isContentPrincipal &&
      (principal.schemeIs("http") || principal.schemeIs("https"));
  }
  async function discard(t, msg) {
    if (!discardEnabled || typeof msg.manual !== "boolean" || typeof msg.discard !== "boolean" ||
        (msg.discard && !msg.manual)) throw Error("invalid-argument");
    if (t.lifecycleDiscarded) return;
    // A frozen document must run before native unload/form/session-state work.
    await resume(t);
    const browser = t.browser, documentId = DngTabs.documentId(t);
    if (t.lifecycleSerial !== msg.serial || documentId !== msg.documentId || !canSleep(t, browser) || t.lifecycleBusy || t.lifecycleWake)
      throw Error("tab-busy");
    const epoch = t.lifecycleEpoch = (t.lifecycleEpoch || 0) + 1;
    const current = () => t.lifecycleSerial === msg.serial && t.lifecycleEpoch === epoch && DngTabs.tabs.get(t.id) === t &&
      t.browser === browser && DngTabs.documentId(t) === documentId && canSleep(t, browser);
    t.lifecycleBusy = true;
    try {
      if (browser.hasBeforeUnload) {
        if (!msg.discard) throw Error("beforeunload-confirmation-required");
        if (!(await bounded(browser.asyncPermitUnload("unload"))).permitUnload) throw Error("unload-refused");
        if (!current()) throw Error("stale-document");
      }
      const data = await bounded(DaliNiraSessionState.capture(browser));
      if (!current()) throw Error("stale-document");
      // Repeat the shared read immediately before releasing resources. An
      // unknown result never permits discard; automatic sleep preserves edits.
      const forms = await bounded(DngPageOperations.command(t, { documentId, operation: "unsaved-input" }));
      if (!current() || typeof forms.value !== "boolean") throw Error("stale-document");
      if (!msg.manual && forms.value) throw Error("tab-busy");
      const bc = browser.browsingContext;
      const history = SessionHistory.collectFromParent(bc.currentURI.spec, true, bc.sessionHistory);
      if (!history.entries.length || !history.index) throw Error("tab-busy");
      const page = pageState(browser);
      t.lifecycleSaved = { history, data, page, documentId, key: browser.permanentKey, zoom: bc.fullZoom,
        ...(DngKeys.testInput ? { oldContext: bc } : {}) };
      DngNewTab.intent(t, "recover_tab");
      DngCore.endFind(t);
      DngTabs.detach(t);
      unhookBrowser(browser);
      browser.preserveLayers(false);
      browser.destroy();
      browser.remove();
      t.lifecycleDiscarded = true;
      t.lifecycleFrozen = false;
      t.lifecycleRoots = [];
      await until(() => bc.isDiscarded && !browser.frameLoader && !browser.browsingContext);
      if (t.lifecycleEpoch !== epoch) throw Error("stale-document");
      publish(t);
    } finally { t.lifecycleBusy = false; }
  }
  async function command(t, msg) {
    if (!enabled || !["active", "frozen", ...(discardEnabled ? ["discarded"] : [])].includes(msg.state) ||
        !Number.isSafeInteger(msg.serial) || msg.serial < 1 || msg.serial <= (t.lifecycleSerial || 0))
      throw Error("invalid-argument");
    if (msg.state === "discarded" && (typeof msg.manual !== "boolean" || typeof msg.discard !== "boolean" ||
        (msg.discard && !msg.manual))) throw Error("invalid-argument");
    if (msg.documentId !== DngTabs.documentId(t) || t.crashed || t.closing || t.moving)
      throw Error("stale-document");
    t.lifecycleSerial = msg.serial;
    if (msg.state === "active") {
      await resume(t);
      return { state: "active", documentId: DngTabs.documentId(t), serial: msg.serial };
    }
    if (msg.state === "discarded") {
      await discard(t, msg);
      return { state: "discarded", documentId: DngTabs.documentId(t), serial: msg.serial };
    }
    const browser = t.browser, documentId = DngTabs.documentId(t);
    const principal = browser.browsingContext.currentWindowGlobal?.documentPrincipal;
    const media = browser.browsingContext.mediaController;
    if ((DngTabs.isActive(t) && t.presented !== false) || t.recovering || pageState(browser).loading || t.progress.phase !== "stop" ||
        media?.isAudible || media?.isPlaying ||
        DngCore.hasPendingPermission(t) || !principal?.isContentPrincipal ||
        !(principal.schemeIs("http") || principal.schemeIs("https"))) throw Error("tab-busy");
    if (t.lifecycleBusy || t.lifecycleResume) throw Error("tab-busy");
    const before = tree(t);
    if (t.lifecycleFrozen && t.lifecycleSignature === before.signature)
      return { state: "frozen", documentId, serial: msg.serial };
    const epoch = t.lifecycleEpoch = (t.lifecycleEpoch || 0) + 1;
    t.lifecycleDesired = "frozen";
    t.lifecycleBusy = true;
    t.lifecycleRoots = before.roots;
    try {
      await bounded(Promise.all(before.roots.map(wg => apply(wg, "frozen"))));
      if (t.lifecycleEpoch !== epoch || DngTabs.tabs.get(t.id) !== t || t.browser !== browser ||
          (DngTabs.isActive(t) && t.presented !== false) || DngTabs.documentId(t) !== documentId || tree(t).signature !== before.signature)
        throw Error("stale-document");
      t.lifecycleFrozen = true;
      t.lifecycleDocument = documentId;
      t.lifecycleSignature = before.signature;
      publish(t);
      return { state: "frozen", documentId, serial: msg.serial };
    } catch (e) {
      await resume(t);
      throw e;
    } finally { t.lifecycleBusy = false; }
  }
  function poll(t) {
    if (t.lifecycleDiscarded || t.lifecycleWake) return;
    cachedPage(t);
    if (!t.lifecycleFrozen || t.lifecycleResume) return;
    let changed = true;
    try { changed = tree(t).signature !== t.lifecycleSignature; } catch (e) {}
    if (t.crashed || (DngTabs.isActive(t) && t.presented !== false) || DngTabs.documentId(t) !== t.lifecycleDocument || changed)
      resume(t).catch(e => dump("DNG-LIFECYCLE " + e + "\n"));
  }
  async function test(t, msg = {}) {
    if (!DngKeys.testInput || !enabled) throw Error("invalid-argument");
    if ("metadataOnly" in msg && typeof msg.metadataOnly !== "boolean") throw Error("invalid-argument");
    if (msg.metadataOnly) {
      const bc = t.browser.browsingContext, wg = bc?.currentWindowGlobal;
      return { state: state(t), documentId: DngTabs.documentId(t), nativeDocumentId: String(wg?.innerWindowId || ""),
        nativeDocumentURI: wg?.documentURI.spec || "", nativeLoading: bc?.webProgress.isLoadingDocument || false,
        loading: pageState(t.browser).loading, connected: t.browser.isConnected, hasFrameLoader: !!t.browser.frameLoader,
        historyIndex: bc?.sessionHistory?.index ?? null, historyCount: bc?.sessionHistory?.count ?? null };
    }
    if (t.lifecycleDiscarded) return { state: "discarded", frames: [], documentId: DngTabs.documentId(t),
      hasFrameLoader: !!t.browser.frameLoader, connected: t.browser.isConnected,
      contextDiscarded: t.lifecycleSaved.oldContext.isDiscarded, historyIndex: t.lifecycleSaved.history.index - 1,
      historyCount: t.lifecycleSaved.history.entries.length, zoom: t.lifecycleSaved.zoom };
    const frames = await bounded(Promise.all(t.browser.browsingContext.getAllBrowsingContextsInSubtree().map(async bc => {
      const wg = bc.currentWindowGlobal;
      const data = await wg.getActor("DaliNiraPage").sendQuery("Page:LifecycleTest", { documentId: String(wg.innerWindowId) });
      return { documentId: String(wg.innerWindowId), pid: wg.osPid, ...data };
    })));
    return { frames, roots: tree(t).roots.length, state: t.lifecycleFrozen ? "frozen" : "active",
      storageLimit: Services.prefs.getIntPref("browser.sessionstore.dom_storage_limit"),
      sandboxLevel: Services.prefs.getIntPref("security.sandbox.content.level"),
      hasFrameLoader: !!t.browser.frameLoader, connected: t.browser.isConnected,
      busy: !!t.lifecycleBusy || !!t.lifecycleResume, serial: t.lifecycleSerial || 0,
      historyIndex: t.browser.browsingContext.sessionHistory.index, historyCount: t.browser.browsingContext.sessionHistory.count,
      zoom: t.browser.browsingContext.fullZoom, documentId: DngTabs.documentId(t), url: t.browser.browsingContext.currentURI.spec };
  }
  async function testCase(t, msg) {
    if (!DngKeys.testInput || !discardEnabled) throw Error("invalid-argument");
    const wg = t.browser.browsingContext?.currentWindowGlobal;
    const result = await bounded(wg.getActor("DaliNiraPage").sendQuery("Page:LifecycleCase",
      { documentId: DngTabs.documentId(t), case: msg.case }));
    if (msg.case === "history") {
      await bounded(Promise.all(t.browser.browsingContext.getAllBrowsingContextsInSubtree().map(bc => {
        const frame = bc.currentWindowGlobal;
        return frame.getActor("DaliNiraPage").sendQuery("Page:LifecycleCase", { documentId: String(frame.innerWindowId), case: "storage" });
      })));
    }
    return result;
  }
  return { feature, discardFeature, command, resume, poll, test, testCase, cachedPage, state, interruptRestore, get enabled() { return enabled; },
    get discardEnabled() { return discardEnabled; },
    negotiate(features) {
      enabled = Array.isArray(features) && features.includes(feature);
      discardEnabled = enabled && features.includes(discardFeature);
    } };
})();
