#pragma once

#include <QWidget>
#include <QList>

class QStackedWidget;
class QScrollArea;
class QPushButton;
class QLabel;
class QPropertyAnimation;

namespace dalinira::onboarding {

class OnboardingStep;
class OnboardingManager;
class IBrowserDataReceiver;
class ISearchPrivacyPreferences;
class AuroraWaveBackground;

}  // namespace dalinira::onboarding

namespace dalinira::core {
class IDefaultBrowserIntegration;
}

namespace dalinira::onboarding {

enum class TransitionDirection {
  Forward,
  Backward,
  Immediate
};

class OnboardingView final : public QWidget {
  Q_OBJECT

 public:
  explicit OnboardingView(IBrowserDataReceiver *dataReceiver = nullptr,
                          ISearchPrivacyPreferences *searchPrivacyPreferences = nullptr,
                          QWidget *parent = nullptr,
                          dalinira::core::IDefaultBrowserIntegration *defaultBrowserIntegration = nullptr);
  ~OnboardingView() override = default;

  void addStep(OnboardingStep *step);
  int stepCount() const;
  int currentStepIndex() const { return currentStepIndex_; }
  OnboardingStep *currentStep() const;
  OnboardingStep *stepAt(int index) const;

  void goToStep(int index, TransitionDirection direction = TransitionDirection::Forward);
  void goToNextStep();
  void goToPreviousStep();

  void showAboutPage();
  void hideAboutPage();
  bool isAboutPageVisible() const;

  void complete();
  void skip();

 signals:
  void finished();
  void stepTransitionStarted(int fromIndex, int toIndex);
  void stepTransitionFinished(int stepIndex);

 protected:
  void resizeEvent(QResizeEvent *event) override;

 private:
  struct AboutItemWidgets {
    QLabel *title = nullptr;
    QLabel *desc = nullptr;
    QString titleKey;
    QString descKey;
  };

  void setupUi();
  QWidget *createAboutPage();
  void retranslateAboutUi();
  void updateNavigationState();
  void animateTransition(QWidget *oldWidget, QWidget *newWidget, TransitionDirection direction);

  AuroraWaveBackground *auroraBackground_ = nullptr;
  QPushButton *aboutBtn_ = nullptr;
  QStackedWidget *mainStack_ = nullptr;
  QScrollArea *wizardScroll_ = nullptr;
  QScrollArea *aboutScroll_ = nullptr;
  QStackedWidget *stepStack_ = nullptr;

  QWidget *navContainer_ = nullptr;
  QPushButton *backBtn_ = nullptr;
  QPushButton *skipBtn_ = nullptr;
  QPushButton *nextBtn_ = nullptr;
  QLabel *stepIndicator_ = nullptr;

  // In-wizard About page widgets (excluded from the 5-step flow)
  QLabel *aboutTitleLabel_ = nullptr;
  QLabel *aboutVersionLabel_ = nullptr;
  QLabel *aboutSubtitleLabel_ = nullptr;
  QList<AboutItemWidgets> aboutItems_;
  QPushButton *aboutBackBtn_ = nullptr;

  QList<OnboardingStep *> steps_;
  int currentStepIndex_ = 0;
  bool isTransitioning_ = false;
};

}  // namespace dalinira::onboarding
