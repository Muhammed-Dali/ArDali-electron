#include "lang_password_page.h"

#include "browser_icons.h"
#include "browser_profile_service.h"
#include "credential_vault_manager.h"
#include "glow_toggle_switch.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include "i18n/widget_i18n.h"
#include "layout/browser_layout.h"
#include "layout/theme_catalog.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <utility>

namespace {
QString generateLocalStrongPassword(int length, bool upper, bool lower, bool digits, bool symbols) {
  QString alphabet;
  if (upper) alphabet += QStringLiteral("ABCDEFGHJKLMNPQRSTUVWXYZ");
  if (lower) alphabet += QStringLiteral("abcdefghijkmnopqrstuvwxyz");
  if (digits) alphabet += QStringLiteral("23456789");
  if (symbols) alphabet += QStringLiteral("!@#$%^&*_-+=");
  if (alphabet.isEmpty()) return {};
  QString result;
  result.reserve(length);
  auto *rng = QRandomGenerator::system();
  for (int i = 0; i < length; ++i) result += alphabet.at(rng->bounded(alphabet.size()));
  return result;
}
}  // namespace

LangPasswordPage::LangPasswordPage(BrowserProfileService *profile, QWidget *parent)
    : QWidget(parent), profile_(profile) {
  setObjectName(QStringLiteral("lang-password-page"));
  setAttribute(Qt::WA_StyledBackground);

  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);

  auto *headerWidget = new QWidget(this);
  headerWidget->setObjectName(QStringLiteral("lang-password-header"));
  auto *header = new QHBoxLayout(headerWidget);
  header->setContentsMargins(22, 14, 22, 14);
  header->setSpacing(14);
  auto *icon = new QLabel(headerWidget);
  icon->setPixmap(BrowserIcons::icon(BrowserIcon::LangPassword).pixmap(40, 40));
  header->addWidget(icon);
  auto *heading = new QVBoxLayout;
  heading->setSpacing(2);
  auto *title = new QLabel(QStringLiteral("Lang Password"), headerWidget);
  title->setObjectName(QStringLiteral("lang-password-title"));
  heading->addWidget(title);
  subtitle_ = new QLabel(I18n::text(QStringLiteral("lang_password.subtitle")), headerWidget);
  subtitle_->setObjectName(QStringLiteral("lang-password-subtitle"));
  heading->addWidget(subtitle_);
  header->addLayout(heading, 1);
  layout->addWidget(headerWidget);

  auto *body = new QHBoxLayout;
  body->setSpacing(0);
  layout->addLayout(body, 1);

  navigation_ = new QListWidget(this);
  navigation_->setObjectName(QStringLiteral("lang-password-navigation"));
  navigation_->setAccessibleName(title->text());
  navigation_->setFixedWidth(220);
  navigation_->setIconSize(QSize(18, 18));
  body->addWidget(navigation_);

  auto *stack = new QStackedWidget(this);
  body->addWidget(stack, 1);

  const auto addSection = [this, stack](QWidget *content, BrowserIcon iconId, const QString &labelKey) {
    auto *scroll = new QScrollArea(stack);
    scroll->setObjectName(QStringLiteral("lang-password-scroll"));
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(content);
    stack->addWidget(scroll);
    auto *item = new QListWidgetItem(BrowserIcons::icon(iconId), I18n::text(labelKey));
    item->setData(Qt::UserRole, labelKey);
    navigation_->addItem(item);
  };

  const auto makeSectionPage = [stack] {
    auto *panel = new QWidget(stack);
    panel->setObjectName(QStringLiteral("lang-password-panel"));
    auto *column = new QVBoxLayout(panel);
    column->setContentsMargins(28, 24, 28, 28);
    column->setSpacing(16);
    return std::make_pair(panel, column);
  };

  const auto makeCard = [](QWidget *parentWidget, const QString &headingText) {
    auto *frame = new QFrame(parentWidget);
    frame->setProperty("langPasswordCard", true);
    auto *items = new QVBoxLayout(frame);
    items->setContentsMargins(18, 16, 18, 16);
    items->setSpacing(12);
    if (!headingText.isEmpty()) {
      auto *h = new QLabel(headingText, frame);
      h->setObjectName(QStringLiteral("lang-password-card-heading"));
      items->addWidget(h);
    }
    return std::make_pair(frame, items);
  };

  const auto makeActionBtn = [](QWidget *parentWidget, const QString &label) {
    auto *button = new QPushButton(label, parentWidget);
    button->setProperty("langPasswordAction", true);
    button->setCursor(Qt::PointingHandCursor);
    return button;
  };

  const bool privateWindow = profile_->isPrivate();
  auto *vault = profile_->credentialVault();

  // =========================================================================
  // 1. ŞİFRE KASASI (Password Vault — unchanged security boundary)
  // =========================================================================
  vaultPage_ = new PasswordManagerPage(vault, privateWindow, stack);
  addSection(vaultPage_, BrowserIcon::Password, QStringLiteral("lang_password.vault"));

  // =========================================================================
  // 2. OTOMATİK DOLDURMA (Autofill — strictly vault login autofill)
  // =========================================================================
  auto [autofillPanel, autofillCol] = makeSectionPage();
  auto [autofillCard, autofillItems] = makeCard(autofillPanel, I18n::text(QStringLiteral("lang_password.autofill")));
  auto *autofillRow = new QHBoxLayout;
  auto *autofillTextCol = new QVBoxLayout;
  autofillTextCol->setSpacing(3);
  auto *autofillToggleTitle = new QLabel(I18n::text(QStringLiteral("lang_password.autofill_toggle")), autofillCard);
  autofillToggleTitle->setObjectName(QStringLiteral("lang-password-row-title"));
  autofillToggleTitle->setWordWrap(true);
  auto *autofillToggleDesc = new QLabel(I18n::text(QStringLiteral("lang_password.autofill_desc")), autofillCard);
  autofillToggleDesc->setObjectName(QStringLiteral("lang-password-row-desc"));
  autofillToggleDesc->setWordWrap(true);
  autofillTextCol->addWidget(autofillToggleTitle);
  autofillTextCol->addWidget(autofillToggleDesc);
  auto *autofillToggle = new GlowToggleSwitch(autofillCard);
  autofillToggle->setObjectName(QStringLiteral("lang-password-autofill-toggle"));
  autofillToggle->setAccessibleName(autofillToggleTitle->text());
  autofillToggle->setChecked(profile_->isPasswordAutofillEnabled());
  autofillToggle->setEnabled(!privateWindow);
  autofillRow->addLayout(autofillTextCol, 1);
  autofillRow->addWidget(autofillToggle, 0, Qt::AlignVCenter);
  autofillItems->addLayout(autofillRow);

  auto *autofillPolicyNote = new QLabel(
      I18n::text(privateWindow ? QStringLiteral("lang_password.autofill_private_note")
                               : QStringLiteral("lang_password.autofill_security_note")),
      autofillCard);
  autofillPolicyNote->setObjectName(QStringLiteral("lang-password-row-desc"));
  autofillPolicyNote->setWordWrap(true);
  autofillItems->addWidget(autofillPolicyNote);

  auto *openVaultFromAutofill = makeActionBtn(autofillCard, I18n::text(QStringLiteral("lang_password.open_vault")));
  autofillItems->addWidget(openVaultFromAutofill, 0, Qt::AlignLeft);
  autofillCol->addWidget(autofillCard);
  autofillCol->addStretch(1);

  connect(autofillToggle, &QCheckBox::toggled, profile_, &BrowserProfileService::setPasswordAutofillEnabled);
  connect(openVaultFromAutofill, &QPushButton::clicked, this, [this] { selectSection(Section::Vault); });
  addSection(autofillPanel, BrowserIcon::Tune, QStringLiteral("lang_password.autofill"));

  // =========================================================================
  // 3. ŞİFRE GÜVENLİĞİ (Password Security — vault lock, auto-lock, generator)
  // =========================================================================
  auto [secPanel, secCol] = makeSectionPage();

  // Card 3a: Vault Lock & Auto-Lock
  auto [lockCard, lockItems] = makeCard(secPanel, I18n::text(QStringLiteral("lang_password.vault_lock_card")));
  auto *vaultLockStatus = new QLabel(lockCard);
  vaultLockStatus->setObjectName(QStringLiteral("lang-password-row-title"));
  vaultLockStatus->setWordWrap(true);
  lockItems->addWidget(vaultLockStatus);

  auto *autoLockRow = new QHBoxLayout;
  auto *autoLockLabel = new QLabel(I18n::text(QStringLiteral("lang_password.auto_lock_label")), lockCard);
  autoLockLabel->setObjectName(QStringLiteral("lang-password-row-desc"));
  auto *autoLockCombo = new QComboBox(lockCard);
  autoLockCombo->setObjectName(QStringLiteral("lang-password-auto-lock"));
  autoLockCombo->setMinimumWidth(180);
  autoLockCombo->addItem(I18n::text(QStringLiteral("passwords.autolock_1m")), 60 * 1000);
  autoLockCombo->addItem(I18n::text(QStringLiteral("passwords.autolock_5m")), 5 * 60 * 1000);
  autoLockCombo->addItem(I18n::text(QStringLiteral("passwords.autolock_15m")), 15 * 60 * 1000);
  autoLockCombo->addItem(I18n::text(QStringLiteral("passwords.autolock_30m")), 30 * 60 * 1000);
  autoLockCombo->addItem(I18n::text(QStringLiteral("passwords.autolock_60m")), 60 * 60 * 1000);
  autoLockRow->addWidget(autoLockLabel, 1);
  autoLockRow->addWidget(autoLockCombo);
  lockItems->addLayout(autoLockRow);

  auto *lockNowBtn = makeActionBtn(lockCard, I18n::text(QStringLiteral("passwords.lock_now")));
  lockNowBtn->setObjectName(QStringLiteral("lang-password-lock-now"));
  lockItems->addWidget(lockNowBtn, 0, Qt::AlignLeft);

  auto *postureLabel = new QLabel(lockCard);
  postureLabel->setObjectName(QStringLiteral("lang-password-row-desc"));
  postureLabel->setWordWrap(true);
  lockItems->addWidget(postureLabel);
  secCol->addWidget(lockCard);

  connect(autoLockCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [vault, autoLockCombo](int idx) {
    if (!vault || idx < 0) return;
    const int ms = autoLockCombo->itemData(idx).toInt();
    if (ms > 0) vault->setAutoLockTimeoutMs(ms);
  });
  connect(lockNowBtn, &QPushButton::clicked, this, [vault] {
    if (vault && vault->exists() && !vault->isLocked()) vault->lock();
  });

  // Card 3b: Strong Password Generator
  auto [genCard, genItems] = makeCard(secPanel, I18n::text(QStringLiteral("lang_password.generator_card")));
  auto *genDesc = new QLabel(I18n::text(QStringLiteral("lang_password.generator_desc")), genCard);
  genDesc->setObjectName(QStringLiteral("lang-password-row-desc"));
  genDesc->setWordWrap(true);
  genItems->addWidget(genDesc);

  auto *genOutputRow = new QHBoxLayout;
  auto *genField = new QLineEdit(genCard);
  genField->setObjectName(QStringLiteral("lang-password-generator-output"));
  genField->setReadOnly(true);
  genField->setPlaceholderText(I18n::text(QStringLiteral("lang_password.generator_placeholder")));
  auto *genCopyBtn = makeActionBtn(genCard, I18n::text(QStringLiteral("common.copy")));
  auto *genRefreshBtn = makeActionBtn(genCard, I18n::text(QStringLiteral("lang_password.generate_password")));
  genOutputRow->addWidget(genField, 1);
  genOutputRow->addWidget(genRefreshBtn);
  genOutputRow->addWidget(genCopyBtn);
  genItems->addLayout(genOutputRow);

  auto *genOptionsRow = new QHBoxLayout;
  auto *lenLabel = new QLabel(I18n::text(QStringLiteral("lang_password.generator_length")), genCard);
  auto *lenSpin = new QSpinBox(genCard);
  lenSpin->setRange(12, 64);
  lenSpin->setValue(20);
  auto *chkUpper = new QCheckBox(QStringLiteral("A-Z"), genCard);
  chkUpper->setChecked(true);
  auto *chkLower = new QCheckBox(QStringLiteral("a-z"), genCard);
  chkLower->setChecked(true);
  auto *chkDigits = new QCheckBox(QStringLiteral("0-9"), genCard);
  chkDigits->setChecked(true);
  auto *chkSymbols = new QCheckBox(QStringLiteral("!@#$"), genCard);
  chkSymbols->setChecked(true);
  genOptionsRow->addWidget(lenLabel);
  genOptionsRow->addWidget(lenSpin);
  genOptionsRow->addSpacing(8);
  genOptionsRow->addWidget(chkUpper);
  genOptionsRow->addWidget(chkLower);
  genOptionsRow->addWidget(chkDigits);
  genOptionsRow->addWidget(chkSymbols);
  genOptionsRow->addStretch(1);
  genItems->addLayout(genOptionsRow);

  auto *genCopiedNotice = new QLabel(genCard);
  genCopiedNotice->setObjectName(QStringLiteral("lang-password-ok"));
  genCopiedNotice->hide();
  genItems->addWidget(genCopiedNotice);

  const auto regeneratePassword = [genField, lenSpin, chkUpper, chkLower, chkDigits, chkSymbols, genCopiedNotice] {
    if (!chkUpper->isChecked() && !chkLower->isChecked() && !chkDigits->isChecked() && !chkSymbols->isChecked()) {
      chkLower->setChecked(true);
    }
    genField->setText(generateLocalStrongPassword(
        lenSpin->value(), chkUpper->isChecked(), chkLower->isChecked(), chkDigits->isChecked(), chkSymbols->isChecked()));
    genCopiedNotice->hide();
  };
  regeneratePassword();
  connect(genRefreshBtn, &QPushButton::clicked, this, regeneratePassword);
  connect(lenSpin, qOverload<int>(&QSpinBox::valueChanged), this, regeneratePassword);
  for (QCheckBox *cb : {chkUpper, chkLower, chkDigits, chkSymbols}) {
    connect(cb, &QCheckBox::toggled, this, regeneratePassword);
  }
  connect(genCopyBtn, &QPushButton::clicked, this, [genField, genCopiedNotice] {
    if (genField->text().isEmpty()) return;
    if (QClipboard *cb = QApplication::clipboard()) cb->setText(genField->text());
    genCopiedNotice->setText(I18n::text(QStringLiteral("lang_password.generator_copied")));
    genCopiedNotice->show();
    QTimer::singleShot(3000, genCopiedNotice, &QWidget::hide);
  });

  secCol->addWidget(genCard);
  secCol->addStretch(1);
  addSection(secPanel, BrowserIcon::LangPassword, QStringLiteral("lang_password.password_security"));

  // =========================================================================
  // 4. KASA YÖNETİMİ (Vault Management — strictly vault backup/restore/info)
  // =========================================================================
  auto [mgmtPanel, mgmtCol] = makeSectionPage();
  auto [mgmtCard, mgmtItems] = makeCard(mgmtPanel, I18n::text(QStringLiteral("lang_password.vault_management")));

  auto *vaultSummaryLabel = new QLabel(mgmtCard);
  vaultSummaryLabel->setObjectName(QStringLiteral("lang-password-row-title"));
  vaultSummaryLabel->setWordWrap(true);
  mgmtItems->addWidget(vaultSummaryLabel);

  auto *about = new QLabel(I18n::text(QStringLiteral("lang_password.about")), mgmtCard);
  about->setObjectName(QStringLiteral("lang-password-row-desc"));
  about->setWordWrap(true);
  mgmtItems->addWidget(about);

  auto *backupBtnRow = new QHBoxLayout;
  auto *backup = makeActionBtn(mgmtCard, I18n::text(QStringLiteral("passwords.backup")));
  auto *restore = makeActionBtn(mgmtCard, I18n::text(QStringLiteral("passwords.import_backup")));
  backup->setVisible(!privateWindow);
  restore->setVisible(!privateWindow);
  backupBtnRow->addWidget(backup);
  backupBtnRow->addWidget(restore);
  backupBtnRow->addStretch(1);
  mgmtItems->addLayout(backupBtnRow);

  connect(backup, &QPushButton::clicked, this, [this] {
    selectSection(Section::Vault);
    vaultPage_->exportBackup();
  });
  connect(restore, &QPushButton::clicked, this, [this] {
    selectSection(Section::Vault);
    vaultPage_->importBackup();
  });

  mgmtCol->addWidget(mgmtCard);
  mgmtCol->addStretch(1);
  addSection(mgmtPanel, BrowserIcon::Settings, QStringLiteral("lang_password.vault_management"));

  // =========================================================================
  // Bidirectional state synchronization (vault + profile autofill only)
  // =========================================================================
  syncState_ = [this, privateWindow, vault, autofillToggle, vaultLockStatus, autoLockCombo,
                lockNowBtn, postureLabel, vaultSummaryLabel, backup, restore] {
    {
      const QSignalBlocker blocker(autofillToggle);
      autofillToggle->setChecked(profile_->isPasswordAutofillEnabled());
      autofillToggle->setEnabled(!privateWindow);
    }
    const bool hasVault = vault && vault->exists();
    const bool locked = !vault || vault->isLocked();
    if (privateWindow) {
      vaultLockStatus->setText(I18n::text(QStringLiteral("lang_password.vault_status_private")));
    } else if (!hasVault) {
      vaultLockStatus->setText(I18n::text(QStringLiteral("lang_password.vault_status_none")));
    } else if (locked) {
      vaultLockStatus->setText(I18n::text(QStringLiteral("lang_password.vault_status_locked")));
    } else {
      vaultLockStatus->setText(I18n::text(QStringLiteral("lang_password.vault_status_unlocked")));
    }

    {
      const QSignalBlocker blocker(autoLockCombo);
      const int timeoutMs = vault ? vault->autoLockTimeoutMs() : 5 * 60 * 1000;
      const int idx = autoLockCombo->findData(timeoutMs);
      autoLockCombo->setCurrentIndex(idx >= 0 ? idx : 1);
      autoLockCombo->setEnabled(!privateWindow && hasVault);
    }
    lockNowBtn->setEnabled(!privateWindow && hasVault && !locked);

    QStringList postureParts;
    postureParts << I18n::text(QStringLiteral("lang_password.posture_local_only"));
    if (hasVault && !privateWindow) {
      postureParts << (vault->isActiveVaultDeviceBound()
                           ? I18n::text(QStringLiteral("lang_password.posture_keyring_bound"))
                           : I18n::text(QStringLiteral("lang_password.posture_password_only")));
      postureParts << (vault->hasRecoveryKey(vault->activeVaultId())
                           ? I18n::text(QStringLiteral("lang_password.posture_recovery_ready"))
                           : I18n::text(QStringLiteral("lang_password.posture_recovery_missing")));
    }
    postureLabel->setText(postureParts.join(QStringLiteral(" • ")));

    const int vaultCount = vault ? vault->vaults().size() : 0;
    vaultSummaryLabel->setText(I18n::text(QStringLiteral("lang_password.vault_count_summary")).arg(vaultCount));

    const bool canManage = !privateWindow && hasVault && !locked;
    backup->setEnabled(canManage);
    restore->setEnabled(vaultPage_->canImportBackup());
  };

  retranslateSections_ = [this, privateWindow, autofillToggleTitle, autofillToggleDesc, autofillPolicyNote,
                          openVaultFromAutofill, autoLockLabel, autoLockCombo, lockNowBtn, genDesc,
                          genField, genCopyBtn, genRefreshBtn, lenLabel, about, backup, restore] {
    if (subtitle_) subtitle_->setText(I18n::text(QStringLiteral("lang_password.subtitle")));
    for (int i = 0; i < navigation_->count(); ++i) {
      if (auto *item = navigation_->item(i)) {
        const QString key = item->data(Qt::UserRole).toString();
        if (!key.isEmpty()) item->setText(I18n::text(key));
      }
    }
    autofillToggleTitle->setText(I18n::text(QStringLiteral("lang_password.autofill_toggle")));
    autofillToggleDesc->setText(I18n::text(QStringLiteral("lang_password.autofill_desc")));
    autofillPolicyNote->setText(I18n::text(privateWindow ? QStringLiteral("lang_password.autofill_private_note")
                                                         : QStringLiteral("lang_password.autofill_security_note")));
    openVaultFromAutofill->setText(I18n::text(QStringLiteral("lang_password.open_vault")));
    autoLockLabel->setText(I18n::text(QStringLiteral("lang_password.auto_lock_label")));
    {
      const QSignalBlocker blocker(autoLockCombo);
      autoLockCombo->setItemText(0, I18n::text(QStringLiteral("passwords.autolock_1m")));
      autoLockCombo->setItemText(1, I18n::text(QStringLiteral("passwords.autolock_5m")));
      autoLockCombo->setItemText(2, I18n::text(QStringLiteral("passwords.autolock_15m")));
      autoLockCombo->setItemText(3, I18n::text(QStringLiteral("passwords.autolock_30m")));
      autoLockCombo->setItemText(4, I18n::text(QStringLiteral("passwords.autolock_60m")));
    }
    lockNowBtn->setText(I18n::text(QStringLiteral("passwords.lock_now")));
    genDesc->setText(I18n::text(QStringLiteral("lang_password.generator_desc")));
    genField->setPlaceholderText(I18n::text(QStringLiteral("lang_password.generator_placeholder")));
    genCopyBtn->setText(I18n::text(QStringLiteral("common.copy")));
    genRefreshBtn->setText(I18n::text(QStringLiteral("lang_password.generate_password")));
    lenLabel->setText(I18n::text(QStringLiteral("lang_password.generator_length")));
    about->setText(I18n::text(QStringLiteral("lang_password.about")));
    backup->setText(I18n::text(QStringLiteral("passwords.backup")));
    restore->setText(I18n::text(QStringLiteral("passwords.import_backup")));
    if (syncState_) syncState_();
  };

  connect(vaultPage_, &PasswordManagerPage::backupAvailabilityChanged, this, [this] { if (syncState_) syncState_(); });
  if (vault) {
    connect(vault, &CredentialVaultManager::lockStateChanged, this, [this] { if (syncState_) syncState_(); });
    connect(vault, &CredentialVaultManager::changed, this, [this] { if (syncState_) syncState_(); });
  }
  connect(profile_, &BrowserProfileService::passwordAutofillChanged, this, [this] { if (syncState_) syncState_(); });
  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged,
          this, &LangPasswordPage::retranslateUi);

  connect(navigation_, &QListWidget::currentRowChanged, stack, &QStackedWidget::setCurrentIndex);
  connect(stack, &QStackedWidget::currentChanged, this, [this] { if (syncState_) syncState_(); });

  refreshAppearance();
  selectSection(Section::Vault);
  if (syncState_) syncState_();
}

