"use strict";

const { BrowserActionBase } = ChromeUtils.importESModule(
  "resource://gre/modules/ExtensionActions.sys.mjs"
);
const { EventEmitter: DngActionEventEmitter } = ChromeUtils.importESModule(
  "resource://gre/modules/EventEmitter.sys.mjs"
);
const { ExtensionParent: DngActionExtensionParent } = ChromeUtils.importESModule(
  "resource://gre/modules/ExtensionParent.sys.mjs"
);
const { DaliNiraExtensionPolicy } = ChromeUtils.importESModule(
  "chrome://dng/content/DaliNiraExtensionPolicy.sys.mjs"
);
const { NetUtil: DngActionNetUtil } = ChromeUtils.importESModule(
  "resource://gre/modules/NetUtil.sys.mjs"
);
// Firefox's extension popup limits (ExtensionPopups.sys.mjs) and look: a
// rounded, bordered card sized to its content, with a soft shadow.
const POPUP_MAX_WIDTH = 800;
const POPUP_MAX_HEIGHT = 600;
const POPUP_INITIAL_WIDTH = 250;
const POPUP_INITIAL_HEIGHT = 120;
const POPUP_MARGIN = 6;
const POPUP_STYLE_ID = "dng-action-popup-style";
const POPUP_STYLE = `
panel.dng-action-popup {
  --panel-padding: 0px;
  --panel-border-radius: 8px;
  --panel-border-color: color-mix(in srgb, currentColor 22%, transparent);
  --panel-background-color: Field;
  --panel-box-shadow-margin: 6px;
  --panel-box-shadow: 0 2px 14px rgba(0, 0, 0, 0.35);
}
panel.dng-action-popup::part(content) {
  overflow: clip;
}
panel.dng-action-popup > browser {
  border-radius: 7px;
  background: transparent;
}
`;

function ensurePopupStyle(document) {
  if (document.getElementById(POPUP_STYLE_ID)) return;
  const style = document.createElementNS("http://www.w3.org/1999/xhtml", "style");
  style.id = POPUP_STYLE_ID;
  style.textContent = POPUP_STYLE;
  document.documentElement.appendChild(style);
}

class DngActionContext extends DngActionEventEmitter {
  constructor(defaults) {
    super();
    this.defaults = defaults;
    this.data = new WeakMap();
    windowTracker.addListener("progress", this);
  }

  get(target) {
    let data = this.data.get(target);
    if (!data) {
      const window = target.display?.window;
      data = Object.create(window ? this.get(window) : this.defaults());
      this.data.set(target, data);
    }
    return data;
  }

  clear(target) {
    this.data.delete(target);
  }

  onLocationChange(browser, progress, _request, _uri, flags) {
    if (!progress.isTopLevel || flags & Ci.nsIWebProgressListener.LOCATION_CHANGE_SAME_DOCUMENT) {
      return;
    }
    const tab = tabTracker.getTabForBrowser(browser);
    if (tab) {
      this.emit("location-change", tab, true);
    }
  }

  shutdown() {
    windowTracker.removeListener("progress", this);
  }
}

class DngBrowserAction extends BrowserActionBase {
  constructor(extension, api) {
    super(new DngActionContext(() => this.globals), extension);
    this.extensionAPI = api;
    this.pending = new WeakMap();
    this.installed = true;
    this.popups = new Map();
    this.onActivate = (_event, { nativeTab }) => {
      const popup = this.popups.get(nativeTab.display);
      if (popup && popup.tab !== nativeTab) popup.panel.hidePopup();
      this.updateOnChange(nativeTab);
    };
    this.onRemove = (_event, { nativeTab }) => {
      const popup = this.popups.get(nativeTab.display);
      if (popup?.tab === nativeTab) popup.panel.hidePopup();
    };
    tabTracker.on("tab-activated", this.onActivate);
    tabTracker.on("tab-removed", this.onRemove);
  }

  updateOnChange(target) {
    const tabs = DaliNiraHostRegistry.service("DngTabs");
    for (const tab of tabs?.tabs.values() ?? []) {
      if (target && target !== tab && target !== tab.display.window) {
        continue;
      }
      if (tabs.isActive(tab) && this.extension.tabManager?.canAccessTab(tab)) {
        this.publish(tab);
      }
    }
  }

