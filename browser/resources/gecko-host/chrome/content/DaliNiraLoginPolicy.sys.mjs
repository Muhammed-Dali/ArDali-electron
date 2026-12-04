/* Conservative form selection for an eventual native-consented fill. This
 * module never reads field values and never selects an iframe or shadow tree.
 *
 * Only rendered (visible) fields take part in the selection: pages such as
 * github.com/login carry hidden honeypot text inputs next to the real
 * username field, and counting them made every such form ambiguous. Hidden
 * fields are ignored and can never be returned, so they are never filled. */
export function selectLoginForm(doc, expectedOrigin) {
  try {
    if (!doc || typeof expectedOrigin !== 'string' || !expectedOrigin.startsWith('https://')) return null;
    // A document base target can override an otherwise empty form target.
    if (doc.querySelector('base[target]')) return null;
    const isInput = e => String(e?.localName).toLowerCase() === 'input';
    const typeOf = e => String(e.type).toLowerCase();
    // Rendered: connected, not hidden/inert/display:none/invisible/transparent
    // anywhere up the ancestor chain, and with a non-empty layout box.
    const rendered = e => {
      try {
        if (!e || !e.isConnected) return false;
        for (let node = e; node; node = node.parentElement) {
          const style = doc.defaultView.getComputedStyle(node);
          if (node.hidden || node.inert || style.display === 'none' || style.visibility !== 'visible' ||
              !(Number(style.opacity) > 0)) return false;
        }
        const rect = e.getBoundingClientRect();
        return rect.width > 0 && rect.height > 0 && e.getClientRects().length > 0;
      } catch (_) { return false; }
    };
    const forms = Array.from(doc.forms);
    // Exactly one form may hold a visible password field; a second visible
    // password form anywhere on the page is ambiguous.
    const candidates = forms.filter(form => Array.from(form.elements).some(e =>
      isInput(e) && typeOf(e) === 'password' && rendered(e)));
    if (candidates.length !== 1) return null;
    const form = candidates[0];
    const action = new URL(form.action, doc.documentURI);
    if (action.protocol !== 'https:' || action.origin !== expectedOrigin || action.username || action.password ||
        String(form.method).toLowerCase() !== 'post' ||
        !['', '_self'].includes(String(form.target).toLowerCase())) return null;
    // Any per-submit override is ambiguous, even if it currently looks safe.
    if (Array.from(form.elements).some(e => ['formaction', 'formmethod', 'formtarget'].some(a => e.hasAttribute(a)))) return null;
    const inputs = Array.from(form.elements).filter(isInput);
    // Count only visible fields: exactly one visible password and exactly one
    // visible text/email field. A visible read-only or disabled extra field
    // still counts (and makes the form ambiguous).
    const passwords = inputs.filter(e => typeOf(e) === 'password' && rendered(e));
    const users = inputs.filter(e => ['text', 'email'].includes(typeOf(e)) && rendered(e));
    if (passwords.length !== 1 || users.length !== 1) return null;
    const [password] = passwords, [username] = users;
    const usable = e => e.form === form && !e.disabled && !e.readOnly && !e.matches(':disabled');
    if (!usable(username) || !usable(password)) return null;
    // Change, registration and one-time-code forms are deliberately excluded.
    const tokens = e => String(e.autocomplete || '').toLowerCase().split(/\s+/);
    if (tokens(password).some(t => t === 'new-password' || t === 'one-time-code') ||
        tokens(username).some(t => t === 'new-password' || t === 'one-time-code')) return null;
    return { form, username, password };
  } catch (_) { return null; }
}
