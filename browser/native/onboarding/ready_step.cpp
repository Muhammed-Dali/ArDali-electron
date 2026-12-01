#include "ready_step.h"

#include "core/browser_icons.h"
#include "core/search_engine_definition.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include "onboarding_manager.h"
#include "search_privacy_step.h"

#include <QDateTime>
#include <QFile>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QResizeEvent>
#include <QSettings>
#include <QSvgRenderer>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

using dalinira::i18n::I18n;

namespace dalinira::onboarding {

namespace {

QPixmap loadSvgPixmap(const QString &relativeName, int size, const QColor &tint) {
  // The icons are compiled into the application's resources.
  const QStringList candidates = {QStringLiteral(":/browser-icons/") + relativeName};
  for (const auto &path : candidates) {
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
  }

  // Pure QPainter vector fallback ensuring icons never fail
  QPixmap pm(size, size);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(QPen(tint.isValid() ? tint : QColor(QStringLiteral("#38bdf8")),
                2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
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
  } else if (relativeName == QLatin1String("window.svg") || relativeName == QLatin1String("appearance.svg")) {
    p.drawRoundedRect(QRectF(size * 0.15, size * 0.18, size * 0.70, size * 0.64), 3, 3);
    p.drawLine(QPointF(size * 0.15, size * 0.36), QPointF(size * 0.85, size * 0.36));
    p.drawLine(QPointF(size * 0.45, size * 0.36), QPointF(size * 0.45, size * 0.82));
  } else if (relativeName == QLatin1String("search.svg")) {
    p.drawEllipse(QPointF(size * 0.42, size * 0.42), size * 0.26, size * 0.26);
    p.drawLine(QPointF(size * 0.62, size * 0.62), QPointF(size * 0.85, size * 0.85));
  } else if (relativeName == QLatin1String("performance.svg")) {
    p.drawEllipse(QPointF(size * 0.5, size * 0.5), size * 0.35, size * 0.35);
    p.drawEllipse(QPointF(size * 0.5, size * 0.5), size * 0.15, size * 0.15);
  }
  return pm;
}

QWidget *summaryCard(const QString &title, QLabel **headingOut, QLabel **valueOut, QLabel **iconOut,
                     const QString &badgeBg, const QString &badgeBorder, QWidget *parent) {
  auto *card = new QWidget(parent);
  card->setObjectName(QStringLiteral("readySummaryCard"));
  card->setMinimumWidth(290);
  card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  auto *layout = new QHBoxLayout(card);
  layout->setContentsMargins(18, 14, 18, 14);
  layout->setSpacing(14);

  // Icon Badge Container (48x48)
  auto *badge = new QFrame(card);
  badge->setObjectName(QStringLiteral("readySummaryBadge"));
  badge->setFixedSize(48, 48);
  badge->setStyleSheet(QStringLiteral(
      "background: %1; border: 1px solid %2; border-radius: 12px;").arg(badgeBg, badgeBorder));

  auto *badgeLayout = new QVBoxLayout(badge);
  badgeLayout->setContentsMargins(0, 0, 0, 0);
  badgeLayout->setAlignment(Qt::AlignCenter);

  *iconOut = new QLabel(badge);
  (*iconOut)->setObjectName(QStringLiteral("readySummaryIcon"));
  (*iconOut)->setFixedSize(28, 28);
  (*iconOut)->setAlignment(Qt::AlignCenter);
  (*iconOut)->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  badgeLayout->addWidget(*iconOut, 0, Qt::AlignCenter);

  layout->addWidget(badge, 0, Qt::AlignVCenter);

  // Text container (Heading + Value)
  auto *textLayout = new QVBoxLayout();
  textLayout->setContentsMargins(0, 0, 0, 0);
  textLayout->setSpacing(4);

  *headingOut = new QLabel(title, card);
  (*headingOut)->setObjectName(QStringLiteral("readySummaryHeading"));
  (*headingOut)->setWordWrap(true);
  (*headingOut)->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  (*headingOut)->setAlignment(Qt::AlignLeading | Qt::AlignVCenter);

  *valueOut = new QLabel(card);
  (*valueOut)->setObjectName(QStringLiteral("readySummaryValue"));
  (*valueOut)->setWordWrap(true);
  (*valueOut)->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);
  (*valueOut)->setAlignment(Qt::AlignLeading | Qt::AlignTop);

  textLayout->addStretch(1);
  textLayout->addWidget(*headingOut);
  textLayout->addWidget(*valueOut);
  textLayout->addStretch(1);

  layout->addLayout(textLayout, 1);
  return card;
}

QString layoutName(const QString &layout) {
  if (layout == QLatin1String("left_panel"))
    return I18n::text(QStringLiteral("onboarding.layout_left_name"));
  if (layout == QLatin1String("right_panel"))
    return I18n::text(QStringLiteral("onboarding.layout_right_name"));
  if (layout == QLatin1String("floating") || layout == QLatin1String("floating_panel"))
    return I18n::text(QStringLiteral("onboarding.layout_floating_name"));
  return I18n::text(QStringLiteral("onboarding.layout_classic_name"));
}

QString themeName(const QString &theme) {
  if (theme == QLatin1String("light"))
    return I18n::text(QStringLiteral("settings.appearance.theme_light"));
  if (theme == QLatin1String("dark"))
    return I18n::text(QStringLiteral("settings.appearance.theme_dark"));
  return I18n::text(QStringLiteral("settings.appearance.theme_system"));
}

}  // namespace

ReadyStep::ReadyStep(ISearchPrivacyPreferences *searchPrivacyPreferences,
                     dalinira::core::IDefaultBrowserIntegration *defaultBrowserIntegration,
                     QWidget *parent)
    : OnboardingStep(parent),
      searchPrivacyPreferences_(searchPrivacyPreferences),
      defaultBrowserIntegration_(defaultBrowserIntegration) {
  auto *outer = new QVBoxLayout(this);
  outer->setContentsMargins(24, 8, 24, 4);
  outer->setAlignment(Qt::AlignCenter);

  auto *panel = new QFrame(this);
  panel->setObjectName(QStringLiteral("ready-card-container"));
  panel->setMaximumWidth(780);
  panel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);

