// Mock DOM/actor behavioral tests only; these do not validate Gecko APIs.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import vm from 'node:vm';
import { selectLoginForm } from '../../resources/gecko-host/chrome/content/DaliNiraLoginPolicy.sys.mjs';
const origin = 'https://example.test';
function fixture() {
  const form = { action: origin + '/login', method:'post', target:'' };
  const input = type => ({ localName:'input', type, form, isConnected:true, disabled:false, readOnly:false,
    autocomplete:'', value:'', matches:()=>false, hasAttribute:()=>false, getBoundingClientRect:()=>({width:50,height:20}), getClientRects:()=>[1] });
  const username = input('text'), password = input('password');
  form.elements = [username,password];
  const doc = { forms:[form], querySelector:()=>null, documentURI:origin+'/page', sandboxFlags:0, sandboxFlagsAsString:null,
    nodePrincipal:{ isContentPrincipal:true, isNullPrincipal:false, isSystemPrincipal:false,
      originNoSuffix:origin, originAttributes:{privateBrowsingId:0}, schemeIs:s=>s==='https' },
    defaultView:{getComputedStyle:node=>node.style||({display:'block',visibility:'visible',opacity:'1'})} };
  return {doc,form,username,password,input};
}
let f=fixture(); assert.ok(selectLoginForm(f.doc,origin));
// Hidden fields never take part in the selection (github.com/login carries a
// hidden honeypot text input next to #login_field) and are never returned.
for (const extra of [
  f=>({...f.input('text'), hidden:true}),
  f=>({...f.input('text'), parentElement:{hidden:false, inert:false, style:{display:'none',visibility:'visible',opacity:'1'}}}),
  f=>({...f.input('email'), style:{display:'block',visibility:'hidden',opacity:'1'}}),
  f=>({...f.input('text'), getBoundingClientRect:()=>({width:0,height:0})}),
  f=>({...f.input('text'), isConnected:false}),
  f=>({...f.input('password'), style:{display:'none',visibility:'visible',opacity:'1'}}),
  f=>({...f.input('password'), hidden:true}),
  f=>({...f.input('password'), style:{display:'block',visibility:'visible',opacity:'0'}}),
]) {
  for (const position of ['before', 'after']) {
    f=fixture(); const decoy=extra(f);
    if (position==='before') f.form.elements.unshift(decoy); else f.form.elements.push(decoy);
    const selected=selectLoginForm(f.doc,origin);
    assert.ok(selected, `hidden decoy (${position}) must be ignored`);
    assert.equal(selected.username,f.username); assert.equal(selected.password,f.password);
    assert.notEqual(selected.username,decoy); assert.notEqual(selected.password,decoy);
  }
}
// A hidden password form elsewhere on the page is not a candidate.
f=fixture(); { const other={action:origin+'/other',method:'post',target:''};
  other.elements=[{...f.input('text'),form:other},{...f.input('password'),form:other,hidden:true}];
  f.doc.forms.push(other); }
assert.equal(selectLoginForm(f.doc,origin)?.password,f.password);
// Both real fields must be visible themselves: a visible honeypot cannot stand in.
f=fixture(); f.username.hidden=true; f.form.elements.push({...f.input('text'),hidden:true});
assert.equal(selectLoginForm(f.doc,origin),null);
for (const mutate of [
  f=>f.form.action='https://other.test/', f=>f.form.action='http://example.test/', f=>f.doc.querySelector=()=>({}), f=>f.form.method='get', f=>f.form.target='_blank',
  f=>f.form.elements.push({localName:'button',hasAttribute:a=>a==='formaction'}),
  f=>f.password.hasAttribute=a=>a==='formmethod', f=>f.username.hasAttribute=a=>a==='formtarget',
  f=>f.password.disabled=true, f=>f.password.matches=()=>true,
  f=>f.password.parentElement={hidden:true}, f=>f.password.readOnly=true, f=>f.password.isConnected=false,
  f=>f.password.autocomplete='new-password', f=>f.username.autocomplete='one-time-code',
  f=>f.doc.defaultView.getComputedStyle=()=>({display:'none',visibility:'visible',opacity:'1'}),
  f=>f.form.elements.push({...f.password}), f=>f.form.elements.push({...f.username}),
  f=>f.doc.forms.push({elements:[{...f.password}]}),
  // A second visible password form elsewhere stays ambiguous.
  f=>{ const other={action:origin+'/other',method:'post',target:''};
       other.elements=[{...f.input('text'),form:other},{...f.input('password'),form:other}]; f.doc.forms.push(other); },
  // Visible extra fields still count, even when read-only or disabled.
  f=>f.form.elements.push({...f.username,readOnly:true}), f=>f.form.elements.push({...f.password,disabled:true}),
  f=>f.form.elements.push(f.input('email')),
  f=>f.username.disabled=true, f=>f.username.readOnly=true, f=>f.username.hidden=true,
  f=>f.username.style={display:'none',visibility:'visible',opacity:'1'},
  f=>f.password.style={display:'block',visibility:'collapse',opacity:'1'},
  f=>{ f.username.form={}; }
]) { f=fixture(); mutate(f); assert.equal(selectLoginForm(f.doc,origin),null); }
const actorSource = readFileSync(new URL('../../resources/gecko-host/chrome/content/DaliNiraLoginChild.sys.mjs',import.meta.url),'utf8')
  .replace(/^import .*\n/, '').replace('export class ', 'class ');
