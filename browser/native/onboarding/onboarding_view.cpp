#include "onboarding_view.h"
#include "aurora_wave_background.h"
#include "onboarding_manager.h"
#include "onboarding_step.h"
#include "welcome_step.h"
#include "import_step.h"
#include "layout_step.h"
#include "search_privacy_step.h"
#include "ready_step.h"
#include "core/browser_icons.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"

#include <QCoreApplication>
#include <QFile>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QSvgRenderer>
#include <QVBoxLayout>

namespace dalinira::onboarding {

namespace {

// A stacked widget whose sizeHint follows only its current page so the centered
// navigation block sits directly below each step's own content without large gaps.
class FittingStackedWidget final : public QStackedWidget {
 public:
  explicit FittingStackedWidget(QWidget *parent = nullptr) : QStackedWidget(parent) {
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
    connect(this, &QStackedWidget::currentChanged, this, [this](int) {
      updateGeometry();
      if (parentWidget()) parentWidget()->updateGeometry();
    });
  }

  QSize sizeHint() const override {
    if (QWidget *w = currentWidget()) return w->sizeHint();
    return QStackedWidget::sizeHint();
  }

  QSize minimumSizeHint() const override {
    if (QWidget *w = currentWidget()) return w->minimumSizeHint();
    return QStackedWidget::minimumSizeHint();
  }
};

QPixmap loadInfoIconPixmap(int size, const QColor &tint) {
  const QString path = QStringLiteral(":/browser-icons/info.svg");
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
  QPixmap pm(size, size);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(QPen(tint, 1.5));
  p.drawEllipse(QRectF(1.5, 1.5, size - 3.0, size - 3.0));
  p.drawLine(QPointF(size * 0.5, size * 0.45), QPointF(size * 0.5, size * 0.75));
  p.setBrush(tint);
  p.drawEllipse(QPointF(size * 0.5, size * 0.30), 1.0, 1.0);
  return pm;
}

QString resolveApplicationVersion() {
  const QString runtimeVersion = QCoreApplication::applicationVersion().trimmed();
  if (!runtimeVersion.isEmpty()) return runtimeVersion;
#ifdef DALINIRA_BROWSER_VERSION
  return QStringLiteral(DALINIRA_BROWSER_VERSION);
#else
  return QStringLiteral("0.0.0");
#endif
}

QScrollArea *createTransparentScrollArea(QWidget *parent, const QString &objectName) {
  auto *scroll = new QScrollArea(parent);
  scroll->setObjectName(objectName);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidgetResizable(true);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  scroll->setStyleSheet(QStringLiteral(
      "QScrollArea { background: transparent; border: none; }"
      "QScrollArea > QWidget > QWidget { background: transparent; }"
      "QScrollBar:vertical { background: transparent; width: 8px; margin: 4px 2px; }"
      "QScrollBar::handle:vertical { background: rgba(255, 255, 255, 0.22); border-radius: 4px; min-height: 24px; }"
      "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"));
  return scroll;
}

}  // namespace

OnboardingView::OnboardingView(IBrowserDataReceiver *dataReceiver,
                               ISearchPrivacyPreferences *searchPrivacyPreferences,
                               QWidget *parent,
                               dalinira::core::IDefaultBrowserIntegration *defaultBrowserIntegration)
    : QWidget(parent) {
  setupUi();

  // Register the 5 core onboarding steps (About page is kept outside this list).
  addStep(new WelcomeStep(this));
  addStep(new ImportStep(dataReceiver, this));
  addStep(new LayoutStep(this));
  addStep(new SearchPrivacyStep(searchPrivacyPreferences, this));
  addStep(new ReadyStep(searchPrivacyPreferences, defaultBrowserIntegration, this));

  // Check saved state for safe resume by step id.
  QString savedId = OnboardingManager::instance().currentStepId();
  if (savedId == QLatin1String("engine")) savedId = QStringLiteral("layout");
  int savedIndex = 0;
  for (int i = 0; i < steps_.size(); ++i)
    if (steps_[i]->stepId() == savedId) savedIndex = i;
  if (savedIndex > 0 && savedIndex < steps_.size()) {
    goToStep(savedIndex, TransitionDirection::Immediate);
  } else {
    goToStep(0, TransitionDirection::Immediate);
  }

  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged,
          this, [this] {
    for (auto *step : steps_) {
      if (auto *ws = qobject_cast<WelcomeStep *>(step)) ws->retranslateUi();
      else if (auto *is = qobject_cast<ImportStep *>(step)) is->retranslateUi();
      else if (auto *ls = qobject_cast<LayoutStep *>(step)) ls->retranslateUi();
      else if (auto *sp = qobject_cast<SearchPrivacyStep *>(step)) sp->retranslateUi();
      else if (auto *rs = qobject_cast<ReadyStep *>(step)) rs->retranslateUi();
    }
    retranslateAboutUi();
    updateNavigationState();
  });
}

