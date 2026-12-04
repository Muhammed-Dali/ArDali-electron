import { DaliNiraHostRegistry } from "chrome://dng/content/DaliNiraHostRegistry.sys.mjs";
export class DaliNiraLoginCaptureParent extends JSWindowActorParent {
  receiveMessage(message) {
    try {
      DaliNiraHostRegistry.service("DngLoginCapture").receive(this, message);
    } catch (e) {}
  }
}
