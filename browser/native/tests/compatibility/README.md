# Local modern-site compatibility fixtures

These are synthetic app, article and dashboard patterns, not copies or captures
of Kimi or other public sites. The server binds only `127.0.0.1` on a random
port, serves fixed routes, and never proxies requests. No dependency installation
is needed. No browser is launched by either command.

Engine-free checks, each with a temporary HOME/XDG and Landlock:

```sh
python3 -I scripts/isolated-test-run.py node browser/native/tests/gecko_resource_loading_test.mjs
python3 -I scripts/isolated-test-run.py node browser/native/tests/gecko_resource_loading_test.mjs --production
python3 -I scripts/isolated-test-run.py node browser/native/tests/gecko_compatibility_fixture_test.mjs
```

The observer test executes production `network.js` in Node's VM with explicit
Gecko boundary doubles. It tests policy dispatch and channel suspension, not a
rendering engine. `--production` removes test hooks using the packager's pattern.
The HTTP test checks status codes, headers, resource bytes, redirects, conditional
304 responses and resource availability. Node does not enforce browser CORS/CSP,
render CSS, decode fonts, execute page modules or implement Gecko's cache.
The font transport check uses an existing system PowerlineSymbols OTF if present;
otherwise it explicitly reports UNTESTED. No font is installed or copied.

For a later **separately authorized** browser comparison, start the server:

```sh
python3 -I scripts/isolated-test-run.py node browser/native/tests/compatibility/fixture.mjs --font /path/to/existing/local/font.otf
```

Use the printed loopback address in fresh temporary DaliNira and stock Firefox
profiles with matching Gecko milestones/build revisions. Do not reuse personal
profiles. Apply the project's contained-host workflow before starting either
engine; this README does not grant authorization to start them.

The three pages each load 160 stylesheets, a redirected main stylesheet, an
external font and an ES module with a static import. The button dynamically
imports another module, fetches JSON, appends CSS and calls history.pushState.
Expected: styled grid and border, `Static module PASS` initially, then
`Dynamic module / fetch PASS` in green after clicking. Verify computed styles,
`document.fonts.load('16px Fixture')`, network outcomes and console errors.
Follow the Navigation link, reload and go back/forward. Repeat with warm cache.
A service worker is registered with a local `/sw-data` response after control;
verify activation/control and unregister it with the temporary profile afterward.

Negative routes: `/wrong-mime.css` (text/plain + nosniff), `/csp-denied` (inline
script prohibited), `/cors-allowed` and `/cors-denied` (use a second loopback
origin when testing enforcement), `/missing` (404). Their rejection is expected;
never disable CSP, CORS, sandboxing or tracking protection to make them pass.
A missing font argument returns 503, intentionally visible in the network trace.

With explicit diagnostic consent, set `DNG_RESOURCE_DIAGNOSTICS=1` for the host.
`DNG-RESOURCE` lines contain only per-session request ordinals, resource category,
policy/queue stages, numeric HTTP/nsresult outcomes and a fixed MIME category.
They never contain URLs, hosts, paths, query strings, principals, headers, cookies
or response bodies. Events are capped at 128 per one-second batch, with a dropped
event count. They are disabled by default, and do not identify public-site assets.
CSP failures before channel creation cannot be observed by this HTTP observer;
use the engine's developer tools in an authorized isolated session for those.
