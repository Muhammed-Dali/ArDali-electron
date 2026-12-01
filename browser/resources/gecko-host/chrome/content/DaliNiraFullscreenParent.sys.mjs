/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* Element fullscreen (fullscreen-v1), parent side. Adapted from Firefox's
 * browser/actors/DOMFullscreenParent.sys.mjs and the DOM fullscreen part of
 * browser/base/content/browser-fullScreenAndPointerLock.js (FullScreen.
 * enterDomFullscreen, cleanupDomFullscreen, _getNextMsgRecipientActor). The
 * host has neither: its display windows hold the remote browsers, and the
 * session controller (fullscreen.js) decides whether a tab may be fullscreen
 * and tells DaliNira, which takes its own window fullscreen. With
 * full-screen-api.ignore-widgets the display window's widget never changes.
 */
import { DaliNiraHostRegistry } from "chrome://dng/content/DaliNiraHostRegistry.sys.mjs";

const ACTOR = "DaliNiraFullscreen";

function controller() {
  return DaliNiraHostRegistry.service("DngFullscreen");
}

// The first ancestor of aActor in another process, with the browsing context
// of its in-process child; else [request origin, null]. [null, null] when
// the actor to message is gone or in the BFCache.
function nextMsgRecipientActor(aActor, aUseCache) {
  if (aUseCache && aActor.nextMsgRecipient) {
    let nextMsgRecipient = aActor.nextMsgRecipient;
    while (nextMsgRecipient) {
      let [actor] = nextMsgRecipient;
      if (
        !actor.hasBeenDestroyed() &&
        actor.windowContext &&
        !actor.windowContext.isInBFCache
      ) {
        return nextMsgRecipient;
      }
      nextMsgRecipient = actor.nextMsgRecipient;
    }
  }

  if (aActor.hasBeenDestroyed()) {
    return [null, null];
  }

  let childBC = aActor.browsingContext;
  let parentBC = childBC.parent;
  while (parentBC) {
    if (!childBC.currentWindowGlobal || !parentBC.currentWindowGlobal) {
      break;
    }
    if (childBC.currentWindowGlobal.osPid == parentBC.currentWindowGlobal.osPid) {
      childBC = parentBC;
      parentBC = childBC.parent;
    } else {
      break;
    }
  }

  let target = null;
  let inProcessBC = null;
  if (parentBC && parentBC.currentWindowGlobal) {
    target = parentBC.currentWindowGlobal.getActor(ACTOR);
    inProcessBC = childBC;
    aActor.nextMsgRecipient = [target, inProcessBC];
  } else {
    target = aActor.requestOrigin;
  }

  if (!target || target.hasBeenDestroyed() || target.windowContext?.isInBFCache) {
    return [null, null];
  }
  return [target, inProcessBC];
}

// Called synchronously inside a fullscreen change: exit asynchronously.
function abortEnterFullscreen(aWindow) {
  aWindow.setTimeout(() => aWindow.document.exitFullscreen().catch(() => {}), 0);
}

function enterDomFullscreen(aWindow, aBrowser, aActor) {
  if (!aWindow.document.fullscreenElement) {
    aActor.requestOrigin = null;
    return;
  }

  // A remote browser's content (and every out-of-process frame between its
  // top document and the requesting frame) is asked to enter, before the
  // tab check below: the content side checks its own document again.
  if (aBrowser?.isRemoteBrowser) {
    let [targetActor, inProcessBC] = nextMsgRecipientActor(aActor, false);
    if (!targetActor) {
      abortEnterFullscreen(aWindow);
      return;
    }
    targetActor.waitingForChildEnterFullscreen = true;
    targetActor.sendAsyncMessage("DOMFullscreen:Entered", { remoteFrameBC: inProcessBC });
    if (inProcessBC) {
      // Not the request origin yet: called again for the next frame.
      return;
    }
  }

  // Only the tab DaliNira shows may be fullscreen, and DaliNira must know.
  let allowed = false;
  try {
    allowed = !!aBrowser && !!controller()?.entered(aBrowser);
  } catch (e) {}
  if (!allowed) {
    abortEnterFullscreen(aWindow);
    return;
  }
  aWindow.document.documentElement.setAttribute("inDOMFullscreen", true);
}

