#!/usr/bin/env python3
"""Fixed hostile-content/native-source probes in a private host-app copy.

No arbitrary eval/test API is added to the production host. The copied app's
approved fixed script contains negative CSP probes; its actor is augmented only
with a fixed test collector to exercise actual native sender rejection.
"""
import base64,hashlib,json,os,pathlib,resource,shutil,subprocess,sys,tempfile,zipfile
from html.parser import HTMLParser


class FixtureDocument(HTMLParser):
    """Locate the inline script and CSP meta tag in the packaged fixture."""

    def __init__(self, document):
        super().__init__(convert_charrefs=False)
        self.line_offsets = [0]
        self.line_offsets.extend(i + 1 for i, char in enumerate(document) if char == '\n')
        self.script_start = None
        self.script_end = None
        self.csp = None
        self.feed(document)
        self.close()
        if self.script_end is None or self.csp is None:
            raise ValueError('expected one complete inline script and one CSP meta tag')

    def current_offset(self):
        line, column = self.getpos()
        return self.line_offsets[line - 1] + column

    def handle_starttag(self, tag, attrs):
        if tag == 'script':
            if self.script_start is not None or attrs:
                raise ValueError('expected exactly one script with no attributes')
            self.script_start = self.current_offset() + len(self.get_starttag_text())
        elif tag == 'meta' and any(
            name == 'http-equiv' and value and value.lower() == 'content-security-policy'
            for name, value in attrs
        ):
            contents = [value for name, value in attrs if name == 'content']
            if self.csp is not None or len(contents) != 1 or not contents[0]:
                raise ValueError('expected exactly one CSP policy')
            self.csp = self.current_offset(), self.get_starttag_text(), contents[0]

    def handle_endtag(self, tag):
        if tag == 'script':
            if self.script_start is None or self.script_end is not None:
                raise ValueError('unexpected script end tag')
            self.script_end = self.current_offset()

    def handle_startendtag(self, tag, attrs):
        if tag == 'script':
            raise ValueError('expected an inline script body')
        self.handle_starttag(tag, attrs)


def script_hash(script):
    return "'sha256-" + base64.b64encode(hashlib.sha256(script.encode('utf-8')).digest()).decode('ascii') + "'"


def instrument_document(document, probe):
    fixture = FixtureDocument(document)
    start, end = fixture.script_start, fixture.script_end
    script = document[start:end]
    old_hash = script_hash(script)
    meta_start, meta_tag, policy = fixture.csp
    directives = [directive.split() for directive in policy.split(';')]
    script_sources = [tokens[1:] for tokens in directives if tokens and tokens[0].lower() == 'script-src']
    if script_sources != [[old_hash]] or meta_tag.count(old_hash) != 1:
        raise ValueError('packaged CSP does not authorize exactly the original inline script')

    combined = script + probe
    edits = [
        (start, end, combined),
        (meta_start, meta_start + len(meta_tag), meta_tag.replace(old_hash, script_hash(combined))),
    ]
    for start, end, replacement in sorted(edits, reverse=True):
        document = document[:start] + replacement + document[end:]
    return document

