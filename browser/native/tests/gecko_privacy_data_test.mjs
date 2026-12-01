import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";

// Unit tests for privacy-data-v1 in browser/resources/gecko-host/chrome/content/privacy.js:
//  - Genuine Gecko ETP blocking classification & strict deduplication
//  - Private-browsing exclusion from persistent tracker statistics
//  - Real site storage measurement (QuotaManager + Cookies + cache2), excluding extensions/PB
//  - Safe profile-wide & site-scoped data clearing with honest time-range & partial-failure reporting

const WPL = {
  STATE_BLOCKED_TRACKING_CONTENT: 1 << 12,
  STATE_LOADED_LEVEL_1_TRACKING_CONTENT: 1 << 13,
  STATE_BLOCKED_FINGERPRINTING_CONTENT: 1 << 6,
  STATE_BLOCKED_SUSPICIOUS_FINGERPRINTING: 1 << 2,
  STATE_BLOCKED_CRYPTOMINING_CONTENT: 1 << 11,
  STATE_BLOCKED_SOCIALTRACKING_CONTENT: 1 << 16,
  STATE_BLOCKED_EMAILTRACKING_CONTENT: 1 << 22,
  STATE_PURGED_BOUNCETRACKER: 1 << 3,
  STATE_COOKIES_LOADED: 1 << 15,
  STATE_COOKIES_BLOCKED_TRACKER: 1 << 29,
  STATE_COOKIES_BLOCKED_SOCIALTRACKER: 1 << 24,
  STATE_ALLOWED_TRACKING_CONTENT: 1 << 5,
};

const CDS = {
  CLEAR_COOKIES: 1 << 0,
  CLEAR_NETWORK_CACHE: 1 << 1,
  CLEAR_IMAGE_CACHE: 1 << 2,
  CLEAR_JS_CACHE: 1 << 3,
  CLEAR_TLS_TOKEN_CACHE: 1 << 5,
  CLEAR_DOM_QUOTA: 1 << 7,
  CLEAR_DOM_PUSH_NOTIFICATIONS: 1 << 9,
  CLEAR_HISTORY: 1 << 10,
  CLEAR_MESSAGING_LAYER_SECURITY_STATE: 1 << 11,
  CLEAR_AUTH_TOKENS: 1 << 12,
  CLEAR_AUTH_CACHE: 1 << 13,
  CLEAR_HSTS: 1 << 16,
  CLEAR_EME: 1 << 17,
  CLEAR_REPORTS: 1 << 18,
  CLEAR_CSS_CACHE: 1 << 22,
  CLEAR_PREFLIGHT_CACHE: 1 << 23,
  CLEAR_FINGERPRINTING_PROTECTION_STATE: 1 << 28,
  CLEAR_STORAGE_PERMISSIONS: 1 << 30,
  CLEAR_DOM_STORAGES: (1 << 7) | (1 << 9) | (1 << 18),
  CLEAR_ALL_CACHES: (1 << 1) | (1 << 2) | (1 << 3) | (1 << 22) | (1 << 23) | (1 << 16),
  CLEAR_COOKIES_AND_SITE_DATA: (1 << 0) | (1 << 7) | (1 << 9) | (1 << 18) | (1 << 16),
};

const ipcEvents = [];
const clearCalls = [];
let nextClearFailedFlags = 0;
let cacheShouldFail = false;
let cacheBytesFixture = 4 * 1024 * 1024;
let quotaItemsFixture = [
  { origin: "https://news.example.com", usage: 250000, persisted: false, lastAccessed: 1700000000000000 },
  { origin: "https://cdn.example.com", usage: 50000, persisted: true, lastAccessed: 1700000001000000 },
  { origin: "https://tracker.other.org^partitionKey=%28https%2Cexample.com%29", usage: 10000, persisted: false, lastAccessed: 1700000002000000 },
  { origin: "moz-extension://ublock-uuid", usage: 9999999, persisted: true, lastAccessed: 1700000003000000 },
  { origin: "about:preferences", usage: 888888, persisted: true, lastAccessed: 1700000003000000 },
  { origin: "https://private.example.net^privateBrowsingId=1", usage: 777777, persisted: false, lastAccessed: 1700000004000000 },
  { origin: "https://zero.example.org", usage: 0, persisted: false, lastAccessed: 1700000004000000 },
];
let cookiesFixture = [
  { rawHost: "www.example.com", originAttributes: { privateBrowsingId: 0 }, lastAccessed: 1700000000000000 },
  { rawHost: "sub.example.com", originAttributes: { privateBrowsingId: 0 }, lastAccessed: 1700000001000000 },
  { rawHost: "ads.tracker.net", originAttributes: { privateBrowsingId: 0, partitionKey: "(https,example.com)" }, lastAccessed: 1700000002000000 },
  { rawHost: "secret.private.org", originAttributes: { privateBrowsingId: 1 }, lastAccessed: 1700000003000000 },
  { rawHost: "shop.example.org", originAttributes: { privateBrowsingId: 0 }, lastAccessed: 1700000004000000 },
];

