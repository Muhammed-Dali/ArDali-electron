#pragma once

#include "webapp/web_app_quick_launcher_settings.h"

#include <QAbstractButton>
#include <QIcon>
#include <QObject>
#include <QPointer>
#include <QPainterPath>
#include <QRect>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>
#include <memory>

class QBackingStore;
class QPainter;
class QTimer;
class QVariantAnimation;

namespace dalinira::webapp {

class QuickLauncherArc;

// One round button of the quick launcher (the main orb or a fanned item).
// Native overlays keep their own input shape above the Gecko surface.
class QuickLauncherOrb final : public QAbstractButton {
  Q_OBJECT
 public:
  explicit QuickLauncherOrb(QWidget *parent = nullptr, bool brandRing = false, bool floating = false);
  ~QuickLauncherOrb() override;
  void setSymbolicIcon(bool symbolic) { symbolicIcon_ = symbolic; }
  // Collapsed to the thin edge handle (a pill) instead of a circle.
  void setHandle(bool handle);
  bool isHandle() const { return handle_; }
  bool containsPoint(const QPoint &localPos) const;

 signals:
  void pointerPressed(const QPoint &globalPos);
  void pointerDragged(const QPoint &globalPos);
  void pointerReleased(const QPoint &globalPos);

 protected:
  bool event(QEvent *event) override;
  void paintEvent(QPaintEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;
  void enterEvent(QEnterEvent *event) override;
  void leaveEvent(QEvent *event) override;
  void keyPressEvent(QKeyEvent *event) override;
  void mousePressEvent(QMouseEvent *event) override;
  void mouseMoveEvent(QMouseEvent *event) override;
  void mouseReleaseEvent(QMouseEvent *event) override;

 private:
  QPainterPath shapePath() const;
  void updateShape();
  void paintOrb(QPainter &painter);
  std::unique_ptr<QBackingStore> nativeStore_;
  bool brandRing_ = false;
  bool floating_ = false;
  bool symbolicIcon_ = false;
  bool handle_ = false;
  bool hovered_ = false;
  bool pointerDown_ = false;
};

// The floating, pointer-sensitive quick-access button of a web app window
// (Android-style floating launcher): a thin handle on the page's right edge
// grows into a round button when the pointer nears the edge; a click fans out
// round item buttons around it. Items are reported by id; the window decides
// what each opens.
class WebAppQuickLauncher final : public QObject {
  Q_OBJECT
 public:
  enum class State { Idle, Near, Expanded };
  struct Item {
    QString id;
    QIcon icon;
    QString toolTip;
    bool symbolicIcon = false;
  };

  static constexpr int kOrbSize = 44;
  static constexpr int kItemSize = 40;
  static constexpr int kHandleWidth = 8;
  static constexpr int kEdgeMargin = 8;
  static constexpr int kProximity = 56;   // pointer distance to the edge that wakes the button
  static constexpr int kFanRadius = 72;
  static constexpr int kMaxPageItems = 5;
  static constexpr int kNearHideDelayMs = 3000;
  static constexpr int kExpandedHideDelayMs = kNearHideDelayMs;

  // `host`: the top-level window; `area`: the page area (a descendant of
  // host) whose right edge carries the button.
  WebAppQuickLauncher(QWidget *host, QWidget *area, QObject *parent = nullptr);
  ~WebAppQuickLauncher() override;

  void setItems(const QVector<Item> &items);
  bool hasItems() const { return !items_.isEmpty(); }
  void setBehavior(const WebAppQuickLauncherSettings::Behavior &behavior, bool fullscreenHandle);
  void setMainIcons(const QIcon &openIcon, const QIcon &closeIcon);
  void setMainToolTips(const QString &open, const QString &close);
  void setPageToolTips(const QString &previous, const QString &next);
  // Called for every button that is shown (keeps it above a native page).
  void setOverlayHook(std::function<void(QWidget *)> hook);
  // Hidden entirely (fullscreen).
  void setSuspended(bool suspended);
  bool isSuspended() const { return suspended_; }
  // Vertical position of the button along the edge, 0 (top) .. 1 (bottom).
  void setVerticalFraction(double fraction);
  double verticalFraction() const { return fraction_; }

