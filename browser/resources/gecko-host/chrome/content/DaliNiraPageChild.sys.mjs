import { checkUnsavedInput } from "chrome://dng/content/UnsavedInput.sys.mjs";
import { createTranslationRuntime } from "chrome://dng/content/TranslationRuntime.sys.mjs";
import { extractReaderArticle } from "chrome://dng/content/ReaderArticle.sys.mjs";

const AUDIO_OPERATIONS = ["audio-bootstrap", "audio-parameters", "audio-band", "audio-compressor-meter", "audio-limiter-meter"];

/* Fixed page operations and native lifecycle controls. No script strings or content-initiated
 * requests. The host checks the current native document before and after
 * every query; this actor checks it again in the content process. */
export class DaliNiraPageChild extends JSWindowActorChild {
  handleEvent(event) {
    if (event.type === 'resize') {
      if (this.browsingContext !== this.browsingContext.top) return;
      const win = this.contentWindow;
      if (!win) return;
      const docId = String(this.manager.innerWindowId);
      const width = win.innerWidth;
      const height = win.innerHeight;
      const txId = win.windowUtils?.lastTransactionId || 0;
      const root = win.windowRoot;
      const sendPainted = () => {
        try {
          dump(`DNG-CONTENT-PAINTED-NOTIFY ${docId} ${width}x${height}\n`);
          this.sendAsyncMessage("Page:ContentPainted", { documentId: docId, width, height });
        } catch (_) {}
      };
      if (!root) {
        sendPainted();
        return;
      }
      let painted = false;
      const onPaint = (e) => {
        if (!painted && (!txId || e.transactionId > txId)) {
          painted = true;
          root.removeEventListener("MozAfterPaint", onPaint);
          sendPainted();
        }
      };
      root.addEventListener("MozAfterPaint", onPaint);
      win.requestAnimationFrame(() => {
        win.requestAnimationFrame(() => {
          if (!painted) {
            painted = true;
            root.removeEventListener("MozAfterPaint", onPaint);
            sendPainted();
          }
        });
      });
      return;
    }
    if (event.type !== 'DOMDocElementInserted' || this.browsingContext !== this.browsingContext.top) return;
    const win = this.contentWindow;
    if (win && !this._resizeBound) {
      this._resizeBound = true;
      win.addEventListener('resize', (e) => this.handleEvent(e), { capture: true });
    }
    const bootstrap = Services.cpmm.sharedData.get('DaliNiraAudio:' + this.browsingContext.id);
    if (bootstrap?.localMediaUrl === win.location.href &&
        /^http:\/\/127\.0\.0\.1:[0-9]+\/[a-f0-9]{32}\/player$/.test(bootstrap.localMediaUrl)) {
      // Firefox can ignore disablePictureInPicture by preference. Suppress
      // its UA toggle only inside this native-authorized player document.
      const hideToggle = () => {
        for (const video of win.document.querySelectorAll('video')) {
          const shadow = video.openOrClosedShadowRoot;
          if (!shadow || shadow.getElementById('dalinira-no-pip')) continue;
          const style = win.document.createElement('style');
          style.id = 'dalinira-no-pip';
          style.textContent = '#pictureInPictureToggle{display:none!important}';
          shadow.appendChild(style);
        }
      };
      win.document.addEventListener('loadedmetadata', hideToggle, true);
      win.document.addEventListener('DOMContentLoaded', hideToggle, {once:true});
    }
    if (!bootstrap?.config?.enabled || !this.manager.isCurrentGlobal) return;
    const { audioOperation } = ChromeUtils.importESModule('chrome://dng/content/DaliNiraAudio.sys.mjs');
    // Same validated configuration and origin/local-capability checks as the
    // controller path, before any parser-created media can autoplay.
    audioOperation(win, 'audio-bootstrap', bootstrap.config, bootstrap.localMediaUrl || null)
      .catch(error => { if (String(error?.message) !== 'invalid-argument') dump('DNG-AUDIO early bootstrap failed: ' + error + '\n'); });
  }

