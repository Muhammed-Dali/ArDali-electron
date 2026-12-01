/* DaliNira's WebExtension policy: the only extensions the host runs.
 *
 * DaliNira does not offer an add-on store. It runs one curated, AMO-signed
 * extension, uBlock Origin (docs/research/gecko/WEBEXTENSIONS-UBO-FEASIBILITY.md).
 * Signatures stay required (dng-host.js: xpinstall.signatures.required); this
 * list narrows what a valid signature may install further.
 *
 * Chrome-only: web content can neither load nor reach this module.
 */
export const UBLOCK_ORIGIN_ID = "uBlock0@raymondhill.net";

const ALLOWED = Object.freeze(new Set([UBLOCK_ORIGIN_ID]));

export const DaliNiraExtensionPolicy = Object.freeze({
  // Whether an add-on id may be installed and run.
  allowed(id) {
    return typeof id === "string" && ALLOWED.has(id);
  },
  // Whether a request is an allowed extension's own (its background page or
  // its extension pages): an https request whose loading principal is the
  // extension's moz-extension principal. It is not a tab's web content, so the
  // native blocker does not decide it; Gecko's proxy policy still applies.
  isOwnRequest(channel, principal) {
    return !!principal?.addonId && this.allowed(principal.addonId) &&
      principal.schemeIs?.("moz-extension") === true && channel.URI.schemeIs("https");
  },
});
