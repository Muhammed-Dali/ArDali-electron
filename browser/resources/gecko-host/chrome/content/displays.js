/* Display windows, from the session controller's side.
 *
 * Each display window (display.xhtml) owns its browser stack, its active
 * tab, its geometry and focus reports, the shortcut listener and popup
 * placement (browserDOMWindow). Nothing here names a presentation backend:
 * the embedder finds and presents a display by its title tag alone.
 *
 * Without "multi-window-v1" there is one display window per session, tagged
 * with the welcome's tag (Phase 1a). With it, every display has an identity
 * DaliNira issued: a window id ("win-" + 32 hex) and a title tag (32 hex),
 * each used once per session and never reused, even after the display
 * closed. The embedder opens further displays (create_window) and closes
 * them, guarded like shutdown (close_window); the last display only goes
 * with the session (shutdown). A display never closes on a window-manager
 * request (display.js), and its tabs never leave it (no tab moves).
 */
"use strict";
const DngDisplays = (() => {
  const { DaliNiraHostRegistry } = ChromeUtils.importESModule("chrome://dng/content/DaliNiraHostRegistry.sys.mjs");
  const FEATURE = "multi-window-v1";
  const EMBEDDED = "embedded-display-v1";
  // present_window carries the native size of the page area the display is
  // adopted into, applied before Gecko shows it (never its own 1280x800).
  const EMBEDDED_SIZE = "embedded-display-size-v1";
  const MAX_DISPLAY_EDGE = 16384;
  const TAB_MOVE = "tab-move-v1";  // move_tab (Phase 1c); only with multi-window-v1
  // Private display windows (DaliNira's private windows): Gecko's own private
  // browsing, every tab of such a window in the private origin attributes.
  const PRIVATE = "private-windows-v1";
  const URI = "chrome://dng/content/display.xhtml";
  const WINDOW_ID = /^win-[0-9a-f]{32}$/;
  const TAG = /^[0-9a-f]{32}$/;
  const MAX_DISPLAYS = 8;
  const OPEN_TIMEOUT_MS = 10000;
  const displays = new Map();  // display window -> display
  const opening = new Map();   // display window being opened -> resolve(display)
  const usedIds = new Set();   // every window id and tag of this session, open or closed
  const usedTags = new Set();
  let primary = null;
  let setup = null;            // the controller's per-display setup (host.js)
  let lost = null;             // the controller's handler of a display that went away
  let enabled = false;
  let embedded = false;
  let embeddedSize = false;
  let tabMove = false;
  let privateWindows = false;

  function attach(win) {
    if (displays.has(win)) return displays.get(win);
    const stack = win.document.getElementById("browser-stack");
    if (!stack || win.document.documentURI !== URI) throw new Error("not a display window");
    const display = { window: win, document: win.document, stack, activeTabId: null,
      windowId: null, tag: null, closing: false, closed: null };
    display.closed = new Promise(resolve => { display.markClosed = resolve; });
    displays.set(win, display);
    if (!primary) primary = display;
    setup?.(display);
    opening.get(win)?.(display);
    return display;
  }
  function detach(win) {
    const display = displays.get(win);
    if (!display) return;
    displays.delete(win);
    if (primary === display) primary = displays.values().next().value || null;
    display.markClosed();
    // Gone without close_window (never on quit): its tabs went with it.
    if (!display.closing && !Services.startup.shuttingDown) lost?.(display);
  }
  // The controller takes over every display that loaded before it.
  function adopt(perDisplay, onLost) {
    setup = perDisplay;
    lost = onLost;
    for (const win of DaliNiraHostRegistry.displays()) attach(win);
    return primary;
  }
  function forBrowser(browser) {
    for (const display of displays.values()) if (display.document === browser?.ownerDocument) return display;
    return null;
  }
  function negotiate(features) {
    enabled = Array.isArray(features) && features.includes(FEATURE);
    embedded = enabled && features.includes(EMBEDDED);
    embeddedSize = embedded && features.includes(EMBEDDED_SIZE);
    tabMove = enabled && features.includes(TAB_MOVE);
    privateWindows = enabled && features.includes(PRIVATE);
  }
  // An identity DaliNira issued: well formed, and new to this session.
  function checkIdentity(windowId, tag) {
    if (typeof windowId !== "string" || !WINDOW_ID.test(windowId) || typeof tag !== "string" || !TAG.test(tag))
      throw new Error("invalid-argument");
    if (usedIds.has(windowId) || usedTags.has(tag)) throw new Error("duplicate-window");
  }
  // Names a display: the embedder presents it by this title.
  function identify(display, windowId, tag) {
    checkIdentity(windowId, tag);
    usedIds.add(windowId);
    usedTags.add(tag);
    display.windowId = windowId;
    display.tag = tag;
    display.document.title = `DNG-HOST ${tag}`;
  }
  // An open display by its window id; never one that is closing.
  function byId(windowId) {
    if (typeof windowId !== "string" || !WINDOW_ID.test(windowId)) return null;
    for (const display of displays.values()) if (display.windowId === windowId && !display.closing) return display;
    return null;
  }
  // The authenticated native embedder calls this only after verifying that
  // the display's native window is a descendant of its intended Qt window.
  // Gecko must show its own widget too, so GTK/WebRender begin painting.
  // With embedded-display-size-v1, `width`/`height` (device pixels, both or
  // neither, integers 1..16384) size the display first, so its first frame
  // is laid out and painted at the page area's size.
  function present(windowId, width, height) {
    if (!embedded) throw new Error("invalid-argument");
    const sized = width !== undefined || height !== undefined;
    const edge = v => Number.isInteger(v) && v >= 1 && v <= MAX_DISPLAY_EDGE;
    if (sized && (!embeddedSize || !edge(width) || !edge(height))) throw new Error("invalid-argument");
    const display = byId(windowId);
    if (!display) throw new Error("unknown-window");
    const base = display.window.docShell.treeOwner.QueryInterface(Ci.nsIBaseWindow);
    if (sized) base.setSize(width, height, false);
    base.visibility = true;
    try { display.stack?.querySelector('browser[primary="true"]')?.focus(); } catch (_) {}
  }
  // A new display window with this identity, once it loaded and the
  // controller attached it.
  async function open(windowId, tag, isPrivate = false) {
    checkIdentity(windowId, tag);
    if (isPrivate && !privateWindows) throw new Error("invalid-argument");
    if (displays.size + opening.size >= MAX_DISPLAYS) throw new Error("window-limit");
    // Reserved now: a second create_window with either one is refused, even
    // while this one is still opening.
    usedIds.add(windowId);
    usedTags.add(tag);
    const win = Services.ww.openWindow(null, URI, "_blank", "chrome,dialog=no,all" + (isPrivate ? ",private" : ""), null);
    let timer;
    try {
      const display = await new Promise((resolve, reject) => {
        opening.set(win, resolve);
        timer = setTimeout(() => reject(new Error("window-open-failed")), OPEN_TIMEOUT_MS);
      });
      display.windowId = windowId;
      display.tag = tag;
      display.private = isPrivate;
      if (isPrivate && !display.window.docShell.QueryInterface(Ci.nsILoadContext).usePrivateBrowsing)
        throw new Error("window-open-failed");
      display.document.title = `DNG-HOST ${tag}`;
      return display;
    } catch (e) {
      try { win.close(); } catch (ignored) {}
      throw e;
    } finally {
      clearTimeout(timer);
      opening.delete(win);
    }
  }
  // Closes a display whose tabs the controller already closed.
  async function close(display) {
    display.closing = true;
    display.window.close();
    let timer;
    await Promise.race([display.closed,
      new Promise((resolve, reject) => { timer = setTimeout(() => reject(new Error("window-close-failed")), OPEN_TIMEOUT_MS); })]);
    clearTimeout(timer);
  }
  return { present, embeddedFeature: EMBEDDED, get embedded() { return embedded; },
    embeddedSizeFeature: EMBEDDED_SIZE, get embeddedSize() { return embeddedSize; }, attach, detach, adopt, forBrowser, negotiate, identify, byId, open, close, feature: FEATURE,
    tabMoveFeature: TAB_MOVE, privateFeature: PRIVATE, get privateWindows() { return privateWindows; }, get tabMove() { return tabMove; }, get enabled() { return enabled; }, get primary() { return primary; }, all() { return [...displays.values()]; } };
})();
