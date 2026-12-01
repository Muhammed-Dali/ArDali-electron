/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

/* DaliNira's WebExtension application layer (parent process, extension API
 * global). Firefox supplies this layer in browser/components/extensions
 * (tabbrowser) and GeckoView in mobile/shared/components/extensions; this
 * file is modeled on GeckoView's ext-android.js.
 *
 * It maps DaliNira's host tabs (DngTabs records, chrome://dng/content/tabs.js)
 * and display windows (windowtype "dalinira:geckohost") to the toolkit
 * trackers that webRequest, webNavigation, scripting, runtime and the tabs and
 * windows APIs rely on (apiManager.global.tabTracker / windowTracker, and
 * extension.tabManager / windowManager).
 *
 * Only extensions reach this code; web content never does. It observes the
 * host (the display windows' browser stacks) and never changes how the host
 * creates, moves or closes tabs. Tab ids are integers issued here, once per
 * DaliNira tab record, and never reused within a session.
 */
"use strict";

ChromeUtils.defineESModuleGetters(this, {
  PrivateBrowsingUtils: "resource://gre/modules/PrivateBrowsingUtils.sys.mjs",
});
var { DaliNiraHostRegistry } = ChromeUtils.importESModule(
  "chrome://dng/content/DaliNiraHostRegistry.sys.mjs"
);
var { ExtensionUtils } = ChromeUtils.importESModule(
  "resource://gre/modules/ExtensionUtils.sys.mjs"
);
var { DefaultWeakMap } = ExtensionUtils;
var { defineLazyGetter } = ExtensionCommon;

const DNG_DISPLAY_TYPE = "dalinira:geckohost";
const DngBrowserStatusFilter = Components.Constructor(
  "@mozilla.org/appshell/component/browser-status-filter;1",
  "nsIWebProgress",
  "addProgressListener"
);
const DNG_PROGRESS_FLAGS =
  Ci.nsIWebProgress.NOTIFY_STATE_ALL | Ci.nsIWebProgress.NOTIFY_LOCATION;

// The host's services, once its controller registered them.
function dngService(name) {
  const service = DaliNiraHostRegistry.service(name);
  if (!service) {
    throw new ExtensionError("The DaliNira host is not ready");
  }
  return service;
}
function dngTabsOrNull() {
  return DaliNiraHostRegistry.service("DngTabs");
}
// A DaliNira tab record is live while the host registry still holds it.
function dngIsLive(record) {
  return !!record && dngTabsOrNull()?.tabs.get(record.id) === record;
}
function dngStack(window) {
  return window?.document?.getElementById("browser-stack") ?? null;
}
// The tab browsers of a display window (placeholders of a tab move and the
// print browser are not tabs: the host registry does not hold them).
function dngTabBrowsers(window) {
  const tabs = dngTabsOrNull();
  const stack = dngStack(window);
  if (!tabs || !stack) {
    return [];
  }
  return [...stack.children].filter(
    node => node.localName === "browser" && tabs.tabForBrowser(node)
  );
}
function dngDisplayOf(window) {
  const tabs = dngService("DngTabs");
  for (const record of tabs.tabs.values()) {
    if (record.display.window === window) {
      return record.display;
    }
  }
  return dngService("DngDisplays").primary;
}

