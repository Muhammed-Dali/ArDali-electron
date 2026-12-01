const POLICY_KEY = "DaliNira:CookieNotices";
const USER_SHEET = 1;

const COMMON = `
#onetrust-consent-sdk:not(:has(.onetrust-pc-dark-filter:not(.ot-hide),[aria-modal="true"]))
#onetrust-banner-sdk:has(#onetrust-reject-all-handler):has(#onetrust-accept-btn-handler),
.cc-window.cc-banner:not([aria-modal="true"]):has(.cc-compliance .cc-deny):has(.cc-compliance .cc-allow) {
  display: none !important;
}`;
const AMAZON = `
#sp-cc:not([aria-modal="true"]):has(#sp-cc-accept):has(#sp-cc-rejectall-link),
#sp-cc-wrapper:not(:has([aria-modal="true"])):has(#sp-cc-accept):has(#sp-cc-rejectall-link) {
  display: none !important;
}`;
const AMAZON_HOSTS = ["amazon.com.tr", "amazon.com", "amazon.de", "amazon.co.uk"];
const sheetUri = css => "data:text/css;charset=utf-8," + encodeURIComponent(css);
const COMMON_SHEET = sheetUri(COMMON);
const AMAZON_SHEET = sheetUri(COMMON + AMAZON);

function enabledFor(host, policy) {
  while (host) {
    if (policy.exempt.includes(host)) return false;
    if (policy.protected.includes(host)) return true;
    const dot = host.indexOf(".");
    host = dot < 0 ? "" : host.slice(dot + 1);
  }
  return true;
}

// Only fixed user styles for known nonmodal notices. Keep modal consent
// dialogs available and leave consent choices, cookies, and page code alone.
export class DaliNiraCookieNoticeChild extends JSWindowActorChild {
  handleEvent(event) {
    if (!event.isTrusted || event.originalTarget !== this.document) return;
    if (!this.policyChanged) {
      this.policyChanged = change => {
        if (change.changedKeys.includes(POLICY_KEY)) this.refresh();
      };
      Services.cpmm.sharedData.addEventListener("change", this.policyChanged);
    }
    this.refresh();
  }

  refresh() {
    const document = this.document;
    const win = document?.defaultView;
    const uri = document?.documentURIObject;
    if (!win || !this.manager.isCurrentGlobal || !document.nodePrincipal.isContentPrincipal ||
        !uri || !(uri.schemeIs("https") || uri.schemeIs("http"))) return;

    const policy = Services.cpmm.sharedData.get(POLICY_KEY);
    const host = uri.asciiHost.toLowerCase();
    const showSheet = policy?.enabled && enabledFor(host, policy);
    const amazon = AMAZON_HOSTS.some(domain => host === domain || host.endsWith("." + domain));
    const next = showSheet ? (amazon ? AMAZON_SHEET : COMMON_SHEET) : null;
    if (this.sheet === next) return;

    this.removeSheet();
    if (next) {
      try {
        win.windowUtils.loadSheetUsingURIString(next, USER_SHEET);
        this.sheet = next;
      } catch (e) {}
    }
  }

  removeSheet() {
    if (!this.sheet) return;
    try { this.document?.defaultView?.windowUtils.removeSheetUsingURIString(this.sheet, USER_SHEET); } catch (e) {}
    this.sheet = null;
  }

  didDestroy() {
    if (this.policyChanged)
      Services.cpmm.sharedData.removeEventListener("change", this.policyChanged);
    this.removeSheet();
  }
}
