#pragma once

#include "onboarding_step.h"

#include <QList>

class QLabel;
class QPushButton;
class QComboBox;
class QFrame;
class QGridLayout;
class QResizeEvent;

namespace dalinira::onboarding {

class WelcomeStep final : public OnboardingStep {
  Q_OBJECT

 public:
  explicit WelcomeStep(QWidget *parent = nullptr);
  ~WelcomeStep() override = default;

  QString stepId() const override { return QStringLiteral("welcome"); }
  QString stepTitle() const override;
  QString stepSubtitle() const override;

  bool canGoBack() const override { return false; }
  bool canGoNext() const override { return true; }
  bool canSkip() const override { return true; }

  QString nextButtonText() const override;
  QString skipButtonText() const override;

  void retranslateUi();

 protected:
  void resizeEvent(QResizeEvent *event) override;

 private:
  struct FeatureCardWidgets {
    QFrame *card = nullptr;
    QLabel *titleLabel = nullptr;
    QLabel *descLabel = nullptr;
  };

  void setupUi();
  void relayoutFeatureCards(bool force = false);
  // Word-wrapped labels do not grow a box-layout row; size the cards from
  // their text at the current width so no translation is clipped.
  void fitFeatureCards();
  QFrame *createEngineCard(const QString &title, const QString &description, FeatureCardWidgets &outWidgets);
  QFrame *createFeatureCard(const QString &title, const QString &description,
                            const QString &svgName, const QColor &accentColor,
                            bool tintIcon, const QString &cardKind,
                            FeatureCardWidgets &outWidgets);

  QFrame *mainCard_ = nullptr;
  QLabel *titleLabel_ = nullptr;
  QLabel *subtitleLabel_ = nullptr;
  QGridLayout *featuresGrid_ = nullptr;
  int currentGridMode_ = 0;  // 4 = 4+3, 3 = 3+3+1, 2 = 2+2+2+1

  QLabel *langLabel_ = nullptr;
  QComboBox *langCombo_ = nullptr;
  bool updatingLangCombo_ = false;

  FeatureCardWidgets cardEngine_;
  FeatureCardWidgets cardPrivacy_;
  FeatureCardWidgets cardTor_;
  FeatureCardWidgets cardUblock_;
  FeatureCardWidgets cardAudio_;
  FeatureCardWidgets cardPulse_;
  FeatureCardWidgets cardDownload_;

  QPushButton *getStartedBtn_ = nullptr;
  QPushButton *skipBtn_ = nullptr;
};

}  // namespace dalinira::onboarding