// A web progress listener over every tab browser of one display window, the
// equivalent of tabbrowser's addTabsProgressListener: the listener receives
// the browser first, as WindowTrackerBase listeners expect.
class DngWindowProgress {
  constructor(window, listener) {
    this.window = window;
    this.listener = listener;
    this.browsers = new Map(); // browser -> { filter, target }
    const stack = dngStack(window);
    this.observer = stack ? new window.MutationObserver(() => this.sync()) : null;
    this.observer?.observe(stack, { childList: true });
    this.sync();
  }
  sync() {
    const live = new Set(dngTabBrowsers(this.window));
    for (const browser of [...this.browsers.keys()]) {
      if (!live.has(browser)) {
        this.detach(browser);
      }
    }
    for (const browser of live) {
      if (!this.browsers.has(browser)) {
        this.attach(browser);
      }
    }
  }
  attach(browser) {
    const listener = this.listener;
    const target = {
      QueryInterface: ChromeUtils.generateQI([
        "nsIWebProgressListener",
        "nsISupportsWeakReference",
      ]),
      onStateChange(webProgress, request, stateFlags, status) {
        listener.onStateChange?.(browser, webProgress, request, stateFlags, status);
      },
      onLocationChange(webProgress, request, locationURI, flags) {
        listener.onLocationChange?.(browser, webProgress, request, locationURI, flags);
      },
      onProgressChange() {},
      onStatusChange() {},
      onSecurityChange() {},
      onContentBlockingEvent() {},
    };
    try {
      const filter = new DngBrowserStatusFilter(target, DNG_PROGRESS_FLAGS);
      browser.addProgressListener(filter, DNG_PROGRESS_FLAGS);
      this.browsers.set(browser, { filter, target });
    } catch (e) {
      Cu.reportError(e);
    }
  }
  detach(browser) {
    const entry = this.browsers.get(browser);
    this.browsers.delete(browser);
    if (!entry) {
      return;
    }
    try {
      entry.filter.removeProgressListener(entry.target, DNG_PROGRESS_FLAGS);
    } catch (e) {}
    try {
      browser.removeProgressListener(entry.filter);
    } catch (e) {}
  }
  destroy() {
    this.observer?.disconnect();
    for (const browser of [...this.browsers.keys()]) {
      this.detach(browser);
    }
  }
}

class DngWindowTracker extends WindowTrackerBase {
  constructor(...args) {
    super(...args);
    this.dngProgress = new DefaultWeakMap(() => new Map());
  }

  isBrowserWindow(window) {
    const { documentElement } = window.document;
    return documentElement?.getAttribute("windowtype") === DNG_DISPLAY_TYPE;
  }

  // The display window of the tab the embedder last selected: DaliNira's Qt
  // window owns focus, so Gecko's window z-order is not the user's.
  get topWindow() {
    const tabs = dngTabsOrNull();
    const active = tabs?.tabs.get(tabs.activeId);
    const window = active?.display?.window;
    if (window && !window.closed) {
      return window;
    }
    return Services.wm.getMostRecentWindow(DNG_DISPLAY_TYPE);
  }

  get topNonPBWindow() {
    const window = this.topWindow;
    if (window && !PrivateBrowsingUtils.isWindowPrivate(window)) {
      return window;
    }
    return Services.wm.getMostRecentNonPBWindow(DNG_DISPLAY_TYPE);
  }

  addProgressListener(window, listener) {
    const listeners = this.dngProgress.get(window);
    if (!listeners.has(listener)) {
      listeners.set(listener, new DngWindowProgress(window, listener));
    }
  }

  removeProgressListener(window, listener) {
    const listeners = this.dngProgress.get(window);
    listeners.get(listener)?.destroy();
    listeners.delete(listener);
  }
}

class DngTabTracker extends TabTrackerBase {
  constructor(...args) {
    super(...args);
    this.dngIds = new WeakMap(); // record -> integer id
    this.dngRecords = new Map(); // integer id -> record
    this.dngNextId = 1;
    this.dngKnown = new WeakMap(); // browser element -> record
    this.dngSeen = new WeakSet(); // records already reported as created
    this.dngObservers = new WeakMap(); // display window -> MutationObserver
    this.dngActive = new WeakMap(); // display window -> active integer id
  }

  init() {
    if (this.initialized) {
      return;
    }
    this.initialized = true;
    windowTracker.addOpenListener(window => this.dngWatch(window));
    windowTracker.addCloseListener(window => this.dngUnwatch(window));
    for (const window of windowTracker.browserWindows()) {
      this.dngWatch(window);
    }
  }

