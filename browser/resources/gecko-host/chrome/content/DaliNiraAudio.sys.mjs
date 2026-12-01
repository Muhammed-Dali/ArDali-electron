import { createAudioRuntime, AUDIO_DOMAINS } from "chrome://dng/content/AudioRuntime.sys.mjs";
import { renderAudioGraph } from "chrome://dng/content/AudioProbe.sys.mjs";
import { createAudioModules } from "chrome://dng/content/AudioModules.sys.mjs";

const scopes = new WeakMap();
function scopeFor(win) {
  let scope = scopes.get(win.document);
  if (scope) return scope;
  scope = { document: win.document, location: win.location, URL: win.URL, Node: win.Node, AudioContext: win.AudioContext };
  for (const name of ["GainNode", "BiquadFilterNode", "DynamicsCompressorNode", "WaveShaperNode", "DelayNode",
                      "ChannelSplitterNode", "ChannelMergerNode", "AnalyserNode", "MutationObserver"])
    scope[name] = win[name];
  for (const name of ["setTimeout", "clearTimeout", "setInterval", "clearInterval", "queueMicrotask"]) scope[name] = win[name].bind(win);
  scopes.set(win.document, scope);
  return scope;
}

// Fixed native rendering evidence only. This is not exposed as effects support
// or an arbitrary graph/source API. Controller/UI integration follows separately.
export async function renderAudioProbe(win, name) {
  if (Services.env.get("DNG_TEST_INPUT") !== "1" || win.document.documentElement.dataset.dngFixture !== "audio" ||
      !["baseline", "preamp", "eq", "balance", "compressor", "limiter", "dry-tail", "reverb", "impulse", "primitive-compressor", "primitive-limiter", "primitive-feedback"].includes(name) ||
      !AUDIO_DOMAINS.some(domain => win.location.hostname === domain || win.location.hostname.endsWith("." + domain)))
    throw new Error("invalid-argument");
  return renderAudioGraph(win, name, async config => {
    const scope = scopeFor(win);
    const initialized = await createAudioRuntime(scope, config, createAudioModules(scope));
    const root = scope.__DALINIRA_WEB_DALI_OUTPUT__;
    if (!root?.buildOutputGraph || !root.eqTemplate || !root.compressorTemplate || !root.userLimiterTemplate ||
        !root.bassEnhancerTemplate || !root.autoGainTemplate) {
      dump("DNG-AUDIO-INIT " + JSON.stringify({ initialized, root: !!root, eq: !!root?.eqTemplate,
        compressor: !!root?.compressorTemplate, limiter: !!root?.userLimiterTemplate,
        bassEnhancer: !!root?.bassEnhancerTemplate, autoGain: !!root?.autoGainTemplate }) + "\n");
      throw new Error("audio-module-unavailable");
    }
    return root;
  });
}

function record(value, fields) {
  return value && typeof value === "object" && !Array.isArray(value) &&
    Object.keys(value).length === Object.keys(fields).length &&
    Object.keys(fields).every(key => fields[key](value[key]));
}
const bool = value => typeof value === "boolean";
const number = (min, max) => value => typeof value === "number" && Number.isFinite(value) && value >= min && value <= max;
const shortString = value => typeof value === "string" && value.length <= 64;
export function configuration(value, bootstrap) {
  return record(value, {
    enabled: bool, forceRefresh: bool, outputPreampDb: number(-24, 24),
    bands: v => Array.isArray(v) && v.length === 32 && v.every(number(-12, 12)),
    eqActive: bool, bassDb: number(-12, 12), midDb: number(-12, 12), trebleDb: number(-12, 12), toneActive: bool,
    stereoExpanderPercent: number(0, 200), balance: number(-100, 100), spatialActive: bool,
    reverb: v => record(v, { enabled: bool, roomSizeMs: number(0, 3000), damping: number(0, 1),
      wetDryDb: number(-96, 0), hfRatio: number(0.001, 0.999), inputGainDb: number(-96, 12) }),
    compressor: v => record(v, { enabled: bool, thresholdDb: number(-60, 0), ratio: number(1, 20), attackMs: number(0.1, 100),
      releaseMs: number(10, 1000), makeupDb: number(-12, 24), kneeDb: number(0, 10) }),
    limiter: v => record(v, { enabled: bool, ceilingDb: number(-12, 0), releaseMs: number(10, 500), lookaheadMs: number(0, 20),
      gainDb: number(-12, 12) }),
    bassEnhancer: v => record(v, { enabled: bool, frequencyHz: number(20, 120), gainDb: number(0, 18),
      harmonicsPercent: number(0, 100), width: number(0.5, 3), mixPercent: number(0, 100), deep: bool }),
    autoGain: v => record(v, { enabled: bool, targetDbfs: number(-24, 0), maxGainDb: number(0, 24),
      speed: v => ["fast", "medium", "slow"].includes(v), preset: shortString }),
    policyMode: v => ["memory_saver", "balanced", "maximum_performance"].includes(v), panelVisible: bool, activeSubpanel: shortString
  });
}

