#include "vault_backup_dialog.h"

#include "credential_vault.h"
#include "i18n/i18n.h"

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

QIcon eyeIcon(bool visible) {
  QPixmap pixmap(20, 20);
  pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing);
  QPen pen(QColor(QStringLiteral("#c7d2df")));
  pen.setWidthF(1.7);
  painter.setPen(pen);
  painter.drawEllipse(QRectF(3, 6, 14, 8));
  painter.setBrush(QColor(QStringLiteral("#c7d2df")));
  painter.drawEllipse(QRectF(8, 8, 4, 4));
  if (!visible) {
    pen.setWidthF(2.0);
    painter.setPen(pen);
    painter.drawLine(QPointF(3.5, 3.5), QPointF(16.5, 16.5));
  }
  return QIcon(pixmap);
}

// A small vault glyph in the header: rounded document with a lock, DaliNira cyan.
QPixmap vaultGlyph(int px) {
  QPixmap pm(px * 2, px * 2);
  pm.setDevicePixelRatio(2.0);
  pm.fill(Qt::transparent);
  QPainter p(&pm);
  p.setRenderHint(QPainter::Antialiasing);
  const qreal s = px;
  p.setPen(QPen(QColor(QStringLiteral("#16b8e7")), 1.6));
  p.setBrush(QColor(QStringLiteral("#0b2a3c")));
  p.drawRoundedRect(QRectF(s * 0.12, s * 0.38, s * 0.76, s * 0.54), s * 0.12, s * 0.12);
  p.setBrush(Qt::NoBrush);
  p.drawArc(QRectF(s * 0.28, s * 0.08, s * 0.44, s * 0.56), 0, 180 * 16);
  p.setBrush(QColor(QStringLiteral("#7dd3fc")));
  p.setPen(Qt::NoPen);
  p.drawEllipse(QPointF(s * 0.5, s * 0.62), s * 0.07, s * 0.07);
  p.drawRect(QRectF(s * 0.47, s * 0.64, s * 0.06, s * 0.14));
  return pm;
}

bool hasLower(const QString &p) { return p.contains(QRegularExpression(QStringLiteral("[a-z]"))); }
bool hasUpper(const QString &p) { return p.contains(QRegularExpression(QStringLiteral("[A-Z]"))); }
bool hasDigit(const QString &p) { return p.contains(QRegularExpression(QStringLiteral("[0-9]"))); }
bool hasSymbol(const QString &p) { return p.contains(QRegularExpression(QStringLiteral("[^A-Za-z0-9\\s]"))); }

}  // namespace

VaultBackupDialog::VaultBackupDialog(Mode mode, QWidget *parent)
    : QDialog(parent, Qt::Dialog | Qt::FramelessWindowHint), mode_(mode) {
  setAttribute(Qt::WA_TranslucentBackground, true);
  setModal(true);
  buildUi();
  refreshState();
}

VaultBackupDialog::~VaultBackupDialog() { clearSecrets(); }

int VaultBackupDialog::strengthScore(const QString &password) {
  if (password.isEmpty()) return 0;
  int classes = int(hasLower(password)) + int(hasUpper(password)) + int(hasDigit(password)) + int(hasSymbol(password));
  int score = classes;
  if (password.size() < 12) score = qMin(score, 1);
  else if (password.size() >= 16 && classes >= 3) score += 1;
  return qBound(0, score, 4);
}

void VaultBackupDialog::clearSecrets() {
  if (password_) password_->clear();
  if (confirm_) confirm_->clear();
}

void VaultBackupDialog::reject() {
  clearSecrets();
  QDialog::reject();
}

void VaultBackupDialog::done(int result) {
  clearSecrets();
  QDialog::done(result);
}

void VaultBackupDialog::setVaultName(const QString &name) {
  vaultName_ = name;
  if (mode_ == Mode::Reauthenticate && desc_) {
    desc_->setText(I18n::text(QStringLiteral("passwords.reauthenticate_prompt")).arg(name));
  }
}

void VaultBackupDialog::setFilePath(const QString &path) {
  filePath_ = path;
  if (mode_ == Mode::Export && !filePath_.isEmpty() && !filePath_.endsWith(exportSuffix(), Qt::CaseInsensitive)) {
    filePath_ += exportSuffix();
  }
  refreshState();
}

