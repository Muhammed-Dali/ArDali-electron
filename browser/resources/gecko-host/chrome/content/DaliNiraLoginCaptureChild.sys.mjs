import { selectLoginForm } from "chrome://dng/content/DaliNiraLoginPolicy.sys.mjs";

// Content-side actor for login form detection and user-initiated login /
// registration form submission capture on top-level HTTPS content documents.
// Never runs in private browsing, iframes, or sandboxed documents.
export class DaliNiraLoginCaptureChild extends JSWindowActorChild {
  constructor() {
    super();
    this._detectedDocId = "";
    this._lastCaptureKey = "";
    this._lastCaptureAt = 0;
    this._fieldFocused = false;
    this._focusedDocId = "";
    this._focusedOrigin = "";
  }

  _eligibleContext() {
    try {
      const win = this.contentWindow;
      const doc = win?.document;
      const principal = doc?.nodePrincipal;
      if (!this.manager?.isCurrentGlobal || !win || !doc || !principal) return null;
      if (this.browsingContext !== this.browsingContext?.top) return null;
      if (doc.visibilityState !== undefined && doc.visibilityState !== "visible") return null;
      if (!principal.isContentPrincipal || principal.isNullPrincipal || principal.isSystemPrincipal) return null;
      if (!principal.schemeIs("https")) return null;
      if (principal.originAttributes?.privateBrowsingId !== 0) return null;
      const unSandboxed =
        doc.sandboxFlagsAsString === null &&
        (doc.sandboxFlags === 0 ||
          (doc.sandboxFlags === undefined && this.browsingContext?.sandboxFlags === 0)) &&
        (this.browsingContext?.sandboxFlags === undefined ||
          this.browsingContext.sandboxFlags === 0);
      if (!unSandboxed) return null;
      const originStr = principal.originNoSuffix;
      const parsed = new URL(originStr);
      if (parsed.protocol !== "https:" || parsed.origin !== originStr || parsed.username ||
          parsed.password || parsed.pathname !== "/" || parsed.search || parsed.hash) {
        return null;
      }
      return {
        doc,
        origin: originStr,
        documentId: String(this.manager.innerWindowId),
      };
    } catch (_) {
      return null;
    }
  }

  _isVisibleInput(doc, el) {
    try {
      if (!el || !el.isConnected || el.disabled || el.readOnly) return false;
      if (el.matches && el.matches(":disabled")) return false;
      for (let node = el; node; node = node.parentElement) {
        const style = doc.defaultView.getComputedStyle(node);
        if (node.hidden || node.inert || style.display === "none" ||
            style.visibility !== "visible" || !(Number(style.opacity) > 0)) {
          return false;
        }
      }
      const rect = el.getBoundingClientRect();
      return rect.width > 0 && rect.height > 0 && el.getClientRects().length > 0;
    } catch (_) {
      return false;
    }
  }

  _detectLoginForm() {
    const ctx = this._eligibleContext();
    if (!ctx || this._detectedDocId === ctx.documentId) return;
    if (selectLoginForm(ctx.doc, ctx.origin)) {
      this._detectedDocId = ctx.documentId;
      this.sendAsyncMessage("LoginCapture:FormDetected", {
        documentId: ctx.documentId,
        origin: ctx.origin,
      });
    }
  }

  _extractCredentials(doc, scope) {
    try {
      const root = scope && scope.querySelectorAll ? scope : doc;
      const allInputs = Array.from(root.querySelectorAll("input"));
      const passwordInputs = allInputs.filter(
        el => String(el.type).toLowerCase() === "password" && this._isVisibleInput(doc, el)
      );
      if (!passwordInputs.length) return null;
      const passwordInput = passwordInputs.find(
        el => typeof el.value === "string" && el.value.length > 0 && el.value.length <= 4096
      );
      if (!passwordInput) return null;
      const password = passwordInput.value;

      const userTypes = new Set(["email", "text", "tel"]);
      const candidateUsers = allInputs.filter(el => {
        if (el === passwordInput) return false;
        const type = String(el.type).toLowerCase();
        if (!userTypes.has(type)) return false;
        if (!this._isVisibleInput(doc, el)) return false;
        const ac = String(el.autocomplete || "").toLowerCase();
        if (ac.includes("one-time-code")) return false;
        const val = typeof el.value === "string" ? el.value.trim() : "";
        return val.length > 0 && val.length <= 1024;
      });
      if (!candidateUsers.length) return null;

      const scoreInput = el => {
        let score = 0;
        const type = String(el.type).toLowerCase();
        const ac = String(el.autocomplete || "").toLowerCase();
        const hint = `${el.name || ""} ${el.id || ""} ${el.placeholder || ""}`.toLowerCase();
        if (ac.includes("username") || ac.includes("email")) score += 6;
        if (type === "email") score += 5;
        if (/(user|email|mail|login|account|identifier|handle|phone|tel)/.test(hint)) score += 3;
        if (/(search|query|captcha|otp|code|first|last|surname|coupon|promo)/.test(hint)) score -= 5;
        if (allInputs.indexOf(el) < allInputs.indexOf(passwordInput)) score += 2;
        return score;
      };
      candidateUsers.sort((a, b) => scoreInput(b) - scoreInput(a));
      const username = candidateUsers[0].value.trim();
      if (!username || username.length > 1024) return null;
      return { username, password };
    } catch (_) {
      return null;
    }
  }