// Cleans up fullscreen from the request origin's first out-of-process
// ancestor up. Returns whether a child reply is awaited.
function cleanupDomFullscreen(aWindow, aActor) {
  let needToWaitForChildExit = false;
  let [target, inProcessBC] = nextMsgRecipientActor(aActor, true);
  if (target) {
    needToWaitForChildExit = true;
    target.waitingForChildExitFullscreen = true;
    target.sendAsyncMessage("DOMFullscreen:CleanUp", { remoteFrameBC: inProcessBC });
    if (inProcessBC) {
      return needToWaitForChildExit;
    }
  }
  aWindow.document.documentElement.removeAttribute("inDOMFullscreen");
  return needToWaitForChildExit;
}

export class DaliNiraFullscreenParent extends JSWindowActorParent {
  waitingForChildEnterFullscreen = false;
  waitingForChildExitFullscreen = false;
  // The route of the fullscreen request, kept for its cleanup (also after
  // this actor is destroyed).
  nextMsgRecipient = null;

  updateFullscreenWindowReference(aWindow) {
    if (aWindow.document.documentElement.hasAttribute("inDOMFullscreen")) {
      this._fullscreenWindow = aWindow;
    } else {
      delete this._fullscreenWindow;
    }
  }

  cleanupDomFullscreen(aWindow) {
    // No child reply and already out of fullscreen: no paint may follow.
    if (!cleanupDomFullscreen(aWindow, this) && !aWindow.document.fullscreen) {
      Services.obs.notifyObservers(aWindow, "fullscreen-painted");
    }
  }

  // Cleans up and restores the chrome document if this actor made the
  // original request.
  _cleanupFullscreenStateAndResumeChromeUI(aWindow) {
    this.cleanupDomFullscreen(aWindow);
    if (this.requestOrigin == this && aWindow.document.fullscreen) {
      aWindow.windowUtils.remoteFrameFullscreenReverted();
    }
  }

  didDestroy() {
    this._didDestroy = true;

    let window = this._fullscreenWindow;
    if (!window) {
      let browser = this.browsingContext.top.embedderElement;
      if (!browser) {
        return;
      }
      if (this.waitingForChildExitFullscreen || this.waitingForChildEnterFullscreen) {
        this.waitingForChildExitFullscreen = false;
        this.waitingForChildEnterFullscreen = false;
        // Destroyed while waiting for the child: clean up anyway.
        this._cleanupFullscreenStateAndResumeChromeUI(browser.documentGlobal);
      }
      if (this != this.requestOrigin) {
        this.removeListeners(browser.documentGlobal);
      }
      return;
    }

    if (this.waitingForChildEnterFullscreen) {
      this.waitingForChildEnterFullscreen = false;
      if (window.document.fullscreen) {
        // Abort the whole transition rather than stay half fullscreen.
        window.document.exitFullscreen().catch(() => {});
        return;
      }
      this.cleanupDomFullscreen(window);
    }

    // Never leave the chrome document fullscreen (Firefox bug 1620341).
    if (window.document.documentElement.hasAttribute("inDOMFullscreen")) {
      this.cleanupDomFullscreen(window);
      if (window.windowUtils) {
        window.windowUtils.remoteFrameFullscreenReverted();
      }
    } else if (this.waitingForChildExitFullscreen) {
      this.waitingForChildExitFullscreen = false;
      this._cleanupFullscreenStateAndResumeChromeUI(window);
    }
    this.updateFullscreenWindowReference(window);
  }