  auto *root = new QVBoxLayout(panel);
  root->setContentsMargins(34, 26, 34, 26);
  root->setSpacing(14);

  auto *logoBox = new QFrame(panel);
  logoBox->setFixedSize(64, 64);
  logoBox->setStyleSheet(QStringLiteral(
      "background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 rgba(59, 130, 246, 0.3), stop:1 rgba(14, 165, 233, 0.1));"
      "border: 1px solid rgba(147, 197, 253, 0.4);"
      "border-radius: 18px;"));
  auto *logoLayout = new QVBoxLayout(logoBox);
  logoLayout->setContentsMargins(0, 0, 0, 0);
  logoLayout->setAlignment(Qt::AlignCenter);
  auto *logoLabel = new QLabel(logoBox);
  const QIcon appIco = BrowserIcons::appIcon();
  if (!appIco.isNull()) logoLabel->setPixmap(appIco.pixmap(40, 40));
  logoLabel->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  logoLayout->addWidget(logoLabel);
  root->addWidget(logoBox, 0, Qt::AlignHCenter);

  auto *brand = new QLabel(QStringLiteral("DaliNira"), panel);
  brand->setObjectName(QStringLiteral("readyBrand"));
  brand->setAlignment(Qt::AlignCenter);
  root->addWidget(brand);

  titleLabel_ = new QLabel(stepTitle(), panel);
  titleLabel_->setObjectName(QStringLiteral("readyTitle"));
  titleLabel_->setAlignment(Qt::AlignCenter);
  root->addWidget(titleLabel_);

  subtitleLabel_ = new QLabel(stepSubtitle(), panel);
  subtitleLabel_->setObjectName(QStringLiteral("readySubtitle"));
  subtitleLabel_->setAlignment(Qt::AlignCenter);
  subtitleLabel_->setWordWrap(true);
  root->addWidget(subtitleLabel_);

  summaryGrid_ = new QWidget(panel);
  summaryGrid_->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  auto *grid = new QGridLayout(summaryGrid_);
  grid->setContentsMargins(0, 6, 0, 6);
  grid->setHorizontalSpacing(14);
  grid->setVerticalSpacing(12);
  grid->setColumnStretch(0, 1);
  grid->setColumnStretch(1, 1);

