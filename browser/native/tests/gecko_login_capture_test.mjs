// Mock DOM/actor behavioral tests for DaliNiraLoginCaptureChild only; these
// do not validate Gecko APIs (focus manager flags are stubbed).
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';
import { selectLoginForm } from '../../resources/gecko-host/chrome/content/DaliNiraLoginPolicy.sys.mjs';

const origin = 'https://github.example';
const FM = { FLAG_BYMOUSE: 0x1000, FLAG_BYKEY: 0x2000, FLAG_BYMOVEFOCUS: 0x4000, FLAG_BYTOUCH: 0x200000,
  FLAG_BYJS: 0x400000, FLAG_BYLONGPRESS: 0x800000 };
let focusMethod = 0;
const Services = { focus: { getLastFocusMethod: () => focusMethod } };
const source = readFileSync(new URL('../../resources/gecko-host/chrome/content/DaliNiraLoginCaptureChild.sys.mjs', import.meta.url), 'utf8')
  .replace(/^import .*\n/, '').replace('export class ', 'class ');
const context = vm.createContext({ selectLoginForm, URL, Services, Ci: { nsIFocusManager: FM },
  JSWindowActorChild: class {} });
vm.runInContext(source + '\nglobalThis.Actor=DaliNiraLoginCaptureChild;', context);

// github.com/login shape: #login_field (autofocus), hidden honeypot text input,
// #password, and a submit input.
function fixture() {
  const form = { action: origin + '/session', method: 'post', target: '' };
  const input = (type, extra = {}) => ({ localName: 'input', type, form, isConnected: true, disabled: false,
    readOnly: false, autocomplete: '', value: '', hidden: false, matches: () => false, hasAttribute: () => false,
    getBoundingClientRect: () => ({ width: 200, height: 32, right: 300, top: 100 }), getClientRects: () => [1],
    closest: () => null, ...extra });
  const username = input('text', { autocomplete: 'username', id: 'login_field' });
  const honeypot = input('text', { hidden: true, name: 'required_field_be6f' });
  const password = input('password', { autocomplete: 'current-password', id: 'password' });
  const submit = input('submit');
  submit.closest = sel => (sel.includes('input[type="submit"]') ? submit : null);
  form.elements = [username, honeypot, password, submit];
  const doc = { forms: [form], querySelector: () => null, documentURI: origin + '/login', sandboxFlags: 0,
    sandboxFlagsAsString: null, visibilityState: 'visible',
    nodePrincipal: { isContentPrincipal: true, isNullPrincipal: false, isSystemPrincipal: false,
      originNoSuffix: origin, originAttributes: { privateBrowsingId: 0 }, schemeIs: s => s === 'https' },
    defaultView: { getComputedStyle: () => ({ display: 'block', visibility: 'visible', opacity: '1' }) },
    querySelectorAll: () => [username, honeypot, password, submit] };
  const actor = new context.Actor();
  actor.manager = { isCurrentGlobal: true, innerWindowId: 7 };
  actor.browsingContext = { sandboxFlags: 0 }; actor.browsingContext.top = actor.browsingContext;
  actor.contentWindow = { document: doc, devicePixelRatio: 1 };
  const sent = [];
  actor.sendAsyncMessage = (name, data) => sent.push({ name, data: { ...data } });
  return { form, doc, username, honeypot, password, submit, actor, sent };
}
const focusMessages = sent => sent.filter(m => m.name === 'LoginCapture:FieldFocus');
const shown = sent => focusMessages(sent).filter(m => m.data.focused === true);

// Page arrival: form detected, but no field focus is reported.
let f = fixture();
f.actor.handleEvent({ type: 'DOMContentLoaded' });
assert.deepEqual(f.sent.map(m => m.name), ['LoginCapture:FormDetected']);
assert.equal(f.sent[0].data.origin, origin);
assert.equal(f.sent[0].data.documentId, '7');

// Autofocus (no user focus method) and script focus() never show the key.
for (const method of [0, FM.FLAG_BYJS, FM.FLAG_BYJS | FM.FLAG_BYKEY]) {
  f = fixture(); focusMethod = method;
  f.actor.handleEvent({ type: 'focusin', target: f.username, isTrusted: true });
  assert.equal(shown(f.sent).length, 0, `focus method ${method} must not show the key`);
}

