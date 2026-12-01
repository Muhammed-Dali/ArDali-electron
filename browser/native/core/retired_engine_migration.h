#pragma once

#include <QString>

namespace dalinira::core {

// DaliNira 8 offered three engines, each with its own browsing workspace:
// open tabs (SessionStore), New Tab data (newtab/<engine>/...: shortcuts,
// frequent sites, visual options), the interface's visual profile
// (ui_<engine>/...) and the New Tab background image. Gecko is now the only
// engine. On the first start after the update, a user who last ran Chromium
// or WebKit gets that engine's data as the starting point of Gecko's, where
// Gecko has none of its own yet.
//
// Copy-only: nothing is deleted or overwritten. A group Gecko already has
// (any key under its prefix, an existing background) is left alone, so
// running this again changes nothing.
struct RetiredEngineMigrationResult {
  int interfaceKeys = 0;  // ui_<engine>/... keys copied into ui_gecko/
  int newTabKeys = 0;     // newtab/<engine>/... keys copied into newtab/gecko/
  bool background = false;  // the New Tab background image was copied
};

class RetiredEngineMigration {
 public:
  // `lastEngine`: "chromium" or "webkit" (anything else does nothing).
  // `configFile`: the application settings (QSettings().fileName()).
  // `dataDir`: the profile's data directory (browser-preferences.ini, the
  // backgrounds).
  static RetiredEngineMigrationResult seedGecko(const QString &lastEngine, const QString &configFile,
                                                const QString &dataDir);
  // Where an engine kept its New Tab backgrounds (Chromium: the profile root;
  // the others: <engine>/ui), as NewTabBackgroundStore and
  // BrowserProfileService lay them out.
  static QString backgroundDirectory(const QString &engine, const QString &dataDir);
};

}  // namespace dalinira::core
