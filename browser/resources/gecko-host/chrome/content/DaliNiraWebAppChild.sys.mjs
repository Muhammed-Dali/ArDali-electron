/* Whether a top-level secure document is an installable web app
 * (web-app-v1), for DaliNira's address-bar "Install" button.
 *
 * Only a document that links a web app manifest is examined: Gecko's own
 * ManifestObtainer fetches and processes it here, in the sandboxed content
 * process, as the page's own request (the same network rules, the blocker
 * included). Only the app's name, start URL, scope and theme colour and the
 * chosen icon's URL leave this process (DaliNiraWebAppRules); the parent
 * re-derives the tab and the document from this actor. Pages without a
 * manifest cost nothing.
 */
import { appState } from "chrome://dng/content/DaliNiraWebAppRules.sys.mjs";

const lazy = {};
ChromeUtils.defineESModuleGetters(lazy, {
  ManifestFinder: "resource://gre/modules/ManifestFinder.sys.mjs",
  ManifestObtainer: "resource://gre/modules/ManifestObtainer.sys.mjs",
  setTimeout: "resource://gre/modules/Timer.sys.mjs",
  clearTimeout: "resource://gre/modules/Timer.sys.mjs",
});

const MAX_CHECKS = 4;  // per document (one actor per document)
const NOT_INSTALLABLE = JSON.stringify({ installable: false });
// The app icon for DaliNira's launcher: fetched as the page's own icon loads
// are, decoded and scaled here; only a bounded PNG leaves the process.
const MAX_ICON_BYTES = 1024 * 1024;
const MAX_PNG_BYTES = 48 * 1024;
const ICON_SIZES = [128, 96];

function iconType(bytes, contentType) {
  const at = (offset, ...values) => values.every((v, i) => bytes[offset + i] === v);
  if (at(0, 0x89, 0x50, 0x4e, 0x47)) return "image/png";
  if (at(0, 0x47, 0x49, 0x46, 0x38)) return "image/gif";
  if (at(0, 0xff, 0xd8, 0xff)) return "image/jpeg";
  if (at(0, 0x00, 0x00, 0x01, 0x00)) return "image/x-icon";
  if (at(0, 0x52, 0x49, 0x46, 0x46) && at(8, 0x57, 0x45, 0x42, 0x50)) return "image/webp";
  if (/^image\/svg\+xml\b/i.test(contentType || "")) return "image/svg+xml";
  return null;
}

function readPng(stream) {
  const input = Cc["@mozilla.org/binaryinputstream;1"].createInstance(Ci.nsIBinaryInputStream);
  input.setInputStream(stream);
  const bytes = [];
  let available;
  while ((available = input.available()) > 0) {
    if (bytes.length + available > MAX_PNG_BYTES) return null;
    bytes.push(...input.readByteArray(available));
  }
  return new Uint8Array(bytes);
}

