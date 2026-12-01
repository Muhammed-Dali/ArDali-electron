#pragma once

#include <QColor>
#include <QString>
#include <QUrl>

namespace dalinira::engine {

// The current page as an installable web app (its manifest), for the
// address bar's "Install" button. Not installable: every other field empty.
struct WebAppManifest {
  bool installable = false;
  QString name;
  QUrl startUrl;
  QUrl scope;
  QUrl iconUrl;
  QColor themeColor;
  QUrl manifestId{};
  bool operator==(const WebAppManifest &other) const = default;
};

}  // namespace dalinira::engine
