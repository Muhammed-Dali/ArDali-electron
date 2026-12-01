// Host-boundary unit check; actor results are mocked. Rendering is covered by
// browser-gecko-audio-live-contained, not by this test.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';
const source=readFileSync(new URL('../../resources/gecko-host/chrome/content/page-operations.js',import.meta.url),'utf8');
let forwarded;
const wg={documentURI:{spec:'https://www.youtube.com/watch?v=fixture'},
  documentPrincipal:{isContentPrincipal:true,isSystemPrincipal:false,schemeIs:s=>['http','https'].includes(s)},
  getActor:()=>({sendQuery:async(name,data)=>{
    forwarded=data;
    return {documentId:'document-1',value:{ok:true,enabled:true,mediaCount:0,sampleRates:[]}};
  }})};
const browser={browsingContext:{currentWindowGlobal:wg}};
const tab={browser};
const context=vm.createContext({DngKeys:{testInput:false},DngPageTools:{enabled:false},
  DngTabs:{tabForBrowser:b=>b===browser?tab:null,documentId:()=> 'document-1'}});
vm.runInContext(source+'\nglobalThis.api=DngPageOperations;',context);
context.api.negotiate(['page-operations-v1','audio-effects-v1']);
const message={operation:'audio-parameters',documentId:'document-1',arguments:{}};
assert.equal((await context.api.command(tab,message)).value.ok,true);
assert.equal('localMediaUrl' in forwarded,false);
const local='http://127.0.0.1:8080/0123456789abcdef0123456789abcdef/player';
wg.documentURI.spec=local;
assert.equal((await context.api.command(tab,{...message,localMediaUrl:local})).value.ok,true);
assert.equal(forwarded.localMediaUrl,local);
for(const bad of [local+'?foreign=1',local.replace('8080','8081'),'file:///etc/passwd'])
  await assert.rejects(context.api.command(tab,{...message,localMediaUrl:bad}),/invalid-argument/);
await assert.rejects(context.api.command(tab,{...message,documentId:'stale',localMediaUrl:local}),/stale-document/);
console.log('PASS: production audio dispatch without a local grant, exact grant forwarding, and malformed/foreign/stale grant refusal (mock actor)');

// Exercise the actual configuration validator at the new document-start
// boundary; only the Gecko transport/shared-data service is mocked.
const audioSource=readFileSync(new URL('../../resources/gecko-host/chrome/content/DaliNiraAudio.sys.mjs',import.meta.url),'utf8');
const validator=vm.runInNewContext(audioSource.slice(audioSource.indexOf('function record('),
  audioSource.indexOf('// What the shared graph')).replace('export function configuration','function configuration')+'\nconfiguration;');
const shared=new Map();let flushes=0;
context.ChromeUtils={importESModule:path=>{
  assert.equal(path,'chrome://dng/content/DaliNiraAudio.sys.mjs');return {configuration:validator};
}};
context.Services={ppmm:{sharedData:{set:(k,v)=>shared.set(k,v),delete:k=>shared.delete(k),flush:()=>++flushes}}};
const config={enabled:true,forceRefresh:true,outputPreampDb:-24,bands:Array(32).fill(0),eqActive:false,
  bassDb:0,midDb:0,trebleDb:0,toneActive:false,stereoExpanderPercent:100,balance:0,spatialActive:false,
  reverb:{enabled:false,roomSizeMs:100,damping:0.5,wetDryDb:-12,hfRatio:0.5,inputGainDb:0},
  compressor:{enabled:false,thresholdDb:-24,ratio:2,attackMs:10,releaseMs:100,makeupDb:0,kneeDb:0},
  limiter:{enabled:false,ceilingDb:0,releaseMs:100,lookaheadMs:0,gainDb:0},
  bassEnhancer:{enabled:false,frequencyHz:80,gainDb:0,harmonicsPercent:0,width:1,mixPercent:0,deep:false},
  autoGain:{enabled:false,targetDbfs:-12,maxGainDb:0,speed:'medium',preset:''},
  policyMode:'balanced',panelVisible:false,activeSubpanel:''};
assert.equal(context.api.newTabAudioBootstrap,null);
browser.browsingContext.id=123;
context.api.configureAudio(tab,{config,localMediaUrl:local});
assert.equal(shared.get('DaliNiraAudio:123').localMediaUrl,local);
assert.equal(context.api.newTabAudioBootstrap.localMediaUrl,'');
assert.equal(JSON.stringify(context.api.newTabAudioBootstrap.config),JSON.stringify(config));
assert.equal(flushes,1);
for(const bootstrap of [{config:{...config,source:'untrusted source'},localMediaUrl:''},
  {config,localMediaUrl:local+'?foreign=1'},{config,localMediaUrl:'file:///etc/passwd'}])
  assert.throws(()=>context.api.configureAudio(tab,bootstrap),/invalid-argument/);
assert.equal(flushes,1);
browser.browsingContext.id=456;
context.api.configureAudio(tab,{config:{...config,enabled:false},localMediaUrl:''});
assert.equal(shared.has('DaliNiraAudio:123'),false);
assert.equal(context.api.newTabAudioBootstrap.config.enabled,false);
context.api.negotiate(['page-operations-v1']);
assert.equal(context.api.newTabAudioBootstrap,null);
console.log('PASS: validated pre-load settings, capability-free new-tab inheritance, stale-context cleanup and feature-off refusal');
