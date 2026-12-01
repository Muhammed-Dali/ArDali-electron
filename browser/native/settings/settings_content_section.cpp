#include "settings_page.h"
#include "settings_ui_helpers.h"
#include "browser_profile_service.h"
#include "glow_toggle_switch.h"
#include "i18n/i18n.h"
#include "i18n/widget_i18n.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QVBoxLayout>

#include <algorithm>

using namespace dalinira::settings_ui;

namespace {

class ContentDynamicStackedWidget final : public QStackedWidget {
 public:
  explicit ContentDynamicStackedWidget(QWidget *parent = nullptr) : QStackedWidget(parent) {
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

class SitePermissionDetailSubpage final : public QWidget {
 public:
  SitePermissionDetailSubpage(BrowserProfileService *profileService,
                              std::function<void()> onBack,
                              QWidget *parent = nullptr)
      : QWidget(parent), profileService_(profileService), onBack_(std::move(onBack)) {
    setObjectName(QStringLiteral("settings-site-permission-subpage"));
    auto *outer = new QHBoxLayout(this);
    outer->setContentsMargins(22, 20, 22, 32);
    outer->addStretch(1);

    auto *column = new QWidget(this);
    column->setMaximumWidth(kContentMaxWidth);
    column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto *layout = new QVBoxLayout(column);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(16);

    // 1. Header: Back button + Title + Search Filter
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

    headerLayout->addStretch(1);

    filterEdit_ = new QLineEdit(header);
    filterEdit_->setObjectName(QStringLiteral("settings-subpage-filter"));
    filterEdit_->setPlaceholderText(I18n::text(QStringLiteral("settings.site.filter_sites_placeholder")));
    filterEdit_->setFixedWidth(240);
    filterEdit_->setClearButtonEnabled(true);
    filterEdit_->addAction(BrowserIcons::icon(BrowserIcon::Search), QLineEdit::LeadingPosition);
    connect(filterEdit_, &QLineEdit::textChanged, this, &SitePermissionDetailSubpage::filterSites);
    headerLayout->addWidget(filterEdit_, 0, Qt::AlignVCenter);

    layout->addWidget(header);

    // 2. Microphone device selector (only for microphone)
    deviceContainer_ = new QWidget(column);
    auto *devLayout = new QHBoxLayout(deviceContainer_);
    devLayout->setContentsMargins(0, 0, 0, 2);
    devLayout->setSpacing(12);
    auto *devLabel = new QLabel(I18n::text(QStringLiteral("settings.site.microphone_device_label")), deviceContainer_);
    devLabel->setObjectName(QStringLiteral("settings-subpage-device-label"));
    devLayout->addWidget(devLabel);
    deviceCombo_ = new QComboBox(deviceContainer_);
    deviceCombo_->setMinimumWidth(320);
    deviceCombo_->addItem(I18n::text(QStringLiteral("settings.site.microphone_device_system_default")), QStringLiteral("default"));
    deviceCombo_->addItem(I18n::text(QStringLiteral("settings.site.microphone_device_analog")), QStringLiteral("analog"));
    deviceCombo_->addItem(I18n::text(QStringLiteral("settings.site.microphone_device_external")), QStringLiteral("external"));
    devLayout->addWidget(deviceCombo_);
    devLayout->addStretch(1);
    deviceContainer_->setVisible(false);
    layout->addWidget(deviceContainer_);

    connect(deviceCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
      if (idx >= 0 && profileService_ && hasDeviceSelector_) {
        profileService_->setPreferredAudioInputDevice(deviceCombo_->itemText(idx));
      }
    });

    // 3. Intro + optional restart notice
    introLabel_ = new QLabel(column);
    introLabel_->setObjectName(QStringLiteral("settings-subpage-intro"));
    introLabel_->setWordWrap(true);
    layout->addWidget(introLabel_);

    restartNoticeLabel_ = new QLabel(I18n::text(QStringLiteral("settings.site.restart_required_note")), column);
    restartNoticeLabel_->setObjectName(QStringLiteral("settings-warning-banner"));
    restartNoticeLabel_->setWordWrap(true);
    restartNoticeLabel_->setVisible(false);
    layout->addWidget(restartNoticeLabel_);

    // 4. Default behavior card
    defaultCard_ = makeCard(column, I18n::text(QStringLiteral("settings.site.default_behavior_card")));
    auto *defaultIntro = new QLabel(I18n::text(QStringLiteral("settings.site.default_behavior_intro")), defaultCard_);
    defaultIntro->setObjectName(QStringLiteral("settings-subpage-note"));
    cardLayout(defaultCard_)->addWidget(defaultIntro);

    defaultBtnGroup_ = new QButtonGroup(defaultCard_);

    // Option 0: Ask / Allow
    allowFrame_ = new ClickableFrame(defaultCard_);
    allowFrame_->setObjectName(QStringLiteral("settings-row"));
    allowFrame_->setCursor(Qt::PointingHandCursor);
    auto *allowLayout = new QVBoxLayout(allowFrame_);
    allowLayout->setContentsMargins(18, 12, 18, 12);
    allowLayout->setSpacing(8);

    auto *allowTopRow = new QWidget(allowFrame_);
    auto *allowTopLayout = new QHBoxLayout(allowTopRow);
    allowTopLayout->setContentsMargins(0, 0, 0, 0);
    allowTopLayout->setSpacing(12);

    radioAllow_ = new QRadioButton(allowTopRow);
    radioAllow_->setCursor(Qt::PointingHandCursor);
    defaultBtnGroup_->addButton(radioAllow_, 0);
    allowTopLayout->addWidget(radioAllow_, 0, Qt::AlignVCenter);

    allowIconLabel_ = new QLabel(allowTopRow);
    allowIconLabel_->setFixedSize(20, 20);
    allowTopLayout->addWidget(allowIconLabel_, 0, Qt::AlignVCenter);

    allowTitleLabel_ = new QLabel(allowTopRow);
    allowTitleLabel_->setObjectName(QStringLiteral("settings-row-title"));
    allowTitleLabel_->setWordWrap(true);
    allowTopLayout->addWidget(allowTitleLabel_, 1, Qt::AlignVCenter);

    allowLayout->addWidget(allowTopRow);

    // Sub-radios for request display mode (location & notifications)
    displayModeContainer_ = new QWidget(allowFrame_);
    auto *dmLayout = new QVBoxLayout(displayModeContainer_);
    dmLayout->setContentsMargins(36, 4, 0, 4);
    dmLayout->setSpacing(8);

    auto *dmHeading = new QLabel(I18n::text(QStringLiteral("settings.site.request_display_heading")), displayModeContainer_);
    dmHeading->setObjectName(QStringLiteral("settings-subpage-heading"));
    dmLayout->addWidget(dmHeading);

    dmGroup_ = new QButtonGroup(displayModeContainer_);
    radioCollapseAll_ = new QRadioButton(I18n::text(QStringLiteral("settings.site.request_collapse_all")), displayModeContainer_);
    radioCollapseAll_->setCursor(Qt::PointingHandCursor);
    dmGroup_->addButton(radioCollapseAll_, 0);
    dmLayout->addWidget(radioCollapseAll_);

    radioQuiet_ = new QRadioButton(I18n::text(QStringLiteral("settings.site.request_collapse_unwanted")), displayModeContainer_);
    radioQuiet_->setCursor(Qt::PointingHandCursor);
    dmGroup_->addButton(radioQuiet_, 1);
    dmLayout->addWidget(radioQuiet_);

    radioExpandAll_ = new QRadioButton(I18n::text(QStringLiteral("settings.site.request_expand_all")), displayModeContainer_);
    radioExpandAll_->setCursor(Qt::PointingHandCursor);
    dmGroup_->addButton(radioExpandAll_, 2);
    dmLayout->addWidget(radioExpandAll_);

    allowLayout->addWidget(displayModeContainer_);
    allowFrame_->clicked = [this] {
      radioAllow_->setChecked(true);
      onDefaultPolicyChanged(0);
    };
    addRow(defaultCard_, allowFrame_);

    // Option 1: Block / Alternative
    denyFrame_ = new ClickableFrame(defaultCard_);
    denyFrame_->setObjectName(QStringLiteral("settings-row"));
    denyFrame_->setCursor(Qt::PointingHandCursor);
    auto *denyLayout = new QHBoxLayout(denyFrame_);
    denyLayout->setContentsMargins(18, 12, 18, 12);
    denyLayout->setSpacing(12);

    radioDeny_ = new QRadioButton(denyFrame_);
    radioDeny_->setCursor(Qt::PointingHandCursor);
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
    denyTextLayout->addWidget(denyTitleLabel_);

    denySubLabel_ = new QLabel(denyTextCol);
    denySubLabel_->setObjectName(QStringLiteral("settings-row-description"));
    denySubLabel_->setWordWrap(true);
    denyTextLayout->addWidget(denySubLabel_);

    denyLayout->addWidget(denyTextCol, 1, Qt::AlignVCenter);

    denyFrame_->clicked = [this] {
      radioDeny_->setChecked(true);
      onDefaultPolicyChanged(1);
    };
    addRow(defaultCard_, denyFrame_);

    layout->addWidget(defaultCard_);

    connect(defaultBtnGroup_, &QButtonGroup::idClicked, this, [this](int id) {
      onDefaultPolicyChanged(id);
    });

    connect(dmGroup_, &QButtonGroup::idClicked, this, [this](int id) {
      if (radioDeny_->isChecked() || !profileService_) return;
      QString mode = QStringLiteral("quiet");
      QString policy = QStringLiteral("quiet");
      if (id == 0) {
        mode = QStringLiteral("collapse_all");
        policy = QStringLiteral("quiet");
      } else if (id == 2) {
        mode = QStringLiteral("expand_all");
        policy = QStringLiteral("prompt");
      }
      profileService_->setRequestDisplayMode(permissionKey_, mode);
      profileService_->setPermissionDefaultPolicy(permissionKey_, policy);
    });

    // Zoom Card (only for zoomLevels)
    zoomCard_ = makeCard(column, I18n::text(QStringLiteral("settings.site.default_zoom_card")));
    auto *zoomRowWidget = new QWidget(zoomCard_);
    auto *zoomRowLayout = new QHBoxLayout(zoomRowWidget);
    zoomRowLayout->setContentsMargins(18, 12, 18, 12);
    zoomRowLayout->setSpacing(12);
    auto *zoomLbl = new QLabel(I18n::text(QStringLiteral("settings.site.default_zoom_label")), zoomRowWidget);
    zoomLbl->setObjectName(QStringLiteral("settings-subpage-label"));
    zoomRowLayout->addWidget(zoomLbl, 1);
    zoomCombo_ = new QComboBox(zoomRowWidget);
    zoomCombo_->setMinimumWidth(160);
    for (const int pct : {25, 33, 50, 67, 75, 80, 90, 100, 110, 125, 150, 175, 200, 250, 300, 400, 500}) {
      const QString label = pct == 100
          ? I18n::text(QStringLiteral("settings.site.zoom_100_default"))
          : QStringLiteral("%1%").arg(pct);
      zoomCombo_->addItem(label, pct);
    }
    zoomRowLayout->addWidget(zoomCombo_);
    addRow(zoomCard_, zoomRowWidget);
    zoomCard_->setVisible(false);
    layout->addWidget(zoomCard_);

    connect(zoomCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int idx) {
      if (permissionKey_ == QLatin1String("zoomLevels") && idx >= 0) {
        const int pct = std::clamp(zoomCombo_->itemData(idx).toInt(), 25, 500);
        QSettings settings;
        settings.setValue(QStringLiteral("appearance/defaultZoomPercent"), pct);
        settings.setValue(QStringLiteral("appearance/defaultZoom"), zoomCombo_->itemText(idx));
      }
    });

    // 5. Customized site exceptions card
    customCard_ = makeCard(column, I18n::text(QStringLiteral("settings.site.customized_behaviors_card")));
    auto *customIntro = new QLabel(I18n::text(QStringLiteral("settings.site.customized_behaviors_intro")), customCard_);
    customIntro->setObjectName(QStringLiteral("settings-subpage-note"));
    cardLayout(customCard_)->addWidget(customIntro);

    // Denied group
    auto *deniedSection = new QWidget(customCard_);
    auto *deniedSecLayout = new QVBoxLayout(deniedSection);
    deniedSecLayout->setContentsMargins(0, 0, 0, 0);
    deniedSecLayout->setSpacing(0);

    auto *deniedHeader = new QWidget(deniedSection);
    auto *deniedHLayout = new QHBoxLayout(deniedHeader);
    deniedHLayout->setContentsMargins(18, 12, 18, 8);
    deniedHLayout->setSpacing(12);

    deniedTitleLabel_ = new QLabel(deniedHeader);
    deniedTitleLabel_->setObjectName(QStringLiteral("settings-subpage-group-title"));
    deniedHLayout->addWidget(deniedTitleLabel_, 1);

    auto *addDeniedBtn = new QPushButton(I18n::text(QStringLiteral("common.add")), deniedHeader);
    addDeniedBtn->setObjectName(QStringLiteral("settings-add-btn"));
    addDeniedBtn->setCursor(Qt::PointingHandCursor);
    connect(addDeniedBtn, &QPushButton::clicked, this, [this] { showAddSiteDialog(false); });
    deniedHLayout->addWidget(addDeniedBtn);
    deniedSecLayout->addWidget(deniedHeader);

    deniedListWidget_ = new QWidget(deniedSection);
    deniedListLayout_ = new QVBoxLayout(deniedListWidget_);
    deniedListLayout_->setContentsMargins(0, 0, 0, 0);
    deniedListLayout_->setSpacing(0);
    deniedSecLayout->addWidget(deniedListWidget_);
    addRow(customCard_, deniedSection);

    // Allowed group
    auto *allowedSection = new QWidget(customCard_);
    auto *allowedSecLayout = new QVBoxLayout(allowedSection);
    allowedSecLayout->setContentsMargins(0, 0, 0, 0);
    allowedSecLayout->setSpacing(0);

    auto *allowedHeader = new QWidget(allowedSection);
    auto *allowedHLayout = new QHBoxLayout(allowedHeader);
    allowedHLayout->setContentsMargins(18, 12, 18, 8);
    allowedHLayout->setSpacing(12);

    allowedTitleLabel_ = new QLabel(allowedHeader);
    allowedTitleLabel_->setObjectName(QStringLiteral("settings-subpage-group-title"));
    allowedHLayout->addWidget(allowedTitleLabel_, 1);

    auto *addAllowedBtn = new QPushButton(I18n::text(QStringLiteral("common.add")), allowedHeader);
    addAllowedBtn->setObjectName(QStringLiteral("settings-add-btn"));
    addAllowedBtn->setCursor(Qt::PointingHandCursor);
    connect(addAllowedBtn, &QPushButton::clicked, this, [this] { showAddSiteDialog(true); });
    allowedHLayout->addWidget(addAllowedBtn);
    allowedSecLayout->addWidget(allowedHeader);

    allowedListWidget_ = new QWidget(allowedSection);
    allowedListLayout_ = new QVBoxLayout(allowedListWidget_);
    allowedListLayout_->setContentsMargins(0, 0, 0, 0);
    allowedListLayout_->setSpacing(0);
    allowedSecLayout->addWidget(allowedListWidget_);
    addRow(customCard_, allowedSection);

    layout->addWidget(customCard_);
    layout->addStretch(1);

    outer->addWidget(column, 2);
    outer->addStretch(1);
  }