// User-caused focus (mouse, keyboard navigation, touch) shows the key.
for (const method of [FM.FLAG_BYMOUSE, FM.FLAG_BYKEY | FM.FLAG_BYMOVEFOCUS, FM.FLAG_BYTOUCH]) {
  f = fixture(); focusMethod = method;
  f.actor.handleEvent({ type: 'focusin', target: f.password, isTrusted: true });
  assert.equal(shown(f.sent).length, 1);
}

// Clicking the already focused (autofocused) username field reports it.
f = fixture(); focusMethod = 0;
f.actor.handleEvent({ type: 'focusin', target: f.username, isTrusted: true });
f.actor.handleEvent({ type: 'click', target: f.username, isTrusted: true });
assert.equal(shown(f.sent).length, 1);
assert.deepEqual({ ...shown(f.sent)[0].data }, { documentId: '7', origin, focused: true, x: 300, y: 116, height: 32 });
assert.ok(f.sent.some(m => m.name === 'LoginCapture:FormDetected'));
// ... and the password field.
f = fixture();
f.actor.handleEvent({ type: 'click', target: f.password, isTrusted: true });
assert.equal(shown(f.sent).length, 1);
// Synthetic page clicks show nothing.
f = fixture();
f.actor.handleEvent({ type: 'click', target: f.username, isTrusted: false });
assert.equal(f.sent.length, 0);
// The hidden honeypot is never a login field.
f = fixture();
f.actor.handleEvent({ type: 'click', target: f.honeypot, isTrusted: true });
assert.equal(shown(f.sent).length, 0);
// A different text field clears a shown key.
f = fixture();
f.actor.handleEvent({ type: 'click', target: f.username, isTrusted: true });
const other = { ...f.username, id: 'search' };
f.actor.handleEvent({ type: 'click', target: other, isTrusted: true });
assert.deepEqual(focusMessages(f.sent).map(m => m.data.focused), [true, false]);
// No key on an ineligible document.
for (const mutate of [f => { f.doc.nodePrincipal.originAttributes.privateBrowsingId = 1; },
  f => { f.actor.browsingContext.top = {}; }, f => { f.doc.sandboxFlagsAsString = ''; },
  f => { f.form.action = 'https://other.example/session'; }]) {
  f = fixture(); mutate(f);
  f.actor.handleEvent({ type: 'click', target: f.username, isTrusted: true });
  assert.equal(shown(f.sent).length, 0);
}

// Submit input clicks still capture (save prompt only after a submit action).
f = fixture();
f.username.value = 'octo@example.test'; f.password.value = 'fixture-secret';
f.actor.handleEvent({ type: 'click', target: f.submit, isTrusted: true });
const submitted = f.sent.filter(m => m.name === 'LoginCapture:Submitted');
assert.equal(submitted.length, 1);
assert.equal(submitted[0].data.username, 'octo@example.test');
assert.equal(shown(f.sent).length, 0);
// A click on the filled username field never captures.
f = fixture();
f.username.value = 'octo@example.test'; f.password.value = 'fixture-secret';
f.actor.handleEvent({ type: 'click', target: f.username, isTrusted: true });
assert.equal(f.sent.filter(m => m.name === 'LoginCapture:Submitted').length, 0);
// The hidden honeypot value is never captured as the username.
f = fixture();
f.honeypot.value = 'bot-value'; f.username.value = 'octo@example.test'; f.password.value = 'fixture-secret';
f.actor.handleEvent({ type: 'submit', target: f.form, isTrusted: true });
assert.equal(f.sent.find(m => m.name === 'LoginCapture:Submitted')?.data.username, 'octo@example.test');
// Synthetic clicks and Enter keys never capture.
f = fixture();
f.username.value = 'octo@example.test'; f.password.value = 'fixture-secret';
f.actor.handleEvent({ type: 'click', target: f.submit, isTrusted: false });
f.actor.handleEvent({ type: 'keydown', key: 'Enter', target: f.password, isTrusted: false });
assert.equal(f.sent.length, 0);
console.log('PASS: login capture child reports field focus on user click/focus only (mock DOM; actor unregistered)');
