#pragma once

#include <QByteArray>
#include <QString>

#include "local_media_routing.h"

class QUrl;

// The document of DaliNira's local media player (downloaded audio/video),
// which LocalMediaDelivery serves to a Gecko tab under its capability URL.
class LocalMediaPlayerPage final {
 public:
  static QString playerHtml(const LocalMediaOpenRequest &request,
                            const QUrl &mediaUrl,
                            bool includeHeader = false,
                            const QString &resolvedArtworkUrl = QString{},
                            bool customControls = false);
};
