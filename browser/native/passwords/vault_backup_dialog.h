#pragma once

#include <QDialog>
#include <functional>

class QFrame;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;

// One dialog for every vault-backup step, styled like VaultUnlockDialog:
//  - Reauthenticate: master password of one vault before a backup.
//  - Export: backup location + backup password, confirmation, live rules and
//    strength meter (replaces the two tiny QInputDialogs and the save dialog
//    round trip).
//  - Import: backup file + backup password.
// The caller supplies an action that runs on submit and returns an error text
// (empty on success); on error the dialog stays open and shows it inline.
// Password fields are cleared when the dialog closes.
class VaultBackupDialog final : public QDialog {
  Q_OBJECT
 public:
  enum class Mode { Reauthenticate, Export, Import };
  using Action = std::function<QString(const QString &filePath, const QString &password)>;

  VaultBackupDialog(Mode mode, QWidget *parent = nullptr);
  ~VaultBackupDialog() override;

  void setVaultName(const QString &name);
  void setFilePath(const QString &path);
  void setAction(Action action) { action_ = std::move(action); }

  QString filePath() const { return filePath_; }
  Mode mode() const { return mode_; }

  // Exposed for tests.
  QLineEdit *passwordInput() const { return password_; }
  QLineEdit *confirmInput() const { return confirm_; }
  QPushButton *submitButton() const { return submit_; }
  QLabel *errorLabel() const { return error_; }
  static int strengthScore(const QString &password);
  static QString exportSuffix() { return QStringLiteral(".dlvault"); }

  void reject() override;
  void done(int result) override;

 private:
  void buildUi();
  void refreshState();
  void chooseFile();
  void submit();
  void showError(const QString &text);
  void clearSecrets();

  Mode mode_;
  Action action_;
  QString filePath_;
  QString vaultName_;
  QFrame *card_ = nullptr;
  QLabel *desc_ = nullptr;
  QLabel *fileName_ = nullptr;
  QLabel *fileFolder_ = nullptr;
  QLineEdit *password_ = nullptr;
  QLineEdit *confirm_ = nullptr;
  QProgressBar *strength_ = nullptr;
  QLabel *strengthText_ = nullptr;
  QList<QLabel *> rules_;
  QLabel *error_ = nullptr;
  QPushButton *submit_ = nullptr;
};
