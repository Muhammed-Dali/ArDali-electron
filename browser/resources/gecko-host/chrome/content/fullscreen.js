/* Element fullscreen (fullscreen-v1). A page's requestFullscreen() (a video
 * player's button, a double-click) runs the toolkit's DOM fullscreen
 * handshake through the DaliNiraFullscreen actors; Gecko never resizes the
 * display window itself (full-screen-api.ignore-widgets). Only the selected,
 * presented tab of its display window may enter, and only once DaliNira
 * negotiated the feature; DaliNira learns {tabId, fullscreen} and takes its
 * own window fullscreen, or back. DaliNira's exit_fullscreen (Escape in its
 * window, a tab switch) leaves it; so does selecting another tab here.
 */
"use strict";
const DngFullscreen = (() => {
  const feature = "fullscreen-v1";
  let enabled = false;
  let reported = null;  // the tab DaliNira was last told is fullscreen
  const watched = new WeakSet();  // display windows whose fullscreen exit is observed

  function report(t, fullscreen) {
    if (DngIpc.connected && DngIpc.protocol === 3) DngIpc.send("fullscreen", { tabId: t.id, fullscreen });
  }
  function eligible(t) {
    return enabled && DngIpc.connected && DngIpc.protocol === 3 && !!t && !t.crashed && !t.lifecycleDiscarded &&
      DngTabs.isActive(t) && t.presented !== false;
  }
  // The display window left DOM fullscreen (the page, Escape, an abort).
  function left(win) {
    if (win.document.fullscreenElement || !reported || reported.display.window !== win) return;
    const t = reported;
    reported = null;
    report(t, false);
  }
  // DaliNiraFullscreenParent: the display window holds `browser` fullscreen
  // and its page is entering. False refuses (the parent aborts).
  function entered(browser) {
    const t = DngTabs.tabForBrowser(browser);
    if (!eligible(t) || browser.documentGlobal !== t.display.window) return false;
    const win = t.display.window;
    if (!watched.has(win)) {
      watched.add(win);
      win.addEventListener("MozDOMFullscreen:Exited", () => left(win), true, false);
    }
    if (reported && reported !== t) report(reported, false);
    reported = t;
    report(t, true);
    return true;
  }
  // Leaves fullscreen in the tab's display window (the parent cleans up the
  // page and `left` tells DaliNira).
  function exit(t) {
    const doc = t.display.window?.document;
    if (doc?.fullscreenElement) doc.exitFullscreen().catch(() => {});
    else if (reported === t) left(t.display.window);
  }
  // exit_fullscreen {tabId}: an exit of a tab that is not fullscreen is a no-op.
  function command(t) {
    if (!enabled) throw new Error("unknown-command");
    exit(t);
  }
  // Another tab of the same display window is being selected (Firefox exits
  // DOM fullscreen on TabSelect too).
  function activation(t) {
    if (reported && reported !== t && reported.display === t.display) exit(reported);
  }
  // A tab that is going away.
  function retire(t) {
    if (reported !== t) return;
    exit(t);
    if (reported === t) { reported = null; report(t, false); }
  }
  function install() {
    ChromeUtils.registerWindowActor("DaliNiraFullscreen", {
      safeForUntrustedWebProcess: true, allFrames: true, includeChrome: false,
      messageManagerGroups: ["browsers"],
      parent: { esModuleURI: "chrome://dng/content/DaliNiraFullscreenParent.sys.mjs" },
      child: { esModuleURI: "chrome://dng/content/DaliNiraFullscreenChild.sys.mjs",
        events: { "MozDOMFullscreen:Request": {}, "MozDOMFullscreen:Entered": {}, "MozDOMFullscreen:NewOrigin": {},
                  "MozDOMFullscreen:Exit": {}, "MozDOMFullscreen:Exited": {} } },
    });
  }
  return { feature, install, entered, command, activation, retire, get enabled() { return enabled; },
    negotiate(features) { enabled = Array.isArray(features) && features.includes(feature); } };
})();
window.DngFullscreen = DngFullscreen;
