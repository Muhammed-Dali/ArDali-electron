#pragma once

#include <QCheckBox>
#include <QCoreApplication>
#include <QEasingCurve>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QLinearGradient>
#include <QKeyEvent>
#include <QPainter>
#include <QPalette>
#include <QPointer>
#include <QVariantAnimation>

#include <algorithm>

// Shared animated on/off control used by the audio effects and Lang Password.
class GlowToggleSwitch final : public QCheckBox {
 public:
  explicit GlowToggleSwitch(const QString &text = {}, QWidget *parent = nullptr)
      : QCheckBox(text, parent) {
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover, true);
    setFocusPolicy(Qt::StrongFocus);
    animationProgress_ = isChecked() ? 1.0 : 0.0;
    connect(this, &QCheckBox::toggled, this, [this](bool checked) { startAnimation(checked); });
  }

  explicit GlowToggleSwitch(QWidget *parent) : GlowToggleSwitch(QString{}, parent) {}

  QSize sizeHint() const override {
    constexpr int trackWidth = 54;
    constexpr int trackHeight = 28;
    if (text().isEmpty()) return QSize(trackWidth, trackHeight);
    const QFontMetrics metrics(font());
    return QSize(trackWidth + 12 + metrics.horizontalAdvance(text()),
                 std::max(trackHeight, metrics.height()));
  }

 protected:
  // QCheckBox's style hit rectangle describes the native indicator, not our
  // custom 50px track. The complete widget (including its label) is one button.
  bool hitButton(const QPoint &point) const override { return rect().contains(point); }

  void keyPressEvent(QKeyEvent *event) override {
    if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
      if (!event->isAutoRepeat()) click();
      event->accept();
      return;
    }
    QCheckBox::keyPressEvent(event);
  }

  void paintEvent(QPaintEvent *) override {
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform |
                           QPainter::TextAntialiasing);
    const QPalette appPal = qobject_cast<QGuiApplication *>(QCoreApplication::instance())
                                ? QGuiApplication::palette()
                                : palette();
    const bool isLight = appPal.color(QPalette::Window).lightness() >= 128;
    QColor accent = appPal.color(QPalette::Highlight);
    if (!accent.isValid()) accent = isLight ? QColor(QStringLiteral("#1873d1")) : QColor(QStringLiteral("#58a6c7"));

    if (hasFocus()) {
      painter.setPen(QPen(accent, 1.5, Qt::DashLine));
      painter.setBrush(Qt::NoBrush);
      painter.drawRoundedRect(rect().adjusted(1, 1, -1, -1), 5, 5);
    }

    constexpr int trackWidth = 50;
    constexpr int trackHeight = 26;
    const qreal radius = trackHeight / 2.0;
    const int offsetY = (height() - trackHeight) / 2;
    const bool trailing = property("trailingTrack").toBool() && !text().isEmpty();
    const QRectF trackRect(trailing ? width() - trackWidth - 2 : 1, offsetY, trackWidth, trackHeight);

    const bool animationMatchesState = animation_ && animation_->state() == QAbstractAnimation::Running &&
        (animation_->endValue().toDouble() > 0.5) == isChecked();
    const double progress = animationMatchesState ? animationProgress_ : (isChecked() ? 1.0 : 0.0);
    const bool enabled = isEnabled();

    if (!enabled) {
      painter.setPen(QPen(isLight ? QColor(186, 197, 210) : QColor(49, 58, 69), 1.5));
      painter.setBrush(isLight ? QColor(226, 232, 240) : QColor(16, 21, 27));
      painter.drawRoundedRect(trackRect, radius, radius);
    } else if (progress > 0.001) {
      const int alpha = qRound(progress * 255);
      QColor borderCol = accent;
      borderCol.setAlpha(alpha);
      painter.setPen(QPen(borderCol, 2.0));
      QLinearGradient gradient(trackRect.topLeft(), trackRect.bottomRight());
      if (isLight) {
        QColor g0 = accent;
        QColor g1 = accent.darker(118);
        g0.setAlpha(alpha);
        g1.setAlpha(alpha);
        gradient.setColorAt(0.0, g0);
        gradient.setColorAt(1.0, g1);
      } else {
        QColor g0 = accent.darker(260);
        QColor g1 = accent.darker(380);
        g0.setAlpha(alpha);
        g1.setAlpha(alpha);
        gradient.setColorAt(0.0, g0);
        gradient.setColorAt(1.0, g1);
      }
      painter.setBrush(gradient);
      painter.drawRoundedRect(trackRect, radius, radius);
    }
    if (enabled && progress < 0.999) {
      const int invAlpha = qRound((1.0 - progress) * 255);
      painter.setPen(QPen(isLight ? QColor(174, 187, 201, invAlpha) : QColor(46, 54, 64, invAlpha), 1.5));
      QLinearGradient gradient(trackRect.topLeft(), trackRect.bottomRight());
      if (isLight) {
        gradient.setColorAt(0.0, QColor(208, 217, 228, invAlpha));
        gradient.setColorAt(1.0, QColor(194, 205, 218, invAlpha));
      } else {
        gradient.setColorAt(0.0, QColor(20, 26, 32, invAlpha));
        gradient.setColorAt(1.0, QColor(10, 14, 18, invAlpha));
      }
      painter.setBrush(gradient);
      painter.drawRoundedRect(trackRect, radius, radius);
    }

    painter.setPen(Qt::NoPen);
    const QColor dotOn = isLight ? QColor(255, 255, 255, 220) : accent.lighter(135);
    const QColor dotOff = isLight ? QColor(120, 134, 150) : QColor(130, 142, 158);
    painter.setBrush(!enabled ? QColor(82, 94, 108) : (isChecked() ? dotOn : dotOff));
    painter.drawEllipse(QPointF(trackRect.left() + 7.5, trackRect.top() + 6.5), 2.5, 2.5);

    const qreal minX = trackRect.left() + 12.5;
    const qreal maxX = trackRect.right() - 12.5;
    const qreal currentX = minX + progress * (maxX - minX);
    const QPointF knobCenter(currentX, trackRect.top() + radius);
    painter.setBrush(QColor(0, 0, 0, isLight ? 45 : 140));
    painter.drawEllipse(knobCenter + QPointF(0, 1.5), 9.5, 9.5);

    QLinearGradient knobGradient(knobCenter - QPointF(0, 9.5), knobCenter + QPointF(0, 9.5));
    if (isLight) {
      knobGradient.setColorAt(0.0, QColor(255, 255, 255));
      knobGradient.setColorAt(1.0, QColor(238, 243, 249));
      painter.setPen(QPen(QColor(180, 192, 206, 210), 1.0));
    } else {
      knobGradient.setColorAt(0.0, QColor(75, 86, 98));
      knobGradient.setColorAt(0.5, QColor(40, 47, 55));
      knobGradient.setColorAt(1.0, QColor(22, 26, 31));
      painter.setPen(QPen(QColor(95, 108, 122, 200), 1.0));
    }
    painter.setBrush(knobGradient);
    painter.drawEllipse(knobCenter, 9.5, 9.5);
    QColor ringCol = accent;
    ringCol.setAlpha(isLight ? 165 : 195);
    painter.setPen(QPen(!enabled ? QColor(100, 112, 126, 80)
                                 : (isChecked() ? ringCol
                                                : QColor(130, 142, 158, 70)), 1.0));
    painter.setBrush(Qt::NoBrush);
    painter.drawEllipse(knobCenter, 7.5, 7.5);

    if (!text().isEmpty()) {
      const QColor labelOn = isLight ? QColor(QStringLiteral("#17212b")) : QColor(QStringLiteral("#e9edf2"));
      const QColor labelOff = isLight ? QColor(QStringLiteral("#7a8b9c")) : QColor(QStringLiteral("#667383"));
      painter.setPen(isEnabled() ? labelOn : labelOff);
      QFont labelFont = font();
      labelFont.setBold(true);
      labelFont.setPointSize(10);
      painter.setFont(labelFont);
      painter.drawText(QRectF(trailing ? 2 : trackWidth + 10, 0, width() - (trackWidth + 12), height()),
                       Qt::AlignLeft | Qt::AlignVCenter, text());
    }
  }

 private:
  void startAnimation(bool checked) {
    if (animation_) animation_->stop();
    animation_ = new QVariantAnimation(this);
    animation_->setDuration(160);
    animation_->setStartValue(animationProgress_);
    animation_->setEndValue(checked ? 1.0 : 0.0);
    animation_->setEasingCurve(QEasingCurve::OutCubic);
    connect(animation_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
      animationProgress_ = value.toDouble();
      update();
    });
    animation_->start(QAbstractAnimation::DeleteWhenStopped);
  }

  double animationProgress_ = 0.0;
  QPointer<QVariantAnimation> animation_;
};
