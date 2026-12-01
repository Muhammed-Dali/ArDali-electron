/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

/* DaliNira's child-side extension modules (extension pages: background,
 * popup, options). As GeckoView's ext-c-android.js. */
"use strict";

extensions.registerModules({
  tabs: {
    url: "chrome://dng/content/extensions/child/ext-c-tabs.js",
    scopes: ["addon_child"],
    paths: [["tabs"]],
  },
});
