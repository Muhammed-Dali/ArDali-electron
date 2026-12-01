/* Installable web apps (web-app-v1): which documents can be installed as an
 * app, for DaliNira's address-bar "Install" button. A tab's current top-level
 * secure document reports its manifest's app state (DaliNiraWebAppChild);
 * every field is bounded and checked again here against the document the
 * actor belongs to, and DaliNira hears only after it negotiated the feature.
 */
"use strict";
const DngWebApp = (() => {
  const feature = "web-app-v1";
  const identityFeature = "web-app-identity-v1";
  const MAX_NAME = 128;
  const MAX_URL = 2048;
  const MAX_PER_SECOND = 4;
  // A 128x128 PNG; its base64 must fit one 64 KiB IPC frame with room to spare.
  const MAX_ICON_PNG = 48 * 1024;
  let enabled = false;
  let identityEnabled = false;

  function text(value, limit) {
    return typeof value === "string"
      ? value.replace(/[\u0000-\u001f\u007f]/g, " ").replace(/\s+/g, " ").trim().slice(0, limit) : "";
  }
  // A secure http(s) URL without credentials; with `origin`, of that origin.
  function appUrl(spec, origin) {
    if (typeof spec !== "string" || !spec || spec.length > MAX_URL) return "";
    try {
      const uri = Services.io.newURI(spec);
      const local = uri.host === "localhost" || uri.host === "127.0.0.1" || uri.host === "::1";
      if (!(uri.schemeIs("https") || (uri.schemeIs("http") && local)) || !uri.host || uri.userPass) return "";
      if (origin && uri.prePath !== origin) return "";
      return uri.spec.length <= MAX_URL ? uri.spec : "";
    } catch (e) {
      return "";
    }
  }
  function allowed(t) {
    const now = Date.now();
    t.webAppReportTimes = (t.webAppReportTimes || []).filter(at => now - at < 1000);
    if (t.webAppReportTimes.length >= MAX_PER_SECOND) return false;
    t.webAppReportTimes.push(now);
    return true;
  }

  function receive(actor, message) {
    if (!enabled || !DngIpc.connected || DngIpc.protocol !== 3 || message.name !== "WebApp:State") return;
    const wg = actor.manager;
    const bc = wg?.browsingContext;
    const top = bc?.top;
    const t = top ? DngTabs.tabForBrowser(top.embedderElement) : null;
    if (!t || t.crashed || bc !== top || bc !== t.browser.browsingContext || bc.currentWindowGlobal !== wg) return;
    const principal = wg.documentPrincipal;
    if (!principal || principal.isSystemPrincipal || !principal.isContentPrincipal || !wg.documentURI) return;
    const origin = appUrl(wg.documentURI.spec) ? wg.documentURI.prePath : "";
    if (!origin || !allowed(t)) return;
    const data = message.data || {};
    const state = { installable: false, name: "", startUrl: "", scope: "", iconUrl: "", themeColor: "" };
    if (identityEnabled) state.manifestId = "";
    if (data.installable === true) {
      const name = text(data.name, MAX_NAME);
      const startUrl = appUrl(data.startUrl, origin);
      const scope = data.scope ? appUrl(data.scope, origin) : "";
      const iconUrl = appUrl(data.iconUrl);
      const themeColor = typeof data.themeColor === "string" && /^#[0-9a-f]{6}$/.test(data.themeColor) ? data.themeColor : "";
      const manifestId = identityEnabled && data.manifestId ? appUrl(data.manifestId, origin) : "";
      if (name && startUrl && iconUrl && (!data.scope || scope) && (!identityEnabled || !data.manifestId || manifestId)) {
        Object.assign(state, { installable: true, name, startUrl, scope, iconUrl, themeColor });
        if (identityEnabled) state.manifestId = manifestId;
      }
    }
    const documentId = DngTabs.documentId(t);
    // What web_app_icon may fetch: this document's own reported icon only.
    t.webApp = state.installable ? { documentId, wg, iconUrl: state.iconUrl } : null;
    DngIpc.send("web-app", { tabId: t.id, documentId, ...state });
  }

  // web_app_icon: the launcher icon of the app the tab's current document
  // reported, fetched by that document's actor, as a bounded PNG (base64).
  async function icon(t, msg) {
    const current = () => !t.crashed && typeof msg.documentId === "string" && msg.documentId === DngTabs.documentId(t);
    if (!enabled || !current()) throw Error("stale-document");
    const app = t.webApp;
    const wg = t.browser.browsingContext?.currentWindowGlobal;
    if (!app || app.documentId !== msg.documentId || app.wg !== wg) throw Error("not-installable");
    const reply = await wg.getActor("DaliNiraWebApp").sendQuery("WebApp:Icon", { iconUrl: app.iconUrl });
    if (!current() || t.browser.browsingContext?.currentWindowGlobal !== wg) throw Error("stale-document");
    const png = reply?.png;
    if (!ArrayBuffer.isView(png) || png.byteLength < 8 || png.byteLength > MAX_ICON_PNG) throw Error("icon-unavailable");
    const bytes = new Uint8Array(png.buffer, png.byteOffset, png.byteLength);
    if ([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a].some((b, i) => bytes[i] !== b)) throw Error("icon-unavailable");
    let binary = "";
    for (let i = 0; i < bytes.length; i += 8192) binary += String.fromCharCode.apply(null, bytes.subarray(i, i + 8192));
    return { documentId: msg.documentId, png: btoa(binary) };
  }

  function install() {
    ChromeUtils.registerWindowActor("DaliNiraWebApp", {
      safeForUntrustedWebProcess: true, allFrames: false, includeChrome: false,
      messageManagerGroups: ["browsers"], matches: ["https://*/*", "http://localhost/*", "http://127.0.0.1/*"],
      parent: { esModuleURI: "chrome://dng/content/DaliNiraWebAppParent.sys.mjs" },
      child: { esModuleURI: "chrome://dng/content/DaliNiraWebAppChild.sys.mjs",
        events: { pageshow: {}, DOMLinkAdded: {}, DOMLinkChanged: {} } },
    });
  }
  return { feature, identityFeature, install, receive, icon, get enabled() { return enabled; },
    negotiate(features) {
      enabled = Array.isArray(features) && features.includes(feature);
      identityEnabled = enabled && features.includes(identityFeature);
    } };
})();
