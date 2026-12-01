/* One typed boundary for shared DaliNira page features. Grow the closed
 * operation list as features are ported; never accept an evaluator. */
"use strict";
const DngPageOperations = (() => {
  const feature = "page-operations-v1";
  const translationFeature = "translation-runtime-v1";
  // The shared audio effects runtime (closed controller operations only).
  const audioFeature = "audio-effects-v1";
  const AUDIO_OPERATIONS = ["audio-bootstrap", "audio-parameters", "audio-band", "audio-compressor-meter", "audio-limiter-meter"];
  let enabled = false;
  let translationEnabled = false;
  let audioEnabled = false;
  let currentAudioConfig = null;
  function install() {
    ChromeUtils.registerWindowActor("DaliNiraPage", {
      safeForUntrustedWebProcess: true, allFrames: true, includeChrome: false,
      messageManagerGroups: ["browsers"], matches: ["http://*/*", "https://*/*", "about:blank", "about:srcdoc"],
      parent: { esModuleURI: "chrome://dng/content/DaliNiraPageParent.sys.mjs" },
      child: { esModuleURI: "chrome://dng/content/DaliNiraPageChild.sys.mjs",
        events: { DOMDocElementInserted: {}, resize: { capture: true, mozSystemGroup: true } } },
    });
  }
  function configureAudio(t, bootstrap) {
    const { configuration } = ChromeUtils.importESModule("chrome://dng/content/DaliNiraAudio.sys.mjs");
    if (!audioEnabled || !bootstrap || Object.keys(bootstrap).sort().join(',') !== 'config,localMediaUrl' ||
        !configuration(bootstrap.config, true) || typeof bootstrap.localMediaUrl !== 'string' ||
        (bootstrap.localMediaUrl && !/^http:\/\/127\.0\.0\.1:[0-9]+\/[a-f0-9]{32}\/player$/.test(bootstrap.localMediaUrl)))
      throw new Error('invalid-argument');
    const key = 'DaliNiraAudio:' + t.browser.browsingContext.id;
    if (t.audioBootstrapKey && t.audioBootstrapKey !== key) Services.ppmm.sharedData.delete(t.audioBootstrapKey);
    t.audioBootstrapKey = key;
    t.audioBootstrap = bootstrap;
    currentAudioConfig = bootstrap.config;
    Services.ppmm.sharedData.set(key, bootstrap);
    Services.ppmm.sharedData.flush();
  }
  async function command(t, msg, test = false) {
    const audioProbe = msg.operation === "audio-probe" && DngKeys.testInput;
    // Test-only live evidence: measures what the shared graph outputs.
    const audioMeasure = msg.operation === "audio-live-measure" && DngKeys.testInput && audioEnabled;
    const audio = (audioEnabled && AUDIO_OPERATIONS.includes(msg.operation)) || audioMeasure;
    // Reader mode's article (page tools), read in bounded parts.
    const reader = DngPageTools.enabled && ["reader-article", "reader-read"].includes(msg.operation);
    const translation = ["detect", "extract", "apply", "observe", "pending", "restore", "reset", "read", "write"]
      .some(name => msg.operation === "translation-" + name);
    if (!enabled || (test ? !DngKeys.testInput : !["selection", "unsaved-input"].includes(msg.operation) && !(translation && translationEnabled) && !audioProbe && !audio && !reader) ||
        typeof msg.documentId !== "string")
      throw new Error("invalid-argument");
    const browser = t.browser;
    const wg = browser.browsingContext?.currentWindowGlobal;
    const principal = wg?.documentPrincipal;
    const current = () => !t.crashed && !t.closing && t.browser === browser &&
      (!audio || (!t.lifecycleFrozen && !t.lifecycleDiscarded && (!t.lifecycleDesired || t.lifecycleDesired === "active"))) &&
      DngTabs.tabForBrowser(browser) === t && browser.browsingContext?.currentWindowGlobal === wg &&
      DngTabs.documentId(t) === msg.documentId;
    if (!current() || !principal?.isContentPrincipal || principal.isSystemPrincipal ||
        !(principal.schemeIs("http") || principal.schemeIs("https"))) throw new Error("stale-document");
    // This exact URL grant comes from native chrome, never page content. Bind
    // it to this top-level document; other loopback pages retain normal policy.
    let localMediaUrl = null;
    if ("localMediaUrl" in msg) {
      if (!audio || typeof msg.localMediaUrl !== "string" ||
          !/^http:\/\/127\.0\.0\.1:[0-9]+\/[a-f0-9]{32}\/player$/.test(msg.localMediaUrl) ||
          wg.documentURI.spec !== msg.localMediaUrl) throw new Error("invalid-argument");
      localMediaUrl = msg.localMediaUrl;
    }
    if (audioProbe) {
      if (!msg.arguments || typeof msg.arguments !== "object" || Object.keys(msg.arguments).some(k => k !== "case") ||
          typeof msg.arguments.case !== "string") throw new Error("invalid-argument");
      const result = await wg.getActor("DaliNiraPage").sendQuery("Page:AudioProbe", { documentId: msg.documentId, case: msg.arguments.case });
      if (!current() || result?.documentId !== msg.documentId) throw new Error("stale-document");
      const value = result.value;
      if (!value || !["leftRms", "rightRms", "tailRms", "compressorReduction", "limiterReduction"].every(k => Number.isFinite(value[k])) ||
          !Number.isSafeInteger(value.nodes) || value.nodes < 1 || value.nodes > 512 || value.frames !== 48000 || value.sampleRate !== 48000 ||
          !Array.isArray(value.onsets) || value.onsets.length > 16 || value.onsets.some((v, i, a) =>
            !Number.isSafeInteger(v) || v < 0 || v >= 48000 || (i > 0 && v <= a[i - 1])) ||
          value.contextState !== "closed") throw new Error("invalid-audio-output");
      return { documentId: msg.documentId, value };
    }
    const result = await wg.getActor("DaliNiraPage").sendQuery(test ? "Page:Test" : "Page:Operation",
      test ? { documentId: msg.documentId, case: msg.case } : { documentId: msg.documentId, operation: msg.operation,
        ...(translation || audio || reader ? { arguments: msg.arguments } : {}),
        ...(localMediaUrl ? { localMediaUrl } : {}) });
    if (!current()) throw new Error("stale-document");
    if (test) return { ready: result?.ready === true, opaqueDirty: result?.opaqueDirty === true,
      ...(result?.facts ? { facts: result.facts } : {}) };
    if (audio) {
      const value = result?.value;
      if (result?.documentId !== msg.documentId || !value || typeof value !== "object" || Array.isArray(value) ||
          JSON.stringify(value).length > 16000) throw new Error("invalid-audio-output");
      if (msg.operation.endsWith("-meter")) {
        if (typeof value.available !== "boolean" || !Number.isFinite(value.reductionDb) || value.reductionDb > 0 || value.reductionDb < -1000 ||
            !Number.isSafeInteger(value.activeGraphs) || value.activeGraphs < 0 || value.activeGraphs > 10000) throw new Error("invalid-audio-output");
      } else if (msg.operation === "audio-band") {
        if (value.applied !== true) throw new Error("invalid-audio-output");
      } else if (audioMeasure) {
        if (!Number.isSafeInteger(value.graphs) || value.graphs < 0 || value.graphs > 64 ||
            !Number.isSafeInteger(value.playing) || value.playing < 0 || value.playing > 64 ||
            !["inputRms", "outputRms"].every(k => Number.isFinite(value[k]) && value[k] >= 0 && value[k] <= 16) ||
            typeof value.bypass !== "boolean" || typeof value.contextState !== "string" || value.contextState.length > 16 ||
            !Array.isArray(value.mediaStates) || value.mediaStates.length > 8 ||
            value.mediaStates.some(v => typeof v !== "string" || v.length > 64) ||
            typeof value.playError !== "string" || value.playError.length > 128 ||
            typeof value.runtimeState !== "string" || value.runtimeState.length > 128)
          throw new Error("invalid-audio-output");
      } else if (typeof value.ok !== "boolean" || typeof value.enabled !== "boolean" ||
          !Number.isSafeInteger(value.mediaCount) || value.mediaCount < 0 || value.mediaCount > 10000 ||
          !Array.isArray(value.sampleRates) || value.sampleRates.length > 10000 ||
          value.sampleRates.some(v => !Number.isFinite(v) || v < 8000 || v > 384000)) throw new Error("invalid-audio-output");
      return { documentId: msg.documentId, value };
    }
    if (reader) {
      const part = result?.value;
      if (result?.documentId !== msg.documentId) throw new Error("stale-document");
      if (part === null) return { documentId: msg.documentId, value: null };  // no article on this page
      if (!part || typeof part.chunk !== "string" || part.chunk.length > 8000 || typeof part.cursor !== "string" ||
          !/^[0-9a-f]{32}$/.test(part.cursor) || !Number.isSafeInteger(part.next) || !Number.isSafeInteger(part.total) ||
          part.total < 1 || part.total > 8 * 1024 * 1024 || part.next < 1 || part.next > part.total)
        throw new Error("invalid-argument");
      return { documentId: msg.documentId, value: { chunk: part.chunk, cursor: part.cursor, next: part.next, total: part.total } };
    }
    if (translation) {
      const part = result?.value;
      if (msg.operation === "translation-write" && Number.isSafeInteger(part?.stored) && part.stored > 0 &&
          part.stored <= 8 * 1024 * 1024 && typeof part.cursor === "string" && /^[0-9a-f]{32}$/.test(part.cursor))
        return { documentId: msg.documentId, value: { stored: part.stored, cursor: part.cursor } };
      if (result?.documentId !== msg.documentId || !part || typeof part.chunk !== "string" || part.chunk.length > 8000 ||
          typeof part.cursor !== "string" || !/^[0-9a-f]{32}$/.test(part.cursor) || !Number.isSafeInteger(part.next) ||
          !Number.isSafeInteger(part.total) || part.total < 0 || part.total > 8 * 1024 * 1024 || part.next < 0 || part.next > part.total)
        throw new Error("invalid-argument");
      return { documentId: msg.documentId, value: part };
    }
    if (result?.documentId !== msg.documentId || (msg.operation === "selection"
        ? typeof result.value !== "string" || result.value.length > 4096
        : typeof result.value !== "boolean" && result.value !== null))
      throw new Error("invalid-argument");
    return { documentId: msg.documentId, value: result.value };
  }
  return { feature, translationFeature, install, command, configureAudio, test(t, msg) { return command(t, msg, true); },
    get enabled() { return enabled; }, get translationEnabled() { return translationEnabled; },
    get audioEnabled() { return audioEnabled; }, audioFeature,
    get newTabAudioBootstrap() {
      return audioEnabled && currentAudioConfig ? { config: currentAudioConfig, localMediaUrl: "" } : null;
    },
    negotiate(features) {
      enabled = Array.isArray(features) && features.includes(feature);
      translationEnabled = enabled && features.includes(translationFeature);
      audioEnabled = enabled && features.includes(audioFeature);
    } };
})();
