// Pure letterboxing rules only (DaliNiraLetterboxMath.sys.mjs); no Gecko API is exercised.
import assert from 'node:assert/strict';
import { steppedSize, parseDimensions, roundedSize, exemptFromLetterboxing }
  from '../../resources/gecko-host/chrome/content/DaliNiraLetterboxMath.sys.mjs';

// Stepping: <=50 unchanged; <=500 step 50; <=1600 step 200 (width) / 100 (height); else 200.
for (const [v, w, h] of [[0,0,0],[1,1,1],[50,50,50],[51,50,50],[99,50,50],[100,100,100],[499,450,450],[500,500,500],
  [501,400,500],[766,600,700],[768,600,700],[1366,1200,1300],[1600,1600,1600],[1601,1600,1600],[1799,1600,1600],
  [1920,1800,1800]]) {
  assert.equal(steppedSize(v, true), w, `width ${v}`);
  assert.equal(steppedSize(v, false), h, `height ${v}`);
}
assert.deepEqual(roundedSize(1920, 966), { width: 1800, height: 900 });
assert.deepEqual(roundedSize(1366, 768), { width: 1200, height: 700 });
assert.deepEqual(roundedSize(1280, 800), { width: 1200, height: 800 });
assert.deepEqual(roundedSize(1099, 40), { width: 1000, height: 40 });

// Dimensions pref.
assert.deepEqual(parseDimensions(''), []);
assert.deepEqual(parseDimensions(undefined), []);
assert.deepEqual(parseDimensions('100x100'), [{ width: 100, height: 100 }]);
assert.deepEqual(parseDimensions('200x100, 400x200,1000x1000'),
  [{ width: 200, height: 100 }, { width: 400, height: 200 }, { width: 1000, height: 1000 }]);
for (const bad of ['abc', '100x', '100x100,', '100x100;200x200', '100 x 100', '-1x5', '1x2x3', ' 100x100'])
  assert.deepEqual(parseDimensions(bad), [], bad);

// Minimum-waste match; unfit dimensions are skipped; too small an area keeps its size.
const dims = parseDimensions('1000x1000, 800x600, 1200x700, 1600x900');
assert.deepEqual(roundedSize(1920, 966, dims), { width: 1600, height: 900 });
assert.deepEqual(roundedSize(1300, 750, dims), { width: 1200, height: 700 });
assert.deepEqual(roundedSize(900, 650, dims), { width: 800, height: 600 });
assert.deepEqual(roundedSize(700, 500, dims), { width: 700, height: 500 });
assert.deepEqual(roundedSize(1920, 966, parseDimensions('garbage')), { width: 1800, height: 900 });

// Exemptions (RFPHelper._noLetterBoxingFor).
const page = { isSystemPrincipal: false, origin: 'https://example.test', scheme: 'https', filePath: '/', hasAddonPolicy: false };
assert.equal(exemptFromLetterboxing(page), false);
assert.equal(exemptFromLetterboxing({ ...page, isSystemPrincipal: true }), true);
assert.equal(exemptFromLetterboxing({ ...page, origin: 'resource://pdf.js' }), true);
assert.equal(exemptFromLetterboxing({ ...page, scheme: 'about', filePath: 'dalinira-newtab' }), true);
assert.equal(exemptFromLetterboxing({ ...page, scheme: 'about', filePath: 'blank' }), false);
assert.equal(exemptFromLetterboxing({ ...page, scheme: 'about', filePath: 'srcdoc' }), false);
assert.equal(exemptFromLetterboxing({ ...page, scheme: 'view-source' }), true);
assert.equal(exemptFromLetterboxing({ ...page, hasAddonPolicy: true }), true);
console.log('PASS gecko letterbox rules');
