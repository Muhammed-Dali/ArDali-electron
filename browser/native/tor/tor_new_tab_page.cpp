#include "tor/tor_new_tab_page.h"

#include "i18n/i18n.h"

#include <QAction>
#include <QApplication>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QToolButton>
#include <QVBoxLayout>

#include <functional>

namespace dalinira::tor {

using dalinira::i18n::I18n;

namespace {

bool isLightPalette() {
  const QPalette pal = qApp ? qApp->palette() : QPalette();
  return pal.color(QPalette::Window).lightness() > 128;
}

qreal deviceRatio() { return qApp ? qApp->devicePixelRatio() : 1.0; }

QPixmap paintedPixmap(int size, const std::function<void(QPainter &, qreal)> &paint) {
  const qreal dpr = deviceRatio();
  QPixmap pixmap(QSize(size, size) * dpr);
  pixmap.setDevicePixelRatio(dpr);
  pixmap.fill(Qt::transparent);
  QPainter p(&pixmap);
  p.setRenderHint(QPainter::Antialiasing);
  paint(p, size);
  return pixmap;
}

QPixmap checkPixmap(const QColor &color) {
  return paintedPixmap(14, [&](QPainter &p, qreal s) {
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.drawEllipse(QRectF(0.5, 0.5, s - 1, s - 1));
    QPen pen(QColor(QStringLiteral("#0b1220")), 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    QPainterPath check;
    check.moveTo(s * 0.28, s * 0.52);
    check.lineTo(s * 0.44, s * 0.68);
    check.lineTo(s * 0.72, s * 0.36);
    p.drawPath(check);
  });
}

QPixmap pendingPixmap(const QColor &color) {
  return paintedPixmap(14, [&](QPainter &p, qreal s) {
    p.setPen(QPen(color, 1.6));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QRectF(1.5, 1.5, s - 3, s - 3));
  });
}

QPixmap shieldPixmap(const QColor &color) {
  return paintedPixmap(16, [&](QPainter &p, qreal s) {
    p.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    QPainterPath shield;
    shield.moveTo(s * 0.5, s * 0.1);
    shield.lineTo(s * 0.84, s * 0.24);
    shield.lineTo(s * 0.84, s * 0.52);
    shield.quadTo(s * 0.84, s * 0.82, s * 0.5, s * 0.93);
    shield.quadTo(s * 0.16, s * 0.82, s * 0.16, s * 0.52);
    shield.lineTo(s * 0.16, s * 0.24);
    shield.closeSubpath();
    p.drawPath(shield);
    QPainterPath check;
    check.moveTo(s * 0.35, s * 0.52);
    check.lineTo(s * 0.46, s * 0.63);
    check.lineTo(s * 0.67, s * 0.41);
    p.drawPath(check);
  });
}

QIcon magnifierIcon(const QColor &color) {
  return QIcon(paintedPixmap(18, [&](QPainter &p, qreal s) {
    p.setPen(QPen(color, 1.8, Qt::SolidLine, Qt::RoundCap));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QRectF(s * 0.16, s * 0.16, s * 0.5, s * 0.5));
    p.drawLine(QPointF(s * 0.6, s * 0.6), QPointF(s * 0.84, s * 0.84));
  }));
}

// Painted onion mark (no image asset, no network).
class TorOnionMark final : public QWidget {
 public:
  explicit TorOnionMark(QWidget *parent) : QWidget(parent) { setFixedSize(76, 76); }
  void setLight(bool light) {
    light_ = light;
    update();
  }

 protected:
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const qreal s = width();
    p.setPen(Qt::NoPen);
    p.setBrush(light_ ? QColor(124, 77, 255, 34) : QColor(124, 77, 255, 46));
    p.drawEllipse(QRectF(0, 0, s, s));

    // Bulb
    QPainterPath bulb;
    bulb.moveTo(s * 0.5, s * 0.3);
    bulb.cubicTo(s * 0.56, s * 0.42, s * 0.76, s * 0.48, s * 0.76, s * 0.64);
    bulb.cubicTo(s * 0.76, s * 0.79, s * 0.64, s * 0.86, s * 0.5, s * 0.86);
    bulb.cubicTo(s * 0.36, s * 0.86, s * 0.24, s * 0.79, s * 0.24, s * 0.64);
    bulb.cubicTo(s * 0.24, s * 0.48, s * 0.44, s * 0.42, s * 0.5, s * 0.3);
    QLinearGradient fill(QPointF(s * 0.5, s * 0.3), QPointF(s * 0.5, s * 0.86));
    fill.setColorAt(0, QColor(QStringLiteral("#c4b5fd")));
    fill.setColorAt(1, QColor(QStringLiteral("#7c4dff")));
    p.setBrush(fill);
    p.setPen(QPen(QColor(QStringLiteral("#ede9fe")), 1.6));
    p.drawPath(bulb);

