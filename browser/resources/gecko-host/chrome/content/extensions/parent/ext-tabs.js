/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

/* The tabs API over DaliNira's host tabs (modeled on GeckoView's
 * mobile/shared/components/extensions/ext-tabs.js). The trackers and the
 * dngOpenTab/dngCloseTab helpers are in ../ext-dalinira.js.
 *
 * Phase 0 scope (docs/research/gecko/WEBEXTENSIONS-UBO-FEASIBILITY.md): what
 * uBlock Origin uses. Tab moves, discarding, muting, zoom and captures are not
 * offered; they reject with an ExtensionError instead of acting partially.
 */
"use strict";

this.tabs = class extends ExtensionAPI {
  getAPI(context) {
    const { extension } = context;
    const { tabManager } = extension;

    function getTabOrActive(tabId) {
      const nativeTab = tabId !== null ? tabTracker.getTab(tabId) : tabTracker.activeTab;
      if (!nativeTab || !tabManager.canAccessTab(nativeTab)) {
        throw new ExtensionError(
          tabId === null ? "Cannot access activeTab" : `Invalid tab ID: ${tabId}`
        );
      }
      return nativeTab;
    }

    async function promiseTabWhenReady(tabId) {
      const nativeTab = getTabOrActive(tabId);
      await tabTracker.awaitTabReady(nativeTab);
      return tabManager.getWrapper(nativeTab);
    }

    // Only web pages and this extension's own pages; never chrome, file,
    // data or javascript URLs (checkLoadURL), as in Firefox.
    function checkedURL(url) {
      url = context.uri.resolve(url);
      if (
        !ExtensionUtils.isExtensionUrl(url) &&
        !context.checkLoadURL(url, { dontReportErrors: true })
      ) {
        throw new ExtensionError(`Illegal URL: ${url}`);
      }
      if (ExtensionUtils.isExtensionUrl(url) && !url.startsWith(extension.baseURL)) {
        throw new ExtensionError(`Illegal URL: ${url}`);
      }
      return url;
    }

    function tabEvent(name, event, convert) {
      return new EventManager({
        context,
        name,
        register: fire => {
          const listener = (eventName, data) => {
            if (data.nativeTab && !tabManager.canAccessTab(data.nativeTab)) {
              return;
            }
            convert(fire, data);
          };
          tabTracker.on(event, listener);
          return () => tabTracker.off(event, listener);
        },
      }).api();
    }

    function unsupportedEvent(name) {
      return new EventManager({ context, name, register: () => () => {} }).api();
    }

    function unsupported(name) {
      return () => Promise.reject(new ExtensionError(`tabs.${name} is not supported`));
    }

    return {
      tabs: {
        onActivated: tabEvent("tabs.onActivated", "tab-activated", (fire, data) => {
          fire.async({
            tabId: data.tabId,
            previousTabId: data.previousTabId,
            windowId: data.windowId,
          });
        }),

        onHighlighted: tabEvent("tabs.onHighlighted", "tab-activated", (fire, data) => {
          fire.async({ tabIds: [data.tabId], windowId: data.windowId });
        }),

        onCreated: tabEvent("tabs.onCreated", "tab-created", (fire, data) => {
          fire.async(tabManager.convert(data.nativeTab));
        }),

        onRemoved: tabEvent("tabs.onRemoved", "tab-removed", (fire, data) => {
          fire.async(data.tabId, {
            windowId: data.windowId,
            isWindowClosing: data.isWindowClosing,
          });
        }),

        onUpdated: new EventManager({
          context,
          name: "tabs.onUpdated",
          register: fire => {
            const restricted = ["url", "favIconUrl", "title"];
            const fireForTab = (tab, changed) => {
              const changeInfo = {};
              let nonempty = false;
              for (const prop in changed) {
                if (!restricted.includes(prop) || tab.hasTabPermission) {
                  nonempty = true;
                  changeInfo[prop] = changed[prop];
                }
              }
              if (nonempty) {
                fire.async(tab.id, changeInfo, tab.convert());
              }
            };
            const statusListener = ({ browser, status, url }) => {
              const nativeTab = tabTracker.getTabForBrowser(browser);
              if (!nativeTab || !tabManager.canAccessTab(nativeTab)) {
                return;
              }
              const changed = { status };
              if (url) {
                changed.url = url;
              }
              fireForTab(tabManager.getWrapper(nativeTab), changed);
            };
            const titleListener = event => {
              const nativeTab = tabTracker.getTabForBrowser(event.target);
              if (!nativeTab || !tabManager.canAccessTab(nativeTab)) {
                return;
              }
              const tab = tabManager.getWrapper(nativeTab);
              fireForTab(tab, { title: tab.title });
            };
            windowTracker.addListener("status", statusListener);
            windowTracker.addListener("pagetitlechanged", titleListener);
            return () => {
              windowTracker.removeListener("status", statusListener);
              windowTracker.removeListener("pagetitlechanged", titleListener);
            };
          },
        }).api(),

        onAttached: unsupportedEvent("tabs.onAttached"),
        onDetached: unsupportedEvent("tabs.onDetached"),
        onMoved: unsupportedEvent("tabs.onMoved"),
        onReplaced: unsupportedEvent("tabs.onReplaced"),
        onZoomChange: unsupportedEvent("tabs.onZoomChange"),

        async create({ active, url, windowId } = {}) {
          if (active === null || active === undefined) {
            active = true;
          }
          url = url !== null && url !== undefined ? checkedURL(url) : "about:blank";
          const window =
            windowId !== null && windowId !== undefined
              ? windowTracker.getWindow(windowId, context)
              : windowTracker.getTopWindow(context);
          if (!window) {
            throw new ExtensionError("No DaliNira window");
          }
          if (PrivateBrowsingUtils.isWindowPrivate(window) && !context.privateBrowsingAllowed) {
            throw new ExtensionError("Extension does not have permission for incognito mode");
          }
          const nativeTab = dngOpenTab(url, context.principal, { active, window });
          tabTracker.addTabReadyBlocker(nativeTab);
          return tabManager.convert(nativeTab);
        },

        async remove(tabIds) {
          if (!Array.isArray(tabIds)) {
            tabIds = [tabIds];
          }
          for (const tabId of tabIds) {
            dngCloseTab(getTabOrActive(tabId));
          }
        },

        async update(tabId, { active, url } = {}) {
          const nativeTab = getTabOrActive(tabId);
          if (url !== null && url !== undefined) {
            url = checkedURL(url);
            nativeTab.browser.fixupAndLoadURIString(url, {
              loadFlags: Ci.nsIWebNavigation.LOAD_FLAGS_NONE,
              triggeringPrincipal: context.principal,
            });
          }
          if (active) {
            DaliNiraHostRegistry.service("DngTabs")?.activate(nativeTab.id);
          }
          return tabManager.convert(nativeTab);
        },

        async reload(tabId, reloadProperties) {
          const nativeTab = getTabOrActive(tabId);
          let flags = Ci.nsIWebNavigation.LOAD_FLAGS_NONE;
          if (reloadProperties?.bypassCache) {
            flags |= Ci.nsIWebNavigation.LOAD_FLAGS_BYPASS_CACHE;
          }
          nativeTab.browser.reloadWithFlags(flags);
        },

        async get(tabId) {
          return tabManager.get(tabId).convert();
        },

        async getCurrent() {
          if (context.tabId) {
            return tabManager.get(context.tabId).convert();
          }
        },

        async query(queryInfo) {
          return Array.from(tabManager.query(queryInfo, context), tab => tab.convert());
        },

        async executeScript(tabId, details) {
          const tab = await promiseTabWhenReady(tabId);
          return tab.executeScript(context, details);
        },

        async insertCSS(tabId, details) {
          const tab = await promiseTabWhenReady(tabId);
          return tab.insertCSS(context, details);
        },

        async removeCSS(tabId, details) {
          const tab = await promiseTabWhenReady(tabId);
          return tab.removeCSS(context, details);
        },

        goForward(tabId) {
          getTabOrActive(tabId).browser.goForward(false);
        },

        goBack(tabId) {
          getTabOrActive(tabId).browser.goBack(false);
        },

        duplicate: unsupported("duplicate"),
        highlight: unsupported("highlight"),
        move: unsupported("move"),
        detectLanguage: unsupported("detectLanguage"),
        captureTab: unsupported("captureTab"),
        captureVisibleTab: unsupported("captureVisibleTab"),
        setZoom: unsupported("setZoom"),
        getZoom: unsupported("getZoom"),
        setZoomSettings: unsupported("setZoomSettings"),
        getZoomSettings: unsupported("getZoomSettings"),
      },
    };
  }
};
