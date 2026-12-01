(async function renderAudioGraph(win, name, initialize) {
  const config = { enabled: true, outputPreampDb: name === "preamp" ? 6 : 0,
    bands: Array(32).fill(0), eqActive: name === "eq", bassDb: 0, midDb: 0, trebleDb: 0, toneActive: false,
    balance: name === "balance" ? 50 : 0, stereoExpanderPercent: 100, spatialActive: name === "balance",
    reverb: { enabled: name === "reverb" || name === "impulse", roomSizeMs: 1000, damping: 0.5, wetDryDb: -6, hfRatio: 0.7, inputGainDb: 0 },
    compressor: { enabled: name === "compressor", thresholdDb: -50, ratio: 4, attackMs: 1, releaseMs: 50, makeupDb: 0, kneeDb: 0 },
    limiter: { enabled: name === "limiter", ceilingDb: -12, releaseMs: 50, lookaheadMs: 5, gainDb: 0 },
    bassEnhancer: { enabled: false }, autoGain: { enabled: false }, policyMode: "balanced", panelVisible: false, activeSubpanel: "" };
  if (name === "eq") config.bands[17] = 6;
  const root = await initialize(config);
  const context = new win.OfflineAudioContext(2, 48000, 48000);
  const source = context.createBufferSource();
  const buffer = context.createBuffer(2, 48000, 48000);
  const amplitude = (name === "limiter" || name === "primitive-limiter") ? 0.4 : 0.04;
  const short = name === "dry-tail" || name === "reverb";
  for (let channel = 0; channel < 2; ++channel) {
    const samples = new Float32Array(48000);
    if (name === "impulse" || name === "primitive-feedback") samples[0] = amplitude * (channel ? 0.5 : 1);
    else for (let i = 0; i < (short ? 24000 : 48000); ++i)
      samples[i] = amplitude * (channel ? 0.5 : 1) * Math.sin(2 * Math.PI * 1000 * i / 48000);
    buffer.copyToChannel(samples, channel);
  }
  source.buffer = buffer;
  const graph = { ctx: context, source, bypass: false };
  let timer;
  try {
    // Diagnostic controls isolate browser primitives from the shared DALI
    // graph. They never attach to live media or change the product graph.
    if (name === "primitive-compressor" || name === "primitive-limiter") {
      const limiter = name === "primitive-limiter";
      const node = new win.DynamicsCompressorNode(context, {
        threshold: limiter ? -12 : -50, ratio: limiter ? 20 : 4,
        attack: limiter ? 0.005 : 0.001, release: 0.05, knee: 0
      });
      source.connect(node); node.connect(context.destination);
      graph.eqNodes = [node];
      graph[limiter ? "userLimiterNode" : "compressorNode"] = node;
    } else if (name === "primitive-feedback") {
      const delay = new win.DelayNode(context, { maxDelayTime: 0.35, delayTime: 0.09 });
      const feedback = new win.GainNode(context, { gain: 0.455 });
      source.connect(context.destination); source.connect(delay);
      delay.connect(context.destination); delay.connect(feedback); feedback.connect(delay);
      graph.eqNodes = [delay, feedback];
    } else root.buildEqGraph(graph, config);
    const nodes = graph.eqNodes?.length || 0;
    source.start();
    const rendered = await Promise.race([context.startRendering(), new Promise((_, reject) => {
      timer = win.setTimeout(() => reject(Error("audio-render-timeout")), 3000);
    })]);
    const rms = (data, start, end) => {
      let energy = 0;
      for (let i = start; i < end; ++i) {
        if (!Number.isFinite(data[i])) throw new Error("invalid-audio-output");
        energy += data[i] * data[i];
      }
      return Math.sqrt(energy / (end - start));
    };
    const left = new Float32Array(rendered.length), right = new Float32Array(rendered.length);
    rendered.copyFromChannel(left, 0);
    rendered.copyFromChannel(right, 1);
    const onsets = [];
    if (name === "impulse" || name === "primitive-feedback") {
      let prior = -101;
      for (let i = 0; i < left.length; ++i) if (Math.abs(left[i]) > 0.000001) {
        if (i - prior > 100 && onsets.length < 16) onsets.push(i);
        prior = i;
      }
    }
    return { leftRms: rms(left, 4800, 19200), rightRms: rms(right, 4800, 19200), tailRms: rms(left, 36000, 48000),
      onsets,
      compressorReduction: Number(graph.compressorNode?.reduction || 0), limiterReduction: Number(graph.userLimiterNode?.reduction || 0),
      nodes, frames: rendered.length, sampleRate: rendered.sampleRate, contextState: context.state };
  } finally {
    if (timer) win.clearTimeout(timer);
    root.disconnectEqGraph(graph);
    source.disconnect();
  }
})
