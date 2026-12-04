#pragma once

#include "credential_vault.h"

#include <QFrame>
#include <QIcon>
#include <QPointer>
#include <QTimer>
#include <QUrl>

class CredentialVaultManager;
class QLabel;
class QVBoxLayout;

class LangPasswordPopup final : public QFrame {
  Q_OBJECT
 public:
  enum class Mode { QuickAutofill, SavePrompt };

  explicit LangPasswordPopup(CredentialVaultManager *vault, QWidget *parentWindow = nullptr);
  ~LangPasswordPopup() override;

  // Show Bitwarden/KeePassXC-style quick autofill & vault status popup for `pageUrl`.
  void showQuickAutofill(QWidget *anchor, const QUrl &pageUrl, const QIcon &siteIcon,
                         bool hasLoginForm, bool hasSavedForOrigin);

  // Show Save / Update credential prompt (also works when vault exists & is locked!).
  void showSavePrompt(QWidget *anchor, const QString &origin, const QString &username,
                      const QString &password, const QIcon &siteIcon);

  void dismiss();
  void updateSiteIcon(const QString &origin, const QIcon &icon);
  Mode mode() const { return mode_; }
  bool hasPendingSecret() const { return hasPendingSecret_; }

 signals:
  void fillRecordRequested(const QString &recordId);
  void unlockAndFillRequested();
  void openManagerRequested();
  void createVaultRequested();
  void credentialSaved(const QString &origin, const QIcon &siteIcon);

 protected:
  bool eventFilter(QObject *watched, QEvent *event) override;
  void hideEvent(QHideEvent *event) override;

 private:
  void clearPendingSecret();
  void rebuildUi();
  void positionAndShow(QWidget *anchor);
  void installDismissFilter();
  void removeDismissFilter();
  void handleSaveAction();
  void handleAddCategoryForSave();

  QPointer<CredentialVaultManager> vault_;
  QPointer<QWidget> parentWindow_;
  QPointer<QWidget> anchor_;
  QVBoxLayout *rootLayout_ = nullptr;
  QWidget *content_ = nullptr;
  QPointer<QLabel> siteIconLabel_;
  QTimer secretExpiryTimer_;
  bool dismissFilterInstalled_ = false;
  bool suppressDismissDuringModal_ = false;

  Mode mode_ = Mode::QuickAutofill;
  QUrl currentUrl_;
  QString currentOrigin_;
  QIcon siteIcon_;
  bool hasLoginForm_ = false;
  bool hasSavedForOrigin_ = false;

  // In-memory only pending credential for SavePrompt (never written to disk plaintext).
  bool hasPendingSecret_ = false;
  CredentialSecret pendingSecret_;
  QString selectedCategory_;
};

// High-contrast, theme-adaptive floating inline key button rendered over the
// right edge of a focused login input field (zero webpage DOM injection).
class LangPasswordInlineKey final : public QWidget {
  Q_OBJECT
 public:
  explicit LangPasswordInlineKey(QWidget *parentWindow = nullptr);
  ~LangPasswordInlineKey() override;

  void showAtInput(const QPoint &globalRightCenter, int fieldHeight,
                   const QString &origin, bool vaultLocked);
  void dismiss();
  QString currentOrigin() const { return origin_; }

 signals:
  void triggered();

 protected:
  void paintEvent(QPaintEvent *event) override;
  void enterEvent(QEnterEvent *event) override;
  void leaveEvent(QEvent *event) override;
  void mousePressEvent(QMouseEvent *event) override;
  void hideEvent(QHideEvent *event) override;
  bool eventFilter(QObject *watched, QEvent *event) override;

 private:
  void installFilter();
  void removeFilter();

  QPointer<QWidget> parentWindow_;
  QString origin_;
  bool vaultLocked_ = true;
  bool hovered_ = false;
  bool filterInstalled_ = false;
};
