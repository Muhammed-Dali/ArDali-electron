/* DaliNira's per-site privacy controls on Gecko's own native mechanisms
 * (privacy-controls-v1). DaliNira sends only which sites each control
 * applies to ("set_privacy_policy"); no code, and nothing a page can reach.
 *
 *  - Fingerprinting: Gecko's fingerprinting protection. The global setting
 *    is its default protections; allowlisted sites are exempt; a site with
 *    "block fingerprinting" also gets canvas readback and WebGL identity
 *    protections (what the other engines' per-site script blocks).
 *  - Global Privacy Control: always sent, as the other engines do.
 *  - Cookies per site: "block all" denies the site's cookies (Gecko's cookie
 *    permission); "allow all" puts the site on Gecko's content-blocking
 *    allowlist. Permissions last for this host session; DaliNira re-sends
 *    the whole policy on every start.
 *  - Scripts per site: JavaScript off for the site's top-level documents
 *    (inline and event-handler scripts included), set before the document
 *    loads (network.js asks scriptsBlocked() for every top-level load).
 *  - "clear_site_data": the site's cookies and stored data (Forget on close).
 */
"use strict";
const DngPrivacy = (() => {
  const feature = "privacy-controls-v1";
  const overrideFeature = "privacy-site-overrides-v1";
  const cookieNoticesFeature = "cookie-notices-v1";
  const dataFeature = "privacy-data-v1";
  let siteOverrides = false;
  let cookieNotices = false;
  let privacyData = false;
  let usagePromise = null;
  let clearInFlight = false;
  const MAX_SITES = 4096;
  const MAX_USAGE_SITES = 180;
  const STRICT_TARGETS = "+CanvasImageExtractionPrompt,+CanvasExtractionFromThirdPartiesIsBlocked," +
                         "+WebGLRenderInfo,+WebGLVendorConstant,+WebGLRendererConstant";
  // Curated, site-compatible FPP overrides on top of Gecko 153.7.0 ESR defaults:
  //  - Standard: Canvas randomization, standardized WebGL vendor/renderer/info,
  //    AudioContext & sample rate, SpeechSynthesis, Gamepad, MediaDevices,
  //    LangPack fonts, tiered hardware concurrency, reduced timer precision.
  //  - Strict: adds BaseSystem fonts, WebGL randomization, fixed hardware concurrency, screen/window/CSS media normalization,
  //    MediaCapabilities, WebGPU limits, PdfjsSpoof. +WebGLRenderCapability is
  //    left out on purpose: Firefox's own FPP defaults do not clamp WebGL
  //    capabilities, and the 2048 clamp broke WebGL apps (maps, games); full
  //    RFP (Katı) still clamps them. +CSSResolution is left
  //    out on purpose: without WindowDevicePixelRatio it makes
  //    matchMedia("(min-resolution: 2dppx)") true while devicePixelRatio
  //    stays 1, a contradiction that is itself a fingerprint. +CSSDeviceSize is
  //    left out too: without ScreenRect, CSS (device-width) would report the
  //    viewport while JS screen.width stays real, the same kind of contradiction.
  //    (Dark mode, local timezone and UI locale stay intact unless the user opts into full RFP.)
  const FPP_STANDARD_OVERRIDES =
    "+CanvasRandomization,+EfficientCanvasRandomization,+WebGLRenderInfo,+WebGLVendorConstant," +
    "+WebGLRendererConstant,+AudioContext,+AudioSampleRate,+SpeechSynthesis,+Gamepad,+MediaDevices," +
    "+ScreenAvailToResolution,+NavigatorHWConcurrencyTiered,+MaxTouchPointsCollapse," +
    "+FontVisibilityLangPack,+ReduceTimerPrecision,+JSMathFdlibm";
  // The efficient path only adds noise during image encoding. Disable it
  // for raw 2D and WebGL readback. Gecko applies overrides left to right.
  const FPP_STRICT_OVERRIDES = FPP_STANDARD_OVERRIDES +
    ",-EfficientCanvasRandomization,+FontVisibilityBaseSystem,+WebGLRandomization,+NavigatorHWConcurrency," +
    "+ScreenPixelDepth,+WindowOuterSize,+WindowScreenXY,+WindowInnerScreenXY," +
    "+CSSColorInfo,+FrameRate,+MediaCapabilities," +
    "+WebGPULimits,+WebGPUIsFallbackAdapter,+PdfjsSpoof";
  let enabled = false;
  let scriptBlocked = new Set(), scriptAllowed = new Set();
  const granted = new Map();  // "type|origin" -> what this module added
  let cookieBlocks = new Set(), cookieAllows = new Set(), cookieDefaults = new Set();
  let trackingAllows = new Set(), httpsExempts = new Set();
  const originPermissions = new Map();
  let observing = false;

  // A complete site policy replaces its parent; nearest label-boundary match
  // wins, including explicit false/default values. No substring matching.
  function nearest(host, groups) {
    for (let h = host.toLowerCase(); h; h = h.includes(".") ? h.slice(h.indexOf(".") + 1) : "")
      for (const [entries, value] of groups) if (entries.has(h)) return value;
    return null;
  }
  // In Gecko, StorageAccess::ShouldAllowAccessFor grants storage access if
  // permission != DENY (2) and != UNKNOWN (0). In PermissionManager,
  // UNKNOWN (0) does not shadow parent-domain DENY (it traverses up to the parent).
  // Therefore, child default exemptions require ALLOW_ACTION (1) to shadow
  // parent-domain restrictions. Apply the browser policy on the channel
  // where an explicit default shadows a parent's permission.
  function cookieBehavior(privateBrowsing = false) {
    const name = "network.cookie.cookieBehavior" + (privateBrowsing ? ".pbmode" : "");
    return Services.prefs.getIntPref(name, Ci.nsICookieService.BEHAVIOR_REJECT_FOREIGN);
  }
  function blocksAllCookies(policy, behavior) {
    return policy === "block" || (policy === "default" && behavior === Ci.nsICookieService.BEHAVIOR_REJECT);
  }
  // Cookie permissions are origin scoped, including port and origin
  // attributes. A host policy must also cover non-default ports and child
  // hosts, before Gecko reads cookies or creates the document.
  function opening(subject) {
    let channel;
    try {
      channel = subject.QueryInterface(Ci.nsIHttpChannel);
      const uri = channel.URI;
      if (!enabled || !(uri.schemeIs("http") || uri.schemeIs("https"))) return;
      const policy = nearest(uri.host, [[cookieBlocks, "block"], [cookieAllows, "allow"], [cookieDefaults, "default"]]);
      if (policy === null) return;
      const principal = Services.scriptSecurityManager.createContentPrincipal(uri, channel.loadInfo.originAttributes);
      const info = channel.loadInfo;
      const behavior = cookieBehavior(!!info.originAttributes.privateBrowsingId);
      const denyAll = blocksAllCookies(policy, behavior);
      const thirdParty = info.externalContentPolicyType !== Ci.nsIContentPolicy.TYPE_DOCUMENT &&
        (info.isThirdPartyContextToTopWindow || info.isInThirdPartyContext);
      const blocksForeign = behavior === Ci.nsICookieService.BEHAVIOR_REJECT_FOREIGN ||
        behavior === Ci.nsICookieService.BEHAVIOR_REJECT;
      if (denyAll || (policy === "default" && thirdParty && blocksForeign)) {
        channel.loadFlags |= Ci.nsIRequest.LOAD_ANONYMOUS;
      }
      const trackingAllow = nearest(uri.host, [[trackingAllows, true]]) === true;
      const wanted = [];
      if (siteOverrides || policy !== "allow")
        wanted.push(["cookie", denyAll ? Services.perms.DENY_ACTION : Services.perms.ALLOW_ACTION]);
      if (siteOverrides || policy === "allow")
        wanted.push(["trackingprotection",
          (policy === "allow" || (trackingAllow && policy !== "block"))
            ? Services.perms.ALLOW_ACTION : Services.perms.DENY_ACTION]);
      const missing = wanted.filter(([type]) => !originPermissions.has(type + "|" + principal.origin));
      if (originPermissions.size + missing.length > MAX_SITES) { channel.cancel(Cr.NS_BINDING_ABORTED); return; }
      for (const [type, action] of missing) {
        Services.perms.addFromPrincipal(principal, type, action, Services.perms.EXPIRE_SESSION);
        originPermissions.set(type + "|" + principal.origin, { principal, type });
      }
    } catch (e) {
      // A requested cookie restriction must not silently fail open.
      try { channel?.cancel(Cr.NS_BINDING_ABORTED); } catch (ignored) {}
    }
  }

  function sites(value) {
    if (!Array.isArray(value) || value.length > MAX_SITES) throw new Error("invalid-argument");
    const out = new Set();
    for (const site of value) {
      if (typeof site !== "string" || !/^[a-z0-9.-]{1,253}$/.test(site) || site.startsWith(".") || site.includes(".."))
        throw new Error("invalid-argument");
      out.add(site);
    }
    return out;
  }
  // Gecko's fingerprinting overrides name a site by its registrable domain.
  function baseDomain(host) {
    try { return Services.eTLD.getBaseDomainFromHost(host); } catch (e) { return host; }
  }
  function principals(site) {
    const out = [];
    for (const scheme of ["https", "http"]) {
      try { out.push(Services.scriptSecurityManager.createContentPrincipalFromOrigin(scheme + "://" + site)); } catch (e) {}
    }
    return out;
  }
  function setPermissions(wanted) {
    // wanted: Map "type|site" -> action. Removes what this module set before
    // and is no longer wanted; never touches permissions it did not set.
    for (const [key, action] of granted) {
      const [type, site] = key.split("|");
      for (const principal of principals(site)) Services.perms.removeFromPrincipal(principal, type);
      granted.delete(key);
    }
    for (const [key, action] of wanted) {
      const [type, site] = key.split("|");
      for (const principal of principals(site))
        Services.perms.addFromPrincipal(principal, type, action, Services.perms.EXPIRE_SESSION);
      granted.set(key, action);
    }
  }
  function applyCookiePermissions() {
    for (const { principal, type } of originPermissions.values()) Services.perms.removeFromPrincipal(principal, type);
    originPermissions.clear();
    const wanted = new Map();
    for (const site of cookieBlocks) wanted.set("cookie|" + site, Services.perms.DENY_ACTION);
    for (const site of cookieAllows) if (!cookieBlocks.has(site)) wanted.set("trackingprotection|" + site, Services.perms.ALLOW_ACTION);
    if (siteOverrides) {
      const defaultAction = blocksAllCookies("default", cookieBehavior()) ? Services.perms.DENY_ACTION : Services.perms.ALLOW_ACTION;
      for (const site of cookieAllows) wanted.set("cookie|" + site, Services.perms.ALLOW_ACTION);
      for (const site of cookieDefaults) wanted.set("cookie|" + site, defaultAction);
      for (const site of [...cookieBlocks, ...cookieDefaults])
        wanted.set("trackingprotection|" + site, Services.perms.DENY_ACTION);
    }
    // Granular per-protection-type exceptions: tracking protection and HTTPS-Only
    // exemptions apply independently without disabling unrelated protections.
    for (const site of trackingAllows) {
      if (!cookieBlocks.has(site)) wanted.set("trackingprotection|" + site, Services.perms.ALLOW_ACTION);
    }
    for (const site of httpsExempts) {
      wanted.set("https-only-load-insecure|" + site, Services.perms.ALLOW_ACTION);
    }
    setPermissions(wanted);
    return wanted.size;
  }
  function set(msg) {
    if (!enabled || typeof msg.fingerprinting !== "boolean") throw new Error("invalid-argument");
    if (cookieNotices && typeof msg.hideCookieNotices !== "boolean") throw new Error("invalid-argument");
    const exempt = sites(msg.exemptSites), strict = sites(msg.strictSites), cookieBlock = sites(msg.cookieBlockSites),
          cookieAllow = sites(msg.cookieAllowSites), scripts = sites(msg.scriptBlockSites);
    const scriptAllow = sites(siteOverrides ? msg.scriptAllowSites : []),
          cookieDefault = sites(siteOverrides ? msg.cookieDefaultSites : []),
          trackingAllow = sites(siteOverrides && Array.isArray(msg.trackingAllowSites) ? msg.trackingAllowSites : []),
          httpsExempt = sites(siteOverrides && Array.isArray(msg.httpsExemptSites) ? msg.httpsExemptSites : []),
          cookieNoticeExempt = sites(
            cookieNotices && siteOverrides && Array.isArray(msg.cookieNoticeExemptSites)
              ? msg.cookieNoticeExemptSites : [...exempt]);
    for (const site of scriptAllow) if (scripts.has(site)) throw new Error("invalid-argument");
    for (const site of cookieDefault) if (cookieBlock.has(site) || cookieAllow.has(site)) throw new Error("invalid-argument");
    if (siteOverrides)
      for (const site of cookieAllow) if (cookieBlock.has(site)) throw new Error("invalid-argument");
    cookieBlocks = cookieBlock;
    cookieAllows = cookieAllow;
    cookieDefaults = cookieDefault;
    trackingAllows = trackingAllow;
    httpsExempts = httpsExempt;
    // Fingerprinting protection: on when the global setting or any site asks.
    let fpProfile = "standard";
    if (siteOverrides && "fpProfile" in msg) {
      if (msg.fpProfile !== "standard" && msg.fpProfile !== "strict") throw new Error("invalid-argument");
      fpProfile = msg.fpProfile;
    }
    const overrides = [];
    const exemptDomains = [];
    for (const site of strict) if (!exempt.has(site)) overrides.push({ firstPartyDomain: baseDomain(site), overrides: STRICT_TARGETS });
    for (const site of exempt) {
      const domain = baseDomain(site);
      overrides.push({ firstPartyDomain: domain, overrides: "-AllTargets" });
      if (domain && !exemptDomains.includes(domain)) exemptDomains.push(domain);
    }
    const globalOverrides = msg.fingerprinting
      ? (fpProfile === "strict" ? FPP_STRICT_OVERRIDES : FPP_STANDARD_OVERRIDES)
      : "-AllTargets";
    // In Tor profile mode, preserve uniform Gecko RFP and never overwrite it
    // with per-session randomized FPP overrides or per-site exemptions.
    if (!Services.prefs.getBoolPref("dalinira.tor.mode", false)) {
      Services.prefs.setBoolPref("privacy.fingerprintingProtection", msg.fingerprinting || overrides.length > 0);
      Services.prefs.setStringPref("privacy.fingerprintingProtection.overrides", globalOverrides);
      Services.prefs.setStringPref("privacy.fingerprintingProtection.granularOverrides", JSON.stringify(overrides));
      Services.prefs.setStringPref("privacy.resistFingerprinting.exemptedDomains", exemptDomains.join(","));
    }
    // Cookies & per-protection-type permissions.
    const cookieRules = applyCookiePermissions();
    scriptBlocked = scripts;
    scriptAllowed = scriptAllow;
    if (cookieNotices) {
      const protectedSites = [...new Set([...cookieBlock, ...cookieAllow, ...cookieDefault, ...scripts, ...scriptAllow])]
        .filter(site => !cookieNoticeExempt.has(site));
      Services.ppmm.sharedData.set("DaliNira:CookieNotices", {
        enabled: msg.hideCookieNotices, exempt: [...cookieNoticeExempt], protected: protectedSites,
      });
      Services.ppmm.sharedData.flush();
    }
    return { fingerprinting: msg.fingerprinting, fpProfile, overrides: overrides.length, cookieRules, scriptSites: scripts.size };
  }
  // A site's own entry or a parent domain's (as the other engines match).
  function scriptsBlocked(host) {
    if (typeof host !== "string") return false;
    return nearest(host, [[scriptBlocked, true], [scriptAllowed, false]]) === true;
  }
  function clearFlagsForScope(cookies, siteData, cache) {
    const C = Ci.nsIClearDataService;
    let flags = 0;
    if (cookies) flags |= C.CLEAR_COOKIES;
    if (siteData) {
      flags |= (C.CLEAR_DOM_STORAGES || 0) | (C.CLEAR_HSTS || 0) | (C.CLEAR_EME || 0) |
               (C.CLEAR_AUTH_TOKENS || 0) | (C.CLEAR_AUTH_CACHE || 0) |
               (C.CLEAR_FINGERPRINTING_PROTECTION_STATE || 0) | (C.CLEAR_STORAGE_PERMISSIONS || 0) |
               (C.CLEAR_MESSAGING_LAYER_SECURITY_STATE || 0) | (C.CLEAR_TLS_TOKEN_CACHE || 0);
    }
    if (cache) {
      flags |= (C.CLEAR_NETWORK_CACHE || 0) | (C.CLEAR_IMAGE_CACHE || 0) |
               (C.CLEAR_JS_CACHE || 0) | (C.CLEAR_CSS_CACHE || 0) |
               (C.CLEAR_PREFLIGHT_CACHE || 0);
    }
    return flags >>> 0;
  }
  function clearSiteData(msg) {
    if (!enabled || typeof msg.site !== "string" || !/^[a-z0-9.-]{1,253}$/.test(msg.site) ||
        msg.site.startsWith(".") || msg.site.includes(".."))
      throw new Error("invalid-argument");
    const hasScopedFields = ("cookies" in msg) || ("siteData" in msg) || ("cache" in msg);
    let cookies = true, siteData = true, cache = true;
    if (hasScopedFields) {
      if (!privacyData || typeof msg.cookies !== "boolean" || typeof msg.siteData !== "boolean" ||
          typeof msg.cache !== "boolean" || (!msg.cookies && !msg.siteData && !msg.cache))
        throw new Error("invalid-argument");
      cookies = msg.cookies;
      siteData = msg.siteData;
      cache = msg.cache;
    }
    const flags = hasScopedFields
      ? clearFlagsForScope(cookies, siteData, cache)
      : (Ci.nsIClearDataService.CLEAR_COOKIES_AND_SITE_DATA | Ci.nsIClearDataService.CLEAR_ALL_CACHES);
    const domain = baseDomain(msg.site);
    return new Promise(resolve => {
      Services.clearData.deleteDataFromSite(domain, {}, true, flags, {
        onDataDeleted: failedFlags => resolve({
          cleared: failedFlags === 0,
          failedFlags,
          requestedFlags: flags,
          site: domain,
        }),
      });
    });
  }
  function clearBrowsingData(msg) {
    if (!privacyData || typeof msg.cookies !== "boolean" || typeof msg.siteData !== "boolean" ||
        typeof msg.cache !== "boolean" || (!msg.cookies && !msg.siteData && !msg.cache) ||
        !["hour", "day", "week", "all"].includes(msg.timeRange))
      throw new Error("invalid-argument");
    if (clearInFlight) throw new Error("clear-in-progress");
    const flags = clearFlagsForScope(msg.cookies, msg.siteData, msg.cache);
    if (!flags) throw new Error("invalid-argument");
    clearInFlight = true;
    const rangeMsMap = { hour: 3600 * 1000, day: 24 * 3600 * 1000, week: 7 * 24 * 3600 * 1000 };
    return new Promise((resolve, reject) => {
      const done = failedFlags => {
        clearInFlight = false;
        resolve({
          cleared: failedFlags === 0,
          failedFlags,
          requestedFlags: flags,
          timeRange: msg.timeRange,
          // Gecko's NetworkCacheCleaner does not implement deleteByRange and clears all cache on time-range requests.
          cacheClearedAll: msg.cache && msg.timeRange !== "all",
        });
      };
      try {
        if (msg.timeRange === "all") {
          Services.clearData.deleteData(flags, { onDataDeleted: done });
        } else {
          const nowUs = Date.now() * 1000;
          const fromUs = Math.max(0, nowUs - rangeMsMap[msg.timeRange] * 1000);
          Services.clearData.deleteDataInTimeRange(fromUs, nowUs, true, flags, { onDataDeleted: done });
        }
      } catch (e) {
        clearInFlight = false;
        reject(e);
      }
    });
  }
  function firstPartySiteFromOriginAttributes(oa, fallbackHost) {
    let pkBase = "";
    try {
      if (oa?.partitionKey && typeof ChromeUtils !== "undefined" &&
          typeof ChromeUtils.getBaseDomainFromPartitionKey === "function") {
        pkBase = ChromeUtils.getBaseDomainFromPartitionKey(oa.partitionKey) || "";
      }
    } catch (e) {}
    return pkBase || baseDomain(fallbackHost);
  }
  function queryCacheDiskConsumption() {
    if (!Services.cache2 || typeof Services.cache2.asyncGetDiskConsumption !== "function") {
      return Promise.resolve({ cacheBytes: -1, cacheAvailable: false });
    }
    return new Promise(resolve => {
      let settled = false;
      const finish = res => {
        if (settled) return;
        settled = true;
        observerRef = null;
        resolve(res);
      };
      // Root the observer until resolved (nsICacheStorageService keeps a weak ref).
      let observerRef = {
        onNetworkCacheDiskConsumption(consumption) {
          const bytes = Number.isFinite(consumption) && consumption >= 0 ? Math.trunc(consumption) : -1;
          finish({ cacheBytes: bytes, cacheAvailable: bytes >= 0 });
        },
        QueryInterface: typeof ChromeUtils !== "undefined" && ChromeUtils.generateQI
          ? ChromeUtils.generateQI(["nsICacheStorageConsumptionObserver", "nsISupportsWeakReference"])
          : () => observerRef,
      };
      try {
        Services.cache2.asyncGetDiskConsumption(observerRef);
        if (typeof setTimeout === "function") setTimeout(() => finish({ cacheBytes: -1, cacheAvailable: false }), 5000);
      } catch (e) {
        finish({ cacheBytes: -1, cacheAvailable: false });
      }
    });
  }
  function queryQuotaUsage(sitesMap) {
    if (!Services.qms || typeof Services.qms.getUsage !== "function") {
      return Promise.resolve(false);
    }
    return new Promise(resolve => {
      let settled = false;
      const finish = ok => {
        if (settled) return;
        settled = true;
        resolve(ok);
      };
      try {
        const req = Services.qms.getUsage(request => {
          if (request.resultCode !== Cr.NS_OK) { finish(false); return; }
          try {
            for (const item of request.result) {
              if (!item.persisted && item.usage <= 0) continue;
              let principal;
              try {
                principal = Services.scriptSecurityManager.createContentPrincipalFromOrigin(item.origin);
              } catch (e) { continue; }
              if (!principal || !(principal.schemeIs("http") || principal.schemeIs("https"))) continue;
              if (principal.originAttributes?.privateBrowsingId) continue;
              const site = firstPartySiteFromOriginAttributes(principal.originAttributes, principal.baseDomain || principal.host);
              if (!site || !/^[a-z0-9.-]{1,253}$/.test(site)) continue;
              let entry = sitesMap.get(site);
              if (!entry) {
                entry = { site, bytes: 0, cookies: 0, persisted: false, lastAccessedMs: 0, originsCount: 0 };
                sitesMap.set(site, entry);
              }
              if (item.usage > 0) entry.bytes += Math.trunc(item.usage);
              if (item.persisted) entry.persisted = true;
              const accMs = Math.trunc((item.lastAccessed || 0) / 1000);
              if (accMs > entry.lastAccessedMs) entry.lastAccessedMs = accMs;
              entry.originsCount += 1;
            }
            finish(true);
          } catch (e) {
            finish(false);
          }
        });
        if (typeof setTimeout === "function") {
          setTimeout(() => { try { req?.cancel?.(); } catch (e) {} finish(false); }, 12000);
        }
      } catch (e) {
        finish(false);
      }
    });
  }
  async function getSiteDataUsage() {
    if (!privacyData) throw new Error("privacy-data-feature-required");
    if (usagePromise) return usagePromise;
    usagePromise = (async () => {
      const sitesMap = new Map();
      let totalCookies = 0;
      let cookiesAvailable = false;
      if (Services.cookies && Services.cookies.cookies) {
        cookiesAvailable = true;
        try {
          for (const cookie of Services.cookies.cookies) {
            if (cookie.originAttributes?.privateBrowsingId) continue;
            const rawHost = (cookie.rawHost || cookie.host || "").replace(/^\./, "").toLowerCase();
            if (!rawHost) continue;
            const site = firstPartySiteFromOriginAttributes(cookie.originAttributes, rawHost);
            if (!site || !/^[a-z0-9.-]{1,253}$/.test(site)) continue;
            let entry = sitesMap.get(site);
            if (!entry) {
              entry = { site, bytes: 0, cookies: 0, persisted: false, lastAccessedMs: 0, originsCount: 0 };
              sitesMap.set(site, entry);
            }
            entry.cookies += 1;
            totalCookies += 1;
            const accMs = Math.trunc((cookie.lastAccessed || 0) / 1000);
            if (accMs > entry.lastAccessedMs) entry.lastAccessedMs = accMs;
          }
        } catch (e) {
          cookiesAvailable = false;
        }
      }
      const [quotaAvailable, cacheInfo] = await Promise.all([
        queryQuotaUsage(sitesMap),
        queryCacheDiskConsumption(),
      ]);
      const allSites = [...sitesMap.values()];
      let totalSiteBytes = 0;
      for (const s of allSites) totalSiteBytes += s.bytes;
      allSites.sort((a, b) => (b.bytes - a.bytes) || (b.cookies - a.cookies) || a.site.localeCompare(b.site));
      const truncated = allSites.length > MAX_USAGE_SITES;
      return {
        quotaAvailable,
        cookiesAvailable,
        cacheAvailable: cacheInfo.cacheAvailable,
        cacheBytes: cacheInfo.cacheBytes,
        totalSiteBytes,
        totalCookies,
        totalSitesCount: allSites.length,
        truncated,
        sites: allSites.slice(0, MAX_USAGE_SITES),
      };
    })();
    try {
      return await usagePromise;
    } finally {
      usagePromise = null;
    }
  }

  // Genuine Gecko Enhanced Tracking Protection (ETP) blocking event classification.
  // Only counts actual Gecko ETP block flags (never LOADED/ALLOWED flags, page loads,
  // network failures, or WebExtension / uBlock Origin blocks).
  function classifyBlockingFlag(flag) {
    const WPL = Ci.nsIWebProgressListener;
    if (!WPL || typeof flag !== "number" || flag <= 0) return null;
    if (flag === WPL.STATE_BLOCKED_CRYPTOMINING_CONTENT) return "cryptominers";
    if (flag === WPL.STATE_BLOCKED_FINGERPRINTING_CONTENT ||
        flag === WPL.STATE_BLOCKED_SUSPICIOUS_FINGERPRINTING) return "fingerprinters";
    if (flag === WPL.STATE_BLOCKED_SOCIALTRACKING_CONTENT) return "socialTrackers";
    if (flag === WPL.STATE_COOKIES_BLOCKED_TRACKER ||
        flag === WPL.STATE_COOKIES_BLOCKED_SOCIALTRACKER) return "trackingCookies";
    if (flag === WPL.STATE_BLOCKED_TRACKING_CONTENT ||
        flag === WPL.STATE_BLOCKED_EMAILTRACKING_CONTENT ||
        flag === WPL.STATE_PURGED_BOUNCETRACKER) return "trackers";
    return null;
  }
  function blockingCategoriesFromMask(mask) {
    const WPL = Ci.nsIWebProgressListener;
    if (!WPL || typeof mask !== "number" || mask <= 0) return [];
    const cats = [];
    if (mask & (WPL.STATE_BLOCKED_CRYPTOMINING_CONTENT || 0)) cats.push("cryptominers");
    if (mask & ((WPL.STATE_BLOCKED_FINGERPRINTING_CONTENT || 0) | (WPL.STATE_BLOCKED_SUSPICIOUS_FINGERPRINTING || 0)))
      cats.push("fingerprinters");
    if (mask & (WPL.STATE_BLOCKED_SOCIALTRACKING_CONTENT || 0)) cats.push("socialTrackers");
    if (mask & ((WPL.STATE_COOKIES_BLOCKED_TRACKER || 0) | (WPL.STATE_COOKIES_BLOCKED_SOCIALTRACKER || 0)))
      cats.push("trackingCookies");
    if (mask & ((WPL.STATE_BLOCKED_TRACKING_CONTENT || 0) | (WPL.STATE_BLOCKED_EMAILTRACKING_CONTENT || 0) |
                (WPL.STATE_PURGED_BOUNCETRACKER || 0)))
      cats.push("trackers");
    return cats;
  }
  function processContentBlockingLog(logObj, seenMap) {
    const deltas = new Map();
    if (!logObj || typeof logObj !== "object") return deltas;
    const perOriginCat = new Map();
    for (const [origin, actions] of Object.entries(logObj)) {
      if (!Array.isArray(actions)) continue;
      for (const entry of actions) {
        if (!Array.isArray(entry) || entry.length < 2) continue;
        const [typeFlag, blocked, repeatCount] = entry;
        if (blocked === false) continue;
        const category = classifyBlockingFlag(typeFlag);
        if (!category) continue;
        const key = origin + "|" + category;
        const n = Number.isInteger(repeatCount) && repeatCount > 0 ? repeatCount : 1;
        perOriginCat.set(key, (perOriginCat.get(key) || 0) + n);
      }
    }
    for (const [key, total] of perOriginCat.entries()) {
      const prev = seenMap.get(key) || 0;
      if (total > prev) {
        seenMap.set(key, total);
        const category = key.slice(key.lastIndexOf("|") + 1);
        deltas.set(category, (deltas.get(category) || 0) + (total - prev));
      }
    }
    return deltas;
  }
  function handleContentBlockingEvent(tab, webProgress, request, events) {
    if (!privacyData || !tab || !tab.id) return;
    // Never persist or report private-browsing blocking statistics.
    if (tab.display?.private || tab.browser?.browsingContext?.usePrivateBrowsing) return;
    const docId = typeof DngTabs !== "undefined" ? (DngTabs.documentId(tab) || "") : "";
    if (tab._cbDocId !== docId) {
      tab._cbDocId = docId;
      tab._cbLogSeen = new Map();
      tab._cbFlagSeen = new Set();
    }
    let topSite = "";
    try {
      const uri = tab.browser?.currentURI || tab.browser?.browsingContext?.currentURI;
      if (uri && (uri.schemeIs("http") || uri.schemeIs("https")) && uri.host) {
        const candidate = baseDomain(uri.host.toLowerCase());
        if (/^[a-z0-9.-]{1,253}$/.test(candidate) && !candidate.startsWith(".") && !candidate.includes(".."))
          topSite = candidate;
      }
    } catch (e) {}

    let emittedFromLog = false;
    try {
      const rawLog = tab.browser?.getContentBlockingLog?.() ||
        tab.browser?.browsingContext?.currentWindowGlobal?.contentBlockingLog || "";
      if (typeof rawLog === "string" && rawLog.length > 2) {
        const parsed = JSON.parse(rawLog);
        const deltas = processContentBlockingLog(parsed, tab._cbLogSeen);
        if (deltas.size > 0) {
          emittedFromLog = true;
          for (const [category, count] of deltas.entries()) {
            if (typeof DngIpc !== "undefined" && DngIpc.connected) {
              DngIpc.send("tracker-blocked", {
                tabId: tab.id,
                site: topSite,
                category,
                count: Math.min(1000, count),
              });
            }
          }
        } else if (Object.keys(parsed).length > 0) {
          // Log exists and all current entries were already counted: do not double-count via fallback.
          emittedFromLog = true;
        }
      }
    } catch (e) {}

    if (!emittedFromLog) {
      const cats = blockingCategoriesFromMask(events);
      const reqKey = (() => {
        try { return request?.name || request?.URI?.spec || "doc"; } catch (e) { return "doc"; }
      })();
      for (const category of cats) {
        const dedupKey = reqKey + "|" + category;
        if (tab._cbFlagSeen.has(dedupKey)) continue;
        tab._cbFlagSeen.add(dedupKey);
        if (typeof DngIpc !== "undefined" && DngIpc.connected) {
          DngIpc.send("tracker-blocked", {
            tabId: tab.id,
            site: topSite,
            category,
            count: 1,
          });
        }
      }
    }
  }

  return { feature, overrideFeature, cookieNoticesFeature, dataFeature, set, scriptsBlocked,
    clearSiteData, clearBrowsingData, getSiteDataUsage,
    handleContentBlockingEvent, classifyBlockingFlag, processContentBlockingLog,
    get enabled() { return enabled; }, get siteOverrides() { return siteOverrides; },
    get cookieNotices() { return cookieNotices; }, get privacyData() { return privacyData; },
    negotiate(features) {
      enabled = Array.isArray(features) && features.includes(feature);
      siteOverrides = enabled && features.includes(overrideFeature);
      cookieNotices = enabled && features.includes(cookieNoticesFeature);
      privacyData = enabled && features.includes(dataFeature);
      if (enabled && !observing) {
        Services.obs.addObserver({ observe: opening }, "http-on-opening-request");
        Services.prefs.addObserver("network.cookie.cookieBehavior", {
          observe() { if (enabled && siteOverrides && cookieDefaults.size) applyCookiePermissions(); },
        });
        if (cookieNotices) ChromeUtils.registerWindowActor("DaliNiraCookieNotice", {
          safeForUntrustedWebProcess: true, allFrames: true, includeChrome: false,
          messageManagerGroups: ["browsers"], matches: ["http://*/*", "https://*/*"],
          child: { esModuleURI: "chrome://dng/content/DaliNiraCookieNoticeChild.sys.mjs",
            events: { DOMWindowCreated: {}, DOMContentLoaded: {}, pageshow: {} } },
        });
        observing = true;
      }
    } };
})();
