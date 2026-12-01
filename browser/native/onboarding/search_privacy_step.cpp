#include "search_privacy_step.h"

#include "core/search_engine_definition.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include "onboarding_manager.h"

#include <QButtonGroup>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMouseEvent>
#include <QPropertyAnimation>
#include <QRadioButton>
#include <QStyle>
#include <QVBoxLayout>

using dalinira::i18n::I18n;

namespace dalinira::onboarding {

SearchPrivacyCard::SearchPrivacyCard(QWidget *parent) : QFrame(parent) {
  setCursor(Qt::PointingHandCursor);
  setFrameShape(QFrame::StyledPanel);
  setObjectName(QStringLiteral("searchPrivacyCard"));
}

void SearchPrivacyCard::mousePressEvent(QMouseEvent *event) {
  if (event->button() == Qt::LeftButton && clicked) {
    clicked();
    event->accept();
    return;
  }
  QFrame::mousePressEvent(event);
}

SearchPrivacyStep::SearchPrivacyStep(ISearchPrivacyPreferences *preferences,
                                     QWidget *parent)
    : OnboardingStep(parent), preferences_(preferences) {
  auto *outer = new QVBoxLayout(this);
  outer->setContentsMargins(24, 8, 24, 4);
  outer->setAlignment(Qt::AlignCenter);

  auto *panel = new QFrame(this);
  panel->setObjectName(QStringLiteral("search-privacy-container"));
  panel->setMaximumWidth(860);
  panel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);

  auto *root = new QVBoxLayout(panel);
  root->setContentsMargins(32, 24, 32, 24);
  root->setSpacing(14);

  titleLabel_ = new QLabel(stepTitle(), panel);
  titleLabel_->setObjectName(QStringLiteral("searchPrivacyStepTitle"));
  titleLabel_->setAlignment(Qt::AlignCenter);
  root->addWidget(titleLabel_);

  subtitleLabel_ = new QLabel(stepSubtitle(), panel);
  subtitleLabel_->setObjectName(QStringLiteral("searchPrivacyStepSubtitle"));
  subtitleLabel_->setAlignment(Qt::AlignCenter);
  subtitleLabel_->setWordWrap(true);
  root->addWidget(subtitleLabel_);

  root->addSpacing(4);

  searchHeadingLabel_ = new QLabel(I18n::text(QStringLiteral("onboarding.search_privacy.search_heading")), panel);
  searchHeadingLabel_->setObjectName(QStringLiteral("searchPrivacyHeading"));
  root->addWidget(searchHeadingLabel_);

  auto *searchGridWidget = new QWidget(panel);
  auto *searchGrid = new QGridLayout(searchGridWidget);
  searchGrid->setContentsMargins(0, 0, 0, 0);
  searchGrid->setHorizontalSpacing(14);
  searchGrid->setVerticalSpacing(12);
  searchGrid->setColumnStretch(0, 1);
  searchGrid->setColumnStretch(1, 1);
  int index = 0;
  for (const auto &definition : dalinira::core::searchEngineDefinitions()) {
    const QString engine = QString::fromLatin1(definition.id);
    searchGrid->addWidget(createSearchCard(engine, searchGridWidget), index / 2, index % 2);
    ++index;
  }
  root->addWidget(searchGridWidget);

  root->addSpacing(4);

  blockerHeadingLabel_ = new QLabel(I18n::text(QStringLiteral("onboarding.search_privacy.blocker_heading")), panel);
  blockerHeadingLabel_->setObjectName(QStringLiteral("searchPrivacyHeading"));
  root->addWidget(blockerHeadingLabel_);

  auto *blockerRow = new QWidget(panel);
  auto *blockerLayout = new QHBoxLayout(blockerRow);
  blockerLayout->setContentsMargins(0, 0, 0, 0);
  blockerLayout->setSpacing(14);
  blockerOnCard_ = createBlockerCard(true, blockerRow);
  blockerOffCard_ = createBlockerCard(false, blockerRow);
  blockerLayout->addWidget(blockerOnCard_, 1);
  blockerLayout->addWidget(blockerOffCard_, 1);
  root->addWidget(blockerRow);