  receiveMessage(message) {
    const { documentId, operation } = message.data || {};
    if (!this.manager.isCurrentGlobal || String(this.manager.innerWindowId) !== documentId)
      throw new Error("stale-document");
    const win = this.contentWindow;
    if (!win) throw new Error("stale-document");
    if (message.name === "Page:Lifecycle") {
      const state = message.data.state;
      if (win.document.nodePrincipal.isSystemPrincipal || !["frozen", "active"].includes(state))
        throw new Error("invalid-argument");
      if (state === "frozen" && !this.lifecycleFrozen) {
        win.windowUtils.suspendTimeouts();
        this.lifecycleFrozen = true;
      } else if (state === "active" && this.lifecycleFrozen) {
        win.windowUtils.resumeTimeouts();
        this.lifecycleFrozen = false;
      }
      return { state, documentId };
    }
    if (message.name === "Page:LifecycleTest" && Services.env.get("DNG_TEST_INPUT") === "1") {
      if (win.document.documentElement.dataset.dngFixture !== "lifecycle") throw new Error("invalid-argument");
      return { ticks: Number(win.document.getElementById("lifecycle-ticks").textContent), url: win.location.href,
        storage: win.sessionStorage.getItem("lifecycle-fixture"), historyState: win.history.state,
        largeStorageLength: win.sessionStorage.getItem("lifecycle-large")?.length || 0,
        formValue: win.document.getElementById("lifecycle-input").value };
    }
    if (message.name === "Page:LifecycleCase" && Services.env.get("DNG_TEST_INPUT") === "1") {
      if (win.document.documentElement.dataset.dngFixture !== "lifecycle" ||
          (message.data.case !== "storage" && this.browsingContext !== this.browsingContext.top))
        throw new Error("invalid-argument");
      switch (message.data.case) {
        case "storage":
          win.sessionStorage.setItem("lifecycle-fixture", "changed:" + win.location.origin);
          win.sessionStorage.setItem("lifecycle-large", "L".repeat(64 * 1024));
          break;
        case "history":
          win.history.pushState({ step: 1 }, "", "/picker?step=one");
          win.history.pushState({ step: 2 }, "", "/picker?step=two");
          break;
        case "dirty": case "clean": {
          const field = win.document.getElementById("lifecycle-input");
          field.value = message.data.case === "dirty" ? "unsaved" : "original";
          // Native session store records user input events, rather than
          // arbitrary script assignments. Exercise that real collector path.
          win.windowUtils.dispatchDOMEventViaPresShellForTesting(field, new win.Event("input", { bubbles: true }));
          break;
        }
        case "beforeunload": win.onbeforeunload = e => { e.preventDefault(); e.returnValue = ""; }; break;
        case "clear-beforeunload": win.onbeforeunload = null; break;
        default: throw new Error("invalid-argument");
      }
      return { ready: true };
    }
    if (this.browsingContext !== this.browsingContext.top) throw new Error("stale-document");
    if (message.name === "Page:Test" && Services.env.get("DNG_TEST_INPUT") === "1")
      return this.testCase(win.document, message.data.case);
    if (message.name === "Page:AudioProbe" && Services.env.get("DNG_TEST_INPUT") === "1") {
      const { renderAudioProbe } = ChromeUtils.importESModule("chrome://dng/content/DaliNiraAudio.sys.mjs");
      return renderAudioProbe(win, message.data.case).then(value => {
        if (!this.manager.isCurrentGlobal) throw new Error("stale-document");
        return { documentId, value };
      });
    }
    if (message.name === "Page:Operation" && operation?.startsWith("translation-"))
      return { documentId, value: this.translationData(win, operation, message.data.arguments) };
    // The parent offers these only with the negotiated audio-effects feature;
    // the live measurement only to the private test host.
    if (message.name === "Page:Operation" && (AUDIO_OPERATIONS.includes(operation) ||
        (operation === "audio-live-measure" && Services.env.get("DNG_TEST_INPUT") === "1"))) {
      const { audioOperation } = ChromeUtils.importESModule("chrome://dng/content/DaliNiraAudio.sys.mjs");
      return audioOperation(win, operation, message.data.arguments, message.data.localMediaUrl).then(value => {
        if (!this.manager.isCurrentGlobal) throw new Error("stale-document");
        return { documentId, value };
      });
    }
    // The visible part of the page, for its picture (page tools): numbers only.
    if (message.name === "Page:Viewport")
      return { documentId, x: win.scrollX, y: win.scrollY, width: win.innerWidth, height: win.innerHeight };
    if (message.name === "Page:Operation" && (operation === "reader-article" || operation === "reader-read"))
      return { documentId, value: this.readerPart(win, operation, message.data.arguments) };
    if (message.name !== "Page:Operation" || !["selection", "unsaved-input"].includes(operation))
      throw new Error("invalid-argument");
    if (operation === "unsaved-input") {
      const principal = win.document.nodePrincipal;
      // The module runs with actor privileges. Apply the content principal's
      // frame access boundary explicitly instead of using privileged access.
      const value = checkUnsavedInput(win.document,
        doc => principal.subsumesConsideringDomain(doc.nodePrincipal));
      return { documentId, value };
    }
    // Match Chromium/WebKit Find prefill: document selection only. Input and
    // password field values are never inspected.
    const field = win.document.activeElement;
    const input = win.HTMLInputElement.isInstance(field) || win.HTMLTextAreaElement.isInstance(field);
    return { documentId, value: input ? "" : String(win.getSelection() || "").slice(0, 4096) };
  }

