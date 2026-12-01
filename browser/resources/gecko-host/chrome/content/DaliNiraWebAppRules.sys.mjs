/* When a processed web app manifest makes its document installable as an app
 * (web-app-v1), and what of it DaliNira is told. Pure rules: no Gecko API.
 */

// What browsers install as an app window (a "browser" display is a bookmark).
const APP_DISPLAYS = new Set(["standalone", "fullscreen", "minimal-ui"]);
const MIN_ICON_PX = 144;
const MAX_NAME = 128;

// The largest square-ish "any" icon of at least 144 px (or a scalable one).
export function chooseIcon(icons) {
  let best = "", bestSize = 0;
  for (const icon of Array.isArray(icons) ? icons : []) {
    if (!icon || typeof icon.src !== "string") continue;
    const purposes = Array.isArray(icon.purpose) ? icon.purpose : ["any"];
    if (!purposes.includes("any")) continue;
    let size = 0;
    for (const value of Array.isArray(icon.sizes) ? icon.sizes : []) {
      if (/^any$/i.test(value)) size = Math.max(size, 512);
      const match = /^(\d{1,5})x(\d{1,5})$/i.exec(value);
      if (match) size = Math.max(size, Math.min(Number(match[1]), Number(match[2])));
    }
    if (!size && /svg/i.test(icon.type || "")) size = 512;
    if (size >= MIN_ICON_PX && size > bestSize) {
      best = icon.src;
      bestSize = size;
    }
  }
  return best;
}

// The state reported for the processed `manifest` of a document at
// `documentUrl`: installable with its name, start URL (same origin), scope,
// icon URL and #rrggbb theme colour, or just not installable.
export function appState(manifest, documentUrl) {
  if (!manifest || typeof manifest !== "object") return { installable: false };
  const name = String(manifest.name || manifest.short_name || "").replace(/\s+/g, " ").trim().slice(0, MAX_NAME);
  const display = typeof manifest.display === "string" ? manifest.display.toLowerCase() : "";
  const icon = chooseIcon(manifest.icons);
  let startUrl = "";
  try {
    const start = new URL(manifest.start_url);
    if (start.origin === new URL(documentUrl).origin) startUrl = start.href;
  } catch (e) {}
  if (!name || !startUrl || !icon || !APP_DISPLAYS.has(display)) return { installable: false };
  let scope = "";
  try { scope = manifest.scope ? new URL(manifest.scope).href : ""; } catch (e) {}
  let manifestId = "";
  try {
    const id = new URL(manifest.id);
    if (id.origin === new URL(startUrl).origin && !id.username && !id.password) {
      id.hash = "";
      manifestId = id.href;
    }
  } catch (e) {}
  const color = /^#([0-9a-f]{6})(?:[0-9a-f]{2})?$/i.exec(manifest.theme_color || "");
  return { installable: true, name, startUrl, scope, iconUrl: icon, themeColor: color ? "#" + color[1].toLowerCase() : "", manifestId };
}
