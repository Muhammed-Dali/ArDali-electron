/* Host-owned tab registry. Web content never receives this object or IPC. */
"use strict";
const DngTabs = (() => {
  const tabs = new Map();
  const MAX_TABS = 32;
  const ID = /^tab-[0-9a-f]{32}$/;
  let activeId = null;  // the tab the embedder last selected, in any display window
  let quitting = false;

  // <dng-test-hooks>
  let uboActorRegistered = false;
  function uboFixtureActor(global) {
    if (!uboActorRegistered) {
      const module = { esModuleURI: "chrome://dng/content/DaliNiraUboTest.sys.mjs" };
      ChromeUtils.registerWindowActor("DaliNiraUboTest", {
        allFrames: false, includeChrome: false, matches: ["moz-extension://*/*"],
        messageManagerGroups: ["webext-browsers", "browsers"], parent: module, child: module,
      });
      uboActorRegistered = true;
    }
    return global.getActor("DaliNiraUboTest");
  }
  function testUboPower(tab, popup, global, click) {
    if (tab.browser.currentURI.host !== "lang-password-ubo.invalid" || popup?.tab !== tab ||
        popup.panel.state !== "open" || global?.documentURI?.filePath !== "/popup-fenix.html")
      return { ready: false, off: false };
    return uboFixtureActor(global).sendQuery(click ? "ClickPower" : "PowerState");
  }
  // </dng-test-hooks>

  function notify(type, data) {
    if (DngIpc.connected && DngIpc.protocol >= 2) DngIpc.send(type, data);
  }
  function tabForBrowser(browser) {
    return [...tabs.values()].find(t => t.browser === browser);
  }
  // The selected tab of its display window (every display has its own).
  function isActive(t) {
    return !!t && t.display.activeTabId === t.id;
  }
  // multi-window-v1: the display window of a tab, by the id DaliNira issued.
  function windowOf(display) {
    return DngDisplays.enabled ? { windowId: display.windowId } : {};
  }
  function summary(t) {
    const s = pageState(t.browser);
    return { tabId: t.id, url: (s.uri || "").slice(0, 512),
      title: s.title.slice(0, 128), loading: !!s.loading, active: isActive(t), ...windowOf(t.display) };
  }
  function list(requestId) {
    notify("tabs-list", { tabs: [...tabs.values()].map(summary), activeTabId: activeId,
      ...(requestId ? { requestId } : {}) });
  }
  // Selects a tab within its own display window; other displays keep theirs.
  function activate(id) {
    const t = tabs.get(id);
    if (!t) return false;
    DngFullscreen.activation(t);
    if (t.lifecycleDiscarded) {
      activeId = id;
      t.display.activeTabId = id;
      t.presented = true;
      for (const item of tabs.values()) {
        if (item === t || item.display !== t.display || item.lifecycleDiscarded) continue;
        item.presented = false;
        item.browser.style.visibility = "hidden";
        item.browser.preserveLayers(false);
        item.browser.docShellIsActive = false;
        item.browser.removeAttribute("primary");
      }
      DngLifecycle.resume(t).then(() => {
        if (tabs.get(id) === t && t.display.activeTabId === id) activate(id);
      }).catch(e => ipcTabSend(t, "load-error", { error: "restore-failed", url: t.lastUrl }));
      return true;
    }
    if (DngLifecycle.enabled) DngLifecycle.resume(t).catch(e => dump("DNG-LIFECYCLE activation " + e + "\n"));
    DngNewTab.activation();
    activeId = id;
    t.display.activeTabId = id;
    for (const item of tabs.values()) {
      if (item.display !== t.display) continue;
      const selected = item === t;
      item.presented = selected;
      item.browser.style.visibility = selected ? "visible" : "hidden";
      item.browser.preserveLayers(selected);
      item.browser.docShellIsActive = selected;
      if (selected) item.browser.setAttribute("primary", "true");
      else item.browser.removeAttribute("primary");
    }
    gBrowser = t.browser;
    gLastUrl = t.lastUrl;
    gLastState = "";
    t.ipcState = "";
    t.errorDocument = ""; // Re-report an existing failure when this tab is selected.
    notify("active-tab-changed", { tabId: id, ...windowOf(t.display) });
    ipcReportState(pageState(t.browser), t);
    ipcReportGeometry(t.display);
    t.browser.focus();
    // Switching does not load a URI, replace a browser, or recreate a context.
    return true;
  }
  function create(url = "about:blank", options = {}) {
    if (tabs.size >= MAX_TABS) throw new Error("tab-limit");
    const id = "tab-" + Services.uuid.generateUUID().toString().replace(/[{}-]/g, "");
    const display = options.display || DngDisplays.primary;
    const t = { id, browser: null, display, lastUrl: url, ipcState: "", errorDocument: "",
      // Toolkit's extension code (TabTrackerBase.awaitTabReady, tabs.insertCSS,
      // browser actions) reads a native tab's browser as linkedBrowser.
      get linkedBrowser() { return this.browser; },
      progress: { phase: "stop", value: 1, ok: true, status: "0x0" },
      progressObjects: new Set(), listener: null, recovering: false, crashed: false };
    t.browser = createBrowser(url, { ...options, display });
    tabs.set(id, t);
    if (options.audioBootstrap) DngPageOperations.configureAudio(t, options.audioBootstrap);
    notify("tab-created", { ...summary(t), source: options.source || "embedder",
      ...(options.source === "extension" ? { select: options.activate !== false || !display.activeTabId } : {}),
      ...(options.requestId ? { requestId: options.requestId } : {}),
      ...(options.openerTabId ? { openerTabId: options.openerTabId } : {}) });
    attachProgressListener(t.browser, t);
    if (options.activate !== false || !display.activeTabId) activate(id);
    else {
      t.browser.style.visibility = "hidden";
      t.browser.preserveLayers(false);
      t.browser.docShellIsActive = false;
      t.browser.removeAttribute("primary");
    }
    if (!options.skipLoad) t.browser.fixupAndLoadURIString(url, systemLoadOptions());
    return t;
  }
  function detach(t) {
    DngNetwork.retire(t);
    for (const progress of t.progressObjects) {
      try { progress.removeProgressListener(t.listener); } catch (e) {}
    }
    t.progressObjects.clear();
    t.listener = null;
  }
  // Closes a tab; the next one of its display window is selected in its
  // place. A display keeps at least one tab (an empty one if need be),
  // except while it closes itself.
  function close(id) {
    const t = tabs.get(id);
    if (!t) return false;
    const ids = [...tabs.values()].filter(item => item.display === t.display).map(item => item.id);
    const next = ids[ids.indexOf(id) + 1] || ids[ids.indexOf(id) - 1];
    forget(t);
    t.browser.remove();
    notify("tab-closed", { tabId: id });
    if (activeId === id) activeId = null;
    if (t.display.activeTabId === id) {
      t.display.activeTabId = null;
      if (!t.display.closing) {
        if (next) activate(next);
        else create("about:blank", { display: t.display }); // The host always retains one empty tab.
      }
    }
    retarget();
    return true;
  }
  // Forgets a tab whose browser is gone or about to go.
  function forget(t) {
    if (t.audioBootstrapKey) Services.ppmm.sharedData.delete(t.audioBootstrapKey);
    detach(t);
    DngFullscreen.retire(t);
    DngNewTab.retire(t);
    DngCore.retire(t);
    DngNetwork.retire(t);
    tabs.delete(t.id); // Cancels polling/recovery before destroying the frame.
  }
  // A display window went away without close_window: its browsers went with
  // it. The embedder learns that its tabs and the window are gone.
  function displayLost(display) {
    for (const t of [...tabs.values()]) {
      if (t.display !== display) continue;
      forget(t);
      notify("tab-closed", { tabId: t.id });
      if (activeId === t.id) activeId = null;
    }
    retarget();
    if (DngDisplays.enabled && display.windowId) notify("window-closed", { windowId: display.windowId, reason: "lost" });
  }
  // The documents of a display window's tabs, as for shutdown.
  function documentsOf(display) {
    return Object.fromEntries([...tabs.values()].filter(t => t.display === display).map(t => [t.id, documentId(t)]));
  }
  function sameDocuments(expected, display) {
    const actual = documentsOf(display);
    return !!expected && typeof expected === "object" && !Array.isArray(expected) &&
      Object.keys(expected).length === Object.keys(actual).length &&
      Object.entries(actual).every(([id, document]) => expected[id] === document && document !== "");
  }
  // close_window: guarded exactly like shutdown, for one display window's
  // tabs. The last display window only closes with the session (shutdown).
  async function closeWindow(msg, response) {
    const display = DngDisplays.byId(msg.windowId);
    if (!display) throw new Error("unknown-window");
    if (display.closing || display.unloading) throw new Error("tab-busy");
    response.windowId = display.windowId;
    response.documents = documentsOf(display);
    if (DngDisplays.all().filter(item => !item.closing).length < 2) throw new Error("last-window");
    if (!sameDocuments(msg.documents, display)) throw new Error("stale-document");
    if (DngLifecycle.enabled) {
      await Promise.all([...tabs.values()].filter(t => t.display === display && !t.lifecycleDiscarded).map(t => DngLifecycle.resume(t)));
      if (!sameDocuments(msg.documents, display)) throw new Error("stale-document");
    }
    const owned = () => [...tabs.values()].filter(t => t.display === display);
    {
      display.unloading = true;  // no move into or out of it while its pages decide
      try {
        for (const tab of owned()) if (!(await DngCore.permitUnload(tab, msg.discard === true)))
          throw new Error(msg.discard === true ? "unload-refused" : "beforeunload-confirmation-required");
      } finally {
        display.unloading = false;
      }
      // The confirmation may have taken a while: the same display, the same documents.
      if (DngDisplays.byId(msg.windowId) !== display || !sameDocuments(msg.documents, display)) throw new Error("stale-document");
    }
    display.closing = true;
    for (const t of owned()) close(t.id);
    await DngDisplays.close(display);
    notify("window-closed", { windowId: display.windowId, reason: "closed" });
  }
  // move_tab (tab-move-v1): the tab's live document moves to another display
  // window, as in Firefox's tab adoption (Tabbrowser.adoptTab): its docshell
  // goes to an unloaded placeholder in the target (createPlaceholder) through
  // swapDocShells. The browsing context, its window globals, session history,
  // zoom, content process and every binding by browsing context stay as they
  // are; nothing unloads or reloads. All of it runs in this one turn, so no
  // other command sees the tab half moved. Whether the swap happened is read
  // back, never assumed (swapDocShells swallows a swapFrameLoaders failure):
  // moved, the tab is committed to the target and "tab-moved" follows; still
  // in place, it is restored unchanged ("move-failed"); anywhere else, it is
  // closed and reported closed ("move-failed-tab-closed"), never lost silently.
  function moveTab(t, msg, response) {
    response.windowId = msg.windowId;
    if ("activate" in msg && typeof msg.activate !== "boolean") throw new Error("invalid-argument");
    const target = DngDisplays.byId(msg.windowId);
    if (!target) throw new Error(typeof msg.windowId === "string" && /^win-[0-9a-f]{32}$/.test(msg.windowId)
      ? "unknown-window" : "invalid-argument");
    const source = t.display;
    if (target === source) throw new Error("same-window");
    // A private tab never enters a normal window, nor the other way round.
    if (!!target.private !== !!source.private) throw new Error("move-unsupported");
    const browser = t.browser, bc = browser.browsingContext, wg = bc?.currentWindowGlobal;
    if (!browser.isRemoteBrowser) throw new Error("move-unsupported");
    if (t.crashed || !wg || !browser.frameLoader?.remoteTab) throw new Error("recovery-required");
    // Nothing in progress that holds the tab's element, document or window.
    if (t.moving || t.closing || t.recovering || source.closing || source.unloading || target.unloading ||
        DngNewTab.busy(t) || bc.webProgress?.isLoadingDocument || t.progress?.phase !== "stop")
      throw new Error("tab-busy");
    if (DngCore.hasPendingPermission(t)) throw new Error("permission-pending");
    const fault = t.moveFault;  // tests only (test_move_fault), once
    delete t.moveFault;
    const before = { document: documentId(t), pid: wg.osPid, group: bc.group.id, key: browser.permanentKey };
    t.moving = true;
    let placeholder = null;
    try {
      if (fault === "placeholder") throw new Error("move-failed");
      placeholder = createPlaceholder(target, browser);
      if (!placeholder.frameLoader?.remoteTab || !placeholder.browsingContext || placeholder.browsingContext === bc)
        throw new Error("move-failed");
      // The tab's own listeners and find session belong to the old element.
      unhookBrowser(browser);
      for (const progress of t.progressObjects) {
        try { progress.removeProgressListener(t.listener); } catch (e) {}
      }
      t.progressObjects.clear();
      t.listener = null;
      DngCore.endFind(t);
      try {
        if (fault === "before-swap") throw new Error("injected");
        browser.docShellIsActive = isActive(t);
        if (fault !== "skip-swap") placeholder.swapDocShells(browser);
        if (fault === "after-swap") throw new Error("injected");
      } catch (e) {
        // Where the browsing context is now decides, below.
      }
      const moved = placeholder.browsingContext === bc && bc.embedderElement === placeholder &&
        browser.browsingContext !== bc && bc.group.id === before.group;
      const kept = browser.browsingContext === bc && bc.embedderElement === browser;
      if (moved) {
        // The tab keeps its permanent key; the old element (now holding the
        // placeholder's empty document) goes.
        placeholder.permanentKey = before.key;
        browser.permanentKey = new (Cu.getGlobalForObject(Services).Object)();
        t.browser = placeholder;
        t.display = target;
        hookBrowser(placeholder);
        attachProgressListener(placeholder, t);
        browser.remove();
        placeholder = null;
        finishMove(t, source, target, msg.activate !== false);
        retarget();
        response.documentId = documentId(t);
        if (response.documentId !== before.document || t.browser.browsingContext.currentWindowGlobal?.osPid !== before.pid)
          dump("DNG-MOVE warning: the moved tab's document or process changed\n");
        return;
      }
      if (kept) {
        placeholder.remove();
        placeholder = null;
        hookBrowser(browser);
        attachProgressListener(browser, t);
        browser.docShellIsActive = isActive(t);
        throw new Error("move-failed");
      }
      // Neither element holds the tab's browsing context: the tab is gone.
      placeholder.remove();
      placeholder = null;
      forget(t);
      browser.remove();
      notify("tab-closed", { tabId: t.id });
      if (activeId === t.id) activeId = null;
      if (source.activeTabId === t.id) {
        source.activeTabId = null;
        const next = [...tabs.values()].find(item => item.display === source);
        if (next) activate(next.id);
        else create("about:blank", { display: source });
      }
      retarget();
      throw new Error("move-failed-tab-closed");
    } catch (e) {
      // A placeholder never outlives a failed move.
      if (placeholder) {
        try { placeholder.remove(); } catch (ignored) {}
        if (browser.browsingContext === bc && t.browser === browser && tabs.get(t.id) === t && !t.listener) {
          hookBrowser(browser);
          attachProgressListener(browser, t);
        }
      }
      throw e;
    } finally {
      t.moving = false;
    }
  }
  // After a committed move: DaliNira learns the tab's new window first, then
  // which tabs the two windows select (the source keeps at least one tab).
  function finishMove(t, source, target, select) {
    const sourceTabs = [...tabs.values()].filter(item => item.display === source);
    notify("tab-moved", { tabId: t.id, documentId: documentId(t), fromWindowId: source.windowId, windowId: target.windowId });
    t.ipcState = "";
    if (source.activeTabId === t.id) {
      source.activeTabId = null;
      if (activeId === t.id) activeId = null;
      if (sourceTabs.length) activate(sourceTabs[sourceTabs.length - 1].id);
      else create("about:blank", { display: source }); // The host always retains one empty tab.
    }
    if (select || !target.activeTabId) {
      activate(t.id);
    } else {
      t.browser.style.visibility = "hidden";
      t.browser.preserveLayers(false);
      t.browser.docShellIsActive = false;
      t.browser.removeAttribute("primary");
      ipcReportState(pageState(t.browser), t);
    }
  }
  // create_window: a new display window with the identity DaliNira issued,
  // and its first (empty, selected) tab.
  async function createWindow(msg, response) {
    response.windowId = msg.windowId;
    if (tabs.size >= MAX_TABS) throw new Error("tab-limit");
    if ("private" in msg && typeof msg.private !== "boolean") throw new Error("invalid-argument");
    const display = await DngDisplays.open(msg.windowId, msg.tag, msg.private === true);
    if (!DngIpc.connected) return;
    if (tabs.size >= MAX_TABS) {
      // Another command took the last tab meanwhile: no window without a tab.
      await DngDisplays.close(display);
      throw new Error("tab-limit");
    }
    notify("window-tagged", { windowId: display.windowId, tag: display.tag });
    const t = create("about:blank", { display, source: "window", activate: true });
    response.tabId = t.id;
  }
  function parsedURL(value) {
    if (typeof value !== "string" || !value.trim() || value.length > MAX_URL_LENGTH)
      throw new Error("invalid-argument");
    let uri;
    try {
      uri = Services.uriFixup.getFixupURIInfo(value.trim(),
        Ci.nsIURIFixup.FIXUP_FLAG_FIX_SCHEME_TYPOS).preferredURI;
    } catch (e) {}
    // View source of a web page (as the other engines offer): only when the
    // page it shows is http(s) itself.
    if (uri?.schemeIs("view-source")) {
      let inner = null;
      try { inner = uri.QueryInterface(Ci.nsINestedURI).innermostURI; } catch (e) {}
      if (inner && (inner.schemeIs("http") || inner.schemeIs("https")) && !inner.userPass) return uri;
      throw new Error("url-rejected");
    }
    if (!uri || !(uri.schemeIs("http") || uri.schemeIs("https"))) throw new Error("url-rejected");
    return uri;
  }
  async function commandNow(msg) {
    const response = { command: msg.type,
      ...(typeof msg.requestId === "string" && /^[A-Za-z0-9_-]{1,64}$/.test(msg.requestId)
        ? { requestId: msg.requestId } : {}) };
    try {
      if (msg.protocol !== DngIpc.protocol || ![2, 3].includes(msg.protocol)) throw new Error("invalid-protocol");
      if (typeof msg.requestId !== "string" || !/^[A-Za-z0-9_-]{1,64}$/.test(msg.requestId))
        throw new Error("invalid-argument");
      const schemas = {
        create_tab: ["url", "activate", ...(DngPageOperations.audioEnabled ? ["audioBootstrap"] : []), ...(DngDisplays.enabled ? ["windowId"] : [])], close_tab: ["tabId", ...(msg.protocol === 3 ? ["discard", "documentId"] : [])], activate_tab: ["tabId"],
        load_url: ["tabId", "url", "documentId", "discard"], back: ["tabId", "documentId", "discard"], forward: ["tabId", "documentId", "discard"],
        reload: ["tabId", "documentId", "discard"], stop: ["tabId"], list_tabs: [], shutdown: msg.protocol === 3 ? ["discard", "documents"] : [],
        ...(msg.protocol === 3 ? { recover_tab: ["tabId"], cancel_request: ["targetRequestId"], set_shortcuts: ["shortcuts"],
          extension_action_click: ["tabId"], extension_action_dismiss: ["tabId"], extension_update_install: ["id"],
          extension_manage_ubo: ["operation"], extensions_list: [], extension_manage: ["id", "operation"],
          ...(DngDisplays.enabled ? { create_window: ["windowId", "tag", ...(DngDisplays.privateWindows ? ["private"] : [])],
            close_window: ["windowId", "documents", "discard"] } : {}),
          ...(DngDisplays.embedded ? { present_window: ["windowId", ...(DngDisplays.embeddedSize ? ["width", "height"] : [])] } : {}),
          ...(DngDisplays.tabMove ? { move_tab: ["tabId", "windowId", "documentId", "activate"],
            ...(DngKeys.testInput ? { test_move_fault: ["tabId", "fault"] } : {}) } : {}),
          ...(DngNetwork.enabled ? { network_response: ["tabId", "networkId", "action", "redirectUrl"] } : {}),
          ...(DngNetwork.workerEnabled ? { worker_network_response: ["networkId", "action", "redirectUrl"] } : {}),
          ...(DngPrivacy.enabled ? { set_privacy_policy: ["fingerprinting", "exemptSites", "strictSites", "cookieBlockSites",
            "cookieAllowSites", "scriptBlockSites", ...(DngPrivacy.siteOverrides ? ["scriptAllowSites", "cookieDefaultSites",
            "trackingAllowSites", "httpsExemptSites", "fpProfile"] : []),
            ...(DngPrivacy.cookieNotices ? ["hideCookieNotices", ...(DngPrivacy.siteOverrides ? ["cookieNoticeExemptSites"] : [])] : [])],
            clear_site_data: ["site", ...(DngPrivacy.privacyData ? ["cookies", "siteData", "cache"] : [])],
            ...(DngPrivacy.privacyData ? {
              get_site_data_usage: [],
              clear_browsing_data: ["cookies", "siteData", "cache", "timeRange"],
            } : {}) } : {}),
          ...(DngContextMenu.enabled && DngKeys.testInput ? { test_context_menu: ["tabId", "operation", "x", "y", "shift"] } : {}),
          ...(DngContextMenu.enabled ? { request_context_menu: ["tabId", "documentId", "x", "y", "shift"] } : {}),
          ...(DngContextMenu.editEnabled ? { context_menu_edit: ["tabId", "documentId", "menuId", "command"] } : {}),
          ...(DngWebApp.enabled ? { web_app_icon: ["tabId", "documentId"] } : {}),
          ...(DngFullscreen.enabled ? { exit_fullscreen: ["tabId"] } : {}),
          ...(DngPageOperations.enabled ? { page_operation: ["tabId", "documentId", "operation", "localMediaUrl",
            ...(DngPageOperations.translationEnabled || DngPageOperations.audioEnabled || DngPageTools.enabled || DngKeys.testInput ? ["arguments"] : [])] } : {}),
          ...(DngPageOperations.audioEnabled ? { configure_audio: ["tabId", "bootstrap"] } : {}),
          ...(DngLifecycle.enabled ? { set_lifecycle: ["tabId", "documentId", "state", "serial",
            ...(DngLifecycle.discardEnabled ? ["manual", "discard"] : [])],
            set_view_active: ["tabId", "documentId", "active"],
            ...(DngKeys.testInput ? { test_lifecycle: ["tabId", "metadataOnly"], test_lifecycle_case: ["tabId", "case"] } : {}) } : {}),
          ...(DngPageOperations.enabled && DngKeys.testInput ? { test_page_operation: ["tabId", "documentId", "case"] } : {}),
          ...(DngPageTools.enabled ? { save_link: ["tabId", "documentId", "url"], print_pdf: ["tabId", "documentId", "token"],
            print_document: ["tabId", "documentId", "printer", "copies"], snapshot: ["tabId", "documentId", "token", "scale"],
            set_muted: ["tabId", "muted"], set_inactive_media: ["tabId", "suspended"],
            set_cookie_policy: ["policy"], set_preferences: ["prefs"] } : {}),
          ...(DngLogin.enabled ? { fill_login: ["tabId", "documentId", "origin", "username", "password"] } : {}),
          ...(DngCore.enabled ? { set_zoom: ["tabId", "zoom"], find: ["tabId", "text", "backwards", "caseSensitive", "again", "findSequence"],
            find_clear: ["tabId"], permission_response: ["tabId", "permissionId", "grant", "remember"] } : {}),
          ...(DngKeys.testInput ? { test_key: ["tabId", "key", "code", "modifiers"], test_newtab: ["tabId", "operation"], test_windows: [],
            test_network: ["url", "bypassProxy", "beConservative"], test_ubo_ui: ["operation"] } : {}) } : {}),
      };
      const fields = schemas[msg.type];
      if (!fields) throw new Error("unknown-command");
      if (Object.keys(msg).some(k => !["type", "protocol", "requestId", ...(msg.protocol === 3 ? ["sessionId", "commandSequence"] : []), ...fields].includes(k)))
        throw new Error("invalid-argument");
      if (msg.type === "create_tab") {
        if ("activate" in msg && typeof msg.activate !== "boolean") throw new Error("invalid-argument");
        // With several display windows, every new tab names its window.
        const display = DngDisplays.enabled ? DngDisplays.byId(msg.windowId) : DngDisplays.primary;
        if (!display) throw new Error(DngDisplays.enabled && typeof msg.windowId === "string" && /^win-[0-9a-f]{32}$/.test(msg.windowId)
          ? "unknown-window" : "invalid-argument");
        const uri = "url" in msg ? parsedURL(msg.url) : null;
        if (tabs.size >= MAX_TABS) throw new Error("tab-limit");
        const t = create(uri?.spec || "about:blank", { activate: msg.activate !== false, requestId: msg.requestId, display,
          audioBootstrap: msg.audioBootstrap });
        DngIpc.send("ack", { ...response, tabId: t.id });
        return;
      }
      if (msg.type === "present_window") {
        DngDisplays.present(msg.windowId, msg.width, msg.height);
        DngIpc.send("ack", { ...response, windowId: msg.windowId });
        return;
      }
      if (msg.type === "create_window" || msg.type === "close_window") {
        if ("discard" in msg && typeof msg.discard !== "boolean") throw new Error("invalid-argument");
        await (msg.type === "create_window" ? createWindow(msg, response) : closeWindow(msg, response));
        DngIpc.send("ack", response);
        return;
      }
      if (msg.type === "list_tabs") { list(msg.requestId); return; }
      if (msg.type === "worker_network_response") { DngNetwork.answer(null, msg); DngIpc.send("ack", response); return; }
      if (msg.type === "set_privacy_policy") { response.data = DngPrivacy.set(msg); DngIpc.send("ack", response); return; }
      if (msg.type === "extension_manage_ubo") {
        await DngExtensions.changeState(msg.operation);
        DngIpc.send("ack", response);
        return;
      }
      if (msg.type === "extensions_list") {
        response.data = { extensions: await DngExtensions.listExtensions() };
        DngIpc.send("ack", response);
        return;
      }
      if (msg.type === "extension_manage") {
        response.data = await DngExtensions.manageExtension(msg.id, msg.operation);
        DngIpc.send("ack", response);
        return;
      }
      if (msg.type === "extension_update_install") {
        if (msg.id !== "uBlock0@raymondhill.net") throw new Error("invalid-argument");
        // Acknowledged at once; progress and the result arrive as
        // extension-update events (an install can take tens of seconds).
        DngExtensions.installUpdate().catch(e => dump("DNG-EXTENSIONS update " + e + "\n"));
        DngIpc.send("ack", response);
        return;
      }
      if (msg.type === "clear_site_data") {
        response.data = await DngPrivacy.clearSiteData(msg);
        DngIpc.send(response.data.cleared ? "ack" : "error",
          response.data.cleared ? response : { ...response, code: "site-data-clear-failed" });
        return;
      }
      if (msg.type === "get_site_data_usage") {
        response.data = await DngPrivacy.getSiteDataUsage();
        DngIpc.send("ack", response);
        return;
      }
      if (msg.type === "clear_browsing_data") {
        response.data = await DngPrivacy.clearBrowsingData(msg);
        DngIpc.send("ack", response);
        return;
      }
      // <dng-test-hooks>
      if (msg.type === "test_windows") { DngIpc.send("ack", { ...response, data: windowFacts() }); return; }
      if (msg.type === "test_ubo_ui") {
        if (["addon", "disable", "uninstall", "check-update", "seed-blocking-fixture", "seed-blocking-control", "seed-cookie-fixture",
             "fixture-list-v1", "fixture-list-v2", "fixture-list-requests", "stage-signed-update", "enable-bundled-rollback"]
            .includes(msg.operation)) {
          DngIpc.send("ack", { ...response, data: await DngExtensions.testInspect(msg.operation) });
          return;
        }
        const action = DaliNiraHostRegistry.browserAction;
        if (!action) throw new Error("extension-action-unavailable");
        const tab = tabs.get(activeId);
        if (!tab) throw new Error("unknown-tab");
        const listCommands = { "list-state": "ListState", "import-list": "ImportList", "update-list": "UpdateList" };
        if (Object.hasOwn(listCommands, msg.operation)) {
          const global = tab.browser.browsingContext?.currentWindowGlobal;
          if (!global?.documentURI?.schemeIs("moz-extension") ||
              global.documentURI.filePath !== "/dashboard.html") throw new Error("invalid-argument");
          const data = await uboFixtureActor(global).sendQuery(listCommands[msg.operation]);
          DngIpc.send("ack", { ...response, data });
          return;
        }
        const popup = action.popups.get(tab.display);
        const browser = popup?.panel.firstElementChild;
        if (["power-state", "click-power"].includes(msg.operation)) {
          const data = await testUboPower(tab, popup, browser?.browsingContext?.currentWindowGlobal,
                                          msg.operation === "click-power");
          DngIpc.send("ack", { ...response, data });
          return;
        }
        if (msg.operation === "dashboard") {
          if (popup?.panel.state !== "open") throw new Error("extension-popup-not-open");
          popup.panel.hidePopup();
          await action.testOpenDashboard();
        } else if (msg.operation !== "state") {
          throw new Error("invalid-argument");
        }
        DngIpc.send("ack", { ...response, data: {
          panel: popup?.panel.state ?? "closed",
          uri: browser?.browsingContext?.currentWindowGlobal?.documentURI?.spec ?? "",
          tab: popup?.tab.id ?? "",
          pid: browser?.browsingContext?.currentWindowGlobal?.osPid ?? 0,
        } });
        return;
      }
      if (msg.type === "test_network") { DngIpc.send("ack", { ...response, data: await DngNetwork.testRequest(msg) }); return; }
      // </dng-test-hooks>
      if (msg.type === "set_shortcuts") { DngKeys.setShortcuts(msg.shortcuts); DngIpc.send("ack", response); return; }
      if (msg.type === "set_cookie_policy") { response.data = DngPageTools.setCookiePolicy(msg); DngIpc.send("ack", response); return; }
      if (msg.type === "set_preferences") { response.data = DngPageTools.setPreferences(msg); DngIpc.send("ack", response); return; }
      if (msg.protocol === 3 && "discard" in msg && typeof msg.discard !== "boolean") throw new Error("invalid-argument");
      if (msg.type === "shutdown") {
        if (msg.protocol === 3) {
          response.documents = Object.fromEntries([...tabs.values()].map(t => [t.id, documentId(t)]));
          if (!msg.documents || typeof msg.documents !== "object" || Array.isArray(msg.documents) ||
              Object.keys(msg.documents).length !== tabs.size ||
              [...tabs.values()].some(t => !msg.documents[t.id] || msg.documents[t.id] !== documentId(t)))
            throw new Error("stale-document");
          if (DngLifecycle.enabled) {
            await Promise.all([...tabs.values()].filter(t => !t.lifecycleDiscarded).map(t => DngLifecycle.resume(t)));
            if (Object.keys(msg.documents).length !== tabs.size || [...tabs.values()].some(t => msg.documents[t.id] !== documentId(t)))
              throw new Error("stale-document");
          }
          for (const tab of tabs.values()) if (!(await DngCore.permitUnload(tab, msg.discard === true)))
            throw new Error(msg.discard === true ? "unload-refused" : "beforeunload-confirmation-required");
          if (Object.keys(msg.documents).length !== tabs.size || [...tabs.values()].some(t => msg.documents[t.id] !== documentId(t))) throw new Error("stale-document");
        }
        DngIpc.send("ack", response);
        quitting = true;
        Services.startup.quit(Ci.nsIAppStartup.eAttemptQuit);
        return;
      }
      if (typeof msg.tabId !== "string" || !ID.test(msg.tabId)) throw new Error("invalid-tab-id");
      const t = tabs.get(msg.tabId);
      if (!t) throw new Error("unknown-tab");
      response.tabId = t.id;
      if (t.closing && ["load_url", "back", "forward", "reload", "close_tab", "move_tab"].includes(msg.type)) throw Error("tab-busy");
      if (msg.protocol === 3) {
        // A crashed tab has no document to move: recovery first.
        if (msg.type === "move_tab" && t.crashed) throw new Error("recovery-required");
        if (msg.type === "close_tab" || msg.type === "move_tab") {
          response.documentId = documentId(t);
          if (typeof msg.documentId !== "string" || !msg.documentId || msg.documentId !== documentId(t))
            throw new Error("stale-document");
        }
        if (msg.type === "load_url") parsedURL(msg.url);
        if (DngLifecycle.enabled && ["close_tab", "move_tab", "load_url", "back", "forward", "reload", "stop"].includes(msg.type) &&
            !(msg.type === "close_tab" && t.lifecycleDiscarded)) {
          await DngLifecycle.resume(t);
          if (tabs.get(t.id) !== t || ((msg.type === "close_tab" || msg.type === "move_tab") && msg.documentId !== documentId(t)))
            throw Error("stale-document");
        }
        if (t.crashed && !["recover_tab", "close_tab", "activate_tab", "stop", "exit_fullscreen"].includes(msg.type)) throw new Error("recovery-required");
        if (["load_url", "back", "forward", "reload"].includes(msg.type)) {
          DngCore.retireNavigation(t);
          const browser = t.browser, document = documentId(t);
          response.documentId = document;
          if (("documentId" in msg && msg.documentId !== document) || (msg.discard === true && msg.documentId !== document))
            throw new Error("stale-document");
          if (browser.hasBeforeUnload) {
            t.closing = true;  // serialize commands while the native check awaits content
            let permitted;
            try { permitted = await DngCore.permitUnload(t, msg.discard === true); }
            finally { t.closing = false; }
            if (tabs.get(t.id) !== t || t.browser !== browser || documentId(t) !== document) throw new Error("stale-document");
            if (!permitted) throw new Error("beforeunload-navigation-blocked");
            if (msg.discard === true) DngCore.confirmNavigation(t);
          }
        }
        if (msg.type === "close_tab" && msg.discard === true && msg.documentId !== documentId(t)) throw new Error("stale-document");
        if (msg.type === "close_tab" && !t.crashed && !t.lifecycleDiscarded && t.browser.hasBeforeUnload) {
          if (msg.documentId !== documentId(t)) throw new Error("stale-document");
          const browser = t.browser;
          t.closing = true;  // no move while the page decides
          try {
            if (!(await DngCore.permitUnload(t, msg.discard === true)))
              throw new Error(msg.discard === true ? "unload-refused" : "beforeunload-confirmation-required");
          } finally {
            t.closing = false;
          }
          if (tabs.get(t.id) !== t || t.browser !== browser || msg.documentId !== documentId(t))
            throw new Error("stale-document");
        }
      }
      // Reject malformed navigation before revoking the live internal document.
      const navigationURI = msg.type === "load_url" ? parsedURL(msg.url) : null;
      if (["stop", "recover_tab", "close_tab", "move_tab"].includes(msg.type)) DngCore.retireNavigation(t);
      if (msg.type === "recover_tab" && !t.crashed) throw new Error("not-crashed");
      if (["load_url", "back", "forward", "reload", "stop", "close_tab"].includes(msg.type)) DngLifecycle.interruptRestore(t);
      if (["load_url", "back", "forward", "reload", "recover_tab", "stop"].includes(msg.type)) DngNewTab.intent(t, msg.type);
      switch (msg.type) {
        case "close_tab": close(t.id); break;
        case "move_tab": moveTab(t, msg, response); break;
        // <dng-test-hooks>
        case "test_move_fault":
          if (!["placeholder", "before-swap", "skip-swap", "after-swap"].includes(msg.fault)) throw new Error("invalid-argument");
          t.moveFault = msg.fault; break;
        // </dng-test-hooks>
        case "recover_tab":
          if (!t.crashed) throw new Error("not-crashed");
          recoverBrowser(t); break;
        case "activate_tab": activate(t.id); break;
        case "extension_action_click":
          if (!DaliNiraHostRegistry.browserAction || !isActive(t)) throw new Error("extension-action-unavailable");
          DaliNiraHostRegistry.browserAction.click(t);
          break;
        case "extension_action_dismiss":
          DaliNiraHostRegistry.browserAction?.dismiss?.(t);
          break;
        case "load_url": {
          const uri = navigationURI; t.lastUrl = uri.spec;
          if (t.id === activeId) gLastUrl = uri.spec;
          t.browser.loadURI(uri, systemLoadOptions()); break;
        }
        case "back": case "forward":
          if (!historyStep(msg.type === "forward", t.browser)) { DngNewTab.resume(t); throw new Error("no-history"); }
          break;
        case "reload": t.browser.reload(); break;
        case "stop": t.browser.stop(); DngNewTab.resume(t); break;
        // <dng-test-hooks>
        case "test_key": DngKeys.testKey(t, msg); break;
        case "test_newtab": response.data = await DngNewTab.testOperation(t,msg.operation); break;
        // </dng-test-hooks>
        case "network_response": DngNetwork.answer(t, msg); break;
        // <dng-test-hooks>
        case "test_context_menu": response.data = await DngContextMenu.test(t, msg); break;
        // </dng-test-hooks>
        case "request_context_menu": DngContextMenu.request(t, msg); break;
        case "context_menu_edit": DngContextMenu.edit(t, msg); break;
        case "web_app_icon": response.data = await DngWebApp.icon(t, msg); break;
        case "exit_fullscreen": DngFullscreen.command(t); break;
        case "page_operation": response.data = await DngPageOperations.command(t, msg); break;
        case "configure_audio": DngPageOperations.configureAudio(t, msg.bootstrap); break;
        case "set_lifecycle": response.data = await DngLifecycle.command(t, msg); break;
        case "set_view_active":
          if (typeof msg.active !== "boolean" || msg.documentId !== documentId(t)) throw Error("stale-document");
          if (msg.active && !isActive(t)) throw Error("tab-busy");
          t.presented = msg.active;
          t.browser.style.visibility = msg.active ? "visible" : "hidden";
          t.browser.preserveLayers(msg.active);
          t.browser.docShellIsActive = msg.active;
          if (msg.active) await DngLifecycle.resume(t);
          ipcReportState(pageState(t.browser), t);
          break;
        // <dng-test-hooks>
        case "test_lifecycle": response.data = await DngLifecycle.test(t, msg); break;
        case "test_lifecycle_case": response.data = await DngLifecycle.testCase(t, msg); break;
        case "test_page_operation": response.data = await DngPageOperations.test(t, msg); break;
        // </dng-test-hooks>
        case "save_link": response.data = DngPageTools.saveLink(t, msg); break;
        case "print_pdf": response.data = await DngPageTools.printPdf(t, msg); break;
        case "print_document": response.data = await DngPageTools.printDocument(t, msg); break;
        case "snapshot": response.data = await DngPageTools.snapshot(t, msg); break;
        case "set_muted": response.data = DngPageTools.setMuted(t, msg); break;
        case "set_inactive_media": response.data = DngPageTools.setInactiveMedia(t, msg); break;
        case "fill_login": response.data = await DngLogin.fill(t, msg); break;
        case "set_zoom": response.zoom = DngCore.setZoom(t, msg.zoom); break;
        case "find": DngCore.find(t, msg); break;
        case "find_clear": DngCore.clearFind(t); break;
        case "permission_response": response.granted = DngCore.answerPermission(t, msg); break;
      }
      DngIpc.send("ack", response);
    } catch (e) {
      if (DngKeys.testInput && msg.type === "set_lifecycle") dump("DNG-LIFECYCLE-REFUSED " + e + " " + e.stack + "\n");
      DngIpc.send("error", { ...response, code: ["invalid-protocol", "invalid-argument", "unknown-command",
        "invalid-tab-id", "unknown-tab", "url-rejected", "tab-limit", "no-history", "beforeunload-confirmation-required",
        "beforeunload-navigation-blocked", "stale-document", "recovery-required", "not-crashed", "unload-refused",
        "unknown-permission", "unknown-network-request", 
        "unknown-window", "duplicate-window", "window-limit", "last-window", "window-open-failed", "window-close-failed",
        "same-window", "tab-busy", "permission-pending", "move-unsupported", "move-failed",
        "move-failed-tab-closed", "print-failed", "login-form-not-found",
        "extension-unavailable", "extension-not-allowed", "extension-options-unavailable", "no-update"].includes(e.message)
        ? e.message : "command-failed" });
    } finally {
      if (msg && typeof msg === "object") {
        delete msg.username;
        delete msg.password;
      }
    }
  }
  // Tests only (test_windows): the display windows as the host sees them.
  const keyIds = new WeakMap();  // permanent key -> a stable number (tests)
  let keyCount = 0;
  function windowFacts() {
    return {
      topLevelWindows: [...Services.wm.getEnumerator(null)].map(w => ({ documentURI: w.document.documentURI, title: w.document.title })),
      displays: DngDisplays.all().map(display => {
        // A window-manager close request is refused (display.js).
        const request = new display.window.Event("close", { cancelable: true });
        return { windowId: display.windowId, tag: display.tag, title: display.document.title,
          documentURI: display.document.documentURI, activeTabId: display.activeTabId,
          devicePixelRatio: display.window.devicePixelRatio,
          tabs: [...tabs.values()].filter(t => t.display === display).map(t => t.id),
          browsers: display.stack.querySelectorAll("browser").length,
          details: [...tabs.values()].filter(t => t.display === display).map(t => {
            const bc = t.browser.browsingContext, sh = bc?.sessionHistory;
            if (!keyIds.has(t.browser.permanentKey)) keyIds.set(t.browser.permanentKey, ++keyCount);
            return { tabId: t.id, browsingContextId: bc?.id ?? null, groupId: bc?.group.id ?? null,
              documentId: documentId(t), pid: bc?.currentWindowGlobal?.osPid ?? null, remoteType: t.browser.remoteType,
              zoom: bc?.fullZoom ?? null, historyIndex: sh?.index ?? null, historyCount: sh?.count ?? null,
              userContextId: bc?.originAttributes.userContextId ?? null, permanentKey: keyIds.get(t.browser.permanentKey),
              embedderInDisplay: bc?.embedderElement?.ownerDocument === display.document,
              progressListeners: t.progressObjects.size, active: isActive(t) };
          }),
          visibleTabs: [...tabs.values()].filter(t => t.display === display && t.browser.style.visibility !== "hidden" && t.browser.style.visibility !== "collapse").map(t => t.id),
          closeRequestRefused: !display.window.dispatchEvent(request),
          browserDOMWindow: !!display.window.browserDOMWindow };
      }),
    };
  }
  function documentId(t) {
    if (t.lifecycleSaved && (t.lifecycleDiscarded || !t.browser.browsingContext?.currentWindowGlobal)) return t.lifecycleSaved.documentId;
    return String(t.browser.browsingContext?.currentWindowGlobal?.innerWindowId || "");
  }
  const queued = new Map();
  function command(msg) {
    // A policy answer must not wait behind an async command whose page load
    // depends on that answer. commandNow still validates the full envelope,
    // negotiated schema, tab and single-use native channel binding. It cannot
    // close, navigate or grant permission to a document.
    if (["network_response", "fill_login"].includes(msg.type)) { commandNow(msg); return; }
    if (["load_internal_page", "internal_state", "internal_suggestions", "commit_internal_action", "retire_internal"].includes(msg.type)) { DngNewTab.command(msg); return; }
    if (DngIpc.protocol !== 3) { commandNow(msg); return; }
    if (msg.type === "cancel_request") {
      if (msg.protocol !== 3 || typeof msg.requestId !== "string" || !/^[A-Za-z0-9_-]{1,64}$/.test(msg.requestId) ||
          typeof msg.targetRequestId !== "string" || !/^[A-Za-z0-9_-]{1,64}$/.test(msg.targetRequestId) ||
          Object.keys(msg).some(k => !["type", "protocol", "requestId", "sessionId", "commandSequence", "targetRequestId"].includes(k))) {
        DngIpc.send("error", { command: msg.type, code: "invalid-argument" }); return;
      }
      DngNewTab.cancel(msg.targetRequestId);
      const task = queued.get(msg.targetRequestId);
      if (task) {
        clearTimeout(task.timer); queued.delete(msg.targetRequestId);
        DngIpc.send("error", { command: task.msg.type, requestId: task.msg.requestId, code: "cancelled" });
      }
      DngIpc.send("ack", { command: "cancel_request", requestId: msg.requestId, cancelled: !!task });
      return;
    }
    // Dispatch runs on the host thread; confirmed unload awaits native responses.
    if (typeof msg.requestId !== "string" || !/^[A-Za-z0-9_-]{1,64}$/.test(msg.requestId) ||
        queued.has(msg.requestId) || queued.size >= 256) {
      DngIpc.send("error", { command: msg.type, code: "invalid-argument" }); return;
    }
    const timer = setTimeout(() => { queued.delete(msg.requestId); commandNow(msg); }, 0);
    queued.set(msg.requestId, { msg, timer });
  }
  function poll() {
    for (const t of tabs.values()) {
      // One tab's failure never stops the other tabs' reports.
      try {
        const state = pageState(t.browser);
        if (state.uri && !state.uri.startsWith("about:crash") && state.uri !== "about:blank") {
          t.lastUrl = state.uri;
          if (t.id === activeId) gLastUrl = state.uri;
        }
        if (DngIpc.connected && (DngIpc.protocol >= 2 || t.id === activeId)) ipcReportState(state, t);
        attachProgressListener(t.browser, t);
        DngCore.poll(t);
        DngLifecycle.poll(t);
      } catch (e) {
        dump(`DNG-POLL ${t.id}: ${e}\n`);
      }
    }
  }
  // gBrowser (the last selected tab's browser, for the legacy protocol and
  // diagnostics) never names a browser that is gone or moved: else the
  // session's selected tab, else any display's.
  function retarget() {
    if (gBrowser && [...tabs.values()].some(t => t.browser === gBrowser)) return;
    const t = tabs.get(activeId) || DngDisplays.all().map(d => tabs.get(d.activeTabId)).find(Boolean) ||
      tabs.values().next().value;
    gBrowser = t?.browser ?? null;
    gLastState = "";
  }
  function welcomed() {
    for (const t of tabs.values()) {
      t.ipcState = "";
      notify("tab-created", { ...summary(t), source: "startup" });
    }
    for (const display of DngDisplays.all())
      if (display.activeTabId) notify("active-tab-changed", { tabId: display.activeTabId, ...windowOf(display) });
    list();
    DngExtensions.welcomed();
  }
  // The static clone a print of one of our tabs renders from (page tools'
  // silent print): a hidden browser, never a tab, removed when the print is
  // done, as Firefox's own silent print does. A page's window.print() is
  // refused (DaliNira prints from its own print dialog).
  function printBrowser(display, info) {
    if (!info || info.isForWindowDotPrint || !tabForBrowser(info.parent?.top?.embedderElement))
      throw Components.Exception("print browser refused", Cr.NS_ERROR_ABORT);
    const browser = display.document.createXULElement("browser");
    browser.openWindowInfo = info;
    browser.setAttribute("type", "content");
    const remoteType = info.parent.currentRemoteType;
    if (remoteType) {
      browser.setAttribute("remoteType", remoteType);
      browser.setAttribute("remote", "true");
    }
    browser.addEventListener("DOMWindowClose", e => {
      if (browser.isConnected) browser.remove();
      e.stopPropagation();
      e.preventDefault();
    });
    browser.style.visibility = "hidden";
    display.document.documentElement.append(browser);
    return browser;
  }
  // A page-opened tab goes to its opener's display window.
  function nativeOpen(display, uri, params, where, skipLoad) {
    if (where === Ci.nsIBrowserDOMWindow.OPEN_PRINT_BROWSER) return printBrowser(display, params.openWindowInfo);
    // Never fall back to another top-level window on refusal: throw, not null.
    if (!DngIpc.connected || DngIpc.protocol < 2 || tabs.size >= MAX_TABS ||
        !params.triggeringPrincipal || params.triggeringPrincipal.isSystemPrincipal ||
        (uri && !(uri.schemeIs("http") || uri.schemeIs("https") || uri.spec === "about:blank")))
      throw Components.Exception("page new-tab request refused", Cr.NS_ERROR_ABORT);
    const opener = tabForBrowser(params.openerBrowser);
    // Content can start loading before the embedder receives tab-created.
    // Inherit settings now, but never copy a local player's capability.
    const audioBootstrap = opener?.audioBootstrap
      ? { config: opener.audioBootstrap.config, localMediaUrl: "" } : DngPageOperations.newTabAudioBootstrap;
    const t = create(uri?.spec || "about:blank", { skipLoad: true, source: "content", display,
      openWindowInfo: params.openWindowInfo,
      openerTabId: opener?.id, audioBootstrap,
      userContextId: params.openerOriginAttributes?.userContextId || 0,
      activate: where !== Ci.nsIBrowserDOMWindow.OPEN_NEWTAB_BACKGROUND });
    if (!skipLoad && uri) t.browser.loadURI(uri, {
      triggeringPrincipal: params.triggeringPrincipal,
      policyContainer: params.policyContainer, referrerInfo: params.referrerInfo,
      hasValidUserGestureActivation: !!params.openWindowInfo?.hasValidUserGestureActivation,
    });
    return t.browser;
  }
  // Every display window has one (popup placement; also required on both
  // sides of any future frame-loader swap).
  function installWindowInterface(display) {
    display.window.browserDOMWindow = {
      QueryInterface: ChromeUtils.generateQI(["nsIBrowserDOMWindow"]),
      createContentWindowInFrame(uri, params, where) { return nativeOpen(display, uri, params, where, true); },
      openURIInFrame(uri, params, where) { return nativeOpen(display, uri, params, where, false); },
      createContentWindow(uri, info, where, flags, principal, policyContainer) {
        return nativeOpen(display, uri, { openWindowInfo: info, triggeringPrincipal: principal,
          policyContainer, openerOriginAttributes: info?.originAttributes }, where, true).browsingContext;
      },
      openURI(uri, info, where, flags, principal, policyContainer) {
        return nativeOpen(display, uri, { openWindowInfo: info, triggeringPrincipal: principal,
          policyContainer, openerOriginAttributes: info?.originAttributes }, where, false).browsingContext;
      },
      canClose() { return true; },
      get tabCount() { return tabs.size; },
    };
  }
  function openExtensionTab(url) {
    if (typeof url !== "string" || !url.startsWith("moz-extension://") || url.length > 1024)
      throw new Error("extension-options-unavailable");
    let uri;
    try { uri = Services.io.newURI(url); } catch (e) { throw new Error("extension-options-unavailable"); }
    if (!uri || !uri.schemeIs("moz-extension")) throw new Error("extension-options-unavailable");
    if (tabs.size >= MAX_TABS) throw new Error("tab-limit");
    const t = create(uri.spec, { display: DngDisplays.primary, source: "extension", activate: true });
    return t.id;
  }
  return { tabs, create, close, activate, tabForBrowser, detach, poll, welcomed, command, displayLost, isActive,
    installWindowInterface, openExtensionTab, documentId, get activeId() { return activeId; }, get quitting() { return quitting; } };
})();
