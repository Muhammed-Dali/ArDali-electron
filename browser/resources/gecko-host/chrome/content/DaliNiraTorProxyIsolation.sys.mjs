/* DaliNira Tor first-party SOCKS5 circuit isolation (F5).
 *
 * Active ONLY when the Tor-only pref `dalinira.tor.mode` is true. Normal
 * DaliNira profiles never register this filter and keep their existing
 * network/proxy behavior untouched.
 *
 * Security invariants (verified against Gecko ESR 153.7.0 primary source):
 *  - Registers an nsIProtocolProxyChannelFilter at position 0.
 *  - Uses a 256-bit CSPRNG identity secret (Ci.nsIRandomGenerator) held
 *    strictly in RAM; never logged, never written to prefs, user.js, or disk.
 *  - Derives per-first-party-site RFC 1929 SOCKS5 (username, password) and
 *    Gecko connectionIsolationKey via keyed SHA-256 so:
 *      * same top-level site context -> consistent credentials within an identity
 *      * third-party subresources -> inherit the top-level site context
 *      * different top-level sites -> distinct credentials -> Tor IsolateSOCKSAuth
 *      * New Identity (new Gecko process / rotated secret) -> brand-new credentials
 *  - Verified Unix SOCKS5 port handling (nsProtocolProxyService.cpp:2091):
 *    NewProxyInfo_Internal normalizes `aPort <= 0` to `-1`. Therefore `-1` (or
 *    `0`) is accepted ONLY when ALL of the following hold simultaneously:
 *      * `network.proxy.type === 1`, `socks_version === 5`, `socks5_remote_dns === true`,
 *        `allow_bypass === false`, `failover_direct === false`, `socks_port === 0`,
 *        and `network.proxy.socks` begins with `"file:"`
 *      * `aProxy.type === "socks"`
 *      * `aProxy.host === expected.socksHost` (exact Unix socket URI match)
 *      * `(aProxy.flags & TRANSPARENT_PROXY_RESOLVES_HOST) !== 0`
 *      * `aProxy.failoverProxy === null` (no proxy chain / direct failover)
 *    Any TCP proxy, DIRECT proxy, wrong socket path, positive port, missing
 *    remote-DNS flag, or failover proxy is rejected fail-closed.
 *  - Fail-closed on ANY failure or indeterminate isolation context:
 *      * cancels aChannel with NS_ERROR_PROXY_CONNECTION_REFUSED, AND
 *      * returns a guaranteed-unroutable dead Unix SOCKS5 proxy (never `null`
 *        which means DIRECT, never unmodified `aProxy`, and never throws since
 *        nsProtocolProxyService::ApplyFilter skips filters that throw!).
 */

const FAILCLOSED_DEAD_PROXY_HOST = "file:///nonexistent-dalinira-tor-failclosed.sock";
const ALLOWED_SCHEMES = new Set(["http", "https", "ws", "wss"]);
// Matches OriginAttributes.cpp MakeTopLevelInfo: "(scheme,site)", "(scheme,site,port)",
// "(scheme,site,f)", and "(scheme,site,port,f)".
const PARTITION_KEY_RE = /^\((https?),([^,()\s]+)(?:,(\d{1,5}))?(?:,f)?\)$/;
const HOST_RE = /^[a-z0-9._:\[\]-]{1,253}$/;

let installed = false;
let identitySecretHex = null;
let isolatedChannelCount = 0;
let failClosedCount = 0;
const seenContextDigests = new Set();
const MAX_TRACKED_CONTEXT_DIGESTS = 4096;

let cachedPps = null;
let cachedDeadProxy = null;

function isTorMode() {
  try {
    return Services.prefs.getBoolPref("dalinira.tor.mode", false) === true;
  } catch (_) {
    return false;
  }
}

function getPps() {
  if (!cachedPps) {
    cachedPps = Cc["@mozilla.org/network/protocol-proxy-service;1"].getService(
      Ci.nsIProtocolProxyService
    );
  }
  return cachedPps;
}