  grid->addWidget(summaryCard(I18n::text(QStringLiteral("onboarding.ready.engine")),
                              &engineHeading_, &engineValue_, &engineIconLabel_,
                              QStringLiteral("rgba(56, 189, 248, 0.16)"),
                              QStringLiteral("rgba(56, 189, 248, 0.38)"),
                              summaryGrid_), 0, 0);
  grid->addWidget(summaryCard(I18n::text(QStringLiteral("onboarding.ready.appearance")),
                              &layoutThemeHeading_, &layoutThemeValue_, &layoutThemeIconLabel_,
                              QStringLiteral("rgba(168, 85, 247, 0.16)"),
                              QStringLiteral("rgba(168, 85, 247, 0.38)"),
                              summaryGrid_), 0, 1);
  grid->addWidget(summaryCard(I18n::text(QStringLiteral("onboarding.ready.search")),
                              &searchHeading_, &searchValue_, &searchIconLabel_,
                              QStringLiteral("rgba(245, 158, 11, 0.16)"),
                              QStringLiteral("rgba(245, 158, 11, 0.38)"),
                              summaryGrid_), 1, 0);
  grid->addWidget(summaryCard(I18n::text(QStringLiteral("onboarding.ready.privacy")),
                              &privacyHeading_, &privacyValue_, &privacyIconLabel_,
                              QStringLiteral("rgba(16, 185, 129, 0.16)"),
                              QStringLiteral("rgba(16, 185, 129, 0.38)"),
                              summaryGrid_), 1, 1);
  root->addWidget(summaryGrid_);

  statusLabel_ = new QLabel(panel);
  statusLabel_->setObjectName(QStringLiteral("readyStatus"));
  statusLabel_->setAlignment(Qt::AlignCenter);
  statusLabel_->hide();
  root->addWidget(statusLabel_);

  auto *actions = new QHBoxLayout;
  actions->setSpacing(12);
  actions->addStretch(1);
  makeDefaultButton_ = new QPushButton(
      I18n::text(QStringLiteral("onboarding.ready.make_default")), panel);
  makeDefaultButton_->setObjectName(QStringLiteral("onboarding-make-default"));
  makeDefaultButton_->setCursor(Qt::PointingHandCursor);
  makeDefaultButton_->setMinimumHeight(42);
  notNowButton_ = new QPushButton(
      I18n::text(QStringLiteral("onboarding.ready.not_now")), panel);
  notNowButton_->setObjectName(QStringLiteral("onboarding-default-not-now"));
  notNowButton_->setCursor(Qt::PointingHandCursor);
  notNowButton_->setMinimumHeight(42);
  actions->addWidget(makeDefaultButton_);
  actions->addWidget(notNowButton_);
  actions->addStretch(1);
  root->addLayout(actions);

  outer->addWidget(panel, 0, Qt::AlignCenter);

  connect(makeDefaultButton_, &QPushButton::clicked, this, &ReadyStep::chooseMakeDefault);
  connect(notNowButton_, &QPushButton::clicked, this, &ReadyStep::chooseNotNow);
  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged,
          this, &ReadyStep::retranslateUi);

  setStyleSheet(QStringLiteral(
      "#ready-card-container { background:rgba(15, 23, 42, 0.88); border:1px solid rgba(255, 255, 255, 0.18); border-radius:22px; }"
      "#readyBrand { color:#93c5fd; font-size:15px; font-weight:800; letter-spacing:2px; background:transparent; border:none; }"
      "#readyTitle { color:#ffffff; font-size:28px; font-weight:800; background:transparent; border:none; }"
      "#readySubtitle { color:#e2e8f0; font-size:14px; font-weight:500; background:transparent; border:none; }"
      "#readySummaryCard { background:rgba(255, 255, 255, 0.055); border:1px solid rgba(255, 255, 255, 0.14); border-radius:14px; }"
      "#readySummaryCard:hover { background:rgba(255, 255, 255, 0.085); border-color:rgba(255, 255, 255, 0.24); }"
      "#readySummaryHeading { color:#94a3b8; font-size:11px; font-weight:650; background:transparent; border:none; }"
      "#readySummaryValue { color:#ffffff; font-size:15px; font-weight:700; background:transparent; border:none; }"
      "#readyStatus { color:#93c5fd; font-size:13px; background:transparent; border:none; }"
      "#onboarding-make-default { background:qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #2563eb, stop:1 #06b6d4); color:#ffffff; border:0; border-radius:11px; padding:0 24px; font-size:13.5px; font-weight:700; }"
      "#onboarding-make-default:hover { background:qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #3b82f6, stop:1 #22d3ee); }"
      "#onboarding-make-default:focus { border:2px solid #93c5fd; }"
      "#onboarding-default-not-now { background:rgba(255, 255, 255, 0.08); color:#f1f5f9; border:1px solid rgba(255, 255, 255, 0.18); border-radius:11px; padding:0 22px; font-size:13.5px; font-weight:600; }"
      "#onboarding-default-not-now:hover, #onboarding-default-not-now:focus { background:rgba(255, 255, 255, 0.14); border-color:rgba(147, 197, 253, 0.5); }"));
  refreshSummary();
}

QString ReadyStep::stepTitle() const {
  return I18n::text(QStringLiteral("onboarding.ready.title"));
}

QString ReadyStep::stepSubtitle() const {
  return I18n::text(QStringLiteral("onboarding.ready.subtitle"));
}

