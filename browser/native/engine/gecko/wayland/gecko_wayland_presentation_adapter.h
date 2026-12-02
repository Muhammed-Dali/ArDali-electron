#pragma once
#include "../gecko_presentation_backend.h"
#include "gecko_wayland_page_window.h"
#include <QElapsedTimer>
#include <QPointer>
#include <QUrl>

namespace dalinira::engine { class GeckoSession; }
namespace dalinira::engine::wayland {
class GeckoWaylandHostConnection;
class GeckoWaylandPageWindow;
class GeckoWaylandPresentationAdapter final : public GeckoPresentationBackend {
 public:
  GeckoWaylandPresentationAdapter(GeckoWaylandHostConnection *connection, GeckoSession *session, QObject *owner);
  ~GeckoWaylandPresentationAdapter() override;
  bool isUsable(QString *why) const override;
  QWidget *attach(qint64 pid, const QString &tag, QWidget *parent, QString *why) override;
  void forget() override;
  void handleOuterDisplayLost(const QString &reason);
  bool hasSurface() const override;
  bool ownsKeyboardFocus() const override;
  bool focusEmbedded() override;
  void focusQt(QWidget *owner) override;
  bool keepBelowOverlay(QWidget *overlay) override;
  void synchronizePresentation(QWidget *container) override;
  QJsonObject inspect(QWidget *owner, QWidget *container) const override;
  bool topLevelHasKeyboard() const override;
  bool keyboardInTopLevel() const override;
  qreal hostDevicePixelRatio(qreal presentationRatio) const override;
  QImage lastPresentedFrame() const override;
  // The browser's shortcut decision point: asked for every key press before
  // it is forwarded to the page (true = consumed by the chrome). Applies to
  // the current page and every later attach. Not part of the backend seam
  // yet: the connection to the shortcut router is in STAGE2-OUTSIDE.patch.
  void setKeyFilter(GeckoWaylandPageWindow::KeyFilter filter);
 protected:
  bool eventFilter(QObject *object, QEvent *event) override;
  bool focusAllowedNow() const;
 private:
  QPointer<GeckoWaylandHostConnection> connection_;
  QPointer<GeckoSession> session_;
  QPointer<GeckoWaylandPageWindow> page_;
  QPointer<QWidget> container_, owner_;
  quint64 generation_ = 0;
  QString windowId_;  // the IPC window this adapter presents
  GeckoWaylandPageWindow::KeyFilter keyFilter_;
  QSize lastPresentedSize_;
  QString observedTab_, observedDocument_;
  bool observedTabIsNewTab_ = false;
  bool forgetting_ = false;
  bool outerDisplayLost_ = false;
  // keepBelowOverlay(): the overlay placed last in the current restacking
  // pass (cleared on the next event loop turn).
  QPointer<QWindow> stackTop_;
  bool stackPassQueued_ = false;
  // The navigation fence armed before its document was known: the tab and
  // URL it started from, whether a load was seen since, and when it began.
  // A same-document step (no document change) binds the fence to the
  // settled document (checkIdentity in attach()).
  static constexpr int kSameDocumentSettleMs = 1200;
  QString unknownFenceTab_;
  QUrl unknownFenceUrl_;
  bool unknownFenceSawLoading_ = false;
  QElapsedTimer unknownFenceClock_;
};
}
