#include "tab_throbber.h"

#include <QPainter>
#include <QPixmap>

#include <cmath>

TabThrobber &TabThrobber::instance() {
  static TabThrobber singleInstance;
  return singleInstance;
}
TabThrobber::TabThrobber(QObject *parent) : QObject(parent) {
  animationTimer_.setInterval(33); // ~30 FPS; renderThrobberIcon assumes 33 ms frames
  connect(&animationTimer_, &QTimer::timeout, this, &TabThrobber::onTimerTick);
}

void TabThrobber::startLoading(const QObject *view, QObject *ownerWindow) {
  if (!view) return;
  ViewState &state = states_[view];
  state.view = view;
  state.ownerWindow = ownerWindow;
  state.isLoading = true;
  state.visibleOnTabBar = true;
  state.cachedFavicon = QIcon(); // A replacement navigation owns its own favicon.

  connect(view, &QObject::destroyed, this, &TabThrobber::onViewDestroyed, Qt::UniqueConnection);
  updateTimerState();
  emit throbberTick();
}

void TabThrobber::onViewDestroyed(QObject *obj) {
  if (!obj) return;
  removeView(obj);
}

void TabThrobber::finishLoading(const QObject *view, bool success) {
  Q_UNUSED(success);
  if (!view) return;
  states_.remove(view);
  updateTimerState();
  emit throbberTick();
}

void TabThrobber::cacheFavicon(const QObject *view, const QIcon &icon) {
  if (!view) return;
  ViewState *state = findState(view);
  if (state) {
    state->cachedFavicon = icon;
  }
}

void TabThrobber::updateOwner(const QObject *view, QObject *newOwner) {
  if (!view) return;
  ViewState *state = findState(view);
  if (state) {
    state->ownerWindow = newOwner;
  }
}

void TabThrobber::removeView(const QObject *view) {
  if (!view) return;
  states_.remove(view);
  updateTimerState();
}

bool TabThrobber::isLoading(const QObject *view) const {
  const ViewState *state = findState(view);
  return state && state->isLoading;
}

bool TabThrobber::isThrobberVisible(const QObject *view) const {
  const ViewState *state = findState(view);
  return state && state->isLoading && state->visibleOnTabBar;
}

QIcon TabThrobber::cachedFavicon(const QObject *view) const {
  const ViewState *state = findState(view);
  return state ? state->cachedFavicon : QIcon();
}

TabThrobber::ViewState *TabThrobber::findState(const QObject *view) {
  auto it = states_.find(view);
  return (it != states_.end()) ? &it.value() : nullptr;
}

const TabThrobber::ViewState *TabThrobber::findState(const QObject *view) const {
  auto it = states_.constFind(view);
  return (it != states_.constEnd()) ? &it.value() : nullptr;
}

void TabThrobber::updateTimerState() {
  const bool shouldRun = !states_.isEmpty();
  if (shouldRun && !animationTimer_.isActive()) {
    frameStep_ = 0;
    animationTimer_.start();
  } else if (!shouldRun && animationTimer_.isActive()) {
    animationTimer_.stop();
    frameStep_ = 0;
  }
}

void TabThrobber::onTimerTick() {
  if (states_.isEmpty()) {
    updateTimerState();
    return;
  }

  frameStep_ += 1;
  emit throbberTick();
}

QIcon TabThrobber::renderThrobberIcon(int frameStep, const QPalette &palette, bool activeTab, qreal dpr, int baseSize) {
  const qreal scale = (dpr > 0.0) ? dpr : 1.0;
  const int size = static_cast<int>(baseSize * scale);
  QPixmap pixmap(size, size);
  pixmap.setDevicePixelRatio(scale);
  pixmap.fill(Qt::transparent);

  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing, true);

  // Chromium/Brave tab throbber (ui/gfx/paint_throbber.cc, the Material
  // spinner): no track; one thin arc that rotates once per 1568 ms while its
  // sweep grows to 270 degrees and shrinks back, each half taking 666 ms with
  // a fast-out-slow-in curve. The painter works in logical pixels.
  QColor strokeColor;
  if (activeTab) {
    strokeColor = palette.color(QPalette::Highlight);
    if (!strokeColor.isValid() || strokeColor.alpha() == 0 ||
        strokeColor == palette.color(QPalette::WindowText)) {
      strokeColor = QColor(QStringLiteral("#8ab4f8")); // Chromium dark-theme throbber blue
    }
  } else {
    strokeColor = palette.color(QPalette::PlaceholderText);
    if (!strokeColor.isValid() || strokeColor.alpha() == 0 ||
        strokeColor == palette.color(QPalette::WindowText)) {
      strokeColor = QColor(QStringLiteral("#9aa0a6"));
    }
  }

  const qreal stroke = baseSize / 8.0;  // 2 px at 16 px, as Chromium
  const qreal margin = stroke / 2.0 + baseSize / 16.0;
  const QRectF bounds(margin, margin, baseSize - 2 * margin, baseSize - 2 * margin);

  constexpr qreal kRotationMs = 1568.0;
  constexpr qreal kArcMs = 666.0;
  constexpr qreal kMaxSweep = 270.0;
  constexpr qreal kMinSweep = 12.0;  // never a dot: the arc always reads as a spinner
  const qreal elapsed = qMax(0, frameStep) * 33.0;  // the timer's 33 ms frames
  const auto fastOutSlowIn = [](qreal t) {
    // cubic-bezier(0.4, 0, 0.2, 1), solved for x by bisection.
    const auto bez = [](qreal p1, qreal p2, qreal s) {
      const qreal u = 1 - s;
      return 3 * u * u * s * p1 + 3 * u * s * s * p2 + s * s * s;
    };
    qreal lo = 0, hi = 1, s = t;
    for (int i = 0; i < 20; ++i) {
      s = (lo + hi) / 2;
      if (bez(0.4, 0.2, s) < t) lo = s; else hi = s;
    }
    return bez(0.0, 1.0, s);
  };
  const qint64 half = static_cast<qint64>(elapsed / kArcMs);
  const qreal eased = fastOutSlowIn(std::fmod(elapsed, kArcMs) / kArcMs);
  const bool growing = half % 2 == 0;
  // Each grow+shrink pair advances the arc's tail by a full 270 degrees.
  const qreal tail = (half / 2) * kMaxSweep + (growing ? 0.0 : kMaxSweep * eased);
  const qreal sweep = qMax(kMinSweep, growing ? kMaxSweep * eased : kMaxSweep * (1.0 - eased));
  const qreal rotation = 360.0 * std::fmod(elapsed, kRotationMs) / kRotationMs;
  // Clockwise on screen: Qt's angles run counter-clockwise from 3 o'clock.
  const qreal start = 90.0 - std::fmod(rotation + tail, 360.0);

  QPen spinPen(strokeColor);
  spinPen.setWidthF(stroke);
  spinPen.setCapStyle(Qt::RoundCap);
  painter.setPen(spinPen);
  painter.drawArc(bounds, qRound(start * 16), qRound(-sweep * 16));
  painter.end();

  return QIcon(pixmap);
}