  dngWatch(window) {
    const stack = dngStack(window);
    if (!stack || this.dngObservers.has(window)) {
      return;
    }
    // Tabs present before the first listener are not reported as created.
    for (const browser of dngTabBrowsers(window)) {
      const record = dngTabsOrNull()?.tabForBrowser(browser);
      if (record) {
        this.dngKnown.set(browser, record);
        this.dngSeen.add(record);
      }
    }
    const active = this.dngActiveRecord(window);
    if (active) {
      this.dngActive.set(window, this.getId(active));
    }
    const observer = new window.MutationObserver(mutations =>
      this.dngMutations(window, mutations)
    );
    observer.observe(stack, {
      childList: true,
      subtree: true,
      attributes: true,
      attributeFilter: ["primary"],
    });
    this.dngObservers.set(window, observer);
  }

  dngUnwatch(window) {
    this.dngObservers.get(window)?.disconnect();
    this.dngObservers.delete(window);
    for (const [id, record] of [...this.dngRecords]) {
      if (record.display?.window === window && !dngIsLive(record)) {
        this.dngRemoved(record, id, window, true);
      }
    }
  }

  dngActiveRecord(window) {
    const tabs = dngTabsOrNull();
    for (const record of tabs?.tabs.values() ?? []) {
      if (record.display.window === window && tabs.isActive(record)) {
        return record;
      }
    }
    return null;
  }

  dngRemoved(record, id, window, isWindowClosing) {
    this.dngRecords.delete(id);
    this.emit("tab-removed", {
      nativeTab: record,
      tabId: id,
      windowId: windowTracker.getId(window),
      isWindowClosing,
    });
  }

  dngMutations(window, mutations) {
    const tabs = dngTabsOrNull();
    if (!tabs) {
      return;
    }
    for (const mutation of mutations) {
      if (mutation.type !== "childList") {
        continue;
      }
      for (const node of mutation.removedNodes) {
        const record = this.dngKnown.get(node);
        if (!record || node.isConnected) {
          continue;
        }
        this.dngKnown.delete(node);
        // A tab move or a browser swap keeps the record: only a closed tab
        // leaves the registry.
        if (!dngIsLive(record) && this.dngIds.has(record)) {
          this.dngRemoved(record, this.dngIds.get(record), window,
            !!record.display?.closing);
        }
      }
      for (const node of mutation.addedNodes) {
        if (node.localName !== "browser") {
          continue;
        }
        const record = tabs.tabForBrowser(node);
        if (!record) {
          continue;
        }
        this.dngKnown.set(node, record);
        if (!this.dngSeen.has(record)) {
          this.dngSeen.add(record);
          this.emit("tab-created", { nativeTab: record });
        }
      }
    }
    // The host marks the selected browser of a display "primary".
    const active = this.dngActiveRecord(window);
    if (active) {
      const tabId = this.getId(active);
      const previousTabId = this.dngActive.get(window);
      if (previousTabId !== tabId) {
        this.dngActive.set(window, tabId);
        this.emit("tab-activated", {
          nativeTab: active,
          tabId,
          previousTabId,
          windowId: windowTracker.getId(window),
          isPrivate: PrivateBrowsingUtils.isBrowserPrivate(active.browser),
        });
      }
    }
  }

  getId(nativeTab) {
    let id = this.dngIds.get(nativeTab);
    if (!id) {
      id = this.dngNextId++;
      this.dngIds.set(nativeTab, id);
      this.dngRecords.set(id, nativeTab);
    }
    return id;
  }

  getTab(id, default_ = undefined) {
    const record = this.dngRecords.get(id);
    if (dngIsLive(record)) {
      return record;
    }
    if (default_ !== undefined) {
      return default_;
    }
    throw new ExtensionError(`Invalid tab ID: ${id}`);
  }

  getTabForBrowser(browser) {
    return dngTabsOrNull()?.tabForBrowser(browser) ?? null;
  }

