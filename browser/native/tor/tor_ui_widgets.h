#pragma once

#include "core/glow_toggle_switch.h"
#include "tor/tor_browser_service.h"

#include <QFrame>
#include <QLabel>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QToolButton>

namespace dalinira::tor {

// DaliNira-styled Tor control popup anchored to TorToolbarButton.
// - Tor is OFF by default.
// - Shows real TorSessionState, real bootstrap progress (0-100%), Enable/Disable
//   toggle, New Identity button (with honest 10s rate-limit notice), New Tor Tab
//   button, Fail-Closed / error banner (no direct internet fallback), and an
//   explicit honest anonymity notice (never claiming Tor Browser equivalence).
class TorControlPopup final : public QFrame {
  Q_OBJECT

 public:
  explicit TorControlPopup(TorBrowserService *service, QWidget *parent = nullptr);
  ~TorControlPopup() override = default;

  void refreshState();
  void retranslateUi();

  // Exposed accessors for deterministic UI verification tests.
  GlowToggleSwitch *enableToggle() const { return enableToggle_; }
  QLabel *stateBadgeLabel() const { return stateBadgeLabel_; }
  QProgressBar *bootstrapBar() const { return bootstrapBar_; }
  QLabel *bootstrapSummaryLabel() const { return bootstrapSummaryLabel_; }
  QPushButton *newIdentityButton() const { return newIdentityButton_; }
  QPushButton *newTorTabButton() const { return newTorTabButton_; }
  QFrame *alertCard() const { return alertCard_; }
  QLabel *alertLabel() const { return alertLabel_; }
  QLabel *anonymityNoticeLabel() const { return anonymityNoticeLabel_; }

 signals:
  void newTorTabRequested();
  void newIdentityRequested();

 private slots:
  void onToggleClicked(bool checked);
  void onNewIdentityClicked();

 private:
  void setupUi();
  void applyTheme();

  QPointer<TorBrowserService> service_;
  QLabel *titleLabel_ = nullptr;
  QLabel *toggleLabel_ = nullptr;
  QLabel *stateBadgeLabel_ = nullptr;
  GlowToggleSwitch *enableToggle_ = nullptr;
  QProgressBar *bootstrapBar_ = nullptr;
  QLabel *bootstrapSummaryLabel_ = nullptr;
  QPushButton *newIdentityButton_ = nullptr;
  QPushButton *newTorTabButton_ = nullptr;
  QFrame *alertCard_ = nullptr;
  QLabel *alertLabel_ = nullptr;
  QLabel *identityInfoLabel_ = nullptr;
  QLabel *anonymityNoticeLabel_ = nullptr;
  bool updatingToggle_ = false;
  bool autoOpenTorTabOnConnect_ = false;
};

// Toolbar pill button matching DaliNira's navigation bar controls.
class TorToolbarButton final : public QToolButton {
  Q_OBJECT

 public:
  explicit TorToolbarButton(TorBrowserService *service, QWidget *parent = nullptr);
  ~TorToolbarButton() override = default;

  TorControlPopup *popup() const { return popup_; }
  void refreshAppearance();
  void retranslateUi();
  // Closes the popup and removes the dismissal filter (outside click, Escape, window
  // move/resize/deactivate). The popup is a non-grabbing Qt::ToolTip window.
  void hidePopup();

 signals:
  void newTorTabRequested();
  void newIdentityRequested();

 protected:
  bool eventFilter(QObject *watched, QEvent *event) override;
  void hideEvent(QHideEvent *event) override;

 private slots:
  void togglePopup();

 private:
  QPointer<TorBrowserService> service_;
  QPointer<TorControlPopup> popup_;
  bool dismissFilterInstalled_ = false;
};

// Distinct visual banner shown inside BrowserWindow whenever the active tab is
// a Tor tab, clearly separating Tor tabs from normal DaliNira tabs.
class TorTabBanner final : public QFrame {
  Q_OBJECT

 public:
  explicit TorTabBanner(TorBrowserService *service, QWidget *parent = nullptr);
  ~TorTabBanner() override = default;

  void refreshState();
  void retranslateUi();

  QLabel *badgeLabel() const { return badgeLabel_; }
  QLabel *statusLabel() const { return statusLabel_; }
  QPushButton *newIdentityButton() const { return newIdentityButton_; }

 signals:
  void newIdentityRequested();

 private:
  void applyStyle(TorSessionState state);

  QPointer<TorBrowserService> service_;
  QLabel *badgeLabel_ = nullptr;
  QLabel *statusLabel_ = nullptr;
  QLabel *noticeLabel_ = nullptr;
  QPushButton *newIdentityButton_ = nullptr;
};

}  // namespace dalinira::tor
