// Unit evidence for the host's one-use navigation confirmation. No browser,
// page script, profile or sandbox is started by this test.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';

const source = readFileSync(new URL('../../resources/gecko-host/chrome/content/core.js', import.meta.url), 'utf8');
const start = source.indexOf('  const confirmedNavigations =');
const end = source.indexOf('\n  function randomId()', start);
assert(start > 0 && end > start);
let now = 0;
const browser = { browsingContext: { currentWindowGlobal: {} } };
let tab = { browser };
let document = 'document-1';
const context = vm.createContext({
  ChromeUtils: { generateQI: () => () => {} },
  DngTabs: { tabForBrowser: b => b === browser ? tab : null, documentId: () => document },
  performance: { now: () => now },
});
vm.runInContext('let enabled = true;\n' + source.slice(start, end) +
  '\nglobalThis.api = { confirmNavigation, retireNavigation, navigationPrompts };', context);
const { confirmNavigation, retireNavigation, navigationPrompts } = context.api;
const browsingContext = { top: browser.browsingContext };
browser.browsingContext.embedderElement = browser;
const check = () => navigationPrompts.asyncBeforeUnloadCheck(browsingContext);

assert.equal(await check(), false, 'no confirmation must refuse');
confirmNavigation(tab);
assert.equal(await check(), true, 'current confirmed document may navigate');
assert.equal(await check(), false, 'confirmation is consumed once');
confirmNavigation(tab);
retireNavigation(tab);
assert.equal(await check(), false, 'new intent retires the old grant');
confirmNavigation(tab);
document = 'document-2';
assert.equal(await check(), false, 'document changes revoke confirmation');
confirmNavigation(tab);
browser.browsingContext.currentWindowGlobal = {};
assert.equal(await check(), false, 'WindowGlobal replacement revokes confirmation');
confirmNavigation(tab);
tab = { browser };
assert.equal(await check(), false, 'tab replacement revokes confirmation');
confirmNavigation(tab);
now += 3001;
assert.equal(await check(), false, 'expired confirmation refuses');
confirmNavigation(tab);
vm.runInContext('enabled = false', context);
assert.equal(await check(), false, 'negotiation loss refuses');
assert.throws(() => confirmNavigation(tab));
console.log('PASS: unconfirmed, reused, retired, stale, replaced, expired and disabled navigation confirmations refuse; one current confirmed navigation permits');
