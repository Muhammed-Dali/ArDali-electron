/* Login form detection and user-initiated login/registration capture
 * (login-capture-v1). Strictly separate from DaliNiraLogin (login-fill-v1)
 * and disabled completely in Tor mode and private browsing windows.
 */
"use strict";
const DngLoginCapture = (() => {
  const feature = "login-capture-v1";
  const MAX_PER_SECOND = 16;
  let enabled = false;

  function isTorMode() {
    try {
      return Services.prefs.getBoolPref("dalinira.tor.mode", false);
    } catch (_) {
      return false;
    }
  }

  function canonicalHttpsOrigin(value) {
    if (typeof value !== "string" || !value.startsWith("https://") || value.length > 512) return "";
    try {
      const parsed = new URL(value);
      if (parsed.protocol !== "https:" || parsed.origin !== value || parsed.username ||
          parsed.password || parsed.pathname !== "/" || parsed.search || parsed.hash) {
        return "";
      }
      return parsed.origin;
    } catch (_) {
      return "";
    }
  }

  function allowed(tab) {
    const now = Date.now();
    tab.loginCaptureReportTimes = (tab.loginCaptureReportTimes || []).filter(at => now - at < 1000);
    if (tab.loginCaptureReportTimes.length >= MAX_PER_SECOND) return false;
    tab.loginCaptureReportTimes.push(now);
    return true;
  }

  function receive(actor, message) {
    const data = message?.data;
    try {
      if (isTorMode() || !enabled || !DngIpc.connected || DngIpc.protocol !== 3) return;
      if (message.name !== "LoginCapture:FormDetected" &&
          message.name !== "LoginCapture:Submitted" &&
          message.name !== "LoginCapture:FieldFocus") return;
      const wg = actor.manager;
      const bc = wg?.browsingContext;
      const top = bc?.top;
      const t = top ? DngTabs.tabForBrowser(top.embedderElement) : null;
      if (!t || t.crashed || t.closing || t.moving || t.recovering || t.display?.private ||
          bc !== top || bc !== t.browser?.browsingContext || bc.currentWindowGlobal !== wg) {
        return;
      }
      if (bc.sandboxFlags !== 0) return;
      const principal = wg.documentPrincipal;
      if (!principal || !principal.isContentPrincipal || principal.isNullPrincipal ||
          principal.isSystemPrincipal || !principal.schemeIs("https") ||
          principal.originAttributes?.privateBrowsingId !== 0) {
        return;
      }
      const documentId = DngTabs.documentId(t);
      const origin = canonicalHttpsOrigin(data?.origin);
      if (!documentId || !origin || data?.documentId !== documentId ||
          principal.originNoSuffix !== origin || !allowed(t)) {
        return;
      }
      if (message.name === "LoginCapture:FormDetected") {
        DngIpc.send("login-form-detected", { tabId: t.id, documentId, origin });
        return;
      }
      if (message.name === "LoginCapture:FieldFocus") {
        const focused = data?.focused === true;
        const x = Number.isInteger(data?.x) && data.x >= 0 && data.x <= 16384 ? data.x : 0;
        const y = Number.isInteger(data?.y) && data.y >= 0 && data.y <= 16384 ? data.y : 0;
        const height = Number.isInteger(data?.height) && data.height >= 0 && data.height <= 2048 ? data.height : 0;
        DngIpc.send("login-field-focus", { tabId: t.id, documentId, origin, focused, x, y, height });
        return;
      }
      if (typeof data.username !== "string" || !data.username.length || data.username.length > 1024 ||
          typeof data.password !== "string" || !data.password.length || data.password.length > 4096) {
        return;
      }
      DngIpc.send("login-submitted", {
        tabId: t.id,
        documentId,
        origin,
        username: data.username,
        password: data.password,
      });
    } finally {
      if (data && typeof data === "object") {
        delete data.username;
        delete data.password;
      }
    }
  }

  function install() {
    if (isTorMode()) return;
    ChromeUtils.registerWindowActor("DaliNiraLoginCapture", {
      safeForUntrustedWebProcess: true,
      allFrames: false,
      includeChrome: false,
      messageManagerGroups: ["browsers"],
      matches: ["https://*/*"],
      parent: { esModuleURI: "chrome://dng/content/DaliNiraLoginCaptureParent.sys.mjs" },
      child: {
        esModuleURI: "chrome://dng/content/DaliNiraLoginCaptureChild.sys.mjs",
        events: {
          DOMContentLoaded: {},
          pageshow: {},
          pagehide: {},
          focusin: { capture: true },
          focusout: { capture: true },
          scroll: { capture: true },
          submit: { capture: true },
          keydown: { capture: true },
          click: { capture: true },
        },
      },
    });
  }

  return {
    feature,
    install,
    receive,
    get enabled() { return enabled; },
    negotiate(features) {
      enabled = !isTorMode() && Array.isArray(features) && features.includes(feature);
    },
  };
})();
