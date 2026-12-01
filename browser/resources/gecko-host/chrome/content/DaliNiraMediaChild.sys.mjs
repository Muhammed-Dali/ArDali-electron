/* Camera, microphone and screen capture are not offered by DaliNira's Gecko
 * engine yet: every getUserMedia request is denied where it is made, in the
 * content process (as Firefox's own WebRTC actor answers it there). Without
 * an answer the page's request would wait forever.
 */
export class DaliNiraMediaChild extends JSProcessActorChild {
  observe(subject, topic) {
    if (topic !== "getUserMedia:request") return;
    let callID = "";
    try {
      callID = subject.callID;
    } catch (e) {}
    if (typeof callID === "string" && callID) {
      Services.obs.notifyObservers(null, "getUserMedia:response:deny", callID);
    }
  }
}
