#include "lang_password_popup.h"
#include "credential_vault_manager.h"
#include "vault_unlock_dialog.h"
#include "i18n/i18n.h"

#include <QApplication>
#include <QEvent>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace {

constexpr int kPopupWidth = 368;
constexpr int kSecretTtlMs = 45000;

QPixmap scaledSitePixmap(const QIcon &icon, const QString &host, int px = 32) {
  if (!icon.isNull()) {
    QPixmap pm = icon.pixmap(64, 64);
    if (pm.isNull()) pm = icon.pixmap(px, px);
    if (!pm.isNull()) {
      return pm.scaled(px, px, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
  }
  QPixmap fallback(px, px);
  fallback.fill(Qt::transparent);
  QPainter p(&fallback);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(Qt::NoPen);
  p.setBrush(QColor(QStringLiteral("#1d4ed8")));
  p.drawEllipse(QRectF(2, 2, px - 4, px - 4));
  QFont f = p.font();
  f.setBold(true);
  f.setPixelSize(px >= 30 ? 13 : 12);
  p.setFont(f);
  p.setPen(Qt::white);
  const QString letter = host.isEmpty() ? QStringLiteral("L") : host.left(1).toUpper();
  p.drawText(fallback.rect(), Qt::AlignCenter, letter);
  return fallback;
}

QString displayHost(const QString &origin) {
  QString host = QUrl(origin).host();
  if (host.startsWith(QLatin1String("www."), Qt::CaseInsensitive)) host.remove(0, 4);
  return host.isEmpty() ? origin : host;
}

// Masked identities come from the shared vault helper so every password UI
// (popup rows, save prompt, account chooser) masks the same way.
QString maskIdentity(const QString &value) { return CredentialVaultManager::maskIdentity(value); }

}  // namespace

LangPasswordPopup::LangPasswordPopup(CredentialVaultManager *vault, QWidget *parentWindow)
    : QFrame(parentWindow, Qt::ToolTip | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint),
      vault_(vault),
      parentWindow_(parentWindow) {
  setObjectName(QStringLiteral("lang-password-popup"));
  setAttribute(Qt::WA_ShowWithoutActivating, true);
  setFixedWidth(kPopupWidth);
  setStyleSheet(QStringLiteral(R"(
    #lang-password-popup {
      background: #101723;
      border: 1px solid #2b3c54;
      border-radius: 14px;
      color: #eef4ff;
    }
    #lang-password-popup QLabel { color: #cbd5e1; background: transparent; }
    #lang-password-popup QFrame#lp-divider { background: #1f2e42; max-height: 1px; min-height: 1px; border: 0; }
    #lang-password-popup QFrame#lp-account-row {
      background: #141f30;
      border: 1px solid #233349;
      border-radius: 10px;
    }
    #lang-password-popup QFrame#lp-account-row:hover {
      background: #19283e;
      border-color: #365070;
    }
    #lang-password-popup QPushButton {
      border: 0;
      border-radius: 9px;
      background: #16b8e7;
      color: #00131b;
      font-weight: 700;
      font-size: 12px;
      min-height: 32px;
      padding: 0 12px;
    }
    #lang-password-popup QPushButton:hover { background: #3ecbf1; }
    #lang-password-popup QPushButton:pressed { background: #0891b2; }
    #lang-password-popup QPushButton[ghost="true"] {
      background: #1d2a3d;
      color: #e2ecf8;
      border: 1px solid #2d4059;
    }
    #lang-password-popup QPushButton[ghost="true"]:hover { background: #263852; border-color: #466284; }
    #lang-password-popup QPushButton[chip="true"] {
      background: #131e2e;
      color: #b6c6d9;
      border: 1px solid #26374e;
      border-radius: 12px;
      min-height: 24px;
      max-height: 24px;
      padding: 0 9px;
      font-size: 11px;
      font-weight: 600;
    }
    #lang-password-popup QPushButton[chip="true"]:hover { background: #1c2c42; color: #ffffff; }
    #lang-password-popup QPushButton[chip="true"][active="true"] {
      background: #0d3b52;
      border-color: #16b8e7;
      color: #7dd3fc;
    }
    #lang-password-popup QPushButton[chipAdd="true"] {
      background: transparent;
      color: #7dd3fc;
      border: 1px dashed #2e4c6b;
      border-radius: 12px;
      min-height: 24px;
      max-height: 24px;
      padding: 0 9px;
      font-size: 11px;
      font-weight: 600;
    }
    #lang-password-popup QPushButton[chipAdd="true"]:hover { background: #13283d; border-color: #38bdf8; }
    #lang-password-popup QToolButton#lp-close {
      background: transparent;
      border: 0;
      color: #94a3b8;
      font-size: 14px;
      font-weight: 700;
      min-width: 24px;
      max-width: 24px;
      min-height: 24px;
      max-height: 24px;
      border-radius: 12px;
    }
    #lang-password-popup QToolButton#lp-close:hover { background: #1e2d42; color: #ffffff; }
  )"));

  rootLayout_ = new QVBoxLayout(this);
  rootLayout_->setContentsMargins(0, 0, 0, 0);
  rootLayout_->setSpacing(0);

  secretExpiryTimer_.setSingleShot(true);
  connect(&secretExpiryTimer_, &QTimer::timeout, this, [this] {
    if (mode_ == Mode::SavePrompt && !suppressDismissDuringModal_) {
      dismiss();
    }
  });
}