    // Inner layers
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(QColor(255, 255, 255, 190), 1.5, Qt::SolidLine, Qt::RoundCap));
    QPainterPath layer;
    layer.moveTo(s * 0.5, s * 0.44);
    layer.cubicTo(s * 0.55, s * 0.52, s * 0.66, s * 0.56, s * 0.66, s * 0.66);
    layer.cubicTo(s * 0.66, s * 0.75, s * 0.58, s * 0.79, s * 0.5, s * 0.79);
    layer.cubicTo(s * 0.42, s * 0.79, s * 0.34, s * 0.75, s * 0.34, s * 0.66);
    layer.cubicTo(s * 0.34, s * 0.56, s * 0.45, s * 0.52, s * 0.5, s * 0.44);
    p.drawPath(layer);
    QPainterPath core;
    core.moveTo(s * 0.5, s * 0.56);
    core.cubicTo(s * 0.54, s * 0.62, s * 0.57, s * 0.64, s * 0.57, s * 0.68);
    core.cubicTo(s * 0.57, s * 0.72, s * 0.54, s * 0.73, s * 0.5, s * 0.73);
    core.cubicTo(s * 0.46, s * 0.73, s * 0.43, s * 0.72, s * 0.43, s * 0.68);
    core.cubicTo(s * 0.43, s * 0.64, s * 0.46, s * 0.62, s * 0.5, s * 0.56);
    p.drawPath(core);

    // Sprout
    p.setPen(QPen(QColor(QStringLiteral("#86efac")), 2.2, Qt::SolidLine, Qt::RoundCap));
    QPainterPath sprout;
    sprout.moveTo(s * 0.5, s * 0.31);
    sprout.quadTo(s * 0.5, s * 0.2, s * 0.4, s * 0.13);
    sprout.moveTo(s * 0.5, s * 0.27);
    sprout.quadTo(s * 0.55, s * 0.17, s * 0.64, s * 0.14);
    p.drawPath(sprout);
  }

 private:
  bool light_ = false;
};

}  // namespace

TorNewTabPage::TorNewTabPage(TorBrowserService *service, QWidget *parent)
    : QWidget(parent), service_(service) {
  setObjectName(QStringLiteral("torNewTabPage"));
  setAttribute(Qt::WA_StyledBackground, true);

  auto *root = new QVBoxLayout(this);
  root->setContentsMargins(24, 24, 24, 24);
  root->setSpacing(0);
  root->addStretch(3);

  mark_ = new TorOnionMark(this);
  root->addWidget(mark_, 0, Qt::AlignHCenter);
  root->addSpacing(16);

  titleLabel_ = new QLabel(I18n::text(QStringLiteral("tor.newtab.title")), this);
  titleLabel_->setObjectName(QStringLiteral("torNewTabTitle"));
  titleLabel_->setAlignment(Qt::AlignCenter);
  root->addWidget(titleLabel_);
  root->addSpacing(12);

  auto *statusRow = new QHBoxLayout();
  statusRow->setSpacing(8);
  statusRow->addStretch();
  statusIcon_ = new QLabel(this);
  statusLabel_ = new QLabel(this);
  statusLabel_->setObjectName(QStringLiteral("torNewTabStatus"));
  statusRow->addWidget(statusIcon_);
  statusRow->addWidget(statusLabel_);
  statusRow->addStretch();
  root->addLayout(statusRow);
  root->addSpacing(22);

  searchFrame_ = new QFrame(this);
  searchFrame_->setObjectName(QStringLiteral("torNewTabSearch"));
  searchFrame_->setMaximumWidth(560);
  searchFrame_->setMinimumWidth(240);
  searchFrame_->setFixedHeight(50);
  searchFrame_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  auto *searchRow = new QHBoxLayout(searchFrame_);
  searchRow->setContentsMargins(14, 0, 8, 0);
  searchRow->setSpacing(10);
  auto *engineIcon = new QLabel(searchFrame_);
  engineIcon->setPixmap(QIcon(QStringLiteral(":/search-engines/duckduckgo.ico")).pixmap(QSize(22, 22)));
  searchRow->addWidget(engineIcon);
  searchField_ = new QLineEdit(searchFrame_);
  searchField_->setObjectName(QStringLiteral("torNewTabSearchField"));
  searchField_->setPlaceholderText(I18n::text(QStringLiteral("tor.newtab.search_placeholder")));
  searchField_->setFrame(false);
  searchField_->setClearButtonEnabled(false);
  searchField_->setInputMethodHints(Qt::ImhNoPredictiveText | Qt::ImhNoAutoUppercase);
  searchField_->setAccessibleName(I18n::text(QStringLiteral("tor.newtab.search_placeholder")));
  searchRow->addWidget(searchField_, 1);
  auto *searchButton = new QToolButton(searchFrame_);
  searchButton->setObjectName(QStringLiteral("torNewTabSearchIcon"));
  searchButton->setAutoRaise(true);
  searchButton->setCursor(Qt::PointingHandCursor);
  searchButton->setFocusPolicy(Qt::NoFocus);
  searchButton->setIconSize(QSize(18, 18));
  searchButton->setAccessibleName(I18n::text(QStringLiteral("tor.newtab.search_placeholder")));
  searchRow->addWidget(searchButton);
  connect(searchField_, &QLineEdit::returnPressed, this, &TorNewTabPage::submit);
  connect(searchButton, &QToolButton::clicked, this, &TorNewTabPage::submit);

  auto *searchHolder = new QHBoxLayout();
  searchHolder->addStretch(1);
  searchHolder->addWidget(searchFrame_, 8);
  searchHolder->addStretch(1);
  root->addLayout(searchHolder);
  root->addSpacing(22);

  auto *isolationRow = new QHBoxLayout();
  isolationRow->setSpacing(8);
  isolationRow->addStretch();
  isolationIcon_ = new QLabel(this);
  isolationLabel_ = new QLabel(I18n::text(QStringLiteral("tor.newtab.isolation")), this);
  isolationLabel_->setObjectName(QStringLiteral("torNewTabIsolation"));
  isolationRow->addWidget(isolationIcon_);
  isolationRow->addWidget(isolationLabel_);
  isolationRow->addStretch();
  root->addLayout(isolationRow);
  root->addSpacing(18);

  noticeLabel_ = new QLabel(I18n::text(QStringLiteral("tor.newtab.notice")), this);
  noticeLabel_->setObjectName(QStringLiteral("torNewTabNotice"));
  noticeLabel_->setAlignment(Qt::AlignCenter);
  noticeLabel_->setWordWrap(true);
  noticeLabel_->setMaximumWidth(640);
  noticeLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  auto *noticeHolder = new QHBoxLayout();
  noticeHolder->addStretch(1);
  noticeHolder->addWidget(noticeLabel_, 8);
  noticeHolder->addStretch(1);
  root->addLayout(noticeHolder);
  root->addStretch(4);

  if (service_) {
    connect(service_, &TorBrowserService::stateChanged, this, [this] { refreshState(); });
  }
  applyTheme();
  refreshState();
}