  // Called for every network request (webRequest, proxy) and extension view:
  // background pages and popups are not tabs (-1).
  // The host's tab record knows its display window; the element's ownerGlobal
  // is not reliable from this scope.
  getBrowserData(browser) {
    const record = browser ? this.getTabForBrowser(browser) : null;
    if (!record) {
      return { tabId: -1, windowId: -1 };
    }
    const window = record.display?.window ?? browser.ownerGlobal;
    return {
      tabId: this.getId(record),
      windowId: window ? windowTracker.getId(window) : -1,
    };
  }

  get activeTab() {
    const tabs = dngTabsOrNull();
    const record = tabs?.tabs.get(tabs.activeId);
    return record ?? null;
  }
}

const windowTracker = new DngWindowTracker();
const tabTracker = new DngTabTracker();

Object.assign(global, { tabTracker, windowTracker });

class Tab extends TabBase {
  get _favIconUrl() {
    return undefined;
  }
  get attention() {
    return false;
  }
  get audible() {
    return undefined;
  }
  get autoDiscardable() {
    return true;
  }
  get browser() {
    return this.nativeTab.browser;
  }
  get cookieStoreId() {
    const userContextId =
      Number(this.browser.getAttribute("usercontextid")) || 0;
    return getCookieStoreIdForTab(this, { userContextId });
  }
  get discarded() {
    return !!this.nativeTab.lifecycleDiscarded;
  }
  get height() {
    return this.browser.clientHeight;
  }
  get width() {
    return this.browser.clientWidth;
  }
  get hidden() {
    return false;
  }
  get incognito() {
    return PrivateBrowsingUtils.isBrowserPrivate(this.browser);
  }
  // The host registry's order within the display window.
  get index() {
    const tabs = dngService("DngTabs");
    const display = this.nativeTab.display;
    return [...tabs.tabs.values()]
      .filter(record => record.display === display)
      .indexOf(this.nativeTab);
  }
  get lastAccessed() {
    return undefined;
  }
  get mutedInfo() {
    return { muted: false };
  }
  get openerTabId() {
    return undefined;
  }
  get pinned() {
    return false;
  }
  get active() {
    return dngService("DngTabs").isActive(this.nativeTab);
  }
  get highlighted() {
    return this.active;
  }
  get status() {
    return this.browser.webProgress?.isLoadingDocument ? "loading" : "complete";
  }
  get successorTabId() {
    return -1;
  }
  get groupId() {
    return -1;
  }
  get splitViewId() {
    return -1;
  }
  get window() {
    return this.nativeTab.display.window;
  }
  get windowId() {
    return windowTracker.getId(this.window);
  }
  get isArticle() {
    return false;
  }
  get isInReaderMode() {
    return false;
  }
  get sharingState() {
    return { screen: undefined, microphone: false, camera: false };
  }
}

class Window extends WindowBase {
  get type() {
    return "normal";
  }
  get focused() {
    return this.window === windowTracker.topWindow;
  }
  get top() {
    return this.window.screenY;
  }
  get left() {
    return this.window.screenX;
  }
  get width() {
    return this.window.outerWidth;
  }
  get height() {
    return this.window.outerHeight;
  }
  get incognito() {
    return PrivateBrowsingUtils.isWindowPrivate(this.window);
  }
  get alwaysOnTop() {
    return false;
  }
  get isLastFocused() {
    return this.window === windowTracker.topWindow;
  }
  get state() {
    return "normal";
  }
  *dngRecords() {
    for (const record of dngService("DngTabs").tabs.values()) {
      if (record.display.window === this.window) {
        yield record;
      }
    }
  }
  *getTabs() {
    const { tabManager } = this.extension;
    for (const record of this.dngRecords()) {
      yield tabManager.getWrapper(record);
    }
  }
  *getHighlightedTabs() {
    const active = this.activeTab;
    if (active) {
      yield active;
    }
  }
  get activeTab() {
    const { tabManager } = this.extension;
    const tabs = dngService("DngTabs");
    for (const record of this.dngRecords()) {
      if (tabs.isActive(record)) {
        return tabManager.getWrapper(record);
      }
    }
    return null;
  }
  getTabAtIndex(index) {
    const record = [...this.dngRecords()][index];
    return record ? this.extension.tabManager.getWrapper(record) : undefined;
  }
}

