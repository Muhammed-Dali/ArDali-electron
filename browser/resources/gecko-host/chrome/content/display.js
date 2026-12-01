/* A display window registers with the host's one session; the first display
 * starts the never-displayed controller (DaliNiraHostRegistry.sys.mjs). */
"use strict";
{
  // AppWindow otherwise shows this chrome window at the end of its first
  // load, before Qt can adopt it. Set its show-after-load flag now (not in
  // the load handler). Only the native container may map the display.
  window.docShell.treeOwner.QueryInterface(Ci.nsIBaseWindow).visibility = false;
  const { DaliNiraHostRegistry } = ChromeUtils.importESModule("chrome://dng/content/DaliNiraHostRegistry.sys.mjs");
  window.addEventListener("load", () => DaliNiraHostRegistry.addDisplay(window), { once: true });
  window.addEventListener("unload", () => DaliNiraHostRegistry.removeDisplay(window), { once: true });
  // A window-manager close request (AppWindow::RequestWindowClose) is never
  // the display's to grant: DaliNira closes displays, guarded, through the
  // controller (close_window, shutdown). Quit and the controller's own
  // close() do not dispatch this event.
  window.addEventListener("close", event => event.preventDefault());
}
