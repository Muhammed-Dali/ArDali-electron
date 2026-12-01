/* Bridge Gecko's native session-store flush into this XUL application's
 * lifecycle controller. State stays in chrome; it never crosses embedder IPC.
 * Firefox's SessionStoreFunctions service depends on Firefox's tabbrowser UI.
 * DaliNira supplies the same native callback interface for its own browsers. */
const captures = new WeakMap();
const functions = {
  QueryInterface: ChromeUtils.generateQI(["nsISessionStoreFunctions"]),
  UpdateSessionStore(browser, context, key, epoch, collectHistory, data) {
    const capture = captures.get(key);
    if (!capture || capture.context !== context.top || capture.context.isDiscarded) return;
    capture.data = { disallow: data.disallow, formdata: data.formdata?.toJSON(), scroll: data.scroll?.toJSON() };
  },
  UpdateSessionStoreForStorage(browser, context, key, epoch, data) {
    const capture = captures.get(key);
    if (!capture || capture.context !== context.top || capture.context.isDiscarded) return;
    capture.storageReceived = true;
    capture.storage = data;
  },
};
const factory = {
  QueryInterface: ChromeUtils.generateQI(["nsIFactory"]),
  createInstance(iid) { return functions.QueryInterface(iid); },
};
Components.manager.QueryInterface(Ci.nsIComponentRegistrar).registerFactory(
  Components.ID("{f486f16d-e0fb-4d3f-811f-ce03e582f42d}"), "DaliNira native session state",
  "@mozilla.org/toolkit/sessionstore-functions;1", factory);

export const DaliNiraSessionState = {
  async capture(browser) {
    const key = browser.permanentKey, context = browser.browsingContext;
    if (!key || !context || context.isDiscarded || captures.has(key)) throw Error("tab-busy");
    const capture = { context, storageReceived: false };
    captures.set(key, capture);
    try {
      await browser.frameLoader.requestTabStateFlush();
      if (!capture.storageReceived || !capture.data || browser.browsingContext !== context || context.isDiscarded)
        throw Error("stale-document");
      return { ...capture.data, storage: capture.storage };
    } finally { captures.delete(key); }
  },
};
