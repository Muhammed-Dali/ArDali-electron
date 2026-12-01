#pragma once
#include <QTcpServer>
#include <QFile>
#include <QUrl>
#include <functional>
#include "local_media_routing.h"

// One capability URL serves one already validated download. No directory or file URL API.
class LocalMediaDelivery final : public QTcpServer {
 public:
  explicit LocalMediaDelivery(QObject *parent = nullptr);
  ~LocalMediaDelivery() override;
  static bool ownsPlayerUrl(const QUrl &url);
  bool open(const LocalMediaOpenRequest &request, bool embeddedFullscreen = false);
  QUrl playerUrl() const;
  std::function<void()> audioEffectsRequested;
  std::function<bool(int)> fullscreenRequested;
  std::function<bool()> audioReady;
 private:
  void acceptClient();
  void extractArtwork();
  QFile media_;
  QString allowedRoot_;
  QByteArray token_, mime_, html_, artwork_;
  bool artworkPending_ = false;
  QUrl url_;
};
