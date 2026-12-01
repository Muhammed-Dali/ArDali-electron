#include "settings_page.h"
#include "settings_ui_helpers.h"
#include "browser_profile_service.h"
#include "core/font_visibility_support.h"
#include "core/privacy_defaults.h"
#include "core/site_protection_service.h"
#include "core/site_protection_settings.h"
#include "core/tracker_stats_store.h"
#include "engine/engine_backend.h"
#include "engine/gecko/gecko_backend.h"
#include "glow_toggle_switch.h"
#include "i18n/i18n.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <algorithm>

using namespace dalinira::settings_ui;

namespace {

QString formatByteSize(qint64 bytes) {
  if (bytes < 0) return I18n::text(QStringLiteral("settings.privacy.storage_unavailable_value"));
  constexpr double kKB = 1024.0;
  constexpr double kMB = 1024.0 * 1024.0;
  constexpr double kGB = 1024.0 * 1024.0 * 1024.0;
  if (bytes >= static_cast<qint64>(kGB)) {
    return I18n::text(QStringLiteral("units.gigabytes")).arg(QString::number(bytes / kGB, 'f', 2));
  }
  if (bytes >= static_cast<qint64>(kMB)) {
    return I18n::text(QStringLiteral("units.megabytes")).arg(QString::number(bytes / kMB, 'f', 1));
  }
  if (bytes >= static_cast<qint64>(kKB)) {
    return I18n::text(QStringLiteral("units.kilobytes")).arg(QString::number(bytes / kKB, 'f', 1));
  }
  return I18n::text(QStringLiteral("settings.privacy.units_bytes")).arg(bytes);
}

QString themedDialogCss() {
  const QPalette pal = QApplication::palette();
  const bool light = pal.color(QPalette::Window).lightness() >= 128;
  const QColor accent = pal.color(QPalette::Highlight).isValid()
      ? pal.color(QPalette::Highlight)
      : (light ? QColor(QStringLiteral("#1873d1")) : QColor(QStringLiteral("#58a6c7")));
  const QColor accentFg = pal.color(QPalette::HighlightedText).isValid()
      ? pal.color(QPalette::HighlightedText)
      : (light ? QColor(Qt::white) : QColor(QStringLiteral("#0b1620")));
  return QStringLiteral(R"CSS(
    QDialog { background: %1; color: %2; border: 1px solid %4; border-radius: 12px; }
    QLabel { color: %2; font-size: 13px; }
    QCheckBox { color: %2; font-size: 13px; spacing: 8px; }
    QComboBox, QLineEdit { min-height: 34px; background: %3; color: %2; border: 1px solid %4; border-radius: 7px; padding: 0 10px; font-size: 13px; }
    QComboBox:focus, QLineEdit:focus { border: 2px solid %5; padding: 0 9px; }
    QPushButton { min-height: 32px; background: %6; color: %2; border: 1px solid %4; border-radius: 7px; padding: 0 16px; font-weight: 550; }
    QPushButton:hover { background: %7; }
    QPushButton:disabled { opacity: 0.55; }
    QPushButton#primary { background: %5; color: %8; border: 1px solid %5; }
    QPushButton#danger { background: #8f232c; color: #ffffff; border: 1px solid #b5343f; }
    QPushButton#danger:hover { background: #a82c36; }
  )CSS").arg(light ? QStringLiteral("#ffffff") : QStringLiteral("#151d26"),
             light ? QStringLiteral("#17212b") : QStringLiteral("#edf5fc"),
             light ? QStringLiteral("#f4f7fa") : QStringLiteral("#111820"),
             light ? QStringLiteral("#c7d1dc") : QStringLiteral("#3a4958"),
             accent.name(QColor::HexRgb),
             light ? QStringLiteral("#edf2f7") : QStringLiteral("#232b36"),
             light ? QStringLiteral("#e1e8f0") : QStringLiteral("#2c3644"),
             accentFg.name(QColor::HexRgb));
}

// DaliNira's standard confirmation (as the shortcuts page's reset): the safe
// choice (Cancel) is the default and the Escape button; nothing changes
// unless the user picks `acceptKey`.
bool confirmWithCancelDefault(QWidget *parent, const QString &objectName, const QString &title, const QString &text,
                              const QString &acceptKey) {
  QMessageBox box(QMessageBox::Question, title, text, QMessageBox::NoButton, parent);
  box.setObjectName(objectName);
  QPushButton *accept = box.addButton(I18n::text(acceptKey), QMessageBox::AcceptRole);
  accept->setObjectName(objectName + QStringLiteral("-accept"));
  QPushButton *cancel = box.addButton(I18n::text(QStringLiteral("common.cancel")), QMessageBox::RejectRole);
  cancel->setObjectName(objectName + QStringLiteral("-cancel"));
  box.setDefaultButton(cancel);
  box.setEscapeButton(cancel);
  box.exec();
  return box.clickedButton() == accept;
}

class PrivacyDynamicStackedWidget final : public QStackedWidget {
 public:
  explicit PrivacyDynamicStackedWidget(QWidget *parent = nullptr) : QStackedWidget(parent) {
    connect(this, &QStackedWidget::currentChanged, this, [this](int) {
      updateGeometry();
      adjustSize();
    });
  }
  QSize sizeHint() const override {
    if (currentWidget()) return currentWidget()->sizeHint();
    return QStackedWidget::sizeHint();
  }
  QSize minimumSizeHint() const override {
    if (currentWidget()) return currentWidget()->minimumSizeHint();
    return QStackedWidget::minimumSizeHint();
  }
};

}  // namespace

class PrivacyDetailSubpage final : public QWidget {
 public:
  PrivacyDetailSubpage(BrowserProfileService *profileService,
                       std::function<void()> onBack,
                       QWidget *parent = nullptr)
      : QWidget(parent), profileService_(profileService), onBack_(std::move(onBack)) {
    setObjectName(QStringLiteral("settings-privacy-subpage"));
    auto *outer = new QHBoxLayout(this);
    outer->setContentsMargins(22, 20, 22, 32);
    outer->addStretch(1);

    auto *column = new QWidget(this);
    column->setMaximumWidth(kContentMaxWidth);
    column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *layout = new QVBoxLayout(column);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(16);

    // Header: Back + Title + Help + Filter
    auto *header = new QWidget(column);
    auto *headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(0, 0, 0, 4);
    headerLayout->setSpacing(12);

    auto *backBtn = new QPushButton(header);
    backBtn->setObjectName(QStringLiteral("settings-subpage-back-btn"));
    backBtn->setFixedSize(36, 36);
    backBtn->setCursor(Qt::PointingHandCursor);
    backBtn->setIcon(BrowserIcons::icon(BrowserIcon::ArrowLeft));
    backBtn->setIconSize(QSize(18, 18));
    backBtn->setToolTip(I18n::text(QStringLiteral("common.back")));
    backBtn->setAccessibleName(I18n::text(QStringLiteral("common.back")));
    connect(backBtn, &QPushButton::clicked, this, [this] {
      if (onBack_) onBack_();
    });
    headerLayout->addWidget(backBtn, 0, Qt::AlignVCenter);

    titleLabel_ = new QLabel(header);
    titleLabel_->setObjectName(QStringLiteral("settings-subpage-title"));
    headerLayout->addWidget(titleLabel_, 0, Qt::AlignVCenter);

    helpBtn_ = new QPushButton(header);
    helpBtn_->setObjectName(QStringLiteral("settings-subpage-help-btn"));
    helpBtn_->setFixedSize(32, 32);
    helpBtn_->setCursor(Qt::PointingHandCursor);
    helpBtn_->setIcon(BrowserIcons::icon(BrowserIcon::Help));
    helpBtn_->setIconSize(QSize(18, 18));
    helpBtn_->setToolTip(I18n::text(QStringLiteral("settings.site.third_party_cookies_about")));
    helpBtn_->setVisible(false);
    connect(helpBtn_, &QPushButton::clicked, this, [this] {
      QMessageBox::information(this, I18n::text(QStringLiteral("settings.site.third_party_cookies_title")),
                               I18n::text(QStringLiteral("settings.site.third_party_cookies_help")));
    });
    headerLayout->addWidget(helpBtn_, 0, Qt::AlignVCenter);

    headerLayout->addStretch(1);

    filterEdit_ = new QLineEdit(header);
    filterEdit_->setObjectName(QStringLiteral("settings-subpage-filter"));
    filterEdit_->setPlaceholderText(I18n::text(QStringLiteral("settings.site.filter_sites_placeholder")));
    filterEdit_->setFixedWidth(240);
    filterEdit_->setClearButtonEnabled(true);
    filterEdit_->addAction(BrowserIcons::icon(BrowserIcon::Search), QLineEdit::LeadingPosition);
    connect(filterEdit_, &QLineEdit::textChanged, this, &PrivacyDetailSubpage::filterSites);
    headerLayout->addWidget(filterEdit_, 0, Qt::AlignVCenter);

    layout->addWidget(header);

    introLabel_ = new QLabel(column);
    introLabel_->setObjectName(QStringLiteral("settings-subpage-intro"));
    introLabel_->setWordWrap(true);
    layout->addWidget(introLabel_);

    // 1. Default behavior card (used by siteData and insecureContent)
    defaultCard_ = makeCard(column, I18n::text(QStringLiteral("settings.site.default_behavior_card")));
    defaultBtnGroup_ = new QButtonGroup(defaultCard_);

    allowFrame_ = new ClickableFrame(defaultCard_);
    allowFrame_->setObjectName(QStringLiteral("settings-row"));
    allowFrame_->setCursor(Qt::PointingHandCursor);
    auto *allowLayout = new QHBoxLayout(allowFrame_);
    allowLayout->setContentsMargins(18, 12, 18, 12);
    allowLayout->setSpacing(12);
    radioAllow_ = new QRadioButton(allowFrame_);
    defaultBtnGroup_->addButton(radioAllow_, 0);
    allowLayout->addWidget(radioAllow_, 0, Qt::AlignVCenter);
    allowIconLabel_ = new QLabel(allowFrame_);
    allowIconLabel_->setFixedSize(20, 20);
    allowLayout->addWidget(allowIconLabel_, 0, Qt::AlignVCenter);
    allowTitleLabel_ = new QLabel(allowFrame_);
    allowTitleLabel_->setObjectName(QStringLiteral("settings-row-title"));
    allowTitleLabel_->setWordWrap(true);
    allowLayout->addWidget(allowTitleLabel_, 1, Qt::AlignVCenter);
    allowFrame_->clicked = [this] { radioAllow_->setChecked(true); onDefaultPolicyChanged(0); };
    addRow(defaultCard_, allowFrame_);

    middleFrame_ = new ClickableFrame(defaultCard_);
    middleFrame_->setObjectName(QStringLiteral("settings-row"));
    middleFrame_->setCursor(Qt::PointingHandCursor);
    auto *middleLayout = new QHBoxLayout(middleFrame_);
    middleLayout->setContentsMargins(18, 12, 18, 12);
    middleLayout->setSpacing(12);
    radioMiddle_ = new QRadioButton(middleFrame_);
    defaultBtnGroup_->addButton(radioMiddle_, 2);
    middleLayout->addWidget(radioMiddle_, 0, Qt::AlignVCenter);
    middleIconLabel_ = new QLabel(middleFrame_);
    middleIconLabel_->setFixedSize(20, 20);
    middleLayout->addWidget(middleIconLabel_, 0, Qt::AlignVCenter);
    auto *middleTextCol = new QWidget(middleFrame_);
    auto *middleTextLayout = new QVBoxLayout(middleTextCol);
    middleTextLayout->setContentsMargins(0, 0, 0, 0);
    middleTextLayout->setSpacing(3);
    middleTitleLabel_ = new QLabel(middleTextCol);
    middleTitleLabel_->setObjectName(QStringLiteral("settings-row-title"));
    middleTitleLabel_->setWordWrap(true);
    middleSubLabel_ = new QLabel(middleTextCol);
    middleSubLabel_->setObjectName(QStringLiteral("settings-row-description"));
    middleSubLabel_->setWordWrap(true);
    middleTextLayout->addWidget(middleTitleLabel_);
    middleTextLayout->addWidget(middleSubLabel_);
    middleLayout->addWidget(middleTextCol, 1, Qt::AlignVCenter);
    middleFrame_->clicked = [this] { radioMiddle_->setChecked(true); onDefaultPolicyChanged(2); };
    addRow(defaultCard_, middleFrame_);

    denyFrame_ = new ClickableFrame(defaultCard_);
    denyFrame_->setObjectName(QStringLiteral("settings-row"));
    denyFrame_->setCursor(Qt::PointingHandCursor);
    auto *denyLayout = new QHBoxLayout(denyFrame_);
    denyLayout->setContentsMargins(18, 12, 18, 12);
    denyLayout->setSpacing(12);
    radioDeny_ = new QRadioButton(denyFrame_);
    defaultBtnGroup_->addButton(radioDeny_, 1);
    denyLayout->addWidget(radioDeny_, 0, Qt::AlignVCenter);
    denyIconLabel_ = new QLabel(denyFrame_);
    denyIconLabel_->setFixedSize(20, 20);
    denyLayout->addWidget(denyIconLabel_, 0, Qt::AlignVCenter);
    auto *denyTextCol = new QWidget(denyFrame_);
    auto *denyTextLayout = new QVBoxLayout(denyTextCol);
    denyTextLayout->setContentsMargins(0, 0, 0, 0);
    denyTextLayout->setSpacing(3);
    denyTitleLabel_ = new QLabel(denyTextCol);
    denyTitleLabel_->setObjectName(QStringLiteral("settings-row-title"));
    denyTitleLabel_->setWordWrap(true);
    denySubLabel_ = new QLabel(denyTextCol);
    denySubLabel_->setObjectName(QStringLiteral("settings-row-description"));
    denySubLabel_->setWordWrap(true);
    denyTextLayout->addWidget(denyTitleLabel_);
    denyTextLayout->addWidget(denySubLabel_);
    denyLayout->addWidget(denyTextCol, 1, Qt::AlignVCenter);
    denyFrame_->clicked = [this] { radioDeny_->setChecked(true); onDefaultPolicyChanged(1); };
    addRow(defaultCard_, denyFrame_);

    connect(defaultBtnGroup_, &QButtonGroup::idClicked, this, [this](int id) { onDefaultPolicyChanged(id); });
    layout->addWidget(defaultCard_);

    // 2. Third-party cookies allowed sites card
    cookiesCard_ = makeCard(column, I18n::text(QStringLiteral("settings.site.customized_behaviors_card")));
    auto *cookiesSection = new QWidget(cookiesCard_);
    auto *cookiesSecLayout = new QVBoxLayout(cookiesSection);
    cookiesSecLayout->setContentsMargins(0, 0, 0, 0);
    cookiesSecLayout->setSpacing(0);

    auto *cookiesHeader = new QWidget(cookiesSection);
    auto *cookiesHLayout = new QHBoxLayout(cookiesHeader);
    cookiesHLayout->setContentsMargins(18, 12, 18, 8);
    cookiesHLayout->setSpacing(12);
    auto *cookiesTitleLabel = new QLabel(I18n::text(QStringLiteral("settings.site.third_party_cookies_allowed_sites")), cookiesHeader);
    cookiesTitleLabel->setObjectName(QStringLiteral("settings-subpage-group-title"));
    cookiesHLayout->addWidget(cookiesTitleLabel, 1);
    auto *addCookiesBtn = new QPushButton(I18n::text(QStringLiteral("common.add")), cookiesHeader);
    addCookiesBtn->setObjectName(QStringLiteral("settings-add-btn"));
    addCookiesBtn->setCursor(Qt::PointingHandCursor);
    connect(addCookiesBtn, &QPushButton::clicked, this, [this] { showAddSiteDialog(true); });
    cookiesHLayout->addWidget(addCookiesBtn);
    cookiesSecLayout->addWidget(cookiesHeader);

    auto *noticeBox = new QFrame(cookiesSection);
    noticeBox->setObjectName(QStringLiteral("settings-cookies-notice"));
    auto *noticeLayout = new QHBoxLayout(noticeBox);
    noticeLayout->setContentsMargins(14, 10, 14, 10);
    noticeLayout->setSpacing(10);
    auto *noticeIcon = new QLabel(noticeBox);
    noticeIcon->setPixmap(BrowserIcons::icon(BrowserIcon::Privacy).pixmap(18, 18));
    noticeIcon->setFixedSize(18, 18);
    noticeLayout->addWidget(noticeIcon, 0, Qt::AlignVCenter);
    auto *noticeLabel = new QLabel(I18n::text(QStringLiteral("settings.site.cookie_shields_notice")), noticeBox);
    noticeLabel->setObjectName(QStringLiteral("settings-cookies-notice-label"));
    noticeLabel->setWordWrap(true);
    noticeLayout->addWidget(noticeLabel, 1, Qt::AlignVCenter);
    cookiesSecLayout->addWidget(noticeBox);

    cookiesListWidget_ = new QWidget(cookiesSection);
    cookiesListLayout_ = new QVBoxLayout(cookiesListWidget_);
    cookiesListLayout_->setContentsMargins(0, 0, 0, 0);
    cookiesListLayout_->setSpacing(0);
    cookiesSecLayout->addWidget(cookiesListWidget_);
    addRow(cookiesCard_, cookiesSection);
    cookiesCard_->setVisible(false);
    layout->addWidget(cookiesCard_);

    // 3. Protection Report card (real Gecko ETP blocking statistics + active protections)
    reportCard_ = makeCard(column, I18n::text(QStringLiteral("settings.privacy.report_title")));
    reportBody_ = new QWidget(reportCard_);
    reportLayout_ = new QVBoxLayout(reportBody_);
    reportLayout_->setContentsMargins(0, 0, 0, 0);
    reportLayout_->setSpacing(0);
    addRow(reportCard_, reportBody_);
    reportCard_->setVisible(false);
    layout->addWidget(reportCard_);

    // 4. Manage Site Data card (real Gecko QuotaManager + Cookies + Cache per-site manager)
    manageSitesCard_ = makeCard(column, I18n::text(QStringLiteral("settings.privacy.manage_site_data_title")));
    auto *manageBody = new QWidget(manageSitesCard_);
    auto *manageLayout = new QVBoxLayout(manageBody);
    manageLayout->setContentsMargins(18, 14, 18, 16);
    manageLayout->setSpacing(12);

    auto *manageTopRow = new QHBoxLayout;
    manageTopRow->setSpacing(10);
    manageSummaryLabel_ = new QLabel(I18n::text(QStringLiteral("settings.privacy.storage_usage_prompt")), manageBody);
    manageSummaryLabel_->setObjectName(QStringLiteral("settings-row-description"));
    manageSummaryLabel_->setWordWrap(true);
    manageTopRow->addWidget(manageSummaryLabel_, 1);
    manageRefreshBtn_ = new QPushButton(I18n::text(QStringLiteral("settings.privacy.refresh_storage_btn")), manageBody);
    manageRefreshBtn_->setObjectName(QStringLiteral("settings-pill-btn"));
    manageRefreshBtn_->setCursor(Qt::PointingHandCursor);
    connect(manageRefreshBtn_, &QPushButton::clicked, this, [this] { refreshSiteDataUsage(); });
    manageTopRow->addWidget(manageRefreshBtn_);
    manageLayout->addLayout(manageTopRow);

    manageSitesList_ = new QListWidget(manageBody);
    manageSitesList_->setObjectName(QStringLiteral("settings-data-list"));
    manageSitesList_->setMinimumHeight(180);
    manageSitesList_->setMaximumHeight(280);
    manageLayout->addWidget(manageSitesList_);

    manageScopeLabel_ = new QLabel(manageBody);
    manageScopeLabel_->setObjectName(QStringLiteral("settings-row-description"));
    manageScopeLabel_->setWordWrap(true);
    manageScopeLabel_->hide();
    manageLayout->addWidget(manageScopeLabel_);

    auto *scopeChecksRow = new QHBoxLayout;
    scopeChecksRow->setSpacing(14);
    siteClearCookiesCb_ = new QCheckBox(I18n::text(QStringLiteral("settings.privacy.clear_opt_cookies")), manageBody);
    siteClearDataCb_ = new QCheckBox(I18n::text(QStringLiteral("settings.privacy.clear_opt_site_data")), manageBody);
    siteClearCacheCb_ = new QCheckBox(I18n::text(QStringLiteral("settings.privacy.clear_opt_cache")), manageBody);
    siteClearCookiesCb_->setChecked(false);
    siteClearDataCb_->setChecked(false);
    siteClearCacheCb_->setChecked(false);
    scopeChecksRow->addWidget(siteClearCookiesCb_);
    scopeChecksRow->addWidget(siteClearDataCb_);
    scopeChecksRow->addWidget(siteClearCacheCb_);
    scopeChecksRow->addStretch(1);
    manageLayout->addLayout(scopeChecksRow);

    auto *manageActionRow = new QHBoxLayout;
    manageActionRow->setSpacing(10);
    manageClearSiteBtn_ = new QPushButton(I18n::text(QStringLiteral("settings.privacy.clear_selected_site_btn")), manageBody);
    manageClearSiteBtn_->setProperty("danger", true);
    manageClearSiteBtn_->setCursor(Qt::PointingHandCursor);
    manageClearSiteBtn_->setEnabled(false);
    manageActionRow->addWidget(manageClearSiteBtn_);
    manageStatusLabel_ = new QLabel(manageBody);
    manageStatusLabel_->setObjectName(QStringLiteral("settings-row-description"));
    manageStatusLabel_->setWordWrap(true);
    manageActionRow->addWidget(manageStatusLabel_, 1);
    manageLayout->addLayout(manageActionRow);

    auto *manageScopeNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.storage_scope_note")), manageBody);
    manageScopeNote->setObjectName(QStringLiteral("settings-subpage-note"));
    manageScopeNote->setWordWrap(true);
    manageLayout->addWidget(manageScopeNote);

    const auto updateManageClearBtn = [this] {
      const QListWidgetItem *sel = manageSitesList_ ? manageSitesList_->currentItem() : nullptr;
      const QString site = sel ? sel->data(Qt::UserRole).toString() : QString();
      const bool anyChecked = (siteClearCookiesCb_ && siteClearCookiesCb_->isChecked()) ||
                              (siteClearDataCb_ && siteClearDataCb_->isChecked()) ||
                              (siteClearCacheCb_ && siteClearCacheCb_->isChecked());
      if (manageScopeLabel_) {
        manageScopeLabel_->setVisible(!site.isEmpty());
        if (!site.isEmpty()) {
          manageScopeLabel_->setText(I18n::text(QStringLiteral("settings.privacy.site_clear_scope_hint")).arg(site));
        }
      }
      if (manageClearSiteBtn_) {
        manageClearSiteBtn_->setEnabled(!siteClearInFlight_ && !site.isEmpty() && anyChecked &&
                                        profileService_ && profileService_->supportsProfileWideDataClearing());
      }
    };
    connect(manageSitesList_, &QListWidget::currentItemChanged, this, [updateManageClearBtn] { updateManageClearBtn(); });
    connect(siteClearCookiesCb_, &QCheckBox::toggled, this, [updateManageClearBtn] { updateManageClearBtn(); });
    connect(siteClearDataCb_, &QCheckBox::toggled, this, [updateManageClearBtn] { updateManageClearBtn(); });
    connect(siteClearCacheCb_, &QCheckBox::toggled, this, [updateManageClearBtn] { updateManageClearBtn(); });
    connect(manageClearSiteBtn_, &QPushButton::clicked, this, [this, updateManageClearBtn] {
      if (!profileService_ || siteClearInFlight_) return;
      const QListWidgetItem *sel = manageSitesList_->currentItem();
      const QString site = sel ? sel->data(Qt::UserRole).toString() : QString();
      const bool cCookies = siteClearCookiesCb_->isChecked();
      const bool cData = siteClearDataCb_->isChecked();
      const bool cCache = siteClearCacheCb_->isChecked();
      if (site.isEmpty() || (!cCookies && !cData && !cCache)) return;
      QStringList scopes;
      if (cCookies) scopes << I18n::text(QStringLiteral("settings.privacy.clear_opt_cookies"));
      if (cData) scopes << I18n::text(QStringLiteral("settings.privacy.clear_opt_site_data"));
      if (cCache) scopes << I18n::text(QStringLiteral("settings.privacy.clear_opt_cache"));
      if (QMessageBox::question(
              this,
              I18n::text(QStringLiteral("settings.privacy.manage_site_data_title")),
              I18n::text(QStringLiteral("settings.privacy.clear_site_confirm"))
                  .arg(site, scopes.join(QStringLiteral(", ")))) != QMessageBox::Yes) {
        return;
      }
      siteClearInFlight_ = true;
      manageStatusLabel_->setText(I18n::text(QStringLiteral("settings.privacy.clear_in_progress")));
      updateManageClearBtn();
      QPointer<PrivacyDetailSubpage> guard(this);
      profileService_->clearSiteDataScoped(
          site, cCookies, cData, cCache,
          [guard, updateManageClearBtn](bool ok, const QJsonObject &, const QString &err) {
            if (!guard) return;
            guard->siteClearInFlight_ = false;
            guard->manageStatusLabel_->setText(
                ok ? I18n::text(QStringLiteral("settings.privacy.clear_done_ok"))
                   : I18n::text(QStringLiteral("settings.privacy.clear_done_partial")).arg(err));
            updateManageClearBtn();
            guard->refreshSiteDataUsage();
          });
    });

    addRow(manageSitesCard_, manageBody);
    manageSitesCard_->setVisible(false);
    layout->addWidget(manageSitesCard_);

    layout->addStretch(1);
    outer->addWidget(column, 2);
    outer->addStretch(1);
  }