  void configure(const QString &permissionKey) {
    permissionKey_ = permissionKey;
    if (filterEdit_) {
      const QSignalBlocker blocker(filterEdit_);
      filterEdit_->clear();
    }
    hasDeviceSelector_ = false;
    hasDisplayMode_ = false;
    bool supportsSiteExceptions = true;

    if (permissionKey == QLatin1String("geolocation")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.location")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.location_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Location).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::LocationSlash).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.location_allow")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.location_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.location_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.location_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.location_allowed_list")));
      hasDisplayMode_ = true;
    } else if (permissionKey == QLatin1String("camera")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.camera")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.camera_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Camera).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::CameraSlash).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.camera_allow")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.camera_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.camera_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.camera_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.camera_allowed_list")));
    } else if (permissionKey == QLatin1String("microphone")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.microphone")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.microphone_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Microphone).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::MicrophoneSlash).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.microphone_allow")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.microphone_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.microphone_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.microphone_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.microphone_allowed_list")));
      hasDeviceSelector_ = true;
    } else if (permissionKey == QLatin1String("notifications")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.notifications")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.notifications_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Notification).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::NotificationSlash).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.notifications_allow")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.notifications_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.notifications_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.notifications_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.notifications_allowed_list")));
      hasDisplayMode_ = true;
    } else if (permissionKey == QLatin1String("clipboard")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.clipboard")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.clipboard_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Clipboard).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Clipboard).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.clipboard_allow")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.clipboard_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.clipboard_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.clipboard_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.clipboard_allowed_list")));
    } else if (permissionKey == QLatin1String("localFonts")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.local_fonts")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.local_fonts_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Fonts).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Fonts).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.local_fonts_allow")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.local_fonts_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.local_fonts_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.local_fonts_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.local_fonts_allowed_list")));
    } else if (permissionKey == QLatin1String("mouseLock")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.pointer_lock")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.pointer_lock_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Mouse).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Mouse).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.pointer_lock_allow")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.pointer_lock_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.pointer_lock_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.pointer_lock_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.pointer_lock_allowed_list")));
    } else if (permissionKey == QLatin1String("screenShare")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.screen_sharing")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.screen_sharing_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Window).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Window).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.screen_sharing_allow")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.screen_sharing_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.screen_sharing_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.screen_sharing_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.screen_sharing_allowed_list")));
    } else if (permissionKey == QLatin1String("javascript")) {
      titleLabel_->setText(QStringLiteral("JavaScript"));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.javascript_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Javascript).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::JavascriptSlash).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.javascript_allow_recommended")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.javascript_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.javascript_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.javascript_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.javascript_allowed_list")));
    } else if (permissionKey == QLatin1String("images")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.images")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.images_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Image).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::ImageSlash).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.images_allow_recommended")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.images_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.images_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.images_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.images_allowed_list")));
    } else if (permissionKey == QLatin1String("popups")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.popups")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.popups_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Popup).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::PopupSlash).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.popups_allow_send")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.popups_deny_recommended")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.popups_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.popups_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.popups_allowed_list")));
    } else if (permissionKey == QLatin1String("sound")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.sound")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.sound_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Audio).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Audio).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.sound_allow_recommended")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.sound_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.sound_deny_desc")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.sound_denied_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.sound_allowed_list")));
    } else if (permissionKey == QLatin1String("zoomLevels")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.zoom_levels")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.zoom_levels_intro")));
      deniedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.zoom_custom_list")));
      allowedTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.zoom_standard_list")));
    } else if (permissionKey == QLatin1String("pdf")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.pdf_documents")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.pdf_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Pdf).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Download).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.pdf_open_in_browser")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.pdf_download")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.pdf_download_desc")));
      supportsSiteExceptions = false;
    } else if (permissionKey == QLatin1String("protectedContent")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.protected_content")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.protected_content_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::ProtectedContent).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::ProtectedContent).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.protected_content_allow_recommended")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.protected_content_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.protected_content_deny_desc")));
      supportsSiteExceptions = false;  // Gecko media.eme.enabled is a global preference
    } else if (permissionKey == QLatin1String("jsOptimize")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.v8_optimizer")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.v8_optimizer_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::JsOptimize).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::JsOptimize).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.v8_optimizer_allow_recommended")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.v8_optimizer_deny")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.v8_optimizer_deny_desc")));
      supportsSiteExceptions = false;  // SpiderMonkey JIT flags are global restart-only prefs
    } else if (permissionKey == QLatin1String("autoFullscreen")) {
      titleLabel_->setText(I18n::text(QStringLiteral("settings.site.auto_fullscreen")));
      introLabel_->setText(I18n::text(QStringLiteral("settings.site.auto_fullscreen_intro")));
      allowIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Fullscreen).pixmap(18, 18));
      denyIconLabel_->setPixmap(BrowserIcons::icon(BrowserIcon::Fullscreen).pixmap(18, 18));
      allowTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.auto_fullscreen_block_recommended")));
      denyTitleLabel_->setText(I18n::text(QStringLiteral("settings.site.auto_fullscreen_allow")));
      denySubLabel_->setText(I18n::text(QStringLiteral("settings.site.auto_fullscreen_allow_desc")));
      supportsSiteExceptions = false;  // full-screen-api.allow-trusted-requests-only is global
    }

    const bool isZoom = (permissionKey == QLatin1String("zoomLevels"));
    const bool isJsOptimize = (permissionKey == QLatin1String("jsOptimize"));

    if (restartNoticeLabel_) {
      restartNoticeLabel_->setText(I18n::text(QStringLiteral("settings.site.restart_required_note")));
      restartNoticeLabel_->setVisible(isJsOptimize);
    }
    if (defaultCard_) defaultCard_->setVisible(!isZoom);
    if (zoomCard_) zoomCard_->setVisible(isZoom);
    if (customCard_) customCard_->setVisible(supportsSiteExceptions);
    if (filterEdit_) filterEdit_->setVisible(supportsSiteExceptions);
    if (deviceContainer_) deviceContainer_->setVisible(hasDeviceSelector_);
    if (displayModeContainer_) displayModeContainer_->setVisible(hasDisplayMode_);

    refresh();
  }

  void refresh() {
    if (!profileService_ || permissionKey_.isEmpty()) return;

    if (permissionKey_ == QLatin1String("zoomLevels")) {
      QSettings settings;
      int pct = settings.value(QStringLiteral("appearance/defaultZoomPercent"), 0).toInt();
      if (pct < 25 || pct > 500) {
        const QString legacy = settings.value(QStringLiteral("appearance/defaultZoom")).toString();
        const QRegularExpression digits(QStringLiteral("(\\d{2,3})"));
        const auto match = digits.match(legacy);
        pct = match.hasMatch() ? std::clamp(match.captured(1).toInt(), 25, 500) : 100;
      }
      const QSignalBlocker blocker(zoomCombo_);
      const int idx = zoomCombo_->findData(pct);
      zoomCombo_->setCurrentIndex(idx >= 0 ? idx : zoomCombo_->findData(100));
      populateSiteList(deniedListLayout_, profileService_->deniedOrigins(permissionKey_));
      populateSiteList(allowedListLayout_, profileService_->allowedOrigins(permissionKey_));
      if (filterEdit_ && !filterEdit_->text().isEmpty()) filterSites(filterEdit_->text());
      return;
    }

    bool isDeny = false;
    if (permissionKey_ == QLatin1String("javascript")) {
      isDeny = !profileService_->isJavascriptEnabled();
    } else if (permissionKey_ == QLatin1String("images")) {
      isDeny = !profileService_->isAutoLoadImagesEnabled();
    } else if (permissionKey_ == QLatin1String("popups")) {
      isDeny = !profileService_->arePopupsAllowed();
    } else if (permissionKey_ == QLatin1String("sound")) {
      isDeny = !profileService_->isSoundAllowed();
    } else if (permissionKey_ == QLatin1String("pdf")) {
      isDeny = !profileService_->openPdfInBrowser();
    } else if (permissionKey_ == QLatin1String("protectedContent")) {
      isDeny = !profileService_->isProtectedContentEnabled();
    } else if (permissionKey_ == QLatin1String("jsOptimize")) {
      isDeny = !profileService_->isJsOptimizationEnabled();
    } else if (permissionKey_ == QLatin1String("autoFullscreen")) {
      isDeny = profileService_->isAutoFullscreenAllowed();
    } else {
      isDeny = (profileService_->permissionDefaultPolicy(permissionKey_) == QLatin1String("deny"));
    }

    {
      const QSignalBlocker blocker(defaultBtnGroup_);
      radioAllow_->setChecked(!isDeny);
      radioDeny_->setChecked(isDeny);
    }

    if (hasDisplayMode_) {
      displayModeContainer_->setVisible(!isDeny);
      const QString mode = profileService_->requestDisplayMode(permissionKey_);
      const QSignalBlocker blocker(dmGroup_);
      if (mode == QLatin1String("collapse_all")) radioCollapseAll_->setChecked(true);
      else if (mode == QLatin1String("expand_all")) radioExpandAll_->setChecked(true);
      else radioQuiet_->setChecked(true);
    }

    if (hasDeviceSelector_ && deviceCombo_) {
      const QString dev = profileService_->preferredAudioInputDevice();
      const QSignalBlocker blocker(deviceCombo_);
      const int idx = deviceCombo_->findText(dev);
      if (idx >= 0) {
        deviceCombo_->setCurrentIndex(idx);
      } else if (!dev.isEmpty()) {
        deviceCombo_->addItem(dev);
        deviceCombo_->setCurrentIndex(deviceCombo_->count() - 1);
      } else {
        deviceCombo_->setCurrentIndex(0);
      }
    }

    if (customCard_ && customCard_->isVisible()) {
      populateSiteList(deniedListLayout_, profileService_->deniedOrigins(permissionKey_));
      populateSiteList(allowedListLayout_, profileService_->allowedOrigins(permissionKey_));
      if (filterEdit_ && !filterEdit_->text().isEmpty()) filterSites(filterEdit_->text());
    }
  }

 private:
  void filterSites(const QString &query) {
    const QString term = query.trimmed().toCaseFolded();
    const auto filterLayout = [term](QVBoxLayout *layout) {
      if (!layout) return;
      for (int i = 0; i < layout->count(); ++i) {
        auto *w = layout->itemAt(i)->widget();
        if (!w) continue;
        const QString origin = w->property("originText").toString();
        if (!origin.isEmpty()) w->setVisible(term.isEmpty() || origin.toCaseFolded().contains(term));
      }
    };
    filterLayout(deniedListLayout_);
    filterLayout(allowedListLayout_);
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
    const QString accentHex = accent.name(QColor::HexRgb);
    const QString accentHoverHex = (light ? accent.darker(110) : accent.lighter(112)).name(QColor::HexRgb);
    const QString accentFgHex = accentFg.name(QColor::HexRgb);
    dialog.setStyleSheet(QStringLiteral(R"CSS(
      QDialog { background: %1; color: %2; border: 1px solid %4; border-radius: 12px; }
      QLabel { color: %2; font-size: 13px; }
      QLineEdit { min-height: 34px; background: %3; color: %2; border: 1px solid %4; border-radius: 7px; padding: 0 10px; font-size: 13px; }
      QLineEdit:focus { border: 2px solid %5; padding: 0 9px; }
      QPushButton { min-height: 32px; background: %6; color: %2; border: 1px solid %4; border-radius: 7px; padding: 0 16px; font-weight: 550; }
      QPushButton:hover { background: %7; }
      QPushButton#primary { background: %5; color: %8; border: 1px solid %5; }
      QPushButton#primary:hover { background: %9; border-color: %9; }
    )CSS").arg(light ? QStringLiteral("#ffffff") : QStringLiteral("#151d26"),
               light ? QStringLiteral("#17212b") : QStringLiteral("#edf5fc"),
               light ? QStringLiteral("#f4f7fa") : QStringLiteral("#111820"),
               light ? QStringLiteral("#c7d1dc") : QStringLiteral("#3a4958"),
               accentHex,
               light ? QStringLiteral("#edf2f7") : QStringLiteral("#232b36"),
               light ? QStringLiteral("#e1e8f0") : QStringLiteral("#2c3644"),
               accentFgHex,
               accentHoverHex));

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(20, 20, 20, 20);
    layout->setSpacing(14);

    auto *titleLbl = new QLabel(
        allow ? I18n::text(QStringLiteral("settings.site.add_allowed_site"))
              : I18n::text(QStringLiteral("settings.site.add_blocked_site")),
        &dialog);
    titleLbl->setStyleSheet(QStringLiteral("font-size: 16px; font-weight: 650;"));
    layout->addWidget(titleLbl);

    auto *descLbl = new QLabel(I18n::text(QStringLiteral("settings.site.add_site_prompt")), &dialog);
    descLbl->setWordWrap(true);
    layout->addWidget(descLbl);

    auto *edit = new QLineEdit(&dialog);
    edit->setPlaceholderText(QStringLiteral("https://www.example.com"));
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
      QString urlStr = edit->text().trimmed();
      if (!urlStr.isEmpty()) {
        if (!urlStr.startsWith(QLatin1String("http://")) && !urlStr.startsWith(QLatin1String("https://"))) {
          urlStr = QStringLiteral("https://") + urlStr;
        }
        const QUrl url(urlStr);
        if (url.isValid() && !url.host().isEmpty()) {
          const QString origin = url.scheme() + QStringLiteral("://") + url.authority();
          profileService_->addSitePermissionRule(permissionKey_, origin, allow);
          refresh();
        }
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
      iconLbl->setPixmap(BrowserIcons::icon(BrowserIcon::Website).pixmap(16, 16));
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
      delBtn->setAccessibleName(I18n::text(QStringLiteral("common.remove_item")).arg(origin));
      connect(delBtn, &QPushButton::clicked, this, [this, origin] {
        if (profileService_) profileService_->removeSitePermissionRule(permissionKey_, origin);
        refresh();
      });
      rowLayout->addWidget(delBtn);

      layout->addWidget(row);
    }
  }

  void onDefaultPolicyChanged(int optionId) {
    if (!profileService_ || permissionKey_.isEmpty()) return;

    if (permissionKey_ == QLatin1String("javascript")) {
      profileService_->setJavascriptEnabled(optionId == 0);
      return;
    }
    if (permissionKey_ == QLatin1String("images")) {
      profileService_->setAutoLoadImagesEnabled(optionId == 0);
      return;
    }
    if (permissionKey_ == QLatin1String("popups")) {
      profileService_->setPopupsAllowed(optionId == 0);
      return;
    }
    if (permissionKey_ == QLatin1String("sound")) {
      profileService_->setSoundAllowed(optionId == 0);
      return;
    }
    if (permissionKey_ == QLatin1String("pdf")) {
      profileService_->setOpenPdfInBrowser(optionId == 0);
      return;
    }
    if (permissionKey_ == QLatin1String("protectedContent")) {
      profileService_->setProtectedContentEnabled(optionId == 0);
      return;
    }
    if (permissionKey_ == QLatin1String("jsOptimize")) {
      profileService_->setJsOptimizationEnabled(optionId == 0);
      return;
    }
    if (permissionKey_ == QLatin1String("autoFullscreen")) {
      profileService_->setAutoFullscreenAllowed(optionId == 1);
      return;
    }

    const bool isDeny = (optionId == 1);
    if (isDeny) {
      if (hasDisplayMode_) displayModeContainer_->setVisible(false);
      profileService_->setPermissionDefaultPolicy(permissionKey_, QStringLiteral("deny"));
    } else {
      if (hasDisplayMode_) {
        displayModeContainer_->setVisible(true);
        const QString mode = profileService_->requestDisplayMode(permissionKey_);
        profileService_->setPermissionDefaultPolicy(
            permissionKey_,
            mode == QLatin1String("expand_all") ? QStringLiteral("prompt") : QStringLiteral("quiet"));
      } else {
        profileService_->setPermissionDefaultPolicy(permissionKey_, QStringLiteral("prompt"));
      }
    }
  }

  BrowserProfileService *profileService_ = nullptr;
  std::function<void()> onBack_;
  QString permissionKey_;

  QLabel *titleLabel_ = nullptr;
  QLineEdit *filterEdit_ = nullptr;
  QLabel *introLabel_ = nullptr;
  QLabel *restartNoticeLabel_ = nullptr;
  QWidget *deviceContainer_ = nullptr;
  QComboBox *deviceCombo_ = nullptr;

  QFrame *defaultCard_ = nullptr;
  ClickableFrame *allowFrame_ = nullptr;
  QRadioButton *radioAllow_ = nullptr;
  QLabel *allowIconLabel_ = nullptr;
  QLabel *allowTitleLabel_ = nullptr;

  QWidget *displayModeContainer_ = nullptr;
  QButtonGroup *dmGroup_ = nullptr;
  QRadioButton *radioCollapseAll_ = nullptr;
  QRadioButton *radioQuiet_ = nullptr;
  QRadioButton *radioExpandAll_ = nullptr;

  ClickableFrame *denyFrame_ = nullptr;
  QRadioButton *radioDeny_ = nullptr;
  QLabel *denyIconLabel_ = nullptr;
  QLabel *denyTitleLabel_ = nullptr;
  QLabel *denySubLabel_ = nullptr;

  QButtonGroup *defaultBtnGroup_ = nullptr;
  QFrame *zoomCard_ = nullptr;
  QComboBox *zoomCombo_ = nullptr;

  QFrame *customCard_ = nullptr;
  QLabel *deniedTitleLabel_ = nullptr;
  QLabel *allowedTitleLabel_ = nullptr;
  QWidget *deniedListWidget_ = nullptr;
  QWidget *allowedListWidget_ = nullptr;
  QVBoxLayout *deniedListLayout_ = nullptr;
  QVBoxLayout *allowedListLayout_ = nullptr;

  bool hasDeviceSelector_ = false;
  bool hasDisplayMode_ = false;
};

