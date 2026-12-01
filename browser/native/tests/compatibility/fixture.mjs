// Synthetic modern-site patterns. Loopback only, no proxying or public URLs.
import http from 'node:http';
import {readFileSync} from 'node:fs';
import {pathToFileURL} from 'node:url';
const csp="default-src 'self'; script-src 'self'; style-src 'self'; font-src 'self'; connect-src 'self'; worker-src 'self'; object-src 'none'; base-uri 'none'";
export async function startFixture({fontPath}={}) {
  const font=fontPath?readFileSync(fontPath):null;
  const server=http.createServer((req,res)=>{
    res.setHeader('X-Content-Type-Options','nosniff');
    res.setHeader('Content-Security-Policy',csp);
    const url=new URL(req.url,'http://127.0.0.1');
    const send=(status,mime,body,headers={})=>{res.writeHead(status,{'Content-Type':mime,...headers});res.end(body);};
    if(req.headers.host!==`127.0.0.1:${server.address().port}`) return send(403,'text/plain','Forbidden');
    if(['/','/app','/article','/dashboard'].includes(url.pathname)) {
      const burst=Array.from({length:160},(_,i)=>`<link rel="stylesheet" href="/burst/${i}.css">`).join('');
      return send(200,'text/html; charset=utf-8',`<!doctype html><html><head><meta charset="utf-8"><title>Local compatibility fixture</title><link rel="stylesheet" href="/redirect.css">${burst}<script type="module" src="/app.mjs"></script></head><body><nav><a href="/app">App</a> <a href="/article">Article</a> <a href="/dashboard">Dashboard</a></nav><main><h1>Local ${url.pathname.slice(1)||'index'} fixture</h1><p id="status">Loading modules</p><button id="load">Load dynamic resources</button><section id="cards">CSS grid / font / module fixture</section><a href="/next">Navigation test</a></main></body></html>`);
    }
    if(url.pathname==='/next') return send(302,'text/plain','',{'Location':'/article'});
    if(url.pathname==='/redirect.css') return send(307,'text/plain','',{'Location':'/app.css'});
    if(url.pathname==='/app.css') {
      if(req.headers['if-none-match']==='"fixture-v1"') return send(304,'text/css','',{'ETag':'"fixture-v1"'});
      return send(200,'text/css','@font-face{font-family:Fixture;src:url(/font.otf)} body{font-family:Fixture,system-ui;background:#eef2fa;color:#172033} main{max-width:60rem;margin:3rem auto} #cards{display:grid;grid-template-columns:repeat(3,1fr);padding:2rem;border:4px solid #287b55}',{'ETag':'"fixture-v1"','Cache-Control':'public, max-age=60'});
    }
    if(/^\/burst\/\d+\.css$/.test(url.pathname)) return send(200,'text/css',':root{--fixture-burst:1}');
    if(url.pathname==='/font.otf') return send(font?200:503,'font/otf',font||'Supply a local font with --font');
    if(url.pathname==='/app.mjs') return send(200,'text/javascript',`import {label} from '/shared.mjs';
      document.querySelector('#status').textContent=label;
      document.querySelector('#load').addEventListener('click',async()=>{
        const {activate}=await import('/dynamic.mjs'); await activate();
      });
      if('serviceWorker' in navigator) navigator.serviceWorker.register('/sw.js').catch(()=>{});`);
    if(url.pathname==='/shared.mjs') return send(200,'text/javascript',"export const label='Static module PASS';");
    if(url.pathname==='/dynamic.mjs') return send(200,'text/javascript',`export async function activate(){
      const data=await (await fetch('/data.json')).json();
      const css=document.createElement('link');css.rel='stylesheet';css.href='/dynamic.css';document.head.append(css);
      document.querySelector('#status').textContent=data.label;
      history.pushState({},'', '/dashboard?local=1');
    }`);
    if(url.pathname==='/dynamic.css') return send(200,'text/css','#status{color:#287b55;font-weight:bold}');
    if(url.pathname==='/data.json') return send(200,'application/json','{"label":"Dynamic module / fetch PASS"}');
    if(url.pathname==='/sw.js') return send(200,'text/javascript',`self.addEventListener('install',e=>self.skipWaiting());
      self.addEventListener('fetch',e=>{if(new URL(e.request.url).pathname==='/sw-data') e.respondWith(new Response('local worker response'));});`,{'Cache-Control':'no-store'});
    if(url.pathname==='/cors-allowed') return send(200,'application/json','{}',{'Access-Control-Allow-Origin':`http://127.0.0.1:${server.address().port}`});
    if(url.pathname==='/cors-denied') return send(200,'application/json','{}');
    if(url.pathname==='/wrong-mime.css') return send(200,'text/plain','body{color:red}');
    if(url.pathname==='/csp-denied') return send(200,'text/html','<script>document.body.textContent="CSP FAILED"</script>');
    return send(404,'text/plain','Missing fixture resource');
  });
  await new Promise((resolve,reject)=>{server.once('error',reject);server.listen(0,'127.0.0.1',resolve);});
  return {base:`http://127.0.0.1:${server.address().port}`,close:()=>new Promise(resolve=>{server.close(resolve);server.closeAllConnections();})};
}
if(process.argv[1] && import.meta.url===pathToFileURL(process.argv[1]).href) {
  const index=process.argv.indexOf('--font');
  const fixture=await startFixture({fontPath:index>=0?process.argv[index+1]:undefined});
  console.log(`Local fixture: ${fixture.base} (no browser is launched)`);
  for(const signal of ['SIGINT','SIGTERM']) process.once(signal,async()=>{await fixture.close();process.exit(0);});
}