  // Reader mode: the other engines' extraction (reading the page only), sent
  // back in parts of at most 8000 UTF-16 units; parts expire after 10 s.
  readerPart(win, operation, args) {
    let pending;
    if (operation === "reader-article") {
      if (args !== undefined && (args === null || typeof args !== "object" || Array.isArray(args) || Object.keys(args).length))
        throw new Error("invalid-argument");
      const article = extractReaderArticle(win.document, win.location);
      if (!article) return null;
      const text = JSON.stringify(article);
      if (!text.length || text.length > 8 * 1024 * 1024) throw new Error("page-operation-limit");
      this.readerTransfers ||= new Map();
      this.readerTransfers.clear();  // one article at a time
      pending = { text, offset: 0, cursor: Services.uuid.generateUUID().toString().replace(/[{}-]/g, ""), expires: Date.now() + 10000 };
      this.readerTransfers.set(pending.cursor, pending);
      const cursor = pending.cursor;
      win.setTimeout(() => this.readerTransfers?.delete(cursor), 10000);
    } else {
      if (!args || typeof args !== "object" || Array.isArray(args) || Object.keys(args).some(k => k !== "cursor") ||
          typeof args.cursor !== "string" || !/^[0-9a-f]{32}$/.test(args.cursor))
        throw new Error("invalid-argument");
      pending = this.readerTransfers?.get(args.cursor);
      if (!pending || Date.now() > pending.expires) throw new Error("stale-document");
    }
    let end = Math.min(pending.offset + 8000, pending.text.length);
    if (end < pending.text.length && /[\uD800-\uDBFF]/.test(pending.text[end - 1]) && /[\uDC00-\uDFFF]/.test(pending.text[end])) --end;
    const chunk = pending.text.slice(pending.offset, end);
    pending.offset += chunk.length;
    if (pending.offset === pending.text.length) this.readerTransfers.delete(pending.cursor);
    return { chunk, cursor: pending.cursor, next: pending.offset, total: pending.text.length };
  }