  receiveMessage(aMessage) {
    let browser = this.browsingContext.top.embedderElement;
    if (!browser) {
      // The tab is gone.
      return;
    }

    let window = browser.documentGlobal;
    switch (aMessage.name) {
      case "DOMFullscreen:Request": {
        this.manager.fullscreen = true;
        this.waitingForChildExitFullscreen = false;
        this.requestOrigin = this;
        this.addListeners(window);
        window.windowUtils.remoteFrameFullscreenChanged(browser, false);
        break;
      }
      case "DOMFullscreen:NewOrigin": {
        this.updateFullscreenWindowReference(window);
        break;
      }
      case "DOMFullscreen:Entered": {
        this.manager.fullscreen = true;
        this.nextMsgRecipient = null;
        this.waitingForChildEnterFullscreen = false;
        enterDomFullscreen(window, browser, this);
        this.updateFullscreenWindowReference(window);
        break;
      }
      case "DOMFullscreen:Exit": {
        this.manager.fullscreen = false;
        this.waitingForChildEnterFullscreen = false;
        window.windowUtils.remoteFrameFullscreenReverted();
        break;
      }
      case "DOMFullscreen:Exited": {
        this.manager.fullscreen = false;
        this.waitingForChildExitFullscreen = false;
        this.cleanupDomFullscreen(window);
        this.updateFullscreenWindowReference(window);
        break;
      }
      case "DOMFullscreen:Painted": {
        this.waitingForChildExitFullscreen = false;
        Services.obs.notifyObservers(window, "fullscreen-painted");
        this.sendAsyncMessage("DOMFullscreen:Painted", {});
        break;
      }
    }
  }

  handleEvent(aEvent) {
    let window = aEvent.currentTarget;
    // The event target gives the browsing context even after this actor is
    // destroyed.
    let requestOrigin = window.browsingContext.fullscreenRequestOrigin?.get();
    if (this != requestOrigin) {
      // Only the current requester handles fullscreen events.
      this.removeListeners(window);
      return;
    }

    switch (aEvent.type) {
      case "MozDOMFullscreen:Entered": {
        // The target is the element that entered fullscreen: for a remote
        // browser, the browser itself.
        let browser;
        if (aEvent.target.documentGlobal == window) {
          browser = aEvent.target;
        } else {
          browser = aEvent.target.documentGlobal.docShell.chromeEventHandler;
        }
        enterDomFullscreen(window, browser, this);
        this.updateFullscreenWindowReference(window);
        break;
      }
      case "MozDOMFullscreen:Exited": {
        if (!this.hasBeenDestroyed() && !this.requestOrigin) {
          this.requestOrigin = this;
        }
        this.cleanupDomFullscreen(window);
        this.updateFullscreenWindowReference(window);
        // Still supposed to be fullscreen: keep listening.
        if (!this.manager.fullscreen) {
          this.removeListeners(window);
        }
        break;
      }
    }
  }

  addListeners(aWindow) {
    aWindow.addEventListener("MozDOMFullscreen:Entered", this, /* useCapture */ true, /* wantsUntrusted */ false);
    aWindow.addEventListener("MozDOMFullscreen:Exited", this, /* useCapture */ true, /* wantsUntrusted */ false);
  }

  removeListeners(aWindow) {
    aWindow.removeEventListener("MozDOMFullscreen:Entered", this, true);
    aWindow.removeEventListener("MozDOMFullscreen:Exited", this, true);
  }

  // The actor of the original fullscreen enter or exit request, kept on the
  // display window's browsing context.
  get requestOrigin() {
    let chromeBC = this.browsingContext.topChromeWindow?.browsingContext;
    let requestOrigin = chromeBC?.fullscreenRequestOrigin;
    return requestOrigin && requestOrigin.get();
  }

  set requestOrigin(aActor) {
    let chromeBC = this.browsingContext.topChromeWindow?.browsingContext;
    if (!chromeBC) {
      return;
    }
    if (aActor) {
      chromeBC.fullscreenRequestOrigin = Cu.getWeakReference(aActor);
    } else {
      delete chromeBC.fullscreenRequestOrigin;
    }
  }

  hasBeenDestroyed() {
    if (this._didDestroy) {
      return true;
    }
    // didDestroy is not always called: a destroyed actor has no context.
    try {
      return !this.browsingContext;
    } catch {
      return true;
    }
  }
}
