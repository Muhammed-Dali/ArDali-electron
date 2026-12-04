import { selectLoginForm } from 'chrome://dng/content/DaliNiraLoginPolicy.sys.mjs';

// Content-side actor for login form autofill. Only responds to parent-initiated
// Login:Fill queries on top-level HTTPS content documents and never sends
// unprompted messages or echoes credentials.
export class DaliNiraLoginChild extends JSWindowActorChild {
  receiveMessage(message) {
    if (message.name !== 'Login:Fill') return { ok: false };
    try {
      const data = message.data;
      if (!data || Object.keys(data).sort().join(',') !== 'documentId,origin,password,username' ||
          typeof data.documentId !== 'string' || typeof data.origin !== 'string' ||
          typeof data.username !== 'string' || data.username.length > 1024 ||
          typeof data.password !== 'string' || !data.password.length || data.password.length > 4096) return { ok: false };
      const origin = new URL(data.origin);
      if (origin.protocol !== 'https:' || origin.origin !== data.origin || origin.username || origin.password ||
          origin.pathname !== '/' || origin.search || origin.hash) return { ok: false };
      const win = this.contentWindow, doc = win?.document, principal = doc?.nodePrincipal;
      // ESR has no document.sandboxFlags; its chrome-only string is null only when unsandboxed.
      // A fully sandboxed document yields '' and an absent property is unknown: both fail closed.
      const unSandboxed = () =>
        doc.sandboxFlagsAsString === null &&
        (doc.sandboxFlags === 0 ||
          (doc.sandboxFlags === undefined && this.browsingContext?.sandboxFlags === 0)) &&
        (this.browsingContext?.sandboxFlags === undefined ||
          this.browsingContext.sandboxFlags === 0);
      const current = () => this.manager.isCurrentGlobal && String(this.manager.innerWindowId) === data.documentId &&
        this.browsingContext === this.browsingContext.top && this.contentWindow === win && win.document === doc &&
        (doc.visibilityState === undefined || doc.visibilityState === 'visible') &&
        principal?.isContentPrincipal && !principal.isNullPrincipal && !principal.isSystemPrincipal &&
        principal.schemeIs('https') && principal.originNoSuffix === data.origin &&
        principal.originAttributes?.privateBrowsingId === 0 &&
        unSandboxed();
      if (!current()) return { ok: false };
      const selected = selectLoginForm(doc, data.origin);
      if (!selected || !current()) return { ok: false };
      // XrayWrapper .value setter invokes Gecko's native HTMLInputElement::SetValue
      // directly without running page-defined JS property setters. Re-verify the
      // document and form between setting username and password.
      selected.username.value = data.username;
      const again = current() && selectLoginForm(doc, data.origin);
      if (!again || again.form !== selected.form || again.username !== selected.username ||
          again.password !== selected.password) return { ok: false };
      selected.password.value = data.password;
      // Notify modern SPA frameworks (React/Vue/etc.) after both values are
      // written and all security checks have already completed.
      try {
        const EventCtor = win?.Event;
        if (typeof EventCtor === 'function') {
          for (const field of [selected.username, selected.password]) {
            if (typeof field.dispatchEvent === 'function') {
              field.dispatchEvent(new EventCtor('input', { bubbles: true }));
              field.dispatchEvent(new EventCtor('change', { bubbles: true }));
            }
          }
        }
      } catch (_) {}
      return { ok: true };
    } catch (_) { return { ok: false }; }
  }
}
