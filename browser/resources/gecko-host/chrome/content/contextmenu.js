/* Right-click menus (context-menu-v1): Gecko shows none of its own here (the
 * host has no browser/ front end). A trusted contextmenu that the page did not
 * handle in the selected tab's current http(s) document is reported to
 * DaliNira, which shows its native page, link or selection menu and owns
 * every action of it. Reports are data only, bound to the tab and its top
 * document, bounded and rate-limited; nothing is reported until DaliNira
 * negotiated the feature, or while the element picker owns the page.
 */
"use strict";
const DngContextMenu = (() => {
  const feature = "context-menu-v1";
  // Text fields' edit menu (undo, cut, copy, paste, delete, select all), on
  // web pages and in the New Tab page's own fields.
  const editFeature = "context-menu-edit-v1";
  const EDIT_COMMANDS = ["undo", "cut", "copy", "paste", "delete", "selectAll"];
  const EDIT_FLAGS = ["undo", "cut", "copy", "delete", "selectAll"];
  const NEW_TAB_URI = "about:dalinira-newtab";
  const MAX_URL = 8192;
  const MAX_LINK_TEXT = 1024;
  const MAX_SELECTION = 4096;
  const MAX_PER_SECOND = 8;
  let enabled = false;
  let editEnabled = false;

  function newTabDocument(wg) {
    try { return !!wg && wg.documentURI?.spec.split(/[?#]/)[0] === NEW_TAB_URI; } catch (e) { return false; }
  }
  function editFlags(edit) {
    if (!edit || typeof edit !== "object" || Array.isArray(edit) ||
        Object.keys(edit).sort().join(",") !== [...EDIT_FLAGS].sort().join(",") ||
        EDIT_FLAGS.some(key => typeof edit[key] !== "boolean")) return null;
    return Object.fromEntries(EDIT_FLAGS.map(key => [key, edit[key]]));
  }

  function webPrincipal(principal) {
    return !!principal && !principal.isSystemPrincipal && principal.isContentPrincipal &&
      (principal.schemeIs("https") || principal.schemeIs("http"));
  }
  function text(value, limit) {
    return typeof value === "string" ? value.replace(/[\u0000-\u0008\u000b\u000c\u000e-\u001f\u007f]/g, "").slice(0, limit) : "";
  }
  function webUrl(spec) {
    if (typeof spec !== "string" || !spec || spec.length > MAX_URL) return "";
    try {
      const uri = Services.io.newURI(spec);
      return (uri.schemeIs("https") || uri.schemeIs("http")) && uri.host && !uri.userPass && uri.spec.length <= MAX_URL
        ? uri.spec : "";
    } catch (e) {
      return "";
    }
  }
  // At most MAX_PER_SECOND reports per tab.
  function allowed(t, key = "contextMenuTimes") {
    const now = Date.now();
    t[key] = (t[key] || []).filter(at => now - at < 1000);
    if (t[key].length >= MAX_PER_SECOND) return false;
    t[key].push(now);
    return true;
  }
  // Device pixels relative to the tab's native surface. Qt and GTK may use
  // different logical scale factors; only device pixels cross this boundary.
  function position(t, screenX, screenY) {
    const browser = t.browser;
    const win = t.display.window;  // the display window holding the browser (this controller is windowless)
    const rect = browser.getBoundingClientRect();
    const ratio = win.devicePixelRatio || 1;
    const clamp = (value, max) => Math.max(0, Math.min(Math.round(value), Math.max(0, Math.floor(max))));
    return { x: clamp(screenX - (win.mozInnerScreenX + rect.left) * ratio, rect.width * ratio),
             y: clamp(screenY - (win.mozInnerScreenY + rect.top) * ratio, rect.height * ratio) };
  }

  function receive(actor, message) {
    if (!enabled || !DngIpc.connected || DngIpc.protocol !== 3 || message.name !== "ContextMenu:Show") return;
    const wg = actor.manager;
    const bc = wg?.browsingContext;
    const top = bc?.top;
    const t = top ? DngTabs.tabForBrowser(top.embedderElement) : null;
    if (DngKeys.testInput) dump("DNG-CONTEXT-RECEIVE " + JSON.stringify({ tabId: t?.id,
      actorDocument: String(wg?.innerWindowId || ""), topDocument: t ? DngTabs.documentId(t) : "",
      current: bc?.currentWindowGlobal === wg, active: !!t && DngTabs.isActive(t), crashed: !!t?.crashed }) + "\n");
    // The selected tab's current documents only, never during a picker session.
    // The New Tab page (a top document of its own) is allowed for its text
    // fields' edit menu only.
    const newTab = bc === top && newTabDocument(wg);
    if (!t || t.crashed || !DngTabs.isActive(t) || top !== t.browser.browsingContext || bc.currentWindowGlobal !== wg ||
        (!newTab && (!webPrincipal(wg.documentPrincipal) || !webPrincipal(top.currentWindowGlobal?.documentPrincipal)))) return;
    const data = message.data || {};
    if (!Number.isFinite(data.screenX) || !Number.isFinite(data.screenY)) return;
    const edit = editEnabled && data.kind === "editable" && typeof data.menuId === "string" &&
      /^[0-9a-f]{32}$/.test(data.menuId) ? editFlags(data.edit) : null;
    if (newTab && !edit) return;
    if (!allowed(t)) return;
    t.contextMenuEdit = null;  // a new menu replaces the previous one's edit target
    const linkUrl = !edit && data.kind === "link" ? webUrl(data.linkUrl) : "";
    const selectionText = edit ? "" : text(data.selectionText, MAX_SELECTION);
    const kind = edit ? "editable" : linkUrl ? "link" : selectionText.trim() ? "selection" : "page";
    const { x, y } = position(t, data.screenX, data.screenY);
    const documentId = DngTabs.documentId(t);
    const report = { tabId: t.id, documentId, kind, linkUrl,
      linkText: linkUrl ? text(data.linkText, MAX_LINK_TEXT) : "", selectionText: kind === "page" || edit ? "" : selectionText, x, y };
    if (edit) {
      report.menuId = data.menuId;
      report.edit = edit;
      // Only this actor (the field's frame) may receive this menu's command.
      t.contextMenuEdit = { actor, documentId, menuId: data.menuId };
    }
    DngIpc.send("context-menu", report);
  }

  // context-menu-edit-v1: the command DaliNira's edit menu chose, for the menu
  // the host reported last in this tab's current document. One per menu.
  function edit(t, msg) {
    const pending = t.contextMenuEdit;
    t.contextMenuEdit = null;
    if (!editEnabled || t.crashed || !DngTabs.isActive(t) || typeof msg.documentId !== "string" ||
        msg.documentId !== DngTabs.documentId(t) || !pending || pending.documentId !== msg.documentId) throw Error("stale-document");
    if (typeof msg.menuId !== "string" || msg.menuId !== pending.menuId || !EDIT_COMMANDS.includes(msg.command))
      throw Error("invalid-argument");
    try {
      pending.actor.sendAsyncMessage("ContextMenu:Edit", { menuId: msg.menuId, command: msg.command });
    } catch (e) {
      throw Error("stale-document");  // the field's frame went away
    }
  }

  // Tests only (DNG_TEST_INPUT): a real contextmenu synthesized in the content
  // process of the tab's current document, or its selection changed.
  function test(t, msg) {
    if (!DngKeys.testInput || !["click", "select", "unselect", "inspect-input"].includes(msg.operation) ||
        !Number.isFinite(msg.x) || !Number.isFinite(msg.y) || msg.x < 0 || msg.y < 0 || msg.x > 10000 || msg.y > 10000 ||
        typeof msg.shift !== "boolean") throw Error("invalid-argument");
    const actor = t.browser.browsingContext?.currentWindowGlobal?.getActor("DaliNiraContextMenu");
    if (!actor) throw Error("stale-document");
    const data = { operation: msg.operation, x: msg.x, y: msg.y, shift: msg.shift };
    if (msg.operation === "inspect-input") return actor.sendQuery("ContextMenu:Test", data);
    actor.sendAsyncMessage("ContextMenu:Test", data);
  }

  // Qt's popup consumes an outside right-click and can replay it only to a
  // Qt widget, not our foreign native window. The embedder forwards just
  // that context-menu intent, bound to the active current web document.
  function request(t, msg) {
    if (!enabled || t.crashed || !DngTabs.isActive(t) ||
        typeof msg.documentId !== "string" || msg.documentId !== DngTabs.documentId(t)) throw Error("stale-document");
    const wg = t.browser.browsingContext?.currentWindowGlobal;
    const rect = t.browser.getBoundingClientRect();
    const ratio = t.display.window.devicePixelRatio || 1;
    if (!webPrincipal(wg?.documentPrincipal) || typeof msg.shift !== "boolean" ||
        !Number.isInteger(msg.x) || !Number.isInteger(msg.y) || msg.x < 0 || msg.y < 0 ||
        msg.x >= rect.width * ratio || msg.y >= rect.height * ratio || msg.x > 65535 || msg.y > 65535) throw Error("invalid-argument");
    if (!allowed(t, "contextMenuRequestTimes")) throw Error("invalid-argument");
    const zoom = t.browser.browsingContext.fullZoom || 1;
    wg.getActor("DaliNiraContextMenu").sendAsyncMessage("ContextMenu:Request",
      { documentId: msg.documentId, x: msg.x / ratio / zoom, y: msg.y / ratio / zoom, shift: msg.shift });
  }

  function install() {
    ChromeUtils.registerWindowActor("DaliNiraContextMenu", {
      safeForUntrustedWebProcess: true, allFrames: true, includeChrome: false,
      messageManagerGroups: ["browsers"], matches: ["http://*/*", "https://*/*", NEW_TAB_URI + "*"],
      parent: { esModuleURI: "chrome://dng/content/DaliNiraContextMenuParent.sys.mjs" },
      // The system group runs after every page listener: defaultPrevented is final.
      child: { esModuleURI: "chrome://dng/content/DaliNiraContextMenuChild.sys.mjs",
        events: { contextmenu: { mozSystemGroup: true }, mouseup: { mozSystemGroup: true } } },
    });
  }
  return { feature, editFeature, install, receive, test, request, edit, get enabled() { return enabled; },
    get editEnabled() { return editEnabled; },
    negotiate(features) {
      enabled = Array.isArray(features) && features.includes(feature);
      editEnabled = enabled && features.includes(editFeature);
    } };
})();
