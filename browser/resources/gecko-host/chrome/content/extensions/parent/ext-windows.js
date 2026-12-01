/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

/* The windows API over DaliNira's display windows (read side only).
 * DaliNira's Qt windows are created, focused and closed by the embedder, so an
 * extension cannot create, move or close one (Phase 0); those calls reject.
 */
"use strict";

this.windows = class extends ExtensionAPI {
  getAPI(context) {
    const { extension } = context;
    const { windowManager } = extension;

    function windowEvent(name, type, convert) {
      return new EventManager({
        context,
        name,
        register: fire => {
          const listener = window => {
            if (!windowManager.canAccessWindow(window, context)) {
              return;
            }
            convert(fire, window);
          };
          windowTracker.addListener(type, listener);
          return () => windowTracker.removeListener(type, listener);
        },
      }).api();
    }

    function unsupported(name) {
      return () => Promise.reject(new ExtensionError(`windows.${name} is not supported`));
    }

    return {
      windows: {
        onCreated: windowEvent("windows.onCreated", "domwindowopened", (fire, window) => {
          fire.async(windowManager.convert(window));
        }),

        onRemoved: windowEvent("windows.onRemoved", "domwindowclosed", (fire, window) => {
          fire.async(windowTracker.getId(window));
        }),

        // Reported from the selected tab's display (windowTracker.topWindow):
        // DaliNira's Qt window owns keyboard focus, not the Gecko display.
        onFocusChanged: new EventManager({
          context,
          name: "windows.onFocusChanged",
          register: fire => {
            let lastId = null;
            const listener = () => {
              const window = windowTracker.topWindow;
              const id =
                window && windowManager.canAccessWindow(window, context)
                  ? windowTracker.getId(window)
                  : Window.WINDOW_ID_NONE;
              if (id !== lastId) {
                lastId = id;
                fire.async(id);
              }
            };
            tabTracker.on("tab-activated", listener);
            return () => tabTracker.off("tab-activated", listener);
          },
        }).api(),

        get(windowId, getInfo) {
          const window = windowTracker.getWindow(windowId, context);
          if (!window || !context.canAccessWindow(window)) {
            return Promise.reject({ message: `Invalid window ID: ${windowId}` });
          }
          return Promise.resolve(windowManager.convert(window, getInfo));
        },

        getCurrent(getInfo) {
          const window = windowTracker.getCurrentWindow(context);
          if (!window) {
            return Promise.reject({ message: "No DaliNira window" });
          }
          return Promise.resolve(windowManager.convert(window, getInfo));
        },

        getLastFocused(getInfo) {
          const window = windowTracker.getTopWindow(context);
          if (!window) {
            return Promise.reject({ message: "No DaliNira window" });
          }
          return Promise.resolve(windowManager.convert(window, getInfo));
        },

        getAll(getInfo) {
          const { windowTypes } = getInfo ?? {};
          const windows = Array.from(windowManager.getAll(context), win => win.convert(getInfo))
            .filter(win => !windowTypes || windowTypes.includes(win.type));
          return Promise.resolve(windows);
        },

        // Focus belongs to the embedder; reporting the window as it is lets an
        // extension that only asks for focus carry on.
        update(windowId, updateInfo) {
          const window = windowTracker.getWindow(windowId, context);
          if (!window) {
            return Promise.reject({ message: `Invalid window ID: ${windowId}` });
          }
          const { left, top, width, height, state, titlePreface } = updateInfo ?? {};
          if ([left, top, width, height, state, titlePreface].some(v => v !== null && v !== undefined)) {
            return Promise.reject({ message: "windows.update can only focus a DaliNira window" });
          }
          return Promise.resolve(windowManager.convert(window));
        },

        create: unsupported("create"),
        remove: unsupported("remove"),
      },
    };
  }
};
