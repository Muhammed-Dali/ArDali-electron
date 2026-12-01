import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";

const prefs = new Map();
const permissions = new Map();
const observers = new Map();
const prefObservers = new Map();
const ACCEPT = 0, REJECT_FOREIGN = 1, REJECT = 2, REJECT_TRACKER = 4, PARTITION_FOREIGN = 5;
const ALLOW = 1, DENY = 2, ANONYMOUS = 1 << 14;
const cookiePref = "network.cookie.cookieBehavior";
const Ci = {
  nsIRequest: { LOAD_ANONYMOUS: ANONYMOUS },
  nsIContentPolicy: { TYPE_DOCUMENT: 6 },
  nsICookieService: {
    BEHAVIOR_ACCEPT: ACCEPT,
    BEHAVIOR_REJECT_FOREIGN: REJECT_FOREIGN,
    BEHAVIOR_REJECT: REJECT,
    BEHAVIOR_REJECT_TRACKER: REJECT_TRACKER,
    BEHAVIOR_PARTITION_FOREIGN: PARTITION_FOREIGN,
  },
};
const Services = {
  obs: { addObserver: (observer, topic) => observers.set(topic, observer) },
  prefs: {
    getIntPref: (name, fallback) => prefs.get(name) ?? fallback,
    // privacy.js reads dalinira.tor.mode (Tor profile keeps uniform RFP); unset = normal profile.
    getBoolPref: (name, fallback) => prefs.get(name) ?? fallback,
    setBoolPref() {},
    setStringPref() {},
    addObserver: (name, observer) => prefObservers.set(name, observer),
  },
  perms: {
    ALLOW_ACTION: ALLOW, DENY_ACTION: DENY, EXPIRE_SESSION: 2,
    addFromPrincipal({ origin }, type, action) { permissions.set(type + "|" + origin, action); },
    removeFromPrincipal({ origin }, type) { permissions.delete(type + "|" + origin); },
  },
  scriptSecurityManager: {
    createContentPrincipalFromOrigin: origin => ({ origin }),
    createContentPrincipal: (uri, attrs) => ({
      origin: uri.origin + (attrs.privateBrowsingId ? "^privateBrowsingId=1" : ""),
    }),
  },
};
const source = readFileSync(new URL("../../resources/gecko-host/chrome/content/privacy.js", import.meta.url), "utf8");
const privacy = vm.runInNewContext(source + "\nDngPrivacy", { Services, Ci, Cr: { NS_BINDING_ABORTED: 1 } });
privacy.negotiate(["privacy-controls-v1", "privacy-site-overrides-v1"]);

function setBrowserPolicy(mode) {
  for (const name of [cookiePref, cookiePref + ".pbmode"]) {
    prefs.set(name, mode);
    prefObservers.get(cookiePref)?.observe();
  }
}
function open(host, thirdParty, privateBrowsing = false) {
  const channel = {
    URI: { host: host.split(":")[0], origin: "https://" + host, schemeIs: scheme => scheme === "https" },
    loadInfo: {
      externalContentPolicyType: 3,
      isInThirdPartyContext: thirdParty,
      originAttributes: { privateBrowsingId: Number(privateBrowsing) },
    },
    loadFlags: 0,
    QueryInterface() { return this; },
    cancel() { assert.fail("fixture channel was cancelled"); },
  };
  observers.get("http-on-opening-request").observe(channel);
  return channel.loadFlags;
}

setBrowserPolicy(ACCEPT);
privacy.set({ fingerprinting: false, exemptSites: [], strictSites: [],
  cookieBlockSites: ["example.com"], cookieAllowSites: ["allow.example.net"],
  cookieDefaultSites: ["default.example.com"], scriptBlockSites: [], scriptAllowSites: [] });
assert.equal(permissions.get("cookie|https://default.example.com"), ALLOW);
assert.equal(open("default.example.com:8443", true), 0);
assert.equal(open("example.com", false), ANONYMOUS);

setBrowserPolicy(REJECT_FOREIGN);
assert.equal(open("default.example.com:8443", true), ANONYMOUS);
assert.equal(open("default.example.com:8443", false), 0);
assert.equal(permissions.get("cookie|https://default.example.com:8443"), ALLOW);

setBrowserPolicy(REJECT);
assert.equal(permissions.get("cookie|https://default.example.com"), DENY);
assert.equal(permissions.has("cookie|https://default.example.com:8443"), false);
assert.equal(open("default.example.com:8443", false), ANONYMOUS);
assert.equal(open("default.example.com:8443", false, true), ANONYMOUS);
assert.equal(permissions.get("cookie|https://default.example.com:8443^privateBrowsingId=1"), DENY);
assert.equal(open("allow.example.net", true), 0);

setBrowserPolicy(ACCEPT);
assert.equal(permissions.get("cookie|https://default.example.com"), ALLOW);
assert.equal(open("default.example.com:8443", true), 0);

// Total Cookie Protection (BEHAVIOR_PARTITION_FOREIGN = 5) lets Gecko partition
// third-party cookies natively without stripping default overrides via LOAD_ANONYMOUS.
setBrowserPolicy(PARTITION_FOREIGN);
assert.equal(open("default.example.com:8443", true), 0);

// Granular per-protection-type exceptions: tracking exemption does not grant HTTPS
// exemption, and HTTPS exemption does not disable tracking protection.
privacy.set({
  fingerprinting: true,
  exemptSites: [],
  strictSites: [],
  cookieBlockSites: [],
  cookieAllowSites: [],
  cookieDefaultSites: ["track-only.example", "https-only.example"],
  scriptBlockSites: [],
  scriptAllowSites: [],
  trackingAllowSites: ["track-only.example"],
  httpsExemptSites: ["https-only.example"],
});
assert.equal(permissions.get("trackingprotection|https://track-only.example"), ALLOW);
assert.equal(permissions.has("https-only-load-insecure|https://track-only.example"), false);
assert.equal(permissions.get("https-only-load-insecure|https://https-only.example"), ALLOW);
assert.equal(permissions.get("trackingprotection|https://https-only.example"), DENY);

console.log("PASS site cookie defaults, Total Cookie Protection, and granular site exceptions");