void TorNewTabPage::submit() {
  const QString input = searchField_->text().trimmed();
  if (input.isEmpty()) return;
  emit searchSubmitted(input);
}

void TorNewTabPage::refreshState() {
  const bool light = isLightPalette();
  const bool connected = service_ && service_->canOpenTorTab();
  statusLabel_->setText(I18n::text(connected ? QStringLiteral("tor.newtab.status_connected")
                                             : QStringLiteral("tor.newtab.status_unavailable")));
  const QColor ok(light ? QStringLiteral("#16a34a") : QStringLiteral("#4ade80"));
  const QColor muted(light ? QStringLiteral("#64748b") : QStringLiteral("#94a3b8"));
  statusIcon_->setPixmap(connected ? checkPixmap(ok) : pendingPixmap(muted));
  statusLabel_->setStyleSheet(QStringLiteral("font-size: 13px; color: %1;").arg((connected ? ok : muted).name()));
}

void TorNewTabPage::applyTheme() {
  if (applyingTheme_) return;
  applyingTheme_ = true;
  const bool light = isLightPalette();
  const QString bg = light ? QStringLiteral("#f8f7ff") : QStringLiteral("#0b1120");
  const QString title = light ? QStringLiteral("#2e1065") : QStringLiteral("#ede9fe");
  const QString fieldBg = light ? QStringLiteral("#ffffff") : QStringLiteral("#161b2e");
  const QString fieldFg = light ? QStringLiteral("#111827") : QStringLiteral("#e2e8f0");
  const QString border = light ? QStringLiteral("#a78bfa") : QStringLiteral("#7c4dff");
  const QString accent = light ? QStringLiteral("#6d28d9") : QStringLiteral("#c4b5fd");
  const QString notice = light ? QStringLiteral("#475569") : QStringLiteral("#94a3b8");
  setStyleSheet(QStringLiteral(
      "QWidget#torNewTabPage { background: %1; }"
      "QLabel { background: transparent; }"
      "QLabel#torNewTabTitle { color: %2; font-size: 34px; font-weight: 700; }"
      "QFrame#torNewTabSearch { background: %3; border: 1px solid %4; border-radius: 25px; }"
      "QToolButton#torNewTabSearchIcon { background: transparent; border: none; padding: 4px; }"
      "QLineEdit#torNewTabSearchField { background: transparent; border: none; color: %5; font-size: 15px;"
      " selection-background-color: rgba(124,77,255,0.45); }"
      "QLabel#torNewTabIsolation { color: %6; font-size: 13px; }"
      "QLabel#torNewTabNotice { color: %7; font-size: 12px; }")
                    .arg(bg, title, fieldBg, border, fieldFg, accent, notice));
  if (auto *icon = findChild<QToolButton *>(QStringLiteral("torNewTabSearchIcon"))) {
    icon->setIcon(magnifierIcon(QColor(accent)));
  }
  isolationIcon_->setPixmap(shieldPixmap(QColor(accent)));
  static_cast<TorOnionMark *>(mark_)->setLight(light);
  refreshState();
  applyingTheme_ = false;
}

void TorNewTabPage::changeEvent(QEvent *event) {
  if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange) {
    applyTheme();
  }
  QWidget::changeEvent(event);
}

void TorNewTabPage::showEvent(QShowEvent *event) {
  QWidget::showEvent(event);
  applyTheme();
}

}  // namespace dalinira::tor