  outer->addWidget(panel, 0, Qt::AlignCenter);

  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged,
          this, &SearchPrivacyStep::retranslateUi);

  setStyleSheet(QStringLiteral(
      "#search-privacy-container { background:rgba(15, 23, 42, 0.86); border:1px solid rgba(255, 255, 255, 0.18); border-radius:22px; }"
      "#searchPrivacyStepTitle { color:#ffffff; font-size:24px; font-weight:800; background:transparent; border:none; }"
      "#searchPrivacyStepSubtitle { color:#e2e8f0; font-size:13.5px; font-weight:500; background:transparent; border:none; }"
      "#searchPrivacyHeading { color:#ffffff; font-size:15px; font-weight:700; background:transparent; border:none; }"
      "#searchPrivacyCard { background:rgba(255, 255, 255, 0.05); border:1px solid rgba(255, 255, 255, 0.14); border-radius:13px; }"
      "#searchPrivacyCard:hover { background:rgba(255, 255, 255, 0.09); border-color:rgba(147, 197, 253, 0.4); }"
      "#searchPrivacyCard[selected=\"true\"] { background:rgba(59, 130, 246, 0.18); border:2px solid #60a5fa; }"
      "#searchPrivacyTitle { color:#ffffff; font-size:14px; font-weight:700; background:transparent; border:none; }"
      "#searchPrivacyDescription { color:#cbd5e1; font-size:12px; background:transparent; border:none; }"
      "#searchPrivacyBadge { background:rgba(59, 130, 246, 0.22); color:#93c5fd; border-radius:8px; padding:2px 7px; font-size:10px; font-weight:650; border:1px solid rgba(147, 197, 253, 0.35); }"));
  onStepEntering();
}

QString SearchPrivacyStep::stepTitle() const {
  return I18n::text(QStringLiteral("onboarding.search_privacy.title"));
}

QString SearchPrivacyStep::stepSubtitle() const {
  return I18n::text(QStringLiteral("onboarding.search_privacy.subtitle"));
}

QString SearchPrivacyStep::nextButtonText() const {
  return I18n::text(QStringLiteral("onboarding.next"));
}

void SearchPrivacyStep::retranslateUi() {
  if (titleLabel_) titleLabel_->setText(stepTitle());
  if (subtitleLabel_) subtitleLabel_->setText(stepSubtitle());
  if (searchHeadingLabel_) {
    searchHeadingLabel_->setText(I18n::text(QStringLiteral("onboarding.search_privacy.search_heading")));
  }
  if (blockerHeadingLabel_) {
    blockerHeadingLabel_->setText(I18n::text(QStringLiteral("onboarding.search_privacy.blocker_heading")));
  }
  for (auto it = searchDescLabels_.begin(); it != searchDescLabels_.end(); ++it) {
    if (it.value()) {
      it.value()->setText(I18n::text(QStringLiteral("onboarding.search_privacy.provider_") + it.key().toLower()));
    }
  }
  if (blockerOnTitle_) blockerOnTitle_->setText(I18n::text(QStringLiteral("onboarding.search_privacy.blocker_on")));
  if (blockerOnBadge_) blockerOnBadge_->setText(I18n::text(QStringLiteral("common.recommended")));
  if (blockerOnDesc_) blockerOnDesc_->setText(I18n::text(QStringLiteral("onboarding.search_privacy.blocker_on_desc")));
  if (blockerOffTitle_) blockerOffTitle_->setText(I18n::text(QStringLiteral("onboarding.search_privacy.blocker_off")));
  if (blockerOffDesc_) blockerOffDesc_->setText(I18n::text(QStringLiteral("onboarding.search_privacy.blocker_off_desc")));
}

SearchPrivacyCard *SearchPrivacyStep::createSearchCard(const QString &engine, QWidget *parent) {
  auto *card = new SearchPrivacyCard(parent);
  card->setProperty("engine", engine);
  auto *layout = new QHBoxLayout(card);
  layout->setContentsMargins(16, 13, 16, 13);
  layout->setSpacing(12);
  auto *radio = new QRadioButton(card);
  radio->setFocusPolicy(Qt::NoFocus);
  layout->addWidget(radio);
  auto *icon = new QLabel(card);
  icon->setFixedSize(30, 30);
  icon->setPixmap(QIcon(dalinira::core::searchEngineResourcePath(engine)).pixmap(28, 28));
  layout->addWidget(icon);
  auto *text = new QWidget(card);
  text->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  auto *textLayout = new QVBoxLayout(text);
  textLayout->setContentsMargins(0, 0, 0, 0);
  textLayout->setSpacing(3);
  auto *title = new QLabel(engine, text);
  title->setObjectName(QStringLiteral("searchPrivacyTitle"));
  auto *description = new QLabel(
      I18n::text(QStringLiteral("onboarding.search_privacy.provider_") + engine.toLower()), text);
  description->setObjectName(QStringLiteral("searchPrivacyDescription"));
  description->setWordWrap(true);
  textLayout->addWidget(title);
  textLayout->addWidget(description);
  layout->addWidget(text, 1);
  card->clicked = [this, engine] { selectSearchEngine(engine); };
  connect(radio, &QRadioButton::toggled, this, [this, engine](bool checked) {
    if (checked && selectedSearchEngine_ != engine) selectSearchEngine(engine);
  });
  searchCards_.insert(engine, card);
  searchRadios_.insert(engine, radio);
  searchDescLabels_.insert(engine, description);
  return card;
}