LangPasswordPopup::~LangPasswordPopup() {
  removeDismissFilter();
  clearPendingSecret();
}

void LangPasswordPopup::clearPendingSecret() {
  secretExpiryTimer_.stop();
  pendingSecret_.wipe();
  hasPendingSecret_ = false;
  selectedCategory_.clear();
}

void LangPasswordPopup::dismiss() {
  hide();
  clearPendingSecret();
}

void LangPasswordPopup::updateSiteIcon(const QString &origin, const QIcon &icon) {
  if (icon.isNull() || origin.isEmpty()) return;
  if (currentOrigin_.compare(origin, Qt::CaseInsensitive) != 0) return;
  siteIcon_ = icon;
  if (siteIconLabel_) {
    const int px = siteIconLabel_->width() > 0 ? siteIconLabel_->width() : 32;
    siteIconLabel_->setPixmap(scaledSitePixmap(siteIcon_, displayHost(currentOrigin_), px));
  }
}

void LangPasswordPopup::hideEvent(QHideEvent *event) {
  QFrame::hideEvent(event);
  removeDismissFilter();
  if (!suppressDismissDuringModal_) {
    clearPendingSecret();
  }
}

void LangPasswordPopup::installDismissFilter() {
  if (!dismissFilterInstalled_ && qApp) {
    qApp->installEventFilter(this);
    dismissFilterInstalled_ = true;
  }
}

void LangPasswordPopup::removeDismissFilter() {
  if (dismissFilterInstalled_ && qApp) {
    qApp->removeEventFilter(this);
    dismissFilterInstalled_ = false;
  }
}

bool LangPasswordPopup::eventFilter(QObject *watched, QEvent *event) {
  if (!isVisible() || suppressDismissDuringModal_) return false;
  if (event->type() == QEvent::KeyPress) {
    auto *ke = static_cast<QKeyEvent *>(event);
    if (ke->key() == Qt::Key_Escape) {
      dismiss();
      return true;
    }
  } else if (event->type() == QEvent::MouseButtonPress) {
    auto *me = static_cast<QMouseEvent *>(event);
    const QPoint globalPos = me->globalPosition().toPoint();
    const bool insidePopup = rect().contains(mapFromGlobal(globalPos));
    const bool insideAnchor = anchor_ && anchor_->isVisible() &&
                              anchor_->rect().contains(anchor_->mapFromGlobal(globalPos));
    if (!insidePopup && !insideAnchor) {
      dismiss();
    }
  } else if (watched == parentWindow_ &&
             (event->type() == QEvent::Move || event->type() == QEvent::Resize ||
              event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Hide)) {
    dismiss();
  }
  return false;
}

void LangPasswordPopup::positionAndShow(QWidget *anchor) {
  anchor_ = anchor;
  if (layout()) layout()->activate();
  const int targetHeight = std::clamp(sizeHint().height(), 140, 480);
  resize(kPopupWidth, targetHeight);
  QPoint below;
  if (anchor && anchor->isVisible()) {
    below = anchor->mapToGlobal(QPoint(anchor->width() - width(), anchor->height() + 6));
  } else if (parentWindow_) {
    below = parentWindow_->mapToGlobal(QPoint(parentWindow_->width() - width() - 16, 68));
  }
  const QScreen *scr = anchor ? anchor->screen() : (parentWindow_ ? parentWindow_->screen() : nullptr);
  if (scr) {
    const QRect avail = scr->availableGeometry();
    below.setX(std::clamp(below.x(), avail.left(), std::max(avail.left(), avail.right() - width() + 1)));
    below.setY(std::clamp(below.y(), avail.top(), std::max(avail.top(), avail.bottom() - height() + 1)));
  }
  move(below);
  show();
  raise();
  installDismissFilter();
}