  translationData(win, operation, args) {
    const writing = operation === "translation-write";
    if (!args || typeof args !== "object" || Array.isArray(args) ||
        Object.keys(args).some(k => !(writing ? ["client", "generation", "lang", "cursor", "offset", "chunk", "total"] :
          ["client", "generation", "lang", "cursor", "offset", ...(operation === "translation-apply" ? ["items"] : [])]).includes(k)) ||
        typeof args.client !== "string" || !/^[0-9a-f]{32}$/.test(args.client) ||
        !Number.isSafeInteger(args.generation) || args.generation < 1 || typeof args.lang !== "string" || args.lang.length > 64)
      throw new Error("invalid-argument");
    if (writing) {
      if (typeof args.chunk !== "string" || !args.chunk.length || args.chunk.length > 8000 ||
          !Number.isSafeInteger(args.total) || args.total < 1 || args.total > 8 * 1024 * 1024 || !Number.isSafeInteger(args.offset) ||
          this.translationClient !== args.client || this.translationGeneration !== args.generation)
        throw new Error("invalid-argument");
      if (args.offset === 0 && !("cursor" in args)) {
        this.translationUploads ||= new Map();
        if (this.translationUploads.size >= 128 || [...this.translationUploads.values()].reduce((n, u) => n + u.total, args.total) > 8 * 1024 * 1024)
          throw new Error("page-operation-limit");
        const upload = { text: "", client: args.client, generation: args.generation, total: args.total,
          cursor: Services.uuid.generateUUID().toString().replace(/[{}-]/g, ""), expires: Date.now() + 10000 };
        this.translationUploads.set(upload.cursor, upload);
        const cursor = upload.cursor;
        win.setTimeout(() => this.translationUploads?.delete(cursor), 10000);
        args = { ...args, cursor: upload.cursor };
      }
      const upload = this.translationUploads?.get(args.cursor);
      if (!upload || upload.client !== args.client || upload.generation !== args.generation || upload.total !== args.total ||
          args.offset !== upload.text.length || (args.offset !== 0 && upload.cursor !== args.cursor) || Date.now() > upload.expires ||
          args.offset + args.chunk.length > args.total) throw new Error("stale-document");
      upload.text += args.chunk;
      if (upload.text.length < upload.total) return { stored: upload.text.length, cursor: upload.cursor };
      this.translationUploads.delete(upload.cursor);
      const payload = JSON.parse(upload.text);
      if (!payload || typeof payload !== "object" || Array.isArray(payload) ||
          payload.client !== args.client || payload.generation !== args.generation || payload.lang !== args.lang)
        throw new Error("invalid-argument");
      return this.translationData(win, "translation-apply", payload);
    }
    let pending;
    if (operation === "translation-read") {
      pending = this.translationTransfers?.get(args.cursor);
      if (!pending || pending.client !== args.client || pending.generation !== args.generation ||
          this.translationClient !== args.client || this.translationGeneration !== args.generation ||
          pending.offset !== args.offset || Date.now() > pending.expires)
        throw new Error("stale-document");
    } else {
      if (!["detect", "extract", "apply", "observe", "pending", "restore", "reset"].some(name => operation === "translation-" + name) ||
          "cursor" in args || "offset" in args)
        throw new Error("invalid-argument");
      if (this.translationClient === args.client && args.generation < this.translationGeneration) throw new Error("stale-document");
      if (["translation-apply", "translation-observe", "translation-pending"].includes(operation) &&
          (this.translationClient !== args.client || this.translationGeneration !== args.generation)) throw new Error("stale-document");
      if (["translation-restore", "translation-reset"].includes(operation) && this.translationRuntime && this.translationClient !== args.client)
        throw new Error("stale-document");
      if (operation === "translation-apply" && (!Array.isArray(args.items) || args.items.length > 40 || args.items.some(item =>
        !item || typeof item !== "object" || Object.keys(item).some(k => !["id", "type", "attr", "translated"].includes(k)) ||
        !Number.isSafeInteger(item.id) || item.id < 1 || typeof item.translated !== "string" ||
        !["text", "attr"].includes(item.type) || (item.type === "attr" ? !["title", "placeholder", "aria-label"].includes(item.attr) : "attr" in item))))
        throw new Error("invalid-argument");
      if (this.translationClient !== args.client) {
        this.translationRuntime?.reset();
        this.translationTransfers?.clear();
        this.translationUploads?.clear();
      }
      if (!this.translationRuntime) {
        const principal = win.document.nodePrincipal;
        // A private facade holds the runtime, rather than a property the page
        // could spoof. Actor privileges must not expand iframe access.
        const scope = { document: win.document, NodeFilter: win.NodeFilter, MutationObserver: win.MutationObserver,
          setTimeout: win.setTimeout.bind(win) };
        this.translationRuntime = createTranslationRuntime(scope, false,
          doc => principal.subsumesConsideringDomain(doc.nodePrincipal));
      }
      this.translationClient = args.client;
      if (this.translationGeneration !== args.generation) {
        this.translationTransfers?.clear();
        this.translationUploads?.clear();
      }
      this.translationGeneration = args.generation;
      if (this.translationURI !== win.location.href) {
        this.translationRuntime.notifyNavigation();
        this.translationURI = win.location.href;
      }
      let result;
      switch (operation) {
        case "translation-detect": result = this.translationRuntime.detect(); break;
        case "translation-extract": result = this.translationRuntime.extractNodes({ lang: args.lang }); break;
        case "translation-pending": result = this.translationRuntime.checkPendingMutations(); break;
        case "translation-apply": result = { ok: this.translationRuntime.applyTranslations(args.items) === true }; break;
        case "translation-observe": this.translationRuntime.startObserving({ lang: args.lang }); result = { ok: true }; break;
        case "translation-restore": result = { ok: this.translationRuntime.restoreOriginal() === true }; break;
        case "translation-reset": this.translationRuntime.reset(); result = { ok: true }; break;
      }
      const text = JSON.stringify(result);
      this.translationTransfers ||= new Map();
      if (this.translationTransfers.size >= 128 || [...this.translationTransfers.values()].reduce((n, t) => n + t.text.length, text.length) > 8 * 1024 * 1024)
        throw new Error("page-operation-limit");
      pending = { text, offset: 0, client: args.client, generation: args.generation,
        cursor: Services.uuid.generateUUID().toString().replace(/[{}-]/g, ""), expires: Date.now() + 10000 };
      this.translationTransfers.set(pending.cursor, pending);
      const cursor = pending.cursor;
      win.setTimeout(() => this.translationTransfers?.delete(cursor), 10000);
    }
    let end = Math.min(pending.offset + 8000, pending.text.length);
    if (end < pending.text.length && /[\uD800-\uDBFF]/.test(pending.text[end - 1]) && /[\uDC00-\uDFFF]/.test(pending.text[end])) --end;
    const chunk = pending.text.slice(pending.offset, end);
    pending.offset += chunk.length;
    const value = { chunk, cursor: pending.cursor, next: pending.offset, total: pending.text.length };
    if (pending.offset === pending.text.length) this.translationTransfers.delete(pending.cursor);
    return value;
  }

