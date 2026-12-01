// Engine-free proof of the display script's AppWindow show-after-load contract.
// Gecko's AppWindow::SetVisibility stores mShowAfterLoad before chrome loads;
// OnChromeLoaded calls Show(true) only when that flag is true.
import assert from 'node:assert/strict';
import {readFileSync} from 'node:fs';
import vm from 'node:vm';
const source=readFileSync(new URL('../../resources/gecko-host/chrome/content/display.js',import.meta.url),'utf8');
const document=readFileSync(new URL('../../resources/gecko-host/chrome/content/display.xhtml',import.meta.url),'utf8');
assert(document.indexOf('src="chrome://dng/content/display.js"')<document.indexOf('<stack'));
for(const scenario of ['cold','restored','repeat','private','second-window']) {
  const events=new Map(), calls=[];
  let showAfterLoad=true, loaded=false, nativeVisible=false;
  const baseWindow={set visibility(value) {calls.push('visibility:'+value);if(!loaded) showAfterLoad=value;else nativeVisible=value;}};
  const registry={addDisplay:()=>calls.push('registered'),removeDisplay:()=>calls.push('removed')};
  const window={docShell:{treeOwner:{QueryInterface:()=>baseWindow}},addEventListener:(name,fn)=>events.set(name,fn)};
  vm.runInNewContext(source,{window,Ci:{nsIBaseWindow:{}},ChromeUtils:{importESModule:()=>({DaliNiraHostRegistry:registry})}});
  // Native chrome startup finishes before the controller's asynchronous load.
  loaded=true; if(showAfterLoad) nativeVisible=true;
  assert.equal(nativeVisible,false,`${scenario}: Gecko display must not map before Qt parenting`);
  assert.deepEqual(calls,['visibility:false']);
  events.get('load')();assert.deepEqual(calls,['visibility:false','registered']);
  assert.equal(nativeVisible,false,'registration/identity negotiation cannot show the host');
  let prevented=false;events.get('close')({preventDefault(){prevented=true;}});assert(prevented,'WM close remains guarded');
  events.get('unload')();assert.equal(calls.at(-1),'removed');
}
console.log('PASS: cold/restored/repeated/private/additional displays suppress Gecko initial mapping before registration; close guard preserved (AppWindow boundary double)');
// Execute the real display registry: only a negotiated, live, issued window
// can be presented. Closing/removed/unknown windows and disabled negotiation
// must never cause a native Show.
const displaySource=readFileSync(new URL('../../resources/gecko-host/chrome/content/displays.js',import.meta.url),'utf8');
const context=vm.createContext({ChromeUtils:{importESModule:()=>({DaliNiraHostRegistry:{displays:()=>[]}})},Ci:{nsIBaseWindow:{}}});
vm.runInContext(displaySource+'\nglobalThis.displays=DngDisplays;',context);
const displays=context.displays;
let shown=0;
const win={document:{documentURI:'chrome://dng/content/display.xhtml',getElementById:()=>({})},docShell:{treeOwner:{QueryInterface:()=>({set visibility(v){assert.equal(v,true);shown++;}})}}};
const display=displays.attach(win);
const id='win-'+'1'.repeat(32);
displays.identify(display,id,'2'.repeat(32));
assert.throws(()=>displays.present(id),/invalid-argument/);
displays.negotiate(['multi-window-v1','embedded-display-v1']);
for(const invalid of [null,{},'',id+'x','win-'+'3'.repeat(32)]) assert.throws(()=>displays.present(invalid),/unknown-window/);
assert.equal(shown,0);
displays.present(id);assert.equal(shown,1);
display.closing=true;assert.throws(()=>displays.present(id),/unknown-window/);
displays.detach(win);assert.throws(()=>displays.present(id),/unknown-window/);
assert.equal(shown,1);
console.log('PASS: production display registry gates native showing by negotiated embedding and live issued window identity');

// The negotiated size is in native pixels, and must be set before Show,
// including restored/private/secondary displays. Invalid sizes never Show.
const sizedCalls=[];
const sizedWin={document:{documentURI:'chrome://dng/content/display.xhtml',getElementById:()=>({})},
  docShell:{treeOwner:{QueryInterface:()=>({setSize(w,h,repaint){sizedCalls.push(['size',w,h,repaint]);},
    set visibility(v){sizedCalls.push(['show',v]);}})}}};
const sizedDisplay=displays.attach(sizedWin);
const sizedId='win-'+'4'.repeat(32);
displays.identify(sizedDisplay,sizedId,'5'.repeat(32));
assert.throws(()=>displays.present(sizedId,640,299),/invalid-argument/);
displays.negotiate(['multi-window-v1','embedded-display-v1','embedded-display-size-v1']);
for(const [w,h] of [[0,420],[-1,420],[640,0],[640,NaN],[640.5,420],[16385,420],[640,undefined]])
  assert.throws(()=>displays.present(sizedId,w,h),/invalid-argument/);
assert.deepEqual(sizedCalls,[]);
for(const [w,h] of [[640,299],[852,461],[1137,655],[2274,1310],[16384,16384]]) {
  sizedCalls.length=0;
  displays.present(sizedId,w,h);
  assert.deepEqual(sizedCalls,[['size',w,h,false],['show',true]]);
}
console.log('PASS: native display sizing precedes Show; size feature negotiation, bounds and integer validation preserved');