void LangPasswordPopup::showQuickAutofill(QWidget *anchor, const QUrl &pageUrl, const QIcon &siteIcon,
                                          bool hasLoginForm, bool hasSavedForOrigin) {
  clearPendingSecret();
  mode_ = Mode::QuickAutofill;
  currentUrl_ = pageUrl;
  currentOrigin_ = CredentialVaultManager::canonicalHttpsOrigin(pageUrl);
  siteIcon_ = siteIcon;
  hasLoginForm_ = hasLoginForm;
  hasSavedForOrigin_ = hasSavedForOrigin;
  rebuildUi();
  positionAndShow(anchor);
}

void LangPasswordPopup::showSavePrompt(QWidget *anchor, const QString &origin, const QString &username,
                                       const QString &password, const QIcon &siteIcon) {
  // Requirement 1: Never offer or allow saving if no vault has been created!
  if (!vault_ || !vault_->exists()) return;
  const QString canonical = CredentialVaultManager::canonicalHttpsOrigin(QUrl(origin));
  if (canonical.isEmpty() || username.trimmed().isEmpty() || password.isEmpty()) return;

  clearPendingSecret();
  mode_ = Mode::SavePrompt;
  currentOrigin_ = canonical;
  currentUrl_ = QUrl(canonical);
  siteIcon_ = siteIcon;
  pendingSecret_ = CredentialSecret{canonical, username.trimmed(), password, {}, {}};
  hasPendingSecret_ = true;

  // Preserve existing category when updating an already saved credential.
  if (!vault_->isLocked()) {
    for (const CredentialMetadata &meta : vault_->forOrigin(currentUrl_)) {
      if (meta.username.compare(pendingSecret_.username, Qt::CaseInsensitive) == 0 && !meta.category.isEmpty()) {
        selectedCategory_ = meta.category;
        break;
      }
    }
  }

  rebuildUi();
  secretExpiryTimer_.start(kSecretTtlMs);
  positionAndShow(anchor);
}