  _tryCapture(scope) {
    const ctx = this._eligibleContext();
    if (!ctx) return;
    const creds = this._extractCredentials(ctx.doc, scope);
    if (!creds) return;
    const now = Date.now();
    const dedupKey = `${ctx.documentId}|${ctx.origin}|${creds.username}|${creds.password.length}`;
    if (this._lastCaptureKey === dedupKey && now - this._lastCaptureAt < 1500) {
      return;
    }
    this._lastCaptureKey = dedupKey;
    this._lastCaptureAt = now;
    this.sendAsyncMessage("LoginCapture:Submitted", {
      documentId: ctx.documentId,
      origin: ctx.origin,
      username: creds.username,
      password: creds.password,
    });
  }

  _clearFieldFocus() {
    if (!this._fieldFocused) return;
    const docId = this._focusedDocId;
    const origin = this._focusedOrigin;
    this._fieldFocused = false;
    this._focusedDocId = "";
    this._focusedOrigin = "";
    if (docId && origin) {
      try {
        this.sendAsyncMessage("LoginCapture:FieldFocus", {
          documentId: docId,
          origin,
          focused: false,
          x: 0,
          y: 0,
          height: 0,
        });
      } catch (_) {}
    }
  }

  _reportFieldFocus(target) {
    const ctx = this._eligibleContext();
    if (!ctx) {
      this._clearFieldFocus();
      return;
    }
    const selected = selectLoginForm(ctx.doc, ctx.origin);
    if (!selected || (target !== selected.username && target !== selected.password)) {
      this._clearFieldFocus();
      return;
    }
    if (this._detectedDocId !== ctx.documentId) {
      this._detectedDocId = ctx.documentId;
      this.sendAsyncMessage("LoginCapture:FormDetected", {
        documentId: ctx.documentId,
        origin: ctx.origin,
      });
    }
    const rect = target.getBoundingClientRect();
    if (!(rect.width > 0 && rect.height > 0)) {
      this._clearFieldFocus();
      return;
    }
    const dpr = Number(this.contentWindow?.devicePixelRatio) || 1;
    const x = Math.max(0, Math.min(16384, Math.round(rect.right * dpr)));
    const y = Math.max(0, Math.min(16384, Math.round((rect.top + rect.height / 2) * dpr)));
    const height = Math.max(0, Math.min(2048, Math.round(rect.height * dpr)));
    this._fieldFocused = true;
    this._focusedDocId = ctx.documentId;
    this._focusedOrigin = ctx.origin;
    this.sendAsyncMessage("LoginCapture:FieldFocus", {
      documentId: ctx.documentId,
      origin: ctx.origin,
      focused: true,
      x,
      y,
      height,
    });
  }

  // Focus that the user caused (mouse, touch, keyboard navigation). Autofocus
  // and script focus() on page arrival must never show the inline key.
  _isUserFocus() {
    try {
      const fm = Services.focus;
      const FM = Ci.nsIFocusManager;
      const method = Number(fm.getLastFocusMethod(this.contentWindow)) || 0;
      if (method & FM.FLAG_BYJS) return false;
      const userFlags = FM.FLAG_BYMOUSE | FM.FLAG_BYKEY | FM.FLAG_BYMOVEFOCUS | FM.FLAG_BYTOUCH |
        (FM.FLAG_BYLONGPRESS || 0);
      return (method & userFlags) !== 0;
    } catch (_) {
      return false;
    }
  }

  _isTextLikeInput(el) {
    if (!el || String(el.localName).toLowerCase() !== "input") return false;
    return ["text", "email", "password"].includes(String(el.type).toLowerCase());
  }

  handleEvent(event) {
    try {
      const type = event.type;
      if (type === "DOMContentLoaded" || type === "pageshow") {
        this._clearFieldFocus();
        this._detectLoginForm();
        return;
      }
      if (type === "pagehide" || type === "scroll") {
        this._clearFieldFocus();
        return;
      }
      if (type === "focusin") {
        const t = event.target;
        if (t && String(t.localName).toLowerCase() === "input") {
          // Autofocused fields (github.com/login) are reported only once the
          // user clicks them (see "click" below).
          if (this._isUserFocus()) this._reportFieldFocus(t);
          else this._clearFieldFocus();
        } else {
          this._clearFieldFocus();
        }
        return;
      }
      if (type === "focusout") {
        this._clearFieldFocus();
        return;
      }
      if (type === "submit") {
        this._clearFieldFocus();
        this._tryCapture(event.target);
        return;
      }
      if (type === "keydown") {
        if (event.isTrusted !== true || event.key !== "Enter") return;
        const t = event.target;
        if (!t || String(t.localName).toLowerCase() !== "input") return;
        const scope = t.form || (t.closest ? t.closest("form") : null) || this.contentWindow?.document;
        this._tryCapture(scope);
        return;
      }
      if (type === "click") {
        // Only real user clicks; page-synthesized clicks show nothing.
        if (event.isTrusted !== true) return;
        const target = event.target;
        // Clicking an already focused (e.g. autofocused) login field fires no
        // focusin, so the click itself reports the field. _reportFieldFocus
        // only accepts the selected username/password field.
        if (this._isTextLikeInput(target)) {
          this._reportFieldFocus(target);
          return;
        }
        if (!target || !target.closest) return;
        const trigger = target.closest('button, input[type="submit"], input[type="button"], [role="button"]');
        if (!trigger) return;
        const scope = trigger.form || trigger.closest("form") || this.contentWindow?.document;
        this._tryCapture(scope);
      }
    } catch (_) {}
  }
}