function getDeadFailClosedProxy() {
  if (!cachedDeadProxy) {
    cachedDeadProxy = getPps().newProxyInfo(
      "socks",
      FAILCLOSED_DEAD_PROXY_HOST,
      0,
      "",
      "dalinira-tor-failclosed",
      Ci.nsIProxyInfo.TRANSPARENT_PROXY_RESOLVES_HOST,
      0,
      null
    );
  }
  return cachedDeadProxy;
}

function generateRamSecretHex() {
  const rng = Cc["@mozilla.org/security/random-generator;1"].getService(Ci.nsIRandomGenerator);
  const bytes = rng.generateRandomBytes(32);
  if (!bytes || bytes.length !== 32) {
    throw new Error("csprng-failed");
  }
  let hex = "";
  for (let i = 0; i < bytes.length; i++) {
    hex += (bytes[i] & 0xff).toString(16).padStart(2, "0");
  }
  return hex;
}

function sha256Hex(text) {
  const hasher = Cc["@mozilla.org/security/hash;1"].createInstance(Ci.nsICryptoHash);
  hasher.init(Ci.nsICryptoHash.SHA256);
  const bytes = new TextEncoder().encode(text);
  hasher.update(bytes, bytes.length);
  const bin = hasher.finish(false);
  let out = "";
  for (let i = 0; i < bin.length; i++) {
    out += bin.charCodeAt(i).toString(16).padStart(2, "0");
  }
  return out;
}

function deriveCredentials(isolationKey) {
  if (!identitySecretHex || typeof isolationKey !== "string" || !isolationKey) {
    throw new Error("missing-isolation-secret-or-key");
  }
  const username = sha256Hex(`${identitySecretHex}|u|${isolationKey}|${identitySecretHex}`).slice(0, 32);
  const password = sha256Hex(`${identitySecretHex}|p|${isolationKey}|${identitySecretHex}`).slice(0, 32);
  const connectionIsolationKey =
    "tor-fp:" + sha256Hex(`${identitySecretHex}|c|${isolationKey}|${identitySecretHex}`).slice(0, 32);
  return { username, password, connectionIsolationKey };
}

function normalizeHostSite(rawHost) {
  if (typeof rawHost !== "string") return null;
  const lowered = rawHost.trim().toLowerCase().replace(/\.+$/, "");
  if (!lowered || !HOST_RE.test(lowered)) return null;
  try {
    const site = Services.eTLD.getSchemelessSiteFromHost(lowered);
    if (typeof site === "string" && site && HOST_RE.test(site.toLowerCase())) {
      return site.toLowerCase();
    }
  } catch (_) {}
  return lowered;
}

function normalizeWebUriToSite(uri) {
  if (!uri) return null;
  let scheme = "";
  let host = "";
  let port = -1;
  try {
    scheme = String(uri.scheme || "").toLowerCase();
    host = String(uri.asciiHost || "");
    port = Number(uri.port);
  } catch (_) {
    return null;
  }
  if (!ALLOWED_SCHEMES.has(scheme)) return null;
  const normScheme = scheme === "ws" ? "http" : scheme === "wss" ? "https" : scheme;
  const site = normalizeHostSite(host);
  if (!site) return null;
  const defaultPort = normScheme === "https" ? 443 : 80;
  const portPart =
    Number.isInteger(port) && port > 0 && port <= 65535 && port !== defaultPort
      ? `:${port}`
      : "";
  return `${normScheme}://${site}${portPart}`;
}

function parsePartitionKeyToSite(partitionKey) {
  if (typeof partitionKey !== "string" || !partitionKey) return null;
  const match = PARTITION_KEY_RE.exec(partitionKey);
  if (!match) return null;
  const scheme = match[1].toLowerCase();
  const site = normalizeHostSite(match[2]);
  if (!site) return null;
  const portNum = match[3] ? Number(match[3]) : -1;
  const defaultPort = scheme === "https" ? 443 : 80;
  const portPart =
    Number.isInteger(portNum) && portNum > 0 && portNum <= 65535 && portNum !== defaultPort
      ? `:${portNum}`
      : "";
  return `${scheme}://${site}${portPart}`;
}