Object.assign(global, { Tab, Window });

class TabManager extends TabManagerBase {
  get(tabId, default_ = undefined) {
    const nativeTab = tabTracker.getTab(tabId, default_);
    if (nativeTab) {
      return this.getWrapper(nativeTab);
    }
    return default_;
  }
  addActiveTabPermission(nativeTab = tabTracker.activeTab) {
    return super.addActiveTabPermission(nativeTab);
  }
  revokeActiveTabPermission(nativeTab = tabTracker.activeTab) {
    return super.revokeActiveTabPermission(nativeTab);
  }
  canAccessTab(nativeTab) {
    return (
      this.extension.privateBrowsingAllowed ||
      !PrivateBrowsingUtils.isBrowserPrivate(nativeTab.browser)
    );
  }
  wrapTab(nativeTab) {
    return new Tab(this.extension, nativeTab, tabTracker.getId(nativeTab));
  }
}

class WindowManager extends WindowManagerBase {
  get(windowId, context) {
    const window = windowTracker.getWindow(windowId, context);
    return this.getWrapper(window);
  }
  *getAll(context) {
    for (const window of windowTracker.browserWindows()) {
      if (!this.canAccessWindow(window, context)) {
        continue;
      }
      const wrapped = this.getWrapper(window);
      if (wrapped) {
        yield wrapped;
      }
    }
  }
  wrapWindow(window) {
    return new Window(this.extension, window, windowTracker.getId(window));
  }
}

// The host loads extension tabs with the caller's principal. The embedder
// adopts the existing browser into the requested window's tab strip.
global.dngOpenTab = function dngOpenTab(url, principal, { active = true, window = null } = {}) {
  const tabs = dngService("DngTabs");
  const ipc = dngService("DngIpc");
  if (!ipc.connected || ipc.protocol < 2) {
    throw new ExtensionError("The DaliNira embedder is not connected");
  }
  const display = dngDisplayOf(window ?? windowTracker.topWindow);
  const record = tabs.create("about:blank", {
    skipLoad: true,
    source: "extension",
    display,
    openerTabId: display.activeTabId,
    activate: active,
  });
  if (url && url !== "about:blank") {
    record.browser.fixupAndLoadURIString(url, {
      loadFlags: Ci.nsIWebNavigation.LOAD_FLAGS_NONE,
      triggeringPrincipal: principal,
    });
  }
  return record;
};

// Closes a tab the way the host closes one on a page's window.close(): with
// the protocol-3 embedder the embedder decides (it may keep unsaved input).
global.dngCloseTab = function dngCloseTab(record) {
  const tabs = dngService("DngTabs");
  const ipc = dngService("DngIpc");
  if (ipc.connected && ipc.protocol === 3) {
    ipc.send("view-close-requested", { tabId: record.id });
  } else if (ipc.connected && ipc.protocol >= 2) {
    tabs.close(record.id);
  } else {
    throw new ExtensionError("The DaliNira embedder is not connected");
  }
};

/* eslint-disable mozilla/balanced-listeners */
extensions.on("startup", (type, extension) => {
  defineLazyGetter(extension, "tabManager", () => new TabManager(extension));
  defineLazyGetter(extension, "windowManager", () => new WindowManager(extension));
});
/* eslint-enable mozilla/balanced-listeners */

global.openOptionsPage = async extension => {
  const { optionsPageProperties } = extension;
  if (!optionsPageProperties?.page) {
    throw new ExtensionError("No options page");
  }
  // Embedded options (about:addons) do not exist in DaliNira: always a tab.
  const window = extension.privateBrowsingAllowed ? windowTracker.topWindow : windowTracker.topNonPBWindow;
  if (!window) {
    throw new ExtensionError("No DaliNira window");
  }
  dngOpenTab(optionsPageProperties.page, extension.principal, { window });
};
