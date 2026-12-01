import { DaliNiraHostRegistry } from "chrome://dng/content/DaliNiraHostRegistry.sys.mjs";
export class DaliNiraContextMenuParent extends JSWindowActorParent {
  receiveMessage(message) {
    try {
      DaliNiraHostRegistry.service("DngContextMenu").receive(this, message);
    } catch (e) {}
  }
}
