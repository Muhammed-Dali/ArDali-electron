#pragma once

#include "gecko_trusted_frame_ledger.h"
#include <QImage>
#include <QObject>
#include <QPointer>
#include <memory>

class QWindow;
namespace dalinira::engine::wayland {

// Owns the actual SHM attach/damage/feedback/commit sequence on a Qt-owned
// raster QWindow. Never mix this presenter with QBackingStore on that window.
// The only private Qt API is native wl_surface lookup (pinned to Qt 6.12.0).
// A commit signal is a submission observation, NOT permission to route input.
class GeckoWaylandShmPresenter : public QObject {
  Q_OBJECT
 public:
  explicit GeckoWaylandShmPresenter(QWindow *, qint64 byteLimit, QObject *parent = nullptr);
  ~GeckoWaylandShmPresenter() override;
  bool initialize(QString *why);
  bool isReady() const;
  trusted::QtCommit target() const;
  bool submit(quint64 candidate, const QImage &ownedFrame, QString *why);
  void cancel();
  qint64 allocatedBytes() const;
 signals:
  void ready();
  // Direct delivery must feed the ledger before event-loop dispatch can
  // deliver presentation feedback. A receiver may delete the presenter.
  void committed(const dalinira::engine::wayland::trusted::QtCommit &);
  void feedback(const dalinira::engine::wayland::trusted::PresentationReceipt &);
  void failed(const QString &why);
 protected:
  bool eventFilter(QObject *, QEvent *) override;
 private:
  struct Impl;
  std::unique_ptr<Impl> d;
};
}
Q_DECLARE_METATYPE(dalinira::engine::wayland::trusted::QtCommit)
Q_DECLARE_METATYPE(dalinira::engine::wayland::trusted::PresentationReceipt)