void ReadyStep::retranslateUi() {
  if (titleLabel_) titleLabel_->setText(stepTitle());
  if (subtitleLabel_) subtitleLabel_->setText(stepSubtitle());
  if (engineHeading_) engineHeading_->setText(I18n::text(QStringLiteral("onboarding.ready.engine")));
  if (layoutThemeHeading_) layoutThemeHeading_->setText(I18n::text(QStringLiteral("onboarding.ready.appearance")));
  if (searchHeading_) searchHeading_->setText(I18n::text(QStringLiteral("onboarding.ready.search")));
  if (privacyHeading_) privacyHeading_->setText(I18n::text(QStringLiteral("onboarding.ready.privacy")));
  if (makeDefaultButton_) makeDefaultButton_->setText(I18n::text(QStringLiteral("onboarding.ready.make_default")));
  if (notNowButton_) notNowButton_->setText(I18n::text(QStringLiteral("onboarding.ready.not_now")));
  refreshSummary();
}

void ReadyStep::onStepEntering() {
  finishing_ = false;
  makeDefaultButton_->setEnabled(true);
  notNowButton_->setEnabled(true);
  statusLabel_->hide();
  retranslateUi();
  if (!OnboardingManager::animationsEnabled()) return;
  auto *effect = new QGraphicsOpacityEffect(summaryGrid_);
  summaryGrid_->setGraphicsEffect(effect);
  auto *animation = new QPropertyAnimation(effect, "opacity", summaryGrid_);
  animation->setDuration(220);
  animation->setStartValue(0.25);
  animation->setEndValue(1.0);
  connect(animation, &QPropertyAnimation::finished, summaryGrid_, [this, animation] {
    summaryGrid_->setGraphicsEffect(nullptr);
    animation->deleteLater();
  });
  animation->start();
}

void ReadyStep::refreshSummary() {
  const auto &manager = OnboardingManager::instance();
  // Informational: DaliNira runs Mozilla's Gecko engine (no choice here).
  engineSummary_ = QStringLiteral("Firefox (Gecko)");
  layoutThemeSummary_ = QStringLiteral("%1 · %2")
      .arg(layoutName(manager.selectedLayout()), themeName(manager.selectedTheme()));
  searchSummary_ = searchPrivacyPreferences_
      ? searchPrivacyPreferences_->searchEngine() : QStringLiteral("DuckDuckGo");
  privacySummary_ = I18n::text(searchPrivacyPreferences_ && !searchPrivacyPreferences_->blockerEnabled()
      ? QStringLiteral("onboarding.search_privacy.blocker_off")
      : QStringLiteral("onboarding.search_privacy.blocker_on"));

  if (engineValue_) engineValue_->setText(engineSummary_);
  if (layoutThemeValue_) layoutThemeValue_->setText(layoutThemeSummary_);
  if (searchValue_) searchValue_->setText(searchSummary_);
  if (privacyValue_) privacyValue_->setText(privacySummary_);

  // Update Icons
  if (engineIconLabel_) {
    QPixmap p = BrowserIcons::geckoIcon().pixmap(28, 28);
    if (p.isNull()) p = loadSvgPixmap(QStringLiteral("performance.svg"), 28, QColor(QStringLiteral("#38bdf8")));
    engineIconLabel_->setPixmap(p);
  }

  if (layoutThemeIconLabel_) {
    QPixmap p = loadSvgPixmap(QStringLiteral("window.svg"), 28, QColor(QStringLiteral("#c084fc")));
    if (p.isNull()) p = loadSvgPixmap(QStringLiteral("appearance.svg"), 28, QColor(QStringLiteral("#c084fc")));
    if (p.isNull()) p = BrowserIcons::icon(BrowserIcon::Appearance).pixmap(28, 28);
    layoutThemeIconLabel_->setPixmap(p);
  }

  if (searchIconLabel_) {
    const QString resPath = dalinira::core::searchEngineResourcePath(searchSummary_);
    QPixmap p;
    if (QFile::exists(resPath)) {
      QIcon engIcon(resPath);
      if (!engIcon.isNull()) p = engIcon.pixmap(28, 28);
    }
    if (p.isNull()) p = loadSvgPixmap(QStringLiteral("search.svg"), 28, QColor(QStringLiteral("#fbbf24")));
    searchIconLabel_->setPixmap(p);
  }

  if (privacyIconLabel_) {
    QPixmap p = loadSvgPixmap(QStringLiteral("privacy.svg"), 28, QColor(QStringLiteral("#34d399")));
    if (p.isNull()) p = BrowserIcons::icon(BrowserIcon::Privacy).pixmap(28, 28);
    privacyIconLabel_->setPixmap(p);
  }

  fitSummaryCards();
  QTimer::singleShot(0, this, [this] { fitSummaryCards(); });
}

