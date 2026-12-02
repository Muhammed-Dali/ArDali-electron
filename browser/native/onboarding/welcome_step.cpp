#include "welcome_step.h"
#include "core/browser_icons.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"

#include <algorithm>

#include <QComboBox>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPair>
#include <QPushButton>
#include <QResizeEvent>
#include <QSvgRenderer>
#include <QTimer>
#include <QVBoxLayout>
#include <QVector>

namespace dalinira::onboarding {

namespace {

constexpr int kWelcomeCardMinHeight = 136;

QPixmap loadSvgPixmap(const QString &relativeName, int size, const QColor &tint) {
  const QString path = QStringLiteral(":/browser-icons/") + relativeName;
  if (QFile::exists(path)) {
    QSvgRenderer renderer(path);
    if (renderer.isValid()) {
      QPixmap pm(size, size);
      pm.fill(Qt::transparent);
      QPainter p(&pm);
      p.setRenderHint(QPainter::Antialiasing);
      p.setRenderHint(QPainter::SmoothPixmapTransform);
      renderer.render(&p, QRectF(0, 0, size, size));
      if (tint.isValid()) {
        p.setCompositionMode(QPainter::CompositionMode_SourceIn);
        p.fillRect(pm.rect(), tint);
      }
      return pm;
    }
  }

  // Pure QPainter vector fallback ensuring icons never fail (e.g. standalone tests without QRC).
  QPixmap pm(size, size);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing);
  const QColor stroke = tint.isValid() ? tint : QColor(QStringLiteral("#38bdf8"));
  p.setPen(QPen(stroke, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  p.setBrush(Qt::NoBrush);

  if (relativeName == QLatin1String("privacy.svg")) {
    QPainterPath shield;
    shield.moveTo(size * 0.5, size * 0.12);
    shield.lineTo(size * 0.85, size * 0.25);
    shield.lineTo(size * 0.85, size * 0.55);
    shield.quadTo(size * 0.85, size * 0.85, size * 0.5, size * 0.95);
    shield.quadTo(size * 0.15, size * 0.85, size * 0.15, size * 0.55);
    shield.lineTo(size * 0.15, size * 0.25);
    shield.closeSubpath();
    p.drawPath(shield);
    QPainterPath check;
    check.moveTo(size * 0.35, size * 0.52);
    check.lineTo(size * 0.46, size * 0.63);
    check.lineTo(size * 0.68, size * 0.40);
    p.drawPath(check);
  } else if (relativeName == QLatin1String("tor-network.svg")) {
    const QPointF center(size * 0.5, size * 0.5);
    p.drawEllipse(center, size * 0.39, size * 0.39);
    p.drawArc(QRectF(size * 0.22, size * 0.22, size * 0.56, size * 0.56), -90 * 16, 180 * 16);
    p.drawArc(QRectF(size * 0.34, size * 0.34, size * 0.32, size * 0.32), -90 * 16, 180 * 16);
    p.setBrush(stroke);
    p.drawPie(QRectF(size * 0.43, size * 0.43, size * 0.14, size * 0.14), -90 * 16, 180 * 16);
  } else if (relativeName == QLatin1String("ublock.svg")) {
    QPainterPath shield;
    shield.moveTo(size * 0.5, size * 0.10);
    shield.lineTo(size * 0.86, size * 0.24);
    shield.lineTo(size * 0.86, size * 0.56);
    shield.quadTo(size * 0.86, size * 0.84, size * 0.5, size * 0.94);
    shield.quadTo(size * 0.14, size * 0.84, size * 0.14, size * 0.56);
    shield.lineTo(size * 0.14, size * 0.24);
    shield.closeSubpath();
    p.setBrush(QColor(QStringLiteral("#991b1b")));
    p.setPen(QPen(QColor(QStringLiteral("#ffffff")), 1.2));
    p.drawPath(shield);
  } else if (relativeName == QLatin1String("tune.svg")) {
    p.drawLine(QPointF(size * 0.2, size * 0.35), QPointF(size * 0.8, size * 0.35));
    p.drawLine(QPointF(size * 0.2, size * 0.65), QPointF(size * 0.8, size * 0.65));
    p.setBrush(stroke);
    p.drawEllipse(QPointF(size * 0.4, size * 0.35), size * 0.1, size * 0.1);
    p.drawEllipse(QPointF(size * 0.65, size * 0.65), size * 0.1, size * 0.1);
  } else if (relativeName == QLatin1String("music.svg")) {
    p.setBrush(stroke);
    p.drawEllipse(QPointF(size * 0.35, size * 0.75), size * 0.14, size * 0.12);
    p.drawEllipse(QPointF(size * 0.72, size * 0.65), size * 0.14, size * 0.12);
    p.drawLine(QPointF(size * 0.45, size * 0.75), QPointF(size * 0.45, size * 0.25));
    p.drawLine(QPointF(size * 0.82, size * 0.65), QPointF(size * 0.82, size * 0.15));
    p.drawLine(QPointF(size * 0.45, size * 0.25), QPointF(size * 0.82, size * 0.15));
  } else if (relativeName == QLatin1String("download.svg")) {
    p.drawLine(QPointF(size * 0.5, size * 0.15), QPointF(size * 0.5, size * 0.65));
    p.drawLine(QPointF(size * 0.3, size * 0.45), QPointF(size * 0.5, size * 0.65));
    p.drawLine(QPointF(size * 0.7, size * 0.45), QPointF(size * 0.5, size * 0.65));
    p.drawLine(QPointF(size * 0.2, size * 0.82), QPointF(size * 0.8, size * 0.82));
  }
  return pm;
}

}  // namespace

WelcomeStep::WelcomeStep(QWidget *parent) : OnboardingStep(parent) {
  setupUi();
  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged,
          this, &WelcomeStep::retranslateUi);
}

QString WelcomeStep::stepTitle() const {
  return dalinira::i18n::I18n::text(QStringLiteral("onboarding.welcome_title"));
}

QString WelcomeStep::stepSubtitle() const {
  return dalinira::i18n::I18n::text(QStringLiteral("onboarding.welcome_subtitle"));
}

QString WelcomeStep::nextButtonText() const {
  return dalinira::i18n::I18n::text(QStringLiteral("onboarding.get_started"));
}

QString WelcomeStep::skipButtonText() const {
  return dalinira::i18n::I18n::text(QStringLiteral("onboarding.skip"));
}

QFrame *WelcomeStep::createEngineCard(const QString &title, const QString &description,
                                      FeatureCardWidgets &outWidgets) {
  auto *card = new QFrame(mainCard_);
  card->setObjectName(QStringLiteral("onboarding-feature-card"));
  card->setProperty("featureCardId", QStringLiteral("gecko"));
  card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  card->setMinimumHeight(kWelcomeCardMinHeight);
  outWidgets.card = card;
  card->setStyleSheet(QStringLiteral(
      "#onboarding-feature-card {"
      "  background: rgba(255, 255, 255, 0.055);"
      "  border: 1px solid rgba(255, 255, 255, 0.14);"
      "  border-radius: 14px;"
      "}"
      "#onboarding-feature-card:hover {"
      "  background: rgba(59, 130, 246, 0.12);"
      "  border: 1px solid rgba(147, 197, 253, 0.45);"
      "}"));

  auto *layout = new QVBoxLayout(card);
  layout->setContentsMargins(14, 14, 14, 14);
  layout->setSpacing(8);

  auto *badge = new QFrame(card);
  badge->setFixedSize(32, 32);
  badge->setStyleSheet(QStringLiteral(
      "background: rgba(37, 99, 235, 0.16);"
      "border: 1px solid rgba(59, 130, 246, 0.38);"
      "border-radius: 8px;"));
  auto *badgeLayout = new QVBoxLayout(badge);
  badgeLayout->setContentsMargins(0, 0, 0, 0);
  badgeLayout->setAlignment(Qt::AlignCenter);

  auto *geckoIconLabel = new QLabel(badge);
  geckoIconLabel->setPixmap(BrowserIcons::geckoIcon().pixmap(18, 18));
  geckoIconLabel->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  badgeLayout->addWidget(geckoIconLabel, 0, Qt::AlignCenter);

  layout->addWidget(badge, 0, Qt::AlignLeft);

  outWidgets.titleLabel = new QLabel(title, card);
  outWidgets.titleLabel->setStyleSheet(QStringLiteral(
      "font-size: 13.5px; font-weight: 700; color: #ffffff; background: transparent; border: none;"));
  outWidgets.titleLabel->setWordWrap(true);
  outWidgets.titleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  layout->addWidget(outWidgets.titleLabel);

  outWidgets.descLabel = new QLabel(description, card);
  outWidgets.descLabel->setStyleSheet(QStringLiteral(
      "font-size: 11.5px; font-weight: 400; color: #cbd5e1; background: transparent; border: none;"));
  outWidgets.descLabel->setWordWrap(true);
  outWidgets.descLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  layout->addWidget(outWidgets.descLabel);

  layout->addStretch(1);
  return card;
}

QFrame *WelcomeStep::createFeatureCard(const QString &title, const QString &description,
                                       const QString &svgName, const QColor &accentColor,
                                       bool tintIcon, const QString &cardKind,
                                       FeatureCardWidgets &outWidgets) {
  auto *card = new QFrame(mainCard_);
  card->setObjectName(QStringLiteral("onboarding-feature-card"));
  card->setProperty("featureCardId", cardKind);
  card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  card->setMinimumHeight(kWelcomeCardMinHeight);
  outWidgets.card = card;
  card->setStyleSheet(QStringLiteral(
      "#onboarding-feature-card {"
      "  background: rgba(255, 255, 255, 0.055);"
      "  border: 1px solid rgba(255, 255, 255, 0.14);"
      "  border-radius: 14px;"
      "}"
      "#onboarding-feature-card:hover {"
      "  background: rgba(59, 130, 246, 0.12);"
      "  border: 1px solid rgba(147, 197, 253, 0.45);"
      "}"));

  auto *layout = new QVBoxLayout(card);
  layout->setContentsMargins(14, 14, 14, 14);
  layout->setSpacing(8);

  auto *badge = new QFrame(card);
  badge->setFixedSize(32, 32);
  badge->setStyleSheet(QStringLiteral(
      "background: rgba(%1, %2, %3, 0.18);"
      "border: 1px solid rgba(%1, %2, %3, 0.44);"
      "border-radius: 8px;")
      .arg(accentColor.red())
      .arg(accentColor.green())
      .arg(accentColor.blue()));
  auto *badgeLayout = new QVBoxLayout(badge);
  badgeLayout->setContentsMargins(0, 0, 0, 0);
  badgeLayout->setAlignment(Qt::AlignCenter);

  auto *iconLabel = new QLabel(badge);
  iconLabel->setPixmap(loadSvgPixmap(svgName, 18, tintIcon ? accentColor : QColor()));
  iconLabel->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  badgeLayout->addWidget(iconLabel, 0, Qt::AlignCenter);

  layout->addWidget(badge, 0, Qt::AlignLeft);

  outWidgets.titleLabel = new QLabel(title, card);
  outWidgets.titleLabel->setStyleSheet(QStringLiteral(
      "font-size: 13.5px; font-weight: 700; color: #ffffff; background: transparent; border: none;"));
  outWidgets.titleLabel->setWordWrap(true);
  outWidgets.titleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  layout->addWidget(outWidgets.titleLabel);

  outWidgets.descLabel = new QLabel(description, card);
  outWidgets.descLabel->setStyleSheet(QStringLiteral(
      "font-size: 11.5px; font-weight: 400; color: #cbd5e1; background: transparent; border: none;"));
  outWidgets.descLabel->setWordWrap(true);
  outWidgets.descLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  layout->addWidget(outWidgets.descLabel);

  layout->addStretch(1);
  return card;
}

void WelcomeStep::relayoutFeatureCards(bool force) {
  if (!featuresGrid_) return;
  const int availableWidth = width() > 0 ? width() : 1040;
  int mode = 4;  // Wide screens: 4 + 3 centered
  if (availableWidth < 600) {
    mode = 2;    // Very narrow screens: 2 + 2 + 2 + 1 centered
  } else if (availableWidth < 860) {
    mode = 3;    // Medium screens: 3 + 3 + 1 centered
  }
  if (!force && mode == currentGridMode_) return;
  currentGridMode_ = mode;

  const QList<QFrame *> cards = {
      cardEngine_.card, cardPrivacy_.card, cardTor_.card, cardUblock_.card,
      cardAudio_.card, cardPulse_.card, cardDownload_.card
  };
  for (QFrame *card : cards) {
    if (card) featuresGrid_->removeWidget(card);
  }
  for (int col = 0; col < 8; ++col) {
    featuresGrid_->setColumnStretch(col, 0);
  }

  if (mode == 4) {
    // 8 half-columns so row 0 holds 4 equal cards (span 2) and row 1 holds 3 equal centered cards (cols 1..6).
    for (int col = 0; col < 8; ++col) featuresGrid_->setColumnStretch(col, 1);
    for (int i = 0; i < 4; ++i) featuresGrid_->addWidget(cards[i], 0, i * 2, 1, 2);
    for (int i = 0; i < 3; ++i) featuresGrid_->addWidget(cards[4 + i], 1, 1 + i * 2, 1, 2);
  } else if (mode == 3) {
    // 6 half-columns: 3 + 3 + 1 centered.
    for (int col = 0; col < 6; ++col) featuresGrid_->setColumnStretch(col, 1);
    for (int i = 0; i < 3; ++i) featuresGrid_->addWidget(cards[i], 0, i * 2, 1, 2);
    for (int i = 0; i < 3; ++i) featuresGrid_->addWidget(cards[3 + i], 1, i * 2, 1, 2);
    featuresGrid_->addWidget(cards[6], 2, 2, 1, 2);
  } else {
    // 4 half-columns: 2 + 2 + 2 + 1 centered.
    for (int col = 0; col < 4; ++col) featuresGrid_->setColumnStretch(col, 1);
    for (int i = 0; i < 6; ++i) featuresGrid_->addWidget(cards[i], i / 2, (i % 2) * 2, 1, 2);
    featuresGrid_->addWidget(cards[6], 3, 1, 1, 2);
  }
}

void WelcomeStep::fitFeatureCards() {
  const FeatureCardWidgets *cards[] = {
      &cardEngine_, &cardPrivacy_, &cardTor_, &cardUblock_,
      &cardAudio_, &cardPulse_, &cardDownload_
  };
  QVector<int> rowHeights(featuresGrid_->rowCount(), kWelcomeCardMinHeight);
  QList<QPair<QFrame *, int>> cardsByRow;
  for (const FeatureCardWidgets *card : cards) {
    if (!card->card || !card->titleLabel || !card->descLabel || !card->card->layout()) continue;
    const int index = featuresGrid_->indexOf(card->card);
    if (index < 0) continue;
    int row, column, rowSpan, columnSpan;
    featuresGrid_->getItemPosition(index, &row, &column, &rowSpan, &columnSpan);
    cardsByRow.append({card->card, row});
    const QMargins margins = card->card->layout()->contentsMargins();
    const int textWidth = card->card->width() - margins.left() - margins.right();
    if (textWidth <= 0) continue;
    const int spacing = card->card->layout()->spacing();
    const int height = margins.top() + margins.bottom() + 32 + 2 * spacing +
                       card->titleLabel->heightForWidth(textWidth) +
                       card->descLabel->heightForWidth(textWidth);
    rowHeights[row] = std::max(rowHeights[row], height);
  }
  for (const auto &[card, row] : cardsByRow) {
    if (card->minimumHeight() != rowHeights[row]) card->setMinimumHeight(rowHeights[row]);
  }
}

void WelcomeStep::resizeEvent(QResizeEvent *event) {
  OnboardingStep::resizeEvent(event);
  relayoutFeatureCards();
  QTimer::singleShot(0, this, [this] { fitFeatureCards(); });
}

void WelcomeStep::setupUi() {
  auto *outerLayout = new QVBoxLayout(this);
  outerLayout->setContentsMargins(20, 8, 20, 12);
  outerLayout->setAlignment(Qt::AlignCenter);

  mainCard_ = new QFrame(this);
  mainCard_->setObjectName(QStringLiteral("welcome-card"));
  mainCard_->setMaximumWidth(1040);
  mainCard_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
  mainCard_->setStyleSheet(QStringLiteral(
      "#welcome-card {"
      "  background: rgba(15, 23, 42, 0.88);"
      "  border: 1px solid rgba(255, 255, 255, 0.18);"
      "  border-radius: 22px;"
      "}"));

  auto *cardLayout = new QVBoxLayout(mainCard_);
  cardLayout->setContentsMargins(30, 22, 30, 22);
  cardLayout->setSpacing(12);

  // App Logo Emblem with Ambient Glow
  auto *iconContainer = new QFrame(mainCard_);
  iconContainer->setFixedSize(68, 68);
  iconContainer->setStyleSheet(QStringLiteral(
      "background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 rgba(59, 130, 246, 0.3), stop:1 rgba(14, 165, 233, 0.1));"
      "border: 1px solid rgba(147, 197, 253, 0.4);"
      "border-radius: 18px;"));
  auto *iconLayout = new QVBoxLayout(iconContainer);
  iconLayout->setContentsMargins(0, 0, 0, 0);
  iconLayout->setAlignment(Qt::AlignCenter);

  auto *iconLabel = new QLabel(iconContainer);
  const QIcon icon = BrowserIcons::appIcon();
  if (!icon.isNull()) {
    iconLabel->setPixmap(icon.pixmap(44, 44));
  }
  iconLabel->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  iconLayout->addWidget(iconLabel);
  cardLayout->addWidget(iconContainer, 0, Qt::AlignHCenter);

  // Title
  titleLabel_ = new QLabel(stepTitle(), mainCard_);
  titleLabel_->setObjectName(QStringLiteral("welcome-title"));
  titleLabel_->setStyleSheet(QStringLiteral(
      "font-size: 25px; font-weight: 800; color: #ffffff; background: transparent; border: none;"));
  titleLabel_->setAlignment(Qt::AlignCenter);
  cardLayout->addWidget(titleLabel_);

  // Subtitle
  subtitleLabel_ = new QLabel(stepSubtitle(), mainCard_);
  subtitleLabel_->setObjectName(QStringLiteral("welcome-subtitle"));
  subtitleLabel_->setStyleSheet(QStringLiteral(
      "font-size: 13.5px; font-weight: 500; color: #f1f5f9; background: transparent; border: none;"));
  subtitleLabel_->setAlignment(Qt::AlignCenter);
  subtitleLabel_->setWordWrap(true);
  subtitleLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  subtitleLabel_->setMinimumHeight(44);
  cardLayout->addWidget(subtitleLabel_);

  cardLayout->addSpacing(2);

  // 7 Feature cards (4 + 3 centered on wide screens; responsive on narrower viewports).
  featuresGrid_ = new QGridLayout();
  featuresGrid_->setContentsMargins(0, 0, 0, 0);
  featuresGrid_->setHorizontalSpacing(12);
  featuresGrid_->setVerticalSpacing(12);

  // 1. Mozilla Gecko
  createEngineCard(
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_engine_title")),
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_engine_desc")),
      cardEngine_);

  // 2. Lang Password
  createFeatureCard(
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_privacy_title")),
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_privacy_desc")),
      QStringLiteral("privacy.svg"), QColor(QStringLiteral("#10b981")),
      true, QStringLiteral("lang_password"), cardPrivacy_);

  // 3. Tor Network (informational only; Tor remains OFF by default, no process/network started)
  createFeatureCard(
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_tor_title")),
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_tor_desc")),
      QStringLiteral("tor-network.svg"), QColor(QStringLiteral("#a855f7")),
      true, QStringLiteral("tor"), cardTor_);

  // 4. uBlock Origin (original bundled extension icon, untinted)
  createFeatureCard(
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_ublock_title")),
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_ublock_desc")),
      QStringLiteral("ublock.svg"), QColor(QStringLiteral("#dc2626")),
      false, QStringLiteral("ublock"), cardUblock_);

  // 5. Audiophile Audio & DSP
  createFeatureCard(
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_audio_title")),
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_audio_desc")),
      QStringLiteral("tune.svg"), QColor(QStringLiteral("#818cf8")),
      true, QStringLiteral("audio"), cardAudio_);

  // 6. Pulse Song Recognition
  createFeatureCard(
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_pulse_title")),
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_pulse_desc")),
      QStringLiteral("music.svg"), QColor(QStringLiteral("#f43f5e")),
      true, QStringLiteral("pulse"), cardPulse_);

  // 7. Smart Download Manager
  createFeatureCard(
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_download_title")),
      dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_download_desc")),
      QStringLiteral("download.svg"), QColor(QStringLiteral("#06b6d4")),
      true, QStringLiteral("download"), cardDownload_);

  relayoutFeatureCards(/*force=*/true);
  cardLayout->addLayout(featuresGrid_);

  cardLayout->addSpacing(4);

  // Application Language Selection Bar
  auto *langContainer = new QFrame(mainCard_);
  langContainer->setObjectName(QStringLiteral("welcome-lang-container"));
  langContainer->setStyleSheet(QStringLiteral(
      "#welcome-lang-container {"
      "  background: rgba(255, 255, 255, 0.045);"
      "  border: 1px solid rgba(255, 255, 255, 0.12);"
      "  border-radius: 12px;"
      "}"));
  auto *langLayout = new QHBoxLayout(langContainer);
  langLayout->setContentsMargins(16, 8, 16, 8);
  langLayout->setSpacing(12);

  auto *langIcon = new QLabel(QStringLiteral("🌐"), langContainer);
  langIcon->setStyleSheet(QStringLiteral("font-size: 15px; background: transparent; border: none;"));
  langLayout->addWidget(langIcon);

  langLabel_ = new QLabel(dalinira::i18n::I18n::text(QStringLiteral("settings.language.select_label")), langContainer);
  langLabel_->setStyleSheet(QStringLiteral(
      "font-size: 12.5px; font-weight: 600; color: #f1f5f9; background: transparent; border: none;"));
  langLayout->addWidget(langLabel_);

  langLayout->addStretch(1);

  langCombo_ = new QComboBox(langContainer);
  langCombo_->setObjectName(QStringLiteral("welcome-language-combo"));
  langCombo_->setCursor(Qt::PointingHandCursor);
  langCombo_->setStyleSheet(QStringLiteral(
      "#welcome-language-combo {"
      "  background: rgba(15, 23, 42, 0.95);"
      "  color: #ffffff;"
      "  border: 1px solid rgba(59, 130, 246, 0.45);"
      "  border-radius: 8px;"
      "  padding: 4px 12px;"
      "  font-size: 12.5px;"
      "  font-weight: 500;"
      "  min-width: 180px;"
      "}"
      "#welcome-language-combo:hover {"
      "  border: 1px solid #38bdf8;"
      "}"
      "#welcome-language-combo QAbstractItemView {"
      "  background: #0f172a;"
      "  color: #ffffff;"
      "  selection-background-color: #2563eb;"
      "  selection-color: #ffffff;"
      "  border: 1px solid rgba(255, 255, 255, 0.15);"
      "  border-radius: 8px;"
      "  padding: 4px;"
      "}"));

  langCombo_->addItem(dalinira::i18n::LanguageManager::instance().formatSystemLanguageLabel(), QStringLiteral("system"));
  for (const auto &info : dalinira::i18n::LanguageManager::instance().supportedLanguages()) {
    langCombo_->addItem(info.nativeName, info.code);
  }
  const QString currentPref = dalinira::i18n::LanguageManager::instance().languagePreference();
  int prefIdx = langCombo_->findData(currentPref);
  if (prefIdx >= 0) {
    langCombo_->setCurrentIndex(prefIdx);
  } else {
    langCombo_->setCurrentIndex(0);
  }

  connect(langCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
    if (idx >= 0 && langCombo_ && !updatingLangCombo_) {
      const QString chosen = langCombo_->itemData(idx).toString();
      dalinira::i18n::LanguageManager::instance().setLanguagePreference(chosen);
    }
  });

