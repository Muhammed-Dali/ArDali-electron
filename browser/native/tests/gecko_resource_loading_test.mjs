// Executes the production observer with Gecko boundary doubles; no engine,
// profile, network access or public website is used.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import vm from 'node:vm';
let source = readFileSync(new URL('../../resources/gecko-host/chrome/content/network.js', import.meta.url), 'utf8');
if(process.argv.includes('--production')) {
  // Same test-hook removal as tools/package_gecko_host.py.
  source=source.replace(/^[ \t]*(?:\/\/|<!--)[ \t]*<dng-test-hooks>[\s\S]*?^[ \t]*(?:\/\/|<!--)[ \t]*<\/dng-test-hooks>[^\n]*\n/gm,'');
  assert(!source.includes('DngNetProbe'));
}
function harness({diagnostics=false, sendResult=true, webAppNavigation=false}={}) {
  const observers = new Map(), timers = new Map(), messages = [], logs = [];
  let serial = 0, timer = 0;
  const names = ['DOCUMENT','SUBDOCUMENT','SCRIPT','STYLESHEET','IMAGE','FONT','MEDIA','XMLHTTPREQUEST','PING','BEACON','FETCH','CSP_REPORT','OBJECT','WEBSOCKET'];
  const policy = Object.fromEntries(names.map((n, i) => ['TYPE_' + n, i + 1]));
  const uri = spec => { const u = new URL(spec); return {spec, schemeIs: s => s === u.protocol.slice(0,-1), userPass: u.username, host:u.hostname, filePath:u.pathname}; };
  const global = {innerWindowId: 1, documentURI: uri('https://fixture.invalid/app'), documentPrincipal:{originNoSuffix:'https://fixture.invalid'}};
  const bc = {currentWindowGlobal:global}; bc.top = bc;
  const browser = {browsingContext:bc}; bc.embedderElement = browser;
  const tab = {id:'tab-fixture', browser};
  const context = vm.createContext({
    ChromeUtils:{importESModule:()=>({DaliNiraExtensionPolicy:{isOwnRequest:()=>false}})},
    Ci:{nsIContentPolicy:policy}, Cr:{NS_BINDING_ABORTED:0x804b0002},
    Components:{isSuccessCode:s => s === 0}, BrowsingContext:{get:()=>null},
    Services:{uuid:{generateUUID:()=> (++serial).toString(16).padStart(32,'0')},
      io:{newURI:uri}, env:{get:()=>diagnostics?'1':''}, obs:{addObserver:(o,t)=>observers.set(t,o)}},
    DngTabs:{tabs:new Map([[tab.id,tab]]),tabForBrowser:b=>b===browser?tab:null},
    DngPrivacy:{enabled:false}, DngNetProbe:null,
    DngIpc:{send:(type,data)=>{messages.push({type,...data});return sendResult;}},
    setTimeout:fn=>{timers.set(++timer,fn);return timer;},clearTimeout:id=>timers.delete(id),
    dump:s=>logs.push(s),
  });
  vm.runInContext(source+'\nglobalThis.api = DngNetwork;',context);
  const api = context.api;
  const features = ['network-filter-v1', 'network-worker-v1'];
  if (webAppNavigation) features.push('web-app-navigation-v1');
  api.negotiate(features); api.install();
  function request(type='STYLESHEET', path='/assets/app.css', overrides={}) {
    const c = {URI:uri('https://fixture.invalid'+path), requestMethod:'GET',status:0,
      loadInfo:{browsingContext:bc, innerWindowID:1, externalContentPolicyType:policy['TYPE_'+type], ...overrides},
      suspended:0,cancelled:false, QueryInterface(){return this;},
      suspend(){this.suspended++;},resume(){this.suspended--;},cancel(s){this.cancelled=true;this.status=s;},
      redirectTo(target){this.redirect=target;}};
    observers.get('http-on-modify-request').observe(c,'http-on-modify-request');return c;
  }
  const tick = () => {const batch=[...timers]; for(const [id,fn] of batch) {if(timers.delete(id)) fn();}};
  const answer = (m,action='allow',redirectUrl='') => api.answer(m.type==='worker-network-request'?null:tab,{networkId:m.networkId,action,redirectUrl});
  return {api,request,answer,messages,timers,tab,bc,uri,observers,logs,tick};
}
// 160 simultaneous modern-page requests: the original implementation cancels
// resource 129 before the blocker has even evaluated it.
{
  const h=harness();
  const channels=Array.from({length:160},(_,i)=>h.request(i%3===0?'STYLESHEET':i%3===1?'SCRIPT':'FONT',`/burst/${i}`));
  assert.equal(channels.filter(c=>c.cancelled).length,0,'burst must wait for policy instead of dropping CSS/modules/fonts');
  assert.equal(h.messages.length,128,'at most 128 policy decisions in flight');
  assert.throws(()=>h.api.answer(h.tab,{networkId:(129).toString(16).padStart(32,'0'),action:'allow',redirectUrl:''}),/unknown-network-request/,
    'a queued channel cannot consume an answer before a policy request was sent');
  for(let i=0;i<h.messages.length;i++) h.answer(h.messages[i]);
  assert.equal(h.messages.length,160);
  assert(channels.every(c=>!c.cancelled && c.suspended===0));
  assert.equal(h.timers.size,0);
}


