// HTTP fixture contract tests only: Node does not enforce browser CSP/CORS,
// decode fonts, render CSS, run page modules, or implement a browser cache.
import assert from 'node:assert/strict';
import {existsSync} from 'node:fs';
import {startFixture} from './compatibility/fixture.mjs';
const fontPath='/usr/share/fonts/OTF/PowerlineSymbols.otf';
const fixture=await startFixture({fontPath:existsSync(fontPath)?fontPath:undefined});
try {
  const get=(path,options)=>fetch(fixture.base+path,options);
  for(const path of ['/app','/article','/dashboard']) {
    const r=await get(path);const html=await r.text();
    assert.equal(r.status,200);assert.match(r.headers.get('content-security-policy'),/script-src 'self'/);
    assert.equal((html.match(/href="\/burst\//g)||[]).length,160);
    assert.match(html,/type="module"/);
  }
  for(const path of ['/app.css','/dynamic.css',...Array.from({length:160},(_,i)=>`/burst/${i}.css`)]) {
    const r=await get(path);assert.equal(r.status,200);assert.equal(r.headers.get('content-type'),'text/css');await r.text();
  }
  const redirect=await get('/redirect.css',{redirect:'manual'});assert.equal(redirect.status,307);assert.equal(redirect.headers.get('location'),'/app.css');await redirect.text();
  const css=await get('/redirect.css');assert(css.url.endsWith('/app.css'));assert.match(await css.text(),/@font-face/);
  const cached=await get('/app.css',{headers:{'If-None-Match':'"fixture-v1"'}});assert.equal(cached.status,304);
  for(const path of ['/app.mjs','/shared.mjs','/dynamic.mjs','/sw.js']) {
    const r=await get(path);assert.equal(r.status,200);assert.equal(r.headers.get('content-type'),'text/javascript');assert((await r.text()).length>10);
  }
  assert.equal((await (await get('/data.json')).json()).label,'Dynamic module / fetch PASS');
  const font=await get('/font.otf');
  if(existsSync(fontPath)) {assert.equal(font.status,200);assert.equal(Buffer.from(await font.arrayBuffer()).subarray(0,4).toString(),'OTTO');}
  else {assert.equal(font.status,503);console.log('UNTESTED: font bytes (no optional local test font)');await font.text();}
  const allowed=await get('/cors-allowed');assert.equal(allowed.headers.get('access-control-allow-origin'),fixture.base);await allowed.text();
  const denied=await get('/cors-denied');assert.equal(denied.headers.get('access-control-allow-origin'),null);await denied.text();
  const wrong=await get('/wrong-mime.css');assert.equal(wrong.headers.get('content-type'),'text/plain');assert.equal(wrong.headers.get('x-content-type-options'),'nosniff');await wrong.text();
  const csp=await get('/csp-denied');assert(!csp.headers.get('content-security-policy').includes('unsafe-inline'));await csp.text();
  const missing=await get('/missing');assert.equal(missing.status,404);await missing.text();
  const nav=await get('/next');assert(nav.url.endsWith('/article'));await nav.text();
  console.log('PASS: loopback HTTP contracts for modern-page fixtures, CSS, module graph, dynamic resources, font transport, redirects, conditional cache, CSP/CORS headers, MIME and navigation');
} finally {await fixture.close();}
