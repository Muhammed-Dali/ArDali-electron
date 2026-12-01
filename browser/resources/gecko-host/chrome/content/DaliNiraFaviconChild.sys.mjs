/* The favicon of a top-level http(s) document, for DaliNira's tab strip.
 *
 * Candidates are the document's <link rel="icon"> elements, then /favicon.ico.
 * An icon is fetched as Gecko's own favicon loads are (the document's
 * principal and load group, TYPE_INTERNAL_IMAGE_FAVICON, background, no
 * scripts, no auth prompt), size-limited, decoded and scaled to a 32x32 PNG
 * here, in the sandboxed content process: only that PNG leaves it. The parent
 * re-derives the tab and the document from this actor, not from the message.
 */
const lazy = {};
ChromeUtils.defineESModuleGetters(lazy, {
  setTimeout: "resource://gre/modules/Timer.sys.mjs",
  clearTimeout: "resource://gre/modules/Timer.sys.mjs",
});

const MAX_ICON_BYTES = 256 * 1024;
const MAX_PNG_BYTES = 16384;
const MAX_LOADS = 4;  // per document (one actor per document)
const SIZE = 32;

function iconType(bytes, contentType) {
  const at = (offset, ...values) => values.every((v, i) => bytes[offset + i] === v);
  if (at(0, 0x89, 0x50, 0x4e, 0x47)) return "image/png";
  if (at(0, 0x47, 0x49, 0x46, 0x38)) return "image/gif";
  if (at(0, 0xff, 0xd8, 0xff)) return "image/jpeg";
  if (at(0, 0x00, 0x00, 0x01, 0x00) || at(0, 0x00, 0x00, 0x02, 0x00)) return "image/x-icon";
  if (at(0, 0x42, 0x4d)) return "image/bmp";
  if (at(0, 0x52, 0x49, 0x46, 0x46) && at(8, 0x57, 0x45, 0x42, 0x50)) return "image/webp";
  if (/^image\/svg\+xml\b/i.test(contentType || "")) return "image/svg+xml";
  return null;
}

function readAll(stream) {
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

export class DaliNiraFaviconChild extends JSWindowActorChild {
  handleEvent(event) {
    const d = this.document;
    if (!d || this.browsingContext !== this.browsingContext.top) return;
    const target = event.originalTarget;
    if (event.type === "pageshow" ? target !== d : target?.ownerDocument !== d) return;
    if (this.timer) lazy.clearTimeout(this.timer);
    this.timer = lazy.setTimeout(() => {
      this.timer = null;
      this.update().catch(() => {});
    }, 150);
  }

  didDestroy() {
    if (this.timer) lazy.clearTimeout(this.timer);
    this.timer = null;
  }

  candidates(d) {
    const result = [];
    for (const link of d.querySelectorAll("link[rel][href]")) {
      if (!link.rel.toLowerCase().split(/\s+/).includes("icon")) continue;
      try {
        const uri = Services.io.newURI(link.href);
        if (uri.schemeIs("https") || uri.schemeIs("http") || uri.schemeIs("data")) result.push(uri);
      } catch (e) {}
    }
    const base = d.documentURIObject;
    if (base.schemeIs("https") || base.schemeIs("http")) result.push(Services.io.newURI("/favicon.ico", null, base));
    return result;
  }

  async update() {
    const d = this.document;
    if (!d) return;
    for (const uri of this.candidates(d)) {
      if (uri.spec === this.lastIcon) return;  // unchanged
      if ((this.loads = (this.loads || 0) + 1) > MAX_LOADS) return;
      try {
        const png = await this.load(uri, d);
        if (this.document !== d) return;
        this.lastIcon = uri.spec;
        this.sendAsyncMessage("Favicon:Icon", { png });
        return;
      } catch (e) {
        // Not an image, too large or not found: the next candidate.
      }
    }
  }

  async load(uri, d) {
    const { bytes, contentType } = await this.fetch(uri, d);
    const type = iconType(bytes, contentType);
    if (!type) throw new Error("not an image");
    const tools = Cc["@mozilla.org/image/tools;1"].getService(Ci.imgITools);
    const image = tools.decodeImageFromArrayBuffer(bytes.buffer, type);
    const png = readAll(tools.encodeScaledImage(image, "image/png", SIZE, SIZE));
    if (!png || png.length < 8) throw new Error("encoding failed");
    return png;
  }

  fetch(uri, d) {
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
}
