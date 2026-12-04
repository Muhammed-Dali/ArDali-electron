#pragma once

#include <QWidget>

#include <functional>

class CredentialVaultManager;
class QLineEdit;
class QListWidget;
class QLabel;
class QIcon;
class QUrl;

class PasswordManagerPage final : public QWidget {
  Q_OBJECT
 public:
  using FaviconResultCallback = std::function<void(const QIcon &, const QUrl &)>;
  using FaviconLookup = std::function<void(const QUrl &, FaviconResultCallback)>;

  // `privateBrowsing`: opened from a private window, which shows a notice
  // instead of the vault.
  explicit PasswordManagerPage(CredentialVaultManager *vault,
                               bool privateBrowsing = false,
                               QWidget *parent = nullptr);
  void refresh();
  void exportBackup();
  void importBackup();
  bool canImportBackup() const;
  // Where site icons come from (DaliNira's favicon cache in the browser).
  void setFaviconLookup(FaviconLookup lookup);
  void setFaviconLookupForTesting(FaviconLookup lookup) { setFaviconLookup(std::move(lookup)); }

 signals:
  void backupAvailabilityChanged();

 private:
  void showSetup();
  void showConsent();
  void showPrivateBrowsingNotice();
  void showUnlock();
  void showRecords();
  void createVault();
  void addCredential(const QString &id = {});
  void copyPassword(const QString &id);
  void createCategory();
  void moveCredentialCategory(const QString &id, const QString &targetCategory);
  bool ensureSensitiveAuthorization(const QString &vaultId);
  // Forgot master password: reset it with the vault's recovery key, or (no
  // key) delete the vault after a destructive confirmation.
  void forgotMasterPassword(const QString &vaultId);
  void createRecoveryKeyForActiveVault();
  void showRecoveryKey(const QString &vaultName, QString recoveryKey);
  void requestCachedFavicon(QLabel *label, const QString &origin);
  CredentialVaultManager *vault_ = nullptr;
  bool privateBrowsing_ = false;
  bool creatingVault_ = false;
  FaviconLookup faviconLookup_;
  QLineEdit *master_ = nullptr;
  QLineEdit *confirm_ = nullptr;
  QLineEdit *search_ = nullptr;
  QListWidget *records_ = nullptr;
  QLabel *status_ = nullptr;
  QString statusMessage_;
  QString selectedCategory_;
  bool usernamesVisible_ = true;
};
