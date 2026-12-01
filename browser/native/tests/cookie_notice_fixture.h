#pragma once
#include <QByteArray>

// Same deterministic fixture for all three engines. It does not auto-consent.
inline QByteArray cookieNoticeFixture() {
  return R"HTML(<!doctype html><meta charset=utf-8>
<meta http-equiv="Content-Security-Policy" content="default-src 'self'; script-src 'nonce-test'; style-src 'none'">
<title>Cookie fixture</title>
<button id=cart>Shopping cart</button><input id=login aria-label=Login>
<div id=payment>Payment controls</div><div id=age>Age verification</div>
<div id=cookie-banner>Ordinary site dialog with a cookie-like ID</div>
<div id=onetrust-consent-sdk><div id=onetrust-banner-sdk>
<button id=onetrust-reject-all-handler>Reject optional</button><button id=onetrust-accept-btn-handler>Accept</button>
</div><div class="onetrust-pc-dark-filter ot-hide" hidden></div></div>
<template id=late><div class="cc-window cc-banner"><div class=cc-compliance>
<button class=cc-deny>Reject</button><button class=cc-allow>Accept</button></div></div></template>
<script nonce=test>
let consentClicks=0;document.cookie='essential=kept; path=/';
document.addEventListener('click',e=>{if(e.target.matches('#onetrust-reject-all-handler,#onetrust-accept-btn-handler,.cc-deny,.cc-allow'))++consentClicks});
setTimeout(()=>document.body.append(document.getElementById('late').content.cloneNode(true)),250);
addEventListener('hashchange',()=>{
 const modal=location.hash==='#modal',root=document.getElementById('onetrust-banner-sdk'),overlay=document.querySelector('.onetrust-pc-dark-filter');
 root.setAttribute('aria-modal',String(modal));overlay.className='onetrust-pc-dark-filter'+(modal?'':' ot-hide');overlay.hidden=!modal;
});
setInterval(()=>{
 const display=s=>{const el=document.querySelector(s);return el?getComputedStyle(el).display[0]:'-'};
 const cart=document.getElementById('cart'),r=cart.getBoundingClientRect();
 const usable=['#cart','#login','#payment','#age','#cookie-banner'].every(s=>display(s)!=='n');
 document.title='cookie:'+display('#onetrust-banner-sdk')+display('.cc-window')+':'+usable+':'+consentClicks+':'+
  (document.elementFromPoint(r.x+r.width/2,r.y+r.height/2)===cart)+':'+document.cookie;
},100);
</script>)HTML";
}