QWidget *SettingsPage::createContentSection() {
  contentStack_ = new ContentDynamicStackedWidget;
  contentStack_->setObjectName(QStringLiteral("settings-content-stack"));

  contentSubpage_ = new SitePermissionDetailSubpage(
      profileService_,
      [this] {
        if (contentStack_) {
          contentStack_->setCurrentIndex(0);
          contentStack_->updateGeometry();
          QWidget *p = contentStack_->parentWidget();
          while (p) {
            if (auto *scroll = qobject_cast<QScrollArea *>(p)) {
              scroll->verticalScrollBar()->setValue(0);
              break;
            }
            p = p->parentWidget();
          }
        }
        if (updateContentSubtitles_) updateContentSubtitles_();
      },
      contentStack_);

  Section section = makeSection(I18n::text(QStringLiteral("settings.category.content")),
                                I18n::text(QStringLiteral("settings.description.content")));

  auto openSubpage = [this](const QString &key) {
    if (contentSubpage_ && contentStack_) {
      contentSubpage_->configure(key);
      contentStack_->setCurrentIndex(1);
      contentStack_->updateGeometry();
      QWidget *p = contentStack_->parentWidget();
      while (p) {
        if (auto *scroll = qobject_cast<QScrollArea *>(p)) {
          scroll->verticalScrollBar()->setValue(0);
          break;
        }
        p = p->parentWidget();
      }
    }
  };

  // =========================================================================
  // 1. İZİNLER KARTI (Site Permissions)
  // =========================================================================
  auto *permissionsCard = makeCard(section.page, I18n::text(QStringLiteral("settings.privacy.permissions_card")));

  const auto getGeoSub = [this] {
    return profileService_->permissionDefaultPolicy(QStringLiteral("geolocation")) == QStringLiteral("deny")
        ? I18n::text(QStringLiteral("settings.site.location_deny"))
        : I18n::text(QStringLiteral("settings.site.location_allow"));
  };
  InteractiveSettingRowResult geoRow = makeInteractiveSettingRow(
      permissionsCard, BrowserIcon::Location, I18n::text(QStringLiteral("settings.site.location")), getGeoSub(),
      [openSubpage] { openSubpage(QStringLiteral("geolocation")); });
  if (auto *geoTitle = geoRow.frame->findChild<QLabel *>(QStringLiteral("settings-row-title"))) {
    dalinira::i18n::bindText(geoTitle, QStringLiteral("settings.site.location"));
  }
  addRow(permissionsCard, geoRow.frame);

  const auto getCamSub = [this] {
    return profileService_->permissionDefaultPolicy(QStringLiteral("camera")) == QStringLiteral("deny")
        ? I18n::text(QStringLiteral("settings.site.camera_deny"))
        : I18n::text(QStringLiteral("settings.site.camera_allow"));
  };
  InteractiveSettingRowResult camRow = makeInteractiveSettingRow(
      permissionsCard, BrowserIcon::Camera, I18n::text(QStringLiteral("settings.site.camera")), getCamSub(),
      [openSubpage] { openSubpage(QStringLiteral("camera")); });
  addRow(permissionsCard, camRow.frame);

  const auto getMicSub = [this] {
    return profileService_->permissionDefaultPolicy(QStringLiteral("microphone")) == QStringLiteral("deny")
        ? I18n::text(QStringLiteral("settings.site.microphone_deny"))
        : I18n::text(QStringLiteral("settings.site.microphone_allow"));
  };
  InteractiveSettingRowResult micRow = makeInteractiveSettingRow(
      permissionsCard, BrowserIcon::Microphone, I18n::text(QStringLiteral("settings.site.microphone")), getMicSub(),
      [openSubpage] { openSubpage(QStringLiteral("microphone")); });
  addRow(permissionsCard, micRow.frame);

  const auto getNotifSub = [this] {
    return profileService_->permissionDefaultPolicy(QStringLiteral("notifications")) == QStringLiteral("deny")
        ? I18n::text(QStringLiteral("settings.site.notifications_deny"))
        : I18n::text(QStringLiteral("settings.site.notifications_allow"));
  };
  InteractiveSettingRowResult notifRow = makeInteractiveSettingRow(
      permissionsCard, BrowserIcon::Notification, I18n::text(QStringLiteral("settings.site.notifications")), getNotifSub(),
      [openSubpage] { openSubpage(QStringLiteral("notifications")); });
  addRow(permissionsCard, notifRow.frame);

  // Additional permissions (accordion)
  auto extraPerms = makeCollapsibleSectionRow(permissionsCard, I18n::text(QStringLiteral("settings.privacy.additional_permissions")));
  addRow(permissionsCard, extraPerms.headerRow);

  const auto getClipSub = [this] {
    return profileService_->permissionDefaultPolicy(QStringLiteral("clipboard")) == QStringLiteral("deny")
        ? I18n::text(QStringLiteral("settings.site.clipboard_deny"))
        : I18n::text(QStringLiteral("settings.site.clipboard_allow"));
  };
  const auto getFontsSub = [this] {
    return profileService_->permissionDefaultPolicy(QStringLiteral("localFonts")) == QStringLiteral("deny")
        ? I18n::text(QStringLiteral("settings.site.local_fonts_deny"))
        : I18n::text(QStringLiteral("settings.site.local_fonts_allow"));
  };
  const auto getMouseSub = [this] {
    return profileService_->permissionDefaultPolicy(QStringLiteral("mouseLock")) == QStringLiteral("deny")
        ? I18n::text(QStringLiteral("settings.site.pointer_lock_deny"))
        : I18n::text(QStringLiteral("settings.site.pointer_lock_allow"));
  };
  const auto getScreenSub = [this] {
    return profileService_->permissionDefaultPolicy(QStringLiteral("screenShare")) == QStringLiteral("deny")
        ? I18n::text(QStringLiteral("settings.site.screen_sharing_deny"))
        : I18n::text(QStringLiteral("settings.site.screen_sharing_allow"));
  };

  InteractiveSettingRowResult clipRow = makeInteractiveSettingRow(
      extraPerms.childContainer, BrowserIcon::Clipboard, I18n::text(QStringLiteral("settings.site.clipboard")), getClipSub(),
      [openSubpage] { openSubpage(QStringLiteral("clipboard")); });
  extraPerms.childContainer->layout()->addWidget(clipRow.frame);

  InteractiveSettingRowResult fontsRow = makeInteractiveSettingRow(
      extraPerms.childContainer, BrowserIcon::Fonts, I18n::text(QStringLiteral("settings.site.local_fonts")), getFontsSub(),
      [openSubpage] { openSubpage(QStringLiteral("localFonts")); });
  extraPerms.childContainer->layout()->addWidget(fontsRow.frame);

  InteractiveSettingRowResult mouseRow = makeInteractiveSettingRow(
      extraPerms.childContainer, BrowserIcon::Mouse, I18n::text(QStringLiteral("settings.site.pointer_lock")), getMouseSub(),
      [openSubpage] { openSubpage(QStringLiteral("mouseLock")); });
  extraPerms.childContainer->layout()->addWidget(mouseRow.frame);

  InteractiveSettingRowResult screenRow = makeInteractiveSettingRow(
      extraPerms.childContainer, BrowserIcon::Window, I18n::text(QStringLiteral("settings.site.screen_sharing")), getScreenSub(),
      [openSubpage] { openSubpage(QStringLiteral("screenShare")); });
  extraPerms.childContainer->layout()->addWidget(screenRow.frame);

  addRow(permissionsCard, extraPerms.childContainer);
  section.layout->addWidget(permissionsCard);

  // =========================================================================
  // 2. İÇERİK VE MEDYA İZİNLERİ KARTI (Content & Media Permissions)
  // =========================================================================
  auto *contentCard = makeCard(section.page, I18n::text(QStringLiteral("settings.privacy.content_card")));

  const auto getJsSub = [this] {
    return profileService_->isJavascriptEnabled()
        ? I18n::text(QStringLiteral("settings.privacy.javascript_allowed"))
        : I18n::text(QStringLiteral("settings.site.javascript_deny"));
  };
  const auto getImgSub = [this] {
    return profileService_->isAutoLoadImagesEnabled()
        ? I18n::text(QStringLiteral("settings.privacy.images_allowed"))
        : I18n::text(QStringLiteral("settings.site.images_deny"));
  };
  const auto getPopupSub = [this] {
    return !profileService_->arePopupsAllowed()
        ? I18n::text(QStringLiteral("settings.privacy.popups_blocked"))
        : I18n::text(QStringLiteral("settings.privacy.popups_allowed"));
  };
  const auto getSoundSub = [this] {
    return profileService_->isSoundAllowed()
        ? I18n::text(QStringLiteral("settings.privacy.sound_allowed"))
        : I18n::text(QStringLiteral("settings.site.sound_deny"));
  };
  const auto getAutoFullscreenSub = [this] {
    return profileService_->isAutoFullscreenAllowed()
        ? I18n::text(QStringLiteral("settings.site.auto_fullscreen_allow"))
        : I18n::text(QStringLiteral("settings.privacy.auto_fullscreen_blocked"));
  };
  const auto getProtectedContentSub = [this] {
    return profileService_->isProtectedContentEnabled()
        ? I18n::text(QStringLiteral("settings.privacy.protected_content_allowed"))
        : I18n::text(QStringLiteral("settings.site.protected_content_deny"));
  };
  const auto getPdfSub = [this] {
    return profileService_->openPdfInBrowser()
        ? I18n::text(QStringLiteral("settings.site.pdf_open_in_browser"))
        : I18n::text(QStringLiteral("settings.site.pdf_download"));
  };
  const auto getJsOptimizeSub = [this] {
    return profileService_->isJsOptimizationEnabled()
        ? I18n::text(QStringLiteral("settings.privacy.v8_optimizer_allowed"))
        : I18n::text(QStringLiteral("settings.site.v8_optimizer_deny"));
  };

  InteractiveSettingRowResult jsRow = makeInteractiveSettingRow(
      contentCard, BrowserIcon::Javascript, QStringLiteral("JavaScript"), getJsSub(),
      [openSubpage] { openSubpage(QStringLiteral("javascript")); });
  addRow(contentCard, jsRow.frame);

  InteractiveSettingRowResult imgRow = makeInteractiveSettingRow(
      contentCard, BrowserIcon::Image, I18n::text(QStringLiteral("settings.site.images")), getImgSub(),
      [openSubpage] { openSubpage(QStringLiteral("images")); });
  addRow(contentCard, imgRow.frame);

  InteractiveSettingRowResult popupRow = makeInteractiveSettingRow(
      contentCard, BrowserIcon::Popup, I18n::text(QStringLiteral("settings.site.popups")), getPopupSub(),
      [openSubpage] { openSubpage(QStringLiteral("popups")); });
  addRow(contentCard, popupRow.frame);

  // Autoplay (media.autoplay.default — kept independent from Sound permission)
  auto *autoplayCombo = new QComboBox(contentCard);
  autoplayCombo->setObjectName(QStringLiteral("settings-autoplay-policy"));
  autoplayCombo->addItem(I18n::text(QStringLiteral("settings.site.autoplay_allow")), QStringLiteral("allow"));
  autoplayCombo->addItem(I18n::text(QStringLiteral("settings.site.autoplay_block_audio")), QStringLiteral("block_audio"));
  autoplayCombo->addItem(I18n::text(QStringLiteral("settings.site.autoplay_block_all")), QStringLiteral("block_all"));
  const int autoplayIdx = autoplayCombo->findData(profileService_->autoplayPolicy());
  autoplayCombo->setCurrentIndex(autoplayIdx >= 0 ? autoplayIdx : 1);
  connect(autoplayCombo, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, autoplayCombo](int idx) {
    if (idx >= 0) profileService_->setAutoplayPolicy(autoplayCombo->itemData(idx).toString());
  });
  addRow(contentCard, settingRow(
      contentCard,
      I18n::text(QStringLiteral("settings.site.autoplay")),
      I18n::text(QStringLiteral("settings.site.autoplay_desc")),
      autoplayCombo,
      BrowserIcon::Play,
      true));

  InteractiveSettingRowResult soundRow = makeInteractiveSettingRow(
      contentCard, BrowserIcon::Audio, I18n::text(QStringLiteral("settings.site.sound")), getSoundSub(),
      [openSubpage] { openSubpage(QStringLiteral("sound")); });
  addRow(contentCard, soundRow.frame);

  InteractiveSettingRowResult autoFullscreenRow = makeInteractiveSettingRow(
      contentCard, BrowserIcon::Fullscreen, I18n::text(QStringLiteral("settings.site.auto_fullscreen")), getAutoFullscreenSub(),
      [openSubpage] { openSubpage(QStringLiteral("autoFullscreen")); });
  addRow(contentCard, autoFullscreenRow.frame);

  InteractiveSettingRowResult protectedContentRow = makeInteractiveSettingRow(
      contentCard, BrowserIcon::ProtectedContent, I18n::text(QStringLiteral("settings.site.protected_content")), getProtectedContentSub(),
      [openSubpage] { openSubpage(QStringLiteral("protectedContent")); });
  addRow(contentCard, protectedContentRow.frame);

  // Additional content settings (accordion)
  auto extraContent = makeCollapsibleSectionRow(contentCard, I18n::text(QStringLiteral("settings.privacy.additional_content_settings")));
  addRow(contentCard, extraContent.headerRow);

  InteractiveSettingRowResult zoomRow = makeInteractiveSettingRow(
      extraContent.childContainer, BrowserIcon::Zoom, I18n::text(QStringLiteral("settings.site.zoom_levels")),
      I18n::text(QStringLiteral("settings.privacy.zoom_levels_summary")),
      [openSubpage] { openSubpage(QStringLiteral("zoomLevels")); });
  extraContent.childContainer->layout()->addWidget(zoomRow.frame);

  InteractiveSettingRowResult pdfRow = makeInteractiveSettingRow(
      extraContent.childContainer, BrowserIcon::Pdf, I18n::text(QStringLiteral("settings.site.pdf_documents")), getPdfSub(),
      [openSubpage] { openSubpage(QStringLiteral("pdf")); });
  extraContent.childContainer->layout()->addWidget(pdfRow.frame);

  InteractiveSettingRowResult jsOptimizeRow = makeInteractiveSettingRow(
      extraContent.childContainer, BrowserIcon::JsOptimize, I18n::text(QStringLiteral("settings.site.v8_optimizer")), getJsOptimizeSub(),
      [openSubpage] { openSubpage(QStringLiteral("jsOptimize")); });
  extraContent.childContainer->layout()->addWidget(jsOptimizeRow.frame);

  addRow(contentCard, extraContent.childContainer);
  section.layout->addWidget(contentCard);

  // =========================================================================
  // 3. KAYITLI SİTE İZİNLERİ VE SIFIRLAMA KARTI (Saved Permissions & Reset)
  // =========================================================================
  auto *sitePermsCard = makeCard(section.page, I18n::text(QStringLiteral("settings.privacy.saved_site_permissions_card")));

  auto *autoRevokeSwitch = new GlowToggleSwitch(sitePermsCard);
  autoRevokeSwitch->setChecked(profileService_->autoRevokeUnusedPermissions());
  autoRevokeSwitch->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.auto_revoke")));
  addRow(sitePermsCard, settingRow(
      sitePermsCard,
      I18n::text(QStringLiteral("settings.privacy.auto_revoke")),
      I18n::text(QStringLiteral("settings.privacy.auto_revoke_desc")),
      autoRevokeSwitch,
      BrowserIcon::Tune,
      true));
  connect(autoRevokeSwitch, &QCheckBox::toggled, this, [this](bool checked) {
    profileService_->setAutoRevokeUnusedPermissions(checked);
  });

  auto *list = new QListWidget(sitePermsCard);
  list->setObjectName(QStringLiteral("settings-data-list"));
  list->setAccessibleName(I18n::text(QStringLiteral("settings.privacy.persistent_site_permissions")));
  list->setMinimumHeight(180);

  auto *resetSelectedBtn = new QPushButton(I18n::text(QStringLiteral("settings.privacy.reset_selected_permission")), sitePermsCard);
  resetSelectedBtn->setProperty("danger", true);
  resetSelectedBtn->setCursor(Qt::PointingHandCursor);

  auto *resetAllBtn = new QPushButton(I18n::text(QStringLiteral("settings.site.reset_all_permissions")), sitePermsCard);
  resetAllBtn->setProperty("danger", true);
  resetAllBtn->setCursor(Qt::PointingHandCursor);

  auto *listContainer = new QWidget(sitePermsCard);
  auto *listLayout = new QVBoxLayout(listContainer);
  listLayout->setContentsMargins(18, 12, 18, 14);
  listLayout->setSpacing(10);
  listLayout->addWidget(list);
  auto *btnRow = new QHBoxLayout;
  btnRow->setSpacing(10);
  btnRow->addWidget(resetSelectedBtn);
  btnRow->addWidget(resetAllBtn);
  btnRow->addStretch(1);
  listLayout->addLayout(btnRow);
  addRow(sitePermsCard, listContainer);
  section.layout->addWidget(sitePermsCard);

  const auto refreshSavedPermissions = [this, list, resetAllBtn] {
    list->clear();
    const auto perms = profileService_->sitePermissions();
    for (const SitePermission &permission : perms) {
      if (!permission.isValid()) continue;
      auto *item = new QListWidgetItem(
          BrowserIcons::icon(permissionIcon(permission.permissionType())),
          QStringLiteral("%1 — %2\n%3").arg(permission.origin().host(), permissionText(permission.permissionType()), permissionState(permission)),
          list);
      item->setData(Qt::UserRole, permission.origin());
      item->setData(Qt::UserRole + 1, static_cast<int>(permission.permissionType()));
      item->setSizeHint(QSize(0, 54));
    }
    resetAllBtn->setEnabled(list->count() > 0);
    if (!list->count()) {
      auto *item = new QListWidgetItem(I18n::text(QStringLiteral("settings.privacy.no_persistent_permissions")), list);
      item->setFlags(Qt::NoItemFlags);
    }
  };
  languageRefreshers_.push_back(refreshSavedPermissions);
  refreshSavedPermissions();

  connect(profileService_, &BrowserProfileService::permissionsPolicyChanged, this, refreshSavedPermissions);
  connect(resetSelectedBtn, &QPushButton::clicked, this, [this, list, refreshSavedPermissions] {
    auto *item = list->currentItem();
    if (!item || !(item->flags() & Qt::ItemIsSelectable)) return;
    if (profileService_->resetSitePermission(
            item->data(Qt::UserRole).toUrl(),
            static_cast<SitePermission::PermissionType>(item->data(Qt::UserRole + 1).toInt()))) {
      refreshSavedPermissions();
    }
  });
  connect(resetAllBtn, &QPushButton::clicked, this, [this, refreshSavedPermissions] {
    if (QMessageBox::question(this,
                              I18n::text(QStringLiteral("settings.site.reset_all_permissions")),
                              I18n::text(QStringLiteral("settings.site.reset_all_permissions_confirm"))) == QMessageBox::Yes) {
      profileService_->resetAllSitePermissions();
      refreshSavedPermissions();
    }
  });

  updateContentSubtitles_ = [this, geoRow, getGeoSub, camRow, getCamSub, micRow, getMicSub, notifRow, getNotifSub,
                             clipRow, getClipSub, fontsRow, getFontsSub, mouseRow, getMouseSub, screenRow, getScreenSub,
                             jsRow, getJsSub, imgRow, getImgSub, popupRow, getPopupSub, soundRow, getSoundSub,
                             autoFullscreenRow, getAutoFullscreenSub, protectedContentRow, getProtectedContentSub,
                             pdfRow, getPdfSub, jsOptimizeRow, getJsOptimizeSub, autoplayCombo, autoRevokeSwitch] {
    if (geoRow.subtitleLabel) geoRow.subtitleLabel->setText(getGeoSub());
    if (camRow.subtitleLabel) camRow.subtitleLabel->setText(getCamSub());
    if (micRow.subtitleLabel) micRow.subtitleLabel->setText(getMicSub());
    if (notifRow.subtitleLabel) notifRow.subtitleLabel->setText(getNotifSub());
    if (clipRow.subtitleLabel) clipRow.subtitleLabel->setText(getClipSub());
    if (fontsRow.subtitleLabel) fontsRow.subtitleLabel->setText(getFontsSub());
    if (mouseRow.subtitleLabel) mouseRow.subtitleLabel->setText(getMouseSub());
    if (screenRow.subtitleLabel) screenRow.subtitleLabel->setText(getScreenSub());
    if (jsRow.subtitleLabel) jsRow.subtitleLabel->setText(getJsSub());
    if (imgRow.subtitleLabel) imgRow.subtitleLabel->setText(getImgSub());
    if (popupRow.subtitleLabel) popupRow.subtitleLabel->setText(getPopupSub());
    if (soundRow.subtitleLabel) soundRow.subtitleLabel->setText(getSoundSub());
    if (autoFullscreenRow.subtitleLabel) autoFullscreenRow.subtitleLabel->setText(getAutoFullscreenSub());
    if (protectedContentRow.subtitleLabel) protectedContentRow.subtitleLabel->setText(getProtectedContentSub());
    if (pdfRow.subtitleLabel) pdfRow.subtitleLabel->setText(getPdfSub());
    if (jsOptimizeRow.subtitleLabel) jsOptimizeRow.subtitleLabel->setText(getJsOptimizeSub());
    if (autoplayCombo && profileService_) {
      const QSignalBlocker blocker(autoplayCombo);
      autoplayCombo->setItemText(0, I18n::text(QStringLiteral("settings.site.autoplay_allow")));
      autoplayCombo->setItemText(1, I18n::text(QStringLiteral("settings.site.autoplay_block_audio")));
      autoplayCombo->setItemText(2, I18n::text(QStringLiteral("settings.site.autoplay_block_all")));
      const int idx = autoplayCombo->findData(profileService_->autoplayPolicy());
      if (idx >= 0) autoplayCombo->setCurrentIndex(idx);
    }
    if (autoRevokeSwitch && profileService_) {
      const QSignalBlocker blocker(autoRevokeSwitch);
      autoRevokeSwitch->setChecked(profileService_->autoRevokeUnusedPermissions());
    }
  };
  connect(profileService_, &BrowserProfileService::contentSettingsChanged, this, [this] {
    if (updateContentSubtitles_) updateContentSubtitles_();
  });
  connect(profileService_, &BrowserProfileService::permissionsPolicyChanged, this, [this] {
    if (updateContentSubtitles_) updateContentSubtitles_();
  });

  section.layout->addStretch();

  contentStack_->addWidget(section.page);
  contentStack_->addWidget(contentSubpage_);
  return contentStack_;
}
