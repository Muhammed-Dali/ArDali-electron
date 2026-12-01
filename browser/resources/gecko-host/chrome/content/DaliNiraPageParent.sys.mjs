import { DaliNiraHostRegistry } from "chrome://dng/content/DaliNiraHostRegistry.sys.mjs";

export class DaliNiraPageParent extends JSWindowActorParent {
  receiveMessage(message) {
    if (message.name === "Page:ContentPainted") {
      try {
        const browser = this.browsingContext?.top?.embedderElement;
        const displays = DaliNiraHostRegistry.service("DngDisplays");
        const tabs = DaliNiraHostRegistry.service("DngTabs");
        const ipc = DaliNiraHostRegistry.service("DngIpc");
        const tab = tabs?.tabForBrowser(browser);
        const display = tab?.display || displays?.forBrowser(browser);
        const windowId = display?.windowId;
        if (windowId && ipc) {
          ipc.send("content-painted", {
            windowId,
            documentId: String(message.data.documentId),
            width: Number(message.data.width),
            height: Number(message.data.height),
          });
        }
      } catch (e) {
        dump("DNG-PAGE-PARENT-ERR: " + e + "\n");
      }
    }
  }
}