void OnboardingView::setupUi() {
  setObjectName(QStringLiteral("onboarding-view"));
  setStyleSheet(QStringLiteral("#onboarding-view { background: transparent; }"));

  auroraBackground_ = new AuroraWaveBackground(this);
  auroraBackground_->lower();

  auto *rootLayout = new QVBoxLayout(this);
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->setSpacing(0);

  // Subtle top bar holding the top-right "About DaliNira" button, spaced cleanly
  // to the left of OnboardingWindow's close button.
  auto *topBar = new QWidget(this);
  topBar->setObjectName(QStringLiteral("onboarding-top-bar"));
  topBar->setStyleSheet(QStringLiteral("#onboarding-top-bar { background: transparent; }"));
  auto *topBarLayout = new QHBoxLayout(topBar);
  topBarLayout->setContentsMargins(24, 14, 66, 2);
  topBarLayout->addStretch(1);

  aboutBtn_ = new QPushButton(dalinira::i18n::I18n::text(QStringLiteral("onboarding.about.button")), topBar);
  aboutBtn_->setObjectName(QStringLiteral("onboarding-about-btn"));
  aboutBtn_->setIcon(QIcon(loadInfoIconPixmap(15, QColor(QStringLiteral("#cbd5e1")))));
  aboutBtn_->setIconSize(QSize(15, 15));
  aboutBtn_->setCursor(Qt::PointingHandCursor);
  aboutBtn_->setStyleSheet(QStringLiteral(
      "#onboarding-about-btn {"
      "  background: rgba(15, 23, 42, 0.52);"
      "  color: #e2e8f0;"
      "  font-size: 12px;"
      "  font-weight: 600;"
      "  border: 1px solid rgba(255, 255, 255, 0.16);"
      "  border-radius: 9px;"
      "  padding: 6px 12px;"
      "}"
      "#onboarding-about-btn:hover, #onboarding-about-btn:focus {"
      "  background: rgba(30, 41, 59, 0.80);"
      "  color: #ffffff;"
      "  border-color: rgba(147, 197, 253, 0.55);"
      "}"));
  connect(aboutBtn_, &QPushButton::clicked, this, &OnboardingView::showAboutPage);
  topBarLayout->addWidget(aboutBtn_);
  rootLayout->addWidget(topBar, 0);

  // Main stack switches between the 5-step wizard (index 0) and the in-wizard About page (index 1).
  mainStack_ = new QStackedWidget(this);
  mainStack_->setObjectName(QStringLiteral("onboarding-main-stack"));
  mainStack_->setStyleSheet(QStringLiteral("#onboarding-main-stack { background: transparent; }"));

  // Index 0: Wizard page (vertically centered step content + centered navigation immediately below).
  wizardScroll_ = createTransparentScrollArea(mainStack_, QStringLiteral("onboarding-wizard-scroll"));
  auto *wizardContent = new QWidget(wizardScroll_);
  wizardContent->setObjectName(QStringLiteral("onboarding-wizard-content"));
  wizardContent->setStyleSheet(QStringLiteral("background: transparent;"));
  auto *wizardLayout = new QVBoxLayout(wizardContent);
  wizardLayout->setContentsMargins(12, 4, 12, 18);
  wizardLayout->setSpacing(0);

  wizardLayout->addStretch(1);

  stepStack_ = new FittingStackedWidget(wizardContent);
  stepStack_->setObjectName(QStringLiteral("onboarding-step-stack"));
  stepStack_->setStyleSheet(QStringLiteral("#onboarding-step-stack { background: transparent; }"));
  wizardLayout->addWidget(stepStack_, 0);

  // Centered navigation container integrated right beneath the step content.
  navContainer_ = new QWidget(wizardContent);
  navContainer_->setObjectName(QStringLiteral("onboarding-nav-container"));
  navContainer_->setStyleSheet(QStringLiteral("#onboarding-nav-container { background: transparent; }"));
  auto *navOuter = new QVBoxLayout(navContainer_);
  navOuter->setContentsMargins(0, 14, 0, 4);
  navOuter->setSpacing(8);
  navOuter->setAlignment(Qt::AlignHCenter);

  auto *navButtonsRow = new QHBoxLayout();
  navButtonsRow->setContentsMargins(0, 0, 0, 0);
  navButtonsRow->setSpacing(12);
  navButtonsRow->setAlignment(Qt::AlignCenter);

  backBtn_ = new QPushButton(dalinira::i18n::I18n::text(QStringLiteral("onboarding.back")), navContainer_);
  backBtn_->setObjectName(QStringLiteral("onboarding-nav-back-btn"));
  backBtn_->setCursor(Qt::PointingHandCursor);
  backBtn_->setMinimumSize(116, 40);
  backBtn_->setStyleSheet(QStringLiteral(
      "#onboarding-nav-back-btn {"
      "  background: rgba(15, 23, 42, 0.72);"
      "  color: #f1f5f9;"
      "  font-size: 13.5px;"
      "  font-weight: 600;"
      "  border: 1px solid rgba(255, 255, 255, 0.18);"
      "  border-radius: 11px;"
      "  padding: 0 20px;"
      "}"
      "#onboarding-nav-back-btn:hover, #onboarding-nav-back-btn:focus {"
      "  background: rgba(30, 41, 59, 0.90);"
      "  border-color: rgba(147, 197, 253, 0.5);"
      "}"));
  connect(backBtn_, &QPushButton::clicked, this, &OnboardingView::goToPreviousStep);
  navButtonsRow->addWidget(backBtn_);

  nextBtn_ = new QPushButton(dalinira::i18n::I18n::text(QStringLiteral("onboarding.next")), navContainer_);
  nextBtn_->setObjectName(QStringLiteral("onboarding-nav-next-btn"));
  nextBtn_->setCursor(Qt::PointingHandCursor);
  nextBtn_->setMinimumSize(168, 40);
  nextBtn_->setStyleSheet(QStringLiteral(
      "#onboarding-nav-next-btn {"
      "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #2563eb, stop:0.5 #3b82f6, stop:1 #06b6d4);"
      "  color: #ffffff;"
      "  font-size: 13.5px;"
      "  font-weight: 700;"
      "  border: none;"
      "  border-radius: 11px;"
      "  padding: 0 28px;"
      "}"
      "#onboarding-nav-next-btn:hover {"
      "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #3b82f6, stop:0.5 #60a5fa, stop:1 #22d3ee);"
      "}"
      "#onboarding-nav-next-btn:focus {"
      "  border: 2px solid #93c5fd;"
      "}"
      "#onboarding-nav-next-btn:pressed {"
      "  background: #1d4ed8;"
      "}"));
  connect(nextBtn_, &QPushButton::clicked, this, &OnboardingView::goToNextStep);
  navButtonsRow->addWidget(nextBtn_);

  navOuter->addLayout(navButtonsRow);

  skipBtn_ = new QPushButton(dalinira::i18n::I18n::text(QStringLiteral("onboarding.skip")), navContainer_);
  skipBtn_->setObjectName(QStringLiteral("onboarding-nav-skip-btn"));
  skipBtn_->setCursor(Qt::PointingHandCursor);
  skipBtn_->setStyleSheet(QStringLiteral(
      "#onboarding-nav-skip-btn {"
      "  background: transparent;"
      "  color: #cbd5e1;"
      "  font-size: 12.5px;"
      "  font-weight: 500;"
      "  border: none;"
      "  padding: 4px 14px;"
      "}"
      "#onboarding-nav-skip-btn:hover, #onboarding-nav-skip-btn:focus {"
      "  color: #ffffff;"
      "  text-decoration: underline;"
      "}"));
  connect(skipBtn_, &QPushButton::clicked, this, &OnboardingView::skip);
  navOuter->addWidget(skipBtn_, 0, Qt::AlignHCenter);

  stepIndicator_ = new QLabel(navContainer_);
  stepIndicator_->setObjectName(QStringLiteral("onboarding-step-indicator"));
  stepIndicator_->setAlignment(Qt::AlignCenter);
  stepIndicator_->setStyleSheet(QStringLiteral(
      "#onboarding-step-indicator {"
      "  color: #cbd5e1;"
      "  font-size: 12px;"
      "  font-weight: 600;"
      "  background: rgba(15, 23, 42, 0.45);"
      "  border: 1px solid rgba(255, 255, 255, 0.12);"
      "  border-radius: 10px;"
      "  padding: 3px 12px;"
      "}"));
  navOuter->addWidget(stepIndicator_, 0, Qt::AlignHCenter);

  wizardLayout->addWidget(navContainer_, 0, Qt::AlignHCenter);
  wizardLayout->addStretch(1);

  wizardScroll_->setWidget(wizardContent);
  mainStack_->addWidget(wizardScroll_);

  // Index 1: In-wizard About DaliNira page (never alters onboarding step count or state).
  aboutScroll_ = createTransparentScrollArea(mainStack_, QStringLiteral("onboarding-about-scroll"));
  aboutScroll_->setWidget(createAboutPage());
  mainStack_->addWidget(aboutScroll_);

  mainStack_->setCurrentWidget(wizardScroll_);
  rootLayout->addWidget(mainStack_, 1);
}

