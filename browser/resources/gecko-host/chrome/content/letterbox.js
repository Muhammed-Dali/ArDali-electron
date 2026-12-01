/* Letterboxing for strict fingerprinting resistance (privacy.resistFingerprinting
 * with privacy.resistFingerprinting.letterboxing). Firefox starts toolkit's
 * RFPHelper from its browser frontend, which this host does not run, so the
 * pref alone does nothing here. This module does the same job inside the host's
 * display windows: every content browser of a display's stack is sized to the
 * rounded page area (rules in DaliNiraLetterboxMath.sys.mjs) and centred, so
 * the screen/window size a page sees is one of few steps instead of the exact
 * size of the page area. Pages Firefox exempts (privileged, about:, PDF viewer,
 * view-source, extensions) and elements in DOM fullscreen keep their full size.
 * Disabled, every style set here is removed. The Qt side is not involved. */
"use strict";
const DngLetterbox = (() => {
  const Math_ = ChromeUtils.importESModule("chrome://dng/content/DaliNiraLetterboxMath.sys.mjs");
  const PREF_RFP = "privacy.resistFingerprinting";
  const PREF_LETTERBOX = "privacy.resistFingerprinting.letterboxing";
  const PREF_DIMENSIONS = "privacy.resistFingerprinting.letterboxing.dimensions";
  const MARGIN_COLOR = "#1e1f22";
  const BROWSER_PROPS = ["width", "height", "justify-self", "align-self"];
  const attached = new WeakSet();  // display windows already observed
  const styled = new WeakSet();    // browsers carrying our style
  let dimensions = [];

  function active() {
    return Services.prefs.getBoolPref(PREF_RFP, false) && Services.prefs.getBoolPref(PREF_LETTERBOX, false);
  }
  function loadDimensions() {
    const value = Services.prefs.getStringPref(PREF_DIMENSIONS, "");
    dimensions = Math_.parseDimensions(value);
    if (value && !dimensions.length) dump("DNG-LETTERBOX invalid " + PREF_DIMENSIONS + "\n");
  }
  function exempt(browser) {
    try {
      const bc = browser.browsingContext;
      const principal = bc?.currentWindowGlobal?.documentPrincipal;
      const uri = bc?.currentURI;
      if (!principal || !uri) return false;
      return Math_.exemptFromLetterboxing({
        isSystemPrincipal: principal.isSystemPrincipal, origin: principal.origin,
        scheme: uri.scheme, filePath: uri.schemeIs("about") ? uri.filePath : "",
        hasAddonPolicy: !!principal.addonPolicy,
      });
    } catch (e) {
      return false;
    }
  }
  function reset(browser) {
    if (!styled.has(browser)) return;
    for (const prop of BROWSER_PROPS) browser.style.removeProperty(prop);
    styled.delete(browser);
  }
  function resetDisplay(display) {
    display.stack.style.removeProperty("background-color");
    display.stack.style.removeProperty("min-width");
    display.stack.style.removeProperty("min-height");
    display.stack.style.removeProperty("overflow");
    for (const browser of display.stack.querySelectorAll("browser")) reset(browser);
  }
  // Sizes every browser of the display (or restores them).
  function refreshDisplay(display) {
    if (!display?.stack?.isConnected) return;
    const win = display.window;
    if (!active() || display.document.fullscreenElement) {
      resetDisplay(display);
      return;
    }
    const size = Math_.roundedSize(Math.floor(win.innerWidth), Math.floor(win.innerHeight), dimensions);
    if (size.width < 1 || size.height < 1) return;
    // The stack must be free to shrink below its (letterboxed) content, or the
    // display could never get smaller than the last rounded size.
    display.stack.style.setProperty("min-width", "0");
    display.stack.style.setProperty("min-height", "0");
    display.stack.style.setProperty("overflow", "hidden");
    display.stack.style.setProperty("background-color", MARGIN_COLOR);
    for (const browser of display.stack.querySelectorAll("browser")) {
      if (exempt(browser)) {
        reset(browser);
        continue;
      }
      browser.style.setProperty("width", size.width + "px");
      browser.style.setProperty("height", size.height + "px");
      browser.style.setProperty("justify-self", "center");
      browser.style.setProperty("align-self", "center");
      styled.add(browser);
    }
  }
  function refreshAll() {
    for (const display of DngDisplays.all()) refreshDisplay(display);
  }
  // A display window of the host (host.js, per display).
  function attachDisplay(display) {
    const win = display.window;
    if (attached.has(win)) return;
    attached.add(win);
    const refresh = () => refreshDisplay(display);
    win.addEventListener("resize", refresh);
    // DOM fullscreen: the page owns the whole area (DngFullscreen).
    win.addEventListener("MozDOMFullscreen:Entered", refresh, true);
    win.addEventListener("MozDOMFullscreen:Exited", refresh, true);
    const observer = new win.MutationObserver(refresh);
    observer.observe(display.stack, { childList: true });
    win.addEventListener("unload", () => observer.disconnect(), { once: true });
    refresh();
  }
  // A browser's page changed (location, process switch, tab move).
  function refreshBrowser(browser) {
    const display = DngDisplays.forBrowser(browser);
    if (display && active()) refreshDisplay(display);
  }
  function install() {
    loadDimensions();
    const observer = {
      observe(subject, topic, data) {
        if (data === PREF_DIMENSIONS) loadDimensions();
        refreshAll();
      },
    };
    for (const name of [PREF_RFP, PREF_LETTERBOX, PREF_DIMENSIONS]) Services.prefs.addObserver(name, observer);
  }
  install();
  return { attachDisplay, refreshBrowser, refreshAll };
})();
window.DngLetterbox = DngLetterbox;
