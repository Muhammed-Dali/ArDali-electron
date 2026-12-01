// Host boundary regression tests for Gecko password autofill (login-fill-v1).
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const chrome = new URL('../../resources/gecko-host/chrome/content/', import.meta.url);
const ipc = readFileSync(new URL('ipc.js', chrome), 'utf8');
const declaration = ipc.slice(ipc.indexOf('  const COMMANDS ='), ipc.indexOf('\n\n  let input'));
assert.ok(declaration.startsWith('  const COMMANDS ='));
const commands = vm.runInNewContext(`${declaration}\nCOMMANDS`, { Services: { env: { get: () => '' } } });
assert.equal(commands.has('fill_login'), true, 'fill_login must be registered in ipc.js');
for (const name of ['fill_password', 'autofill', 'password', 'credential', 'execute_script'])
  assert.equal(commands.has(name), false, `unexpected host command ${name}`);

const pageOpsSource = readFileSync(new URL('page-operations.js', chrome), 'utf8');
let forwarded = false;
const wgOps = {
  documentPrincipal: { isContentPrincipal: true, isSystemPrincipal: false, schemeIs: () => true },
  getActor: () => ({ sendQuery: async () => { forwarded = true; } }),
};
const browserOps = { browsingContext: { currentWindowGlobal: wgOps } };
const tabOps = { browser: browserOps };
const opsContext = vm.createContext({
  DngKeys: { testInput: false },
  DngPageTools: { enabled: false },
  DngTabs: { tabForBrowser: () => tabOps, documentId: () => '1' },
});
vm.runInContext(pageOpsSource + '\nglobalThis.api = DngPageOperations;', opsContext);
opsContext.api.negotiate(['page-operations-v1']);
for (const operation of ['fill-password', 'fill-login', 'autofill', 'execute-script'])
  await assert.rejects(opsContext.api.command(tabOps, {
    documentId: '1',
    operation,
    arguments: { username: 'fixture', password: 'fixture' },
  }), /invalid-argument/);
assert.equal(forwarded, false);

const loginSource = readFileSync(new URL('login.js', chrome), 'utf8');
let registeredActor = null;
function makeLoginSetup() {
  let activeTab = null;
  let docId = '42';
  let actorCalls = [];
  let actorReply = async (_name, payload) => {
    actorCalls.push({ ...payload });
    return { ok: true };
  };
  const principal = {
    isContentPrincipal: true,
    isNullPrincipal: false,
    isSystemPrincipal: false,
    originNoSuffix: 'https://example.test',
    originAttributes: { privateBrowsingId: 0 },
    schemeIs: s => s === 'https',
  };
  const wg = {
    documentPrincipal: principal,
    documentURI: { spec: 'https://example.test/login' },
    getActor: name => {
      assert.equal(name, 'DaliNiraLogin');
      return { sendQuery: (q, payload) => actorReply(q, payload) };
    },
  };
  const bc = { currentWindowGlobal: wg, sandboxFlags: 0 };
  bc.top = bc;
  const browser = { browsingContext: bc, contentPrincipal: principal, currentURI: { spec: 'https://example.test/login' } };
  const tab = {
    id: 'tab-0123456789abcdef0123456789abcdef',
    browser,
    display: { private: false, closing: false, unloading: false },
    crashed: false,
    closing: false,
    moving: false,
    recovering: false,
    lifecycleFrozen: false,
    lifecycleDiscarded: false,
    presented: true,
  };
  activeTab = tab;
  const ctx = vm.createContext({
    URL,
    ChromeUtils: {
      registerWindowActor: (name, spec) => { registeredActor = { name, spec }; },
    },
    DngIpc: { protocol: 3 },
    DngTabs: {
      isActive: t => t === activeTab,
      tabForBrowser: b => (b === tab.browser ? tab : null),
      documentId: () => docId,
    },
  });
  vm.runInContext(loginSource + '\nglobalThis.login = DngLogin;', ctx);
  ctx.login.install();
  return {
    ctx,
    tab,
    bc,
    wg,
    principal,
    actorCalls,
    setDocId: v => { docId = v; },
    setActiveTab: t => { activeTab = t; },
    setActorReply: fn => { actorReply = fn; },
  };
}

const s0 = makeLoginSetup();
assert.equal(registeredActor.name, 'DaliNiraLogin');
assert.equal(registeredActor.spec.allFrames, false);
assert.equal(registeredActor.spec.includeChrome, false);
assert.deepEqual(Array.from(registeredActor.spec.matches), ['https://*/*']);
assert.equal('parent' in registeredActor.spec, false);