const prefWrites = new Map();
const Services = {
  obs: { addObserver() {} },
  prefs: {
    getIntPref: (_, d) => d,
    // privacy.js reads dalinira.tor.mode (Tor profile keeps uniform RFP); unset = normal profile.
    getBoolPref: (k, d) => (prefWrites.has(k) ? prefWrites.get(k) : d),
    setBoolPref(k, v) { prefWrites.set(k, v); },
    setStringPref(k, v) { prefWrites.set(k, v); },
    addObserver() {},
  },
  perms: { ALLOW_ACTION: 1, DENY_ACTION: 2, EXPIRE_SESSION: 2, addFromPrincipal() {}, removeFromPrincipal() {} },
  eTLD: {
    getBaseDomainFromHost(host) {
      const parts = host.toLowerCase().split(".");
      return parts.length >= 2 ? parts.slice(-2).join(".") : host.toLowerCase();
    },
  },
  scriptSecurityManager: {
    createContentPrincipalFromOrigin(origin) {
      const [base, suffix = ""] = origin.split("^");
      const url = new URL(base);
      const attrs = {};
      if (suffix.includes("privateBrowsingId=1")) attrs.privateBrowsingId = 1;
      const pkMatch = suffix.match(/partitionKey=([^&]+)/);
      if (pkMatch) attrs.partitionKey = decodeURIComponent(pkMatch[1]);
      return {
        origin,
        host: url.hostname,
        baseDomain: Services.eTLD.getBaseDomainFromHost(url.hostname),
        originAttributes: attrs,
        schemeIs: s => url.protocol === s + ":",
      };
    },
  },
  cookies: {
    get cookies() { return cookiesFixture; },
  },
  qms: {
    getUsage(cb) {
      queueMicrotask(() => cb({ resultCode: 0, result: quotaItemsFixture }));
      return { cancel() {} };
    },
  },
  cache2: {
    asyncGetDiskConsumption(observer) {
      if (cacheShouldFail) throw new Error("cache-unavailable");
      queueMicrotask(() => observer.onNetworkCacheDiskConsumption(cacheBytesFixture));
    },
  },
  clearData: {
    deleteData(flags, cb) {
      clearCalls.push({ kind: "all", flags });
      queueMicrotask(() => cb.onDataDeleted(nextClearFailedFlags));
    },
    deleteDataInTimeRange(fromUs, toUs, isUser, flags, cb) {
      clearCalls.push({ kind: "range", fromUs, toUs, isUser, flags });
      queueMicrotask(() => cb.onDataDeleted(nextClearFailedFlags));
    },
    deleteDataFromSite(site, oa, isUser, flags, cb) {
      clearCalls.push({ kind: "site", site, isUser, flags });
      queueMicrotask(() => cb.onDataDeleted(nextClearFailedFlags));
    },
  },
};

const ChromeUtils = {
  generateQI: () => () => ({}),
  getBaseDomainFromPartitionKey(pk) {
    const m = /^\(https?,([^)]+)\)$/.exec(pk || "");
    return m ? Services.eTLD.getBaseDomainFromHost(m[1]) : "";
  },
};

const DngIpc = {
  connected: true,
  send(type, payload) { ipcEvents.push({ type, ...payload }); },
};
const DngTabs = {
  documentId(tab) { return tab._docId; },
};