  langLayout->addWidget(langCombo_);
  cardLayout->addWidget(langContainer);

  cardLayout->addSpacing(6);

  // Buttons Layout
  auto *buttonsLayout = new QVBoxLayout();
  buttonsLayout->setSpacing(8);
  buttonsLayout->setAlignment(Qt::AlignCenter);

  getStartedBtn_ = new QPushButton(nextButtonText(), mainCard_);
  getStartedBtn_->setObjectName(QStringLiteral("onboarding-get-started-btn"));
  getStartedBtn_->setCursor(Qt::PointingHandCursor);
  getStartedBtn_->setMinimumSize(250, 44);
  getStartedBtn_->setStyleSheet(QStringLiteral(
      "#onboarding-get-started-btn {"
      "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #2563eb, stop:0.5 #3b82f6, stop:1 #06b6d4);"
      "  color: #ffffff;"
      "  font-size: 14.5px;"
      "  font-weight: 700;"
      "  border: none;"
      "  border-radius: 13px;"
      "  padding: 0 32px;"
      "}"
      "#onboarding-get-started-btn:hover {"
      "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #3b82f6, stop:0.5 #60a5fa, stop:1 #22d3ee);"
      "}"
      "#onboarding-get-started-btn:focus {"
      "  border: 2px solid #93c5fd;"
      "}"
      "#onboarding-get-started-btn:pressed {"
      "  background: #1d4ed8;"
      "}"));
  connect(getStartedBtn_, &QPushButton::clicked, this, [this] {
    emit stepCompleted();
  });
  buttonsLayout->addWidget(getStartedBtn_, 0, Qt::AlignHCenter);