void LangPasswordPopup::rebuildUi() {
  siteIconLabel_ = nullptr;
  if (content_) {
    rootLayout_->removeWidget(content_);
    content_->hide();
    content_->deleteLater();
    content_ = nullptr;
  }

  content_ = new QWidget(this);
  content_->setObjectName(QStringLiteral("lp-content"));
  content_->setStyleSheet(QStringLiteral("QWidget#lp-content { background: transparent; }"));
  auto *layout = new QVBoxLayout(content_);
  layout->setContentsMargins(14, 14, 14, 14);
  layout->setSpacing(10);
  rootLayout_->addWidget(content_);

  const bool hasVault = vault_ && vault_->exists();
  const bool isLocked = !hasVault || vault_->isLocked();
  const QString host = displayHost(currentOrigin_);

  // Header row: Brand + Status badge + Close
  auto *header = new QHBoxLayout;
  header->setContentsMargins(0, 0, 0, 0);
  header->setSpacing(8);
  auto *brandLabel = new QLabel(QStringLiteral("Lang Password"), content_);
  brandLabel->setStyleSheet(QStringLiteral("font-size: 14px; font-weight: 700; color: #f1f6ff;"));
  header->addWidget(brandLabel);

  auto *statusBadge = new QLabel(content_);
  statusBadge->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
  if (!hasVault) {
    statusBadge->setText(I18n::text(QStringLiteral("passwords.popup_status_no_vault")));
    statusBadge->setStyleSheet(QStringLiteral(
        "background: rgba(148,163,184,0.18); color: #cbd5e1; border-radius: 9px; "
        "padding: 2px 9px; font-size: 11px; font-weight: 600;"));
  } else if (isLocked) {
    statusBadge->setText(I18n::text(QStringLiteral("passwords.popup_status_locked")));
    statusBadge->setStyleSheet(QStringLiteral(
        "background: rgba(245,158,11,0.22); color: #fcd34d; border-radius: 9px; "
        "padding: 2px 9px; font-size: 11px; font-weight: 600;"));
  } else {
    statusBadge->setText(I18n::text(QStringLiteral("passwords.popup_status_unlocked")));
    statusBadge->setStyleSheet(QStringLiteral(
        "background: rgba(16,185,129,0.22); color: #6ee7b7; border-radius: 9px; "
        "padding: 2px 9px; font-size: 11px; font-weight: 600;"));
  }
  header->addWidget(statusBadge);
  header->addStretch();

  auto *closeBtn = new QToolButton(content_);
  closeBtn->setObjectName(QStringLiteral("lp-close"));
  closeBtn->setText(QStringLiteral("×"));
  closeBtn->setCursor(Qt::PointingHandCursor);
  connect(closeBtn, &QToolButton::clicked, this, &LangPasswordPopup::dismiss);
  header->addWidget(closeBtn);
  layout->addLayout(header);

  auto *div1 = new QFrame(content_);
  div1->setObjectName(QStringLiteral("lp-divider"));
  layout->addWidget(div1);

  if (mode_ == Mode::SavePrompt && hasPendingSecret_) {
    // Check if this is an update to an existing unlocked entry
    bool isUpdate = false;
    if (!isLocked) {
      for (const CredentialMetadata &meta : vault_->forOrigin(currentUrl_)) {
        if (meta.username.compare(pendingSecret_.username, Qt::CaseInsensitive) == 0) {
          isUpdate = true;
          break;
        }
      }
    }

    auto *promptTitle = new QLabel(
        I18n::text(isUpdate ? QStringLiteral("passwords.popup_update_title")
                            : QStringLiteral("passwords.popup_save_title")),
        content_);
    promptTitle->setStyleSheet(QStringLiteral("font-size: 13px; font-weight: 700; color: #e2ecf8;"));
    layout->addWidget(promptTitle);

    // Site & credential preview card
    auto *siteCard = new QFrame(content_);
    siteCard->setObjectName(QStringLiteral("lp-account-row"));
    auto *siteRow = new QHBoxLayout(siteCard);
    siteRow->setContentsMargins(10, 9, 10, 9);
    siteRow->setSpacing(10);
    auto *iconLbl = new QLabel(siteCard);
    iconLbl->setFixedSize(32, 32);
    iconLbl->setAlignment(Qt::AlignCenter);
    iconLbl->setPixmap(scaledSitePixmap(siteIcon_, host, 32));
    siteIconLabel_ = iconLbl;
    siteRow->addWidget(iconLbl);

    auto *infoCol = new QVBoxLayout;
    infoCol->setContentsMargins(0, 0, 0, 0);
    infoCol->setSpacing(2);
    auto *hostLbl = new QLabel(host, siteCard);
    hostLbl->setStyleSheet(QStringLiteral("font-weight: 700; color: #f8fafc; font-size: 13px;"));
    auto *userLbl = new QLabel(maskIdentity(pendingSecret_.username), siteCard);
    userLbl->setObjectName(QStringLiteral("lp-masked-username"));
    userLbl->setToolTip(I18n::text(QStringLiteral("passwords.popup_identity_masked")));
    userLbl->setStyleSheet(QStringLiteral("color: #93c5fd; font-size: 12px;"));
    auto *passLbl = new QLabel(QString(std::clamp(int(pendingSecret_.password.size()), 8, 16), QChar(0x2022)), siteCard);
    passLbl->setStyleSheet(QStringLiteral("color: #64748b; font-size: 11px; letter-spacing: 2px;"));
    infoCol->addWidget(hostLbl);
    infoCol->addWidget(userLbl);
    infoCol->addWidget(passLbl);
    siteRow->addLayout(infoCol, 1);
    layout->addWidget(siteCard);

    // Category selector pills (works cleanly on Wayland without nested grabs!)
    auto *catLabel = new QLabel(I18n::text(QStringLiteral("passwords.category")), content_);
    catLabel->setStyleSheet(QStringLiteral("font-size: 11px; font-weight: 600; color: #94a3b8;"));
    layout->addWidget(catLabel);

    auto *catScroll = new QScrollArea(content_);
    catScroll->setWidgetResizable(true);
    catScroll->setFrameShape(QFrame::NoFrame);
    catScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    catScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    catScroll->setFixedHeight(32);
    catScroll->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; }"));
    auto *catRowWidget = new QWidget(catScroll);
    catRowWidget->setStyleSheet(QStringLiteral("background: transparent;"));
    auto *catRow = new QHBoxLayout(catRowWidget);
    catRow->setContentsMargins(0, 2, 0, 2);
    catRow->setSpacing(5);

    auto addChip = [&](const QString &text, const QString &catValue) {
      auto *chip = new QPushButton(text, catRowWidget);
      chip->setProperty("chip", true);
      chip->setProperty("active", selectedCategory_.compare(catValue, Qt::CaseInsensitive) == 0);
      chip->setCursor(Qt::PointingHandCursor);
      connect(chip, &QPushButton::clicked, this, [this, catValue] {
        selectedCategory_ = catValue;
        rebuildUi();
        if (isVisible()) positionAndShow(anchor_);
      });
      catRow->addWidget(chip);
    };
    addChip(I18n::text(QStringLiteral("passwords.category_uncategorized")), {});
    const QStringList existingCats = vault_ ? vault_->categories() : QStringList{};
    for (const QString &cat : existingCats) {
      addChip(cat, cat);
    }
    if (!selectedCategory_.isEmpty() && !existingCats.contains(selectedCategory_, Qt::CaseInsensitive)) {
      addChip(selectedCategory_, selectedCategory_);
    }
    auto *addCatBtn = new QPushButton(QStringLiteral("+ %1").arg(I18n::text(QStringLiteral("passwords.category_new"))), catRowWidget);
    addCatBtn->setProperty("chipAdd", true);
    addCatBtn->setCursor(Qt::PointingHandCursor);
    connect(addCatBtn, &QPushButton::clicked, this, &LangPasswordPopup::handleAddCategoryForSave);
    catRow->addWidget(addCatBtn);
    catRow->addStretch();
    catScroll->setWidget(catRowWidget);
    layout->addWidget(catScroll);

    if (isLocked) {
      auto *lockedNote = new QLabel(I18n::text(QStringLiteral("passwords.popup_save_locked_hint")), content_);
      lockedNote->setWordWrap(true);
      lockedNote->setStyleSheet(QStringLiteral("color: #fbbf24; font-size: 11px;"));
      layout->addWidget(lockedNote);
    }

    auto *actions = new QHBoxLayout;
    actions->setContentsMargins(0, 2, 0, 0);
    actions->setSpacing(8);
    auto *notNowBtn = new QPushButton(I18n::text(QStringLiteral("passwords.popup_not_now")), content_);
    notNowBtn->setProperty("ghost", true);
    notNowBtn->setCursor(Qt::PointingHandCursor);
    connect(notNowBtn, &QPushButton::clicked, this, &LangPasswordPopup::dismiss);

    const QString saveLabel = isLocked
        ? I18n::text(QStringLiteral("passwords.popup_unlock_and_save"))
        : I18n::text(isUpdate ? QStringLiteral("passwords.popup_update_btn")
                              : QStringLiteral("passwords.popup_save_btn"));
    auto *saveBtn = new QPushButton(saveLabel, content_);
    saveBtn->setObjectName(QStringLiteral("lp-save-primary"));
    saveBtn->setCursor(Qt::PointingHandCursor);
    connect(saveBtn, &QPushButton::clicked, this, &LangPasswordPopup::handleSaveAction);
    actions->addWidget(notNowBtn);
    actions->addWidget(saveBtn, 1);
    layout->addLayout(actions);
    return;
  }

  // Quick Autofill / Vault Status mode
  if (!hasVault) {
    auto *hint = new QLabel(I18n::text(QStringLiteral("passwords.popup_no_vault")), content_);
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 12px;"));
    layout->addWidget(hint);

    auto *createBtn = new QPushButton(I18n::text(QStringLiteral("passwords.popup_create_vault")), content_);
    createBtn->setCursor(Qt::PointingHandCursor);
    connect(createBtn, &QPushButton::clicked, this, [this] {
      dismiss();
      emit createVaultRequested();
    });
    layout->addWidget(createBtn);
    return;
  }

  if (!currentOrigin_.isEmpty()) {
    auto *siteHeader = new QHBoxLayout;
    siteHeader->setContentsMargins(0, 0, 0, 0);
    siteHeader->setSpacing(10);
    auto *iconLbl = new QLabel(content_);
    iconLbl->setFixedSize(28, 28);
    iconLbl->setAlignment(Qt::AlignCenter);
    iconLbl->setPixmap(scaledSitePixmap(siteIcon_, host, 28));
    siteIconLabel_ = iconLbl;
    siteHeader->addWidget(iconLbl);
    auto *siteTitle = new QLabel(host, content_);
    siteTitle->setStyleSheet(QStringLiteral("font-size: 13px; font-weight: 700; color: #f8fafc;"));
    siteHeader->addWidget(siteTitle, 1);
    layout->addLayout(siteHeader);
  }

  if (!hasSavedForOrigin_) {
    // Requirement 3: Never show "Unlock and Fill" or "Fill" for sites with no saved logins.
    auto *emptyLbl = new QLabel(I18n::text(QStringLiteral("passwords.popup_no_site_logins")), content_);
    emptyLbl->setWordWrap(true);
    emptyLbl->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 12px;"));
    layout->addWidget(emptyLbl);
  } else if (!hasLoginForm_) {
    // Requirement 6: Already logged in / no login form on page — never show Fill/Unlock & Fill.
    auto *noFormLbl = new QLabel(I18n::text(QStringLiteral("passwords.popup_no_login_form")), content_);
    noFormLbl->setWordWrap(true);
    noFormLbl->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 12px;"));
    layout->addWidget(noFormLbl);
  } else if (isLocked) {
    auto *lockedHint = new QLabel(I18n::text(QStringLiteral("passwords.popup_locked_hint")), content_);
    lockedHint->setWordWrap(true);
    lockedHint->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 12px;"));
    layout->addWidget(lockedHint);

    if (!currentOrigin_.isEmpty()) {
      auto *unlockFillBtn = new QPushButton(I18n::text(QStringLiteral("passwords.popup_unlock_and_fill")), content_);
      unlockFillBtn->setObjectName(QStringLiteral("lp-unlock-and-fill"));
      unlockFillBtn->setCursor(Qt::PointingHandCursor);
      connect(unlockFillBtn, &QPushButton::clicked, this, [this] {
        dismiss();
        emit unlockAndFillRequested();
      });
      layout->addWidget(unlockFillBtn);
    }
  } else if (!currentOrigin_.isEmpty()) {
    const QVector<CredentialMetadata> matches = vault_->forOrigin(currentUrl_);
    if (matches.isEmpty()) {
      auto *emptyLbl = new QLabel(I18n::text(QStringLiteral("passwords.popup_no_site_logins")), content_);
      emptyLbl->setWordWrap(true);
      emptyLbl->setStyleSheet(QStringLiteral("color: #94a3b8; font-size: 12px;"));
      layout->addWidget(emptyLbl);
    } else {
      auto *matchTitle = new QLabel(I18n::text(QStringLiteral("passwords.popup_autofill_title")), content_);
      matchTitle->setStyleSheet(QStringLiteral("font-size: 11px; font-weight: 600; color: #7dd3fc;"));
      layout->addWidget(matchTitle);

      const int shownCount = std::min<int>(matches.size(), 5);
      for (int i = 0; i < shownCount; ++i) {
        const CredentialMetadata &meta = matches.at(i);
        auto *row = new QFrame(content_);
        row->setObjectName(QStringLiteral("lp-account-row"));
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(10, 7, 8, 7);
        rowLayout->setSpacing(8);

        auto *col = new QVBoxLayout;
        col->setContentsMargins(0, 0, 0, 0);
        col->setSpacing(2);
        auto *userLbl = new QLabel(maskIdentity(meta.username), row);
        userLbl->setObjectName(QStringLiteral("lp-masked-username"));
        userLbl->setToolTip(I18n::text(QStringLiteral("passwords.popup_identity_masked")));
        userLbl->setStyleSheet(QStringLiteral("font-weight: 600; color: #f1f5f9; font-size: 12px;"));
        col->addWidget(userLbl);
        if (!meta.category.isEmpty()) {
          auto *catLbl = new QLabel(meta.category, row);
          catLbl->setStyleSheet(QStringLiteral("color: #7dd3fc; font-size: 10px; font-weight: 600;"));
          col->addWidget(catLbl);
        }
        rowLayout->addLayout(col, 1);

        auto *fillBtn = new QPushButton(I18n::text(QStringLiteral("passwords.popup_fill_btn")), row);
        fillBtn->setCursor(Qt::PointingHandCursor);
        fillBtn->setFixedHeight(28);
        connect(fillBtn, &QPushButton::clicked, this, [this, id = meta.id] {
          dismiss();
          emit fillRecordRequested(id);
        });
        rowLayout->addWidget(fillBtn);
        layout->addWidget(row);
      }
    }
  }

  auto *div2 = new QFrame(content_);
  div2->setObjectName(QStringLiteral("lp-divider"));
  layout->addWidget(div2);

  auto *footer = new QHBoxLayout;
  footer->setContentsMargins(0, 0, 0, 0);
  footer->setSpacing(8);
  auto *openBtn = new QPushButton(I18n::text(QStringLiteral("passwords.popup_open_manager")), content_);
  openBtn->setProperty("ghost", true);
  openBtn->setCursor(Qt::PointingHandCursor);
  connect(openBtn, &QPushButton::clicked, this, [this] {
    dismiss();
    emit openManagerRequested();
  });
  footer->addWidget(openBtn, 1);

  if (!isLocked) {
    auto *lockBtn = new QPushButton(I18n::text(QStringLiteral("passwords.lock")), content_);
    lockBtn->setProperty("ghost", true);
    lockBtn->setCursor(Qt::PointingHandCursor);
    connect(lockBtn, &QPushButton::clicked, this, [this] {
      if (vault_) vault_->lock();
      dismiss();
    });
    footer->addWidget(lockBtn);
  }
  layout->addLayout(footer);
}

