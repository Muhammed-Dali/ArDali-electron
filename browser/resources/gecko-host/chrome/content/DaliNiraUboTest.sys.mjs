export class DaliNiraUboTestParent extends JSWindowActorParent {}

const LIST_URL = "https://lang-password-ubo.invalid/dng-fixture-list.txt";

export class DaliNiraUboTestChild extends JSWindowActorChild {
  receiveMessage({ name }) {
    const doc = this.document;
    const uri = doc?.documentURIObject;
    if (!this.manager.isCurrentGlobal || !uri?.schemeIs("moz-extension") ||
        WebExtensionPolicy.getByHostname(uri.host)?.id !== "uBlock0@raymondhill.net") {
      throw new Error("invalid-argument");
    }
    if (uri.filePath === "/dashboard.html") return this.filterLists(doc, name);
    if (uri.filePath !== "/popup-fenix.html") throw new Error("invalid-argument");
    const button = doc.getElementById("switch");
    const hostname = [...(doc.getElementById("hostname")?.children ?? [])]
      .map(part => part.textContent).join("");
    const ready = !!button && !!doc.body && !doc.body.classList.contains("loading") &&
      hostname === "lang-password-ubo.invalid";
    if (name === "ClickPower" && ready) button.click();
    else if (name !== "PowerState") throw new Error("invalid-argument");
    return { ready, off: ready && doc.body.classList.contains("off") };
  }

  filterLists(doc, name) {
    const pane = doc.getElementById("iframe")?.contentDocument;
    if (pane?.documentURIObject?.filePath !== "/3p-filters.html") {
      if (name !== "ListState") throw new Error("invalid-argument");
      doc.querySelector('[data-pane="3p-filters.html"]')?.click();
      return { ready: false };
    }
    const importRow = pane.querySelector('#lists [data-role="import"]');
    const input = importRow?.querySelector("textarea");
    const row = Array.from(pane.querySelectorAll('#lists [data-role="leaf"]'))
      .find(node => node.dataset.key === LIST_URL);
    const update = row?.querySelector("span.cache");
    const busy = ["working", "updating"].some(value => pane.body.classList.contains(value));
    if (name === "ImportList" && input && !busy && !row) {
      importRow.querySelector(".listname").click();
      input.value = LIST_URL;
      input.dispatchEvent(new pane.defaultView.Event("input", { bubbles: true }));
      pane.getElementById("buttonApply").click();
    } else if (name === "UpdateList" && update && !busy) {
      update.click();
    } else if (name !== "ListState") {
      throw new Error("invalid-argument");
    }
    return { ready: !!input, listed: !!row, cached: !!update && row.classList.contains("cached"), busy };
  }
}
