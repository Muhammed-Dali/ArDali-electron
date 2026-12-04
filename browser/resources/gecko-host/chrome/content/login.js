"use strict";

var DngLogin = {
  feature: "login-fill-v1",
  enabled: false,
  installed: false,

  install() {
    if (this.installed) return;
    try {
      ChromeUtils.registerWindowActor("DaliNiraLogin", {
        safeForUntrustedWebProcess: true,
        allFrames: false,
        includeChrome: false,
        messageManagerGroups: ["browsers"],
        matches: ["https://*/*"],
        child: {
          esModuleURI: "chrome://dng/content/DaliNiraLoginChild.sys.mjs",
        },
      });
      this.installed = true;
    } catch (e) {
      if (String(e).includes("Already registered")) this.installed = true;
    }
  },

  negotiate(features) {
    this.enabled =
      this.installed && Array.isArray(features) && features.includes(this.feature);
  },

  validOrigin(origin) {
    if (typeof origin !== "string" || !origin.startsWith("https://")) return false;
    try {
      const u = new URL(origin);
      return (
        u.protocol === "https:" &&
        !!u.hostname &&
        !u.username &&
        !u.password &&
        u.pathname === "/" &&
        !u.search &&
        !u.hash &&
        u.origin === origin &&
        `${u.origin}/` === u.href
      );
    } catch (_) {
      return false;
    }
  },

  validTarget(t, browser, wg, documentId, origin) {
    const bc = browser?.browsingContext;
    const principal = wg?.documentPrincipal || browser?.contentPrincipal;
    const rawUri = String(
      wg?.documentURI?.spec || browser?.currentURI?.spec || t?.lastUri || ""
    );
    return (
      !!t &&
      !t.crashed &&
      !t.closing &&
      !t.moving &&
      !t.recovering &&
      !t.display?.private &&
      !t.display?.closing &&
      !t.display?.unloading &&
      !t.lifecycleFrozen &&
      !t.lifecycleDiscarded &&
      (!t.lifecycleDesired || t.lifecycleDesired === "active") &&
      DngTabs.isActive(t) &&
      t.presented !== false &&
      t.browser === browser &&
      DngTabs.tabForBrowser(browser) === t &&
      !!bc &&
      bc === bc.top &&
      bc.currentWindowGlobal === wg &&
      (bc.sandboxFlags ?? 0) === 0 &&
      DngTabs.documentId(t) === documentId &&
      !!principal &&
      !!principal.isContentPrincipal &&
      !principal.isNullPrincipal &&
      !principal.isSystemPrincipal &&
      typeof principal.schemeIs === "function" &&
      principal.schemeIs("https") &&
      principal.originNoSuffix === origin &&
      (principal.originAttributes?.privateBrowsingId ?? 0) === 0 &&
      rawUri.startsWith(origin + "/")
    );
  },

  async fill(t, msg) {
    let username = typeof msg?.username === "string" ? msg.username : "";
    let password = typeof msg?.password === "string" ? msg.password : "";
    if (msg && typeof msg === "object") {
      delete msg.username;
      delete msg.password;
    }
    try {
      if (!this.enabled || DngIpc.protocol !== 3) throw new Error("invalid-argument");
      const documentId = typeof msg?.documentId === "string" ? msg.documentId : "";
      const origin = typeof msg?.origin === "string" ? msg.origin : "";
      if (
        !documentId ||
        !this.validOrigin(origin) ||
        !username ||
        username.length > 1024 ||
        !password ||
        password.length > 4096
      ) {
        throw new Error("invalid-argument");
      }
      const browser = t?.browser;
      const wg = browser?.browsingContext?.currentWindowGlobal;
      if (!this.validTarget(t, browser, wg, documentId, origin)) {
        throw new Error("stale-document");
      }
      let actor = null;
      try {
        actor = wg.getActor("DaliNiraLogin");
      } catch (_) {
        actor = null;
      }
      if (!actor || typeof actor.sendQuery !== "function") {
        throw new Error("login-form-not-found");
      }
      const payload = { documentId, origin, username, password };
      username = "";
      password = "";
      let reply = null;
      try {
        reply = await actor.sendQuery("Login:Fill", payload);
      } finally {
        payload.username = "";
        payload.password = "";
        delete payload.username;
        delete payload.password;
      }
      if (!this.validTarget(t, browser, wg, documentId, origin)) {
        throw new Error("stale-document");
      }
      if (!reply || reply.ok !== true) {
        throw new Error("login-form-not-found");
      }
      return { documentId, filled: true };
    } finally {
      username = "";
      password = "";
    }
  },
};