  void configure(const QString &key) {
    key_ = key;
    if (filterEdit_) {
      const QSignalBlocker blocker(filterEdit_);
      filterEdit_->clear();
    }

    const bool isCookies = (key == QLatin1String("thirdPartyCookies"));
    const bool isSiteData = (key == QLatin1String("siteData"));
    const bool isInsecure = (key == QLatin1String("insecureContent"));
    const bool isReport = (key == QLatin1String("protectionReport"));
    const bool isManageSites = (key == QLatin1String("manageSiteData"));

    if (isCookies) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.third_party_cookies")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.third_party_cookies_intro")));
    } else if (isSiteData) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.on_device_data")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.on_device_data_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::SiteData).pixmap(18, 18));
      middleIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::SiteData).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::SiteData).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.on_device_data_allow_recommended")));
      middleTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.on_device_data_clear_on_exit")));
      middleSubLabel_->setText(I18n::text(QStringLiteral("settings.site.on_device_data_clear_on_exit_desc")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.on_device_data_block_not_recommended")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.on_device_data_block_desc")));
    } else if (isInsecure) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.insecure_content")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.insecure_content_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::InsecureContent).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::InsecureContent).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.insecure_content_block_recommended")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.insecure_content_allow_all")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.insecure_content_allow_desc")));
    } else if (isReport) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.privacy.report_title")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.privacy.report_intro")));
    } else if (isManageSites) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.privacy.manage_site_data_title")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.privacy.manage_site_data_intro")));
    }

    helpBtn_->setVisible(isCookies);
    filterEdit_->setVisible(isCookies || isManageSites);
    defaultCard_->setVisible(isSiteData || isInsecure);
    middleFrame_->setVisible(isSiteData);
    cookiesCard_->setVisible(isCookies);
    reportCard_->setVisible(isReport);
    manageSitesCard_->setVisible(isManageSites);

    refresh();
  }

  void refresh() {
    if (!profileService_ || key_.isEmpty()) return;

    if (key_ == QLatin1String("thirdPartyCookies")) {
      populateSiteList(cookiesListLayout_, profileService_->allowedOrigins(key_));
      if (filterEdit_ && !filterEdit_->text().isEmpty()) filterSites(filterEdit_->text());
      return;
    }

    if (key_ == QLatin1String("siteData")) {
      const QString pol = profileService_->siteDataPolicy();
      const QSignalBlocker blocker(defaultBtnGroup_);
      if (pol == QLatin1String("delete_on_exit")) radioMiddle_->setChecked(true);
      else if (pol == QLatin1String("block")) radioDeny_->setChecked(true);
      else radioAllow_->setChecked(true);
      return;
    }

    if (key_ == QLatin1String("insecureContent")) {
      const bool allowInsecure = (profileService_->insecureContentPolicy() == QLatin1String("allow"));
      const QSignalBlocker blocker(defaultBtnGroup_);
      radioAllow_->setChecked(!allowInsecure);
      radioDeny_->setChecked(allowInsecure);
      return;
    }

    if (key_ == QLatin1String("manageSiteData")) {
      refreshSiteDataUsage();
      return;
    }

    if (key_ == QLatin1String("protectionReport")) {
      while (QLayoutItem *item = reportLayout_->takeAt(0)) {
        if (item->widget()) delete item->widget();
        delete item;
      }
      auto *policy = profileService_->siteProtection() ? profileService_->siteProtection()->settings() : nullptr;
      const bool masterOn = policy && policy->protectionEnabled();
      const auto addReportRow = [this](const QString &name, const QString &status, BrowserIcon iconId) {
        auto *val = new QLabel(status, reportBody_);
        val->setObjectName(QStringLiteral("settings-protection-pill"));
        reportLayout_->addWidget(settingRow(reportBody_, name, QString{}, val, iconId, true));
      };

      // Real Gecko ETP blocking statistics
      auto *statsHeading = new QLabel(I18n::text(QStringLiteral("settings.privacy.report_stats_section")), reportBody_);
      statsHeading->setObjectName(QStringLiteral("settings-section-caption"));
      reportLayout_->addWidget(statsHeading);

      TrackerStatsStore *stats = profileService_->trackerStats();
      const TrackerStatsStore::Summary summary = stats ? stats->summary() : TrackerStatsStore::Summary{};
      if (profileService_->isPrivate()) {
        auto *privNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.stats_private_note")), reportBody_);
        privNote->setObjectName(QStringLiteral("settings-subpage-note"));
        privNote->setWordWrap(true);
        reportLayout_->addWidget(privNote);
      } else if (!summary.hasAnyData()) {
        auto *emptyStats = new QLabel(I18n::text(QStringLiteral("settings.privacy.stats_empty")), reportBody_);
        emptyStats->setObjectName(QStringLiteral("settings-subpage-note"));
        emptyStats->setWordWrap(true);
        reportLayout_->addWidget(emptyStats);
      } else {
        addReportRow(I18n::text(QStringLiteral("settings.privacy.report_today")), QString::number(summary.today), BrowserIcon::Privacy);
        addReportRow(I18n::text(QStringLiteral("settings.privacy.report_last_7_days")), QString::number(summary.last7Days), BrowserIcon::Privacy);
        addReportRow(I18n::text(QStringLiteral("settings.privacy.report_last_30_days")), QString::number(summary.last30Days), BrowserIcon::Privacy);
        addReportRow(I18n::text(QStringLiteral("settings.privacy.report_all_time")), QString::number(summary.totalAllTime), BrowserIcon::Privacy);

        auto *catHeading = new QLabel(I18n::text(QStringLiteral("settings.privacy.report_categories_heading")), reportBody_);
        catHeading->setObjectName(QStringLiteral("settings-section-caption"));
        reportLayout_->addWidget(catHeading);
        addReportRow(I18n::text(QStringLiteral("settings.privacy.cat_trackers")), QString::number(summary.last30DaysByCategory.trackers), BrowserIcon::Privacy);
        addReportRow(I18n::text(QStringLiteral("settings.privacy.cat_tracking_cookies")), QString::number(summary.last30DaysByCategory.trackingCookies), BrowserIcon::Cookie);
        addReportRow(I18n::text(QStringLiteral("settings.privacy.cat_social_trackers")), QString::number(summary.last30DaysByCategory.socialTrackers), BrowserIcon::Privacy);
        addReportRow(I18n::text(QStringLiteral("settings.privacy.cat_cryptominers")), QString::number(summary.last30DaysByCategory.cryptominers), BrowserIcon::Privacy);
        addReportRow(I18n::text(QStringLiteral("settings.privacy.cat_fingerprinters")), QString::number(summary.last30DaysByCategory.fingerprinters), BrowserIcon::Privacy);

        if (!summary.topSites30Days.isEmpty()) {
          auto *sitesHeading = new QLabel(I18n::text(QStringLiteral("settings.privacy.report_top_sites")), reportBody_);
          sitesHeading->setObjectName(QStringLiteral("settings-section-caption"));
          reportLayout_->addWidget(sitesHeading);
          const int showCount = std::min<int>(10, summary.topSites30Days.size());
          for (int i = 0; i < showCount; ++i) {
            const auto &entry = summary.topSites30Days.at(i);
            addReportRow(entry.site, QString::number(entry.count), BrowserIcon::Website);
          }
        }
      }

      if (!profileService_->isPrivate() && stats) {
        auto *resetWrap = new QWidget(reportBody_);
        auto *resetLay = new QHBoxLayout(resetWrap);
        resetLay->setContentsMargins(18, 10, 18, 10);
        auto *resetBtn = new QPushButton(I18n::text(QStringLiteral("settings.privacy.reset_stats_btn")), resetWrap);
        resetBtn->setObjectName(QStringLiteral("settings-privacy-reset-stats-btn"));
        resetBtn->setProperty("danger", true);
        resetBtn->setCursor(Qt::PointingHandCursor);
        resetBtn->setEnabled(summary.hasAnyData());
        connect(resetBtn, &QPushButton::clicked, this, [this, stats] {
          if (QMessageBox::question(
                  this,
                  I18n::text(QStringLiteral("settings.privacy.reset_stats_btn")),
                  I18n::text(QStringLiteral("settings.privacy.reset_stats_confirm"))) == QMessageBox::Yes) {
            stats->reset();
            refresh();
          }
        });
        resetLay->addWidget(resetBtn);
        resetLay->addStretch(1);
        reportLayout_->addWidget(resetWrap);
      }

      auto *sourceNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.stats_source_note")), reportBody_);
      sourceNote->setObjectName(QStringLiteral("settings-subpage-note"));
      sourceNote->setWordWrap(true);
      reportLayout_->addWidget(sourceNote);

      const QString activeTxt = I18n::text(QStringLiteral("settings.privacy.state_active"));
      const QString offTxt = I18n::text(QStringLiteral("settings.privacy.state_off"));
      const QString etpMode = profileService_->etpMode();
      const QString etpLabel = etpMode == QLatin1String("strict")
          ? I18n::text(QStringLiteral("settings.privacy.etp_mode_strict"))
          : (etpMode == QLatin1String("custom")
                 ? I18n::text(QStringLiteral("settings.privacy.etp_mode_custom"))
                 : I18n::text(QStringLiteral("settings.privacy.etp_mode_standard")));
      addReportRow(I18n::text(QStringLiteral("settings.privacy.report_etp_mode")), etpLabel, BrowserIcon::Privacy);
      const QString cookiePol = profileService_->cookiePolicy();
      const QString cookieLabel = cookiePol == QLatin1String("partition_foreign")
          ? I18n::text(QStringLiteral("settings.privacy.cookies_total_protection"))
          : (cookiePol == QLatin1String("reject_trackers")
                 ? I18n::text(QStringLiteral("settings.privacy.cookies_block_trackers"))
                 : (cookiePol == QLatin1String("block_all")
                        ? I18n::text(QStringLiteral("settings.privacy.cookies_block_all"))
                        : (cookiePol == QLatin1String("allow_all")
                               ? I18n::text(QStringLiteral("settings.privacy.cookies_allow_all"))
                               : I18n::text(QStringLiteral("settings.privacy.cookies_block_third_party")))));
      addReportRow(I18n::text(QStringLiteral("settings.privacy.report_cookie_policy")), cookieLabel, BrowserIcon::Cookie);
      addReportRow(I18n::text(QStringLiteral("settings.privacy.gpc_title")),
                   profileService_->isGlobalPrivacyControlEnabled() ? activeTxt : offTxt, BrowserIcon::Privacy);
      addReportRow(I18n::text(QStringLiteral("lang_password.site_protection")), masterOn ? activeTxt : offTxt, BrowserIcon::Privacy);
      addReportRow(I18n::text(QStringLiteral("shield.upgrade_https")), (masterOn && policy->httpsByDefault()) ? activeTxt : offTxt, BrowserIcon::Privacy);
      const QString httpsOnly = profileService_->httpsOnlyMode();
      addReportRow(I18n::text(QStringLiteral("settings.privacy.https_only_title")),
                   httpsOnly == QLatin1String("all")
                       ? I18n::text(QStringLiteral("settings.privacy.https_only_all"))
                       : (httpsOnly == QLatin1String("pbm_only")
                              ? I18n::text(QStringLiteral("settings.privacy.https_only_pbm"))
                              : offTxt),
                   BrowserIcon::Privacy);
      addReportRow(I18n::text(QStringLiteral("lang_password.fingerprinting")), (masterOn && policy->fingerprintProtection()) ? activeTxt : offTxt, BrowserIcon::Privacy);
      addReportRow(I18n::text(QStringLiteral("settings.privacy.strict_rfp_title")),
                   profileService_->isStrictResistFingerprintingEnabled() ? activeTxt : offTxt, BrowserIcon::Privacy);
      addReportRow(I18n::text(QStringLiteral("lang_password.tracking_parameters")),
                   (masterOn && profileService_->stripsTrackingParameters()) ? activeTxt : offTxt, BrowserIcon::Privacy);
      addReportRow(I18n::text(QStringLiteral("settings.privacy.adult_content_protection")),
                   profileService_->isAdultContentProtectionEnabled() ? activeTxt : offTxt, BrowserIcon::Privacy);
      addReportRow(I18n::text(QStringLiteral("settings.privacy.secure_dns_card")),
                   profileService_->secureDnsMode() == QLatin1String("system")
                       ? I18n::text(QStringLiteral("settings.privacy.dns_system_default"))
                       : (profileService_->secureDnsMode() == QLatin1String("secure")
                              ? I18n::text(QStringLiteral("settings.privacy.dns_always_secure"))
                              : I18n::text(QStringLiteral("settings.privacy.dns_automatic"))),
                   BrowserIcon::Settings);
      int totalEx = 0, trackEx = 0, httpsEx = 0, fpEx = 0, fullEx = 0;
      if (policy) {
        const auto all = policy->sitePolicies();
        totalEx = all.size();
        for (const auto &p : all) {
          if (p.whitelisted) ++fullEx;
          if (!p.trackerProtection) ++trackEx;
          if (p.exemptHttps) ++httpsEx;
          if (p.exemptFingerprinting) ++fpEx;
        }
      }
      addReportRow(I18n::text(QStringLiteral("settings.privacy.exceptions_card")),
                   I18n::text(QStringLiteral("settings.privacy.report_exceptions_breakdown"))
                       .arg(totalEx).arg(trackEx).arg(httpsEx).arg(fpEx).arg(fullEx),
                   BrowserIcon::Website);
      auto *ublockNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.ublock_separation_note")), reportBody_);
      ublockNote->setObjectName(QStringLiteral("settings-subpage-note"));
      ublockNote->setWordWrap(true);
      reportLayout_->addWidget(ublockNote);
    }
  }

 private:
  void refreshSiteDataUsage() {
    if (!profileService_ || !manageSummaryLabel_ || !manageSitesList_) return;
    if (manageRefreshBtn_) manageRefreshBtn_->setEnabled(false);
    manageSummaryLabel_->setText(I18n::text(QStringLiteral("settings.privacy.storage_usage_loading")));
    QPointer<PrivacyDetailSubpage> guard(this);
    profileService_->querySiteDataUsage([guard](bool ok, const QJsonObject &data, const QString &error) {
      if (!guard) return;
      if (guard->manageRefreshBtn_) guard->manageRefreshBtn_->setEnabled(true);
      guard->manageSitesList_->clear();
      if (guard->manageScopeLabel_) guard->manageScopeLabel_->hide();
      if (guard->manageClearSiteBtn_) guard->manageClearSiteBtn_->setEnabled(false);
      if (!ok) {
        guard->manageSummaryLabel_->setText(
            I18n::text(QStringLiteral("settings.privacy.storage_usage_failed")).arg(error));
        return;
      }
      const bool quotaOk = data.value(QStringLiteral("quotaAvailable")).toBool();
      const bool cacheOk = data.value(QStringLiteral("cacheAvailable")).toBool();
      const qint64 siteBytes = quotaOk ? data.value(QStringLiteral("totalSiteBytes")).toInteger(0) : -1;
      const qint64 cacheBytes = cacheOk ? data.value(QStringLiteral("cacheBytes")).toInteger(-1) : -1;
      const int totalCookies = data.value(QStringLiteral("totalCookies")).toInt(0);
      const int totalSites = data.value(QStringLiteral("totalSitesCount")).toInt(0);
      guard->manageSummaryLabel_->setText(
          I18n::text(QStringLiteral("settings.privacy.storage_usage_summary"))
              .arg(formatByteSize(siteBytes))
              .arg(totalSites)
              .arg(totalCookies)
              .arg(formatByteSize(cacheBytes)));
      const QJsonArray sites = data.value(QStringLiteral("sites")).toArray();
      for (const QJsonValue &val : sites) {
        const QJsonObject obj = val.toObject();
        const QString host = obj.value(QStringLiteral("site")).toString();
        if (host.isEmpty()) continue;
        const qint64 bytes = quotaOk ? obj.value(QStringLiteral("bytes")).toInteger(0) : -1;
        const int cookies = obj.value(QStringLiteral("cookies")).toInt(0);
        auto *item = new QListWidgetItem(
            BrowserIcons::icon(BrowserIcon::Website),
            QStringLiteral("%1\n%2")
                .arg(host, I18n::text(QStringLiteral("settings.privacy.site_entry_meta"))
                               .arg(formatByteSize(bytes))
                               .arg(cookies)),
            guard->manageSitesList_);
        item->setData(Qt::UserRole, host);
        item->setSizeHint(QSize(0, 50));
      }
      if (!guard->manageSitesList_->count()) {
        auto *empty = new QListWidgetItem(I18n::text(QStringLiteral("settings.site.no_sites_added")),
                                          guard->manageSitesList_);
        empty->setFlags(Qt::NoItemFlags);
      }
      if (guard->filterEdit_ && !guard->filterEdit_->text().isEmpty()) {
        guard->filterSites(guard->filterEdit_->text());
      }
    });
  }

  void filterSites(const QString &query) {
    const QString term = query.trimmed().toCaseFolded();
    if (key_ == QLatin1String("manageSiteData") && manageSitesList_) {
      for (int i = 0; i < manageSitesList_->count(); ++i) {
        auto *item = manageSitesList_->item(i);
        const QString host = item->data(Qt::UserRole).toString();
        if (!host.isEmpty()) item->setHidden(!term.isEmpty() && !host.toCaseFolded().contains(term));
      }
      return;
    }
    if (!cookiesListLayout_) return;
    for (int i = 0; i < cookiesListLayout_->count(); ++i) {
      auto *w = cookiesListLayout_->itemAt(i)->widget();
      if (!w) continue;
      const QString origin = w->property("originText").toString();
      if (!origin.isEmpty()) w->setVisible(term.isEmpty() || origin.toCaseFolded().contains(term));
    }
  }

  void showAddSiteDialog(bool allow) {
    QDialog dialog(this);
    dialog.setWindowTitle(I18n::text(QStringLiteral("settings.site.add_site_title")));
    dialog.setWindowFlags(dialog.windowFlags() & ~Qt::WindowContextHelpButtonHint);
    dialog.setMinimumWidth(440);
    const QPalette pal = QApplication::palette();
    const bool light = pal.color(QPalette::Window).lightness() >= 128;
    const QColor accent = pal.color(QPalette::Highlight).isValid()
        ? pal.color(QPalette::Highlight)
        : (light ? QColor(QStringLiteral("#1873d1")) : QColor(QStringLiteral("#58a6c7")));
    const QColor accentFg = pal.color(QPalette::HighlightedText).isValid()
        ? pal.color(QPalette::HighlightedText)
        : (light ? QColor(Qt::white) : QColor(QStringLiteral("#0b1620")));
    dialog.setStyleSheet(QStringLiteral(R"CSS(
      QDialog { background: %1; color: %2; border: 1px solid %4; border-radius: 12px; }
      QLabel { color: %2; font-size: 13px; }
      QLineEdit { min-height: 34px; background: %3; color: %2; border: 1px solid %4; border-radius: 7px; padding: 0 10px; font-size: 13px; }
      QLineEdit:focus { border: 2px solid %5; padding: 0 9px; }
      QPushButton { min-height: 32px; background: %6; color: %2; border: 1px solid %4; border-radius: 7px; padding: 0 16px; font-weight: 550; }
      QPushButton:hover { background: %7; }
      QPushButton#primary { background: %5; color: %8; border: 1px solid %5; }
    )CSS").arg(light ? QStringLiteral("#ffffff") : QStringLiteral("#151d26"),
               light ? QStringLiteral("#17212b") : QStringLiteral("#edf5fc"),
               light ? QStringLiteral("#f4f7fa") : QStringLiteral("#111820"),
               light ? QStringLiteral("#c7d1dc") : QStringLiteral("#3a4958"),
               accent.name(QColor::HexRgb),
               light ? QStringLiteral("#edf2f7") : QStringLiteral("#232b36"),
               light ? QStringLiteral("#e1e8f0") : QStringLiteral("#2c3644"),
               accentFg.name(QColor::HexRgb)));

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 20, 20, 20);
    layout->setSpacing(14);

    auto *titleLbl = new QLabel(I18n::text(QStringLiteral("settings.site.add_third_party_cookie_site")), &dialog);
    titleLbl->setStyleSheet(QStringLiteral("font-size: 16px; font-weight: 650;"));
    layout->addWidget(titleLbl);

    auto *descLbl = new QLabel(I18n::text(QStringLiteral("settings.site.add_site_prompt_wildcard")), &dialog);
    descLbl->setWordWrap(true);
    layout->addWidget(descLbl);

    auto *edit = new QLineEdit(&dialog);
    edit->setPlaceholderText(I18n::text(QStringLiteral("settings.site.cookie_pattern_placeholder")));
    layout->addWidget(edit);

    auto *btnLayout = new QHBoxLayout;
    btnLayout->addStretch();
    auto *cancelBtn = new QPushButton(I18n::text(QStringLiteral("common.cancel")), &dialog);
    auto *addBtn = new QPushButton(I18n::text(QStringLiteral("common.add")), &dialog);
    addBtn->setObjectName(QStringLiteral("primary"));
    btnLayout->addWidget(cancelBtn);
    btnLayout->addWidget(addBtn);
    layout->addLayout(btnLayout);

    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(addBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    if (dialog.exec() == QDialog::Accepted && profileService_) {
      const QString raw = edit->text().trimmed();
      if (!raw.isEmpty()) {
        profileService_->addSitePermissionRule(key_, raw, allow);
        refresh();
      }
    }
  }

  void populateSiteList(QVBoxLayout *layout, const QStringList &origins) {
    while (QLayoutItem *item = layout->takeAt(0)) {
      if (item->widget()) delete item->widget();
      delete item;
    }
    if (origins.isEmpty()) {
      auto *emptyLabel = new QLabel(I18n::text(QStringLiteral("settings.site.no_sites_added")), layout->parentWidget());
      emptyLabel->setObjectName(QStringLiteral("settings-site-empty"));
      layout->addWidget(emptyLabel);
      return;
    }
    for (const QString &origin : origins) {
      auto *row = new QWidget(layout->parentWidget());
      row->setObjectName(QStringLiteral("settings-site-row"));
      row->setProperty("originText", origin);
      auto *rowLayout = new QHBoxLayout(row);
      rowLayout->setContentsMargins(18, 8, 18, 8);
      rowLayout->setSpacing(12);

      auto *iconLbl = new QLabel(row);
      iconLbl->setPixmap(BrowserIcons::icon(BrowserIcon::Cookie).pixmap(16, 16));
      iconLbl->setFixedSize(16, 16);
      rowLayout->addWidget(iconLbl);

      auto *originLbl = new QLabel(origin, row);
      originLbl->setObjectName(QStringLiteral("settings-site-origin"));
      originLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
      rowLayout->addWidget(originLbl, 1);

      auto *delBtn = new QPushButton(row);
      delBtn->setObjectName(QStringLiteral("settings-subpage-del-btn"));
      delBtn->setFixedSize(28, 28);
      delBtn->setCursor(Qt::PointingHandCursor);
      delBtn->setIcon(BrowserIcons::icon(BrowserIcon::Trash));
      delBtn->setIconSize(QSize(14, 14));
      delBtn->setToolTip(I18n::text(QStringLiteral("common.remove")));
      connect(delBtn, &QPushButton::clicked, this, [this, origin] {
        if (profileService_) profileService_->removeSitePermissionRule(key_, origin);
        refresh();
      });
      rowLayout->addWidget(delBtn);

      layout->addWidget(row);
    }
  }

  void onDefaultPolicyChanged(int optionId) {
    if (!profileService_ || key_.isEmpty()) return;
    if (key_ == QLatin1String("siteData")) {
      if (optionId == 0) profileService_->setSiteDataPolicy(QStringLiteral("allow"));
      else if (optionId == 2) profileService_->setSiteDataPolicy(QStringLiteral("delete_on_exit"));
      else if (optionId == 1) profileService_->setSiteDataPolicy(QStringLiteral("block"));
    } else if (key_ == QLatin1String("insecureContent")) {
      profileService_->setInsecureContentPolicy(optionId == 0 ? QStringLiteral("block") : QStringLiteral("allow"));
    }
  }

  BrowserProfileService *profileService_ = nullptr;
  std::function<void()> onBack_;
  QString key_;

  QLabel *titleLabel_ = nullptr;
  QPushButton *helpBtn_ = nullptr;
  QLineEdit *filterEdit_ = nullptr;
  QLabel *introLabel_ = nullptr;

  QFrame *defaultCard_ = nullptr;
  QButtonGroup *defaultBtnGroup_ = nullptr;
  ClickableFrame *allowFrame_ = nullptr;
  QRadioButton *radioAllow_ = nullptr;
  QLabel *allowIconLabel_ = nullptr;
  QLabel *allowTitleLabel_ = nullptr;
  ClickableFrame *middleFrame_ = nullptr;
  QRadioButton *radioMiddle_ = nullptr;
  QLabel *middleIconLabel_ = nullptr;
  QLabel *middleTitleLabel_ = nullptr;
  QLabel *middleSubLabel_ = nullptr;
  ClickableFrame *denyFrame_ = nullptr;
  QRadioButton *radioDeny_ = nullptr;
  QLabel *denyIconLabel_ = nullptr;
  QLabel *denyTitleLabel_ = nullptr;
  QLabel *denySubLabel_ = nullptr;

  QFrame *cookiesCard_ = nullptr;
  QWidget *cookiesListWidget_ = nullptr;
  QVBoxLayout *cookiesListLayout_ = nullptr;

  QFrame *reportCard_ = nullptr;
  QWidget *reportBody_ = nullptr;
  QVBoxLayout *reportLayout_ = nullptr;

  QFrame *manageSitesCard_ = nullptr;
  QLabel *manageSummaryLabel_ = nullptr;
  QPushButton *manageRefreshBtn_ = nullptr;
  QListWidget *manageSitesList_ = nullptr;
  QLabel *manageScopeLabel_ = nullptr;
  QCheckBox *siteClearCookiesCb_ = nullptr;
  QCheckBox *siteClearDataCb_ = nullptr;
  QCheckBox *siteClearCacheCb_ = nullptr;
  QPushButton *manageClearSiteBtn_ = nullptr;
  QLabel *manageStatusLabel_ = nullptr;
  bool siteClearInFlight_ = false;
};