SearchPrivacyCard *SearchPrivacyStep::createBlockerCard(bool enabled, QWidget *parent) {
  auto *card = new SearchPrivacyCard(parent);
  auto *layout = new QHBoxLayout(card);
  layout->setContentsMargins(16, 13, 16, 13);
  layout->setSpacing(12);
  auto *radio = new QRadioButton(card);
  radio->setFocusPolicy(Qt::NoFocus);
  layout->addWidget(radio);
  auto *text = new QWidget(card);
  text->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  auto *textLayout = new QVBoxLayout(text);
  textLayout->setContentsMargins(0, 0, 0, 0);
  textLayout->setSpacing(3);
  auto *titleRow = new QWidget(text);
  titleRow->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
  auto *titleLayout = new QHBoxLayout(titleRow);
  titleLayout->setContentsMargins(0, 0, 0, 0);
  titleLayout->setSpacing(8);
  auto *title = new QLabel(I18n::text(enabled
      ? QStringLiteral("onboarding.search_privacy.blocker_on")
      : QStringLiteral("onboarding.search_privacy.blocker_off")), titleRow);
  title->setObjectName(QStringLiteral("searchPrivacyTitle"));
  titleLayout->addWidget(title);
  if (enabled) {
    blockerOnBadge_ = new QLabel(I18n::text(QStringLiteral("common.recommended")), titleRow);
    blockerOnBadge_->setObjectName(QStringLiteral("searchPrivacyBadge"));
    titleLayout->addWidget(blockerOnBadge_);
  }
  titleLayout->addStretch(1);
  auto *description = new QLabel(I18n::text(enabled
      ? QStringLiteral("onboarding.search_privacy.blocker_on_desc")
      : QStringLiteral("onboarding.search_privacy.blocker_off_desc")), text);
  description->setObjectName(QStringLiteral("searchPrivacyDescription"));
  description->setWordWrap(true);
  textLayout->addWidget(titleRow);
  textLayout->addWidget(description);
  layout->addWidget(text, 1);
  card->clicked = [this, enabled] { setBlockerEnabled(enabled); };
  connect(radio, &QRadioButton::toggled, this, [this, enabled](bool checked) {
    if (checked && blockerEnabled_ != enabled) setBlockerEnabled(enabled);
  });
  if (enabled) {
    blockerOnRadio_ = radio;
    blockerOnTitle_ = title;
    blockerOnDesc_ = description;
  } else {
    blockerOffRadio_ = radio;
    blockerOffTitle_ = title;
    blockerOffDesc_ = description;
  }
  return card;
}

void SearchPrivacyStep::onStepEntering() {
  if (preferences_) {
    selectedSearchEngine_ = preferences_->searchEngine();
    blockerEnabled_ = preferences_->blockerEnabled();
  }
  if (!searchCards_.contains(selectedSearchEngine_)) selectedSearchEngine_ = QStringLiteral("DuckDuckGo");
  updateSelection(false);
}

void SearchPrivacyStep::onStepLeaving() {
  if (!preferences_) return;
  preferences_->setSearchEngine(selectedSearchEngine_);
  preferences_->setBlockerEnabled(blockerEnabled_);
}

void SearchPrivacyStep::selectSearchEngine(const QString &engine, bool animated) {
  if (!searchCards_.contains(engine)) return;
  selectedSearchEngine_ = engine;
  if (preferences_) preferences_->setSearchEngine(engine);
  updateSelection(animated);
  pulse(searchCards_.value(engine), animated);
}

void SearchPrivacyStep::setBlockerEnabled(bool enabled, bool animated) {
  blockerEnabled_ = enabled;
  if (preferences_) preferences_->setBlockerEnabled(enabled);
  updateSelection(animated);
  pulse(enabled ? blockerOnCard_ : blockerOffCard_, animated);
}

void SearchPrivacyStep::updateSelection(bool) {
  for (auto it = searchCards_.begin(); it != searchCards_.end(); ++it) {
    const bool selected = it.key() == selectedSearchEngine_;
    it.value()->setProperty("selected", selected);
    searchRadios_.value(it.key())->setChecked(selected);
    it.value()->style()->unpolish(it.value());
    it.value()->style()->polish(it.value());
  }
  blockerOnCard_->setProperty("selected", blockerEnabled_);
  blockerOffCard_->setProperty("selected", !blockerEnabled_);
  blockerOnRadio_->setChecked(blockerEnabled_);
  blockerOffRadio_->setChecked(!blockerEnabled_);
  for (auto *card : {blockerOnCard_, blockerOffCard_}) {
    card->style()->unpolish(card);
    card->style()->polish(card);
  }
}

void SearchPrivacyStep::pulse(QWidget *widget, bool animated) {
  if (!widget || !animated || !OnboardingManager::animationsEnabled()) return;
  auto *effect = new QGraphicsOpacityEffect(widget);
  widget->setGraphicsEffect(effect);
  auto *animation = new QPropertyAnimation(effect, "opacity", widget);
  animation->setDuration(150);
  animation->setStartValue(0.72);
  animation->setEndValue(1.0);
  connect(animation, &QPropertyAnimation::finished, widget, [widget, animation] {
    widget->setGraphicsEffect(nullptr);
    animation->deleteLater();
  });
  animation->start();
}

}  // namespace dalinira::onboarding