  async publish(tab) {
    const generation = {};
    this.pending.set(tab, generation);
    // Badge colors may finish updating after setProperty invokes the callback.
    await Promise.resolve();
    if (this.pending.get(tab) !== generation) {
      return;
    }
    const values = this.getContextData(tab);
    const state = {
      visible: true,
      enabled: !!values.enabled,
      title: values.title.slice(0, 256),
      badge: values.badgeText.slice(0, 16),
      foreground: this.getTextColor(values),
      background: values.badgeBackgroundColor,
      icon: "",
    };
    const { icon } = DngActionExtensionParent.IconDetails.getPreferredIcon(values.icon ?? {}, this.extension, 32);
    if (icon.startsWith(this.extension.baseURI.spec) && icon.endsWith(".png")) {
      try {
        state.icon = await new Promise(resolve => {
          DngActionNetUtil.asyncFetch({
            uri: icon,
            loadingPrincipal: this.extension.principal,
            securityFlags: Ci.nsILoadInfo.SEC_REQUIRE_SAME_ORIGIN_INHERITS_SEC_CONTEXT,
            contentPolicyType: Ci.nsIContentPolicy.TYPE_IMAGE,
          }, (stream, status) => {
            try {
              const length = Components.isSuccessCode(status) ? stream.available() : 0;
              resolve(length && length <= 16384 ? tab.display.window.btoa(
                DngActionNetUtil.readInputStreamToString(stream, length)
              ) : "");
            } catch (error) {
              Cu.reportError(error);
              resolve("");
            } finally {
              stream.close();
            }
          });
        });
      } catch (error) {
        Cu.reportError(error);
      }
    }
    const tabs = DaliNiraHostRegistry.service("DngTabs");
    const ipc = DaliNiraHostRegistry.service("DngIpc");
    if (this.installed && this.pending.get(tab) === generation && tabs?.tabs.get(tab.id) === tab &&
        ipc?.connected && ipc.protocol === 3) {
      ipc.send("extension-action", { tabId: tab.id, ...state });
    }
  }

  onShutdown() {
    this.installed = false;
    tabTracker.off("tab-activated", this.onActivate);
    tabTracker.off("tab-removed", this.onRemove);
    for (const { panel } of this.popups.values()) panel.hidePopup();
    const ipc = DaliNiraHostRegistry.service("DngIpc");
    if (ipc?.connected && ipc.protocol === 3) {
      const tabs = DaliNiraHostRegistry.service("DngTabs");
      for (const tab of tabs?.tabs.values() ?? []) {
        ipc.send("extension-action", { tabId: tab.id, visible: false });
      }
    }
    super.onShutdown();
  }

  dismiss(tab) {
    const popup = this.popups.get(tab?.display);
    if (popup) popup.panel.hidePopup();
  }