QWidget *OnboardingView::createAboutPage() {
  using dalinira::i18n::I18n;

  auto *container = new QWidget(aboutScroll_);
  container->setObjectName(QStringLiteral("onboarding-about-page"));
  container->setStyleSheet(QStringLiteral("background: transparent;"));
  auto *outer = new QVBoxLayout(container);
  outer->setContentsMargins(24, 12, 24, 24);
  outer->addStretch(1);

  auto *card = new QFrame(container);
  card->setObjectName(QStringLiteral("onboarding-about-card"));
  card->setMaximumWidth(840);
  card->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);
  card->setStyleSheet(QStringLiteral(
      "#onboarding-about-card {"
      "  background: rgba(15, 23, 42, 0.90);"
      "  border: 1px solid rgba(255, 255, 255, 0.18);"
      "  border-radius: 22px;"
      "}"
      "#onboarding-about-item {"
      "  background: rgba(255, 255, 255, 0.05);"
      "  border: 1px solid rgba(255, 255, 255, 0.12);"
      "  border-radius: 13px;"
      "}"
      "#onboarding-about-item-title {"
      "  color: #ffffff; font-size: 13px; font-weight: 700; background: transparent; border: none;"
      "}"
      "#onboarding-about-item-desc {"
      "  color: #cbd5e1; font-size: 11.5px; font-weight: 400; background: transparent; border: none;"
      "}"));

  auto *cardLayout = new QVBoxLayout(card);
  cardLayout->setContentsMargins(32, 24, 32, 24);
  cardLayout->setSpacing(12);

  // Logo
  auto *logoBox = new QFrame(card);
  logoBox->setFixedSize(64, 64);
  logoBox->setStyleSheet(QStringLiteral(
      "background: qradialgradient(cx:0.5, cy:0.5, radius:0.5, fx:0.5, fy:0.5, stop:0 rgba(59, 130, 246, 0.3), stop:1 rgba(14, 165, 233, 0.1));"
      "border: 1px solid rgba(147, 197, 253, 0.4);"
      "border-radius: 18px;"));
  auto *logoLayout = new QVBoxLayout(logoBox);
  logoLayout->setContentsMargins(0, 0, 0, 0);
  logoLayout->setAlignment(Qt::AlignCenter);
  auto *logoLabel = new QLabel(logoBox);
  const QIcon icon = BrowserIcons::appIcon();
  if (!icon.isNull()) logoLabel->setPixmap(icon.pixmap(40, 40));
  logoLabel->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  logoLayout->addWidget(logoLabel);
  cardLayout->addWidget(logoBox, 0, Qt::AlignHCenter);

  // Title + Version pill
  aboutTitleLabel_ = new QLabel(I18n::text(QStringLiteral("app.name")), card);
  aboutTitleLabel_->setObjectName(QStringLiteral("onboarding-about-title"));
  aboutTitleLabel_->setAlignment(Qt::AlignCenter);
  aboutTitleLabel_->setStyleSheet(QStringLiteral(
      "font-size: 24px; font-weight: 800; color: #ffffff; background: transparent; border: none;"));
  cardLayout->addWidget(aboutTitleLabel_);

  aboutVersionLabel_ = new QLabel(
      I18n::text(QStringLiteral("onboarding.about.version")).arg(resolveApplicationVersion()), card);
  aboutVersionLabel_->setObjectName(QStringLiteral("onboarding-about-version"));
  aboutVersionLabel_->setAlignment(Qt::AlignCenter);
  aboutVersionLabel_->setStyleSheet(QStringLiteral(
      "background: rgba(59, 130, 246, 0.18); color: #93c5fd; border: 1px solid rgba(147, 197, 253, 0.35);"
      "border-radius: 9px; padding: 3px 12px; font-size: 11.5px; font-weight: 700;"));
  cardLayout->addWidget(aboutVersionLabel_, 0, Qt::AlignHCenter);

  aboutSubtitleLabel_ = new QLabel(I18n::text(QStringLiteral("onboarding.about.subtitle")), card);
  aboutSubtitleLabel_->setObjectName(QStringLiteral("onboarding-about-subtitle"));
  aboutSubtitleLabel_->setAlignment(Qt::AlignCenter);
  aboutSubtitleLabel_->setWordWrap(true);
  aboutSubtitleLabel_->setStyleSheet(QStringLiteral(
      "font-size: 13px; font-weight: 500; color: #e2e8f0; background: transparent; border: none;"));
  cardLayout->addWidget(aboutSubtitleLabel_);

  // 2-column informational summary grid (8 items covering all product pillars)
  auto *grid = new QGridLayout();
  grid->setContentsMargins(0, 4, 0, 4);
  grid->setHorizontalSpacing(12);
  grid->setVerticalSpacing(10);
  grid->setColumnStretch(0, 1);
  grid->setColumnStretch(1, 1);

  const struct Spec {
    const char *titleKey;
    const char *descKey;
  } specs[] = {
      {"onboarding.about.gecko_title", "onboarding.about.gecko_desc"},
      {"onboarding.about.security_title", "onboarding.about.security_desc"},
      {"onboarding.about.wayland_title", "onboarding.about.wayland_desc"},
      {"onboarding.about.passwords_title", "onboarding.about.passwords_desc"},
      {"onboarding.about.ublock_title", "onboarding.about.ublock_desc"},
      {"onboarding.about.tor_title", "onboarding.about.tor_desc"},
      {"onboarding.about.media_title", "onboarding.about.media_desc"},
      {"onboarding.about.license_title", "onboarding.about.license_desc"},
  };

  aboutItems_.clear();
  for (int i = 0; i < static_cast<int>(std::size(specs)); ++i) {
    auto *item = new QFrame(card);
    item->setObjectName(QStringLiteral("onboarding-about-item"));
    item->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *itemLayout = new QVBoxLayout(item);
    itemLayout->setContentsMargins(14, 10, 14, 10);
    itemLayout->setSpacing(4);

    const QString tKey = QString::fromLatin1(specs[i].titleKey);
    const QString dKey = QString::fromLatin1(specs[i].descKey);

    auto *tLbl = new QLabel(I18n::text(tKey), item);
    tLbl->setObjectName(QStringLiteral("onboarding-about-item-title"));
    tLbl->setWordWrap(true);

    auto *dLbl = new QLabel(I18n::text(dKey), item);
    dLbl->setObjectName(QStringLiteral("onboarding-about-item-desc"));
    dLbl->setWordWrap(true);

    itemLayout->addWidget(tLbl);
    itemLayout->addWidget(dLbl);
    itemLayout->addStretch(1);

    aboutItems_.append({tLbl, dLbl, tKey, dKey});
    grid->addWidget(item, i / 2, i % 2);
  }
  cardLayout->addLayout(grid);

  cardLayout->addSpacing(6);

  aboutBackBtn_ = new QPushButton(I18n::text(QStringLiteral("onboarding.about.return_to_setup")), card);
  aboutBackBtn_->setObjectName(QStringLiteral("onboarding-about-back-btn"));
  aboutBackBtn_->setCursor(Qt::PointingHandCursor);
  aboutBackBtn_->setMinimumSize(210, 42);
  aboutBackBtn_->setStyleSheet(QStringLiteral(
      "#onboarding-about-back-btn {"
      "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #2563eb, stop:0.5 #3b82f6, stop:1 #06b6d4);"
      "  color: #ffffff;"
      "  font-size: 13.5px;"
      "  font-weight: 700;"
      "  border: none;"
      "  border-radius: 11px;"
      "  padding: 0 26px;"
      "}"
      "#onboarding-about-back-btn:hover {"
      "  background: qlineargradient(x1:0, y1:0, x2:1, y2:0, stop:0 #3b82f6, stop:0.5 #60a5fa, stop:1 #22d3ee);"
      "}"
      "#onboarding-about-back-btn:focus {"
      "  border: 2px solid #93c5fd;"
      "}"));
  connect(aboutBackBtn_, &QPushButton::clicked, this, &OnboardingView::hideAboutPage);
  cardLayout->addWidget(aboutBackBtn_, 0, Qt::AlignHCenter);

  outer->addWidget(card, 0, Qt::AlignHCenter);
  outer->addStretch(1);
  return container;
}

