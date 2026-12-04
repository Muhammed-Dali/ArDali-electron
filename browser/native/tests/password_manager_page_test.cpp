#include "credential_vault_manager.h"
#include "password_manager_page.h"
#include "vault_backup_dialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontMetrics>
#include <QTimer>
#include <QLabel>
#include <QIcon>
#include <QLineEdit>
#include <QPushButton>
#include <QPixmap>
#include <QSettings>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>
#include <QMouseEvent>
#include <QTemporaryDir>

#include <cassert>
#include <cstdio>

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  QTemporaryDir settingsRoot;
  assert(settingsRoot.isValid());
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsRoot.path());
  app.setOrganizationName(QStringLiteral("DaliNiraTest"));
  app.setApplicationName(QStringLiteral("PasswordManagerPageTest"));
  // Backup dialog: .dlvault suffix, live rules, submit gating, inline errors, secrets cleared.
  {
    assert(VaultBackupDialog::strengthScore({}) == 0);
    assert(VaultBackupDialog::strengthScore(QStringLiteral("Ab1!")) <= 1);
    assert(VaultBackupDialog::strengthScore(QStringLiteral("abcdefghijkl")) == 1);
    assert(VaultBackupDialog::strengthScore(QStringLiteral("Abcdefgh1234!")) == 4);
    assert(VaultBackupDialog::strengthScore(QStringLiteral("Abcdefgh1234!xyz")) == 4);
    VaultBackupDialog exportDialog(VaultBackupDialog::Mode::Export);
    exportDialog.setFilePath(settingsRoot.path() + QStringLiteral("/kasalar"));
    assert(exportDialog.filePath().endsWith(QStringLiteral("/kasalar.dlvault")));
    assert(exportDialog.confirmInput() && !exportDialog.submitButton()->isEnabled());
    exportDialog.passwordInput()->setText(QStringLiteral("BackupPassword#2026"));
    assert(!exportDialog.submitButton()->isEnabled());           // not confirmed yet
    exportDialog.confirmInput()->setText(QStringLiteral("BackupPassword#2027"));
    assert(!exportDialog.submitButton()->isEnabled());           // mismatch
    exportDialog.confirmInput()->setText(QStringLiteral("BackupPassword#2026"));
    assert(exportDialog.submitButton()->isEnabled());
    exportDialog.passwordInput()->setText(QStringLiteral("weakpassword"));
    exportDialog.confirmInput()->setText(QStringLiteral("weakpassword"));
    assert(!exportDialog.submitButton()->isEnabled());           // rules not met
    exportDialog.passwordInput()->setText(QStringLiteral("BackupPassword#2026"));
    exportDialog.confirmInput()->setText(QStringLiteral("BackupPassword#2026"));
    QString seenPath, seenPassword;
    exportDialog.setAction([&](const QString &path, const QString &password) {
      seenPath = path; seenPassword = password; return QStringLiteral("disk full");
    });
    exportDialog.submitButton()->click();
    assert(seenPath == exportDialog.filePath() && seenPassword == QStringLiteral("BackupPassword#2026"));
    assert(!exportDialog.errorLabel()->isHidden() && exportDialog.errorLabel()->text() == QStringLiteral("disk full"));
    assert(exportDialog.passwordInput()->text().isEmpty() && !exportDialog.submitButton()->isEnabled());
    exportDialog.reject();
    assert(exportDialog.confirmInput()->text().isEmpty());

    VaultBackupDialog importDialog(VaultBackupDialog::Mode::Import);
    assert(!importDialog.confirmInput());
    importDialog.passwordInput()->setText(QStringLiteral("anything"));
    assert(!importDialog.submitButton()->isEnabled());           // no file chosen
    importDialog.setFilePath(settingsRoot.path() + QStringLiteral("/old.dalinira-vault-backup"));
    assert(importDialog.filePath().endsWith(QStringLiteral(".dalinira-vault-backup")));  // legacy kept
    assert(importDialog.submitButton()->isEnabled());

    VaultBackupDialog reauth(VaultBackupDialog::Mode::Reauthenticate);
    int calls = 0;
    reauth.setAction([&](const QString &, const QString &) { ++calls; return QString(); });
    reauth.passwordInput()->setText(QStringLiteral("x"));
    reauth.submitButton()->click();
    assert(calls == 1 && reauth.result() == QDialog::Accepted && reauth.passwordInput()->text().isEmpty());
    std::puts("[PASS] Vault backup dialog");
  }
  const QString consentKey = QStringLiteral("browser/passwords/experimentalConsentAccepted");
  QSettings settings;
  const bool hadConsent = settings.contains(consentKey);
  const QVariant previousConsent = settings.value(consentKey);
  settings.setValue(consentKey, false);

  QTemporaryDir root;
  assert(root.isValid());
  CredentialVaultManager vault(root.path());
  PasswordManagerPage page(&vault);
  page.resize(980, 720);
  assert(!page.canImportBackup());

  auto *card = page.findChild<QFrame *>(QStringLiteral("vault-consent-card"));
  auto *viewport = page.findChild<QScrollArea *>(QStringLiteral("vault-consent-viewport"));
  auto *checkboxSection = page.findChild<QWidget *>(QStringLiteral("vault-consent-checkbox-section"));
  auto *row1 = page.findChild<QWidget *>(QStringLiteral("vault-consent-row-notice"));
  auto *row2 = page.findChild<QWidget *>(QStringLiteral("vault-consent-row-activation"));
  auto *notice = page.findChild<QCheckBox *>(QStringLiteral("vault-notice-acknowledgement"));
  auto *activation = page.findChild<QCheckBox *>(QStringLiteral("vault-activation-acknowledgement"));
  auto *enable = page.findChild<QPushButton *>(QStringLiteral("vault-enable-experimental"));
  assert(card && viewport && checkboxSection && row1 && row2);
  assert(notice && activation && enable && !enable->isEnabled());
  assert(!notice->isEnabled() && !activation->isEnabled());

  page.show();
  QApplication::processEvents();

  // Test across multiple window widths including narrow widths
  const QList<QSize> testSizes = {
    QSize(980, 800),
    QSize(980, 720), // 100% normal
    QSize(784, 576), // ~125% effective viewport
    QSize(653, 480), // ~150% effective viewport
    QSize(480, 700), // Narrow window
    QSize(400, 700)  // Very narrow window
  };

  for (const QSize &size : testSizes) {
    page.resize(size);
    QApplication::processEvents();
    if (size.height() == 480) {
      assert(page.size() == size);
      assert(viewport->verticalScrollBar()->maximum() > 0);
    }

    auto *noticeScroll = page.findChild<QScrollArea *>(QStringLiteral("vault-notice-scroll"));
    assert(noticeScroll);

    // Rule 1: Politika scroll alanı ile checkbox bölümü arasında >= 12 px boşluk
    const int scrollBottom = noticeScroll->mapTo(card, QPoint(0, noticeScroll->height())).y();
    const int row1Top = row1->mapTo(card, QPoint(0, 0)).y();
    const int scrollGap = row1Top - scrollBottom;
    if (scrollGap < 12) {
      std::fprintf(stderr, "Consent policy gap %d px, page %dx%d, card %dx%d, Qt %s\n",
                   scrollGap, page.width(), page.height(), card->width(), card->height(), qVersion());
      std::fprintf(stderr, "policy y=%d h=%d, section y=%d h=%d, first row y=%d h=%d, card hint/minimum=%d/%d\n",
                   noticeScroll->y(), noticeScroll->height(), checkboxSection->y(), checkboxSection->height(),
                   row1->y(), row1->height(), card->minimumSizeHint().height(), card->minimumHeight());
    }
    assert(scrollGap >= 12);

    // Rule 6: İki checkbox satırı arasında >= 8 px dikey boşluk
    const int row1Bottom = row1->mapTo(card, QPoint(0, row1->height())).y();
    const int row2Top = row2->mapTo(card, QPoint(0, 0)).y();
    const int rowGap = row2Top - row1Bottom;
    assert(rowGap >= 8);

    // Rule 7: Checkbox bölümü ile buton grubu arasında >= 14 px boşluk
    const int sectionBottom = checkboxSection->mapTo(card, QPoint(0, checkboxSection->height())).y();
    const int enableTop = enable->mapTo(card, QPoint(0, 0)).y();
    const int buttonGap = enableTop - sectionBottom;
    assert(buttonGap >= 14);

    // Rule 4: Checkbox ilk satıra hizalı (top aligned)
    const int noticeCheckYInRow = notice->mapTo(row1, QPoint(0, 0)).y();
    assert(noticeCheckYInRow <= 4); // Aligned to top of row
    const int activationCheckYInRow = activation->mapTo(row2, QPoint(0, 0)).y();
    assert(activationCheckYInRow <= 4);

    // Rule 5: Label wrap testi: row2 uzun metin içerir, dar genişlikte düzgün wrap olmalı
    assert(row2->width() > 0);
    assert(row2->height() >= 18);
  }

  // Restore normal size for logic tests
  page.resize(980, 720);
  QApplication::processEvents();

  auto *noticeScroll = page.findChild<QScrollArea *>(QStringLiteral("vault-notice-scroll"));
  assert(noticeScroll && noticeScroll->verticalScrollBar()->maximum() > 0);
  assert(!notice->isEnabled() && !activation->isEnabled());

  // Scroll to bottom to unlock checkboxes
  noticeScroll->verticalScrollBar()->setValue(noticeScroll->verticalScrollBar()->maximum());
  QApplication::processEvents();
  assert(notice->isEnabled() && activation->isEnabled());
  assert(!enable->isEnabled());

  // Checkbox logic: only notice checked -> still disabled
  notice->setChecked(true);
  QApplication::processEvents();
  assert(!enable->isEnabled());

  // Both checked -> enabled
  activation->setChecked(true);
  QApplication::processEvents();
  assert(enable->isEnabled());

  // One unchecked -> disabled
  notice->setChecked(false);
  QApplication::processEvents();
  assert(!enable->isEnabled());

  // Test companion label click toggling
  // Clicking row1's label should toggle notice check
  const auto row1Labels = row1->findChildren<QLabel *>();
  assert(!row1Labels.isEmpty());
  auto *noticeLabel = row1Labels.first();
  QMouseEvent pressEvent(QEvent::MouseButtonPress, QPointF(5, 5), QPointF(5, 5), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QApplication::sendEvent(noticeLabel, &pressEvent);
  QApplication::processEvents();
  assert(notice->isChecked());
  assert(enable->isEnabled()); // Both now checked!

  settings.setValue(consentKey, true);
  page.refresh();
  assert(page.canImportBackup());
  auto *restore = page.findChild<QPushButton *>(QStringLiteral("vault-setup-import-backup"));
  assert(restore && restore->isEnabled());
  PasswordManagerPage privatePage(&vault, true);
  assert(!privatePage.canImportBackup());
  auto *master = page.findChild<QLineEdit *>(QStringLiteral("vault-master-password"));
  auto *confirm = page.findChild<QLineEdit *>(QStringLiteral("vault-confirm-password"));
  auto *create = page.findChild<QPushButton *>(QStringLiteral("vault-create"));
  assert(master && confirm && create && !create->isEnabled());
  master->setText(QStringLiteral("StrongMaster2026"));
  confirm->setText(QStringLiteral("StrongMaster2026"));
  QApplication::processEvents();
  assert(!create->isEnabled());
  master->setText(QStringLiteral("StrongMaster#2026"));
  confirm->setText(QStringLiteral("StrongMaster#2026"));
  QApplication::processEvents();
  assert(create->isEnabled());
  for (const QString &rule : {QStringLiteral("length"), QStringLiteral("lower"), QStringLiteral("upper"), QStringLiteral("number"), QStringLiteral("symbol")}) {
    const auto *label = page.findChild<QLabel *>(QStringLiteral("vault-rule-%1").arg(rule));
    assert(label && label->styleSheet().contains(QStringLiteral("55e69a")));
  }

  assert(vault.create(QStringLiteral("StrongMaster#2026")));
  QApplication::processEvents();
  page.refresh();
  assert(page.findChild<QLineEdit *>(QStringLiteral("vault-search")));
  assert(page.findChild<QPushButton *>(QStringLiteral("vault-toggle-usernames")));
  assert(page.findChild<QPushButton *>(QStringLiteral("vault-add-credential")));
  assert(page.findChild<QPushButton *>(QStringLiteral("vault-lock")));
  assert(page.findChild<QComboBox *>(QStringLiteral("vault-auto-lock")));
  {
    // Auto-lock presets stop at 3 minutes; the default is 1 minute.
    auto *autoLock = page.findChild<QComboBox *>(QStringLiteral("vault-auto-lock"));
    assert(autoLock->count() == 4);
    const int expected[] = {30 * 1000, 60 * 1000, 2 * 60 * 1000, 3 * 60 * 1000};
    for (int i = 0; i < 4; ++i) assert(autoLock->itemData(i).toInt() == expected[i]);
    assert(autoLock->currentData().toInt() == vault.autoLockTimeoutMs());
  }
  assert(page.findChild<QPushButton *>(QStringLiteral("vault-disable")));
  assert(page.findChild<QPushButton *>(QStringLiteral("vault-change-master")));
  assert(page.findChild<QPushButton *>(QStringLiteral("vault-reset")));
  for (QPushButton *button : page.findChildren<QPushButton *>()) {
    assert(button->cursor().shape() == Qt::PointingHandCursor);
  }
  assert(page.styleSheet().contains(QStringLiteral("QPushButton:pressed")));
  assert(page.styleSheet().contains(QStringLiteral("[ghost=\"true\"]:pressed")));
  assert(page.styleSheet().contains(QStringLiteral("[danger=\"true\"]:pressed")));

  int faviconLookups = 0;
  page.setFaviconLookupForTesting(
      [&faviconLookups](const QUrl &url, PasswordManagerPage::FaviconResultCallback callback) {
        ++faviconLookups;
        QPixmap pixmap(32, 32);
        pixmap.fill(Qt::red);
        callback(QIcon(pixmap), url);
      });
  CredentialSecret iconRecord{QStringLiteral("https://favicon-cache.example"),
                              QStringLiteral("icon-user"),
                              QStringLiteral("IconSecret#2026"),
                              QStringLiteral("this-must-not-be-stored")};
  assert(vault.save(iconRecord));
  QApplication::processEvents();
  page.refresh();
  QApplication::processEvents();
  auto *siteIcon = page.findChild<QLabel *>(QStringLiteral("credential-site-icon"));
  assert(siteIcon && !siteIcon->pixmap().isNull());
  assert(faviconLookups > 0);
  assert(siteIcon->property("faviconSource").toString() == QStringLiteral("browser-cache"));
  CredentialSecret iconRecordRead;
  assert(vault.reveal(vault.list().front().id, &iconRecordRead));
  assert(iconRecordRead.iconPngBase64.isEmpty());

  // Category pill bar, category badge, and moveToCategory UI verification
  assert(page.findChild<QWidget *>(QStringLiteral("vault-category-bar")));
  assert(page.findChild<QPushButton *>(QStringLiteral("vault-add-category")));
  assert(vault.moveToCategory(vault.list().front().id, QStringLiteral("Medya")));
  QApplication::processEvents();
  page.refresh();
  QApplication::processEvents();
  auto *catBadge = page.findChild<QLabel *>(QStringLiteral("credential-category-badge"));
  assert(catBadge && catBadge->text() == QStringLiteral("Medya"));
  for (QPushButton *button : page.findChildren<QPushButton *>()) {
    assert(button->cursor().shape() == Qt::PointingHandCursor);
  }

  PasswordManagerPage fallbackPage(&vault);
  fallbackPage.refresh();
  QApplication::processEvents();
  auto *fallbackIcon = fallbackPage.findChild<QLabel *>(QStringLiteral("credential-site-icon"));
  assert(fallbackIcon && !fallbackIcon->pixmap().isNull());
  assert(fallbackIcon->property("faviconSource").toString() == QStringLiteral("generic"));

  QString recoveryKey;
  assert(vault.createRecoveryKey(vault.activeVaultId(), &recoveryKey));
  vault.lock();
  assert(vault.isLocked() && !page.canImportBackup());

  // "Forgot master password" dialog: its buttons sit below the fields (they
  // were once left out of the layout and piled up over the text) and the
  // recovery key field shows a whole key.
  page.refresh();
  QApplication::processEvents();
  auto *forgot = page.findChild<QPushButton *>(QStringLiteral("vault-forgot-master"));
  assert(forgot && forgot->isVisible());
  bool inspected = false;
  QTimer::singleShot(0, &app, [&inspected, &recoveryKey] {
    auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
    assert(dialog && dialog->objectName() == QStringLiteral("vault-forgot-dialog"));
    QApplication::processEvents();
    auto *keyField = dialog->findChild<QLineEdit *>(QStringLiteral("vault-forgot-recovery-key"));
    auto *confirmField = dialog->findChild<QLineEdit *>(QStringLiteral("vault-forgot-confirm-master"));
    auto *submit = dialog->findChild<QPushButton *>(QStringLiteral("vault-forgot-submit"));
    auto *noKey = dialog->findChild<QPushButton *>(QStringLiteral("vault-forgot-no-key"));
    auto *box = dialog->findChild<QDialogButtonBox *>();
    assert(keyField && confirmField && submit && noKey && box && box->isVisible());
    assert(dialog->layout()->indexOf(box) >= 0);
    const int fieldsBottom = confirmField->mapTo(dialog, QPoint(0, confirmField->height())).y();
    for (QPushButton *button : {submit, noKey, box->button(QDialogButtonBox::Cancel)}) {
      assert(button && button->isVisible());
      assert(button->mapTo(dialog, QPoint(0, 0)).y() >= fieldsBottom);
      assert(button->width() >= button->fontMetrics().horizontalAdvance(button->text()));
    }
    assert(keyField->width() > QFontMetrics(keyField->font()).horizontalAdvance(recoveryKey));
    inspected = true;
    dialog->reject();
  });
  forgot->click();
  assert(inspected);
  assert(vault.isLocked());

  if (hadConsent) settings.setValue(consentKey, previousConsent); else settings.remove(consentKey);
}