function getExpectedTorProxyConfig() {
  const proxyType = Services.prefs.getIntPref("network.proxy.type", 0);
  const socksVersion = Services.prefs.getIntPref("network.proxy.socks_version", 0);
  const socksHost = Services.prefs.getStringPref("network.proxy.socks", "");
  const socksPort = Services.prefs.getIntPref("network.proxy.socks_port", -1);
  const remoteDns = Services.prefs.getBoolPref("network.proxy.socks5_remote_dns", false);
  const allowBypass = Services.prefs.getBoolPref("network.proxy.allow_bypass", true);
  const failoverDirect = Services.prefs.getBoolPref("network.proxy.failover_direct", true);
  if (
    proxyType !== 1 ||
    socksVersion !== 5 ||
    !socksHost.startsWith("file:") ||
    socksHost === FAILCLOSED_DEAD_PROXY_HOST ||
    socksPort !== 0 ||
    remoteDns !== true ||
    allowBypass !== false ||
    failoverDirect !== false
  ) {
    return null;
  }
  return { socksHost, socksPort };
}

function isValidVerifiedUnixSocksProxy(aProxy, expected) {
  if (!aProxy || !expected) return false;
  // Strictly require SOCKS5 over the exact configured Unix domain socket.
  if (aProxy.type !== "socks") return false;
  if (typeof aProxy.host !== "string" || !aProxy.host.startsWith("file:")) return false;
  if (aProxy.host !== expected.socksHost) return false;
  // Gecko nsProtocolProxyService::NewProxyInfo_Internal (line 2091) normalizes
  // `aPort <= 0` to `-1`. Accept ONLY `-1` or `0` here, strictly gated by the
  // verified Unix `file:` socket checks above (never TCP ports > 0).
  if (expected.socksPort !== 0 || (aProxy.port !== -1 && aProxy.port !== 0)) return false;
  // Require remote DNS flag and forbid any failover proxy / proxy chain.
  if (((aProxy.flags >>> 0) & Ci.nsIProxyInfo.TRANSPARENT_PROXY_RESOLVES_HOST) === 0) return false;
  if (aProxy.failoverProxy !== null) return false;
  return true;
}

function deriveIsolationContext(channel) {
  if (!channel) return null;
  const uri = channel.URI;
  const info = channel.loadInfo;
  if (!uri || !info) return null;

  let scheme = "";
  try {
    scheme = String(uri.scheme || "").toLowerCase();
  } catch (_) {
    return null;
  }
  if (!ALLOWED_SCHEMES.has(scheme)) return null;

  const contentType = info.externalContentPolicyType;
  const isTopLevelDoc = contentType === Ci.nsIContentPolicy.TYPE_DOCUMENT;

  // 1. Top-level document navigation: isolate by destination first-party site.
  if (isTopLevelDoc) {
    const destSite = normalizeWebUriToSite(uri);
    return destSite ? `fp:${destSite}` : null;
  }

  // 2. Non-document browser-internal system requests (e.g., Remote Settings /
  //    CRLite / OCSP): isolated into a dedicated non-web bucket.
  const bc =
    info.browsingContext ||
    info.associatedBrowsingContext ||
    (info.browsingContextID ? BrowsingContext.get(info.browsingContextID) : null);
  const topBc = bc?.top || null;
  const topUri = topBc?.currentWindowGlobal?.documentURI || topBc?.currentURI || null;
  const topWebSite = normalizeWebUriToSite(topUri);

  if (info.loadingPrincipal?.isSystemPrincipal && !topWebSite) {
    return "sys:browser-internal";
  }

  // 3. Authoritative Gecko dFPI partitionKey (handles both normal and ",f"
  //    foreign-ancestor partition keys).
  const oa = info.originAttributes;
  const partitionedSite = parsePartitionKeyToSite(oa?.partitionKey);
  if (partitionedSite) {
    return `fp:${partitionedSite}`;
  }

  // 4. Legacy/explicit firstPartyDomain origin attribute if present.
  if (typeof oa?.firstPartyDomain === "string" && oa.firstPartyDomain) {
    const fpdSite = normalizeHostSite(oa.firstPartyDomain);
    if (fpdSite) {
      return `fp:${scheme === "ws" ? "http" : scheme === "wss" ? "https" : scheme}://${fpdSite}`;
    }
  }

  // 5. Same-site subresources / WebSockets where Gecko leaves partitionKey empty:
  //    use the top-level BrowsingContext document URI.
  if (topWebSite) {
    return `fp:${topWebSite}`;
  }

  // 6. Service Worker / Worker fetches (no BrowsingContext): use content loadingPrincipal.
  const lp = info.loadingPrincipal;
  if (lp?.isContentPrincipal) {
    const lpPart = parsePartitionKeyToSite(lp.originAttributes?.partitionKey);
    if (lpPart) return `fp:${lpPart}`;
    const lpSite = normalizeWebUriToSite(lp.URI);
    if (lpSite) return `fp:${lpSite}`;
  }

  // 7. Indeterminate isolation context -> fail-closed.
  return null;
}