void LangPasswordPopup::handleAddCategoryForSave() {
  suppressDismissDuringModal_ = true;
  hide();
  bool ok = false;
  const QString name = QInputDialog::getText(
      parentWindow_, I18n::text(QStringLiteral("passwords.category_new")),
      I18n::text(QStringLiteral("passwords.category_new_prompt")),
      QLineEdit::Normal, {}, &ok).trimmed();
  suppressDismissDuringModal_ = false;
  if (ok && !name.isEmpty()) {
    selectedCategory_ = name;
    if (vault_ && vault_->exists()) vault_->addCategory(name);
  }
  if (hasPendingSecret_) {
    rebuildUi();
    positionAndShow(anchor_);
  }
}

void LangPasswordPopup::handleSaveAction() {
  if (!vault_ || !vault_->exists() || !hasPendingSecret_) {
    dismiss();
    return;
  }

  // Copy pending secret cleanly and keep in RAM only during the unlock dialog if needed.
  CredentialSecret toSave = pendingSecret_;
  toSave.category = selectedCategory_;
  const QString origin = currentOrigin_;
  const QIcon icon = siteIcon_;

  if (vault_->isLocked()) {
    suppressDismissDuringModal_ = true;
    hide();
    VaultUnlockDialog unlock(vault_, origin, parentWindow_, VaultUnlockDialog::Purpose::Unlock);
    const int res = unlock.exec();
    suppressDismissDuringModal_ = false;
    if (res != QDialog::Accepted || vault_->isLocked()) {
      toSave.wipe();
      clearPendingSecret();
      return;
    }
  }

  bool updated = false;
  const bool saved = vault_->save(toSave, &updated);
  toSave.wipe();
  dismiss();
  if (saved) {
    emit credentialSaved(origin, icon);
  }
}