const source = readFileSync(new URL("../../resources/gecko-host/chrome/content/privacy.js", import.meta.url), "utf8");
const privacy = vm.runInNewContext(source + "\nDngPrivacy", {
  Services,
  ChromeUtils,
  DngIpc,
  DngTabs,
  Ci: {
    nsIWebProgressListener: WPL,
    nsIClearDataService: CDS,
    nsIRequest: { LOAD_ANONYMOUS: 1 << 14 },
    nsIContentPolicy: { TYPE_DOCUMENT: 6 },
    nsICookieService: { BEHAVIOR_ACCEPT: 0, BEHAVIOR_REJECT_FOREIGN: 1, BEHAVIOR_REJECT: 2, BEHAVIOR_REJECT_TRACKER: 4, BEHAVIOR_PARTITION_FOREIGN: 5 },
  },
  Cr: { NS_OK: 0, NS_BINDING_ABORTED: 1 },
});

// 1. Feature negotiation gating
privacy.negotiate(["privacy-controls-v1"]);
assert.equal(privacy.privacyData, false);
assert.throws(() => privacy.clearBrowsingData({ cookies: true, siteData: false, cache: false, timeRange: "all" }));

privacy.negotiate(["privacy-controls-v1", "privacy-site-overrides-v1", "privacy-data-v1"]);
assert.equal(privacy.privacyData, true);

// 2. Genuine ETP event classification & strict deduplication
assert.equal(privacy.classifyBlockingFlag(WPL.STATE_BLOCKED_TRACKING_CONTENT), "trackers");
assert.equal(privacy.classifyBlockingFlag(WPL.STATE_COOKIES_BLOCKED_TRACKER), "trackingCookies");
assert.equal(privacy.classifyBlockingFlag(WPL.STATE_BLOCKED_SOCIALTRACKING_CONTENT), "socialTrackers");
assert.equal(privacy.classifyBlockingFlag(WPL.STATE_BLOCKED_CRYPTOMINING_CONTENT), "cryptominers");
assert.equal(privacy.classifyBlockingFlag(WPL.STATE_BLOCKED_FINGERPRINTING_CONTENT), "fingerprinters");
assert.equal(privacy.classifyBlockingFlag(WPL.STATE_BLOCKED_SUSPICIOUS_FINGERPRINTING), "fingerprinters");
// Non-blocking / load / allowed flags must NEVER be classified as blocked trackers
assert.equal(privacy.classifyBlockingFlag(WPL.STATE_LOADED_LEVEL_1_TRACKING_CONTENT), null);
assert.equal(privacy.classifyBlockingFlag(WPL.STATE_COOKIES_LOADED), null);
assert.equal(privacy.classifyBlockingFlag(WPL.STATE_ALLOWED_TRACKING_CONTENT), null);
assert.equal(privacy.classifyBlockingFlag(0), null);

const normalTab = {
  id: "tab-" + "a".repeat(32),
  _docId: "100",
  display: { private: false },
  browser: {
    currentURI: { host: "www.news.example.com", schemeIs: s => s === "https" },
    browsingContext: { usePrivateBrowsing: false },
    _log: JSON.stringify({
      "https://tracker.adnet.test": [
        [WPL.STATE_BLOCKED_TRACKING_CONTENT, true, 2],
        [WPL.STATE_LOADED_LEVEL_1_TRACKING_CONTENT, false, 5],
      ],
      "https://miner.coin.test": [[WPL.STATE_BLOCKED_CRYPTOMINING_CONTENT, true, 1]],
    }),
    getContentBlockingLog() { return this._log; },
  },
};

privacy.handleContentBlockingEvent(normalTab, null, null, WPL.STATE_BLOCKED_TRACKING_CONTENT);
assert.equal(ipcEvents.length, 2);
assert.deepEqual(ipcEvents[0], { type: "tracker-blocked", tabId: normalTab.id, site: "example.com", category: "trackers", count: 2 });
assert.deepEqual(ipcEvents[1], { type: "tracker-blocked", tabId: normalTab.id, site: "example.com", category: "cryptominers", count: 1 });

// Re-firing the SAME log must emit ZERO duplicate events!
privacy.handleContentBlockingEvent(normalTab, null, null, WPL.STATE_BLOCKED_TRACKING_CONTENT);
assert.equal(ipcEvents.length, 2);

