// web-app-v1: when a page is an installable web app (DaliNiraWebAppRules) and
// how the host checks the actor's report again (webapp.js). No Gecko API.
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import vm from "node:vm";
import { appState, chooseIcon }
  from "../../resources/gecko-host/chrome/content/DaliNiraWebAppRules.sys.mjs";

// ---- Rules ------------------------------------------------------------------

const icon = (src, sizes, extra = {}) => ({ src, sizes, purpose: ["any"], ...extra });
assert.equal(chooseIcon([icon("https://a.example/48.png", ["48x48"]), icon("https://a.example/192.png", ["192x192"]),
                         icon("https://a.example/512.png", ["512x512"])]), "https://a.example/512.png");
assert.equal(chooseIcon([icon("https://a.example/96.png", ["96x96"])]), "", "below 144 px is no app icon");
assert.equal(chooseIcon([icon("https://a.example/m.png", ["512x512"], { purpose: ["maskable"] })]), "",
             "a maskable-only icon is not used");
assert.equal(chooseIcon([icon("https://a.example/a.svg", undefined, { type: "image/svg+xml" })]), "https://a.example/a.svg");
assert.equal(chooseIcon([icon("https://a.example/any.png", ["any"])]), "https://a.example/any.png");
assert.equal(chooseIcon([icon("https://a.example/wide.png", ["1024x100"])]), "", "the smaller side counts");
assert.equal(chooseIcon(null), "");
assert.equal(chooseIcon([{ src: 7 }, null, icon("https://a.example/192.png", ["192x192"])]), "https://a.example/192.png");

const page = "https://www.youtube.com/watch?v=1";
const manifest = {
  name: "  YouTube \n App ", short_name: "YT", start_url: "https://www.youtube.com/?feature=ytca",
  scope: "https://www.youtube.com/", display: "standalone", theme_color: "#FF0000",
  icons: [icon("https://www.gstatic.com/yt/144.png", ["144x144"]), icon("https://www.gstatic.com/yt/192.png", ["192x192"])],
};
assert.deepEqual(appState(manifest, page), {
  installable: true, name: "YouTube App", startUrl: "https://www.youtube.com/?feature=ytca",
  scope: "https://www.youtube.com/", iconUrl: "https://www.gstatic.com/yt/192.png", themeColor: "#ff0000", manifestId: "",
});
const manifestId = "https://www.youtube.com/app-id?variant=main";
assert.equal(appState({ ...manifest, id: manifestId + "#ignored" }, page).manifestId, manifestId);
assert.equal(appState({ ...manifest, id: "https://elsewhere.example/app" }, page).manifestId, "");
assert.equal(appState({ ...manifest, id: "https://user:pass@www.youtube.com/app" }, page).manifestId, "");
assert.equal(appState({ ...manifest, name: "" }, page).name, "YT", "short_name stands in for a missing name");
for (const [change, why] of [
  [{ display: "browser" }, "a browser display is a bookmark"],
  [{ display: undefined }, "no display"],
  [{ name: "", short_name: "" }, "no name"],
  [{ icons: [] }, "no icon"],
  [{ start_url: "https://evil.example/" }, "a start URL of another origin"],
  [{ start_url: "not a url" }, "an invalid start URL"],
])
  assert.deepEqual(appState({ ...manifest, ...change }, page), { installable: false }, why);
assert.deepEqual(appState(null, page), { installable: false });
assert.equal(appState({ ...manifest, theme_color: "rgb(1,2,3)" }, page).themeColor, "");
assert.equal(appState({ ...manifest, theme_color: "#11223344" }, page).themeColor, "#112233");
assert.equal(appState({ ...manifest, name: "x".repeat(300) }, page).name.length, 128);

// ---- Host check (webapp.js) ---------------------------------------------------

const source = readFileSync(new URL("../../resources/gecko-host/chrome/content/webapp.js", import.meta.url), "utf8");
// nsIURI as Gecko gives it: host without IPv6 brackets, prePath = origin.
const newURI = spec => {
  const u = new URL(spec);
  return { spec: u.href, host: u.hostname.replace(/^\[|\]$/g, ""), prePath: u.origin,
           userPass: u.username || u.password ? "x" : "", schemeIs: s => u.protocol === s + ":" };
};
const sent = [];
const tab = { id: "tab-1", crashed: false };
let currentDocument = "doc-1";
const iconQueries = [];
let iconReply = null;
const context = vm.createContext({
  Services: { io: { newURI } }, ChromeUtils: { registerWindowActor() {} }, Date, btoa, Uint8Array, ArrayBuffer, String,
  DngIpc: { connected: true, protocol: 3, send: (type, data) => sent.push({ type, data }) },
  DngTabs: { tabForBrowser: () => tab, documentId: () => currentDocument },
});
vm.runInContext(source + "\nthis.DngWebApp = DngWebApp;", context);
const host = context.DngWebApp;
function actorFor(url, { framed = false, system = false } = {}) {
  const top = { embedderElement: {} };
  const bc = framed ? { top } : top;
  const wg = { browsingContext: bc, documentURI: newURI(url),
               documentPrincipal: { isSystemPrincipal: system, isContentPrincipal: !system },
               getActor: name => ({ sendQuery: async (query, data) => {
                 iconQueries.push({ name, query, data });
                 return typeof iconReply === "function" ? iconReply() : iconReply;
               } }) };
  bc.currentWindowGlobal = wg;
  bc.top = top;
  tab.browser = { browsingContext: top };
  return { manager: wg };
}
const report = (actor, data) => {
  tab.webAppReportTimes = [];
  const before = sent.length;
  host.receive(actor, { name: "WebApp:State", data });
  return sent.length > before ? JSON.parse(JSON.stringify(sent.at(-1).data)) : null;
};
const good = appState(manifest, page);
const { manifestId: absentId, ...legacyGood } = good;

