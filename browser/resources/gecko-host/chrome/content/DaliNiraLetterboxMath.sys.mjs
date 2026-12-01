/* Pure letterboxing rules, ported from Gecko ESR 153.7.0
 * toolkit/components/resistfingerprinting/RFPHelper.sys.mjs (steppedSize,
 * _parseLetterboxingDimensions, the dimension match in _roundContentSize and
 * _noLetterBoxingFor). No chrome globals: the host module (letterbox.js)
 * supplies the facts and this file only decides, so Node tests can run it. */

// The default stepping: width and height of a page area, rounded down.
export function steppedSize(dimension, isWidth = false) {
  let stepping;
  if (dimension <= 50) return dimension;
  else if (dimension <= 500) stepping = 50;
  else if (dimension <= 1600) stepping = isWidth ? 200 : 100;
  else stepping = 200;
  return dimension - (dimension % stepping);
}

// 'width1xheight1, width2xheight2, ...'; anything else (or empty) is [].
export function parseDimensions(value) {
  if (!value || typeof value !== "string" || !value.match(/^(?:\d+x\d+,\s*)*(?:\d+x\d+)$/)) return [];
  return value.split(",").map(item => {
    const sizes = item.split("x").map(size => parseInt(size, 10));
    return { width: sizes[0], height: sizes[1] };
  });
}

// The rounded size of a width x height area: the listed dimension wasting the
// least area, or the stepping when the list is empty; an area smaller than
// every listed dimension keeps its own size.
export function roundedSize(width, height, dimensions = []) {
  if (!dimensions.length) return { width: steppedSize(width, true), height: steppedSize(height) };
  const area = width * height;
  let minWaste = Number.MAX_SAFE_INTEGER;
  let target = null;
  for (const dim of dimensions) {
    if (dim.width > width || dim.height > height) continue;
    const waste = area - dim.width * dim.height;
    if (waste >= 0 && waste < minWaste) {
      target = dim;
      minWaste = waste;
    }
  }
  return target ? { width: target.width, height: target.height } : { width, height };
}

// Pages that are never letterboxed. facts: { isSystemPrincipal, origin,
// scheme, filePath, hasAddonPolicy } of the page's principal and URI.
export function exemptFromLetterboxing(facts) {
  return !!(
    facts.isSystemPrincipal ||
    String(facts.origin || "").startsWith("resource://pdf.js") ||
    (facts.scheme === "about" && facts.filePath !== "blank" && facts.filePath !== "srcdoc") ||
    facts.scheme === "view-source" ||
    facts.hasAddonPolicy
  );
}