// Updating repeatCount from 2 -> 5 emits ONLY the delta (3)!
normalTab.browser._log = JSON.stringify({
  "https://tracker.adnet.test": [[WPL.STATE_BLOCKED_TRACKING_CONTENT, true, 5]],
  "https://miner.coin.test": [[WPL.STATE_BLOCKED_CRYPTOMINING_CONTENT, true, 1]],
});
privacy.handleContentBlockingEvent(normalTab, null, null, WPL.STATE_BLOCKED_TRACKING_CONTENT);
assert.equal(ipcEvents.length, 3);
assert.deepEqual(ipcEvents[2], { type: "tracker-blocked", tabId: normalTab.id, site: "example.com", category: "trackers", count: 3 });

// Private browsing tab must emit ZERO persistent tracker-blocked events!
const privateTab = {
  id: "tab-" + "b".repeat(32),
  _docId: "200",
  display: { private: true },
  browser: {
    currentURI: { host: "secret.example.com", schemeIs: s => s === "https" },
    browsingContext: { usePrivateBrowsing: true },
    getContentBlockingLog() {
      return JSON.stringify({ "https://tracker.adnet.test": [[WPL.STATE_BLOCKED_TRACKING_CONTENT, true, 10]] });
    },
  },
};
privacy.handleContentBlockingEvent(privateTab, null, null, WPL.STATE_BLOCKED_TRACKING_CONTENT);
assert.equal(ipcEvents.length, 3);

// 3. Real site storage measurement (excludes moz-extension, about, privateBrowsingId=1)
const usage = await privacy.getSiteDataUsage();
assert.equal(usage.quotaAvailable, true);
assert.equal(usage.cookiesAvailable, true);
assert.equal(usage.cacheAvailable, true);
assert.equal(usage.cacheBytes, 4 * 1024 * 1024);
assert.equal(usage.totalSiteBytes, 250000 + 50000 + 10000);
assert.equal(usage.totalCookies, 4); // excludes privateBrowsingId=1 cookie
assert.equal(usage.totalSitesCount, 2); // example.com + example.org
assert.equal(usage.sites[0].site, "example.com");
assert.equal(usage.sites[0].bytes, 310000);
assert.equal(usage.sites[0].cookies, 3);
assert.equal(usage.sites[1].site, "example.org");
assert.equal(usage.sites[1].bytes, 0);
assert.equal(usage.sites[1].cookies, 1);

// Cache failure reported honestly as unavailable (-1), never faked as 0
cacheShouldFail = true;
const usageNoCache = await privacy.getSiteDataUsage();
assert.equal(usageNoCache.cacheAvailable, false);
assert.equal(usageNoCache.cacheBytes, -1);
cacheShouldFail = false;

// 4. Safe profile-wide data clearing & strict validation
assert.throws(() => privacy.clearBrowsingData({ cookies: false, siteData: false, cache: false, timeRange: "all" }));
assert.throws(() => privacy.clearBrowsingData({ cookies: true, siteData: false, cache: false, timeRange: "century" }));

const resCookiesHour = await privacy.clearBrowsingData({ cookies: true, siteData: false, cache: false, timeRange: "hour" });
assert.equal(resCookiesHour.cleared, true);
assert.equal(resCookiesHour.cacheClearedAll, false);
assert.equal(clearCalls.at(-1).kind, "range");
assert.equal(clearCalls.at(-1).flags, CDS.CLEAR_COOKIES);
assert.equal((clearCalls.at(-1).flags & CDS.CLEAR_HISTORY), 0);

const resCacheDay = await privacy.clearBrowsingData({ cookies: false, siteData: false, cache: true, timeRange: "day" });
assert.equal(resCacheDay.cleared, true);
assert.equal(resCacheDay.cacheClearedAll, true); // Honest report that Gecko cache clears completely
assert.equal((clearCalls.at(-1).flags & CDS.CLEAR_COOKIES), 0);
assert.equal((clearCalls.at(-1).flags & CDS.CLEAR_DOM_QUOTA), 0);
assert.equal((clearCalls.at(-1).flags & CDS.CLEAR_HSTS), 0);

// Partial failure reporting
nextClearFailedFlags = CDS.CLEAR_DOM_QUOTA;
const resPartial = await privacy.clearBrowsingData({ cookies: true, siteData: true, cache: false, timeRange: "all" });
assert.equal(resPartial.cleared, false);
assert.equal(resPartial.failedFlags, CDS.CLEAR_DOM_QUOTA);
assert.equal(clearCalls.at(-1).kind, "all");
nextClearFailedFlags = 0;