void OnboardingView::retranslateAboutUi() {
  using dalinira::i18n::I18n;
  if (aboutBtn_) aboutBtn_->setText(I18n::text(QStringLiteral("onboarding.about.button")));
  if (aboutTitleLabel_) aboutTitleLabel_->setText(I18n::text(QStringLiteral("app.name")));
  if (aboutVersionLabel_) {
    aboutVersionLabel_->setText(
        I18n::text(QStringLiteral("onboarding.about.version")).arg(resolveApplicationVersion()));
  }
  if (aboutSubtitleLabel_) aboutSubtitleLabel_->setText(I18n::text(QStringLiteral("onboarding.about.subtitle")));
  for (const auto &item : std::as_const(aboutItems_)) {
    if (item.title) item.title->setText(I18n::text(item.titleKey));
    if (item.desc) item.desc->setText(I18n::text(item.descKey));
  }
  if (aboutBackBtn_) aboutBackBtn_->setText(I18n::text(QStringLiteral("onboarding.about.return_to_setup")));
}

void OnboardingView::showAboutPage() {
  if (!mainStack_ || !aboutScroll_) return;
  retranslateAboutUi();
  mainStack_->setCurrentWidget(aboutScroll_);
  if (aboutBtn_) aboutBtn_->hide();
}

