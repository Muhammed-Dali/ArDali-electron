#pragma once

#include <QDateTime>
#include <QFrame>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include "core/site_permission.h"

#include "browser_icons.h"

enum class SitePermissionChoice {
  AllowThisVisit,
  AlwaysAllow,
  Block,
  Dismissed
};

class SitePermissionPromptBubble : public QFrame {
  Q_OBJECT

 public:
  explicit SitePermissionPromptBubble(QWidget *parent = nullptr);
  ~SitePermissionPromptBubble() override = default;

  void setupPrompt(const QUrl &origin, SitePermission::PermissionType type);
  void setupPromptLegacy(const QUrl &origin, const QString &featureText, BrowserIcon icon);
  void refreshAppearance();

  QUrl origin() const { return origin_; }
  QString canonicalOrigin() const { return canonicalOrigin_; }
  QString promptText() const { return promptTextLabel_ ? promptTextLabel_->text() : QString(); }

 signals:
  void choiceMade(SitePermissionChoice choice);

 protected:
  void keyPressEvent(QKeyEvent *event) override;
  void paintEvent(QPaintEvent *event) override;

 private:
  void initializeUi();
  static QString formatPermissionPromptText(const QString &displayHost, const QString &featureDescription);

  QUrl origin_;
  QString canonicalOrigin_;

  QLabel *iconLabel_ = nullptr;
  QLabel *originLabel_ = nullptr;
  QToolButton *closeBtn_ = nullptr;
  QLabel *promptTextLabel_ = nullptr;

  QPushButton *allowThisVisitBtn_ = nullptr;
  QPushButton *alwaysAllowBtn_ = nullptr;
  QPushButton *blockBtn_ = nullptr;
};