// =============================================================================
// LangPasswordInlineKey — theme-adaptive inline key overlay inside login inputs
// =============================================================================

LangPasswordInlineKey::LangPasswordInlineKey(QWidget *parentWindow)
    : QWidget(parentWindow, Qt::ToolTip | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint),
      parentWindow_(parentWindow) {
  setObjectName(QStringLiteral("lang-password-inline-key"));
  setAttribute(Qt::WA_TranslucentBackground, true);
  setAttribute(Qt::WA_ShowWithoutActivating, true);
  setMouseTracking(true);
  setCursor(Qt::PointingHandCursor);
  setFixedSize(28, 28);
}

LangPasswordInlineKey::~LangPasswordInlineKey() {
  removeFilter();
}

void LangPasswordInlineKey::showAtInput(const QPoint &globalRightCenter, int fieldHeight,
                                        const QString &origin, bool vaultLocked) {
  origin_ = origin;
  vaultLocked_ = vaultLocked;
  const int badgeSize = (fieldHeight > 0 && fieldHeight < 30) ? 24 : 28;
  setFixedSize(badgeSize, badgeSize);
  setToolTip(I18n::text(vaultLocked_ ? QStringLiteral("passwords.inline_key_unlock_fill")
                                     : QStringLiteral("passwords.inline_key_fill")));

  QPoint pos(globalRightCenter.x() - badgeSize - 6, globalRightCenter.y() - badgeSize / 2);
  if (const QScreen *scr = parentWindow_ ? parentWindow_->screen() : QGuiApplication::primaryScreen()) {
    const QRect avail = scr->availableGeometry();
    pos.setX(std::clamp(pos.x(), avail.left(), std::max(avail.left(), avail.right() - badgeSize + 1)));
    pos.setY(std::clamp(pos.y(), avail.top(), std::max(avail.top(), avail.bottom() - badgeSize + 1)));
  }
  move(pos);
  show();
  raise();
  update();
  installFilter();
}