void OnboardingView::hideAboutPage() {
  if (!mainStack_ || !wizardScroll_) return;
  mainStack_->setCurrentWidget(wizardScroll_);
  if (aboutBtn_) aboutBtn_->show();
  updateNavigationState();
}

bool OnboardingView::isAboutPageVisible() const {
  return mainStack_ && aboutScroll_ && mainStack_->currentWidget() == aboutScroll_;
}

void OnboardingView::resizeEvent(QResizeEvent *event) {
  QWidget::resizeEvent(event);
  if (auroraBackground_) {
    auroraBackground_->setGeometry(rect());
  }
}

void OnboardingView::addStep(OnboardingStep *step) {
  if (!step) return;

  steps_.append(step);
  stepStack_->addWidget(step);

  connect(step, &OnboardingStep::stepCompleted, this, &OnboardingView::goToNextStep);
  connect(step, &OnboardingStep::stepBackRequested, this, &OnboardingView::goToPreviousStep);
  connect(step, &OnboardingStep::skipRequested, this, &OnboardingView::skip);
  connect(step, &OnboardingStep::validationChanged, this, [this](bool canProceed) {
    if (nextBtn_) nextBtn_->setEnabled(canProceed);
  });

  updateNavigationState();
}

int OnboardingView::stepCount() const {
  return steps_.size();
}