function applyIsolationFilter(aChannel, aProxy, aCallback, { countStats = true } = {}) {
  const failClosed = () => {
    if (countStats) failClosedCount++;
    try {
      aChannel?.cancel(Cr.NS_ERROR_PROXY_CONNECTION_REFUSED);
    } catch (_) {}
    try {
      aCallback.onProxyFilterResult(getDeadFailClosedProxy());
    } catch (_) {}
  };

  try {
    if (!installed || !isTorMode() || !identitySecretHex) {
      failClosed();
      return;
    }
    const expected = getExpectedTorProxyConfig();
    if (!isValidVerifiedUnixSocksProxy(aProxy, expected)) {
      failClosed();
      return;
    }

    const isolationKey = deriveIsolationContext(aChannel);
    if (!isolationKey) {
      failClosed();
      return;
    }

    const { username, password, connectionIsolationKey } = deriveCredentials(isolationKey);
    const flags = (aProxy.flags >>> 0) | Ci.nsIProxyInfo.TRANSPARENT_PROXY_RESOLVES_HOST;
    const isolatedProxy = getPps().newProxyInfoWithAuth(
      "socks",
      aProxy.host,
      aProxy.port,
      username,
      password,
      "",
      connectionIsolationKey,
      flags,
      aProxy.failoverTimeout,
      null
    );

    if (countStats) {
      isolatedChannelCount++;
      if (seenContextDigests.size < MAX_TRACKED_CONTEXT_DIGESTS) {
        seenContextDigests.add(connectionIsolationKey);
      }
    }
    aCallback.onProxyFilterResult(isolatedProxy);
  } catch (_) {
    // NEVER rethrow: nsProtocolProxyService::ApplyFilter treats a thrown
    // exception as filter failure and silently skips to unmodified aProxy!
    failClosed();
  }
}

const channelFilter = {
  QueryInterface: ChromeUtils.generateQI(["nsIProtocolProxyChannelFilter"]),
  applyFilter(aChannel, aProxy, aCallback) {
    applyIsolationFilter(aChannel, aProxy, aCallback, { countStats: true });
  },
};

