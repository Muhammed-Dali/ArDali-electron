// Execute the production host command paths with synthetic Gecko API results.
// No browser process, profile, page script, network or user activation is created.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const content = new URL('../../resources/gecko-host/chrome/content/', import.meta.url);
const coreSource = readFileSync(new URL('core.js', content), 'utf8');
const tabsSource = readFileSync(new URL('tabs.js', content), 'utf8');
const start = coreSource.indexOf('  const confirmedNavigations =');
const end = coreSource.indexOf('\n  function randomId()', start);
assert(start > 0 && end > start);

function fixture() {
  const events = [], calls = [], effects = [];
  let sequence = 0;
  const displays = [{windowId: 'win-1'}, {windowId: 'win-2'}];
  const disabled = () => ({enabled: false, retire() {}});
  const context = vm.createContext({
    ChromeUtils: {generateQI: () => () => {}}, performance: {now: () => 0},
    DngIpc: {protocol: 3, connected: true, send: (type, data) => events.push({type, ...data})},
    DngDisplays: {enabled: true, all: () => displays, byId: id => displays.find(d => d.windowId === id),
      close: async d => {effects.push(['window-close', d.windowId]); displays.splice(displays.indexOf(d), 1);}},
    DngLifecycle: {...disabled(), interruptRestore() {}},
    DngNetwork: disabled(), DngPrivacy: disabled(), DngLogin: disabled(),
    DngPageOperations: disabled(), DngPageTools: disabled(), DngContextMenu: disabled(), DngKeys: {testInput: false},
    DngFullscreen: {retire() {}}, DngNewTab: {retire() {}, resume() {}, intent() {}},
    Services: {startup: {quit: () => effects.push(['shutdown'])}, uriFixup: {
      getFixupURIInfo: value => ({preferredURI: {spec: value, schemeIs: s => value.startsWith(s + ':')}})}},
    Ci: {nsIAppStartup: {eAttemptQuit: 1}, nsIURIFixup: {FIXUP_FLAG_FIX_SCHEME_TYPOS: 0}},
    MAX_URL_LENGTH: 8192, systemLoadOptions: () => ({}),
    historyStep: forward => {effects.push([forward ? 'forward' : 'back']); return true;},
    gBrowser: null, gLastState: '', gLastUrl: '',
  });
  vm.runInContext('let enabled = true;\n' + coreSource.slice(start, end) +
    '\nglobalThis.DngCore = {enabled: true, permitUnload, confirmNavigation, retireNavigation, retire: retireNavigation};', context);
  vm.runInContext(tabsSource.replace('return { tabs, create, close,',
    'globalThis.runCommand = commandNow; return { tabs, create, close,').replace('DngIpc.send("error", { ...response, code:', 'globalThis.lastError = e; DngIpc.send("error", { ...response, code:') + '\nglobalThis.DngTabs = DngTabs;', context);
  const tabs = context.DngTabs.tabs;
  const add = (options = {}) => {
    const id = 'tab-' + String(++sequence).padStart(32, '0');
    const t = {id, display: displays[options.window ?? 0], progressObjects: new Set(), ...options};
    t.browser = {hasBeforeUnload: options.handler ?? true,
      browsingContext: {currentWindowGlobal: {innerWindowId: sequence}},
      remove: () => effects.push(['close', id]),
      loadURI: uri => effects.push(['load', uri.spec]), reload: () => effects.push(['reload']),
      asyncPermitUnload: async action => {
        calls.push([id, action]);
        // Gecko's contract: an advisory listener, absent sticky activation,
        // or a sandboxed prompt is not a blocker. Only Gecko decides this.
        if (options.wait) await options.wait;
        if (options.afterCheck) options.afterCheck(t);
        if (options.error) throw Error('Gecko API failed');
        return options.result ?? {permitUnload: action === 'unload' ||
          !options.blocking || !options.activated || options.sandboxed === true};
      }};
    tabs.set(id, t);
    return t;
  };
  const documents = window => Object.fromEntries([...tabs.values()]
    .filter(t => window === undefined || t.display.windowId === window)
    .map(t => [t.id, context.DngTabs.documentId(t)]));
  const command = async (type, fields = {}) => {
    events.length = 0;
    const requestId = 'request-' + ++sequence;
    await context.runCommand({type, protocol: 3, requestId, ...fields});
    const result = events.filter(e => e.requestId === requestId);
    assert.equal(result.length, 1, 'one terminal response per user action');
    return result[0];
  };
  const target = t => ({tabId: t.id, documentId: context.DngTabs.documentId(t)});
  return {context, calls, effects, tabs, add, documents, command, target};
}

for (const kind of [
  {handler: false}, {blocking: false}, // ordinary / YouTube-style advisory
  {blocking: true, activated: false}, {blocking: true, activated: true, sandboxed: true},
]) {
  for (const action of ['load_url', 'back', 'forward', 'reload', 'close_tab', 'close_window', 'shutdown']) {
    const f = fixture(), t = f.add(kind);
    const fields = action === 'shutdown' ? {documents: f.documents()} : action === 'close_window'
      ? {windowId: t.display.windowId, documents: f.documents(t.display.windowId)}
      : {...f.target(t), ...(action === 'load_url' ? {url: 'https://www.youtube.com/'} : {})};
    assert.equal((await f.command(action, fields)).type, 'ack', `${action} must not invent a warning: ${f.context.lastError?.stack}`);
    assert(f.calls.every(([, mode]) => mode === 'dontUnload'), 'no forced unload before a user confirms');
  }
}