  State state() const { return state_; }
  void expand();
  void collapse();
  // A pointer position (global) seen anywhere in the window or its page.
  void updatePointer(const QPoint &globalPos);
  // Re-lays out the buttons (area resized/moved).
  void relayout();

  QuickLauncherOrb *orb() const { return orb_; }
  QuickLauncherOrb *itemButton(const QString &id) const;
  // Geometry (host coordinates) of the orb for `state`, or of item `index`.
  QRect orbRect(State state) const;
  QRect itemRect(int index) const;
  bool pointerNearEdge(const QPoint &globalPos) const;

 signals:
  void itemTriggered(const QString &id, QWidget *anchor);
  void stateChanged(WebAppQuickLauncher::State state);
  void verticalFractionChanged(double fraction);

 protected:
  bool eventFilter(QObject *watched, QEvent *event) override;

 private:
  void setState(State state);
  void applyState(bool animate);
  struct FanLayout {
    QRect orb;
    QVector<QRect> items;
    QRect previous;
    QRect next;
    QPainterPath arc;
    QPoint wheelCenter;
    qreal radius = 0;
    qreal firstAngle = 0;
    qreal angleStep = 0;
  };
  FanLayout fanLayout() const;
  void changePage(int direction);
  void startQueuedWheelStep();
  void paintWheelStep(qreal progress);
  void finishWheelStep();
  void resetWheel();
  int wrappedItem(int index) const;
  bool pointerHitsButton(const QPoint &globalPos) const;
  bool pointerOverButtons(const QPoint &globalPos) const;
  bool belongsToHost(QObject *object) const;
  bool isLauncherWidget(const QWidget *widget) const;
  QPoint floatingOrigin() const;
  QRect widgetHostGeometry(const QWidget *widget) const;
  void setWidgetHostGeometry(QWidget *widget, const QRect &hostRect) const;
  QRect areaRect() const;
  QRect rightOrbRect(State state) const;
  QRect fromRightEdge(const QRect &rect) const;
  State restingState() const;
  int centerY() const;
  void syncPointerFallback();

  QPointer<QWidget> host_;
  QPointer<QWidget> area_;
  QuickLauncherOrb *orb_ = nullptr;
  QuickLauncherArc *arc_ = nullptr;
  QuickLauncherOrb *previous_ = nullptr;
  QuickLauncherOrb *next_ = nullptr;
  QVector<Item> items_;
  QVector<QuickLauncherOrb *> itemButtons_;
  QIcon openIcon_;
  QIcon closeIcon_;
  QString openToolTip_;
  QString closeToolTip_;
  std::function<void(QWidget *)> overlayHook_;
  State state_ = State::Idle;
  WebAppQuickLauncherSettings::Behavior behavior_;
  bool suspended_ = false;
  bool fullscreenHandle_ = false;
  bool hoverSuppressed_ = false;
  bool useFloatingOverlay_ = false;
  double fraction_ = 0.5;
  int firstItem_ = 0;
  int pageCapacity_ = 0;
  QTimer *hideTimer_ = nullptr;
  QTimer *hoverTimer_ = nullptr;
  QTimer *pollTimer_ = nullptr;
  QVariantAnimation *animation_ = nullptr;
  QVariantAnimation *wheelAnimation_ = nullptr;
  struct WheelButton {
    QuickLauncherOrb *button;
    int slot;
  };
  QVector<WheelButton> wheelButtons_;
  FanLayout wheelLayout_;
  QRect wheelArea_;
  int wheelDirection_ = 0;
  int queuedWheelSteps_ = 0;
  // Orb press: a click toggles the fan, a vertical drag moves the button.
  bool pressActive_ = false;
  bool dragging_ = false;
  bool openedByDrag_ = false;
  QPoint pressGlobal_;
  double pressFraction_ = 0.5;
};

}  // namespace dalinira::webapp