function runSelfTest() {
  const pps = getPps();
  const expected = getExpectedTorProxyConfig();
  const TPRH = Ci.nsIProxyInfo.TRANSPARENT_PROXY_RESOLVES_HOST;

  const validUnixProxy = expected
    ? pps.newProxyInfo("socks", expected.socksHost, 0, "", "", TPRH, 0, null)
    : null;
  const wrongSocketProxy = pps.newProxyInfo("socks", "file:///tmp/wrong-tor-socks.sock", 0, "", "", TPRH, 0, null);
  const tcpSocksProxy = pps.newProxyInfo("socks", "127.0.0.1", 9050, "", "", TPRH, 0, null);
  const httpProxy = pps.newProxyInfo("http", "127.0.0.1", 8080, "", "", 0, 0, null);
  const directProxy = pps.newProxyInfo("direct", "", -1, "", "", 0, 0, null);
  const noRemoteDnsProxy = expected
    ? pps.newProxyInfo("socks", expected.socksHost, 0, "", "", 0, 0, null)
    : null;
  const chainedFailoverProxy = expected
    ? pps.newProxyInfo("socks", expected.socksHost, 0, "", "", TPRH, 0, directProxy)
    : null;
  // Synthetic proxy with exact Unix socket host but illegal positive port:
  const invalidPortUnixProxy = expected
    ? {
        type: "socks",
        host: expected.socksHost,
        port: 9050,
        flags: TPRH,
        failoverTimeout: 0,
        failoverProxy: null,
      }
    : null;

  const uriSiteA = Services.io.newURI("http://site-a.localhost/");
  const uriSiteB = Services.io.newURI("http://site-b.localhost/");
  const uriThirdParty = Services.io.newURI("http://thirdparty-c.localhost/c.js");

  const invoke = (fakeChannel, proxy) => {
    let cancelReason = null;
    let returnedProxy = undefined;
    const wrapped = {
      ...fakeChannel,
      cancel(reason) {
        cancelReason = reason;
      },
    };
    applyIsolationFilter(wrapped, proxy, { onProxyFilterResult(pi) { returnedProxy = pi; } }, { countStats: false });
    return { cancelReason, returnedProxy };
  };

  // --- Positive cases (NEVER expose raw username/password in returned report!) ---
  const resA = invoke(
    { URI: uriSiteA, loadInfo: { externalContentPolicyType: Ci.nsIContentPolicy.TYPE_DOCUMENT, originAttributes: {} } },
    validUnixProxy
  );
  const resTpA = invoke(
    {
      URI: uriThirdParty,
      loadInfo: {
        externalContentPolicyType: Ci.nsIContentPolicy.TYPE_SCRIPT,
        originAttributes: { partitionKey: "(http,site-a.localhost)" },
        loadingPrincipal: null,
      },
    },
    validUnixProxy
  );
  const resTpAForeign = invoke(
    {
      URI: uriThirdParty,
      loadInfo: {
        externalContentPolicyType: Ci.nsIContentPolicy.TYPE_SCRIPT,
        originAttributes: { partitionKey: "(http,site-a.localhost,f)" },
        loadingPrincipal: null,
      },
    },
    validUnixProxy
  );
  const resB = invoke(
    { URI: uriSiteB, loadInfo: { externalContentPolicyType: Ci.nsIContentPolicy.TYPE_DOCUMENT, originAttributes: {} } },
    validUnixProxy
  );

  const isAuthUnixProxy = res =>
    res.cancelReason === null &&
    res.returnedProxy !== null &&
    res.returnedProxy !== undefined &&
    res.returnedProxy.type === "socks" &&
    res.returnedProxy.host === expected?.socksHost &&
    res.returnedProxy.port === -1 &&
    res.returnedProxy.failoverProxy === null &&
    ((res.returnedProxy.flags >>> 0) & TPRH) !== 0 &&
    /^[0-9a-f]{32}$/.test(res.returnedProxy.username) &&
    /^[0-9a-f]{32}$/.test(res.returnedProxy.password) &&
    res.returnedProxy.connectionIsolationKey.startsWith("tor-fp:");

  const positiveCases = [
    { name: "valid-unix-socks5-site-a", passed: isAuthUnixProxy(resA) },
    {
      name: "third-party-inherits-site-a-creds",
      passed:
        isAuthUnixProxy(resTpA) &&
        resTpA.returnedProxy.username === resA.returnedProxy?.username &&
        resTpA.returnedProxy.password === resA.returnedProxy?.password &&
        resTpA.returnedProxy.connectionIsolationKey === resA.returnedProxy?.connectionIsolationKey,
    },
    {
      name: "foreign-ancestor-partition-key-matches-site-a",
      passed:
        isAuthUnixProxy(resTpAForeign) &&
        resTpAForeign.returnedProxy.username === resA.returnedProxy?.username &&
        resTpAForeign.returnedProxy.password === resA.returnedProxy?.password,
    },
    {
      name: "distinct-site-b-gets-distinct-creds",
      passed:
        isAuthUnixProxy(resB) &&
        resB.returnedProxy.username !== resA.returnedProxy?.username &&
        resB.returnedProxy.password !== resA.returnedProxy?.password &&
        resB.returnedProxy.connectionIsolationKey !== resA.returnedProxy?.connectionIsolationKey,
    },
  ];

  // --- Negative fail-closed cases ---
  const docChannel = {
    URI: uriSiteA,
    loadInfo: { externalContentPolicyType: Ci.nsIContentPolicy.TYPE_DOCUMENT, originAttributes: {} },
  };
  const checkNegative = (name, ch, proxy) => {
    const r = invoke(ch, proxy);
    const passed =
      r.cancelReason === Cr.NS_ERROR_PROXY_CONNECTION_REFUSED &&
      r.returnedProxy !== null &&
      r.returnedProxy !== undefined &&
      r.returnedProxy.host === FAILCLOSED_DEAD_PROXY_HOST &&
      r.returnedProxy.failoverProxy === null;
    return {
      name,
      passed,
      cancelledWithProxyRefused: r.cancelReason === Cr.NS_ERROR_PROXY_CONNECTION_REFUSED,
      returnedDeadProxy: r.returnedProxy?.host === FAILCLOSED_DEAD_PROXY_HOST,
      returnedDirectNull: r.returnedProxy === null,
    };
  };

  const negativeCases = [
    checkNegative("missing-loadinfo", { URI: uriThirdParty, loadInfo: null }, validUnixProxy),
    checkNegative(
      "unattributed-subresource-no-context",
      {
        URI: uriThirdParty,
        loadInfo: {
          externalContentPolicyType: Ci.nsIContentPolicy.TYPE_SCRIPT,
          originAttributes: { partitionKey: "", firstPartyDomain: "" },
          loadingPrincipal: null,
          browsingContext: null,
          associatedBrowsingContext: null,
          browsingContextID: 0,
        },
      },
      validUnixProxy
    ),
    checkNegative("null-proxy-direct-bypass-attempt", docChannel, null),
    checkNegative("direct-proxy-type-rejected", docChannel, directProxy),
    checkNegative("http-proxy-type-rejected", docChannel, httpProxy),
    checkNegative("wrong-unix-socket-path-rejected", docChannel, wrongSocketProxy),
    checkNegative("tcp-socks-proxy-rejected", docChannel, tcpSocksProxy),
    checkNegative("invalid-positive-port-on-unix-socket-rejected", docChannel, invalidPortUnixProxy),
    checkNegative("missing-remote-dns-flag-rejected", docChannel, noRemoteDnsProxy),
    checkNegative("proxy-chain-failover-direct-rejected", docChannel, chainedFailoverProxy),
  ];

  return {
    allPassed: positiveCases.every(c => c.passed) && negativeCases.every(c => c.passed),
    positiveAllPassed: positiveCases.every(c => c.passed),
    negativeAllPassed: negativeCases.every(c => c.passed),
    positiveCases,
    negativeCases,
  };
}

