/* Conservative form selection for an eventual native-consented fill. This
 * module never reads field values and never selects an iframe or shadow tree. */
export function selectLoginForm(doc, expectedOrigin) {
  try {
    if (!doc || typeof expectedOrigin !== 'string' || !expectedOrigin.startsWith('https://')) return null;
    // A document base target can override an otherwise empty form target.
    if (doc.querySelector('base[target]')) return null;
    const forms = Array.from(doc.forms);
    // Multiple candidate forms, including hidden decoys, are ambiguous.
    const candidates = forms.filter(form => Array.from(form.elements).some(e =>
      String(e.localName).toLowerCase() === 'input' && String(e.type).toLowerCase() === 'password'));
    if (candidates.length !== 1) return null;
    const form = candidates[0];
    const action = new URL(form.action, doc.documentURI);
    if (action.protocol !== 'https:' || action.origin !== expectedOrigin || action.username || action.password ||
        String(form.method).toLowerCase() !== 'post' ||
        !['', '_self'].includes(String(form.target).toLowerCase())) return null;
    // Any per-submit override is ambiguous, even if it currently looks safe.
    if (Array.from(form.elements).some(e => ['formaction', 'formmethod', 'formtarget'].some(a => e.hasAttribute(a)))) return null;
    const inputs = Array.from(form.elements).filter(e => String(e.localName).toLowerCase() === 'input');
    const passwords = inputs.filter(e => String(e.type).toLowerCase() === 'password');
    const users = inputs.filter(e => ['text', 'email'].includes(String(e.type).toLowerCase()));
    if (passwords.length !== 1 || users.length !== 1) return null;
    const [password] = passwords, [username] = users;
    const visible = e => {
      for (let node = e; node; node = node.parentElement) {
        const style = doc.defaultView.getComputedStyle(node);
        if (node.hidden || node.inert || style.display === 'none' || style.visibility !== 'visible' ||
            !(Number(style.opacity) > 0)) return false;
      }
      const rect = e.getBoundingClientRect();
      return e.isConnected && !e.disabled && !e.readOnly && !e.matches(':disabled') && e.form === form &&
        rect.width > 0 && rect.height > 0 && e.getClientRects().length > 0;
    };
    if (!visible(username) || !visible(password)) return null;
    // Change, registration and one-time-code forms are deliberately excluded.
    const tokens = e => String(e.autocomplete || '').toLowerCase().split(/\s+/);
    if (tokens(password).some(t => t === 'new-password' || t === 'one-time-code') ||
        tokens(username).some(t => t === 'new-password' || t === 'one-time-code')) return null;
    return { form, username, password };
  } catch (_) { return null; }
}