def prepare(source, app):
    """Instrument a new private host-app copy; never starts Gecko or changes GRE."""
    shutil.copytree(source, app)
    with zipfile.ZipFile(app/'omni.ja') as archive:entries={n:archive.read(n) for n in archive.namelist()}
    module='chrome/content/NewTabDocument.sys.mjs'
    doc=json.loads(entries[module].decode().split('=',1)[1].strip().rstrip(';'))
    probe=r'''
    document.addEventListener('DngNewTabState',function probe(){
     if(document.getElementById('dng-security-fixture'))return;
     setTimeout(async()=>{
     const r={},violations=new Set();document.addEventListener('securitypolicyviolation',e=>violations.add(e.effectiveDirective));const query=document.getElementById('query'),draft=query.value;query.value='synthetic denied';
     const event=new MouseEvent('click',{bubbles:true});try{Object.defineProperty(event,'isTrusted',{value:true});r.trustedImmutable=false;}catch(e){r.trustedImmutable=true;}
     document.querySelector('[data-dng-item]')?.click();
     query.dispatchEvent(new KeyboardEvent('keydown',{key:'Enter',bubbles:true}));
     document.getElementById('search').requestSubmit();
     document.dispatchEvent(new CustomEvent('NewTab:Action',{detail:{isTrusted:true,kind:'search',query:'forged'}}));
     window.postMessage({type:'NewTab:Action',isTrusted:true,query:'forged'},'*');
     query.value=draft;
     try{eval('window.__evalRan=1');r.evalBlocked=false;}catch(e){r.evalBlocked=true;}
     const injected=document.createElement('script');injected.textContent='window.__injectedRan=1';document.body.append(injected);r.injectionBlocked=!window.__injectedRan;
     try{await fetch('http://127.0.0.1:9/');r.networkBlocked=false;}catch(e){r.networkBlocked=true;}
     try{await fetch('file:///etc/passwd');r.fileBlocked=false;}catch(e){r.fileBlocked=true;}
     await new Promise(resolve=>setTimeout(resolve,0));r.cspDirectives=[...violations];
     const comp=(()=>{try{if(typeof Components==='undefined')return 0;const c=Components,i=c.interfaces;return typeof c==='object'&&c!==null&&Object.getOwnPropertyNames(c).join()==='interfaces'&&!['classes','utils','manager','ID','results','Constructor','stack','lastResult','returnCode','isSuccessCode'].some(k=>k in c)&&typeof i==='object'&&i!==null&&Object.getOwnPropertyNames(i).every(k=>/^nsI/.test(k)&&typeof i[k]==='function'&&typeof i[k].createInstance==='undefined'&&typeof i[k].getService==='undefined')&&typeof i.nsISupports==='undefined'?1:-1;}catch(e){return -1;}})();r.componentsShim=comp===1;
     r.noPageAPIs=typeof Services==='undefined'&&comp>=0&&typeof JSWindowActorChild==='undefined'&&typeof window.navigationCapability==='undefined'&&typeof window.DngIpc==='undefined'&&typeof window.DngCore==='undefined'&&typeof window.DngNetwork==='undefined'&&typeof window.DngCosmetics==='undefined'&&typeof window.DaliNiraCosmeticChild==='undefined'&&typeof window.DaliNiraFaviconChild==='undefined';
     const out=document.createElement('pre');out.id='dng-security-fixture';out.hidden=true;out.textContent=JSON.stringify(r);document.body.append(out);
     },30);
    });
    '''
    doc = instrument_document(doc, probe)
    entries[module]=('export const NEW_TAB_DOCUMENT='+json.dumps(doc)+';\n').encode()
    child='chrome/content/DaliNiraNewTabChild.sys.mjs'
    text=entries[child].decode();text=text.replace("if(msg.name==='NewTab:Availability')", "if(msg.name==='NewTab:FixturePresented')return this.sendQuery('NewTab:Presented',{instance:this.instance});\n  if(msg.name==='NewTab:FixtureAttempt')return this.sendQuery('NewTab:Action',msg.data);\n  if(msg.name==='NewTab:Availability')")
    entries[child]=text.encode()
    parent='chrome/content/newtab.js';text=entries[parent].decode()
    native=r'''
       if(operation==='fixture-idle'){for(let i=0;i<200&&fixturePending;i++)await sleep(20);if(fixturePending)throw Error('fixture pending');return {idle:true};}
       if(operation==='fixture-security'){
        const p=current(tab),wg=p.wg,other=[...documents.values()].find(x=>x!==p&&x.ready),r={};
        const proposal={instance:p.instance,revision:p.state.revision,activation:p.activation||0,sequence:p.lastProposal+1,action:{kind:'search',query:'forged source'}};
        const expected=Services.scriptSecurityManager.createContentPrincipal(Services.io.newURI(URI),{});
        r.nativePrincipal=!wg.documentPrincipal.isSystemPrincipal&&wg.documentPrincipal.isContentPrincipal&&wg.documentPrincipal.equals(expected);
        r.nativeBinding=wg===tab.browser.browsingContext.currentWindowGlobal&&wg.browsingContext.top===wg.browsingContext;
        r.replayRejected=(await wg.getActor('DaliNiraNewTab').sendQuery('NewTab:FixtureAttempt',{...proposal,sequence:p.lastProposal})).ok===false;
        r.crossTabRejected=other&&(await other.wg.getActor('DaliNiraNewTab').sendQuery('NewTab:FixtureAttempt',proposal)).ok===false;
        r.staleInstanceRejected=(await wg.getActor('DaliNiraNewTab').sendQuery('NewTab:FixtureAttempt',{...proposal,instance:'0'.repeat(32)})).ok===false;
        r.staleActivationRejected=(await wg.getActor('DaliNiraNewTab').sendQuery('NewTab:FixtureAttempt',{...proposal,activation:(p.activation||0)-1})).ok===false;
        r.staleRevisionRejected=(await wg.getActor('DaliNiraNewTab').sendQuery('NewTab:FixtureAttempt',{...proposal,revision:0})).ok===false;
        const remote=DngTabs.create(p.state.items[0].url+'?frames=1',{activate:false,source:'security-fixture'});
        try{
         for(let i=0;i<100;i++){if(remote.browser.browsingContext.currentWindowGlobal?.documentURI.scheme==='http'&&remote.browser.browsingContext.children.length>=2)break;await sleep(30);}
         const rwg=remote.browser.browsingContext.currentWindowGlobal;
         r.remoteRejected=(await rwg.getActor('DaliNiraNewTab').sendQuery('NewTab:FixtureAttempt',proposal)).ok===false;
         r.remoteType=rwg.domProcess.remoteType;r.contentPid=rwg.domProcess.osPid;
         r.frames=remote.browser.browsingContext.children.length;r.framesRejected=r.frames>=2;
         for(const context of remote.browser.browsingContext.children){try{context.currentWindowGlobal.getActor('DaliNiraNewTab');r.framesRejected=false;}catch(e){}}
        }finally{if(remote.browser.hasBeforeUnload)throw Error('fixture unexpectedly dirty');DngTabs.close(remote.id);}
        // A previously captured native actor is still associated with the old WG.
        // Even authentic, delayed actor traffic cannot authorize the new document.
        const oldActor=wg.getActor('DaliNiraNewTab');invalidate(tab,true);r.latePresentedRejected=(await oldActor.sendQuery('NewTab:FixturePresented',{})).ok===false&&!p.authority;tab.browser.reload();
        for(let i=0;i<100;i++){if(tab.browser.browsingContext.currentWindowGlobal!==wg&&current(tab))break;await sleep(30);}
        try{r.staleWindowGlobalRejected=(await oldActor.sendQuery('NewTab:FixtureAttempt',proposal)).ok===false;}catch(e){r.staleWindowGlobalRejected=true;}
        for(let i=0;i<100&&pageState(tab.browser).loading;i++)await sleep(30);
        ipcReportState(pageState(tab.browser),tab);r.documentId=DngTabs.documentId(tab);
        r.reloadedBound=!!current(tab)&&tab.browser.browsingContext.currentWindowGlobal!==wg;
        return r;
       }
    '''
    text=text.replace('const documents=new Map()', 'let fixturePending=0;const documents=new Map()')
    text=text.replace('async function command(msg){','async function commandImpl(msg){')
    text=text.replace('function receive(actor,msg){', 'async function command(msg){fixturePending++;try{return await commandImpl(msg);}finally{fixturePending--;}}\n function receive(actor,msg){')
    text=text.replace('async function readBundle(bundleId){', 'async function readBundle(bundleId){await sleep(150);')
    text=text.replace('async testOperation(tab,operation){','async testOperation(tab,operation){'+native)
    entries[parent]=text.encode()
    with zipfile.ZipFile(app/'omni.ja','w',compression=zipfile.ZIP_STORED) as archive:
     for name,data in entries.items():archive.writestr(name,data)

def main():
    if os.environ.get('DALINIRA_GECKO_HOST_TESTS') != '1' or os.environ.get('DALINIRA_PICKER_CONTAINMENT') != 'landlock':
        print('SKIP: run browser-gecko-newtab-security through the contained supervisor')
        return 77
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    source = pathlib.Path(sys.argv[1]).resolve()
    binary = pathlib.Path(sys.argv[2]).resolve()
    root = pathlib.Path(tempfile.mkdtemp(prefix='ngs-'))
    root.chmod(0o700)
    app = root / 'app'
    prepare(source, app)
    env = os.environ.copy()
    env['DALINIRA_GECKO_HOST_APP'] = str(app)
    print('Private fixed security fixture:', root, flush=True)
    return subprocess.call([str(binary), '--real-newtab', '--security-fixture'], env=env)

if __name__ == '__main__':
    raise SystemExit(main())