void LangPasswordInlineKey::dismiss() {
  hide();
  origin_.clear();
  hovered_ = false;
}

void LangPasswordInlineKey::hideEvent(QHideEvent *event) {
  QWidget::hideEvent(event);
  removeFilter();
  hovered_ = false;
}

void LangPasswordInlineKey::enterEvent(QEnterEvent *event) {
  QWidget::enterEvent(event);
  hovered_ = true;
  update();
}

void LangPasswordInlineKey::leaveEvent(QEvent *event) {
  QWidget::leaveEvent(event);
  hovered_ = false;
  update();
}

void LangPasswordInlineKey::mousePressEvent(QMouseEvent *event) {
  if (event && event->button() == Qt::LeftButton) {
    event->accept();
    dismiss();
    emit triggered();
    return;
  }
  QWidget::mousePressEvent(event);
}

void LangPasswordInlineKey::installFilter() {
  if (!filterInstalled_ && qApp) {
    qApp->installEventFilter(this);
    filterInstalled_ = true;
  }
}

void LangPasswordInlineKey::removeFilter() {
  if (filterInstalled_ && qApp) {
    qApp->removeEventFilter(this);
    filterInstalled_ = false;
  }
}

bool LangPasswordInlineKey::eventFilter(QObject *watched, QEvent *event) {
  if (!isVisible()) return false;
  if (event->type() == QEvent::KeyPress) {
    auto *ke = static_cast<QKeyEvent *>(event);
    if (ke->key() == Qt::Key_Escape) {
      dismiss();
      return false;
    }
  } else if (watched == parentWindow_ &&
             (event->type() == QEvent::Move || event->type() == QEvent::Resize ||
              event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Hide)) {
    dismiss();
  }
  return false;
}