// What the shared graph of each attached element outputs, measured on the
// live media (test host only): RMS of the element's source and of the graph
// output (wet + dry paths, or the source itself while bypassed). Analysers
// are temporary taps; the graph and what is heard are unchanged.
async function measureLiveOutput(win, root) {
  const graphs = Array.from(root?.graphList || []).filter(graph => graph?.ctx && graph.source && graph.element);
  const media = Array.from(win.document.querySelectorAll("audio, video"));
  const result = { graphs: graphs.length, playing: media.filter(m => !m.paused && !m.ended).length,
    inputRms: 0, outputRms: 0, bypass: false, contextState: String(graphs[0]?.ctx.state || "none").slice(0, 16),
    mediaStates: media.slice(0, 8).map(m => [m.paused ? "paused" : "playing", "ready" + m.readyState, "net" + m.networkState,
      "error" + (m.error?.code || 0), "t" + Math.round(m.currentTime * 10) / 10, m.muted ? "muted" : "v" + m.volume].join(" ").slice(0, 64)),
    playError: String(win.document.documentElement.dataset.playError || media.find(m => m.error)?.error.message || "").slice(0, 128),
    runtimeState: [String(root?.audioContext?.state || "no-context"), String(root?.lastRuntimeError || "")].join(" ").slice(0, 128) };
  const graph = graphs[0];
  if (!graph && root?.audioContext?.state === "suspended") {
    // Why the runtime's context does not run (diagnostic only).
    let outcome = "resumed";
    try {
      await Promise.race([root.audioContext.resume(),
        new Promise((_, reject) => win.setTimeout(() => reject(new Error("resume-timeout")), 1500))]);
    } catch (e) { outcome = String(e?.name || "") + ":" + String(e?.message || e); }
    result.runtimeState = (result.runtimeState + " probe=" + outcome + "->" + root.audioContext.state).slice(0, 128);
  }
  if (!graph || graph.ctx.state !== "running") return result;
  const ctx = graph.ctx;
  const input = new win.AnalyserNode(ctx, { fftSize: 2048 });
  const output = new win.AnalyserNode(ctx, { fftSize: 2048 });
  const sink = new win.GainNode(ctx, { gain: 0 });  // keeps the taps pulled, adds silence
  result.bypass = !!graph.bypass || !graph.wetGain;
  try {
    graph.source.connect(input);
    if (result.bypass) graph.source.connect(output);
    else { graph.wetGain.connect(output); graph.dryGain.connect(output); }
    input.connect(sink); output.connect(sink); sink.connect(ctx.destination);
    const samples = new Float32Array(2048);
    const rms = analyser => {
      analyser.getFloatTimeDomainData(samples);
      let sum = 0;
      for (const v of samples) sum += v * v;
      return Math.sqrt(sum / samples.length);
    };
    let inSum = 0, outSum = 0;
    for (let i = 0; i < 8; ++i) {
      await new Promise(resolve => win.setTimeout(resolve, 40));
      inSum += rms(input); outSum += rms(output);
    }
    result.inputRms = inSum / 8;
    result.outputRms = outSum / 8;
  } finally {
    for (const node of [input, output, sink]) { try { node.disconnect(); } catch (e) {} }
    try { graph.source.disconnect(input); } catch (e) {}
    try { if (result.bypass) graph.source.disconnect(output); } catch (e) {}
    try { graph.wetGain?.disconnect(output); graph.dryGain?.disconnect(output); } catch (e) {}
  }
  return result;
}