QWidget *SettingsPage::createPrivacySection() {
  privacyStack_ = new PrivacyDynamicStackedWidget;
  privacyStack_->setObjectName(QStringLiteral("settings-privacy-stack"));

  privacySubpage_ = new PrivacyDetailSubpage(
      profileService_,
      [this] {
        if (privacyStack_) {
          privacyStack_->setCurrentIndex(0);
          privacyStack_->updateGeometry();
          QWidget *p = privacyStack_->parentWidget();
          while (p) {
            if (auto *scroll = qobject_cast<QScrollArea *>(p)) {
              scroll->verticalScrollBar()->setValue(0);
              break;
            }
            p = p->parentWidget();
          }
        }
        if (updatePrivacySubtitles_) updatePrivacySubtitles_();
        if (refreshPrivacy_) refreshPrivacy_();
      },
      privacyStack_);

  Section section = makeSection(I18n::text(QStringLiteral("settings.category.privacy")),
                                I18n::text(QStringLiteral("settings.description.privacy")));

  // Page header: the section heading with "Restore defaults" at its top right.
  QPushButton *restoreDefaultsBtn = nullptr;
  QLabel *restoreDefaultsNotice = nullptr;
  if (auto *heading = section.layout->count() > 0 ? qobject_cast<QLabel *>(section.layout->itemAt(0)->widget()) : nullptr) {
    auto *headerRow = new QWidget(section.page);
    auto *headerRowLayout = new QHBoxLayout(headerRow);
    headerRowLayout->setContentsMargins(0, 0, 0, 0);
    headerRowLayout->setSpacing(12);
    section.layout->removeWidget(heading);
    heading->setParent(headerRow);
    headerRowLayout->addWidget(heading, 1);
    restoreDefaultsBtn = new QPushButton(I18n::text(QStringLiteral("settings.privacy.restore_defaults_button")), headerRow);
    restoreDefaultsBtn->setObjectName(QStringLiteral("settings-pill-btn"));
    restoreDefaultsBtn->setProperty("dalinira-role", QStringLiteral("privacy-restore-defaults"));
    restoreDefaultsBtn->setIcon(BrowserIcons::icon(BrowserIcon::Reset));
    restoreDefaultsBtn->setIconSize(QSize(15, 15));
    restoreDefaultsBtn->setCursor(Qt::PointingHandCursor);
    restoreDefaultsBtn->setAccessibleName(restoreDefaultsBtn->text());
    headerRowLayout->addWidget(restoreDefaultsBtn, 0, Qt::AlignTop | Qt::AlignRight);
    section.layout->insertWidget(0, headerRow);

    // After a reset: what happened, and whether the Gecko host needs a restart.
    restoreDefaultsNotice = new QLabel(section.page);
    restoreDefaultsNotice->setObjectName(QStringLiteral("settings-subpage-note"));
    restoreDefaultsNotice->setProperty("dalinira-role", QStringLiteral("privacy-restore-defaults-notice"));
    restoreDefaultsNotice->setWordWrap(true);
    restoreDefaultsNotice->hide();
    section.layout->insertWidget(1, restoreDefaultsNotice);
  }

  auto openSubpage = [this](const QString &key) {
    if (privacySubpage_ && privacyStack_) {
      privacySubpage_->configure(key);
      privacyStack_->setCurrentIndex(1);
      privacyStack_->updateGeometry();
      QWidget *p = privacyStack_->parentWidget();
      while (p) {
        if (auto *scroll = qobject_cast<QScrollArea *>(p)) {
          scroll->verticalScrollBar()->setValue(0);
          break;
        }
        p = p->parentWidget();
      }
    }
  };

  auto *policy = profileService_->siteProtection() ? profileService_->siteProtection()->settings() : nullptr;
  const bool privateWindow = profileService_->isPrivate();

  // =========================================================================
  // KART 1 — DALİNİRA SİZİ KORUYOR (Sade Modern Koruma Kartı)
  // =========================================================================
  auto *heroBody = new QFrame(section.page);
  heroBody->setObjectName(QStringLiteral("settings-protection-hero"));
  auto *heroLayout = new QVBoxLayout(heroBody);
  heroLayout->setContentsMargins(22, 20, 22, 20);
  heroLayout->setSpacing(18);

  auto *heroTop = new QHBoxLayout;
  heroTop->setSpacing(14);

  auto *shieldWrap = new QFrame(heroBody);
  shieldWrap->setObjectName(QStringLiteral("settings-protection-icon-wrap"));
  shieldWrap->setFixedSize(46, 46);
  auto *shieldWrapLayout = new QHBoxLayout(shieldWrap);
  shieldWrapLayout->setContentsMargins(0, 0, 0, 0);
  auto *shieldIcon = new QLabel(shieldWrap);
  shieldIcon->setPixmap(BrowserIcons::icon(BrowserIcon::Privacy).pixmap(28, 28));
  shieldIcon->setAlignment(Qt::AlignCenter);
  shieldWrapLayout->addWidget(shieldIcon);
  heroTop->addWidget(shieldWrap, 0, Qt::AlignVCenter);

  auto *heroTextCol = new QVBoxLayout;
  heroTextCol->setSpacing(3);
  auto *heroTitle = new QLabel(I18n::text(QStringLiteral("settings.privacy.hero_title")), heroBody);
  heroTitle->setObjectName(QStringLiteral("settings-protection-title"));
  auto *heroStatusLine = new QLabel(heroBody);
  heroStatusLine->setObjectName(QStringLiteral("settings-protection-status-active"));
  heroTextCol->addWidget(heroTitle);
  heroTextCol->addWidget(heroStatusLine);
  heroTop->addLayout(heroTextCol, 1);

  auto *reportBtn = new QPushButton(I18n::text(QStringLiteral("settings.privacy.open_report")), heroBody);
  reportBtn->setObjectName(QStringLiteral("settings-pill-btn"));
  reportBtn->setCursor(Qt::PointingHandCursor);
  connect(reportBtn, &QPushButton::clicked, this, [openSubpage] {
    openSubpage(QStringLiteral("protectionReport"));
  });
  heroTop->addWidget(reportBtn, 0, Qt::AlignVCenter);
  heroLayout->addLayout(heroTop);

  auto *counterBlock = new QVBoxLayout;
  counterBlock->setSpacing(4);
  auto *heroCounterNumber = new QLabel(heroBody);
  heroCounterNumber->setObjectName(QStringLiteral("settings-protection-counter-number"));
  auto *heroCounterLabel = new QLabel(I18n::text(QStringLiteral("settings.privacy.counter_30d_label")), heroBody);
  heroCounterLabel->setObjectName(QStringLiteral("settings-protection-counter-label"));
  heroCounterLabel->setWordWrap(true);
  auto *heroCounterNote = new QLabel(heroBody);
  heroCounterNote->setObjectName(QStringLiteral("settings-protection-counter-note"));
  heroCounterNote->setWordWrap(true);
  counterBlock->addWidget(heroCounterNumber);
  counterBlock->addWidget(heroCounterLabel);
  counterBlock->addWidget(heroCounterNote);
  heroLayout->addLayout(counterBlock);

  section.layout->addWidget(heroBody);

  // =========================================================================
  // KART 2 — GELİŞMİŞ İZLEME KORUMASI (Firefox Nightly–aligned ETP Modes)
  // =========================================================================
  auto *etpCard = makeCard(section.page, I18n::text(QStringLiteral("settings.privacy.etp_card")));

  auto *siteProtectionSwitch = new GlowToggleSwitch(etpCard);
  siteProtectionSwitch->setObjectName(QStringLiteral("settings-privacy-site-protection"));
  siteProtectionSwitch->setAccessibleName(I18n::text(QStringLiteral("lang_password.site_protection")));
  siteProtectionSwitch->setChecked(policy ? policy->protectionEnabled() : dalinira::privacy::kDefaultSiteProtectionEnabled);
  addRow(etpCard, settingRow(
      etpCard,
      I18n::text(QStringLiteral("lang_password.site_protection")),
      I18n::text(QStringLiteral("settings.privacy.site_protection_desc")),
      siteProtectionSwitch,
      BrowserIcon::Privacy,
      true));
  if (policy) {
    connect(siteProtectionSwitch, &QCheckBox::toggled, policy, &SiteProtectionSettings::setProtectionEnabled);
  }

  // Selectable ETP mode cards: Standard / Strict / Custom
  auto *etpModesWrap = new QWidget(etpCard);
  auto *etpModesLayout = new QVBoxLayout(etpModesWrap);
  etpModesLayout->setContentsMargins(18, 12, 18, 10);
  etpModesLayout->setSpacing(10);

  auto *etpModeGroup = new QButtonGroup(etpModesWrap);
  struct EtpModeCard {
    ClickableFrame *frame = nullptr;
    QRadioButton *radio = nullptr;
  };
  const auto makeEtpCard = [etpModesWrap, etpModeGroup](int id,
                                                        const QString &titleKey,
                                                        const QString &descKey,
                                                        const QString &badgeKey = {}) -> EtpModeCard {
    auto *card = new ClickableFrame(etpModesWrap);
    card->setObjectName(QStringLiteral("settings-mode-card"));
    card->setCursor(Qt::PointingHandCursor);
    auto *lay = new QHBoxLayout(card);
    lay->setContentsMargins(14, 12, 14, 12);
    lay->setSpacing(12);
    auto *radio = new QRadioButton(card);
    etpModeGroup->addButton(radio, id);
    lay->addWidget(radio, 0, Qt::AlignTop);
    auto *col = new QVBoxLayout;
    col->setSpacing(4);
    auto *titleRow = new QHBoxLayout;
    titleRow->setSpacing(8);
    auto *title = new QLabel(I18n::text(titleKey), card);
    title->setObjectName(QStringLiteral("settings-mode-title"));
    titleRow->addWidget(title);
    if (!badgeKey.isEmpty()) {
      auto *badge = new QLabel(I18n::text(badgeKey), card);
      badge->setObjectName(QStringLiteral("settings-mode-badge"));
      titleRow->addWidget(badge);
    }
    titleRow->addStretch(1);
    col->addLayout(titleRow);
    auto *desc = new QLabel(I18n::text(descKey), card);
    desc->setObjectName(QStringLiteral("settings-mode-desc"));
    desc->setWordWrap(true);
    col->addWidget(desc);
    lay->addLayout(col, 1);
    card->clicked = [radio] { radio->click(); };
    return {card, radio};
  };

  const EtpModeCard standardCard = makeEtpCard(
      0,
      QStringLiteral("settings.privacy.etp_mode_standard"),
      QStringLiteral("settings.privacy.etp_mode_standard_desc"),
      QStringLiteral("settings.privacy.etp_mode_standard_badge"));
  standardCard.radio->setObjectName(QStringLiteral("settings-privacy-etp-standard"));
  etpModesLayout->addWidget(standardCard.frame);

  const EtpModeCard strictCard = makeEtpCard(
      1,
      QStringLiteral("settings.privacy.etp_mode_strict"),
      QStringLiteral("settings.privacy.etp_mode_strict_desc"));
  strictCard.radio->setObjectName(QStringLiteral("settings-privacy-etp-strict"));
  etpModesLayout->addWidget(strictCard.frame);

  auto *strictWarning = new QLabel(I18n::text(QStringLiteral("settings.privacy.etp_strict_warning")), etpModesWrap);
  strictWarning->setObjectName(QStringLiteral("settings-warning-banner"));
  strictWarning->setWordWrap(true);
  etpModesLayout->addWidget(strictWarning);

  const EtpModeCard customCard = makeEtpCard(
      2,
      QStringLiteral("settings.privacy.etp_mode_custom"),
      QStringLiteral("settings.privacy.etp_mode_custom_desc"));
  customCard.radio->setObjectName(QStringLiteral("settings-privacy-etp-custom"));
  etpModesLayout->addWidget(customCard.frame);

  // Custom ETP granular controls panel (visible when "custom" mode is selected)
  auto *customEtpPanel = new QFrame(etpModesWrap);
  customEtpPanel->setObjectName(QStringLiteral("settings-mode-card"));
  auto *customEtpLayout = new QVBoxLayout(customEtpPanel);
  customEtpLayout->setContentsMargins(0, 4, 0, 4);
  customEtpLayout->setSpacing(0);

  auto *customTrackersCombo = new QComboBox(customEtpPanel);
  customTrackersCombo->setObjectName(QStringLiteral("settings-privacy-custom-trackers"));
  customTrackersCombo->addItem(I18n::text(QStringLiteral("settings.privacy.etp_scope_all")), QStringLiteral("all"));
  customTrackersCombo->addItem(I18n::text(QStringLiteral("settings.privacy.etp_scope_pbm")), QStringLiteral("pbm_only"));
  customTrackersCombo->addItem(I18n::text(QStringLiteral("settings.privacy.etp_scope_off")), QStringLiteral("off"));
  connect(customTrackersCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this, customTrackersCombo](int idx) {
            if (idx >= 0) profileService_->setEtpCustomTrackers(customTrackersCombo->itemData(idx).toString());
          });
  customEtpLayout->addWidget(settingRow(
      customEtpPanel,
      I18n::text(QStringLiteral("settings.privacy.etp_custom_trackers")),
      I18n::text(QStringLiteral("settings.privacy.etp_custom_trackers_desc")),
      customTrackersCombo,
      BrowserIcon::Privacy,
      true));

  auto *customCookiesCombo = new QComboBox(customEtpPanel);
  customCookiesCombo->setObjectName(QStringLiteral("settings-privacy-custom-cookies"));
  customCookiesCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_total_protection")), QStringLiteral("partition_foreign"));
  customCookiesCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_block_third_party")), QStringLiteral("third_party"));
  customCookiesCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_block_trackers")), QStringLiteral("reject_trackers"));
  customCookiesCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_block_all")), QStringLiteral("block_all"));
  customCookiesCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_allow_all")), QStringLiteral("allow_all"));
  connect(customCookiesCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this, customCookiesCombo](int idx) {
            if (idx >= 0) profileService_->setCookiePolicy(customCookiesCombo->itemData(idx).toString());
          });
  customEtpLayout->addWidget(settingRow(
      customEtpPanel,
      I18n::text(QStringLiteral("settings.content.block_cookies")),
      I18n::text(QStringLiteral("settings.content.cookie_settings_desc")),
      customCookiesCombo,
      BrowserIcon::Cookie,
      true));

  auto *customCryptominersSwitch = new GlowToggleSwitch(customEtpPanel);
  customCryptominersSwitch->setObjectName(QStringLiteral("settings-privacy-custom-cryptominers"));
  customCryptominersSwitch->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.etp_custom_cryptominers")));
  connect(customCryptominersSwitch, &QCheckBox::toggled, profileService_,
          &BrowserProfileService::setEtpCustomCryptominers);
  customEtpLayout->addWidget(settingRow(
      customEtpPanel,
      I18n::text(QStringLiteral("settings.privacy.etp_custom_cryptominers")),
      I18n::text(QStringLiteral("settings.privacy.etp_custom_cryptominers_desc")),
      customCryptominersSwitch,
      BrowserIcon::Privacy,
      true));

  auto *customKnownFpSwitch = new GlowToggleSwitch(customEtpPanel);
  customKnownFpSwitch->setObjectName(QStringLiteral("settings-privacy-custom-known-fp"));
  customKnownFpSwitch->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.etp_custom_known_fp")));
  connect(customKnownFpSwitch, &QCheckBox::toggled, profileService_,
          &BrowserProfileService::setEtpCustomKnownFingerprinters);
  customEtpLayout->addWidget(settingRow(
      customEtpPanel,
      I18n::text(QStringLiteral("settings.privacy.etp_custom_known_fp")),
      I18n::text(QStringLiteral("settings.privacy.etp_custom_known_fp_desc")),
      customKnownFpSwitch,
      BrowserIcon::Privacy,
      true));

  auto *customSuspectedFpCombo = new QComboBox(customEtpPanel);
  customSuspectedFpCombo->setObjectName(QStringLiteral("settings-privacy-custom-suspected-fp"));
  customSuspectedFpCombo->addItem(I18n::text(QStringLiteral("settings.privacy.etp_scope_all")), QStringLiteral("all"));
  customSuspectedFpCombo->addItem(I18n::text(QStringLiteral("settings.privacy.etp_scope_pbm")), QStringLiteral("pbm_only"));
  customSuspectedFpCombo->addItem(I18n::text(QStringLiteral("settings.privacy.etp_scope_off")), QStringLiteral("off"));
  connect(customSuspectedFpCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
          [this, customSuspectedFpCombo](int idx) {
            if (idx >= 0) profileService_->setEtpCustomSuspectedFingerprinters(customSuspectedFpCombo->itemData(idx).toString());
          });
  customEtpLayout->addWidget(settingRow(
      customEtpPanel,
      I18n::text(QStringLiteral("settings.privacy.etp_custom_suspected_fp")),
      I18n::text(QStringLiteral("settings.privacy.etp_custom_suspected_fp_desc")),
      customSuspectedFpCombo,
      BrowserIcon::Privacy,
      true));

  etpModesLayout->addWidget(customEtpPanel);
  addRow(etpCard, etpModesWrap);

  // Optional standard (bundled) font set under Sıkı (ETP strict with Katı
  // off). Off by default; under Katı the Katı switch below governs instead.
  auto *sikiFontsSwitch = new GlowToggleSwitch(etpCard);
  sikiFontsSwitch->setObjectName(QStringLiteral("settings-privacy-standard-fonts-siki"));
  sikiFontsSwitch->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.standard_fonts_siki_title")));
  sikiFontsSwitch->setChecked(profileService_->isStandardFontsSikiEnabled());
  sikiFontsSwitch->setEnabled(profileService_->etpMode() == QLatin1String("strict") &&
                              !profileService_->isStrictResistFingerprintingEnabled());
  addRow(etpCard, settingRow(
      etpCard,
      I18n::text(QStringLiteral("settings.privacy.standard_fonts_siki_title")),
      I18n::text(QStringLiteral("settings.privacy.standard_fonts_siki_desc")),
      sikiFontsSwitch,
      BrowserIcon::Privacy,
      true));
  connect(sikiFontsSwitch, &QCheckBox::toggled, profileService_,
          &BrowserProfileService::setStandardFontsSikiEnabled);
  auto *sikiFontsNote = new QLabel(etpCard);
  sikiFontsNote->setObjectName(QStringLiteral("settings-subpage-note"));
  sikiFontsNote->setProperty("dalinira-role", QStringLiteral("standard-fonts-siki-note"));
  sikiFontsNote->setWordWrap(true);
  sikiFontsNote->hide();
  cardLayout(etpCard)->addWidget(sikiFontsNote);
  auto *sikiFontsState = new QLabel(etpCard);
  sikiFontsState->setObjectName(QStringLiteral("settings-subpage-note"));
  sikiFontsState->setProperty("dalinira-role", QStringLiteral("standard-fonts-siki-state"));
  sikiFontsState->setWordWrap(true);
  sikiFontsState->hide();
  cardLayout(etpCard)->addWidget(sikiFontsState);

  connect(etpModeGroup, &QButtonGroup::idClicked, this, [this](int id) {
    if (id == 0) profileService_->setEtpMode(QStringLiteral("standard"));
    else if (id == 1) profileService_->setEtpMode(QStringLiteral("strict"));
    else if (id == 2) profileService_->setEtpMode(QStringLiteral("custom"));
  });

  auto *gpcSwitch = new GlowToggleSwitch(etpCard);
  gpcSwitch->setObjectName(QStringLiteral("settings-privacy-gpc"));
  gpcSwitch->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.gpc_title")));
  gpcSwitch->setChecked(profileService_->isGlobalPrivacyControlEnabled());
  addRow(etpCard, settingRow(
      etpCard,
      I18n::text(QStringLiteral("settings.privacy.gpc_title")),
      I18n::text(QStringLiteral("settings.privacy.gpc_desc")),
      gpcSwitch,
      BrowserIcon::Privacy,
      true));
  connect(gpcSwitch, &QCheckBox::toggled, profileService_, &BrowserProfileService::setGlobalPrivacyControlEnabled);

  auto *stripTrackingSwitch = new GlowToggleSwitch(etpCard);
  stripTrackingSwitch->setObjectName(QStringLiteral("settings-privacy-strip-tracking"));
  stripTrackingSwitch->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.strip_tracking_params")));
  stripTrackingSwitch->setChecked(profileService_->stripsTrackingParameters());
  addRow(etpCard, settingRow(
      etpCard,
      I18n::text(QStringLiteral("settings.privacy.strip_tracking_params")),
      I18n::text(QStringLiteral("settings.privacy.strip_tracking_params_desc")),
      stripTrackingSwitch,
      BrowserIcon::Privacy,
      true));
  connect(stripTrackingSwitch, &QCheckBox::toggled, profileService_, &BrowserProfileService::setStripsTrackingParameters);

  GlowToggleSwitch *cookieNoticesSwitch = nullptr;
  if (!privateWindow) {
    cookieNoticesSwitch = new GlowToggleSwitch(etpCard);
    cookieNoticesSwitch->setObjectName(QStringLiteral("settings-privacy-cookie-notices"));
    cookieNoticesSwitch->setAccessibleName(I18n::text(QStringLiteral("lang_password.cookie_notices")));
    cookieNoticesSwitch->setChecked(policy ? policy->hidesCookieNotices() : dalinira::privacy::kDefaultHideCookieNotices);
    addRow(etpCard, settingRow(
        etpCard,
        I18n::text(QStringLiteral("lang_password.cookie_notices")),
        I18n::text(QStringLiteral("settings.privacy.cookie_notices_desc")),
        cookieNoticesSwitch,
        BrowserIcon::Cookie,
        true));
    if (policy) {
      connect(cookieNoticesSwitch, &QCheckBox::toggled, policy, &SiteProtectionSettings::setHidesCookieNotices);
    }
  }

  auto *autoReloadSwitch = new GlowToggleSwitch(etpCard);
  autoReloadSwitch->setObjectName(QStringLiteral("settings-privacy-auto-reload"));
  autoReloadSwitch->setAccessibleName(I18n::text(QStringLiteral("lang_password.auto_reload")));
  autoReloadSwitch->setChecked(policy ? policy->autoReload() : dalinira::privacy::kDefaultSiteProtectionAutoReload);
  addRow(etpCard, settingRow(
      etpCard,
      I18n::text(QStringLiteral("lang_password.auto_reload")),
      I18n::text(QStringLiteral("settings.privacy.auto_reload_desc")),
      autoReloadSwitch,
      BrowserIcon::Reload,
      true));
  if (policy) {
    connect(autoReloadSwitch, &QCheckBox::toggled, policy, &SiteProtectionSettings::setAutoReload);
  }

  auto *liveApplyNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.etp_live_apply_note")), etpCard);
  liveApplyNote->setObjectName(QStringLiteral("settings-subpage-note"));
  liveApplyNote->setWordWrap(true);
  cardLayout(etpCard)->addWidget(liveApplyNote);

  auto *ublockNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.ublock_separation_note")), etpCard);
  ublockNote->setObjectName(QStringLiteral("settings-subpage-note"));
  ublockNote->setWordWrap(true);
  cardLayout(etpCard)->addWidget(ublockNote);

  section.layout->addWidget(etpCard);

  // =========================================================================
  // KART 3 — ÇEREZLER VE GEZİNTİ VERİLERİ (Cookies & Browsing Data)
  // =========================================================================
  auto *cookiesDataCard = makeCard(section.page, I18n::text(QStringLiteral("settings.privacy.cookies_data_card")));

  auto *cookiePolicyCombo = new QComboBox(cookiesDataCard);
  cookiePolicyCombo->setObjectName(QStringLiteral("settings-privacy-cookie-policy"));
  cookiePolicyCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_total_protection")), QStringLiteral("partition_foreign"));
  cookiePolicyCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_block_third_party")), QStringLiteral("third_party"));
  cookiePolicyCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_block_trackers")), QStringLiteral("reject_trackers"));
  cookiePolicyCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_block_all")), QStringLiteral("block_all"));
  cookiePolicyCombo->addItem(I18n::text(QStringLiteral("settings.privacy.cookies_allow_all")), QStringLiteral("allow_all"));
  const int cIdx = cookiePolicyCombo->findData(profileService_->cookiePolicy());
  cookiePolicyCombo->setCurrentIndex(cIdx >= 0 ? cIdx : 1);
  connect(cookiePolicyCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, cookiePolicyCombo](int idx) {
    if (idx >= 0) profileService_->setCookiePolicy(cookiePolicyCombo->itemData(idx).toString());
  });
  addRow(cookiesDataCard, settingRow(
      cookiesDataCard,
      I18n::text(QStringLiteral("settings.content.block_cookies")),
      I18n::text(QStringLiteral("settings.content.cookie_settings_desc")),
      cookiePolicyCombo,
      BrowserIcon::Cookie,
      true));

  const auto getThirdPartyCookiesSub = [this] {
    const int count = profileService_->allowedOrigins(QStringLiteral("thirdPartyCookies")).size();
    return I18n::text(QStringLiteral("settings.privacy.cookie_exceptions_count")).arg(count);
  };
  InteractiveSettingRowResult thirdPartyCookiesRow = makeInteractiveSettingRow(
      cookiesDataCard, BrowserIcon::Cookie, I18n::text(QStringLiteral("settings.site.third_party_cookies")),
      getThirdPartyCookiesSub(),
      [openSubpage] { openSubpage(QStringLiteral("thirdPartyCookies")); });
  addRow(cookiesDataCard, thirdPartyCookiesRow.frame);

  const auto getSiteDataSub = [this] {
    const QString pol = profileService_->siteDataPolicy();
    if (pol == QLatin1String("delete_on_exit")) return I18n::text(QStringLiteral("settings.site.on_device_data_clear_on_exit"));
    if (pol == QLatin1String("block")) return I18n::text(QStringLiteral("settings.privacy.on_device_data_blocked"));
    return I18n::text(QStringLiteral("settings.privacy.on_device_data_allowed"));
  };
  InteractiveSettingRowResult siteDataRow = makeInteractiveSettingRow(
      cookiesDataCard, BrowserIcon::SiteData, I18n::text(QStringLiteral("settings.site.on_device_data")),
      getSiteDataSub(),
      [openSubpage] { openSubpage(QStringLiteral("siteData")); });
  addRow(cookiesDataCard, siteDataRow.frame);

  InteractiveSettingRowResult manageSiteDataRow = makeInteractiveSettingRow(
      cookiesDataCard, BrowserIcon::SiteData,
      I18n::text(QStringLiteral("settings.privacy.manage_site_data_title")),
      I18n::text(QStringLiteral("settings.privacy.manage_site_data_desc")),
      [openSubpage] { openSubpage(QStringLiteral("manageSiteData")); });
  addRow(cookiesDataCard, manageSiteDataRow.frame);

  // Real on-demand Gecko storage & cache measurement row (never blocks UI thread)
  auto *refreshStorageBtn = new QPushButton(I18n::text(QStringLiteral("settings.privacy.refresh_storage_btn")), cookiesDataCard);
  refreshStorageBtn->setObjectName(QStringLiteral("settings-privacy-refresh-storage"));
  refreshStorageBtn->setCursor(Qt::PointingHandCursor);
  auto *storageRow = settingRow(
      cookiesDataCard,
      I18n::text(QStringLiteral("settings.privacy.storage_usage_title")),
      I18n::text(QStringLiteral("settings.privacy.storage_usage_prompt")),
      refreshStorageBtn,
      BrowserIcon::SiteData,
      true);
  QLabel *storageDescLabel = nullptr;
  for (QLabel *lbl : storageRow->findChildren<QLabel *>()) {
    if (lbl->objectName() == QLatin1String("settings-row-description")) {
      storageDescLabel = lbl;
      break;
    }
  }
  addRow(cookiesDataCard, storageRow);

  const auto runStorageMeasurement = [this, refreshStorageBtn, storageDescLabel] {
    if (!profileService_ || !storageDescLabel) return;
    refreshStorageBtn->setEnabled(false);
    storageDescLabel->setText(I18n::text(QStringLiteral("settings.privacy.storage_usage_loading")));
    QPointer<SettingsPage> guard(this);
    QPointer<QPushButton> btnGuard(refreshStorageBtn);
    QPointer<QLabel> lblGuard(storageDescLabel);
    profileService_->querySiteDataUsage([guard, btnGuard, lblGuard](bool ok, const QJsonObject &data, const QString &error) {
      if (!guard || !btnGuard || !lblGuard) return;
      btnGuard->setEnabled(true);
      if (!ok) {
        lblGuard->setText(I18n::text(QStringLiteral("settings.privacy.storage_usage_failed")).arg(error));
        return;
      }
      const bool quotaOk = data.value(QStringLiteral("quotaAvailable")).toBool();
      const bool cacheOk = data.value(QStringLiteral("cacheAvailable")).toBool();
      const qint64 siteBytes = quotaOk ? data.value(QStringLiteral("totalSiteBytes")).toInteger(0) : -1;
      const qint64 cacheBytes = cacheOk ? data.value(QStringLiteral("cacheBytes")).toInteger(-1) : -1;
      const int totalCookies = data.value(QStringLiteral("totalCookies")).toInt(0);
      const int totalSites = data.value(QStringLiteral("totalSitesCount")).toInt(0);
      lblGuard->setText(I18n::text(QStringLiteral("settings.privacy.storage_usage_summary"))
                            .arg(formatByteSize(siteBytes))
                            .arg(totalSites)
                            .arg(totalCookies)
                            .arg(formatByteSize(cacheBytes)));
    });
  };
  connect(refreshStorageBtn, &QPushButton::clicked, this, runStorageMeasurement);

  // Unified Firefox-style Clear Browsing Data dialog (safe, explicit confirmation, unchecked by default)
  auto *clearDataBtn = new QPushButton(I18n::text(QStringLiteral("settings.privacy.clear_data_btn")), cookiesDataCard);
  clearDataBtn->setObjectName(QStringLiteral("settings-privacy-clear-data-btn"));
  clearDataBtn->setProperty("danger", true);
  clearDataBtn->setCursor(Qt::PointingHandCursor);
  addRow(cookiesDataCard, settingRow(
      cookiesDataCard,
      I18n::text(QStringLiteral("settings.privacy.clear_data_title")),
      I18n::text(QStringLiteral("settings.privacy.clear_data_desc")),
      clearDataBtn,
      BrowserIcon::Trash,
      true));

  connect(clearDataBtn, &QPushButton::clicked, this, [this, runStorageMeasurement] {
    if (!profileService_) return;
    QDialog dialog(this);
    dialog.setWindowTitle(I18n::text(QStringLiteral("settings.privacy.clear_data_title")));
    dialog.setWindowFlags(dialog.windowFlags() & ~Qt::WindowContextHelpButtonHint);
    dialog.setMinimumWidth(480);
    dialog.setStyleSheet(themedDialogCss());

    auto *lay = new QVBoxLayout(&dialog);
    lay->setContentsMargins(20, 20, 20, 20);
    lay->setSpacing(12);

    auto *title = new QLabel(I18n::text(QStringLiteral("settings.privacy.clear_data_title")), &dialog);
    title->setStyleSheet(QStringLiteral("font-size: 16px; font-weight: 650;"));
    lay->addWidget(title);

    auto *rangeRow = new QHBoxLayout;
    auto *rangeLbl = new QLabel(I18n::text(QStringLiteral("settings.privacy.clear_time_range")), &dialog);
    auto *rangeCombo = new QComboBox(&dialog);
    rangeCombo->addItem(I18n::text(QStringLiteral("settings.privacy.range_hour")), QStringLiteral("hour"));
    rangeCombo->addItem(I18n::text(QStringLiteral("settings.privacy.range_day")), QStringLiteral("day"));
    rangeCombo->addItem(I18n::text(QStringLiteral("settings.privacy.range_week")), QStringLiteral("week"));
    rangeCombo->addItem(I18n::text(QStringLiteral("settings.privacy.range_all")), QStringLiteral("all"));
    rangeCombo->setCurrentIndex(0);
    rangeRow->addWidget(rangeLbl, 1);
    rangeRow->addWidget(rangeCombo);
    lay->addLayout(rangeRow);

    const bool geckoClearSupported = profileService_->supportsProfileWideDataClearing();
    // All checkboxes start UNCHECKED by default so the user explicitly chooses what to clear.
    auto *cookiesCb = new QCheckBox(I18n::text(QStringLiteral("settings.privacy.clear_opt_cookies")), &dialog);
    auto *siteDataCb = new QCheckBox(I18n::text(QStringLiteral("settings.privacy.clear_opt_site_data")), &dialog);
    auto *cacheCb = new QCheckBox(I18n::text(QStringLiteral("settings.privacy.clear_opt_cache")), &dialog);
    auto *historyCb = new QCheckBox(I18n::text(QStringLiteral("settings.privacy.clear_opt_history")), &dialog);
    auto *permsCb = new QCheckBox(I18n::text(QStringLiteral("settings.privacy.clear_opt_permissions")), &dialog);
    for (auto *cb : {cookiesCb, siteDataCb, cacheCb}) {
      cb->setChecked(false);
      cb->setEnabled(geckoClearSupported);
      if (!geckoClearSupported) cb->setToolTip(I18n::text(QStringLiteral("settings.privacy.profile_clear_unavailable")));
    }
    historyCb->setChecked(false);
    permsCb->setChecked(false);
    lay->addWidget(cookiesCb);
    lay->addWidget(siteDataCb);
    lay->addWidget(cacheCb);
    lay->addWidget(historyCb);
    lay->addWidget(permsCb);

    auto *rangeLimitNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.clear_range_limitation_note")), &dialog);
    rangeLimitNote->setObjectName(QStringLiteral("settings-warning-banner"));
    rangeLimitNote->setWordWrap(true);
    rangeLimitNote->hide();
    lay->addWidget(rangeLimitNote);

    auto *safeNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.clear_safe_guarantee_note")), &dialog);
    safeNote->setWordWrap(true);
    safeNote->setStyleSheet(QStringLiteral("font-size: 12px; opacity: 0.85;"));
    lay->addWidget(safeNote);

    auto *statusLbl = new QLabel(&dialog);
    statusLbl->setWordWrap(true);
    statusLbl->hide();
    lay->addWidget(statusLbl);

    auto *btns = new QHBoxLayout;
    btns->addStretch(1);
    auto *cancelBtn = new QPushButton(I18n::text(QStringLiteral("common.cancel")), &dialog);
    auto *confirmBtn = new QPushButton(I18n::text(QStringLiteral("common.clear")), &dialog);
    confirmBtn->setObjectName(QStringLiteral("danger"));
    confirmBtn->setEnabled(false);
    btns->addWidget(cancelBtn);
    btns->addWidget(confirmBtn);
    lay->addLayout(btns);

    bool inFlight = false;
    const auto updateState = [&] {
      const bool any = cookiesCb->isChecked() || siteDataCb->isChecked() || cacheCb->isChecked() ||
                       historyCb->isChecked() || permsCb->isChecked();
      const bool partialRange = rangeCombo->currentData().toString() != QLatin1String("all");
      rangeLimitNote->setVisible(partialRange && (cacheCb->isChecked() || permsCb->isChecked()));
      confirmBtn->setEnabled(!inFlight && any);
      cancelBtn->setEnabled(!inFlight);
    };
    for (auto *cb : {cookiesCb, siteDataCb, cacheCb, historyCb, permsCb}) {
      connect(cb, &QCheckBox::toggled, &dialog, updateState);
    }
    connect(rangeCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, updateState);
    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(confirmBtn, &QPushButton::clicked, &dialog, [&] {
      if (inFlight) return;
      const bool doCookies = cookiesCb->isChecked();
      const bool doSiteData = siteDataCb->isChecked();
      const bool doCache = cacheCb->isChecked();
      const bool doHistory = historyCb->isChecked();
      const bool doPerms = permsCb->isChecked();
      if (!doCookies && !doSiteData && !doCache && !doHistory && !doPerms) return;

      QStringList scopes;
      if (doCookies) scopes << I18n::text(QStringLiteral("settings.privacy.clear_opt_cookies"));
      if (doSiteData) scopes << I18n::text(QStringLiteral("settings.privacy.clear_opt_site_data"));
      if (doCache) scopes << I18n::text(QStringLiteral("settings.privacy.clear_opt_cache"));
      if (doHistory) scopes << I18n::text(QStringLiteral("settings.privacy.clear_opt_history"));
      if (doPerms) scopes << I18n::text(QStringLiteral("settings.privacy.clear_opt_permissions"));

      const QString rangeKey = rangeCombo->currentData().toString();
      const QString rangeLabel = rangeCombo->currentText();
      if (QMessageBox::question(
              &dialog,
              I18n::text(QStringLiteral("settings.privacy.clear_data_title")),
              I18n::text(QStringLiteral("settings.privacy.clear_confirm_prompt"))
                  .arg(rangeLabel, scopes.join(QStringLiteral(", ")))) != QMessageBox::Yes) {
        return;
      }

      inFlight = true;
      updateState();
      statusLbl->setText(I18n::text(QStringLiteral("settings.privacy.clear_in_progress")));
      statusLbl->show();

      const auto finishLocalAndClose = [&, doHistory, doPerms, rangeKey](bool geckoOk, const QString &geckoErr) {
        if (doHistory) {
          if (rangeKey == QLatin1String("all")) {
            profileService_->clearHistory();
          } else {
            const qint64 secs = rangeKey == QLatin1String("hour") ? 3600
                              : rangeKey == QLatin1String("day") ? 86400 : 7 * 86400;
            profileService_->clearHistorySince(QDateTime::currentDateTimeUtc().addSecs(-secs));
          }
        }
        if (doPerms) {
          profileService_->resetAllSitePermissions();
        }
        inFlight = false;
        if (geckoOk) {
          QMessageBox::information(&dialog,
                                   I18n::text(QStringLiteral("settings.privacy.clear_data_title")),
                                   I18n::text(QStringLiteral("settings.privacy.clear_done_ok")));
          dialog.accept();
          runStorageMeasurement();
        } else {
          statusLbl->setText(I18n::text(QStringLiteral("settings.privacy.clear_done_partial")).arg(geckoErr));
          updateState();
        }
      };

      if (doCookies || doSiteData || doCache) {
        QPointer<QDialog> dlgGuard(&dialog);
        profileService_->clearBrowsingData(
            doCookies, doSiteData, doCache, rangeKey,
            [dlgGuard, finishLocalAndClose](bool ok, const QJsonObject &, const QString &err) {
              if (!dlgGuard) return;
              finishLocalAndClose(ok, err);
            });
      } else {
        finishLocalAndClose(true, {});
      }
    });

    dialog.exec();
  });

  auto *clearHistoryBtn = new QPushButton(I18n::text(QStringLiteral("common.clear")), cookiesDataCard);
  clearHistoryBtn->setProperty("danger", true);
  clearHistoryBtn->setCursor(Qt::PointingHandCursor);
  addRow(cookiesDataCard, settingRow(
      cookiesDataCard,
      I18n::text(QStringLiteral("settings.privacy.clear_history")),
      I18n::text(QStringLiteral("settings.privacy.clear_history_desc")),
      clearHistoryBtn,
      BrowserIcon::History,
      true));
  connect(clearHistoryBtn, &QPushButton::clicked, this, [this] {
    if (QMessageBox::question(this,
                              I18n::text(QStringLiteral("settings.privacy.clear_history")),
                              I18n::text(QStringLiteral("settings.privacy.clear_history_confirm"))) == QMessageBox::Yes) {
      profileService_->clearHistory();
    }
  });

  auto *diskUsageNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.storage_scope_note")), cookiesDataCard);
  diskUsageNote->setObjectName(QStringLiteral("settings-subpage-note"));
  diskUsageNote->setWordWrap(true);
  cardLayout(cookiesDataCard)->addWidget(diskUsageNote);

  section.layout->addWidget(cookiesDataCard);

  // =========================================================================
  // KART 4 — HTTPS VE BAĞLANTI GÜVENLİĞİ (HTTPS, Mixed Content & Secure DNS)
  // =========================================================================
  auto *httpsCard = makeCard(section.page, I18n::text(QStringLiteral("settings.privacy.https_security_card")));

  auto *httpsSwitch = new GlowToggleSwitch(httpsCard);
  httpsSwitch->setObjectName(QStringLiteral("settings-privacy-https-default"));
  httpsSwitch->setAccessibleName(I18n::text(QStringLiteral("shield.upgrade_https")));
  httpsSwitch->setChecked(policy ? policy->httpsByDefault() : dalinira::privacy::kDefaultHttpsByDefault);
  addRow(httpsCard, settingRow(
      httpsCard,
      I18n::text(QStringLiteral("shield.upgrade_https")),
      I18n::text(QStringLiteral("settings.privacy.https_upgrade_desc")),
      httpsSwitch,
      BrowserIcon::Privacy,
      true));
  if (policy) {
    connect(httpsSwitch, &QCheckBox::toggled, policy, &SiteProtectionSettings::setHttpsByDefault);
  }

  auto *httpsOnlyCombo = new QComboBox(httpsCard);
  httpsOnlyCombo->setObjectName(QStringLiteral("settings-privacy-https-only"));
  httpsOnlyCombo->addItem(I18n::text(QStringLiteral("settings.privacy.https_only_off")), QStringLiteral("off"));
  httpsOnlyCombo->addItem(I18n::text(QStringLiteral("settings.privacy.https_only_pbm")), QStringLiteral("pbm_only"));
  httpsOnlyCombo->addItem(I18n::text(QStringLiteral("settings.privacy.https_only_all")), QStringLiteral("all"));
  const int hoIdx = httpsOnlyCombo->findData(profileService_->httpsOnlyMode());
  httpsOnlyCombo->setCurrentIndex(hoIdx >= 0 ? hoIdx : 0);
  connect(httpsOnlyCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, httpsOnlyCombo](int idx) {
    if (idx >= 0) profileService_->setHttpsOnlyMode(httpsOnlyCombo->itemData(idx).toString());
  });
  addRow(httpsCard, settingRow(
      httpsCard,
      I18n::text(QStringLiteral("settings.privacy.https_only_title")),
      I18n::text(QStringLiteral("settings.privacy.https_only_desc")),
      httpsOnlyCombo,
      BrowserIcon::Privacy,
      true));

  const auto getInsecureContentSub = [this] {
    return profileService_->insecureContentPolicy() == QLatin1String("allow")
        ? I18n::text(QStringLiteral("settings.site.insecure_content_allow_all"))
        : I18n::text(QStringLiteral("settings.privacy.insecure_content_blocked"));
  };
  InteractiveSettingRowResult insecureContentRow = makeInteractiveSettingRow(
      httpsCard, BrowserIcon::InsecureContent, I18n::text(QStringLiteral("settings.site.insecure_content")),
      getInsecureContentSub(),
      [openSubpage] { openSubpage(QStringLiteral("insecureContent")); });
  addRow(httpsCard, insecureContentRow.frame);

  // Secure DNS (DNS-over-HTTPS)
  auto *dnsModeCombo = new QComboBox(httpsCard);
  dnsModeCombo->setObjectName(QStringLiteral("settings-privacy-dns-mode"));
  dnsModeCombo->addItem(I18n::text(QStringLiteral("settings.privacy.dns_system_default")), QStringLiteral("system"));
  dnsModeCombo->addItem(I18n::text(QStringLiteral("settings.privacy.dns_automatic")), QStringLiteral("fallback"));
  dnsModeCombo->addItem(I18n::text(QStringLiteral("settings.privacy.dns_always_secure")), QStringLiteral("secure"));
  const int dIdx = dnsModeCombo->findData(profileService_->secureDnsMode());
  if (dIdx >= 0) dnsModeCombo->setCurrentIndex(dIdx);
  addRow(httpsCard, settingRow(
      httpsCard,
      I18n::text(QStringLiteral("settings.privacy.dns_mode")),
      I18n::text(QStringLiteral("settings.privacy.dns_mode_desc")),
      dnsModeCombo,
      BrowserIcon::Privacy,
      true));

  auto *dnsProviderCombo = new QComboBox(httpsCard);
  dnsProviderCombo->addItem(QStringLiteral("Cloudflare (1.1.1.1)"), QStringLiteral("https://cloudflare-dns.com/dns-query"));
  dnsProviderCombo->addItem(QStringLiteral("Google Public DNS (8.8.8.8)"), QStringLiteral("https://dns.google/dns-query"));
  dnsProviderCombo->addItem(QStringLiteral("Quad9 (9.9.9.9)"), QStringLiteral("https://dns.quad9.net/dns-query"));
  dnsProviderCombo->addItem(I18n::text(QStringLiteral("settings.privacy.dns_custom_provider")), QStringLiteral("custom"));

  const QString curTpl = profileService_->secureDnsTemplate();
  const int pIdx = dnsProviderCombo->findData(curTpl);
  dnsProviderCombo->setCurrentIndex(pIdx >= 0 ? pIdx : 3);

  auto *customDnsEdit = new QLineEdit(httpsCard);
  customDnsEdit->setPlaceholderText(QStringLiteral("https://example.com/dns-query"));
  customDnsEdit->setText(curTpl);
  customDnsEdit->setVisible(dnsProviderCombo->currentIndex() == 3);

  addRow(httpsCard, settingRow(
      httpsCard,
      I18n::text(QStringLiteral("settings.privacy.dns_provider")),
      I18n::text(QStringLiteral("settings.privacy.dns_provider_desc")),
      dnsProviderCombo,
      BrowserIcon::Privacy,
      true));

  auto *customDnsRow = settingRow(
      httpsCard,
      I18n::text(QStringLiteral("settings.privacy.dns_custom_template")),
      I18n::text(QStringLiteral("settings.privacy.dns_custom_template_desc")),
      customDnsEdit,
      BrowserIcon::Privacy,
      true);
  customDnsRow->setVisible(dnsProviderCombo->currentIndex() == 3);
  addRow(httpsCard, customDnsRow);

  connect(dnsModeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, dnsModeCombo] {
    profileService_->setSecureDnsMode(dnsModeCombo->currentData().toString());
  });
  connect(dnsProviderCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, dnsProviderCombo, customDnsEdit, customDnsRow] {
    const QString data = dnsProviderCombo->currentData().toString();
    if (data == QLatin1String("custom")) {
      customDnsEdit->setVisible(true);
      customDnsRow->setVisible(true);
      profileService_->setSecureDnsTemplate(customDnsEdit->text().trimmed());
    } else {
      customDnsEdit->setVisible(false);
      customDnsRow->setVisible(false);
      customDnsEdit->setText(data);
      profileService_->setSecureDnsTemplate(data);
    }
  });
  connect(customDnsEdit, &QLineEdit::editingFinished, this, [this, customDnsEdit] {
    if (!customDnsEdit->text().trimmed().isEmpty()) {
      profileService_->setSecureDnsTemplate(customDnsEdit->text().trimmed());
    }
  });

  section.layout->addWidget(httpsCard);

  // =========================================================================
  // KART 5 — EK GÜVENLİK KORUMASI (Additional Security Protection)
  // =========================================================================
  auto *extraSecCard = makeCard(section.page, I18n::text(QStringLiteral("settings.privacy.extra_security_card")));

  GlowToggleSwitch *fingerprintSwitch = nullptr;
  if (!privateWindow) {
    fingerprintSwitch = new GlowToggleSwitch(extraSecCard);
    fingerprintSwitch->setObjectName(QStringLiteral("settings-privacy-fingerprinting"));
    fingerprintSwitch->setAccessibleName(I18n::text(QStringLiteral("lang_password.fingerprinting")));
    fingerprintSwitch->setChecked(policy ? policy->fingerprintProtection() : dalinira::privacy::kDefaultFingerprintProtection);
    addRow(extraSecCard, settingRow(
        extraSecCard,
        I18n::text(QStringLiteral("lang_password.fingerprinting")),
        I18n::text(QStringLiteral("settings.privacy.fingerprinting_desc")),
        fingerprintSwitch,
        BrowserIcon::Privacy,
        true));
    if (policy) {
      connect(fingerprintSwitch, &QCheckBox::toggled, policy, &SiteProtectionSettings::setFingerprintProtection);
    }
  }

  auto *strictRfpSwitch = new GlowToggleSwitch(extraSecCard);
  strictRfpSwitch->setObjectName(QStringLiteral("settings-privacy-strict-rfp"));
  strictRfpSwitch->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.strict_rfp_title")));
  strictRfpSwitch->setChecked(profileService_->isStrictResistFingerprintingEnabled());
  addRow(extraSecCard, settingRow(
      extraSecCard,
      I18n::text(QStringLiteral("settings.privacy.strict_rfp_title")),
      I18n::text(QStringLiteral("settings.privacy.strict_rfp_desc")),
      strictRfpSwitch,
      BrowserIcon::Privacy,
      true));
  connect(strictRfpSwitch, &QCheckBox::toggled, profileService_,
          &BrowserProfileService::setStrictResistFingerprintingEnabled);
  {
    auto *strictRfpNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.strict_rfp_restart_note")), extraSecCard);
    strictRfpNote->setObjectName(QStringLiteral("settings-subpage-note"));
    strictRfpNote->setWordWrap(true);
    cardLayout(extraSecCard)->addWidget(strictRfpNote);
  }

  // Standard (bundled) font set under Katı. On by default; only meaningful with strict mode on.
  auto *standardFontsSwitch = new GlowToggleSwitch(extraSecCard);
  standardFontsSwitch->setObjectName(QStringLiteral("settings-privacy-standard-fonts"));
  standardFontsSwitch->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.standard_fonts_title")));
  standardFontsSwitch->setChecked(profileService_->isStandardFontsKatiEnabled());
  standardFontsSwitch->setEnabled(profileService_->isStrictResistFingerprintingEnabled());
  addRow(extraSecCard, settingRow(
      extraSecCard,
      I18n::text(QStringLiteral("settings.privacy.standard_fonts_title")),
      I18n::text(QStringLiteral("settings.privacy.standard_fonts_desc")),
      standardFontsSwitch,
      BrowserIcon::Privacy,
      true));
  connect(standardFontsSwitch, &QCheckBox::toggled, profileService_,
          &BrowserProfileService::setStandardFontsKatiEnabled);
  auto *standardFontsRequires =
      new QLabel(I18n::text(QStringLiteral("settings.privacy.standard_fonts_requires_strict")), extraSecCard);
  standardFontsRequires->setObjectName(QStringLiteral("settings-subpage-note"));
  standardFontsRequires->setProperty("dalinira-role", QStringLiteral("standard-fonts-requires"));
  standardFontsRequires->setWordWrap(true);
  cardLayout(extraSecCard)->addWidget(standardFontsRequires);
  auto *standardFontsState = new QLabel(extraSecCard);
  standardFontsState->setObjectName(QStringLiteral("settings-subpage-note"));
  standardFontsState->setProperty("dalinira-role", QStringLiteral("standard-fonts-state"));
  standardFontsState->setWordWrap(true);
  standardFontsState->hide();
  cardLayout(extraSecCard)->addWidget(standardFontsState);
  {
    // Gecko's font-list protection only works on Ubuntu and Fedora.
    if (!dalinira::core::geckoFontVisibilitySupported()) {
      auto *fontNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.font_protection_unsupported_note")), extraSecCard);
      fontNote->setObjectName(QStringLiteral("settings-subpage-note"));
      fontNote->setWordWrap(true);
      cardLayout(extraSecCard)->addWidget(fontNote);
    }
  }

  auto *adultSwitch = new GlowToggleSwitch(extraSecCard);
  adultSwitch->setObjectName(QStringLiteral("settings-privacy-adult-protection"));
  adultSwitch->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.adult_content_protection")));
  adultSwitch->setChecked(profileService_->isAdultContentProtectionEnabled());
  addRow(extraSecCard, settingRow(
      extraSecCard,
      I18n::text(QStringLiteral("settings.privacy.adult_content_protection")),
      I18n::text(QStringLiteral("settings.privacy.adult_content_protection_desc")),
      adultSwitch,
      BrowserIcon::Privacy,
      true));
  connect(adultSwitch, &QCheckBox::toggled, profileService_, &BrowserProfileService::setAdultContentProtectionEnabled);

  auto *harmfulBadge = new QLabel(I18n::text(QStringLiteral("settings.privacy.state_active")), extraSecCard);
  harmfulBadge->setObjectName(QStringLiteral("settings-protection-badge-active"));
  addRow(extraSecCard, settingRow(
      extraSecCard,
      I18n::text(QStringLiteral("settings.privacy.harmful_content_title")),
      I18n::text(QStringLiteral("settings.privacy.harmful_content_desc")),
      harmfulBadge,
      BrowserIcon::Privacy,
      true));

  section.layout->addWidget(extraSecCard);

  // =========================================================================
  // KART 6 — KORUMA İSTİSNALARI (Per-Site Protection Exceptions)
  // =========================================================================
  auto *exceptionsCard = makeCard(section.page, I18n::text(QStringLiteral("settings.privacy.exceptions_card")));
  auto *exceptionsBody = new QWidget(exceptionsCard);
  auto *exceptionsLayout = new QVBoxLayout(exceptionsBody);
  exceptionsLayout->setContentsMargins(18, 14, 18, 16);
  exceptionsLayout->setSpacing(12);

  auto *exceptionsGranularNote = new QLabel(I18n::text(QStringLiteral("settings.privacy.exceptions_granular_note")), exceptionsBody);
  exceptionsGranularNote->setObjectName(QStringLiteral("settings-row-description"));
  exceptionsGranularNote->setWordWrap(true);
  exceptionsLayout->addWidget(exceptionsGranularNote);

  auto *sitePolicyCountLabel = new QLabel(exceptionsBody);
  sitePolicyCountLabel->setObjectName(QStringLiteral("settings-row-description"));
  exceptionsLayout->addWidget(sitePolicyCountLabel);

  QComboBox *exceptionFilterCombo = nullptr;
  QListWidget *sitePoliciesList = nullptr;
  QLineEdit *siteHostEdit = nullptr;
  QLabel *siteErrorLabel = nullptr;
  GlowToggleSwitch *siteExemptTrackingSwitch = nullptr;
  GlowToggleSwitch *siteExemptHttpsSwitch = nullptr;
  GlowToggleSwitch *siteExemptFpSwitch = nullptr;
  GlowToggleSwitch *siteExemptionSwitch = nullptr;
  GlowToggleSwitch *siteScriptsSwitch = nullptr;
  GlowToggleSwitch *siteHttpsSwitch = nullptr;
  GlowToggleSwitch *siteFingerprintSwitch = nullptr;
  GlowToggleSwitch *siteForgetSwitch = nullptr;
  QComboBox *siteCookiesCombo = nullptr;
  QPushButton *saveSiteBtn = nullptr;
  QPushButton *resetSiteBtn = nullptr;

  if (!privateWindow && policy) {
    auto *filterRow = new QHBoxLayout;
    filterRow->setSpacing(10);
    auto *filterLbl = new QLabel(I18n::text(QStringLiteral("settings.privacy.exceptions_filter_label")), exceptionsBody);
    exceptionFilterCombo = new QComboBox(exceptionsBody);
    exceptionFilterCombo->setObjectName(QStringLiteral("settings-privacy-exceptions-filter"));
    exceptionFilterCombo->addItem(I18n::text(QStringLiteral("settings.privacy.exceptions_filter_all")), QStringLiteral("all"));
    exceptionFilterCombo->addItem(I18n::text(QStringLiteral("settings.privacy.exceptions_filter_tracking")), QStringLiteral("tracking"));
    exceptionFilterCombo->addItem(I18n::text(QStringLiteral("settings.privacy.exceptions_filter_https")), QStringLiteral("https"));
    exceptionFilterCombo->addItem(I18n::text(QStringLiteral("settings.privacy.exceptions_filter_fingerprinting")), QStringLiteral("fingerprinting"));
    exceptionFilterCombo->addItem(I18n::text(QStringLiteral("settings.privacy.exceptions_filter_cookies")), QStringLiteral("cookies"));
    exceptionFilterCombo->addItem(I18n::text(QStringLiteral("settings.privacy.exceptions_filter_full")), QStringLiteral("full"));
    filterRow->addWidget(filterLbl, 1);
    filterRow->addWidget(exceptionFilterCombo);
    exceptionsLayout->addLayout(filterRow);

    sitePoliciesList = new QListWidget(exceptionsBody);
    sitePoliciesList->setObjectName(QStringLiteral("settings-allowlist-list"));
    sitePoliciesList->setMinimumHeight(110);
    sitePoliciesList->setMaximumHeight(190);
    exceptionsLayout->addWidget(sitePoliciesList);

    auto *siteInputRow = new QHBoxLayout;
    siteInputRow->setSpacing(10);
    siteHostEdit = new QLineEdit(exceptionsBody);
    siteHostEdit->setObjectName(QStringLiteral("settings-privacy-site-host"));
    siteHostEdit->setAccessibleName(I18n::text(QStringLiteral("lang_password.site_policy")));
    siteHostEdit->setPlaceholderText(QStringLiteral("example.com"));
    siteHostEdit->setMaxLength(253);
    siteInputRow->addWidget(siteHostEdit, 1);
    exceptionsLayout->addLayout(siteInputRow);

    siteErrorLabel = new QLabel(exceptionsBody);
    siteErrorLabel->setObjectName(QStringLiteral("settings-inline-error"));
    siteErrorLabel->hide();
    exceptionsLayout->addWidget(siteErrorLabel);

    const auto addSiteToggle = [exceptionsBody, exceptionsLayout](const QString &labelKey, const QString &objName = {}) {
      auto *row = new QHBoxLayout;
      auto *lbl = new QLabel(I18n::text(labelKey), exceptionsBody);
      lbl->setWordWrap(true);
      auto *sw = new GlowToggleSwitch(exceptionsBody);
      if (!objName.isEmpty()) sw->setObjectName(objName);
      sw->setAccessibleName(lbl->text());
      row->addWidget(lbl, 1);
      row->addWidget(sw);
      exceptionsLayout->addLayout(row);
      return sw;
    };

    siteExemptTrackingSwitch = addSiteToggle(QStringLiteral("settings.privacy.exempt_tracking"), QStringLiteral("settings-privacy-exempt-tracking"));
    siteExemptHttpsSwitch = addSiteToggle(QStringLiteral("settings.privacy.exempt_https"), QStringLiteral("settings-privacy-exempt-https"));
    siteExemptFpSwitch = addSiteToggle(QStringLiteral("settings.privacy.exempt_fingerprinting"), QStringLiteral("settings-privacy-exempt-fp"));
    siteExemptionSwitch = addSiteToggle(QStringLiteral("lang_password.site_exemption"), QStringLiteral("settings-privacy-site-exemption"));
    siteScriptsSwitch = addSiteToggle(QStringLiteral("shield.block_scripts"));
    siteHttpsSwitch = addSiteToggle(QStringLiteral("shield.upgrade_https"));
    siteFingerprintSwitch = addSiteToggle(QStringLiteral("shield.block_fingerprinting"));
    siteForgetSwitch = addSiteToggle(QStringLiteral("lang_password.forget_on_close"));

    auto *siteCookiesRow = new QHBoxLayout;
    auto *siteCookiesLbl = new QLabel(I18n::text(QStringLiteral("lang_password.site_cookies")), exceptionsBody);
    siteCookiesCombo = new QComboBox(exceptionsBody);
    siteCookiesCombo->setObjectName(QStringLiteral("settings-privacy-site-cookies"));
    siteCookiesCombo->addItem(I18n::text(QStringLiteral("common.default")), QStringLiteral("global"));
    siteCookiesCombo->addItem(I18n::text(QStringLiteral("settings.content.allow_all_cookies")), QStringLiteral("allow_all"));
    siteCookiesCombo->addItem(I18n::text(QStringLiteral("settings.content.block_cookies")), QStringLiteral("block_all"));
    siteCookiesRow->addWidget(siteCookiesLbl, 1);
    siteCookiesRow->addWidget(siteCookiesCombo);
    exceptionsLayout->addLayout(siteCookiesRow);

    auto *siteBtns = new QHBoxLayout;
    siteBtns->setSpacing(10);
    saveSiteBtn = new QPushButton(I18n::text(QStringLiteral("common.save")), exceptionsBody);
    saveSiteBtn->setObjectName(QStringLiteral("settings-primary-pill-btn"));
    saveSiteBtn->setCursor(Qt::PointingHandCursor);
    resetSiteBtn = new QPushButton(I18n::text(QStringLiteral("common.remove")), exceptionsBody);
    resetSiteBtn->setProperty("danger", true);
    resetSiteBtn->setCursor(Qt::PointingHandCursor);
    siteBtns->addWidget(saveSiteBtn);
    siteBtns->addWidget(resetSiteBtn);
    siteBtns->addStretch(1);
    exceptionsLayout->addLayout(siteBtns);

    const auto updateSiteForm = [policy, siteHostEdit, siteErrorLabel, siteExemptTrackingSwitch, siteExemptHttpsSwitch,
                                 siteExemptFpSwitch, siteExemptionSwitch, siteScriptsSwitch,
                                 siteHttpsSwitch, siteFingerprintSwitch, siteForgetSwitch, siteCookiesCombo,
                                 saveSiteBtn, resetSiteBtn] {
      const QString raw = siteHostEdit->text().trimmed();
      const QString host = SiteProtectionSettings::normalizeSiteHost(raw);
      const bool valid = !host.isEmpty();
      const bool enabled = valid && policy->protectionEnabled();
      siteErrorLabel->setVisible(!raw.isEmpty() && !valid);
      if (!raw.isEmpty() && !valid) {
        siteErrorLabel->setText(I18n::text(QStringLiteral("settings.privacy.invalid_domain")));
      }
      const auto value = policy->sitePolicy(host);
      for (auto *control : {siteExemptTrackingSwitch, siteExemptHttpsSwitch, siteExemptFpSwitch, siteExemptionSwitch,
                            siteScriptsSwitch, siteHttpsSwitch, siteFingerprintSwitch, siteForgetSwitch}) {
        const QSignalBlocker blocker(control);
        control->setEnabled(enabled);
      }
      {
        const QSignalBlocker b0a(siteExemptTrackingSwitch);
        const QSignalBlocker b0b(siteExemptHttpsSwitch);
        const QSignalBlocker b0c(siteExemptFpSwitch);
        const QSignalBlocker b1(siteExemptionSwitch);
        const QSignalBlocker b2(siteScriptsSwitch);
        const QSignalBlocker b3(siteHttpsSwitch);
        const QSignalBlocker b4(siteFingerprintSwitch);
        const QSignalBlocker b5(siteForgetSwitch);
        const QSignalBlocker b6(siteCookiesCombo);
        siteExemptTrackingSwitch->setChecked(!value.trackerProtection);
        siteExemptHttpsSwitch->setChecked(value.exemptHttps);
        siteExemptFpSwitch->setChecked(value.exemptFingerprinting);
        siteExemptionSwitch->setChecked(value.whitelisted);
        siteScriptsSwitch->setChecked(value.blockScripts);
        siteHttpsSwitch->setChecked(value.upgradeHttps);
        siteFingerprintSwitch->setChecked(value.blockFingerprinting);
        siteForgetSwitch->setChecked(value.forgetOnClose);
        siteCookiesCombo->setEnabled(enabled);
        const int idx = siteCookiesCombo->findData(value.cookiePolicy);
        siteCookiesCombo->setCurrentIndex(idx >= 0 ? idx : 0);
      }
      saveSiteBtn->setEnabled(enabled);
      resetSiteBtn->setEnabled(valid && policy->sitePolicies().contains(host));
    };

    connect(siteHostEdit, &QLineEdit::textChanged, this, updateSiteForm);
    connect(policy, &SiteProtectionSettings::settingsChanged, this, updateSiteForm);
    connect(exceptionFilterCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
      if (refreshPrivacy_) refreshPrivacy_();
    });
    connect(sitePoliciesList, &QListWidget::itemClicked, this, [siteHostEdit](QListWidgetItem *item) {
      if (!item) return;
      const QString host = item->data(Qt::UserRole).toString();
      if (!host.isEmpty()) siteHostEdit->setText(host);
    });
    connect(saveSiteBtn, &QPushButton::clicked, this, [policy, siteHostEdit, siteExemptTrackingSwitch, siteExemptHttpsSwitch,
                                                       siteExemptFpSwitch, siteExemptionSwitch, siteScriptsSwitch,
                                                       siteHttpsSwitch, siteFingerprintSwitch, siteForgetSwitch,
                                                       siteCookiesCombo] {
      const QString host = SiteProtectionSettings::normalizeSiteHost(siteHostEdit->text());
      if (host.isEmpty() || !policy->protectionEnabled()) return;
      auto value = policy->sitePolicy(host);
      value.trackerProtection = !siteExemptTrackingSwitch->isChecked();
      value.exemptHttps = siteExemptHttpsSwitch->isChecked();
      value.exemptFingerprinting = siteExemptFpSwitch->isChecked();
      value.whitelisted = siteExemptionSwitch->isChecked();
      value.blockScripts = siteScriptsSwitch->isChecked();
      value.upgradeHttps = siteHttpsSwitch->isChecked();
      value.blockFingerprinting = siteFingerprintSwitch->isChecked();
      value.forgetOnClose = siteForgetSwitch->isChecked();
      if (siteCookiesCombo->currentIndex() >= 0) value.cookiePolicy = siteCookiesCombo->currentData().toString();
      policy->setSitePolicy(host, value);
    });
    connect(resetSiteBtn, &QPushButton::clicked, this, [policy, siteHostEdit] {
      policy->removeSitePolicy(siteHostEdit->text());
    });
    updateSiteForm();
  } else {
    sitePolicyCountLabel->setText(I18n::text(QStringLiteral("settings.privacy.private_window_exceptions_note")));
  }

  addRow(exceptionsCard, exceptionsBody);
  section.layout->addWidget(exceptionsCard);
  section.layout->addStretch();

  // =========================================================================
  // Bidirectional Sync & Subtitle Refresh
  // =========================================================================
  updatePrivacySubtitles_ = [thirdPartyCookiesRow, getThirdPartyCookiesSub, siteDataRow, getSiteDataSub,
                             insecureContentRow, getInsecureContentSub] {
    if (thirdPartyCookiesRow.subtitleLabel) thirdPartyCookiesRow.subtitleLabel->setText(getThirdPartyCookiesSub());
    if (siteDataRow.subtitleLabel) siteDataRow.subtitleLabel->setText(getSiteDataSub());
    if (insecureContentRow.subtitleLabel) insecureContentRow.subtitleLabel->setText(getInsecureContentSub());
  };

  refreshPrivacy_ = [this, policy, privateWindow, heroStatusLine, heroCounterNumber, heroCounterLabel, heroCounterNote,
                     siteProtectionSwitch, etpModeGroup, standardCard, strictCard, customCard, strictWarning,
                     customEtpPanel, customTrackersCombo, customCookiesCombo, customCryptominersSwitch,
                     customKnownFpSwitch, customSuspectedFpCombo, gpcSwitch, stripTrackingSwitch, cookieNoticesSwitch,
                     autoReloadSwitch, cookiePolicyCombo, httpsSwitch, httpsOnlyCombo, dnsModeCombo, fingerprintSwitch,
                     strictRfpSwitch, standardFontsSwitch, standardFontsRequires, standardFontsState, sikiFontsSwitch, sikiFontsNote,
                     sikiFontsState, adultSwitch, exceptionFilterCombo, sitePolicyCountLabel, sitePoliciesList] {
    const bool masterOn = policy ? policy->protectionEnabled() : dalinira::privacy::kDefaultSiteProtectionEnabled;
    const QString etpMode = profileService_->etpMode();
    const auto syncCheck = [](QCheckBox *cb, bool checked, bool enabled = true) {
      if (!cb) return;
      const QSignalBlocker blocker(cb);
      cb->setChecked(checked);
      cb->setEnabled(enabled);
    };
    const auto syncCombo = [](QComboBox *cb, const QString &val) {
      if (!cb) return;
      const QSignalBlocker blocker(cb);
      const int idx = cb->findData(val);
      if (idx >= 0) cb->setCurrentIndex(idx);
    };
    const auto setCardSelected = [](ClickableFrame *card, bool selected) {
      if (!card) return;
      card->setProperty("selected", selected);
      card->style()->unpolish(card);
      card->style()->polish(card);
    };

    {
      const QSignalBlocker b(etpModeGroup);
      if (etpMode == QLatin1String("strict")) strictCard.radio->setChecked(true);
      else if (etpMode == QLatin1String("custom")) customCard.radio->setChecked(true);
      else standardCard.radio->setChecked(true);
    }
    setCardSelected(standardCard.frame, etpMode == QLatin1String("standard"));
    setCardSelected(strictCard.frame, etpMode == QLatin1String("strict"));
    setCardSelected(customCard.frame, etpMode == QLatin1String("custom"));
    strictWarning->setVisible(etpMode == QLatin1String("strict"));
    customEtpPanel->setVisible(etpMode == QLatin1String("custom"));

    syncCombo(customTrackersCombo, profileService_->etpCustomTrackers());
    syncCombo(customCookiesCombo, profileService_->cookiePolicy());
    syncCheck(customCryptominersSwitch, profileService_->etpCustomCryptominers(), true);
    syncCheck(customKnownFpSwitch, profileService_->etpCustomKnownFingerprinters(), true);
    syncCombo(customSuspectedFpCombo, profileService_->etpCustomSuspectedFingerprinters());

    syncCheck(siteProtectionSwitch, masterOn, true);
    syncCheck(gpcSwitch, profileService_->isGlobalPrivacyControlEnabled(), true);
    syncCheck(stripTrackingSwitch, profileService_->stripsTrackingParameters(), masterOn);
    syncCheck(cookieNoticesSwitch, policy ? policy->hidesCookieNotices() : dalinira::privacy::kDefaultHideCookieNotices, masterOn);
    syncCheck(autoReloadSwitch, policy ? policy->autoReload() : dalinira::privacy::kDefaultSiteProtectionAutoReload, true);
    syncCheck(httpsSwitch, policy ? policy->httpsByDefault() : dalinira::privacy::kDefaultHttpsByDefault, masterOn);
    syncCheck(fingerprintSwitch, policy ? policy->fingerprintProtection() : dalinira::privacy::kDefaultFingerprintProtection, masterOn);
    syncCheck(strictRfpSwitch, profileService_->isStrictResistFingerprintingEnabled(), true);
    {
      namespace privacy = dalinira::privacy;
      privacy::StandardFontsInputs inputs;
      inputs.resistFingerprinting = profileService_->isStrictResistFingerprintingEnabled();
      inputs.etpMode = etpMode;
      inputs.katiFonts = profileService_->isStandardFontsKatiEnabled();
      inputs.sikiFonts = profileService_->isStandardFontsSikiEnabled();
      const privacy::StandardFontsMode fontsMode = privacy::standardFontsMode(inputs);
      const bool strictOn = inputs.resistFingerprinting;
      syncCheck(standardFontsSwitch, inputs.katiFonts, strictOn);
      standardFontsRequires->setVisible(!strictOn);
      syncCheck(sikiFontsSwitch, inputs.sikiFonts, fontsMode == privacy::StandardFontsMode::Siki);
      const QString sikiNote =
          strictOn ? I18n::text(QStringLiteral("settings.privacy.standard_fonts_siki_governed_by_kati"))
          : fontsMode == privacy::StandardFontsMode::Unsupported
              ? I18n::text(QStringLiteral("settings.privacy.standard_fonts_siki_requires_strict_etp"))
              : QString();
      sikiFontsNote->setText(sikiNote);
      sikiFontsNote->setVisible(!sikiNote.isEmpty());
      // Real host state (what the running Gecko host was started with), never
      // the stored setting. No backend (tests, startup) shows nothing. The
      // line sits under the switch that governs the next start.
      QString stateText;
      using FontsState = dalinira::engine::GeckoHostProcess::StandardFontsState;
      auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
          dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
      if (gecko) {
        const bool wanted = privacy::standardFontsWanted(inputs);
        switch (gecko->standardFonts().state) {
        case FontsState::Active:
          stateText = I18n::text(wanted ? QStringLiteral("settings.privacy.standard_fonts_state_active")
                                        : QStringLiteral("settings.privacy.standard_fonts_state_pending_off"));
          break;
        case FontsState::Off:
        case FontsState::UnavailableUnsupportedMode:
          if (wanted) stateText = I18n::text(QStringLiteral("settings.privacy.standard_fonts_state_pending_on"));
          break;
        case FontsState::UnavailableBundleMissing:
          if (wanted) stateText = I18n::text(QStringLiteral("settings.privacy.standard_fonts_state_bundle_missing"));
          break;
        }
      }
      QLabel *stateLabel = strictOn ? standardFontsState : sikiFontsState;
      QLabel *otherLabel = strictOn ? sikiFontsState : standardFontsState;
      stateLabel->setText(stateText);
      stateLabel->setVisible(!stateText.isEmpty());
      otherLabel->clear();
      otherLabel->hide();
    }
    syncCheck(adultSwitch, profileService_->isAdultContentProtectionEnabled(), true);

    syncCombo(cookiePolicyCombo, profileService_->cookiePolicy());
    syncCombo(httpsOnlyCombo, profileService_->httpsOnlyMode());
    syncCombo(dnsModeCombo, profileService_->secureDnsMode());

    // Update Hero protection status card
    const QString etpModeText = etpMode == QLatin1String("strict")
        ? I18n::text(QStringLiteral("settings.privacy.etp_mode_strict"))
        : (etpMode == QLatin1String("custom")
               ? I18n::text(QStringLiteral("settings.privacy.etp_mode_custom"))
               : I18n::text(QStringLiteral("settings.privacy.etp_mode_standard")));
    heroStatusLine->setText(
        masterOn ? I18n::text(QStringLiteral("settings.privacy.status_active_mode")).arg(etpModeText)
                 : I18n::text(QStringLiteral("settings.privacy.state_paused")));
    heroStatusLine->setObjectName(masterOn ? QStringLiteral("settings-protection-status-active")
                                           : QStringLiteral("settings-protection-status-paused"));
    heroStatusLine->style()->unpolish(heroStatusLine);
    heroStatusLine->style()->polish(heroStatusLine);

    if (privateWindow) {
      heroCounterNumber->setText(QStringLiteral("—"));
      heroCounterLabel->setText(I18n::text(QStringLiteral("settings.privacy.counter_30d_label")));
      heroCounterNote->setText(I18n::text(QStringLiteral("settings.privacy.stats_private_note")));
    } else if (auto *stats = profileService_->trackerStats()) {
      const auto summary = stats->summary();
      heroCounterNumber->setText(QString::number(summary.last30Days));
      heroCounterLabel->setText(I18n::text(QStringLiteral("settings.privacy.counter_30d_label")));
      heroCounterNote->setText(I18n::text(QStringLiteral("settings.privacy.counter_30d_note")));
    } else {
      heroCounterNumber->setText(QStringLiteral("0"));
      heroCounterLabel->setText(I18n::text(QStringLiteral("settings.privacy.counter_30d_label")));
      heroCounterNote->setText(I18n::text(QStringLiteral("settings.privacy.counter_30d_note")));
    }

    if (!privateWindow && policy && sitePoliciesList) {
      const auto policies = policy->sitePolicies();
      const QString filter = exceptionFilterCombo ? exceptionFilterCombo->currentData().toString() : QStringLiteral("all");
      sitePolicyCountLabel->setText(I18n::text(QStringLiteral("lang_password.site_policy_count")).arg(policies.size()));
      sitePoliciesList->clear();
      QStringList hosts = policies.keys();
      hosts.sort();
      for (const QString &host : hosts) {
        const auto &p = policies.value(host);
        if (filter == QLatin1String("tracking") && p.trackerProtection && !p.whitelisted) continue;
        if (filter == QLatin1String("https") && !p.exemptHttps && !p.whitelisted) continue;
        if (filter == QLatin1String("fingerprinting") && !p.exemptFingerprinting && !p.whitelisted) continue;
        if (filter == QLatin1String("cookies") && p.cookiePolicy == QLatin1String("global")) continue;
        if (filter == QLatin1String("full") && !p.whitelisted) continue;

        QStringList tags;
        if (p.whitelisted) tags << I18n::text(QStringLiteral("settings.privacy.tag_exempt"));
        if (!p.trackerProtection) tags << I18n::text(QStringLiteral("settings.privacy.tag_tracking_exempt"));
        if (p.exemptHttps) tags << I18n::text(QStringLiteral("settings.privacy.tag_https_exempt"));
        if (p.exemptFingerprinting) tags << I18n::text(QStringLiteral("settings.privacy.tag_fp_exempt"));
        if (p.blockScripts) tags << I18n::text(QStringLiteral("shield.block_scripts"));
        if (p.upgradeHttps) tags << QStringLiteral("HTTPS");
        if (p.blockFingerprinting) tags << I18n::text(QStringLiteral("shield.block_fingerprinting"));
        if (p.forgetOnClose) tags << I18n::text(QStringLiteral("lang_password.forget_on_close"));
        if (p.cookiePolicy != QLatin1String("global")) tags << p.cookiePolicy;
        auto *item = new QListWidgetItem(
            BrowserIcons::icon(BrowserIcon::Website),
            QStringLiteral("%1\n%2").arg(host, tags.isEmpty() ? I18n::text(QStringLiteral("common.default")) : tags.join(QStringLiteral(" • "))),
            sitePoliciesList);
        item->setData(Qt::UserRole, host);
        item->setSizeHint(QSize(0, 50));
      }
      if (!sitePoliciesList->count()) {
        auto *empty = new QListWidgetItem(I18n::text(QStringLiteral("settings.site.no_sites_added")), sitePoliciesList);
        empty->setFlags(Qt::NoItemFlags);
      }
    }
    if (updatePrivacySubtitles_) updatePrivacySubtitles_();
  };

  if (policy) {
    connect(policy, &SiteProtectionSettings::settingsChanged, this, [this] { if (refreshPrivacy_) refreshPrivacy_(); });
  }
  if (auto *stats = profileService_->trackerStats()) {
    connect(stats, &TrackerStatsStore::statsChanged, this, [this] { if (refreshPrivacy_) refreshPrivacy_(); });
  }
  connect(profileService_, &BrowserProfileService::contentSettingsChanged, this, [this] { if (refreshPrivacy_) refreshPrivacy_(); });
  connect(profileService_, &BrowserProfileService::trackingProtectionChanged, this, [this] { if (refreshPrivacy_) refreshPrivacy_(); });
  connect(profileService_, &BrowserProfileService::adultContentProtectionChanged, this, [this] { if (refreshPrivacy_) refreshPrivacy_(); });
  connect(profileService_, &BrowserProfileService::secureDnsChanged, this, [this] { if (refreshPrivacy_) refreshPrivacy_(); });

  if (restoreDefaultsBtn && restoreDefaultsNotice) {
    connect(restoreDefaultsBtn, &QPushButton::clicked, this, [this, restoreDefaultsNotice] {
      if (!profileService_) return;
      const QString title = I18n::text(QStringLiteral("settings.privacy.restore_defaults_title"));
      const QString text = I18n::text(QStringLiteral("settings.privacy.restore_defaults_confirm"));
      const bool confirmed = hooks_.confirmPrivacyReset
          ? hooks_.confirmPrivacyReset(this, title, text)
          : confirmWithCancelDefault(this, QStringLiteral("settings-privacy-restore-defaults-confirm"), title, text,
                                     QStringLiteral("settings.privacy.restore_defaults_button"));
      if (!confirmed) return;
      const BrowserProfileService::PrivacyResetResult result = profileService_->resetPrivacySecurityDefaults();
      // A restart is needed for a reset value the running host only applies
      // at start: strict resist fingerprinting, and the standard font set
      // when it differs from what the running host really uses (the same
      // decision as the state lines). Without a Gecko backend: the stored change.
      bool restart = result.resistFingerprintingChanged;
      using FontsState = dalinira::engine::GeckoHostProcess::StandardFontsState;
      if (auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
              dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko))) {
        const FontsState state = gecko->standardFonts().state;
        restart = restart || (result.standardFontsWantedAfter
                                  ? (state == FontsState::Off || state == FontsState::UnavailableUnsupportedMode)
                                  : state == FontsState::Active);
      } else {
        restart = restart || result.standardFontsWantedChanged;
      }
      if (refreshPrivacy_) refreshPrivacy_();
      if (updatePrivacySubtitles_) updatePrivacySubtitles_();
      restoreDefaultsNotice->setObjectName(restart ? QStringLiteral("settings-warning-banner")
                                                   : QStringLiteral("settings-subpage-note"));
      restoreDefaultsNotice->setProperty("dalinira-restart-required", restart);
      restoreDefaultsNotice->setText(I18n::text(restart ? QStringLiteral("settings.privacy.restore_defaults_done_restart")
                                                        : QStringLiteral("settings.privacy.restore_defaults_done")));
      restoreDefaultsNotice->setAccessibleName(restoreDefaultsNotice->text());
      restoreDefaultsNotice->style()->unpolish(restoreDefaultsNotice);
      restoreDefaultsNotice->style()->polish(restoreDefaultsNotice);
      restoreDefaultsNotice->show();
    });
  }

  refreshPrivacy_();

  privacyStack_->addWidget(section.page);
  privacyStack_->addWidget(privacySubpage_);
  return privacyStack_;
}