void LangPasswordPage::selectSection(Section section) {
  navigation_->setCurrentRow(static_cast<int>(section));
}

void LangPasswordPage::refreshAppearance() {
  const bool isLight = dalinira::layout::applicationUsesLightTheme();
  const auto theme = dalinira::theme::resolveActiveTheme(isLight);
  const QString accentHex = theme.accent.name(QColor::HexRgb);
  const QString softBgHex = theme.accentSoftBg.name(QColor::HexRgb);
  const QString softTextHex = theme.accentSoftText.name(QColor::HexRgb);
  const QString focusHex = theme.accentFocus.name(QColor::HexRgb);

  if (isLight) {
    setStyleSheet(QStringLiteral(R"CSS(
      #lang-password-page, #lang-password-panel, #lang-password-scroll, #lang-password-scroll > QWidget > QWidget { background: #f7f9fc; color: #17212b; }
      #lang-password-header { background: #ffffff; border-bottom: 1px solid #d8e0e9; }
      #lang-password-title { color: #17212b; font-size: 22px; font-weight: 700; }
      #lang-password-subtitle { color: #526274; font-size: 13px; }
      #lang-password-navigation { background: #ffffff; border: 0; border-right: 1px solid #d8e0e9; color: #465769; font-size: 13px; outline: 0; padding: 12px 8px; }
      #lang-password-navigation::item { min-height: 38px; padding-left: 10px; border-radius: 10px; margin-bottom: 4px; border: 1px solid transparent; }
      #lang-password-navigation::item:hover { background: #edf2f7; color: #17212b; }
      #lang-password-navigation::item:selected { background: %2; color: %3; border: 1px solid %1; font-weight: 600; }
      QFrame[langPasswordCard="true"] { background: #ffffff; border: 1px solid #d6dee8; border-radius: 12px; }
      #lang-password-card-heading { color: #17212b; font-size: 15px; font-weight: 650; }
      #lang-password-row-title { color: #17212b; font-size: 14px; font-weight: 550; }
      #lang-password-row-desc { color: #526274; font-size: 12px; }
      #lang-password-ok { color: #1a7f37; font-size: 12px; font-weight: 600; }
      QPushButton[langPasswordAction="true"] { background: #e8eef5; color: #17212b; border: 1px solid #c2ceda; border-radius: 7px; padding: 7px 14px; font-weight: 550; }
      QPushButton[langPasswordAction="true"]:hover { background: #dce6f0; border-color: %4; }
      QPushButton[langPasswordAction="true"]:disabled { color: #7a8b9c; background: #eef2f6; }
      #lang-password-panel QLineEdit, #lang-password-panel QComboBox, #lang-password-panel QSpinBox { background: #f4f7fa; color: #17212b; border: 1px solid #c7d1dc; border-radius: 7px; padding: 5px 10px; }
      #lang-password-panel QLineEdit:focus, #lang-password-panel QComboBox:focus, #lang-password-panel QSpinBox:focus { border-color: %4; background: #ffffff; }
      #lang-password-panel QCheckBox { color: #17212b; }
    )CSS").arg(accentHex, softBgHex, softTextHex, focusHex));
  } else {
    setStyleSheet(QStringLiteral(R"CSS(
      #lang-password-page, #lang-password-panel, #lang-password-scroll, #lang-password-scroll > QWidget > QWidget { background: #121820; color: #e8eef6; }
      #lang-password-header { background: #171e27; border-bottom: 1px solid #2a3542; }
      #lang-password-title { color: #f3f7fc; font-size: 22px; font-weight: 700; }
      #lang-password-subtitle { color: #98a8b9; font-size: 13px; }
      #lang-password-navigation { background: #171e27; border: 0; border-right: 1px solid #2a3542; color: #bdc9d7; font-size: 13px; outline: 0; padding: 12px 8px; }
      #lang-password-navigation::item { min-height: 38px; padding-left: 10px; border-radius: 10px; margin-bottom: 4px; border: 1px solid transparent; }
      #lang-password-navigation::item:hover { background: #222d39; color: #e7eef7; }
      #lang-password-navigation::item:selected { background: %2; color: %3; border: 1px solid %1; font-weight: 600; }
      QFrame[langPasswordCard="true"] { background: #1a222c; border: 1px solid #2e3b49; border-radius: 12px; }
      #lang-password-card-heading { color: #f2f6fb; font-size: 15px; font-weight: 650; }
      #lang-password-row-title { color: #e7edf5; font-size: 14px; font-weight: 550; }
      #lang-password-row-desc { color: #91a1b2; font-size: 12px; }
      #lang-password-ok { color: #81c995; font-size: 12px; font-weight: 600; }
      QPushButton[langPasswordAction="true"] { background: #232b36; color: #edf5fc; border: 1px solid #3c4756; border-radius: 7px; padding: 7px 14px; font-weight: 550; }
      QPushButton[langPasswordAction="true"]:hover { background: #2c3644; border-color: %4; }
      QPushButton[langPasswordAction="true"]:disabled { color: #7b8e9f; background: #1c242e; }
      #lang-password-panel QLineEdit, #lang-password-panel QComboBox, #lang-password-panel QSpinBox { background: #111820; color: #e6edf5; border: 1px solid #3a4958; border-radius: 7px; padding: 5px 10px; }
      #lang-password-panel QLineEdit:focus, #lang-password-panel QComboBox:focus, #lang-password-panel QSpinBox:focus { border-color: %4; }
      #lang-password-panel QCheckBox { color: #e7edf5; }
    )CSS").arg(accentHex, softBgHex, softTextHex, focusHex));
  }
}

void LangPasswordPage::retranslateUi() {
  dalinira::i18n::retranslateWidgetTree(this);
  if (retranslateSections_) retranslateSections_();
}
