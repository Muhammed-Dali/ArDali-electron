#include "window/caption_button.h"

#include <QPainter>
#include <QPaintEvent>
#include <QPen>
#include <QRectF>

#include "core/browser_ui_metrics.h"
#include <QPolygonF>

namespace dalinira::window_chrome {

CaptionButton::CaptionButton(Kind kind, QWidget *parent)
    : QToolButton(parent), kind_(kind) {
  setFocusPolicy(Qt::NoFocus);
  setAttribute(Qt::WA_Hover, true);
  setCursor(Qt::ArrowCursor);
}

void CaptionButton::setKind(Kind kind) {
  if (kind_ == kind) return;
  kind_ = kind;
  update();
}

void CaptionButton::paintEvent(QPaintEvent *) {
  QPainter painter(this);
  const bool isClose = kind_ == Kind::Close;
  const bool pressed = isDown();
  const bool hovered = underMouse() && isEnabled();

  QColor glyph = palette().color(QPalette::WindowText);
  if (pressed || hovered) {
    using Metrics = dalinira::ui::BrowserChromeMetrics;
    // A centred rounded square; the slim side-panel header (28px) leaves a
    // 2px margin above and below instead of touching the cell edges.
    const qreal size = qMin<qreal>(Metrics::captionShapeSize, qMin(width(), height()) - 4);
    const QRectF shape((width() - size) / 2.0, (height() - size) / 2.0, size, size);
    QColor fill;
    if (isClose) {
      fill = pressed ? QColor(0xF1, 0x70, 0x7A) : QColor(0xE8, 0x11, 0x23);
      glyph = Qt::white;
    } else {
      fill = palette().color(QPalette::WindowText);
      fill.setAlphaF(pressed ? 0.16 : 0.10);
    }
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    painter.setBrush(fill);
    painter.drawRoundedRect(shape, Metrics::hoverRadius, Metrics::hoverRadius);
  }

  // A 10x10 logical glyph, centred; half-pixel offsets keep 1px lines crisp.
  const qreal ox = (width() - 10) / 2;
  const qreal oy = (height() - 10) / 2;
  QPen pen(glyph, 1.0);
  pen.setCapStyle(Qt::FlatCap);
  pen.setJoinStyle(Qt::MiterJoin);
  painter.setPen(pen);
  painter.setBrush(Qt::NoBrush);
  painter.setRenderHint(QPainter::Antialiasing, kind_ == Kind::Close);

  switch (kind_) {
    case Kind::Minimize:
      painter.drawLine(QLineF(ox, oy + 5.5, ox + 10, oy + 5.5));
      break;
    case Kind::Maximize:
      painter.drawRect(QRectF(ox + 0.5, oy + 0.5, 9, 9));
      break;
    case Kind::Restore:
      painter.drawRect(QRectF(ox + 0.5, oy + 2.5, 7, 7));
      painter.drawPolyline(QPolygonF({QPointF(ox + 2.5, oy + 2.0), QPointF(ox + 2.5, oy + 0.5),
                                      QPointF(ox + 9.5, oy + 0.5), QPointF(ox + 9.5, oy + 7.5),
                                      QPointF(ox + 8.0, oy + 7.5)}));
      break;
    case Kind::Close:
      painter.drawLine(QLineF(ox + 0.5, oy + 0.5, ox + 9.5, oy + 9.5));
      painter.drawLine(QLineF(ox + 9.5, oy + 0.5, ox + 0.5, oy + 9.5));
      break;
  }
}

}  // namespace dalinira::window_chrome