void ReadyStep::resizeEvent(QResizeEvent *event) {
  OnboardingStep::resizeEvent(event);
  fitSummaryCards();
}

void ReadyStep::fitSummaryCards() {
  struct Entry {
    QLabel *heading;
    QLabel *value;
  };
  const Entry entries[] = {
      {engineHeading_, engineValue_},
      {layoutThemeHeading_, layoutThemeValue_},
      {searchHeading_, searchValue_},
      {privacyHeading_, privacyValue_},
  };

  int maxCardHeight = 76;
  for (const auto &entry : entries) {
    if (!entry.heading || !entry.value) continue;
    QWidget *card = entry.heading->parentWidget();
    if (!card) continue;
    entry.heading->ensurePolished();
    entry.value->ensurePolished();
    const QMargins m = card->layout() ? card->layout()->contentsMargins() : QMargins(18, 14, 18, 14);
    const int cardWidth = std::max(card->width(), card->minimumWidth());
    const int textWidth = std::max(140, cardWidth - m.left() - m.right() - 48 - 14);
    const int hNeeded = std::max(
        entry.heading->sizeHint().height(),
        entry.heading->hasHeightForWidth() ? entry.heading->heightForWidth(textWidth) : 0);
    const int vNeeded = std::max(
        entry.value->sizeHint().height(),
        entry.value->hasHeightForWidth() ? entry.value->heightForWidth(textWidth) : 0);
    entry.heading->setMinimumHeight(hNeeded);
    entry.value->setMinimumHeight(vNeeded);
    maxCardHeight = std::max(maxCardHeight, m.top() + m.bottom() + std::max(48, hNeeded + 4 + vNeeded));
  }

  for (const auto &entry : entries) {
    if (entry.heading && entry.heading->parentWidget()) {
      entry.heading->parentWidget()->setMinimumHeight(maxCardHeight);
    }
  }

  if (summaryGrid_) summaryGrid_->updateGeometry();
  updateGeometry();
  if (parentWidget()) parentWidget()->updateGeometry();
}

void ReadyStep::chooseMakeDefault() {
  if (finishing_) return;
  finishing_ = true;
  makeDefaultButton_->setEnabled(false);
  notNowButton_->setEnabled(false);
  statusLabel_->setText(I18n::text(QStringLiteral("onboarding.ready.default_working")));
  statusLabel_->show();
  if (!defaultBrowserIntegration_) {
    finishWithResult(dalinira::core::DefaultBrowserResult::Unsupported);
    return;
  }
  QPointer<ReadyStep> guard(this);
  defaultBrowserIntegration_->requestDefaultBrowser([guard](dalinira::core::DefaultBrowserResult result) {
    if (guard) guard->finishWithResult(result);
  });
}

void ReadyStep::chooseNotNow() {
  if (finishing_) return;
  finishing_ = true;
  QSettings().setValue(QString::fromLatin1(dalinira::core::kDefaultBrowserLastPromptUtcKey),
                       QDateTime::currentDateTimeUtc());
  emit stepCompleted();
}

void ReadyStep::finishWithResult(dalinira::core::DefaultBrowserResult result) {
  if (result == dalinira::core::DefaultBrowserResult::Success
      || result == dalinira::core::DefaultBrowserResult::AlreadyDefault) {
    QSettings settings;
    settings.remove(QString::fromLatin1(dalinira::core::kDefaultBrowserPromptDisabledKey));
    settings.remove(QString::fromLatin1(dalinira::core::kDefaultBrowserLastPromptUtcKey));
    statusLabel_->setText(I18n::text(QStringLiteral("onboarding.ready.default_done")));
  } else if (result == dalinira::core::DefaultBrowserResult::Unsupported) {
    QSettings().setValue(QString::fromLatin1(dalinira::core::kDefaultBrowserLastPromptUtcKey),
                         QDateTime::currentDateTimeUtc());
    statusLabel_->setText(I18n::text(QStringLiteral("onboarding.ready.default_unsupported")));
  } else {
    QSettings().setValue(QString::fromLatin1(dalinira::core::kDefaultBrowserLastPromptUtcKey),
                         QDateTime::currentDateTimeUtc());
    statusLabel_->setText(I18n::text(QStringLiteral("onboarding.ready.default_failed")));
  }
  emit defaultBrowserFinished(result);
  emit stepCompleted();
}

}  // namespace dalinira::onboarding