for (const action of ['load_url', 'back', 'forward', 'reload', 'close_tab', 'close_window', 'shutdown']) {
  const f = fixture(), t = f.add({blocking: true, activated: true});
  f.add({blocking: true, activated: true}); // shutdown must remain atomic with multiple dirty tabs
  const fields = action === 'shutdown' ? {documents: f.documents()} : action === 'close_window'
    ? {windowId: t.display.windowId, documents: f.documents(t.display.windowId)}
    : {...f.target(t), ...(action === 'load_url' ? {url: 'https://next.example/'} : {})};
  const refused = await f.command(action, fields);
  assert.equal(refused.type, 'error');
  assert.equal(refused.code, ['load_url', 'back', 'forward', 'reload'].includes(action)
    ? 'beforeunload-navigation-blocked' : 'beforeunload-confirmation-required');
  assert.equal(f.effects.length, 0, 'Cancel keeps all documents and history untouched');
  assert.equal(f.tabs.size, 2);
  // One native decision, then the same document-bound retry. No second dialog.
  assert.equal((await f.command(action, {...fields, discard: true})).type, 'ack');
  assert(f.calls.slice(1).every(([, mode]) => mode === 'unload'));
}

for (const action of ['reload', 'close_tab', 'close_window', 'shutdown']) {
  for (const options of [
    {afterCheck: t => {t.browser.browsingContext.currentWindowGlobal = {innerWindowId: 999};}},
    {result: {}}, {error: true},
  ]) {
    const f = fixture(), t = f.add(options);
    const fields = action === 'shutdown' ? {documents: f.documents()} : action === 'close_window'
      ? {windowId: t.display.windowId, documents: f.documents(t.display.windowId)} : f.target(t);
    const result = await f.command(action, fields);
    assert.equal(result.type, 'error');
    assert(!['beforeunload-confirmation-required', 'beforeunload-navigation-blocked'].includes(result.code),
      'stale/unknown/failed checks must fail closed without inventing an unsaved-work dialog');
    assert.equal(f.effects.length, 0);
  }
}

{
  const f = fixture(), t = f.add({blocking: true, activated: true});
  const fields = {...f.target(t), discard: true};
  t.browser.browsingContext.currentWindowGlobal.innerWindowId++;
  assert.equal((await f.command('close_tab', fields)).code, 'stale-document');
  assert.equal(f.calls.length, 0, 'stale consent must not run or bypass unload checks');
}
{
  let release;
  const wait = new Promise(resolve => {release = resolve;});
  const f = fixture(), t = f.add({blocking: true, activated: true, wait});
  const first = f.command('close_tab', f.target(t));
  assert.equal((await f.command('close_tab', f.target(t))).code, 'tab-busy');
  assert.equal(f.calls.length, 1, 'overlapping close must not dispatch a second unload check');
  release();
  // command() clears collected events; the first response still arrives once.
  assert.equal((await first).code, 'beforeunload-confirmation-required');
}

// Internal New Tab admission uses the same real Gecko decision. Bundle I/O
// and actor availability are fixtures here; production validation stays intact.
for (const {blocking, cancel} of [{blocking: false}, {blocking: true}, {blocking: false, cancel: true}]) {
  let release;
  const wait = cancel ? new Promise(resolve => {release = resolve;}) : undefined;
  const f = fixture(), t = f.add({blocking, activated: true, wait});
  const events = [];
  f.context.DngIpc.send = (type, data) => events.push({type, ...data});
  f.context.window = {};
  f.context.TextEncoder = TextEncoder;
  f.context.setTimeout = () => 0;
  f.context.sleep = () => new Promise(() => {});
  f.context.Services.io = {newURI: spec => ({spec})};
  t.browser.browsingContext.currentWindowGlobal.getActor = () => ({sendQuery: async () => ({available: true})});
  let source = readFileSync(new URL('newtab.js', content), 'utf8');
  const bundleStart = source.indexOf(' async function readBundle(');
  const bundleEnd = source.indexOf(' function report(', bundleStart);
  assert(bundleStart > 0 && bundleEnd > bundleStart);
  source = source.slice(0, bundleStart) + ' async function readBundle(){return "<html><body>New Tab</body></html>";}\n' + source.slice(bundleEnd);
  source = source.replace('let enabled=false,epoch=0', 'let enabled=true,epoch=0')
    .replace(' function validVisual(', ' globalThis.visualDefaults=Object.fromEntries(Object.entries(visual).map(([k,v])=>[k,v===\"boolean\"?false:v[0]]));\n function validVisual(');
  vm.runInContext(source, f.context);
  const pending = f.context.window.DngNewTab.command({type: 'load_internal_page', protocol: 3,
    requestId: 'internal-1', ...f.target(t), page: 'newtab', bundleId: '0'.repeat(32),
    state: {revision: 1, providerId: 'Google', providerLabel: 'Google', placeholder: 'Search',
      providers: [], items: [], visual: f.context.visualDefaults, source: 'custom', suggestions: false,
      suggestionsAllowed: false, removeLabel: 'Remove', cards: {downloads: 0},
      background: {custom: false, allowed: false, status: ''}}});
  if (cancel) {
    for (let turn = 0; turn < 20 && f.calls.length === 0; turn++) await Promise.resolve();
    assert.equal(f.calls.length, 1);
    f.context.window.DngNewTab.cancel('internal-1');
    release();
  }
  await pending;
  assert.equal(events.length, 1);
  assert.equal(events[0].type, blocking || cancel ? 'error' : 'ack', JSON.stringify(events));
  if (blocking || cancel) {
    assert.equal(events[0].code, cancel ? 'cancelled' : 'beforeunload-navigation-blocked');
    assert.equal(f.effects.length, 0);
  }
}
console.log('PASS: ordinary/advisory/unactivated/sandboxed pages never warn; valid blockers, cancellation, confirmed retry, multi-tab shutdown, stale documents, API failure and duplicate-close protection');
