/* DaliNira Gecko Host <-> embedder IPC client, protocol v1/v2.
 *
 * The embedder (Qt shell) owns a Unix-domain socket server; the host connects
 * to it. Frames are a 4-byte big-endian length (1..MAX_FRAME) followed by a
 * UTF-8 JSON object with a string "type". The first frame is the host's
 * "hello" carrying the per-launch token; until the embedder answers "welcome"
 * nothing else is accepted. See qt-shell/PROTOCOL.md.
 *
 * Only a fixed set of commands is accepted and each is validated by the
 * caller's handler; nothing received here is ever evaluated as code.
 */
"use strict";

const DngIpc = (() => {
  const PROTOCOL = 1; // Baseline hello; welcome negotiates 1 or 2.
  const sessionId = Services.uuid.generateUUID().toString().replace(/[{}-]/g, "");
  let eventSequence = 0;
  let commandSequence = 0;
  let negotiatedProtocol = 1;
  const MAX_FRAME = 64 * 1024;
  const COMMANDS = new Set(["present_window", "save_link", "print_pdf", "print_document", "snapshot", "set_muted", "set_cookie_policy", "set_preferences", "create_window", "close_window", "move_tab", "network_response", "worker_network_response", "set_privacy_policy", "clear_site_data", "get_site_data_usage", "clear_browsing_data", "set_zoom", "find", "find_clear", "permission_response", "load_internal_page", "internal_state", "internal_suggestions", "commit_internal_action", "retire_internal", "load", "back", "forward", "reload", "stop", "shutdown", "create_tab", "close_tab", "activate_tab", "load_url", "list_tabs", "cancel_request", "recover_tab", "set_shortcuts",
    "request_context_menu", "context_menu_edit", "web_app_icon", "exit_fullscreen", "page_operation", "configure_audio", "set_lifecycle", "set_view_active", "set_inactive_media", "fill_login",
    "extension_action_click", "extension_action_dismiss", "extension_update_install", "extension_manage_ubo", "extensions_list", "extension_manage",
    // <dng-test-hooks>
    ...(Services.env.get("DNG_TEST_INPUT") === "1" ? ["test_key", "test_newtab", "test_windows", "test_move_fault", "test_network", "test_context_menu", "test_page_operation", "test_lifecycle", "test_lifecycle_case", "test_ubo_ui"] : []),
    // </dng-test-hooks>
  ]);

  let input = null;
  let output = null;
  let binIn = null;
  let transport = null;
  let inBuf = new Uint8Array(0);
  let outBuf = "";
  let welcomed = false;
  let closed = false;
  let handlers = null;
  const encoder = new TextEncoder();
  const decoder = new TextDecoder("utf-8", { fatal: true });

  function close(reason) {
    if (closed) {
      return;
    }
    closed = true;
    try {
      transport?.close(Cr.NS_OK);
    } catch (e) {}
    handlers?.onClose?.(reason);
  }

  function flush() {
    if (closed || !outBuf.length) {
      return;
    }
    try {
      const written = output.write(outBuf, outBuf.length);
      outBuf = outBuf.slice(written);
    } catch (e) {
      if (e.result != Cr.NS_BASE_STREAM_WOULD_BLOCK) {
        close(`write failed: ${e.name || e}`);
        return;
      }
    }
    if (outBuf.length) {
      output.asyncWait({ onOutputStreamReady: flush }, 0, 0, Services.tm.mainThread);
    }
  }

  function send(type, data = {}) {
    if (closed || !output) {
      return false;
    }
    const envelope = welcomed && negotiatedProtocol === 3
      ? { sessionId, sequence: ++eventSequence } : {};
    const payload = encoder.encode(JSON.stringify({ ...data, ...envelope, type }));
    if (payload.length > MAX_FRAME) {
      dump(`DNG-IPC dropping oversized ${type} frame (${payload.length} bytes)\n`);
      return false;
    }
    const n = payload.length;
    let frame = String.fromCharCode((n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255);
    for (let i = 0; i < n; i += 8192) {
      frame += String.fromCharCode.apply(null, payload.subarray(i, i + 8192));
    }
    if (outBuf.length + frame.length > 1024 * 1024) { close("output queue limit"); return false; }
    outBuf += frame;
    flush();
    return true;
  }

  function dispatch(msg) {
    if (!welcomed) {
      if (
        msg.type !== "welcome" ||
        ![1, 2, 3].includes(msg.protocol) ||
        typeof msg.windowTag !== "string" ||
        !/^[0-9a-f]{32}$/.test(msg.windowTag) ||
        (msg.protocol === 3 && msg.sessionId !== sessionId) ||
        // The first display window's id: exactly when multi-window-v1 was accepted.
        (Array.isArray(msg.features) && msg.features.includes(DngDisplays.feature)
          ? typeof msg.windowId !== "string" || !/^win-[0-9a-f]{32}$/.test(msg.windowId) || msg.protocol !== 3
          : "windowId" in msg)
      ) {
        close("first frame from embedder was not a valid welcome");
        return;
      }
      negotiatedProtocol = msg.protocol;
      welcomed = true;
      DngNewTab.negotiate(msg.features);
      DngCore.negotiate(msg.features);
      DngNetwork.negotiate(msg.features);
      DngPrivacy.negotiate(msg.features);
      DngContextMenu.negotiate(msg.features);
      DngWebApp.negotiate(msg.features);
      DngFullscreen.negotiate(msg.features);
      DngPageOperations.negotiate(msg.features);
      DngPageTools.negotiate(msg.features);
      DngLogin.negotiate(msg.features);
      DngLoginCapture.negotiate(msg.features);
      DngLifecycle.negotiate(msg.features);
      DngDisplays.negotiate(msg.features);
      handlers.onWelcome(msg.windowTag, msg.windowId);
      return;
    }
    if (negotiatedProtocol === 3) {
      if (msg.sessionId !== sessionId || !Number.isSafeInteger(msg.commandSequence) ||
          msg.commandSequence <= commandSequence) {
        if (msg && typeof msg === "object") { delete msg.username; delete msg.password; }
        send("error", { code: "invalid-session-or-sequence", command: String(msg.type).slice(0, 64),
          ...(typeof msg.requestId === "string" && /^[A-Za-z0-9_-]{1,64}$/.test(msg.requestId) ? { requestId: msg.requestId } : {}) });
        return;
      }
      commandSequence = msg.commandSequence;
    }
    if (!COMMANDS.has(msg.type) || (negotiatedProtocol === 1 &&
        !["load", "back", "forward", "reload", "stop", "shutdown"].includes(msg.type))) {
      if (msg && typeof msg === "object") { delete msg.username; delete msg.password; }
      send("error", { code: "unknown-command", command: String(msg.type).slice(0, 64),
        ...(typeof msg.requestId === "string" && /^[A-Za-z0-9_-]{1,64}$/.test(msg.requestId) ? { requestId: msg.requestId } : {}) });
      return;
    }
    try {
      handlers.onCommand(msg);
    } catch (e) {
      if (msg && typeof msg === "object") { delete msg.username; delete msg.password; }
      send("error", { code: "command-failed", command: msg.type,
        ...(msg.type === "fill_login" ? {} : { message: String(e).slice(0, 200) }) });
    }
  }

  function onReadable() {
    if (closed) {
      return;
    }
    let avail;
    try {
      avail = input.available();
    } catch (e) {
      close("embedder closed the connection");
      return;
    }
    if (avail > 0) {
      const chunk = new Uint8Array(binIn.readByteArray(Math.min(avail, MAX_FRAME + 4)));
      const merged = new Uint8Array(inBuf.length + chunk.length);
      merged.set(inBuf);
      merged.set(chunk, inBuf.length);
      inBuf = merged;
      while (inBuf.length >= 4) {
        const len = ((inBuf[0] << 24) >>> 0) + (inBuf[1] << 16) + (inBuf[2] << 8) + inBuf[3];
        if (len < 1 || len > MAX_FRAME) {
          close(`invalid frame length ${len}`);
          return;
        }
        if (inBuf.length < 4 + len) {
          break;
        }
        const body = inBuf.subarray(4, 4 + len);
        let msg;
        try {
          const text = decoder.decode(body);
          body.fill(0);
          inBuf = inBuf.slice(4 + len);
          msg = JSON.parse(text);
        } catch (e) {
          body.fill(0);
          close("malformed frame");
          return;
        }
        if (!msg || typeof msg !== "object" || Array.isArray(msg) || typeof msg.type !== "string") {
          close("frame is not a typed JSON object");
          return;
        }
        dispatch(msg);
        if (closed) {
          return;
        }
      }
    }
    input.asyncWait({ onInputStreamReady: onReadable }, 0, 0, Services.tm.mainThread);
  }

  /**
   * @param {string} socketPath  embedder's Unix-domain socket
   * @param {string} tokenFile   file holding the per-launch token; deleted after reading
   * @param {object} h           { onWelcome(tag), onCommand(msg), onClose(reason) }
   */
  async function start(socketPath, tokenFile, h) {
    handlers = h;
    const token = (await IOUtils.readUTF8(tokenFile)).trim();
    await IOUtils.remove(tokenFile);
    if (!/^[0-9a-f]{64}$/.test(token)) {
      throw new Error("malformed IPC token");
    }
    const file = Cc["@mozilla.org/file/local;1"].createInstance(Ci.nsIFile);
    file.initWithPath(socketPath);
    transport = Cc["@mozilla.org/network/socket-transport-service;1"]
      .getService(Ci.nsISocketTransportService)
      .createUnixDomainTransport(file);
    output = transport.openOutputStream(0, 0, 0).QueryInterface(Ci.nsIAsyncOutputStream);
    input = transport.openInputStream(0, 0, 0).QueryInterface(Ci.nsIAsyncInputStream);
    binIn = Cc["@mozilla.org/binaryinputstream;1"].createInstance(Ci.nsIBinaryInputStream);
    binIn.setInputStream(input);
    send("hello", { protocol: PROTOCOL, supportedProtocols: [1, 2, 3], features: [DngNewTab.feature, DngCore.feature, DngNetwork.feature, DngNetwork.workerFeature, DngPrivacy.feature, DngPrivacy.overrideFeature, DngPrivacy.cookieNoticesFeature, DngPrivacy.dataFeature, DngContextMenu.feature, DngContextMenu.editFeature, DngWebApp.feature, DngFullscreen.feature, DngPageOperations.feature, DngLifecycle.feature,
      DngWebApp.identityFeature, DngNetwork.webAppNavigationFeature, DngLifecycle.discardFeature, DngPageOperations.translationFeature, DngPageOperations.audioFeature, DngPageTools.feature, DngLogin.feature,
      ...(!Services.prefs.getBoolPref("dalinira.tor.mode", false) ? [DngLoginCapture.feature] : []),
      DngDisplays.feature, DngDisplays.embeddedFeature, DngDisplays.embeddedSizeFeature, DngDisplays.tabMoveFeature, DngDisplays.privateFeature], sessionId, token, pid: Services.appinfo.processID });
    input.asyncWait({ onInputStreamReady: onReadable }, 0, 0, Services.tm.mainThread);
  }

  return {
    start,
    send,
    get sessionId() { return sessionId; },
    get protocol() { return negotiatedProtocol; },
    get connected() {
      return welcomed && !closed;
    },
  };
})();
