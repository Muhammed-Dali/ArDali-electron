#pragma once
#include <QObject>
#include <QImage>
#include <QJsonObject>
#include <QWidget>
namespace dalinira::engine {
// Platform-neutral boundary. No foreign handles, X IDs or wl_surface pointers
// cross into the logical surface/lifecycle controller. An unavailable transport
// is a refusal, never an implicit XWayland or headless presentation fallback.
class GeckoPresentationBackend : public QObject {
  Q_OBJECT
 public:
  using QObject::QObject;
  virtual bool isUsable(QString *why) const = 0;
  virtual QWidget *attach(qint64 hostPid, const QString &tag, QWidget *parent, QString *why) = 0;
  virtual void forget() = 0;
  virtual bool hasSurface() const = 0;
  virtual bool ownsKeyboardFocus() const = 0;
  virtual bool focusEmbedded() = 0;
  virtual void focusQt(QWidget *owner) = 0;
  virtual bool keepBelowOverlay(QWidget *overlay) = 0;
  // Reconcile native map/stack state after Qt finishes a layout or reparent.
  // The caller only supplies the visible, selected tab's container. No focus.
  virtual void synchronizePresentation(QWidget *container) { Q_UNUSED(container); }
  // A new presentation attempt after a reported geometry failure gets a
  // fresh, bounded correction episode. Normal layout sync must not reset it.
  virtual void retryGeometry() {}
  virtual QJsonObject inspect(QWidget *owner, QWidget *container) const = 0;
  // Whether the keyboard is on the top-level window the page is embedded in
  // itself (not the page, not another window or application).
  virtual bool topLevelHasKeyboard() const { return false; }
  // Whether the platform's keyboard focus is inside the top-level window the
  // page is embedded in (that window or a window within it, the page
  // included): never another window or application. A transport that cannot
  // tell answers true and relies on Qt's own activation state.
  virtual bool keyboardInTopLevel() const { return true; }
  // nsIBaseWindow uses host native pixels. X11 follows the Qt pixel ratio;
  // GTK3 Wayland buffers use the output's integer scale, even when Qt's
  // parent compositor presents at a fractional scale.
  virtual qreal hostDevicePixelRatio(qreal presentationRatio) const { return presentationRatio; }
  // The page area's size in host native pixels (present_window's size and
  // the size the embedded window is kept at): one rounding for both.
  // Qt's own logical-to-native rounding (qRound per dimension).
  // The last frame this transport presented, as a compositor-owned copy
  // (never client memory); null where the transport has none (X11).
  virtual QImage lastPresentedFrame() const { return {}; }
  virtual QSize hostNativeSize(const QWidget *container) const {
    if (!container) return {};
    const qreal ratio = hostDevicePixelRatio(container->devicePixelRatioF());
    return {qRound(container->width() * ratio), qRound(container->height() * ratio)};
  }
 signals:
  void embeddedClicked();
  // The page lost the keyboard to the top-level window it is embedded in,
  // not at DaliNira's request and with no grab: Qt handling the window
  // manager's activation after DaliNira gave the page the keyboard (X11 v11).
  void embeddedFocusReturnedToTopLevel(QWidget *topLevel);
  void embeddedStackingChanged();
  // The embedded window (or the top level holding it) was mapped and the
  // embedded window is now viewable: a keyboard hand-off that focusEmbedded()
  // refused because it was not yet viewable can be completed now.
  void embeddedViewable();
  // Another client keeps resizing the embedded window away from the page
  // area's size (corrections are bounded): the page cannot be shown right.
  void embeddedGeometryRefused(const QString &why);
  void embeddedGone(const QString &why);
};
} // namespace dalinira::engine