void VaultBackupDialog::buildUi() {
  setObjectName(QStringLiteral("vault-backup-dialog"));
  setFixedWidth(mode_ == Mode::Reauthenticate ? 440 : 520);

  auto *root = new QVBoxLayout(this);
  root->setContentsMargins(12, 12, 12, 12);
  card_ = new QFrame(this);
  card_->setObjectName(QStringLiteral("vault-backup-card"));
  card_->setAttribute(Qt::WA_StyledBackground, true);
  auto *shadow = new QGraphicsDropShadowEffect(this);
  shadow->setBlurRadius(24);
  shadow->setOffset(0, 8);
  shadow->setColor(QColor(0, 0, 0, 180));
  card_->setGraphicsEffect(shadow);
  card_->setStyleSheet(QStringLiteral(R"(
    QFrame#vault-backup-card { background-color: #181f28; border: 1px solid #2e3b49; border-radius: 14px; }
    QLabel { background: transparent; }
    QLabel#vb-title { font-size: 16px; font-weight: 700; color: #f3f7fc; }
    QLabel#vb-desc { font-size: 12px; color: #92a1b3; }
    QLabel#vb-label { font-size: 12px; font-weight: 600; color: #e4ebf5; }
    QFrame#vb-file { background-color: #101926; border: 1px solid #1e3a5f; border-radius: 10px; }
    QLabel#vb-file-name { font-size: 13px; font-weight: 600; color: #7dd3fc; }
    QLabel#vb-file-folder { font-size: 11px; color: #64748b; }
    QLineEdit { background-color: #12171f; border: 1px solid #2e3b49; border-radius: 9px; color: #f3f7fc;
                font-size: 14px; padding: 10px 36px 10px 12px; min-height: 22px; }
    QLineEdit:focus { border-color: #16b8e7; }
    QLabel#vb-rule { font-size: 12px; color: #64748b; }
    QLabel#vb-rule[ok="true"] { color: #6ee7b7; }
    QLabel#vb-strength { font-size: 11px; font-weight: 600; color: #92a1b3; }
    QProgressBar { background-color: #12171f; border: 1px solid #2e3b49; border-radius: 4px; max-height: 8px; min-height: 8px; }
    QProgressBar::chunk { border-radius: 3px; background-color: #f87171; }
    QProgressBar[level="2"]::chunk { background-color: #fbbf24; }
    QProgressBar[level="3"]::chunk { background-color: #34d399; }
    QProgressBar[level="4"]::chunk { background-color: #16b8e7; }
    QLabel#vb-error { color: #f87171; font-size: 12px; font-weight: 500; }
    QPushButton { border-radius: 9px; font-size: 13px; font-weight: 600; padding: 9px 18px; }
    QPushButton#vb-cancel { background-color: #222d3b; border: 1px solid #2e3b49; color: #c7d2df; }
    QPushButton#vb-cancel:hover { background-color: #2c3a4d; color: #f3f7fc; }
    QPushButton#vb-browse { background-color: #1d2a3d; border: 1px solid #2d4059; color: #e2ecf8; padding: 7px 14px; font-size: 12px; }
    QPushButton#vb-browse:hover { background-color: #263852; border-color: #466284; }
    QPushButton#vb-submit { background-color: #16b8e7; border: none; color: #00131b; }
    QPushButton#vb-submit:hover { background-color: #3ecbf1; }
    QPushButton#vb-submit:disabled { background-color: #1e3a5f; color: #92a1b3; }
    QToolButton#vb-close { background: transparent; border: none; color: #92a1b3; font-size: 14px; padding: 4px; border-radius: 6px; }
    QToolButton#vb-close:hover { background-color: #222d3b; color: #f3f7fc; }
  )"));

  auto *layout = new QVBoxLayout(card_);
  layout->setContentsMargins(22, 20, 22, 20);
  layout->setSpacing(12);

  auto *header = new QHBoxLayout;
  header->setSpacing(12);
  auto *glyph = new QLabel(card_);
  glyph->setFixedSize(30, 30);
  glyph->setPixmap(vaultGlyph(30));
  header->addWidget(glyph);
  const QString titleKey = mode_ == Mode::Export ? QStringLiteral("passwords.backup_dialog_title")
                         : mode_ == Mode::Import ? QStringLiteral("passwords.import_backup_title")
                                                 : QStringLiteral("passwords.reauthenticate_title");
  auto *title = new QLabel(I18n::text(titleKey), card_);
  title->setObjectName(QStringLiteral("vb-title"));
  header->addWidget(title, 1);
  auto *close = new QToolButton(card_);
  close->setObjectName(QStringLiteral("vb-close"));
  close->setText(QStringLiteral("✕"));
  close->setCursor(Qt::PointingHandCursor);
  close->setToolTip(I18n::text(QStringLiteral("common.close")));
  connect(close, &QToolButton::clicked, this, &VaultBackupDialog::reject);
  header->addWidget(close);
  layout->addLayout(header);

  const QString descKey = mode_ == Mode::Export ? QStringLiteral("passwords.backup_dialog_desc")
                        : mode_ == Mode::Import ? QStringLiteral("passwords.import_dialog_desc")
                                                : QStringLiteral("passwords.reauthenticate_prompt");
  desc_ = new QLabel(mode_ == Mode::Reauthenticate ? I18n::text(descKey).arg(vaultName_) : I18n::text(descKey), card_);
  desc_->setObjectName(QStringLiteral("vb-desc"));
  desc_->setWordWrap(true);
  layout->addWidget(desc_);

  if (mode_ != Mode::Reauthenticate) {
    auto *fileLabel = new QLabel(I18n::text(mode_ == Mode::Export ? QStringLiteral("passwords.backup_location")
                                                                   : QStringLiteral("passwords.backup_file")), card_);
    fileLabel->setObjectName(QStringLiteral("vb-label"));
    layout->addWidget(fileLabel);
    auto *fileBox = new QFrame(card_);
    fileBox->setObjectName(QStringLiteral("vb-file"));
    auto *fileRow = new QHBoxLayout(fileBox);
    fileRow->setContentsMargins(12, 9, 9, 9);
    fileRow->setSpacing(10);
    auto *fileCol = new QVBoxLayout;
    fileCol->setSpacing(1);
    fileName_ = new QLabel(fileBox);
    fileName_->setObjectName(QStringLiteral("vb-file-name"));
    fileFolder_ = new QLabel(fileBox);
    fileFolder_->setObjectName(QStringLiteral("vb-file-folder"));
    fileCol->addWidget(fileName_);
    fileCol->addWidget(fileFolder_);
    fileRow->addLayout(fileCol, 1);
    auto *browse = new QPushButton(I18n::text(mode_ == Mode::Export ? QStringLiteral("passwords.backup_choose_location")
                                                                     : QStringLiteral("passwords.backup_choose_file")), fileBox);
    browse->setObjectName(QStringLiteral("vb-browse"));
    browse->setCursor(Qt::PointingHandCursor);
    connect(browse, &QPushButton::clicked, this, &VaultBackupDialog::chooseFile);
    fileRow->addWidget(browse);
    layout->addWidget(fileBox);
  }

  const auto makePasswordField = [this](const QString &placeholder) {
    auto *edit = new QLineEdit(card_);
    edit->setEchoMode(QLineEdit::Password);
    edit->setMaxLength(256);
    edit->setPlaceholderText(placeholder);
    edit->setAccessibleName(placeholder);
    auto *eye = edit->addAction(eyeIcon(false), QLineEdit::TrailingPosition);
    eye->setToolTip(I18n::text(QStringLiteral("passwords.show_password")));
    connect(eye, &QAction::triggered, edit, [edit, eye] {
      const bool show = edit->echoMode() != QLineEdit::Normal;
      edit->setEchoMode(show ? QLineEdit::Normal : QLineEdit::Password);
      eye->setIcon(eyeIcon(show));
      eye->setToolTip(I18n::text(show ? QStringLiteral("passwords.hide_password") : QStringLiteral("passwords.show_password")));
      if (show) {
        QTimer::singleShot(15000, edit, [edit, eye] {
          edit->setEchoMode(QLineEdit::Password);
          eye->setIcon(eyeIcon(false));
        });
      }
    });
    connect(edit, &QLineEdit::textChanged, this, &VaultBackupDialog::refreshState);
    connect(edit, &QLineEdit::returnPressed, this, &VaultBackupDialog::submit);
    return edit;
  };

  auto *pwLabel = new QLabel(I18n::text(mode_ == Mode::Reauthenticate ? QStringLiteral("passwords.master_password")
                                                                       : QStringLiteral("passwords.backup_password")), card_);
  pwLabel->setObjectName(QStringLiteral("vb-label"));
  layout->addWidget(pwLabel);
  password_ = makePasswordField(I18n::text(mode_ == Mode::Reauthenticate ? QStringLiteral("passwords.enter_master")
                                           : mode_ == Mode::Export ? QStringLiteral("passwords.backup_password_prompt")
                                                                   : QStringLiteral("passwords.backup_password")));
  password_->setObjectName(QStringLiteral("vb-password"));
  layout->addWidget(password_);

  if (mode_ == Mode::Export) {
    confirm_ = makePasswordField(I18n::text(QStringLiteral("passwords.confirm_backup_password")));
    confirm_->setObjectName(QStringLiteral("vb-confirm"));
    layout->addWidget(confirm_);

    auto *strengthRow = new QHBoxLayout;
    strengthRow->setSpacing(10);
    strength_ = new QProgressBar(card_);
    strength_->setRange(0, 4);
    strength_->setTextVisible(false);
    strengthText_ = new QLabel(card_);
    strengthText_->setObjectName(QStringLiteral("vb-strength"));
    strengthText_->setMinimumWidth(120);
    strengthRow->addWidget(strength_, 1);
    strengthRow->addWidget(strengthText_);
    layout->addLayout(strengthRow);

    auto *rulesGrid = new QHBoxLayout;
    auto *colA = new QVBoxLayout;
    auto *colB = new QVBoxLayout;
    colA->setSpacing(4);
    colB->setSpacing(4);
    const QStringList ruleKeys{QStringLiteral("passwords.backup_rule_length"), QStringLiteral("passwords.backup_rule_lower"),
                               QStringLiteral("passwords.backup_rule_upper"), QStringLiteral("passwords.backup_rule_digit"),
                               QStringLiteral("passwords.backup_rule_symbol"), QStringLiteral("passwords.backup_rule_match")};
    for (int i = 0; i < ruleKeys.size(); ++i) {
      auto *rule = new QLabel(card_);
      rule->setObjectName(QStringLiteral("vb-rule"));
      rule->setProperty("ruleText", I18n::text(ruleKeys.at(i)));
      rules_.append(rule);
      (i < 3 ? colA : colB)->addWidget(rule);
    }
    rulesGrid->addLayout(colA, 1);
    rulesGrid->addLayout(colB, 1);
    layout->addLayout(rulesGrid);
  }

  error_ = new QLabel(card_);
  error_->setObjectName(QStringLiteral("vb-error"));
  error_->setWordWrap(true);
  error_->hide();
  layout->addWidget(error_);

  layout->addSpacing(4);
  auto *buttons = new QHBoxLayout;
  buttons->setSpacing(8);
  auto *cancel = new QPushButton(I18n::text(QStringLiteral("common.cancel")), card_);
  cancel->setObjectName(QStringLiteral("vb-cancel"));
  cancel->setCursor(Qt::PointingHandCursor);
  connect(cancel, &QPushButton::clicked, this, &VaultBackupDialog::reject);
  buttons->addWidget(cancel);
  buttons->addStretch(1);
  submit_ = new QPushButton(I18n::text(mode_ == Mode::Export ? QStringLiteral("passwords.backup_create_btn")
                                       : mode_ == Mode::Import ? QStringLiteral("passwords.import_btn")
                                                               : QStringLiteral("passwords.verify_btn")), card_);
  submit_->setObjectName(QStringLiteral("vb-submit"));
  submit_->setCursor(Qt::PointingHandCursor);
  submit_->setDefault(true);
  connect(submit_, &QPushButton::clicked, this, &VaultBackupDialog::submit);
  buttons->addWidget(submit_);
  layout->addLayout(buttons);
  root->addWidget(card_);
  password_->setFocus();
}

void VaultBackupDialog::refreshState() {
  if (fileName_ && fileFolder_) {
    if (filePath_.isEmpty()) {
      fileName_->setText(I18n::text(QStringLiteral("passwords.backup_no_file")));
      fileFolder_->clear();
      fileFolder_->hide();
    } else {
      const QFileInfo info(filePath_);
      fileName_->setText(info.fileName());
      fileFolder_->setText(QDir::toNativeSeparators(info.absolutePath()));
      fileFolder_->setToolTip(QDir::toNativeSeparators(info.absoluteFilePath()));
      fileFolder_->show();
    }
  }
  const QString pw = password_ ? password_->text() : QString();
  bool ready = !pw.isEmpty();
  if (mode_ == Mode::Export) {
    const QString again = confirm_ ? confirm_->text() : QString();
    const bool checks[6] = {pw.size() >= 12 && pw.size() <= 256, hasLower(pw), hasUpper(pw), hasDigit(pw), hasSymbol(pw),
                            !pw.isEmpty() && pw == again};
    for (int i = 0; i < rules_.size() && i < 6; ++i) {
      QLabel *rule = rules_.at(i);
      rule->setText((checks[i] ? QStringLiteral("✓  ") : QStringLiteral("○  ")) + rule->property("ruleText").toString());
      rule->setProperty("ok", checks[i]);
      rule->style()->unpolish(rule);
      rule->style()->polish(rule);
    }
    const int score = strengthScore(pw);
    strength_->setValue(score);
    strength_->setProperty("level", QString::number(qMax(1, score)));
    strength_->style()->unpolish(strength_);
    strength_->style()->polish(strength_);
    static const char *levels[] = {"passwords.backup_strength_weak", "passwords.backup_strength_weak",
                                   "passwords.backup_strength_fair", "passwords.backup_strength_strong",
                                   "passwords.backup_strength_very_strong"};
    strengthText_->setText(pw.isEmpty() ? QString()
                                        : I18n::text(QStringLiteral("passwords.backup_strength"))
                                              .arg(I18n::text(QString::fromLatin1(levels[score]))));
    ready = CredentialVault::isStrongMasterPassword(pw) && pw == again;
  }
  if (mode_ != Mode::Reauthenticate) ready = ready && !filePath_.isEmpty();
  if (submit_) submit_->setEnabled(ready);
  if (error_ && error_->isVisible() && !pw.isEmpty()) error_->hide();
}

void VaultBackupDialog::chooseFile() {
  if (mode_ == Mode::Export) {
    const QString chosen = QFileDialog::getSaveFileName(this, I18n::text(QStringLiteral("passwords.backup_vaults_title")),
                                                        filePath_, I18n::text(QStringLiteral("passwords.backup_filter")));
    if (!chosen.isEmpty()) setFilePath(chosen);
  } else if (mode_ == Mode::Import) {
    const QString start = filePath_.isEmpty() ? QDir::homePath() : QFileInfo(filePath_).absolutePath();
    const QString chosen = QFileDialog::getOpenFileName(this, I18n::text(QStringLiteral("passwords.import_backup_title")),
                                                        start, I18n::text(QStringLiteral("passwords.backup_import_filter")));
    if (!chosen.isEmpty()) setFilePath(chosen);
  }
}

void VaultBackupDialog::showError(const QString &text) {
  error_->setText(text);
  error_->show();
}

void VaultBackupDialog::submit() {
  if (!submit_ || !submit_->isEnabled()) return;
  QString pw = password_->text();
  if (!action_) {
    pw.fill(QChar());
    accept();
    return;
  }
  submit_->setEnabled(false);
  const QString previous = submit_->text();
  submit_->setText(I18n::text(QStringLiteral("common.verifying")));
  QApplication::setOverrideCursor(Qt::WaitCursor);
  QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
  const QString error = action_(filePath_, pw);
  QApplication::restoreOverrideCursor();
  pw.fill(QChar());
  submit_->setText(previous);
  if (error.isEmpty()) {
    accept();
    return;
  }
  password_->clear();
  if (mode_ == Mode::Reauthenticate || mode_ == Mode::Import) password_->setFocus();
  refreshState();
  showError(error);
}