OnboardingStep *OnboardingView::currentStep() const {
  if (currentStepIndex_ >= 0 && currentStepIndex_ < steps_.size()) {
    return steps_[currentStepIndex_];
  }
  return nullptr;
}

OnboardingStep *OnboardingView::stepAt(int index) const {
  if (index >= 0 && index < steps_.size()) {
    return steps_[index];
  }
  return nullptr;
}

void OnboardingView::goToStep(int index, TransitionDirection direction) {
  if (index < 0 || index >= steps_.size()) return;
  if (index == currentStepIndex_ && stepStack_->currentIndex() == index) return;

  const int previousIndex = currentStepIndex_;
  OnboardingStep *oldStep = currentStep();
  if (oldStep) {
    oldStep->onStepLeaving();
  }

  emit stepTransitionStarted(previousIndex, index);

  currentStepIndex_ = index;
  OnboardingStep *newStep = steps_[index];
  newStep->onStepEntering();

  // Persist current step state for safe resume
  OnboardingManager::instance().setCurrentStepIndex(index);
  OnboardingManager::instance().setCurrentStepId(newStep->stepId());

  if (direction == TransitionDirection::Immediate || !OnboardingManager::animationsEnabled()) {
    stepStack_->setCurrentIndex(index);
    stepStack_->updateGeometry();
    updateNavigationState();
    emit stepTransitionFinished(index);
  } else {
    animateTransition(oldStep, newStep, direction);
  }
}

