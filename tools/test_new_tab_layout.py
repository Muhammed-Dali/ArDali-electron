#!/usr/bin/env python3
"""Offline DOM geometry check of exported production New Tab HTML.

Usage: python3 tools/test_new_tab_layout.py <exported-newtab.html> <evidence-dir>
Uses the installed Brave only as an engine-free HTML layout fixture, inside
private filesystem/PID/network namespaces. Never launches Gecko or uses a
personal browser profile. Browser sandbox stays enabled. Not Gecko acceptance.
"""
import html
import json
import os
from pathlib import Path
import re
import subprocess
import sys


def main():
    source, evidence = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    evidence.mkdir(parents=True, exist_ok=True)
    template = source.read_text()
    # No subresource can leave the fixture even inside its private network.
    template = template.replace('<head>', '<head><meta http-equiv="Content-Security-Policy" '
        'content="default-src \'none\'; script-src \'unsafe-inline\' \'unsafe-eval\'; style-src \'unsafe-inline\'; img-src data:">', 1)
    script = r"""
const template=__TEMPLATE__;
const frame=document.createElement('iframe');frame.style.cssText='border:0;display:block';document.body.append(frame);
const failures=[];let cases=0;
frame.onload=()=>{try {
 const win=frame.contentWindow,doc=frame.contentDocument;
 const style=doc.createElement('style');style.textContent='*{transition:none!important}';doc.head.append(style);
 const rect=id=>doc.getElementById(id).getBoundingClientRect();
 for(const [w,h] of [[320,299],[400,299],[640,299],[700,359],[852,461],[1137,655],[1400,900],[1920,359]]) {
  frame.style.width=w+'px';frame.style.height=h+'px';
  for(const clock of ['wall','modern-analog','classic','digital','minimal','neon','flip'])
   for(const position of ['center','auto','top-left','top-right','bottom-left','bottom-right'])
    for(const focused of [false,true]) {
     win.eval(`p.clockStyle=${JSON.stringify(clock)};p.clockPosition=${JSON.stringify(position)};p.clock=true;p.date=true;p.showDownloadsCard=true;p.showBlockedCard=true;render()`);
     doc.getElementById('page').classList.toggle('search-focused',focused);
     const s=rect('search'),c=rect('clock-widget');
     const centered=Math.abs(s.x+s.width/2-doc.documentElement.clientWidth/2)<1;
     const overlap=s.x<c.right && s.right>c.x && s.y<c.bottom && s.bottom>c.y;
     const overflow=doc.documentElement.scrollWidth>doc.documentElement.clientWidth;
     const reachable=win.getComputedStyle(doc.documentElement).overflowY!=='hidden';
     ++cases;
     if(!centered||overlap||overflow||!reachable)failures.push({w,h,clock,position,focused,centered,overlap,overflow,reachable});
    }
 }
 document.body.innerHTML='<pre id="result"></pre>';document.getElementById('result').textContent=JSON.stringify({cases,failures});
}catch(e){document.body.innerHTML='<pre id="result"></pre>';document.getElementById('result').textContent=JSON.stringify({error:String(e)});}};
frame.srcdoc=template;
""".replace('__TEMPLATE__', json.dumps(template).replace('</', r'<\/'))
    (evidence / 'fixture.html').write_text('<!doctype html><meta charset="utf-8"><body><script>' + script + '</script>')
    args = ['bwrap', '--unshare-all', '--die-with-parent', '--new-session', '--tmpfs', '/']
    for name in ['bin', 'sbin', 'lib', 'lib64']:
        if os.path.islink('/' + name):
            args += ['--symlink', os.readlink('/' + name), '/' + name]
    for name in ['/usr', '/etc', '/opt/brave-bin']:
        args += ['--ro-bind', name, name]
    args += ['--proc', '/proc', '--dev', '/dev', '--tmpfs', '/tmp', '--tmpfs', '/run',
             '--dir', '/tmp/home', '--dir', '/tmp/runtime', '--bind', str(evidence), '/evidence',
             '--clearenv', '--setenv', 'PATH', '/usr/bin:/bin', '--setenv', 'HOME', '/tmp/home',
             '--setenv', 'XDG_RUNTIME_DIR', '/tmp/runtime', '--setenv', 'LANG', 'C.UTF-8',
             '/opt/brave-bin/brave', '--headless', '--disable-gpu', '--disable-dev-shm-usage',
             '--disable-background-networking', '--disable-component-update', '--disable-sync',
             '--disable-extensions', '--no-first-run', '--no-default-browser-check',
             '--user-data-dir=/tmp/profile', '--virtual-time-budget=3000', '--timeout=20000', '--dump-dom',
             'file:///evidence/fixture.html']
    with (evidence / 'dom.html').open('w') as out, (evidence / 'browser.log').open('w') as err:
        try:
            run = subprocess.run(args, stdout=out, stderr=err, timeout=60)
        except subprocess.TimeoutExpired:
            result = {'error': 'Headless fixture timed out; no DOM acceptance result'}
            (evidence / 'result.json').write_text(json.dumps(result, indent=2))
            print(json.dumps(result))
            return 1
    match = re.search(r'<pre id="result">(.*?)</pre>', (evidence / 'dom.html').read_text(), re.S)
    result = json.loads(html.unescape(match.group(1))) if match else {'error': 'No completed DOM result', 'exit': run.returncode}
    (evidence / 'result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result))
    return int(run.returncode != 0 or bool(result.get('error')) or bool(result.get('failures')) or result.get('cases') != 672)


if __name__ == '__main__':
    sys.exit(main())