  // Fixed mutations of the private regression fixture only (no script input
  // and no real file access). Never enabled for a normal host profile.
  testCase(doc, name) {
    if (name === "navigation-inspect" && doc.documentElement.dataset.dngFixture === "navigation")
      return { ready: true, facts: { sticky: this.contentWindow.navigator.userActivation.hasBeenActive,
        beforeUnloadRuns: Number(this.contentWindow.__beforeUnloadRuns) || 0 } };
    if (doc.documentElement.dataset.dngFixture === "translation") {
      if (!["translation-inspect", "translation-add", "translation-spa", "translation-many"].includes(name)) throw new Error("invalid-argument");
      if (name === "translation-many") {
        for (let i = 0; i < 42; ++i) {
          const p = doc.createElement("p"); p.id = "translation-batch-" + i;
          p.textContent = "Batch original sentence ".repeat(400); doc.body.append(p);
        }
      } else if (name !== "translation-inspect") {
        const id = name === "translation-add" ? "translation-dynamic" : "translation-spa";
        const p = doc.createElement("p"); p.id = id; p.textContent = "New dynamic browser sentence";
        doc.body.append(p);
        if (name === "translation-spa") this.contentWindow.history.pushState({ fixture: true }, "", "/picker?translation=spa");
      }
      const large = doc.getElementById("translation-large").textContent;
      return { ready: true, facts: { largePrefix: large.slice(0, 100), largeLength: large.length,
        title: doc.querySelector("span[title]").getAttribute("title").slice(0, 256),
        dynamic: doc.getElementById("translation-dynamic")?.textContent.slice(0, 256) || "",
        spa: doc.getElementById("translation-spa")?.textContent.slice(0, 256) || "",
        batch: doc.getElementById("translation-batch-41")?.textContent.slice(0, 256) || "",
        field: doc.querySelector("input").value.slice(0, 256) } };
    }
    const cases = ["clean", "text", "textarea", "password", "checkbox", "radio", "select", "multiple",
      "file", "disabled", "hidden", "same-frame", "opaque-frame"];
    if (!cases.includes(name) || doc.documentElement.dataset.dngFixture !== "unsaved-input")
      throw new Error("invalid-argument");
    const same = doc.getElementById("same-frame").contentDocument;
    const opaque = doc.getElementById("opaque-frame").contentDocument;
    if (!same?.forms.length || !opaque?.forms.length || opaque.getElementById("frame-input").value !== "dirty")
      return { ready: false };
    doc.forms[0].reset();
    same.forms[0].reset();
    if (["text", "textarea", "password", "disabled", "hidden"].includes(name))
      doc.getElementById(name).value = "changed";
    if (["checkbox", "radio"].includes(name)) doc.getElementById(name).checked = true;
    if (name === "select") doc.getElementById(name).selectedIndex = 1;
    if (name === "multiple") doc.getElementById(name).options[1].selected = true;
    if (name === "file") {
      const win = this.contentWindow;
      const transfer = new win.DataTransfer();
      transfer.items.add(new win.File(["fixture"], "fixture.txt"));
      doc.getElementById("file").files = transfer.files;
    }
    if (name === "same-frame") same.getElementById("frame-input").value = "dirty";
    return { ready: true, opaqueDirty: opaque.getElementById("frame-input").value !== "original" };
  }
}