void LangPasswordInlineKey::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);

  const qreal s = qMin(width(), height());
  const QRectF outer(1.0, 1.0, s - 2.0, s - 2.0);
  const QRectF inner = outer.adjusted(1.2, 1.2, -1.2, -1.2);
  const qreal r = inner.height() * 0.36;

  // Dual-contrast halo so the DaliNira key stands out sharply on both
  // bright white pages (Facebook/eBay) and pitch-dark themes (GitHub Dark).
  p.setPen(QPen(QColor(255, 255, 255, hovered_ ? 160 : 120), 1.2));
  p.setBrush(Qt::NoBrush);
  p.drawRoundedRect(outer, r + 1.0, r + 1.0);

  // DaliNira cyber-navy body + vibrant cyan accent border.
  const QColor bg = hovered_ ? QColor(QStringLiteral("#132844")) : QColor(QStringLiteral("#0b1628"));
  const QColor border = hovered_ ? QColor(QStringLiteral("#38bdf8")) : QColor(QStringLiteral("#16b8e7"));
  p.setPen(QPen(border, 1.5));
  p.setBrush(bg);
  p.drawRoundedRect(inner, r, r);

  // Crisp vector key emblem: warm DaliNira gold when locked, luminous cyan when unlocked.
  const QColor keyColor = vaultLocked_ ? QColor(QStringLiteral("#fbbf24")) : QColor(QStringLiteral("#38bdf8"));
  QPen keyPen(keyColor, s >= 26 ? 1.85 : 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
  p.setPen(keyPen);
  p.setBrush(Qt::NoBrush);

  const qreal cx = s * 0.37;
  const qreal cy = s * 0.50;
  const qreal headR = s * 0.145;
  p.drawEllipse(QPointF(cx, cy), headR, headR);
  // Key shaft extending right
  const qreal shaftStart = cx + headR;
  const qreal shaftEnd = s * 0.77;
  p.drawLine(QPointF(shaftStart, cy), QPointF(shaftEnd, cy));
  // Two crisp key teeth pointing down
  p.drawLine(QPointF(shaftEnd - s * 0.02, cy), QPointF(shaftEnd - s * 0.02, cy + s * 0.13));
  p.drawLine(QPointF(shaftEnd - s * 0.13, cy), QPointF(shaftEnd - s * 0.13, cy + s * 0.09));
}
