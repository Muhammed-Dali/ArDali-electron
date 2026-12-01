import { DaliNiraHostRegistry } from "chrome://dng/content/DaliNiraHostRegistry.sys.mjs";
export class DaliNiraWebAppParent extends JSWindowActorParent {
  receiveMessage(message) {
    try {
      DaliNiraHostRegistry.service("DngWebApp").receive(this, message);
    } catch (e) {}
  }
}