assert.equal(report(actorFor(page), good), null, "nothing before the feature is negotiated");
host.negotiate(["web-app-v1"]);
assert.deepEqual(report(actorFor(page), { ...good, manifestId }), { tabId: "tab-1", documentId: "doc-1", ...legacyGood });
assert.deepEqual(report(actorFor(page), { installable: false }),
                 { tabId: "tab-1", documentId: "doc-1", installable: false, name: "", startUrl: "", scope: "", iconUrl: "", themeColor: "" });
const notInstallable = { installable: false, name: "", startUrl: "", scope: "", iconUrl: "", themeColor: "" };
const without = fields => ({ tabId: "tab-1", documentId: "doc-1", ...notInstallable, ...fields });
for (const [change, why] of [
  [{ startUrl: "https://evil.example/" }, "a start URL of another origin"],
  [{ startUrl: "http://www.youtube.com/" }, "an insecure start URL"],
  [{ iconUrl: "http://cdn.example/i.png" }, "an insecure icon"],
  [{ iconUrl: "https://user:pw@cdn.example/i.png" }, "an icon with credentials"],
  [{ name: "   " }, "a blank name"],
  [{ scope: "https://evil.example/" }, "a scope of another origin"],
  [{ startUrl: "https://www.youtube.com/" + "a".repeat(2100) }, "an oversized start URL"],
])
  assert.deepEqual(report(actorFor(page), { ...good, ...change }), without({}), why);
assert.equal(report(actorFor(page), { ...good, themeColor: "red" }).themeColor, "", "a colour must be #rrggbb");
assert.equal(report(actorFor(page), { ...good, name: "a\u0000b\nc" }).name, "a b c", "control characters removed");
assert.equal(report(actorFor(page, { framed: true }), good), null, "a frame never reports");
assert.equal(report(actorFor(page, { system: true }), good), null, "a privileged document never reports");
assert.equal(report(actorFor("http://example.com/"), good), null, "an insecure document never reports");
assert.equal(report(actorFor("file:///tmp/x.html"), good), null);
const local = report(actorFor("http://localhost:8080/app"), { ...good, startUrl: "http://localhost:8080/", scope: "",
                                                             iconUrl: "http://localhost:8080/i.png" });
assert.equal(local.installable, true, "a local development app is allowed");
// At most four reports per tab and second.
tab.webAppReportTimes = [];
const burst = sent.length;
for (let i = 0; i < 10; ++i) host.receive(actorFor(page), { name: "WebApp:State", data: good });
assert.equal(sent.length - burst, 4);
host.receive(actorFor(page), { name: "Other", data: good });
assert.equal(sent.length - burst, 4);

// ---- Launcher icon (web_app_icon) ---------------------------------------------

const png = Uint8Array.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 1, 2, 3]);
const rejects = async (promise, code) => assert.rejects(promise, e => e.message === code, code);
report(actorFor(page), good);
iconReply = { png };
const answer = await host.icon(tab, { documentId: "doc-1" });
assert.equal(answer.documentId, "doc-1");
assert.deepEqual([...Buffer.from(answer.png, "base64")], [...png]);
assert.equal(iconQueries.at(-1).name, "DaliNiraWebApp");
assert.equal(iconQueries.at(-1).query, "WebApp:Icon");
assert.deepEqual({ ...iconQueries.at(-1).data }, { iconUrl: good.iconUrl }, "only the reported icon is asked for");
await rejects(host.icon(tab, { documentId: "doc-2" }), "stale-document");
await rejects(host.icon(tab, {}), "stale-document");
for (const bad of [null, {}, { png: Uint8Array.from([1, 2, 3, 4, 5, 6, 7, 8, 9]) }, { png: new Uint8Array(48 * 1024 + 1) },
                   { png: "iVBORw0KGgo=" }])
  await (iconReply = bad, rejects(host.icon(tab, { documentId: "doc-1" }), "icon-unavailable"));
// The document changed while its icon was fetched.
iconReply = () => { currentDocument = "doc-9"; return { png }; };
await rejects(host.icon(tab, { documentId: "doc-1" }), "stale-document");
currentDocument = "doc-1";
// A report from another window global of the tab (a new document) replaces it.
iconReply = { png };
const before = iconQueries.length;
actorFor(page);  // the tab's browser now shows a new window global
await rejects(host.icon(tab, { documentId: "doc-1" }), "not-installable");
assert.equal(iconQueries.length, before, "nothing fetched for a document that did not report");
report(actorFor(page), { installable: false });
await rejects(host.icon(tab, { documentId: "doc-1" }), "not-installable");
tab.crashed = true;
await rejects(host.icon(tab, { documentId: "doc-1" }), "stale-document");
tab.crashed = false;

host.negotiate(["web-app-v1", "web-app-identity-v1"]);
assert.deepEqual(report(actorFor(page), { ...good, manifestId }), { tabId: "tab-1", documentId: "doc-1", ...good, manifestId });
assert.deepEqual(report(actorFor(page), { ...good, manifestId: "https://evil.example/" }), without({ manifestId: "" }));
assert.deepEqual(report(actorFor(page), { ...good, manifestId: manifestId + "x".repeat(2048) }), without({ manifestId: "" }));
assert.deepEqual(report(actorFor(page), { installable: false, manifestId }), without({ manifestId: "" }));

console.log("PASS web-app-v1: installability rules, host re-validation and bounds");
