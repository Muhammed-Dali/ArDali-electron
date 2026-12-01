/* Trusted named-page controller; no public privileged URL command. */
'use strict';
const DngNewTab=(()=>{
 const URI='about:dalinira-newtab',PUBLIC='dalinira://newtab/',FEATURE='internal-document-v1';
 const documents=new Map(),operations=new Map(),bundles=new Map();let enabled=false,epoch=0,cacheBytes=0;
 const maxBundle=16*1024*1024,maxCache=32*1024*1024;
 const BG_SOURCES=['builtin','dalinira-prism','dalinira-aurora-wave','dalinira-obsidian','abstract-ribbons','abstract-geo','abstract-waves','abstract-mesh','space-eclipse','space-nebula','space-ringed','space-galaxy','nature-mountains','nature-forest','nature-lake','nature-waterfall','photo-storm-sky','photo-golden-dunes','photo-ocean-horizon','photo-alpine-dawn','gradient-violet','gradient-aurora','gradient-ocean','gradient-sunset','gradient-emerald-night','gradient-rose-gold','solid-indigo','solid-magenta','solid-teal','solid-ember','solid-sky','solid-slate','minimal-paper','minimal-mist','minimal-charcoal','minimal-horizon','custom','custom-color'];
 const visual={theme:['plain','flow'],appTheme:['system','light','dark'],resolvedAppTheme:['light','dark'],activeThemeId:'themeid',backgroundSource:'bgsource',customColor:'hexcolor',backgroundFit:['cover','contain','center'],backgroundVisible:'boolean',searchVisible:'boolean',clock:'boolean',date:'boolean',shortcuts:'boolean',shortcutRows:[1,2],dim:[0,80],frequentPanelOpacity:[0,100],frequentIconOpacity:[0,100],clockStyle:['classic','digital','flip','minimal','modern-analog','neon','wall'],clockPosition:['auto','center','top-left','top-right','bottom-left','bottom-right'],clockFormat:['auto','12','24'],showDownloadsCard:'boolean',showBookmarksWidget:'boolean',showRecentWidget:'boolean',showSleepingWidget:'boolean',widgetOrder:'widgetorder',widgetSize:['compact','medium','large'],widgetPosition:['bottom','left','right']};
 const WIDGET_IDS=['downloads','bookmarks','recent','sleeping'];
 const validWidgetOrder=s=>{if(typeof s!=='string')return false;const parts=s.split(',');return parts.length===WIDGET_IDS.length&&WIDGET_IDS.every(k=>parts.includes(k));};
 const hexColor=s=>typeof s==='string'&&/^#[0-9a-fA-F]{6}$/.test(s);
 const themeId=s=>typeof s==='string'&&/^[a-z0-9-]{1,48}$/.test(s);
 const galleryId=s=>typeof s==='string'&&/^user-[a-f0-9]{12}$/.test(s);
 const validBgSource=s=>typeof s==='string'&&(BG_SOURCES.includes(s)||galleryId(s));
 // Statistics shown on the cards and the custom background's availability: data only.
 const count=n=>Number.isSafeInteger(n)&&n>=0;
 const cardsValid=c=>exact(c,['downloads'])&&count(c.downloads);
 const widgetLinkValid=l=>(exact(l,['id','name','url'])||(exact(l,['id','name','url','icon'])&&icon(l.icon)))&&id(l.id)&&text(l.name,240)&&text(l.url,2048)&&url(l.url);
 const widgetsValid=w=>exact(w,['sleepingTabs','bookmarks','recent'])&&count(w.sleepingTabs)&&Array.isArray(w.bookmarks)&&w.bookmarks.length<=5&&w.bookmarks.every(widgetLinkValid)&&Array.isArray(w.recent)&&w.recent.length<=5&&w.recent.every(widgetLinkValid);
 const galleryItemValid=g=>exact(g,['id','name'])&&galleryId(g.id)&&text(g.name,192);
 const backgroundValid=b=>(exact(b,['custom','allowed','status'])||(exact(b,['custom','allowed','status','gallery'])&&Array.isArray(b.gallery)&&b.gallery.length<=12&&b.gallery.every(galleryItemValid)))&&typeof b.custom==='boolean'&&typeof b.allowed==='boolean'&&text(b.status,720);
 const themeEntryValid=(t,withDefault)=>exact(t,withDefault?['id','name','category','isDefault','custom','accent','accentSecondary','background','text','card','border','gradientStart','gradientEnd']:['id','name','category','accent','accentSecondary','background','text','card','border','gradientStart','gradientEnd','custom'])&&themeId(t.id)&&text(t.name,192)&&['classic','colorful','gradient','custom'].includes(t.category)&&typeof t.custom==='boolean'&&(!withDefault||typeof t.isDefault==='boolean')&&hexColor(t.accent)&&hexColor(t.accentSecondary)&&hexColor(t.background)&&hexColor(t.text)&&hexColor(t.card)&&hexColor(t.border)&&hexColor(t.gradientStart)&&hexColor(t.gradientEnd);
 const themesValid=t=>exact(t,['active','custom'])&&themeEntryValid(t.active,true)&&Array.isArray(t.custom)&&t.custom.length<=24&&t.custom.every(c=>themeEntryValid(c,false));
 const exact=(o,keys)=>o&&typeof o==='object'&&!Array.isArray(o)&&Object.keys(o).length===keys.length&&Object.keys(o).every(k=>keys.includes(k));
 const unicode=s=>{for(let i=0;i<s.length;i++){const c=s.charCodeAt(i);if(c>=0xd800&&c<=0xdbff){const next=s.charCodeAt(++i);if(!(next>=0xdc00&&next<=0xdfff))return false;}else if(c>=0xdc00&&c<=0xdfff)return false;}return true;};
 const text=(s,max)=>typeof s==='string'&&unicode(s)&&new TextEncoder().encode(s).length<=max&&!/[\u0000-\u001f\u007f]/.test(s);
 const url=s=>{try{const u=Services.io.newURI(s);return ['http','https'].includes(u.scheme)&&!u.userPass;}catch(e){return false;}};
 const id=s=>typeof s==='string'&&/^[a-zA-Z0-9_-]{1,64}$/.test(s);
 // A small PNG re-encoded by native from DaliNira's favicon cache; nothing else is an icon.
 const icon=s=>typeof s==='string'&&s.length<=8192&&/^data:image\/png;base64,[A-Za-z0-9+/]+={0,2}$/.test(s);
 const suggestionTypes=['site','search','search-history','tab','bookmark','frequent','history','remote'];
 const query=s=>text(s,1024)&&s.length<=256&&!!s.trim();
 function rowValid(r){return (exact(r,['text','url','type','removable'])||(exact(r,['text','url','type','removable','icon'])&&icon(r.icon)&&!['remote','search','search-history'].includes(r.type)))&&text(r.text,1024)&&r.text.length<=256&&text(r.url,2048)&&url(r.url)&&suggestionTypes.includes(r.type)&&typeof r.removable==='boolean';}
 function validVisual(key,value){const rule=visual[key];if(rule==='boolean')return typeof value==='boolean';if(rule==='hexcolor')return hexColor(value);if(rule==='themeid')return themeId(value);if(rule==='bgsource')return validBgSource(value);if(rule==='widgetorder')return validWidgetOrder(value);return Array.isArray(rule)&&typeof rule[0]==='number'?Number.isInteger(value)&&value>=rule[0]&&value<=rule[1]:Array.isArray(rule)&&rule.includes(value);}
 function itemValid(p){if(!p||typeof p!=='object'||Array.isArray(p))return false;const keys=Object.keys(p);if(!keys.every(k=>['id','name','url','icon','pinned'].includes(k))||!('id' in p)||!('name' in p)||!('url' in p))return false;if('icon' in p&&!icon(p.icon))return false;if('pinned' in p&&typeof p.pinned!=='boolean')return false;return id(p.id)&&text(p.name,720)&&text(p.url,2048)&&url(p.url);}
 function stateValid(s){const baseKeys=['revision','providerId','providerLabel','placeholder','providers','items','visual','source','suggestions','suggestionsAllowed','removeLabel','cards','background'];const keysOk=exact(s,baseKeys)||(exact(s,[...baseKeys,'widgets'])&&widgetsValid(s.widgets))||(exact(s,[...baseKeys,'widgets','themes'])&&widgetsValid(s.widgets)&&themesValid(s.themes));return keysOk&&cardsValid(s.cards)&&backgroundValid(s.background)&&(s.visual?.backgroundSource!=='custom'||s.background.custom)&&(!galleryId(s.visual?.backgroundSource)||(Array.isArray(s.background.gallery)&&s.background.gallery.some(g=>g.id===s.visual.backgroundSource)))&&typeof s.suggestions==='boolean'&&typeof s.suggestionsAllowed==='boolean'&&(s.suggestionsAllowed||!s.suggestions)&&text(s.removeLabel,720)&&Number.isSafeInteger(s.revision)&&s.revision>0&&text(s.providerId,180)&&text(s.providerLabel,180)&&text(s.placeholder,512)&&Array.isArray(s.providers)&&s.providers.length<=32&&s.providers.every(p=>exact(p,['id','label'])&&text(p.id,180)&&text(p.label,180))&&Array.isArray(s.items)&&s.items.length<=10&&s.items.every(itemValid)&&['frequent','bookmarks','custom'].includes(s.source)&&exact(s.visual,Object.keys(visual))&&Object.entries(s.visual).every(([k,v])=>validVisual(k,v));}
 function invalidate(tab,allowReady=false){const p=documents.get(tab.id);if(p){p.epoch=++epoch;p.authority=false;p.allowPresent=false;p.allowReady=allowReady;p.actions.clear();}}
 function bound(p,wg){return p&&!p.retired&&!p.tab.crashed&&wg&&p.wg===wg&&wg.browsingContext===p.tab.browser.browsingContext&&wg.browsingContext.top===wg.browsingContext&&wg.browsingContext.currentWindowGlobal===wg&&wg.documentURI.spec===URI&&!wg.documentPrincipal.isSystemPrincipal&&wg.documentPrincipal.isContentPrincipal&&wg.documentPrincipal.equals(p.principal);}
 function current(tab){const p=documents.get(tab.id);return p?.ready&&bound(p,tab.browser.browsingContext?.currentWindowGlobal)?p:null;}
 async function readBundle(bundleId){
  if(!/^[0-9a-f]{32}$/.test(bundleId))throw Error('invalid-bundle');
  const root=Services.env.get('DNG_NEW_TAB_ROOT');
  if(!root||!PathUtils.isAbsolute(root))throw Error('invalid-bundle-root');
  const dir=Cc['@mozilla.org/file/local;1'].createInstance(Ci.nsIFile);dir.initWithPath(root);
  const canonical=dir.clone();canonical.normalize();if(canonical.path!==root||dir.isSymlink())throw Error('invalid-bundle-root');
  const ds=await IOUtils.stat(root,{followSymlinks:false});if(ds.type!=='directory'||(ds.permissions&0o777)!==0o700)throw Error('invalid-bundle-root');
  const path=PathUtils.join(root,bundleId+'.json'),file=dir.clone();file.append(bundleId+'.json');
  if(file.isSymlink())throw Error('invalid-bundle');
  const info=await IOUtils.stat(path,{followSymlinks:false});if(info.type!=='regular'||info.size>maxBundle||(info.permissions&0o777)!==0o600)throw Error('invalid-bundle');
  const cached=bundles.get(bundleId);if(cached){if(cached.size!==info.size||cached.modified!==info.lastModified)throw Error('immutable-bundle-changed');return cached.markup;}
  const raw=await IOUtils.read(path,{maxBytes:maxBundle+1});if(raw.length!==info.size)throw Error('invalid-bundle');
  const data=JSON.parse(new TextDecoder('utf-8',{fatal:true}).decode(raw));
  if(!exact(data,['version','html','sha256'])||data.version!==1||typeof data.html!=='string'||typeof data.sha256!=='string'||!/^([0-9a-f]{64})$/.test(data.sha256)||/<\s*(script|iframe|object|embed|base)\b/i.test(data.html))throw Error('invalid-bundle');
  const bytes=new TextEncoder().encode(data.html),hash=Cc['@mozilla.org/security/hash;1'].createInstance(Ci.nsICryptoHash);hash.init(hash.SHA256);hash.update(bytes,bytes.length);
  if([...hash.finish(false)].map(c=>c.charCodeAt(0).toString(16).padStart(2,'0')).join('')!==data.sha256)throw Error('invalid-bundle');
  const parsed=new DOMParser().parseFromString(data.html,'text/html');
  if(!parsed.nodePrincipal.isNullPrincipal||parsed.nodePrincipal.isSystemPrincipal||parsed.querySelector('script,iframe,object,embed,base,link,meta[http-equiv]'))throw Error('invalid-bundle');
  for(const element of parsed.querySelectorAll('*'))for(const attribute of element.attributes){
   const name=attribute.name.toLowerCase(),value=attribute.value;
   if(name.startsWith('on')||['srcdoc','action','formaction'].includes(name)||(name==='src'&&value&&!value.startsWith('data:image/'))||(name==='href'&&value&&!value.startsWith('#')))throw Error('invalid-bundle');
  }
  if(cacheBytes+bytes.length>maxCache)throw Error('bundle-cache-limit');
  cacheBytes+=bytes.length;bundles.set(bundleId,{markup:data.html,size:info.size,modified:info.lastModified});return data.html;
 }
 function report(tab){const p=current(tab);return p?{url:PUBLIC,internalPage:'newtab',internalInstance:p.instance,internalRevision:p.state.revision}:{};}
 async function command(msg){
  const response={command:msg.type,requestId:msg.requestId,tabId:msg.tabId,documentId:msg.documentId};
  let restore=null;
  try{
   if(!enabled||DngIpc.protocol!==3||msg.protocol!==3||!id(msg.requestId))throw Error('internal-feature-required');
   const schemas={load_internal_page:['page','bundleId','state'],internal_state:['instance','state'],internal_suggestions:['instance','id','query','rows'],commit_internal_action:['instance','actionId','revision','effect'],retire_internal:['instance']};
   const fields=schemas[msg.type];if(!fields||Object.keys(msg).some(k=>!['type','protocol','requestId','sessionId','commandSequence','tabId','documentId',...fields].includes(k)))throw Error('invalid-argument');
   const tab=DngTabs.tabs.get(msg.tabId);if(!tab||typeof msg.documentId!=='string'||!msg.documentId||DngTabs.documentId(tab)!==msg.documentId)throw Error('stale-document');
   if(tab.crashed)throw Error('recovery-required');
   if(msg.type==='load_internal_page'){
    if(msg.page!=='newtab'||!stateValid(msg.state))throw Error('invalid-argument');
    const browser=tab.browser,wg=browser.browsingContext.currentWindowGlobal;
    for(const [key,value] of operations)if(value.tab===tab){value.cancelled=true;operations.delete(key);}
    invalidate(tab);const oldBinding=documents.get(tab.id);if(oldBinding)restore={binding:oldBinding,epoch:oldBinding.epoch};const op={tab};operations.set(msg.requestId,op);
    let markup;try{
     markup=await readBundle(msg.bundleId);const available=await Promise.race([wg.getActor('DaliNiraNewTab').sendQuery('NewTab:Availability',{}),sleep(3000).then(()=>null)]);if(available?.available!==true)throw Error('actor-unavailable');
     if(DngTabs.tabs.get(tab.id)!==tab||tab.browser!==browser||browser.browsingContext.currentWindowGlobal!==wg||op.cancelled)throw Error('stale-document');
     const unloadBinding=documents.get(tab.id),unloadEpoch=unloadBinding?.epoch;
     if(!(await DngCore.permitUnload(tab)))throw Error('beforeunload-navigation-blocked');
     if(documents.get(tab.id)!==unloadBinding||unloadBinding?.epoch!==unloadEpoch||op.cancelled)throw Error('stale-document');
    }finally{if(operations.get(msg.requestId)===op)operations.delete(msg.requestId);else throw Error('cancelled');}
    const old=documents.get(tab.id);const bytes=new TextEncoder().encode(markup).length;

    documents.set(tab.id,{tab,markup,bytes,state:msg.state,epoch:++epoch,allowReady:true,ready:false,actions:new Map(),oldWG:wg,retired:false});
    // The New Tab shown again with new markup (a new background) keeps one history entry.
    const options=systemLoadOptions();if(wg?.documentURI?.spec===URI)options.loadFlags=(options.loadFlags||0)|Ci.nsIWebNavigation.LOAD_FLAGS_REPLACE_HISTORY;
    browser.loadURI(Services.io.newURI(URI),options);
    const loading=documents.get(tab.id);setTimeout(()=>{if(documents.get(tab.id)===loading&&!loading.ready&&!tab.crashed&&DngTabs.tabs.has(tab.id))ipcTabSend(tab,'load-error',{error:'internal-initialization-failed',url:URI});},5000);
   }else{
    const p=current(tab);if(!p||msg.instance!==p.instance)throw Error('stale-document');
    if(msg.type==='retire_internal'){p.retired=true;invalidate(tab);}
    else if(msg.type==='internal_state'){
     if(!stateValid(msg.state)||msg.state.revision<=p.state.revision)throw Error('stale-state');
     p.state=msg.state;p.actions.clear();if(!p.state.suggestions)p.suggestions=null;p.wg.getActor('DaliNiraNewTab').sendAsyncMessage('NewTab:State',{instance:p.instance,state:p.state});ipcReportState(pageState(tab.browser),tab);
    }else if(msg.type==='internal_suggestions'){
     // Rows for the page's latest request only, while suggestions are on.
     if(p.state.suggestions!==true||!Number.isSafeInteger(msg.id)||msg.id!==p.lastSuggestId||!query(msg.query)||!Array.isArray(msg.rows)||msg.rows.length>12||!msg.rows.every(rowValid))throw Error('invalid-argument');
     p.suggestions={id:msg.id,query:msg.query,rows:msg.rows};
     p.wg.getActor('DaliNiraNewTab').sendAsyncMessage('NewTab:Suggestions',{instance:p.instance,id:msg.id,query:msg.query,rows:msg.rows});
    }else{
     response.instance=msg.instance;response.actionId=msg.actionId;response.revision=msg.revision;
     const action=p.actions.get(msg.actionId);p.actions.delete(msg.actionId);
     if(!p.authority||!action||msg.revision!==p.state.revision||!DngTabs.isActive(tab)||Date.now()-action.time>3000)throw Error('stale-action');
      if(exact(msg.effect,['kind','url'])&&msg.effect.kind==='navigate'&&['search','speed-dial','suggestion','widget-open'].includes(action.data.kind)){
       const u=Services.io.newURI(msg.effect.url);if(!['http','https'].includes(u.scheme)||u.userPass)throw Error('url-rejected');
       const unloadEpoch=p.epoch;
       if(!(await DngCore.permitUnload(tab)))throw Error('beforeunload-navigation-blocked');
       if(current(tab)!==p||p.epoch!==unloadEpoch||!p.authority||!DngTabs.isActive(tab)||msg.revision!==p.state.revision)throw Error('stale-action');
       invalidate(tab);tab.lastUrl=u.spec;tab.browser.loadURI(u,systemLoadOptions());
      }else if(!(exact(msg.effect,['kind'])&&msg.effect.kind==='preference'&&['visual','provider','source','shortcut-add','shortcut-edit','shortcut-remove','shortcut-pin','shortcut-reorder','suggestions','suggestion-remove','site-remove','sites-restore','background','reset-defaults','open-home-settings','recent-clear','theme-select','custom-theme-save','custom-theme-delete'].includes(action.data.kind)))throw Error('invalid-effect');
    }
   }
   DngIpc.send('ack',response);
  }catch(e){if(restore&&documents.get(restore.binding.tab.id)===restore.binding&&restore.binding.epoch===restore.epoch&&restore.binding.ready&&bound(restore.binding,restore.binding.tab.browser.browsingContext.currentWindowGlobal))restore.binding.authority=true;DngIpc.send('error',{...response,code:String(e.message||'internal-failure').slice(0,80)});}
 }
 function receive(actor,msg){
  const wg=actor.manager,bc=wg.browsingContext,tab=DngTabs.tabForBrowser(bc.top.embedderElement),p=tab&&documents.get(tab.id);
  if(!enabled||!p||p.retired||tab.crashed||bc!==bc.top||bc!==tab.browser.browsingContext||bc.currentWindowGlobal!==wg||wg.documentURI.spec!==URI||wg.documentPrincipal.isSystemPrincipal||!wg.documentPrincipal.isContentPrincipal)return {ok:false};
  if(msg.name==='NewTab:Ready'){
   if(!p.allowReady||p.oldWG===wg||!exact(msg.data,[]))return {ok:false};
   const priv=!!tab.display?.private;if(priv!==!!bc.usePrivateBrowsing)return {ok:false};
   const expected=Services.scriptSecurityManager.createContentPrincipal(Services.io.newURI(URI),{privateBrowsingId:priv?1:0});if(!wg.documentPrincipal.equals(expected))return {ok:false};
   p.allowReady=false;p.allowPresent=true;p.lastProposal=0;p.wg=wg;p.principal=wg.documentPrincipal;p.instance=Services.uuid.generateUUID().toString().replace(/[{}-]/g,'');p.actions.clear();
   return {ok:true,markup:p.markup,state:p.state,instance:p.instance,draft:p.draft||'',activation:p.activation||0};
  }
  if(!bound(p,wg))return {ok:false};
  if(msg.name==='NewTab:Draft'&&p.ready&&p.authority&&DngTabs.isActive(tab)&&exact(msg.data,['draft'])&&text(msg.data.draft,4096)){p.draft=msg.data.draft;return {ok:true};}
  if(msg.name==='NewTab:Presented'&&p.allowPresent&&exact(msg.data,['instance'])&&msg.data.instance===p.instance){p.allowPresent=false;p.ready=true;p.authority=true;tab.lastUrl=URI;ipcReportState(pageState(tab.browser),tab);return {ok:true};}
  if(msg.name==='NewTab:Suggest'){
   // Its own rate limit and sequence: typing never delays or blocks an action.
   // A read-only query: it depends on the live suggestions switch, not on the
   // state revision (a state refresh while typing must not drop it).
   const d=msg.data;
   if(!p.ready||!p.authority||!DngTabs.isActive(tab)||p.state.suggestions!==true||!exact(d,['instance','activation','revision','id','query'])||d.instance!==p.instance||d.activation!==(p.activation||0)||!Number.isSafeInteger(d.revision)||!Number.isSafeInteger(d.id)||d.id<=(p.lastSuggestId||0)||!query(d.query)||Date.now()-(p.lastSuggest||0)<40)return {ok:false};
   p.lastSuggestId=d.id;p.lastSuggest=Date.now();p.suggestions=null;
   ipcTabSend(tab,'internal-action',{documentId:DngTabs.documentId(tab),instance:p.instance,revision:p.state.revision,actionId:Services.uuid.generateUUID().toString().replace(/[{}-]/g,''),action:{kind:'suggest',id:d.id,query:d.query}});
   return {ok:true};
  }
  if(msg.name!=='NewTab:Action'||!p.ready||!p.authority||!DngTabs.isActive(tab)||!exact(msg.data,['instance','revision','action','activation','sequence'])||msg.data.instance!==p.instance||msg.data.activation!==(p.activation||0)||msg.data.revision!==p.state.revision||!Number.isSafeInteger(msg.data.sequence)||msg.data.sequence<=p.lastProposal||Date.now()-(p.lastAction||0)<80)return {ok:false};
  const a=msg.data.action;let valid=false;
  if(exact(a,['kind','query'])&&a.kind==='search')valid=text(a.query,4096)&&!!a.query.trim();
  if(exact(a,['kind','itemId'])&&a.kind==='speed-dial')valid=id(a.itemId)&&p.state.items.some(i=>i.id===a.itemId);
  if(exact(a,['kind','value'])&&a.kind==='provider')valid=p.state.providers.some(i=>i.id===a.value);
  if(exact(a,['kind','key','value'])&&a.kind==='visual')valid=a.key!=='resolvedAppTheme'&&a.key!=='activeThemeId'&&validVisual(a.key,a.value);
  if(exact(a,['kind','themeId'])&&a.kind==='theme-select')valid=themeId(a.themeId);
  if(exact(a,['kind','themeId'])&&a.kind==='custom-theme-delete')valid=themeId(a.themeId)&&a.themeId.startsWith('custom-');
  if(exact(a,['kind','id','name','accent','accentSecondary','background','text','card','border','gradientStart','gradientEnd'])&&a.kind==='custom-theme-save'){
   valid=(a.id===''||(themeId(a.id)&&a.id.startsWith('custom-')))&&text(a.name,192)&&!!a.name.trim()&&hexColor(a.accent)&&hexColor(a.accentSecondary)&&hexColor(a.background)&&hexColor(a.text)&&hexColor(a.card)&&hexColor(a.border)&&hexColor(a.gradientStart)&&hexColor(a.gradientEnd);
  }
  if(exact(a,['kind','value'])&&a.kind==='source')valid=['frequent','bookmarks','custom'].includes(a.value);
  if((exact(a,['kind','name','url'])&&a.kind==='shortcut-add')||(exact(a,['kind','itemId','name','url'])&&a.kind==='shortcut-edit')){
   valid=p.state.source==='custom'&&text(a.name,720)&&!!a.name.trim()&&text(a.url,2048)&&url(a.url)&&(a.kind==='shortcut-add'||p.state.items.some(i=>i.id===a.itemId));
  }
  if(exact(a,['kind','itemId'])&&a.kind==='shortcut-remove')valid=p.state.source==='custom'&&p.state.items.some(i=>i.id===a.itemId);
  if(exact(a,['kind','itemId'])&&a.kind==='shortcut-pin')valid=p.state.items.some(i=>i.id===a.itemId);
  if(exact(a,['kind','fromIndex','toIndex'])&&a.kind==='shortcut-reorder')valid=Number.isInteger(a.fromIndex)&&Number.isInteger(a.toIndex)&&a.fromIndex>=0&&a.toIndex>=0&&a.fromIndex<p.state.items.length&&a.toIndex<p.state.items.length&&a.fromIndex!==a.toIndex;
  if(exact(a,['kind','widget','itemId'])&&a.kind==='widget-open'&&['bookmarks','recent'].includes(a.widget)&&p.state.widgets)valid=p.state.widgets[a.widget].some(i=>i.id===a.itemId);
  if(exact(a,['kind'])&&(a.kind==='reset-defaults'||a.kind==='open-home-settings'||a.kind==='recent-clear'))valid=true;
  // A frequent site is hidden, a bookmarks-bar card is removed from the bar: never a custom shortcut.
  if(exact(a,['kind','itemId'])&&a.kind==='site-remove')valid=['frequent','bookmarks'].includes(p.state.source)&&p.state.items.some(i=>i.id===a.itemId);
  if(exact(a,['kind'])&&a.kind==='sites-restore')valid=p.state.source==='frequent';
  if(exact(a,['kind','op'])&&a.kind==='background')valid=p.state.background.allowed===true&&(a.op==='pick'||a.op==='pick-gallery'||(a.op==='remove'&&p.state.background.custom===true));
  if(exact(a,['kind','op','imageId'])&&a.kind==='background')valid=p.state.background.allowed===true&&['replace-gallery','remove-gallery'].includes(a.op)&&galleryId(a.imageId)&&Array.isArray(p.state.background.gallery)&&p.state.background.gallery.some(g=>g.id===a.imageId);
  if(exact(a,['kind','key','value'])&&a.kind==='visual'&&a.key==='backgroundSource'&&a.value==='custom')valid=valid&&p.state.background.custom===true;
  if(exact(a,['kind','key','value'])&&a.kind==='visual'&&a.key==='backgroundSource'&&galleryId(a.value))valid=valid&&Array.isArray(p.state.background.gallery)&&p.state.background.gallery.some(g=>g.id===a.value);
  if(exact(a,['kind','value'])&&a.kind==='suggestions')valid=typeof a.value==='boolean'&&p.state.suggestionsAllowed===true;
  if(exact(a,['kind','id','index'])&&(a.kind==='suggestion'||a.kind==='suggestion-remove')){
   const row=p.suggestions&&p.suggestions.id===a.id&&Number.isInteger(a.index)&&a.index>=0?p.suggestions.rows[a.index]:null;
   valid=p.state.suggestions===true&&!!row&&(a.kind==='suggestion'||row.removable===true);
   // The rows change once one is removed: no further choice until native resends them.
   if(valid&&a.kind==='suggestion-remove')p.suggestions=null;
  }
  if(!valid)return {ok:false};
  p.lastProposal=msg.data.sequence;p.lastAction=Date.now();if(p.actions.size>=8)return {ok:false};
  const actionId=Services.uuid.generateUUID().toString().replace(/[{}-]/g,'');p.actions.set(actionId,{data:a,time:Date.now()});
  ipcTabSend(tab,'internal-action',{documentId:DngTabs.documentId(tab),instance:p.instance,revision:p.state.revision,actionId,action:a});return {ok:true};
 }
 function install(){
  ChromeUtils.importESModule('chrome://dng/content/NewTabAbout.sys.mjs').installNewTabAbout();
  Services.ppmm.loadProcessScript('chrome://dng/content/newtab-bootstrap.js',true);
  ChromeUtils.registerWindowActor('DaliNiraNewTab',{safeForUntrustedWebProcess:true,remoteTypes:['web'],allFrames:false,includeChrome:false,messageManagerGroups:['browsers'],parent:{esModuleURI:'chrome://dng/content/DaliNiraNewTabParent.sys.mjs'},child:{esModuleURI:'chrome://dng/content/DaliNiraNewTabChild.sys.mjs',events:{DOMContentLoaded:{capture:true},pageshow:{capture:true},click:{capture:true},keydown:{capture:true},input:{capture:true},change:{capture:true},pointerdown:{capture:true},pointermove:{capture:true},pointerup:{capture:true},pointercancel:{capture:true}}}});
 }
 // An internal-page operation of the tab is in flight (a tab move waits for it).
 function busy(tab){for(const op of operations.values())if(op.tab===tab)return true;return false;}
 return {install,receive,command,report,stateValid,busy,feature:FEATURE,
  async testOperation(tab,operation){
   const p=current(tab);if(Services.env.get('DNG_TEST_INPUT')!=='1'||!p||!['inspect','inspect-layout','inspect-clock-matrix','render','security','focus-search','focus-first-site','focus-theme','focus-customize','focus-close-customize','focus-add','focus-shortcut-name','focus-shortcut-url','focus-shortcut-cancel','focus-last-more','focus-shortcut-edit','focus-shortcut-remove','inspect-parity','focus-suggestions-category','focus-suggestions-toggle','focus-first-suggestion-remove','forge-suggest','forge-suggestion-index','forge-toggle-string','forge-toggle-on','inspect-customize','focus-provider-Google','focus-provider-DuckDuckGo','focus-provider-Startpage','focus-provider-Mojeek','focus-cards-category','focus-topsites-category','focus-background-category','focus-blocked-card-toggle','focus-blocked-mode','focus-icon-slider','focus-bookmarks-source','focus-frequent-source','focus-downloads-card-toggle','focus-panel-slider','focus-first-more','focus-background-upload','focus-restore-sites'].includes(operation))throw Error('invalid-test-operation');
   if(operation==='security')return {runtime:await runtimeFacts(),graphics:gfxFacts()};
   if(operation==='render'){
    const bitmap=await p.wg.drawSnapshot(null,1,'white');const canvas=document.createElementNS(XHTML_NS,'canvas');canvas.width=bitmap.width;canvas.height=bitmap.height;canvas.getContext('2d').drawImage(bitmap,0,0);const blob=await new Promise(resolve=>canvas.toBlob(resolve,'image/png'));await IOUtils.write(PathUtils.join(Services.env.get('DNG_NEW_TAB_ROOT'),'newtab-render.png'),new Uint8Array(await blob.arrayBuffer()));return {width:bitmap.width,height:bitmap.height};
   }
   const facts=await p.wg.getActor('DaliNiraNewTab').sendQuery('NewTab:Test',{operation});
   if(operation==='inspect'){
    const cooldown=Math.max(0,80-(Date.now()-(p.lastAction||0)));
    const bound=current(tab)===p&&p.ready&&p.authority&&DngTabs.isActive(tab)&&facts.actorInstance===p.instance&&facts.actorRevision===p.state.revision&&facts.actorActivation===(p.activation||0);
    return {...facts,actionReady:bound&&cooldown===0,actionBindingReady:bound,actionCooldownRemainingMs:cooldown};
   }
   return facts;
  },negotiate(features){enabled=features?.includes(FEATURE)===true;if(enabled){try{install();}catch(e){enabled=false;dump('NewTab installation failed: '+e+'\n');}}},
  activation(){for(const p of documents.values()){p.actions.clear();p.epoch=++epoch;p.activation=(p.activation||0)+1;if(!Number.isSafeInteger(p.activation)){p.retired=true;continue;}if(p.ready&&bound(p,p.wg))p.wg.getActor('DaliNiraNewTab').sendAsyncMessage('NewTab:Activation',{instance:p.instance,activation:p.activation});}},
  intent(tab,type){for(const [key,value] of operations)if(value.tab===tab){value.cancelled=true;operations.delete(key);}invalidate(tab,['back','forward','reload','recover_tab'].includes(type));},
  cancel(requestId){const op=operations.get(requestId);if(op){op.cancelled=true;operations.delete(requestId);epoch++;}},
  retire(tab){const p=documents.get(tab.id);if(p){documents.delete(tab.id);}epoch++;},
  resume(tab){const p=current(tab);if(p)p.authority=true;},
  revokeView(tab){const p=documents.get(tab.id);if(p){p.retired=true;invalidate(tab);}}
 };
})();
window.DngNewTab=DngNewTab;