const context=vm.createContext({selectLoginForm,URL,JSWindowActorChild:class {}});
vm.runInContext(actorSource+'\nglobalThis.Actor=DaliNiraLoginChild;',context);
function actorFixture() {
  const f=fixture(), actor=new context.Actor();
  actor.manager={isCurrentGlobal:true,innerWindowId:42};
  actor.browsingContext={}; actor.browsingContext.top=actor.browsingContext;
  actor.contentWindow={document:f.doc};
  return {...f,actor};
}
const message={name:'Login:Fill',data:{documentId:'42',origin,username:'alice',password:'secret'}};
f=actorFixture(); assert.equal(f.actor.receiveMessage(message).ok,true);
assert.equal(f.username.value,'alice'); assert.equal(f.password.value,'secret');
for (const mutate of [
 f=>f.actor.manager.isCurrentGlobal=false, f=>f.actor.manager.innerWindowId=43,
 f=>f.actor.browsingContext.top={}, f=>f.doc.sandboxFlags=1, f=>delete f.doc.sandboxFlags,
 f=>{delete f.doc.sandboxFlags; f.actor.browsingContext.sandboxFlags=1;},
 f=>{f.doc.sandboxFlags=0; f.actor.browsingContext.sandboxFlags=1;},
 f=>f.doc.sandboxFlagsAsString='allow-scripts', f=>{f.doc.sandboxFlagsAsString='allow-forms'; delete f.doc.sandboxFlags; f.actor.browsingContext.sandboxFlags=0;},
 f=>f.doc.sandboxFlagsAsString=0, f=>f.doc.sandboxFlagsAsString={},
 f=>Object.defineProperty(f.doc,'sandboxFlagsAsString',{get(){throw new Error('x');}}),
 f=>f.doc.visibilityState='hidden',
 f=>f.doc.nodePrincipal.isNullPrincipal=true, f=>f.doc.nodePrincipal.originAttributes.privateBrowsingId=1,
 f=>delete f.doc.nodePrincipal.originAttributes.privateBrowsingId, f=>delete f.doc.nodePrincipal.originAttributes, f=>f.doc.nodePrincipal.originNoSuffix='https://other.test',
 f=>f.form.action='https://other.test/'
]) { f=actorFixture(); mutate(f); assert.equal(f.actor.receiveMessage(message).ok,false); assert.equal(f.password.value,''); }
f=actorFixture(); delete f.doc.sandboxFlags; f.actor.browsingContext.sandboxFlags=0;
assert.equal(f.actor.receiveMessage(message).ok,true);
assert.equal(f.username.value,'alice'); assert.equal(f.password.value,'secret');
// Only null means unsandboxed; '' (fully sandboxed) and undefined (absent) fail closed.
for (const [value, allowed] of [[null, true], ['', false], [undefined, false]]) {
  f=actorFixture(); f.doc.sandboxFlagsAsString=value; assert.equal(f.actor.receiveMessage(message).ok,allowed);
  assert.equal(f.password.value,allowed?'secret':'');
  f=actorFixture(); delete f.doc.sandboxFlags; f.actor.browsingContext.sandboxFlags=0; f.doc.sandboxFlagsAsString=value;
  assert.equal(f.actor.receiveMessage(message).ok,allowed);
  assert.equal(f.password.value,allowed?'secret':'');
}
f=actorFixture(); delete f.doc.sandboxFlagsAsString; assert.equal(f.actor.receiveMessage(message).ok,false);
assert.equal(f.password.value,'');
f=actorFixture(); Object.defineProperty(f.username, 'value', {set:()=>{f.form.action='https://other.test/';}});
assert.equal(f.actor.receiveMessage(message).ok,false); assert.equal(f.password.value,'');
f=actorFixture(); assert.equal(f.actor.receiveMessage({...message,data:{...message.data,script:'bad'}}).ok,false);
for (const bad of ['https://example.test/', 'https://example.test:443', 'https://example.test/path',
  'https://user@example.test', 'http://example.test']) {
  f=actorFixture(); f.doc.nodePrincipal.originNoSuffix=bad;
  assert.equal(f.actor.receiveMessage({...message,data:{...message.data,origin:bad}}).ok,false);
  assert.equal(f.password.value,'');
}
console.log('PASS: conservative selection and actor document/origin/sandbox rejection (mock DOM; actor unregistered)');
