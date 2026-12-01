// <dng-test-hooks>
/* Tests only: the network filter's own diagnostics (DNG-NETSTAT lines in the
 * host log). Packaged only in builds configured with DALINIRA_GECKO_TEST_HOOKS
 * (tools/package_gecko_host.py removes this file otherwise), and active only
 * in a test host (DNG_TEST_INPUT). Nothing here is reachable from a page.
 *
 * What it records, and nothing else:
 *  - the filter's decision round trips: counts, pending, overflow, timeouts,
 *    answer latency; a request seen again as another channel (same URL and
 *    destination within 2 s), with how the earlier channel ended and the
 *    redirect-chain lengths of both;
 * No URL beyond host, no header values, no cookies, no bytes or strings of
 * any response or request.
 */
"use strict";
const DngNetProbe = (() => {
  if (Services.env.get("DNG_TEST_INPUT") !== "1") return null;
  const stats = { requests: 0, answered: 0, maxPending: 0, overflow: 0, timeouts: 0, latencies: [], events: [],
    repeats: 0, repeatKinds: {}, firstKinds: {}, recent: new Map(), channels: new WeakMap(),
    changed: false, reused: 0, reusedKinds: {}, redirects: {}, sink: null, unowned: {} };
  let pendingSize = () => 0;

  function host(channel) { try { return channel.URI.host; } catch (e) { return ""; } }
  function note(event, destination, channel) {
    stats.changed = true;
    if (stats.events.length < 40) stats.events.push(event + " " + (destination || "?") + " " + host(channel));
  }
  function bump(map, key) { map[key] = (map[key] || 0) + 1; }

  function observeResponse(subject, topic) {
    let channel;
    try { channel = subject.QueryInterface(Ci.nsIHttpChannel); } catch (e) { return; }
    const record = stats.channels.get(channel);
    if (!record) return;
    if (topic === "http-on-examine-response" || topic === "http-on-examine-cached-response") {
      record.responded = true;
    } else {
      record.ended = Components.isSuccessCode(channel.status) ? "ok" : "0x" + (channel.status >>> 0).toString(16);
      stats.changed = true;
    }
  }

  // How a channel came to be: its redirect chains (internal ones included)
  // and whether it may bypass a service worker.
  function kind(channel, destination) {
    const info = channel.loadInfo;
    let all = -1, visible = -1;
    try { all = info.redirectChainIncludingInternalRedirects.length; visible = info.redirectChain.length; } catch (e) {}
    const bypass = (channel.loadFlags & Ci.nsIChannel.LOAD_BYPASS_SERVICE_WORKER) ? 1 : 0;
    return destination + " internalRedirects=" + (all - visible) + " redirects=" + visible + " bypassSW=" + bypass;
  }

  return {
    install(size) {
      pendingSize = size;
      for (const topic of ["http-on-examine-response", "http-on-examine-cached-response", "http-on-stop-request"])
        Services.obs.addObserver({ observe: observeResponse }, topic);
      setInterval(() => {
        if (!stats.changed) return;
        stats.changed = false;
        const l = [...stats.latencies].sort((a, b) => a - b), at = q => l.length ? l[Math.min(l.length - 1, Math.floor(l.length * q))] : -1;
        dump("DNG-NETSTAT " + JSON.stringify({ t: Date.now(), requests: stats.requests, answered: stats.answered,
          pending: pendingSize(), maxPending: stats.maxPending, overflow: stats.overflow, timeouts: stats.timeouts,
          latencyMs: { p50: at(0.5), p95: at(0.95), p99: at(0.99), max: l.length ? l[l.length - 1] : -1, sum: l.reduce((a, b) => a + b, 0) },
          repeats: stats.repeats, repeatKinds: stats.repeatKinds, firstKinds: stats.firstKinds,
          reused: stats.reused, reusedKinds: stats.reusedKinds, sink: stats.sink, redirects: stats.redirects, unowned: stats.unowned,
          events: stats.events }) + "\n");
        stats.events = [];
      }, 2000);
    },
    started(p, channel, destination) {
      p.started = Date.now();
      stats.requests++; stats.changed = true;
      stats.maxPending = Math.max(stats.maxPending, pendingSize());
      let channelId = null;
      try { channelId = channel.QueryInterface(Ci.nsIIdentChannel).channelId; } catch (e) {}
      const record = { at: Date.now(), responded: false, ended: null, channelId };
      stats.channels.set(channel, record);
      const how = kind(channel, destination);
      // The same URL and destination again within 2 s, as another channel:
      // how the earlier one had ended by then.
      const key = destination + " " + channel.URI.spec, seen = stats.recent.get(key);
      const earlier = seen && Date.now() - seen.at < 2000 ? seen.record : null;
      if (earlier && earlier !== record) {
        stats.repeats++;
        bump(stats.repeatKinds, how + " earlier=" + (earlier.responded ? "responded" : "no-response") + "/" + (earlier.ended || "open") +
             " sameChannelId=" + (channelId !== null && channelId === earlier.channelId) + " gapMs<=" +
             [5, 20, 100, 500, 2000].find(limit => Date.now() - earlier.at <= limit));
      } else bump(stats.firstKinds, how);
      stats.recent.set(key, { at: Date.now(), record });
      if (stats.recent.size > 4000) stats.recent.clear();
    },
    finished(p, timedOut) {
      stats.changed = true;
      if (timedOut) { stats.timeouts++; note("timeout", p.destination, p.channel); }
      else { stats.answered++; if (stats.latencies.length < 50000 && p.started) stats.latencies.push(Date.now() - p.started); }
    },
    overflow(channel, destination) { stats.overflow++; note("overflow", destination, channel); },
    notReused(reason) { stats.changed = true; bump(stats.redirects, "notReused " + reason); },
    // A web channel with no tab: its ownership as Gecko records it.
    unowned(channel, info, bc) {
      try {
        if (!/^https?$/.test(channel.URI.scheme)) return;
        const principal = p => !p ? "none" : p.isSystemPrincipal ? "system" : p.isNullPrincipal ? "null" :
          p.isExpandedPrincipal ? "expanded" : p.isContentPrincipal ? "content:" + p.originNoSuffix : "other";
        let partition = "";
        try { partition = info.originAttributes.partitionKey || ""; } catch (e) {}
        let worker = 0;
        try { worker = info.workerAssociatedBrowsingContextID || 0; } catch (e) {}
        const key = ["host=" + channel.URI.host, "loading=" + principal(info.loadingPrincipal),
          "triggering=" + principal(info.triggeringPrincipal), "type=" + info.externalContentPolicyType + "/" + info.internalContentPolicyType,
          "bc=" + (bc ? "yes" : "none") + "/" + info.browsingContextID, "workerBC=" + worker, "partition=" + (partition ? "yes" : "none")].join(" ");
        stats.changed = true;
        bump(stats.unowned, key);
      } catch (e) {}
    },
    sinkInstalled(installed) { stats.sink = installed; stats.changed = true; },
    redirect(flags, known) { stats.changed = true; bump(stats.redirects, "flags=" + flags + " linked=" + known); },
    // A replacement channel answered from its allowed original (no IPC).
    reused(channel, destination) { stats.changed = true; stats.reused = (stats.reused || 0) + 1; bump(stats.reusedKinds, destination); },
  };
})();
// </dng-test-hooks>
