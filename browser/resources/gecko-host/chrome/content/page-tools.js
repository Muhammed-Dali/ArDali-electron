/* Page tools the other engines have: "Save link as", print, print to PDF
 * and a picture of the visible page. Typed commands only; a PDF or picture
 * is written into this session's private export directory, under a name
 * DaliNira chose, for DaliNira to move where the user asked. */
"use strict";
const DngPageTools = (() => {
  const feature = "page-tools-v1";
  const EXPORT_ROOT = Services.env.get("DNG_EXPORT_ROOT");
  let enabled = false;

  function exportPath(token, extension) {
    if (!EXPORT_ROOT || typeof token !== "string" || !/^[0-9a-f]{32}$/.test(token)) throw new Error("invalid-argument");
    return PathUtils.join(EXPORT_ROOT, token + extension);
  }
  // The tab's current top-level web document, as DaliNira named it.
  function current(t, documentId) {
    const wg = t.browser.browsingContext?.currentWindowGlobal;
    const principal = wg?.documentPrincipal;
    if (t.crashed || t.closing || typeof documentId !== "string" || DngTabs.documentId(t) !== documentId || !wg ||
        !principal?.isContentPrincipal || !(principal.schemeIs("http") || principal.schemeIs("https")))
      throw new Error("stale-document");
    return wg;
  }
  function printSettings() {
    const settings = Cc["@mozilla.org/gfx/printsettings-service;1"].getService(Ci.nsIPrintSettingsService)
      .createNewPrintSettings();
    // As the other engines' "Save as PDF": the page itself, no header or
    // footer lines (title, URL, date, page numbers).
    for (const name of ["headerStrLeft", "headerStrCenter", "headerStrRight", "footerStrLeft", "footerStrCenter", "footerStrRight"])
      settings[name] = "";
    settings.printSilent = true;
    return settings;
  }
  async function print(t, settings) {
    try {
      await t.browser.browsingContext.print(settings);
    } catch (e) {
      throw new Error("print-failed");
    }
  }

  async function printPdf(t, msg) {
    current(t, msg.documentId);
    const path = exportPath(msg.token, ".pdf");
    const settings = printSettings();
    settings.outputDestination = Ci.nsIPrintSettings.kOutputDestinationFile;
    settings.outputFormat = Ci.nsIPrintSettings.kOutputFormatPDF;
    settings.toFileName = path;
    await print(t, settings);
    return { bytes: (await IOUtils.stat(path)).size };
  }
  // To a printer the user chose in DaliNira's print dialog (by its name).
  async function printDocument(t, msg) {
    current(t, msg.documentId);
    if (typeof msg.printer !== "string" || !msg.printer || msg.printer.length > 256 || /[\0\n\r]/.test(msg.printer) ||
        !Number.isSafeInteger(msg.copies) || msg.copies < 1 || msg.copies > 99)
      throw new Error("invalid-argument");
    const settings = printSettings();
    settings.printerName = msg.printer;
    settings.outputDestination = Ci.nsIPrintSettings.kOutputDestinationPrinter;
    settings.numCopies = msg.copies;
    await print(t, settings);
    return {};
  }
  async function snapshot(t, msg) {
    const wg = current(t, msg.documentId);
    const path = exportPath(msg.token, ".png");
    if (typeof msg.scale !== "number" || !(msg.scale >= 0.5 && msg.scale <= 4)) throw new Error("invalid-argument");
    // The visible part of the page, in page coordinates (the page actor's
    // numbers only). A null rect would draw the view through the compositor's
    // widget layers, which a headless or failed compositor leaves blank; a
    // rect paints the document itself, in every process it spans.
    const viewport = await wg.getActor("DaliNiraPage").sendQuery("Page:Viewport", { documentId: msg.documentId });
    if (DngTabs.documentId(t) !== msg.documentId || viewport?.documentId !== msg.documentId) throw new Error("stale-document");
    const { x, y, width, height } = viewport;
    if (![x, y, width, height].every(Number.isFinite) || x < 0 || y < 0 || width < 1 || height < 1 ||
        width > 16384 || height > 16384)
      throw new Error("command-failed");
    const bitmap = await wg.drawSnapshot(new DOMRect(x, y, width, height), msg.scale, "white");
    try {
      if (bitmap.width < 1 || bitmap.height < 1 || bitmap.width * bitmap.height > 64 * 1024 * 1024)
        throw new Error("command-failed");
      const canvas = document.createElementNS("http://www.w3.org/1999/xhtml", "canvas");
      canvas.width = bitmap.width;
      canvas.height = bitmap.height;
      canvas.getContext("2d").drawImage(bitmap, 0, 0);
      const blob = await new Promise(resolve => canvas.toBlob(resolve, "image/png"));
      if (!blob) throw new Error("command-failed");
      await IOUtils.write(path, new Uint8Array(await blob.arrayBuffer()), { mode: "create" });
      return { width: bitmap.width, height: bitmap.height };
    } finally {
      bitmap.close();
    }
  }
  // "Save link as": the same hand-over to DaliNira's download manager as a
  // download the page starts itself (cookies only for the page's own origin).
  function saveLink(t, msg) {
    current(t, msg.documentId);
    DngCore.saveLink(t, msg.url);
    return {};
  }

  // The tab menu's "Mute site": every sound of the tab, Web Audio included.
  function setMuted(t, msg) {
    if (typeof msg.muted !== "boolean") throw new Error("invalid-argument");
    const controller = t.browser.browsingContext?.mediaController;
    // Nightly: MediaController mute()/unmute()/isMuted. ESR: the <browser> API,
    // which also mutes the whole BrowsingContext (Web Audio included).
    if (controller && typeof controller.mute === "function" && typeof controller.unmute === "function" &&
        "isMuted" in controller) {
      if (msg.muted) controller.mute();
      else controller.unmute();
      return { muted: controller.isMuted };
    }
    const browser = t.browser;
    if (typeof browser?.mute !== "function" || typeof browser.unmute !== "function" || !browser.browsingContext)
      throw new Error("tab-busy");
    if (msg.muted) browser.mute();
    else browser.unmute();
    return { muted: browser.audioMuted };
  }

  // Keep a background Web App's HTML media suspended without discarding the
  // document. The embedder separately uses the tab-wide mute for Web Audio
  // and for players that ignore a standard media-session pause.
  function setInactiveMedia(t, msg) {
    if (typeof msg.suspended !== "boolean") throw new Error("invalid-argument");
    const context = t.browser?.browsingContext;
    if (!context || t.closing) throw new Error("tab-busy");
    const principal = context.currentWindowGlobal?.documentPrincipal;
    const controller = context.mediaController;
    if (msg.suspended && principal?.isContentPrincipal &&
        (principal.schemeIs("https") || principal.schemeIs("http")) &&
        (controller?.isPlaying || controller?.isAudible)) {
      try {
        // ESR's pause() ignores the extra argument. Newer Gecko accepts
        // the explicit user pause reason, leaving playback position intact.
        controller.pause("user");
      } catch (_) {
        try { controller.stop(); } catch (_) {}
      }
    }
    if ("suspendMediaWhenInactive" in context)
      context.suspendMediaWhenInactive = msg.suspended;
    return {};
  }

  // DaliNira's cookie setting: Total Cookie Protection (partition_foreign=5),
  // cross-site tracker cookies (reject_trackers=4), all third-party (third_party=1),
  // block all (block_all=2), or allow all (allow_all=0); private windows too.
  function setCookiePolicy(msg) {
    const behaviors = {
      allow_all: Ci.nsICookieService.BEHAVIOR_ACCEPT,
      third_party: Ci.nsICookieService.BEHAVIOR_REJECT_FOREIGN,
      block_all: Ci.nsICookieService.BEHAVIOR_REJECT,
      reject_trackers: Ci.nsICookieService.BEHAVIOR_REJECT_TRACKER,
      partition_foreign: Ci.nsICookieService.BEHAVIOR_PARTITION_FOREIGN,
    };
    if (typeof msg.policy !== "string" || !Object.hasOwn(behaviors, msg.policy)) throw new Error("invalid-argument");
    for (const name of ["network.cookie.cookieBehavior", "network.cookie.cookieBehavior.pbmode"])
      Services.prefs.setIntPref(name, behaviors[msg.policy]);
    return { behavior: behaviors[msg.policy] };
  }

  // Strictly allowlisted live user preferences (never security/sandbox/signing/proxy-bypass prefs).
  const LIVE_PREFS = Object.freeze({
    "network.trr.mode": v => Number.isInteger(v) && [0, 2, 3, 5].includes(v),
    "network.trr.uri": v => typeof v === "string" && v.length > 0 && v.length <= 512 && /^https:\/\/[^\s@]+$/.test(v),
    "network.trr.custom_uri": v => typeof v === "string" && v.length > 0 && v.length <= 512 && /^https:\/\/[^\s@]+$/.test(v),
    "javascript.enabled": v => typeof v === "boolean",
    "permissions.default.image": v => Number.isInteger(v) && (v === 1 || v === 2),
    "dom.disable_open_during_load": v => typeof v === "boolean",
    "media.autoplay.default": v => Number.isInteger(v) && [0, 1, 5].includes(v),
    "media.eme.enabled": v => typeof v === "boolean",
    "security.mixed_content.block_active_content": v => typeof v === "boolean",
    "privacy.sanitize.sanitizeOnShutdown": v => typeof v === "boolean",
    "privacy.clearOnShutdown_v2.cookiesAndStorage": v => typeof v === "boolean",
    "full-screen-api.allow-trusted-requests-only": v => typeof v === "boolean",
    "layout.spellcheckDefault": v => Number.isInteger(v) && [0, 1, 2].includes(v),
    "spellchecker.dictionary": v => typeof v === "string" && v.length <= 128 && /^[A-Za-z0-9,_-]*$/.test(v),
    "intl.accept_languages": v => typeof v === "string" && v.length > 0 && v.length <= 256 && /^[A-Za-z0-9,_ -]+$/.test(v),
    // Enhanced Tracking Protection (Firefox Nightly ContentBlockingPrefs)
    "browser.contentblocking.category": v => typeof v === "string" && ["standard", "strict", "custom"].includes(v),
    "privacy.trackingprotection.enabled": v => typeof v === "boolean",
    "privacy.trackingprotection.pbmode.enabled": v => typeof v === "boolean",
    "privacy.trackingprotection.socialtracking.enabled": v => typeof v === "boolean",
    "privacy.trackingprotection.cryptomining.enabled": v => typeof v === "boolean",
    "privacy.trackingprotection.fingerprinting.enabled": v => typeof v === "boolean",
    "privacy.trackingprotection.emailtracking.enabled": v => typeof v === "boolean",
    "privacy.trackingprotection.emailtracking.pbmode.enabled": v => typeof v === "boolean",
    "privacy.annotate_channels.strict_list.enabled": v => typeof v === "boolean",
    "privacy.query_stripping.enabled": v => typeof v === "boolean",
    "privacy.query_stripping.enabled.pbmode": v => typeof v === "boolean",
    "privacy.fingerprintingProtection.pbmode": v => typeof v === "boolean",
    "privacy.bounceTrackingProtection.mode": v => Number.isInteger(v) && [0, 1, 2, 3].includes(v),
    "network.http.referer.disallowCrossSiteRelaxingDefault": v => typeof v === "boolean",
    "network.http.referer.disallowCrossSiteRelaxingDefault.top_navigation": v => typeof v === "boolean",
    // Native HTTPS-Only & Global Privacy Control
    "dom.security.https_only_mode": v => typeof v === "boolean",
    "dom.security.https_only_mode_pbm": v => typeof v === "boolean",
    "privacy.globalprivacycontrol.enabled": v => typeof v === "boolean",
    // Anti-fingerprinting surface reductions (Gecko 153.7.0 ESR compatible)
    "layout.css.font-visibility.standard": v => Number.isInteger(v) && [1, 2, 3].includes(v),
    "layout.css.font-visibility.private": v => Number.isInteger(v) && [1, 2, 3].includes(v),
    "layout.css.font-visibility.trackingprotection": v => Number.isInteger(v) && [1, 2, 3].includes(v),
    "webgl.enable-debug-renderer-info": v => typeof v === "boolean",
    "privacy.baselineFingerprintingProtection": v => typeof v === "boolean",
    "privacy.resistFingerprinting": v => typeof v === "boolean",
    "privacy.resistFingerprinting.letterboxing": v => typeof v === "boolean",
  });
  function setPreferences(msg) {
    if (!msg.prefs || typeof msg.prefs !== "object" || Array.isArray(msg.prefs)) throw new Error("invalid-argument");
    const entries = Object.entries(msg.prefs);
    if (entries.length > 64) throw new Error("invalid-argument");
    for (const [name, value] of entries) {
      if (!Object.hasOwn(LIVE_PREFS, name) || !LIVE_PREFS[name](value)) throw new Error("invalid-argument");
    }
    let applied = 0;
    for (const [name, value] of entries) {
      if (typeof value === "boolean") Services.prefs.setBoolPref(name, value);
      else if (typeof value === "number") Services.prefs.setIntPref(name, value);
      else if (typeof value === "string") Services.prefs.setStringPref(name, value);
      ++applied;
    }
    return { applied };
  }

  return { feature, get enabled() { return enabled; }, printPdf, printDocument, snapshot, saveLink, setMuted,
    setInactiveMedia, setCookiePolicy, setPreferences,
    negotiate(features) { enabled = !!EXPORT_ROOT && Array.isArray(features) && features.includes(feature); } };
})();