// 5. Site-scoped clearing (isolated to selected site & selected data type)
const resSite = await privacy.clearSiteData({ site: "sub.example.com", cookies: true, siteData: false, cache: false });
assert.equal(resSite.cleared, true);
assert.equal(resSite.site, "example.com");
assert.equal(clearCalls.at(-1).kind, "site");
assert.equal(clearCalls.at(-1).site, "example.com");
assert.equal(clearCalls.at(-1).flags, CDS.CLEAR_COOKIES);
assert.throws(() => privacy.clearSiteData({ site: "../etc/passwd", cookies: true, siteData: false, cache: false }));
assert.throws(() => privacy.clearSiteData({ site: "example.com", cookies: false, siteData: false, cache: false }));

// 6. Tiered anti-fingerprinting overrides (Standard vs Strict) & per-site exemptions
const basePolicyMsg = {
  fingerprinting: true,
  exemptSites: ["trusted.example.com"],
  strictSites: ["untrusted.example.org"],
  cookieBlockSites: [],
  cookieAllowSites: [],
  scriptBlockSites: [],
  scriptAllowSites: [],
  cookieDefaultSites: [],
  trackingAllowSites: [],
  httpsExemptSites: [],
  fpProfile: "standard",
};
const stdRes = privacy.set(basePolicyMsg);
assert.equal(stdRes.fpProfile, "standard");
assert.equal(prefWrites.get("privacy.fingerprintingProtection"), true);
const stdOverrides = prefWrites.get("privacy.fingerprintingProtection.overrides");
assert.ok(stdOverrides.includes("+WebGLVendorConstant"));
assert.ok(stdOverrides.includes("+AudioContext"));
assert.ok(stdOverrides.includes("+FontVisibilityLangPack"));
assert.ok(!stdOverrides.includes("+FontVisibilityBaseSystem"));
assert.equal(prefWrites.get("privacy.resistFingerprinting.exemptedDomains"), "example.com");

const strictRes = privacy.set({ ...basePolicyMsg, fpProfile: "strict" });
assert.equal(strictRes.fpProfile, "strict");
const strictOverrides = prefWrites.get("privacy.fingerprintingProtection.overrides");
assert.ok(strictOverrides.includes("+FontVisibilityBaseSystem"));
assert.ok(strictOverrides.includes("+WebGLRandomization"));
assert.ok(strictOverrides.includes("+NavigatorHWConcurrency"));
assert.ok(!strictOverrides.includes("+JSDateTimeUTC"));
// +CSSResolution without WindowDevicePixelRatio makes matchMedia and devicePixelRatio disagree.
assert.ok(!strictOverrides.includes("CSSResolution"));
// +CSSDeviceSize without ScreenRect makes CSS device-width contradict JS screen.width.
assert.ok(!strictOverrides.includes("CSSDeviceSize"));
// Firefox's own FPP defaults do not clamp WebGL capabilities; the clamp broke WebGL apps.
assert.ok(!strictOverrides.includes("WebGLRenderCapability"));
for (const target of ["WebGLVendorConstant", "WebGLRendererConstant", "WebGLRenderInfo"]) {
  assert.ok(strictOverrides.includes(target), target);
}
assert.ok(!strictOverrides.includes("+CSSPrefersColorScheme"));

// Gecko applies signed targets in order. The last operation decides the effective state.
const lastCanvasOverride = (overrides) => overrides.split(",")
  .findLast((target) => target.slice(1) === "EfficientCanvasRandomization");
assert.equal(lastCanvasOverride(stdOverrides), "+EfficientCanvasRandomization");
assert.equal(lastCanvasOverride(strictOverrides), "-EfficientCanvasRandomization");
assert.ok(strictOverrides.split(",").includes("+CanvasRandomization"));

privacy.set(basePolicyMsg);
assert.equal(prefWrites.get("privacy.fingerprintingProtection.overrides"), stdOverrides);
privacy.set({ ...basePolicyMsg, fingerprinting: false, fpProfile: "strict" });
assert.equal(prefWrites.get("privacy.fingerprintingProtection.overrides"), "-AllTargets");

assert.throws(() => privacy.set({ ...basePolicyMsg, fpProfile: "invalid" }));

console.log("PASS privacy-data-v1: tracker stats dedup/PB-isolation, real storage usage, tiered FPP overrides, and safe scoped/profile clearing");