  click(tab) {
    const tabs = DaliNiraHostRegistry.service("DngTabs");
    if (!tabs?.isActive(tab) || tab.closing || tab.crashed ||
        !this.extension.tabManager.canAccessTab(tab)) {
      return;
    }
    const previous = this.popups.get(tab.display);
    if (previous) {
      previous.panel.hidePopup();
      return;
    }
    const url = this.triggerClickOrPopup(tab);
    if (!url?.startsWith(this.extension.baseURI.spec)) {
      return;
    }
    const { display } = tab;
    const document = display.document;
    const popupUrl = new display.window.URL(url);
    // uBO reads this parameter before falling back to the last focused window.
    popupUrl.searchParams.set("tabId", tabTracker.getId(tab));
    ensurePopupStyle(document);
    const panel = document.createXULElement("panel");
    panel.setAttribute("type", "arrow");
    panel.classList.add("dng-action-popup");
    const browser = document.createXULElement("browser");
    browser.setAttribute("type", "content");
    browser.setAttribute("nodefaultsrc", "true");
    browser.setAttribute("disableglobalhistory", "true");
    browser.setAttribute("messagemanagergroup", "webext-browsers");
    browser.setAttribute("webextension-view-type", "popup");
    browser.setAttribute("initialBrowsingContextGroupId", this.extension.policy.browsingContextGroupId);
    if (this.extension.remote) {
      browser.setAttribute("remote", "true");
      browser.setAttribute("remoteType", this.extension.remoteType);
      browser.setAttribute("maychangeremoteness", "true");
    }
    // As Firefox: the popup takes its content's preferred size (reported by
    // ext-browser-content.js), within 800x600 and the page area, and stays
    // aligned to the top right of the page area below the toolbar.
    const maxWidth = Math.max(1, Math.min(POPUP_MAX_WIDTH, display.stack.clientWidth - 2 * POPUP_MARGIN));
    const maxHeight = Math.max(1, Math.min(POPUP_MAX_HEIGHT, display.stack.clientHeight - 2 * POPUP_MARGIN));
    let width = Math.min(POPUP_INITIAL_WIDTH, maxWidth);
    let height = Math.min(POPUP_INITIAL_HEIGHT, maxHeight);
    const offsetX = () => Math.max(0, display.stack.clientWidth - width - POPUP_MARGIN);
    const applySize = () => {
      browser.style.width = width + "px";
      browser.style.height = height + "px";
    };
    applySize();
    const close = () => panel.hidePopup();
    const cleanup = () => {
      if (this.popups.get(display)?.panel === panel) this.popups.delete(display);
      display.window.removeEventListener("unload", cleanup);
      panel.remove();
    };
    panel.addEventListener("popuphidden", cleanup, { once: true });
    panel.addEventListener("popupshown", () => {
      // The content size may have arrived while the panel was still opening:
      // place it again so its right edge stays inside the page area.
      panel.moveToAnchor(display.stack, "overlap", offsetX(), POPUP_MARGIN);
      browser.focus();
    }, { once: true });
    display.window.addEventListener("unload", cleanup, { once: true });
    browser.addEventListener("DOMWindowClose", event => {
      if (event.target !== browser) return;
      event.preventDefault();
      close();
    });
    browser.addEventListener("oop-browser-crashed", close);
    panel.appendChild(browser);
    this.popups.set(display, { tab, panel });
    let loaded = false;
    const loadPopup = () => {
      if (loaded || this.popups.get(display)?.panel !== panel || !browser.messageManager) return;
      loaded = true;
      browser.removeEventListener("XULFrameLoaderCreated", loadPopup);
      try {
        DngActionExtensionParent.apiManager.emit("extension-browser-inserted", browser);
        const mm = browser.messageManager;
        mm.addMessageListener("Extension:BrowserResized", ({ data }) => {
          if (this.popups.get(display)?.panel !== panel) return;
          const w = Number(data?.width), h = Number(data?.height);
          if (!Number.isFinite(w) || !Number.isFinite(h) || w < 1 || h < 1) return;
          width = Math.min(Math.ceil(w), maxWidth);
          height = Math.min(Math.ceil(h), maxHeight);
          applySize();
          if (panel.state === "open" || panel.state === "showing")
            panel.moveToAnchor(display.stack, "overlap", offsetX(), POPUP_MARGIN);
        });
        mm.addMessageListener("Extension:BrowserBackgroundChanged", ({ data }) => {
          const background = typeof data?.background === "string" ? data.background : "";
          // A computed CSS color from the popup document only.
          if (/^(rgba?|color)\([0-9a-z.,% \-]*\)$|^#[0-9a-f]{3,8}$/i.test(background))
            panel.style.setProperty("--panel-background-color", background);
        });
        mm.loadFrameScript("chrome://extensions/content/ext-browser-content.js", false, true);
        mm.sendAsyncMessage("Extension:InitBrowser", {
          allowScriptsToClose: true, fixedWidth: false, maxWidth, maxHeight, stylesheets: [],
        });
        browser.loadURI(Services.io.newURI(popupUrl.href), { triggeringPrincipal: this.extension.principal });
      } catch (error) {
        Cu.reportError(error);
        close();
        cleanup();
      }
    };
    browser.addEventListener("XULFrameLoaderCreated", loadPopup);
    try {
      document.documentElement.appendChild(panel);
      if (this.popups.get(display)?.panel === panel) {
        panel.openPopup(display.stack, "overlap", offsetX(), POPUP_MARGIN);
        if (browser.messageManager) loadPopup();
      }
    } catch (error) {
      cleanup();
      throw error;
    }
  }

  getTab(tabId) {
    const tab = tabTracker.getTab(tabId);
    if (!this.extension.tabManager.canAccessTab(tab)) {
      throw new ExtensionError("Extension cannot access this tab");
    }
    return tab;
  }

  // <dng-test-hooks>
  testOpenDashboard() {
    return openOptionsPage(this.extension);
  }
  // </dng-test-hooks>

  getWindow(windowId) {
    const window = windowTracker.getWindow(windowId);
    if (!this.extension.privateBrowsingAllowed && PrivateBrowsingUtils.isWindowPrivate(window)) {
      throw new ExtensionError("Extension cannot access this window");
    }
    return window;
  }

  dispatchClick(tab) {
    this.extensionAPI.emit("click", tab);
  }
}

this.browserAction = class extends ExtensionAPIPersistent {
  async onManifestEntry() {
    if (!DaliNiraExtensionPolicy.allowed(this.extension.id)) {
      return;
    }
    this.action = new DngBrowserAction(this.extension, this);
    await this.action.loadIconData();
    DaliNiraHostRegistry.browserAction = this.action;
    this.action.updateOnChange();
  }

  onShutdown() {
    if (DaliNiraHostRegistry.browserAction === this.action) {
      DaliNiraHostRegistry.browserAction = null;
    }
    this.action?.onShutdown();
  }

  PERSISTENT_EVENTS = {
    onClicked({ fire }) {
      const listener = async (_event, tab) => {
        if (fire.wakeup) {
          await fire.wakeup();
        }
        if (tabTracker.getTabForBrowser(tab.browser) === tab &&
            this.extension.tabManager.canAccessTab(tab)) {
          fire.sync(this.extension.tabManager.convert(tab));
        }
      };
      this.on("click", listener);
      return {
        unregister: () => this.off("click", listener),
        convert: nextFire => { fire = nextFire; },
      };
    },
  };

  getAPI(context) {
    if (!this.action) {
      return {};
    }
    return {
      browserAction: {
        ...this.action.api(context),
        onClicked: new EventManager({
          context,
          module: "browserAction",
          event: "onClicked",
          inputHandling: true,
          extensionApi: this,
        }).api(),
      },
    };
  }
};