void OnboardingView::goToNextStep() {
  if (currentStepIndex_ + 1 < steps_.size()) {
    goToStep(currentStepIndex_ + 1, TransitionDirection::Forward);
  } else {
    complete();
  }
}

void OnboardingView::goToPreviousStep() {
  if (currentStepIndex_ > 0) {
    goToStep(currentStepIndex_ - 1, TransitionDirection::Backward);
  }
}

void OnboardingView::complete() {
  OnboardingManager::instance().completeOnboarding();
  emit finished();
}

void OnboardingView::skip() {
  OnboardingManager::instance().skipOnboarding();
  emit finished();
}

void OnboardingView::updateNavigationState() {
  // Welcome step (index 0) carries its own centered "Get Started" + "Skip" CTA group.
  if (currentStepIndex_ == 0 || steps_.size() <= 1) {
    navContainer_->hide();
    return;
  }

  navContainer_->show();
  OnboardingStep *step = currentStep();
  if (!step) return;

  backBtn_->setVisible(step->canGoBack());
  backBtn_->setText(step->backButtonText());

  skipBtn_->setVisible(step->canSkip());
  skipBtn_->setText(step->skipButtonText());

  nextBtn_->setVisible(step->canGoNext());
  nextBtn_->setText(step->nextButtonText());

  const QString counterText = QStringLiteral("%1 / %2")
      .arg(currentStepIndex_ + 1)
      .arg(steps_.size());
  stepIndicator_->setText(counterText);
}

void OnboardingView::animateTransition(QWidget *oldWidget, QWidget *newWidget, TransitionDirection direction) {
  Q_UNUSED(oldWidget);
  Q_UNUSED(direction);
  if (!newWidget) {
    stepStack_->setCurrentIndex(currentStepIndex_);
    stepStack_->updateGeometry();
    updateNavigationState();
    emit stepTransitionFinished(currentStepIndex_);
    return;
  }

  isTransitioning_ = true;
  stepStack_->setCurrentWidget(newWidget);
  stepStack_->updateGeometry();
  updateNavigationState();

  auto *opacityEffect = new QGraphicsOpacityEffect(newWidget);
  newWidget->setGraphicsEffect(opacityEffect);

  auto *anim = new QPropertyAnimation(opacityEffect, "opacity", newWidget);
  anim->setDuration(200);
  anim->setStartValue(0.0);
  anim->setEndValue(1.0);
  anim->setEasingCurve(QEasingCurve::OutCubic);

  connect(anim, &QPropertyAnimation::finished, this, [this, newWidget, anim] {
    newWidget->setGraphicsEffect(nullptr);
    anim->deleteLater();
    isTransitioning_ = false;
    emit stepTransitionFinished(currentStepIndex_);
  });

  anim->start();
}

}  // namespace dalinira::onboarding
