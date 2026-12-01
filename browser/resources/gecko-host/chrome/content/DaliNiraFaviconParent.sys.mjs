import { DaliNiraHostRegistry } from "chrome://dng/content/DaliNiraHostRegistry.sys.mjs";
export class DaliNiraFaviconParent extends JSWindowActorParent {
  receiveMessage(message) {
    try {
      DaliNiraHostRegistry.service("DngCore").receiveFavicon(this, message);
    } catch (e) {}
  }
}
