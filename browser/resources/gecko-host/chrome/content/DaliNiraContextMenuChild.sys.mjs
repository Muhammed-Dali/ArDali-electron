/* What was right-clicked in an http(s) document or frame, for DaliNira's own
 * native context menus (context-menu-v1).
 *
 * Only a trusted contextmenu event the page did not handle itself is reported
 * (Shift forces it, as in Firefox), and only as data: an http(s) link and its
 * text, the selected text (never a password field's) and the pointer's screen
 * position in device pixels. This runs in the sandboxed content process; the
 * parent re-derives the tab and the document from this actor, bounds every
 * field again and decides whether DaliNira hears of it. No page script can
 * reach this actor.
 */
const MAX_URL = 8192;
const MAX_LINK_TEXT = 1024;
const MAX_SELECTION = 4096;
const TEST_INPUT = Services.env.get("DNG_TEST_INPUT") === "1";

function collapse(text, limit) {
  return String(text || "").replace(/\s+/g, " ").trim().slice(0, limit);
}

// The http(s) link the node is in (HTML a/area, SVG a), crossing shadow roots.
// DOM interfaces come from the document's window, as in Firefox's own actor.
function linkOf(win, node) {
  for (let n = node; n; n = n.parentNode || n.host) {
    if (n.nodeType !== 1) continue;
    let href = "";
    if ((win.HTMLAnchorElement.isInstance(n) || win.HTMLAreaElement.isInstance(n)) && n.hasAttribute("href")) href = n.href;
    else if (win.SVGAElement.isInstance(n) && n.href?.animVal) {
      try { href = new win.URL(n.href.animVal, n.baseURI).href; } catch (e) { href = ""; }
    }
    if (!href) continue;
    try {
      const url = new win.URL(href);
      if ((url.protocol !== "http:" && url.protocol !== "https:") || url.username || url.password ||
          !url.hostname || url.href.length > MAX_URL) return null;
      return { url: url.href, text: collapse(n.textContent || n.getAttribute("title") || "", MAX_LINK_TEXT) };
    } catch (e) {
      return null;
    }
  }
  return null;
}

// context-menu-edit-v1: the text field (input, textarea or contenteditable)
// that was right-clicked, if it can be edited. Only its kind (password or
// not) leaves this process, never its value.
const TEXT_INPUT_TYPES = new Set(["text", "search", "url", "tel", "email", "password", "number"]);
// What DaliNira's edit menu may ask for, and the editor command it runs.
const EDIT_COMMANDS = new Map([["undo", "cmd_undo"], ["cut", "cmd_cut"], ["copy", "cmd_copy"],
  ["paste", "cmd_paste"], ["delete", "cmd_delete"], ["selectAll", "cmd_selectAll"]]);

function editableOf(win, target) {
  const node = target?.nodeType === 1 ? target : target?.parentElement;
  if (!node) return null;
  const input = win.HTMLInputElement.isInstance(node);
  if (win.HTMLTextAreaElement.isInstance(node) || (input && TEXT_INPUT_TYPES.has(node.type))) {
    if (node.disabled || node.readOnly) return null;
    return { element: node, password: input && node.type === "password" };
  }
  if (node.isContentEditable) return { element: node, password: false };
  return null;
}

function selectionOf(win, target) {
  const field = target?.nodeType === 1 ? target : target?.parentElement;
  if (win.HTMLTextAreaElement.isInstance(field) || win.HTMLInputElement.isInstance(field)) {
    if (win.HTMLInputElement.isInstance(field) && field.type === "password") return "";
    try {
      const start = field.selectionStart, end = field.selectionEnd;
      if (Number.isInteger(start) && Number.isInteger(end) && end > start) return field.value.slice(start, end).slice(0, MAX_SELECTION);
    } catch (e) {}
    return "";
  }
  try { return String(win.getSelection() || "").slice(0, MAX_SELECTION); } catch (e) { return ""; }
}