function fetchIcon(uri, d) {
  const channel = Services.io.newChannelFromURI(
    uri, d, d.nodePrincipal, d.nodePrincipal,
    Ci.nsILoadInfo.SEC_ALLOW_CROSS_ORIGIN_INHERITS_SEC_CONTEXT | Ci.nsILoadInfo.SEC_ALLOW_CHROME |
      Ci.nsILoadInfo.SEC_DISALLOW_SCRIPT,
    Ci.nsIContentPolicy.TYPE_INTERNAL_IMAGE_FAVICON);
  channel.loadFlags |= Ci.nsIRequest.LOAD_BACKGROUND;
  channel.loadGroup = d.documentLoadGroup;
  if (channel instanceof Ci.nsIHttpChannel) {
    const referrerInfo = Cc["@mozilla.org/referrer-info;1"].createInstance(Ci.nsIReferrerInfo);
    referrerInfo.initWithDocument(d);
    channel.referrerInfo = referrerInfo;
  }
  if (channel instanceof Ci.nsIHttpChannelInternal) channel.blockAuthPrompt = true;
  return new Promise((resolve, reject) => {
    const chunks = [];
    let total = 0;
    channel.asyncOpen({
      QueryInterface: ChromeUtils.generateQI(["nsIStreamListener", "nsIRequestObserver"]),
      onStartRequest() {},
      onDataAvailable(request, stream, offset, count) {
        const input = Cc["@mozilla.org/binaryinputstream;1"].createInstance(Ci.nsIBinaryInputStream);
        input.setInputStream(stream);
        const chunk = input.readByteArray(count);
        total += chunk.length;
        if (total > MAX_ICON_BYTES) {
          request.cancel(Cr.NS_ERROR_FILE_TOO_BIG);
          return;
        }
        chunks.push(Uint8Array.from(chunk));
      },
      onStopRequest(request, status) {
        if (!Components.isSuccessCode(status) || total === 0 ||
            (request instanceof Ci.nsIHttpChannel && !request.requestSucceeded)) {
          reject(new Error("load failed"));
          return;
        }
        const bytes = new Uint8Array(total);
        let position = 0;
        for (const chunk of chunks) {
          bytes.set(chunk, position);
          position += chunk.length;
        }
        resolve({ bytes, contentType: channel.contentType });
      },
    });
  });
}

async function launcherIcon(uri, d) {
  const { bytes, contentType } = await fetchIcon(uri, d);
  const type = iconType(bytes, contentType);
  if (!type) throw new Error("not an image");
  const tools = Cc["@mozilla.org/image/tools;1"].getService(Ci.imgITools);
  const image = tools.decodeImageFromArrayBuffer(bytes.buffer, type);
  for (const size of ICON_SIZES) {
    const png = readPng(tools.encodeScaledImage(image, "image/png", size, size));
    if (png && png.length >= 8) return png;
  }
  throw new Error("encoding failed");
}

export class DaliNiraWebAppChild extends JSWindowActorChild {
  handleEvent(event) {
    const d = this.document;
    if (!d || this.browsingContext !== this.browsingContext.top) return;
    const target = event.originalTarget;
    if (event.type === "pageshow") {
      if (target !== d) return;
    } else if (target?.ownerDocument !== d || !/(^|\s)manifest(\s|$)/i.test(target.rel || "")) {
      return;
    }
    if (this.timer) lazy.clearTimeout(this.timer);
    this.timer = lazy.setTimeout(() => {
      this.timer = null;
      this.check().catch(() => {});
    }, 300);
  }

  didDestroy() {
    if (this.timer) lazy.clearTimeout(this.timer);
    this.timer = null;
  }

  // The launcher icon of the app this document reported, and only that one:
  // the parent cannot make this document fetch any other URL.
  async receiveMessage(message) {
    if (message.name !== "WebApp:Icon") return null;
    const d = this.document;
    const iconUrl = message.data?.iconUrl;
    if (!d || !this.iconUrl || iconUrl !== this.iconUrl) return null;
    try {
      const png = await launcherIcon(Services.io.newURI(iconUrl), d);
      return this.document === d ? { png } : null;
    } catch (e) {
      return null;
    }
  }

  async check() {
    const win = this.contentWindow, d = this.document;
    if (!win || !d || !win.isSecureContext || !lazy.ManifestFinder.contentHasManifestLink(win)) return;
    if ((this.checks = (this.checks || 0) + 1) > MAX_CHECKS) return;
    let manifest = null;
    try { manifest = await lazy.ManifestObtainer.contentObtainManifest(win); } catch (e) {}
    if (this.document !== d) return;
    const state = appState(manifest, d.documentURI);
    this.iconUrl = state.installable ? state.iconUrl : "";
    const key = JSON.stringify(state);
    // Nothing to say for a page that never was installable.
    if (key === (this.last || NOT_INSTALLABLE)) return;
    this.last = key;
    this.sendAsyncMessage("WebApp:State", state);
  }
}