// Fails closed before login-fill-v1 is negotiated and scrubs credentials immediately.
{
  const msg = { documentId: '42', origin: 'https://example.test', username: 'alice', password: 'secret' };
  await assert.rejects(s0.ctx.login.fill(s0.tab, msg), /invalid-argument/);
  assert.equal('username' in msg, false);
  assert.equal('password' in msg, false);
  assert.equal(s0.actorCalls.length, 0);
}

// Negotiate feature and verify happy path + scrubbing + no credential echo.
s0.ctx.login.negotiate(['login-fill-v1']);
{
  const msg = { documentId: '42', origin: 'https://example.test', username: 'alice', password: 'secret' };
  const res = await s0.ctx.login.fill(s0.tab, msg);
  assert.deepEqual({ ...res }, { documentId: '42', filled: true });
  assert.equal('username' in msg, false);
  assert.equal('password' in msg, false);
  assert.equal(JSON.stringify(res).includes('secret'), false);
  assert.equal(s0.actorCalls.length, 1);
  assert.deepEqual(s0.actorCalls[0], {
    documentId: '42',
    origin: 'https://example.test',
    username: 'alice',
    password: 'secret',
  });
}

// Reject bad origins, credentials, or protocol.
for (const bad of [
  { documentId: '42', origin: 'http://example.test', username: 'alice', password: 'secret' },
  { documentId: '42', origin: 'https://example.test/login', username: 'alice', password: 'secret' },
  { documentId: '42', origin: 'https://example.test:443', username: 'alice', password: 'secret' },
  { documentId: '42', origin: 'https://user@example.test', username: 'alice', password: 'secret' },
  { documentId: '42', origin: 'https://example.test', username: '', password: 'secret' },
  { documentId: '42', origin: 'https://example.test', username: 'alice', password: '' },
]) {
  const s = makeLoginSetup();
  s.ctx.login.negotiate(['login-fill-v1']);
  const msg = { ...bad };
  await assert.rejects(s.ctx.login.fill(s.tab, msg), /invalid-argument/);
  assert.equal('username' in msg, false);
  assert.equal('password' in msg, false);
  assert.equal(s.actorCalls.length, 0);
}

// Reject stale document, cross-origin principal, private browsing, inactive tab, sandboxed context.
for (const mutate of [
  s => s.setDocId('43'),
  s => { s.principal.originNoSuffix = 'https://other.test'; },
  s => { s.principal.originAttributes.privateBrowsingId = 1; },
  s => { s.tab.display.private = true; },
  s => s.setActiveTab(null),
  s => { s.tab.presented = false; },
  s => { s.tab.lifecycleFrozen = true; },
  s => { s.bc.sandboxFlags = 1; },
  s => { s.bc.top = {}; },
]) {
  const s = makeLoginSetup();
  s.ctx.login.negotiate(['login-fill-v1']);
  mutate(s);
  const msg = { documentId: '42', origin: 'https://example.test', username: 'alice', password: 'secret' };
  await assert.rejects(s.ctx.login.fill(s.tab, msg), /stale-document/);
  assert.equal('username' in msg, false);
  assert.equal('password' in msg, false);
  assert.equal(s.actorCalls.length, 0);
}

// Reject TOCTOU document change during actor query.
{
  const s = makeLoginSetup();
  s.ctx.login.negotiate(['login-fill-v1']);
  s.setActorReply(async () => {
    s.setDocId('99');
    return { ok: true };
  });
  const msg = { documentId: '42', origin: 'https://example.test', username: 'alice', password: 'secret' };
  await assert.rejects(s.ctx.login.fill(s.tab, msg), /stale-document/);
  assert.equal('username' in msg, false);
  assert.equal('password' in msg, false);
}

const menu = readFileSync(new URL('../browser_window_menus.cpp', import.meta.url), 'utf8');
assert.match(menu, /EngineCapability::PasswordAutofill/);
assert.match(menu, /connect\s*\(\s*fillPassword\s*,\s*&QAction::triggered\s*,\s*this\s*,\s*&BrowserWindow::fillCurrentPageFromVault\s*\)/);
console.log('PASS: login-fill-v1 host boundary, origin/document/private/sandbox enforcement, and credential scrubbing verified');