export class DaliNiraContextMenuChild extends JSWindowActorChild {
  handleEvent(event) {
    if (TEST_INPUT) dump("DNG-CONTEXT-INPUT " + JSON.stringify({ event: event.type, trusted: event.isTrusted,
      button: event.button, buttons: event.buttons, prevented: event.defaultPrevented,
      documentId: String(this.manager.innerWindowId), current: this.manager.isCurrentGlobal,
      pending: !!this.pendingMenu }) + "\n");
    if (event.type === "mouseup") {
      if (event.isTrusted && event.button === 2 && this.pendingMenu) {
        const data = this.pendingMenu;
        this.pendingMenu = null;
        this.sendAsyncMessage("ContextMenu:Show", data);
      }
      return;
    }
    if (event.type !== "contextmenu" || !event.isTrusted) return;
    this.pendingMenu = null;
    this.editState = null;
    if (event.defaultPrevented && !event.shiftKey) return;  // the page shows its own menu
    const win = this.contentWindow;
    if (!win) return;
    const target = event.composedTarget;
    const link = linkOf(win, target);
    const editable = link ? null : editableOf(win, target);
    const selection = editable ? "" : selectionOf(win, target);
    const ratio = win.devicePixelRatio || 1;
    const data = {
      kind: link ? "link" : editable ? "editable" : selection.trim() ? "selection" : "page",
      linkUrl: link ? link.url : "",
      linkText: link ? link.text : "",
      selectionText: selection,
      screenX: event.screenX * ratio,
      screenY: event.screenY * ratio,
    };
    if (editable) {
      // The right-button press focused the field: the editor commands answer
      // for it. A password field never offers cut or copy.
      const enabled = name => { try { return this.docShell.isCommandEnabled(name); } catch (e) { return false; } };
      const menuId = Services.uuid.generateUUID().toString().replace(/[{}-]/g, "");
      this.editState = { menuId, element: new WeakRef(editable.element), password: editable.password };
      data.menuId = menuId;
      data.edit = { undo: enabled("cmd_undo"), cut: !editable.password && enabled("cmd_cut"),
                    copy: !editable.password && enabled("cmd_copy"), delete: enabled("cmd_delete"),
                    selectAll: enabled("cmd_selectAll") };
    }
    event.preventDefault();
    // On X11 the contextmenu can arrive on right-button press, while GTK
    // still owns the implicit pointer grab. Qt cannot grab its popup until
    // that press is released. Keyboard-triggered menus have no such grab.
    if (event.buttons & 2) this.pendingMenu = data;
    else this.sendAsyncMessage("ContextMenu:Show", data);
  }

  didDestroy() { this.pendingMenu = null; this.editState = null; }

  // context-menu-edit-v1: DaliNira's edit menu chose a command for the field
  // its menu was opened for. It runs only there: the same menu, the same
  // connected element of this document, still holding the focus (a page that
  // moved the focus elsewhere gets nothing). One command per menu.
  editCommand(data) {
    const state = this.editState;
    this.editState = null;
    const { menuId, command } = data || {};
    const element = state?.element.deref();
    const doc = this.document;
    if (!state || typeof menuId !== "string" || menuId !== state.menuId || !EDIT_COMMANDS.has(command) ||
        (state.password && (command === "cut" || command === "copy")) ||
        !element || !element.isConnected || element.ownerDocument !== doc) return;
    const active = doc.activeElement;
    const focused = active === element ||
      (element.isContentEditable && !!active && (active.contains(element) || element.contains(active)));
    if (!focused) return;
    try { this.docShell.doCommand(EDIT_COMMANDS.get(command)); } catch (e) {}
  }

  // ---- tests only (the parent forwards these under DNG_TEST_INPUT) -------------
  receiveMessage(message) {
    if (message.name === "ContextMenu:Edit") return this.editCommand(message.data);
    if (message.name === "ContextMenu:Request") {
      const { documentId, x, y, shift } = message.data || {};
      const win = this.contentWindow;
      if (!win || !this.manager.isCurrentGlobal || String(this.manager.innerWindowId) !== documentId ||
          this.browsingContext !== this.browsingContext.top || typeof shift !== "boolean" ||
          !Number.isFinite(x) || !Number.isFinite(y) || x < 0 || y < 0 || x >= win.innerWidth || y >= win.innerHeight) return;
      // The one UI intent Qt consumed. No mousedown/up/click, no script
      // payload is synthesized.
      win.synthesizeMouseEvent("contextmenu", x, y,
        { button: 2, buttons: 0, modifiers: shift ? Ci.nsIDOMWindowUtils.MODIFIER_SHIFT : 0 });
      return;
    }
    if (message.name !== "ContextMenu:Test") return;
    const win = this.contentWindow;
    const { operation, x, y, shift } = message.data || {};
    if (!win || !Number.isFinite(x) || !Number.isFinite(y)) return;
    if (operation === "inspect-input") {
      return { documentId: String(this.manager.innerWindowId), readyState: win.document.readyState,
        events: win.document.getElementById("native-input-events")?.textContent || "" };
    } else if (operation === "select") {
      const element = win.document.elementFromPoint(x, y);
      if (win.HTMLInputElement.isInstance(element) || win.HTMLTextAreaElement.isInstance(element)) {
        element.focus();
        element.select();
      } else if (element) {
        win.getSelection().selectAllChildren(element);
      }
    } else if (operation === "unselect") {
      win.getSelection().removeAllRanges();
    } else if (operation === "click") {
      const modifiers = shift ? Ci.nsIDOMWindowUtils.MODIFIER_SHIFT : 0;
      win.synthesizeMouseEvent("mousedown", x, y, { button: 2, modifiers });
      win.synthesizeMouseEvent("contextmenu", x, y, { button: 2, modifiers });
      win.synthesizeMouseEvent("mouseup", x, y, { button: 2, modifiers });
    }
  }
}