// Closed controller operations on the same private shared runtime: typed
// configuration only, on the supported media domains, never source text.
export async function audioOperation(win, operation, args, localMediaUrl = null) {
  const nativeLocalPlayer = typeof localMediaUrl === "string" &&
    /^http:\/\/127\.0\.0\.1:[0-9]+\/[a-f0-9]{32}\/player$/.test(localMediaUrl) && win.location.href === localMediaUrl;
  if (!["http:", "https:"].includes(win.location.protocol) ||
      (!nativeLocalPlayer && !AUDIO_DOMAINS.some(domain => win.location.hostname === domain || win.location.hostname.endsWith("." + domain))))
    throw new Error("invalid-argument");
  if (operation === "audio-live-measure") {
    if (Services.env.get("DNG_TEST_INPUT") !== "1" || !record(args, {})) throw new Error("invalid-argument");
    return measureLiveOutput(win, scopeFor(win).__DALINIRA_WEB_DALI_OUTPUT__);
  }
  const bootstrap = operation === "audio-bootstrap";
  const parameters = operation === "audio-parameters";
  const band = operation === "audio-band";
  const meter = ["audio-compressor-meter", "audio-limiter-meter"].includes(operation);
  if (!(bootstrap || parameters || band || meter) ||
      ((bootstrap || parameters) && !configuration(args, bootstrap)) ||
      (band && !record(args, { index: v => Number.isSafeInteger(v) && v >= 0 && v < 32, value: number(-12, 12) })) ||
      (meter && !record(args, {}))) throw new Error("invalid-argument");
  const scope = scopeFor(win);
  if (bootstrap) return createAudioRuntime(scope, args, createAudioModules(scope), AUDIO_DOMAINS, nativeLocalPlayer ? localMediaUrl : null);
  const root = scope.__DALINIRA_WEB_DALI_OUTPUT__;
  if (meter) {
    let reductionDb = 0, activeGraphs = 0;
    for (const graph of root?.graphList || []) {
      const compressor = operation === "audio-compressor-meter";
      if (graph.bypass || !(compressor ? graph.compressorEnabled : graph.userLimiterEnabled)) continue;
      const node = compressor ? graph.compressorNode : graph.userLimiterNode;
      if (!node || !Number.isFinite(Number(node.reduction))) continue;
      reductionDb = Math.min(reductionDb, Number(node.reduction)); ++activeGraphs;
    }
    return { available: activeGraphs > 0, reductionDb, activeGraphs };
  }
  if (!root?.processMedia) return { ok: false, enabled: !!args.enabled, mediaCount: 0, sampleRates: [],
    moduleLoaded: false, needsBootstrap: !!args.enabled };
  if (band) {
    if (root.currentConfig?.bands) root.currentConfig.bands[args.index] = args.value;
    for (const graph of root.graphList || []) {
      if (!graph || graph.bypass) continue;
      if (!graph.eqBandNodes?.length) {
        if (root.currentConfig && root.applyActiveParams) {
          root.applyActiveParams(root.currentConfig);
        }
        continue;
      }
      const node = graph.eqBandNodes[args.index];
      if (!node?.gain) continue;
      const prior = graph._daliniraBands || (graph._daliniraBands = []);
      if (Number.isFinite(prior[args.index]) && Math.abs(prior[args.index] - args.value) < 0.0001) continue;
      prior[args.index] = args.value;
      root.smoothParam(node.gain, args.value, graph.ctx, 0.140);
    }
    return { applied: true };
  }
  if (args.enabled && args.forceRefresh && root.forceActivate) return root.forceActivate(args);
  const active = root.graphList && Array.from(root.graphList).some(graph => graph?.graph && !graph.bypass && graph.runtimeGain);
  if (args.enabled && active && root.applyActiveParams) return root.applyActiveParams(args);
  return root.processMedia(args);
}