  skipBtn_ = new QPushButton(skipButtonText(), mainCard_);
  skipBtn_->setObjectName(QStringLiteral("onboarding-skip-btn"));
  skipBtn_->setCursor(Qt::PointingHandCursor);
  skipBtn_->setStyleSheet(QStringLiteral(
      "#onboarding-skip-btn {"
      "  background: transparent;"
      "  color: #94a3b8;"
      "  font-size: 12.5px;"
      "  font-weight: 500;"
      "  border: none;"
      "  padding: 4px 16px;"
      "}"
      "#onboarding-skip-btn:hover, #onboarding-skip-btn:focus {"
      "  color: #ffffff;"
      "  text-decoration: underline;"
      "}"));
  connect(skipBtn_, &QPushButton::clicked, this, [this] {
    emit skipRequested();
  });
  buttonsLayout->addWidget(skipBtn_, 0, Qt::AlignHCenter);

  cardLayout->addLayout(buttonsLayout);

  outerLayout->addWidget(mainCard_, 0, Qt::AlignCenter);
}

void WelcomeStep::retranslateUi() {
  if (titleLabel_) titleLabel_->setText(stepTitle());
  if (subtitleLabel_) subtitleLabel_->setText(stepSubtitle());
  if (cardEngine_.titleLabel) {
    cardEngine_.titleLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_engine_title")));
    cardEngine_.descLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_engine_desc")));
  }
  if (cardPrivacy_.titleLabel) {
    cardPrivacy_.titleLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_privacy_title")));
    cardPrivacy_.descLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_privacy_desc")));
  }
  if (cardTor_.titleLabel) {
    cardTor_.titleLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_tor_title")));
    cardTor_.descLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_tor_desc")));
  }
  if (cardUblock_.titleLabel) {
    cardUblock_.titleLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_ublock_title")));
    cardUblock_.descLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_ublock_desc")));
  }
  if (cardAudio_.titleLabel) {
    cardAudio_.titleLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_audio_title")));
    cardAudio_.descLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_audio_desc")));
  }
  if (cardPulse_.titleLabel) {
    cardPulse_.titleLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_pulse_title")));
    cardPulse_.descLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_pulse_desc")));
  }
  if (cardDownload_.titleLabel) {
    cardDownload_.titleLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_download_title")));
    cardDownload_.descLabel->setText(dalinira::i18n::I18n::text(QStringLiteral("onboarding.feature_download_desc")));
  }
  if (langLabel_) {
    langLabel_->setText(dalinira::i18n::I18n::text(QStringLiteral("settings.language.select_label")));
  }
  if (langCombo_) {
    updatingLangCombo_ = true;
    langCombo_->setItemText(0, dalinira::i18n::LanguageManager::instance().formatSystemLanguageLabel());
    updatingLangCombo_ = false;
  }
  if (getStartedBtn_) getStartedBtn_->setText(nextButtonText());
  if (skipBtn_) skipBtn_->setText(skipButtonText());
  QTimer::singleShot(0, this, [this] { fitFeatureCards(); });
}

}  // namespace dalinira::onboarding