// Dynamically requested resources are each classified and judged, even if a
// cache/SW fallback or redirect reuses a URL. Never reuse an earlier allow.
{
  const h=harness();
  for(const [type,destination] of [['STYLESHEET','style'],['SCRIPT','script'],['FONT','font'],['FETCH','empty'],['IMAGE','image']]) {
    const first=h.request(type); h.answer(h.messages.at(-1));
    const again=h.request(type); const m=h.messages.at(-1);
    assert.equal(m.destination,destination); h.answer(m,'block');
    assert.equal(first.cancelled,false); assert.equal(again.cancelled,true);
  }
  const c=h.request('SCRIPT','/redirect'); const m=h.messages.at(-1);
  assert.throws(()=>h.answer(m,'redirect','http://fixture.invalid/downgrade'),/url-rejected/);
  h.answer(m,'redirect','https://fixture.invalid/module.mjs');
  assert.equal(c.redirect.spec,'https://fixture.invalid/module.mjs');
  assert.throws(()=>h.answer(m),/unknown-network-request/);
}
// Only a top-level content load with Gecko's transient activation gets the
// optional navigation marker. Legacy peers keep the original frame shape.
{
  const h = harness({webAppNavigation:true});
  const activated = {triggeringPrincipal:{isContentPrincipal:true}, hasValidUserGestureActivation:true};
  const frame = {top:h.bc, currentWindowGlobal:h.bc.currentWindowGlobal};
  for (const [type, loadInfo, expected] of [
    ['DOCUMENT', activated, true],
    ['DOCUMENT', {...activated, hasValidUserGestureActivation:false}, undefined],
    ['DOCUMENT', {...activated, triggeringPrincipal:{isSystemPrincipal:true}}, undefined],
    ['DOCUMENT', {...activated, browsingContext:frame}, undefined],
    ['SUBDOCUMENT', activated, undefined],
    ['SCRIPT', activated, undefined],
  ]) {
    h.request(type, '/target', loadInfo);
    const message = h.messages.at(-1);
    assert.equal(message.userNavigation, expected);
    h.answer(message, 'block');
  }
  const legacy = harness();
  legacy.request('DOCUMENT', '/target', activated);
  assert(!('userNavigation' in legacy.messages[0]));
  legacy.answer(legacy.messages[0]);
}
// Navigation invalidates both active and queued decisions. No stale queued
// resource is forwarded with the replacement document's authority.
{
  const h=harness();
  const channels=Array.from({length:160},()=>h.request());
  h.bc.currentWindowGlobal={...h.bc.currentWindowGlobal,innerWindowId:2};
  for(const m of h.messages) assert.throws(()=>h.answer(m),/stale-document/);
  assert.equal(h.messages.length,128);
  assert(channels.every(c=>c.cancelled && c.suspended===0));
  const stale=h.request(); assert(stale.cancelled);
}
// Total capacity remains bounded, and all requests fail closed on timeout,
// IPC loss or tab retirement, with balanced suspend/resume.
{
  const h=harness(); const channels=Array.from({length:513},()=>h.request());
  assert.equal(channels.filter(c=>c.cancelled).length,1);
  h.tick();
  assert(channels.every(c=>c.cancelled && c.suspended===0));
  assert.equal(h.timers.size,0);
}
{
  const h=harness(); const channels=Array.from({length:160},()=>h.request());
  h.api.retire(h.tab);
  assert.equal(h.messages.length,128,'retirement must not dispatch queued requests');
  assert(channels.every(c=>c.cancelled && c.suspended===0)); assert.equal(h.timers.size,0);
}
{
  const h=harness({sendResult:false}); const c=h.request();
  assert(c.cancelled && c.suspended===0); assert.equal(h.timers.size,0);
}
// Worker channels go through the same bounded policy queue, with their own
// native principal as owner. Unknown principals cannot bypass filtering.
{
  const h=harness();
  const channels=Array.from({length:160},()=>h.request('FETCH','/worker',{
    browsingContext:null, loadingPrincipal:{isContentPrincipal:true,originNoSuffix:'https://fixture.invalid'}}));
  for(let i=0;i<h.messages.length;i++) {assert.equal(h.messages[i].type,'worker-network-request');h.answer(h.messages[i]);}
  assert.equal(h.messages.length,160); assert(channels.every(c=>!c.cancelled && c.suspended===0));
  assert(h.request('FETCH','/unknown',{browsingContext:null}).cancelled);
}
// Diagnostic payloads cannot reveal URL credentials, paths, queries, hosts,
// arbitrary MIME strings, headers or response bodies. Cache/HTTP/stop outcomes
// remain visible through a session-local ordinal and fixed categories.
{
  const h=harness({diagnostics:true});
  const c=h.request('STYLESHEET','/private-account?token=secret'); h.answer(h.messages[0]);
  c.contentType='text/css'; c.responseStatus=404;
  for(const topic of ['http-on-examine-response','http-on-examine-cached-response','http-on-stop-request'])
    h.observers.get(topic).observe(c,topic);
  c.contentType='secret-user-value'; h.observers.get('http-on-examine-response').observe(c,'http-on-examine-response');
  h.tick();
  const log=h.logs.join('');
  assert(!/fixture|private-account|token|secret/.test(log));
  assert(log.includes('cached-response') && log.includes('404') && log.includes('text/css') && log.includes('other'));
  for(let i=0;i<200;i++) h.request('SCRIPT','/private');
  h.tick(); assert(h.logs.at(-1).includes('"dropped":'));
  assert(JSON.parse(h.logs.at(-1).slice('DNG-RESOURCE '.length)).events.length<=128);
}
{
  const h=harness(); const c=h.request(); h.answer(h.messages[0]); h.tick();
  assert.equal(h.logs.length,0,'diagnostics are off unless explicitly requested');
}
console.log('PASS: CSS/modules/fonts, burst/backpressure, repeat/cache policy, redirects, navigation, workers, limits/timeouts, retirement, IPC failure and private diagnostics (Gecko boundary doubles)');