export const DaliNiraTorProxyIsolation = {
  install() {
    if (!isTorMode()) return false;
    if (installed) return true;
    if (!getExpectedTorProxyConfig()) return false;
    identitySecretHex = generateRamSecretHex();
    getPps().registerChannelFilter(channelFilter, 0);
    installed = true;
    Services.obs.addObserver(function onQuit() {
      Services.obs.removeObserver(onQuit, "quit-application");
      DaliNiraTorProxyIsolation.shutdown();
    }, "quit-application");
    return true;
  },

  rotateIdentitySecret() {
    if (!installed || !isTorMode()) return false;
    identitySecretHex = generateRamSecretHex();
    seenContextDigests.clear();
    try {
      Services.obs.notifyObservers(null, "net:cancel-all-connections");
    } catch (_) {}
    return true;
  },

  shutdown() {
    if (!installed) return;
    try {
      getPps().unregisterChannelFilter(channelFilter);
    } catch (_) {}
    installed = false;
    identitySecretHex = null;
    seenContextDigests.clear();
  },

  diagnostics() {
    return {
      installed,
      torMode: isTorMode(),
      secretStoredInRamOnly: true,
      isolatedChannelCount,
      failClosedCount,
      uniqueContextCount: seenContextDigests.size,
      selfTest: installed ? runSelfTest() : null,
    };
  },
};
