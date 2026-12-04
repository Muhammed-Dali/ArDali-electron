#include "search_suggestion_service.h"
#include "settings_page.h"

#include "browser_profile_service.h"
#include "passwords/credential_vault_manager.h"
#include "feedback_links.h"
#include "song_finder_settings.h"
#include "tab_performance_manager.h"
#include "system_memory_pressure_monitor.h"
#include "desktop_tabs/tab_appearance.h"
#include "translate/translate_service.h"
#include "translate/language_detector.h"
#include "glow_toggle_switch.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include "i18n/widget_i18n.h"
#include "engine/engine_backend.h"
#include "engine/engine_type.h"
#include "core/engine_ui_profile.h"
#include "newtab/gecko_new_tab_controller.h"
#include "webapp/web_app_quick_launcher_settings.h"
#include "newtab/new_tab_html.h"
#include "core/keyboard_shortcut_service.h"
#include "core/search_engine_definition.h"
#include "core/web_app_installer.h"
#include "newtab/new_tab_scheme.h"
#include "newtab/new_tab_shortcuts.h"
#include "layout/browser_layout.h"
#include "layout/theme_catalog.h"
#include "layout/bookmark_bar_controller.h"
#include "layout/browser_layout_controller.h"
#include <QProcess>

#include <QAbstractButton>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDropEvent>
#include <QFileDialog>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QRadioButton>
#include <QStyle>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QSpinBox>
#include <QStackedWidget>
#include <QClipboard>
#include <QStandardPaths>
#include <QTreeWidget>
#include <QHeaderView>
#include <QInputDialog>
#include <QVBoxLayout>
#include "core/site_permission.h"
#include "core/default_browser_integration.h"
#include "core/startup_preferences.h"
#include "newtab/new_tab_background_store.h"

#include <algorithm>
#include <array>
#include <memory>

#include "settings_ui_helpers.h"
#include "settings_appearance_preview.h"

#include <QGridLayout>
#include <QToolButton>

using namespace dalinira::settings_ui;

namespace {
class WebAppShortcutList final : public QListWidget {
 public:
  using QListWidget::QListWidget;
  std::function<void()> orderChanged;

 protected:
  void dropEvent(QDropEvent *event) override {
    QListWidget::dropEvent(event);
    if (event->source() == this && orderChanged) orderChanged();
  }
};

// The New Tab's hidden ("removed") frequent sites of the selected engine.
QStringList hiddenFrequentSitesOfEngine(BrowserProfileService *profile) {
  if (!profile) return dalinira::ui_profile::getVisualValue(QStringLiteral("browser/hiddenFrequentSites")).toStringList();
  return profile->hiddenFrequentSites(dalinira::engine::engineKey(dalinira::engine::EngineBackend::selectedEngineType()));
}
}  // namespace

namespace {
// A compact Appearance card: the preview (a tab's shape or a small window),
// then the title and its badge, centered; the description is the card's
// tooltip. The hidden radio button keeps the group's choice; the card itself
// is clicked, or chosen with Space/Enter.
ClickableFrame *previewCard(QWidget *parent, QWidget *preview, const QString &title, const QString &badge,
                            const QString &description, QRadioButton *radio, bool selected) {
  auto *card = new ClickableFrame(parent);
  card->setObjectName(QStringLiteral("settings-preview-card"));
  card->setProperty("selected", selected);
  card->setCursor(Qt::PointingHandCursor);
  card->setFocusPolicy(Qt::StrongFocus);
  card->setToolTip(description);
  card->setAccessibleName(title);
  card->setAccessibleDescription(description);
  card->setMinimumWidth(150);
  auto *layout = new QVBoxLayout(card);
  layout->setContentsMargins(8, 12, 8, 10);
  layout->setSpacing(7);
  preview->setParent(card);
  layout->addWidget(preview, 0, Qt::AlignHCenter);
  auto *titleLabel = new QLabel(title, card);
  titleLabel->setObjectName(QStringLiteral("settings-preview-title"));
  titleLabel->setAlignment(Qt::AlignCenter);
  titleLabel->setWordWrap(true);
  layout->addWidget(titleLabel);
  if (!badge.isEmpty()) {
    auto *badgeLabel = new QLabel(badge, card);
    badgeLabel->setObjectName(QStringLiteral("settings-mode-badge"));
    layout->addWidget(badgeLabel, 0, Qt::AlignHCenter);
  }
  layout->addStretch(1);
  radio->setParent(card);
  radio->setChecked(selected);
  radio->setAccessibleName(title);
  radio->setAccessibleDescription(description);
  radio->hide();
  card->clicked = [radio] { radio->click(); };
  return card;
}

void applySettingsAppearance(QWidget *page) {
  if (!page) return;
  const bool isLight = dalinira::layout::applicationUsesLightTheme();
  const auto theme = dalinira::theme::resolveActiveTheme(isLight);
  QString style = settingsStyleSheet();
  // The application's theme: the page's own palette is pinned by its style sheet.
  if (isLight) {
    style += QStringLiteral(R"CSS(
      #settings-page, #settings-section, QScrollArea, QScrollArea > QWidget > QWidget { background:#f7f9fc; color:#202b37; }
      #settings-header, #settings-sidebar { background:#ffffff; border-color:#d8e0e9; color:#465769; }
      #settings-title, #settings-heading, #settings-row-title, #settings-mode-title, #settings-subpage-title, #settings-subpage-heading, #settings-subpage-label, #settings-subpage-group-title, #settings-subpage-device-label, #settings-site-origin, #settings-section-subheading { color:#17212b; }
      #settings-heading p, #settings-row-description, #settings-value, #settings-mode-desc, #settings-card-title, #settings-subpage-intro, #settings-subpage-note, #settings-site-empty, #settings-section-caption { color:#526274; }
      #settings-site-row { border-bottom-color:#e1e6ec; }
      #settings-site-row:hover { background:#edf2f7; }
      #settings-subpage-back-btn:hover { background:#e3eaf2; border-color:#c7d1dc; }
      #settings-card, #settings-mode-card { background:#ffffff; border-color:#d6dee8; }
      #settings-row:hover, #settings-mode-card:hover, #settings-sidebar::item:hover { background:#edf2f7; color:#17212b; }
      #settings-page QComboBox QAbstractItemView { background:#ffffff; color:#17212b; border-color:#d0d9e3; }
      #settings-page QComboBox QAbstractItemView::item:hover { background:#edf2f7; color:#17212b; }
      #settings-more-btn:hover, #settings-chevron-btn:hover { background:#e3eaf2; color:#17212b; }
      #settings-default-browser-banner { background:#f4f7fb; border-color:#d4dde7; }
      #settings-default-browser-badge { background:#e6f6ec; color:#156f37; border-color:#a3d9b6; }
      #settings-protection-hero { background:#ffffff; border-color:#d6dee8; }
      #settings-protection-title { color:#17212b; }
      #settings-protection-status-active { color:#157347; }
      #settings-protection-status-paused { color:#b45309; }
      #settings-protection-counter-number { color:#111b26; }
      #settings-protection-counter-label { color:#263445; }
      #settings-protection-counter-note { color:#5a6b7d; }
      #settings-protection-summary { color:#526274; }
      #settings-protection-badge-active { background:#e6f6ec; color:#156f37; border-color:#a3d9b6; }
      #settings-protection-badge-paused { background:#fef3c7; color:#92400e; border-color:#f59e0b; }
      #settings-protection-pill { background:#eaf0f6; color:#243343; border-color:#c7d1dc; }
      #settings-warning-banner { background:#fff7ed; border-color:#fdba74; color:#9a3412; }
      #settings-primary-pill-btn:disabled { background:#dce4ed; color:#7a8b9c; border-color:#c6d2de; }
      #settings-pill-btn { background:#eef3f8; color:#1e2d3b; border-color:#c2ceda; }
      #settings-pill-btn:hover { background:#e2eaf3; border-color:#9db0c4; }
      #settings-inline-error { color:#b42318; }
      #settings-inline-ok { color:#1a7f37; }
      #settings-home-card-header, #settings-home-toggle-label { color:#17212b; }
      #settings-home-field-label { color:#344658; }
      #settings-preview-card { background:#ffffff; border-color:#d6dee8; }
      #settings-preview-card:hover { background:#edf2f7; }
      #settings-preview-title { color:#17212b; }
      #settings-theme-switch { background:#eef2f7; border-color:#c7d1dc; }
      #settings-theme-switch QToolButton { color:#243343; }
      #settings-theme-switch QToolButton:hover { background:#e1e8f0; }
      #settings-search, #settings-page QLineEdit, #settings-page QComboBox { background:#f4f7fa; color:#17212b; border-color:#c7d1dc; }
      #settings-search:focus, #settings-page QLineEdit:focus, #settings-page QComboBox:focus { background:#ffffff; }
      #settings-page QPushButton { background:#e8eef5; color:#243343; border-color:#c2ceda; }
      #settings-page QPushButton:hover { background:#dce6f0; border-color:#9eafc0; }
      #settings-page QListWidget#settings-data-list, #settings-page QListWidget#settings-allowlist-list { background:#ffffff; color:#17212b; border-color:#d0d9e3; }
      #settings-page QListWidget#settings-data-list::item:hover, #settings-page QListWidget#settings-allowlist-list::item:hover { background:#edf2f7; }
      #settings-row-separator { color:#e1e6ec; background:#e1e6ec; }
      #settings-shortcuts-intro { color:#647588; }
      #settings-shortcuts-status { color:#1a7f37; }
      #settings-shortcut-group { color:#17212b; }
      #settings-shortcut-divider { background:rgba(0,0,0,0.10); }
      #settings-shortcut-label { color:rgba(23,33,43,0.75); }
      #settings-shortcut-message { color:#647588; }
      #settings-shortcut-message[error="true"] { color:#b42318; }
      #settings-page QPushButton#settings-shortcut-edit { background:transparent; color:#17212b; border-color:rgba(0,0,0,0.16); }
      #settings-page QPushButton#settings-shortcut-edit:hover { background:rgba(0,0,0,0.03); border-color:rgba(0,0,0,0.30); }
      #settings-page QPushButton#settings-shortcut-edit[unset="true"] { color:rgba(23,33,43,0.35); }
      #settings-page QPushButton#settings-shortcut-edit[flash="valid"] { border-color:#1a7f37; }
      #settings-page QPushButton#settings-shortcut-edit[flash="invalid"] { border-color:#b42318; }
      #settings-page QPushButton#settings-shortcut-reset { background:transparent; border-color:transparent; }
      #settings-page QPushButton#settings-shortcut-reset:hover { background:rgba(0,0,0,0.06); }
    )CSS");
  }
  const QString accentHex = theme.accent.name(QColor::HexRgb);
  const QString accentFgHex = theme.accentFg.name(QColor::HexRgb);
  const QString accentHoverHex = theme.accentHover.name(QColor::HexRgb);
  const QString accentFocusHex = theme.accentFocus.name(QColor::HexRgb);
  const QString softBgHex = theme.accentSoftBg.name(QColor::HexRgb);
  const QString softBorderHex = theme.accentSoftBorder.name(QColor::HexRgb);
  const QString softTextHex = theme.accentSoftText.name(QColor::HexRgb);
  const QString capturingBg = QStringLiteral("rgba(%1,%2,%3,%4)")
                                  .arg(theme.accent.red())
                                  .arg(theme.accent.green())
                                  .arg(theme.accent.blue())
                                  .arg(isLight ? QStringLiteral("0.10") : QStringLiteral("0.16"));
  // Unified active theme accent tokens for all Settings categories & controls.
  // Semantic error/warning/success styles above remain untouched.
  style += QStringLiteral(R"CSS(
    #settings-search { selection-background-color:%1; selection-color:%2; }
    #settings-search:focus, #settings-page QLineEdit:focus, #settings-page QComboBox:focus { border-color:%4; }
    #settings-page QPushButton:focus, #settings-pill-btn:focus, #settings-page QPushButton#settings-shortcut-edit:focus, #settings-page QPushButton#settings-shortcut-reset:focus { border-color:%4; }
    #settings-sidebar::item:selected { background:%5; color:%7; border:1px solid %1; font-weight:600; }
    #settings-sidebar::item:focus { border:1px solid %4; }
    #settings-page QComboBox QAbstractItemView::item:selected { background:%5; color:%7; font-weight:550; }
    #settings-page QListWidget#settings-data-list::item:selected, #settings-page QListWidget#settings-allowlist-list::item:selected { background:%5; color:%7; }
    #settings-page QSlider::sub-page:horizontal { background:%1; border-radius:2px; }
    #settings-page QSlider::handle:horizontal { border-color:%1; }
    #settings-mode-card[selected="true"], #settings-preview-card[selected="true"] { background:%5; border:2px solid %1; }
    #settings-preview-card:focus { border-color:%4; }
    #settings-mode-badge { background:%5; color:%7; border-color:%6; }
    #settings-protection-icon-wrap { background:%5; border:1px solid %6; }
    #settings-theme-switch QToolButton:checked { background:%1; color:%2; }
    #settings-primary-pill-btn { background:%1; color:%2; border-color:%3; }
    #settings-primary-pill-btn:hover { background:%3; border-color:%4; }
    #settings-cookies-notice { background:%5; border:1px solid %6; }
    #settings-cookies-notice-label { color:%7; }
    #settings-page QPushButton#settings-shortcut-edit[customized="true"] { color:%7; }
    #settings-page QPushButton#settings-shortcut-edit[capturing="true"] { background:%8; color:%7; border-color:%1; }
  )CSS")
               .arg(accentHex, accentFgHex, accentHoverHex, accentFocusHex,
                    softBgHex, softBorderHex, softTextHex, capturingBg);
  page->setStyleSheet(style);
}
}  // namespace


SettingsPage::SettingsPage(BrowserProfileService *profileService, Hooks hooks, QWidget *parent)
    : QWidget(parent), profileService_(profileService), hooks_(std::move(hooks)) {
  setObjectName(QStringLiteral("settings-page"));
  auto *root = new QVBoxLayout(this);
  root->setContentsMargins(0, 0, 0, 0);
  root->setSpacing(0);

  auto *header = new QWidget(this);
  header->setObjectName(QStringLiteral("settings-header"));
  auto *headerLayout = new QHBoxLayout(header);
  headerLayout->setContentsMargins(24, 14, 28, 14);
  headerLayout->setSpacing(20);

  title_ = new QLabel(I18n::text(QStringLiteral("menu.settings")), header);
  title_->setObjectName(QStringLiteral("settings-title"));
  headerLayout->addWidget(title_);
  headerLayout->addStretch(1);

  search_ = new QLineEdit(header);
  search_->setObjectName(QStringLiteral("settings-search"));
  search_->setPlaceholderText(I18n::text(QStringLiteral("settings.search_placeholder")));
  search_->setAccessibleName(I18n::text(QStringLiteral("settings.search_placeholder")));
  search_->setClearButtonEnabled(true);
  search_->setMaximumWidth(460);
  search_->addAction(BrowserIcons::icon(BrowserIcon::Search), QLineEdit::LeadingPosition);
  headerLayout->addWidget(search_, 1);
  root->addWidget(header);

  auto *body = new QWidget(this);
  auto *bodyLayout = new QHBoxLayout(body);
  bodyLayout->setContentsMargins(0, 0, 0, 0);
  bodyLayout->setSpacing(0);

  sidebar_ = new QListWidget(body);
  sidebar_->setObjectName(QStringLiteral("settings-sidebar"));
  sidebar_->setAccessibleName(I18n::text(QStringLiteral("settings.categories_accessible")));
  sidebar_->setIconSize(QSize(18, 18));
  sidebar_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  sidebar_->setTextElideMode(Qt::ElideRight);
  sidebar_->setMinimumWidth(212);
  sidebar_->setMaximumWidth(244);
  sidebar_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);

  content_ = new QStackedWidget(body);
  content_->setObjectName(QStringLiteral("settings-content"));
  bodyLayout->addWidget(sidebar_);
  bodyLayout->addWidget(content_, 1);
  root->addWidget(body, 1);

  addCategory(Category::Startup, BrowserIcon::Home, I18n::text(QStringLiteral("settings.category.startup")), I18n::text(QStringLiteral("settings.keywords.startup")), [this] { return createStartupSection(); });
  addCategory(Category::Appearance, BrowserIcon::Appearance, I18n::text(QStringLiteral("settings.category.appearance")), I18n::text(QStringLiteral("settings.keywords.appearance")), [this] { return createAppearanceSection(); });
  addCategory(Category::Performance, BrowserIcon::Performance, I18n::text(QStringLiteral("settings.category.performance")), I18n::text(QStringLiteral("settings.keywords.performance")), [this] { return createPerformanceSection(); });
  addCategory(Category::Content, BrowserIcon::Content, I18n::text(QStringLiteral("settings.content.title")), I18n::text(QStringLiteral("settings.keywords.content")), [this] { return createContentSection(); });
  addCategory(Category::Privacy, BrowserIcon::Privacy, I18n::text(QStringLiteral("settings.category.privacy")), I18n::text(QStringLiteral("settings.keywords.privacy")), [this] { return createPrivacySection(); });
  addCategory(Category::Search, BrowserIcon::Search, I18n::text(QStringLiteral("settings.category.search")), I18n::text(QStringLiteral("settings.keywords.search")), [this] { return createSearchSection(); });
  addSidebarSeparator();
  addCategory(Category::Passwords, BrowserIcon::LangPassword, I18n::text(QStringLiteral("settings.category.passwords")), I18n::text(QStringLiteral("settings.keywords.passwords")), [this] { return createPasswordsSection(); });
  addCategory(Category::Extensions, BrowserIcon::Tools, I18n::text(QStringLiteral("settings.category.extensions")), I18n::text(QStringLiteral("settings.keywords.extensions")), [this] { return createExtensionsSection(); });
  if (profileService_ && !profileService_->isPrivate()) {
    addCategory(Category::WebApps, BrowserIcon::Grid, I18n::text(QStringLiteral("webapp.manage.title")),
                I18n::text(QStringLiteral("webapp.manage.keywords")), [this] { return createWebAppsSection(); });
  }
  addCategory(Category::Languages, BrowserIcon::Language, I18n::text(QStringLiteral("settings.category.languages")), I18n::text(QStringLiteral("settings.keywords.languages")), [this] { return createLanguagesSection(); });
  addCategory(Category::Downloads, BrowserIcon::Download, I18n::text(QStringLiteral("menu.downloads")), I18n::text(QStringLiteral("settings.keywords.downloads")), [this] { return createDownloadsSection(); });
  addCategory(Category::History, BrowserIcon::History, I18n::text(QStringLiteral("menu.history")), I18n::text(QStringLiteral("settings.keywords.history")), [this] { return createHistorySection(); });
  addCategory(Category::Accessibility, BrowserIcon::Accessibility, I18n::text(QStringLiteral("settings.category.accessibility")), I18n::text(QStringLiteral("settings.keywords.accessibility")), [this] { return createAccessibilitySection(); });
  addCategory(Category::Shortcuts, BrowserIcon::Keyboard, I18n::text(QStringLiteral("settings.category.shortcuts")), I18n::text(QStringLiteral("settings.keywords.shortcuts")), [this] { return createShortcutsSection(); });
  addSidebarSeparator();
  addCategory(Category::System, BrowserIcon::Settings, I18n::text(QStringLiteral("settings.category.system")), I18n::text(QStringLiteral("settings.keywords.system")), [this] { return createSystemSection(); });
  addCategory(Category::Listening, BrowserIcon::Pulse, QStringLiteral("Pulse"), I18n::text(QStringLiteral("settings.keywords.listening")), [this] { return createListeningSection(); });
  addCategory(Category::Reset, BrowserIcon::Reset, I18n::text(QStringLiteral("settings.category.reset")), I18n::text(QStringLiteral("settings.keywords.reset")), [this] { return createResetSection(); });
  addSidebarSeparator();
  addCategory(Category::About, BrowserIcon::Info, I18n::text(QStringLiteral("settings.about.title")), I18n::text(QStringLiteral("settings.keywords.about")), [this] { return createAboutSection(); });

  applySettingsAppearance(this);
  connect(sidebar_, &QListWidget::currentRowChanged, this, &SettingsPage::selectCategory);
  connect(sidebar_, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
    if (item) selectCategory(sidebar_->row(item));
  });
  connect(search_, &QLineEdit::textChanged, this, &SettingsPage::applyFilter);
  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged,
          this, [this] { retranslateUi(); });
  if (profileService_) {
    connect(profileService_, &BrowserProfileService::historyChanged, this, [this] {
      if (sidebar_->currentRow() == categoryIndexes_.value(Category::History, -1) && refreshHistory_) refreshHistory_();
    });
    connect(profileService_, &BrowserProfileService::bookmarksChanged, this, [this] {
      if (sidebar_->currentRow() == categoryIndexes_.value(Category::Bookmarks, -1) && refreshBookmarks_) refreshBookmarks_();
    });
  }
  setTabOrder(search_, sidebar_);
  setCategory(Category::Startup);
  retranslateUi();
}

// The page and every section already built (each was styled for the theme
// it was created in).
void SettingsPage::refreshAppearance() {
  applySettingsAppearance(this);
  for (auto *scroll : findChildren<QScrollArea *>(QStringLiteral("settings-scroll")))
    if (!scroll->styleSheet().isEmpty()) applySettingsAppearance(scroll);
  const bool isLight = dalinira::layout::applicationUsesLightTheme();
  const auto theme = dalinira::theme::resolveActiveTheme(isLight);
  const QColor inactiveIcon = isLight ? QColor(QStringLiteral("#526274")) : QColor(QStringLiteral("#7f93a8"));
  const std::array<QPair<QString, QString>, 3> themeBtns{{
      {QStringLiteral("settings-theme-light"), QStringLiteral(":/browser-icons/sun.svg")},
      {QStringLiteral("settings-theme-dark"), QStringLiteral(":/browser-icons/moon.svg")},
      {QStringLiteral("settings-theme-system"), QStringLiteral(":/browser-icons/laptop.svg")}}};
  for (const auto &[objName, iconPath] : themeBtns) {
    if (auto *btn = findChild<QToolButton *>(objName)) {
      btn->setIcon(dalinira::settings::twoToneIcon(iconPath, inactiveIcon, theme.accentFg));
    }
  }
  for (auto *toggle : findChildren<QCheckBox *>()) toggle->update();
  if (sidebar_ && sidebar_->viewport()) sidebar_->viewport()->update();
}

QString SettingsPage::selectedLayoutId() const {
  return hooks_.layoutMode ? hooks_.layoutMode()
                          : dalinira::layout::layoutModeToString(dalinira::layout::currentLayoutMode());
}

void SettingsPage::syncLayoutSelection() {
  const auto mode = dalinira::layout::layoutModeFromString(selectedLayoutId());
  const QString selected = dalinira::layout::layoutModeToString(mode);
  for (const QString &id : {QStringLiteral("classic"), QStringLiteral("left_panel"), QStringLiteral("right_panel"), QStringLiteral("floating_panel")}) {
    auto *radio = findChild<QRadioButton *>(QStringLiteral("settings-layout-%1").arg(id));
    if (!radio) continue;
    const QSignalBlocker blocker(radio);
    radio->setChecked(id == selected);
    if (QWidget *card = radio->parentWidget()) {
      card->setProperty("selected", id == selected);
      card->style()->unpolish(card);
      card->style()->polish(card);
    }
  }
  if (auto *checkbox = findChild<QCheckBox *>(QStringLiteral("settings-side-panel-auto-hide"))) {
    const QSignalBlocker blocker(checkbox);
    checkbox->setChecked(dalinira::layout::sidePanelAutoHideEnabled(mode));
    checkbox->setEnabled(mode != dalinira::layout::BrowserLayoutMode::Classic);
  }
}

void SettingsPage::syncBookmarkBarControls() {
  for (const auto &sync : bookmarkBarSyncers_) sync();
}

void SettingsPage::addCategory(Category category, BrowserIcon icon, const QString &name,
                               const QString &keywords, std::function<QWidget *()> factory) {
  auto *scroll = new QScrollArea(content_);
  scroll->setObjectName(QStringLiteral("settings-scroll"));
  scroll->setAccessibleName(name);
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  const int contentIndex = content_->addWidget(scroll);
  sectionFactories_.insert(contentIndex, std::move(factory));
  auto *item = new QListWidgetItem(BrowserIcons::icon(icon), name, sidebar_);
  item->setData(Qt::UserRole, contentIndex);
  item->setToolTip(name);
  const int sidebarRow = sidebar_->row(item);
  categoryIndexes_.insert(category, sidebarRow);
  contentSidebarRows_.insert(contentIndex, sidebarRow);
  searchKeywords_.insert(contentIndex, keywords);
}

void SettingsPage::retranslateUi() {
  dalinira::i18n::retranslateWidgetTree(this);
  const auto updateItem = [this](Category cat, const QString &textKey) {
    const int row = categoryIndexes_.value(cat, -1);
    if (row >= 0 && row < sidebar_->count()) {
      auto *item = sidebar_->item(row);
      if (item) {
        const QString txt = I18n::text(textKey);
        item->setText(txt);
        item->setToolTip(txt);
      }
    }
  };

  updateItem(Category::Startup, QStringLiteral("settings.category.startup"));
  updateItem(Category::Appearance, QStringLiteral("settings.category.appearance"));
  updateItem(Category::Performance, QStringLiteral("settings.category.performance"));
  updateItem(Category::Content, QStringLiteral("settings.category.content"));
  updateItem(Category::Privacy, QStringLiteral("settings.category.privacy"));
  updateItem(Category::Search, QStringLiteral("settings.category.search"));
  updateItem(Category::Passwords, QStringLiteral("settings.category.passwords"));
  updateItem(Category::Extensions, QStringLiteral("settings.category.extensions"));
  updateItem(Category::WebApps, QStringLiteral("webapp.manage.title"));
  if (const int row = categoryIndexes_.value(Category::WebApps, -1); row >= 0)
    searchKeywords_[sidebar_->item(row)->data(Qt::UserRole).toInt()] = I18n::text(QStringLiteral("webapp.manage.keywords"));
  updateItem(Category::Bookmarks, QStringLiteral("settings.category.bookmarks"));
  updateItem(Category::History, QStringLiteral("settings.category.history"));
  updateItem(Category::Downloads, QStringLiteral("settings.category.downloads"));
  updateItem(Category::Languages, QStringLiteral("settings.category.languages"));
  updateItem(Category::Accessibility, QStringLiteral("settings.category.accessibility"));
  updateItem(Category::Shortcuts, QStringLiteral("settings.category.shortcuts"));
  updateItem(Category::System, QStringLiteral("settings.category.system"));
  updateItem(Category::Listening, QStringLiteral("settings.category.listening"));
  updateItem(Category::Reset, QStringLiteral("settings.category.reset"));
  updateItem(Category::About, QStringLiteral("settings.category.about"));

  if (title_) title_->setText(I18n::text(QStringLiteral("settings.title")));
  if (sidebar_) sidebar_->setAccessibleName(I18n::text(QStringLiteral("settings.categories_accessible")));

  const auto updateHeading = [this](Category category, const QString &titleKey,
                                    const QString &descriptionKey) {
    const int row = categoryIndexes_.value(category, -1);
    if (row < 0 || row >= sidebar_->count()) return;
    const int contentIndex = sidebar_->item(row)->data(Qt::UserRole).toInt();
    auto *page = content_->widget(contentIndex);
    auto *heading = page ? page->findChild<QLabel *>(QStringLiteral("settings-heading")) : nullptr;
    if (!heading) return;
    const QString title = I18n::text(titleKey);
    const QString description = I18n::text(descriptionKey);
    heading->setText(QStringLiteral("<h2>%1</h2><p>%2</p>").arg(title.toHtmlEscaped(), description.toHtmlEscaped()));
  };
  updateHeading(Category::Startup, QStringLiteral("settings.category.startup"), QStringLiteral("settings.description.startup"));
  updateHeading(Category::Appearance, QStringLiteral("settings.category.appearance"), QStringLiteral("settings.description.appearance"));
  updateHeading(Category::Performance, QStringLiteral("settings.category.performance"), QStringLiteral("settings.description.performance"));
  updateHeading(Category::Content, QStringLiteral("settings.category.content"), QStringLiteral("settings.description.content"));
  updateHeading(Category::Privacy, QStringLiteral("settings.category.privacy"), QStringLiteral("settings.description.privacy"));
  updateHeading(Category::Search, QStringLiteral("settings.category.search"), QStringLiteral("settings.description.search"));
  updateHeading(Category::Passwords, QStringLiteral("settings.category.passwords"), QStringLiteral("settings.description.passwords"));
  updateHeading(Category::Extensions, QStringLiteral("settings.category.extensions"), QStringLiteral("settings.extensions.description"));
  updateHeading(Category::WebApps, QStringLiteral("webapp.manage.title"), QStringLiteral("webapp.manage.description"));
  updateHeading(Category::Languages, QStringLiteral("settings.category.languages"), QStringLiteral("settings.language.subtitle"));
  updateHeading(Category::Downloads, QStringLiteral("settings.category.downloads"), QStringLiteral("settings.description.downloads"));
  updateHeading(Category::Bookmarks, QStringLiteral("settings.category.bookmarks"), QStringLiteral("settings.description.bookmarks"));
  updateHeading(Category::History, QStringLiteral("settings.category.history"), QStringLiteral("settings.description.history"));
  updateHeading(Category::Accessibility, QStringLiteral("settings.category.accessibility"), QStringLiteral("settings.description.accessibility"));
  updateHeading(Category::Shortcuts, QStringLiteral("settings.category.shortcuts"), QStringLiteral("settings.description.shortcuts"));
  updateHeading(Category::System, QStringLiteral("settings.category.system"), QStringLiteral("settings.description.system"));
  updateHeading(Category::Listening, QStringLiteral("settings.category.listening"), QStringLiteral("settings.description.listening"));
  updateHeading(Category::Reset, QStringLiteral("settings.category.reset"), QStringLiteral("settings.description.reset"));
  updateHeading(Category::About, QStringLiteral("settings.category.about"), QStringLiteral("settings.description.about"));

  if (search_) {
    search_->setPlaceholderText(I18n::text(QStringLiteral("settings.search_placeholder")));
  }

  if (uiLangCombo_) {
    uiLangCombo_->setItemText(0, dalinira::i18n::LanguageManager::instance().formatSystemLanguageLabel());
  }

  if (refreshHistory_) refreshHistory_();
  if (refreshBookmarks_) refreshBookmarks_();
  if (refreshExtensions_) refreshExtensions_();
  if (refreshWebApps_) refreshWebApps_();
  if (updateContentSubtitles_) updateContentSubtitles_();
  if (updatePrivacySubtitles_) updatePrivacySubtitles_();
  if (refreshPrivacy_) refreshPrivacy_();
  if (refreshPasswords_) refreshPasswords_();
  for (const auto &refresh : languageRefreshers_) refresh();
  if (search_ && !search_->text().isEmpty()) applyFilter(search_->text());
}

void SettingsPage::addSidebarSeparator() {
  auto *item = new QListWidgetItem(sidebar_);
  item->setFlags(Qt::NoItemFlags);
  item->setSizeHint(QSize(0, 8));
}

void SettingsPage::setCategory(Category category) {
  const int row = categoryIndexes_.value(category, -1);
  if (row >= 0) {
    if (!search_->text().isEmpty()) search_->clear();
    const bool alreadySelected = sidebar_->currentRow() == row;
    sidebar_->setCurrentRow(row);
    if (category == Category::Content && contentStack_) {
      contentStack_->setCurrentIndex(0);
      if (updateContentSubtitles_) updateContentSubtitles_();
    } else if (category == Category::Privacy && privacyStack_) {
      privacyStack_->setCurrentIndex(0);
      if (updatePrivacySubtitles_) updatePrivacySubtitles_();
      if (refreshPrivacy_) refreshPrivacy_();
    } else if (category == Category::Passwords && refreshPasswords_) {
      refreshPasswords_();
    } else if (category == Category::Extensions && refreshExtensions_) {
      refreshExtensions_();
    } else if (category == Category::WebApps && alreadySelected && refreshWebApps_) {
      refreshWebApps_();
    }
  }
}

void SettingsPage::showEvent(QShowEvent *event) {
  QWidget::showEvent(event);
  if (refreshWebApps_ && sidebar_->currentRow() == categoryIndexes_.value(Category::WebApps, -1))
    refreshWebApps_();
}

void SettingsPage::refreshPreferences() {
  QSettings settings;
  if (auto *frequent = findChild<QCheckBox *>(QStringLiteral("settings-frequent-sites"))) {
    const QSignalBlocker blocker(frequent);
    frequent->setChecked(dalinira::ui_profile::getVisualValue(QStringLiteral("browser/showFrequentSites"), true).toBool());
  }
  if (auto *source = findChild<QComboBox *>(QStringLiteral("settings-top-sites-source"))) {
    const QSignalBlocker blocker(source);
    source->setCurrentIndex(source->findData(dalinira::newtab::shortcuts::source()));
  }
  if (auto *panel = findChild<QSlider *>(QStringLiteral("settings-frequent-panel-opacity"))) {
    const QSignalBlocker blocker(panel);
    panel->setValue(std::clamp(dalinira::ui_profile::getVisualValue(QStringLiteral("browser/frequentSitesPanelOpacity"), 72).toInt(), 0, 100));
  }
  if (auto *icons = findChild<QSlider *>(QStringLiteral("settings-frequent-icon-opacity"))) {
    const QSignalBlocker blocker(icons);
    icons->setValue(std::clamp(dalinira::ui_profile::getVisualValue(QStringLiteral("browser/frequentSitesIconOpacity"), 82).toInt(), 0, 100));
  }
  if (auto *restore = findChild<QPushButton *>(QStringLiteral("settings-restore-frequent-sites")))
    restore->setEnabled(!hiddenFrequentSitesOfEngine(profileService_).isEmpty());
  if (auto *autoHide = findChild<QCheckBox *>(QStringLiteral("settings-side-panel-auto-hide"))) {
    const QSignalBlocker blocker(autoHide);
    autoHide->setChecked(dalinira::layout::sidePanelAutoHideEnabled(dalinira::layout::layoutModeFromString(selectedLayoutId())));
  }
  if (auto *engine = findChild<QComboBox *>(QStringLiteral("settings-search-engine"))) {
    const QSignalBlocker blocker(engine);
    engine->setCurrentText(settings.value(QStringLiteral("browser/searchEngine"), QStringLiteral("DuckDuckGo")).toString());
  }
  if (auto *suggestions = findChild<QCheckBox *>(QStringLiteral("settings-search-suggestions"))) {
    const QSignalBlocker blocker(suggestions);
    suggestions->setChecked(profileService_ ? profileService_->searchSuggestions()->isEnabled() : settings.value(QStringLiteral("browser/searchSuggestionsEnabled"), false).toBool());
  }
  if (auto *discardToggle = findChild<QCheckBox *>(QStringLiteral("settings-discard-toggle"))) {
    const QSignalBlocker blocker(discardToggle);
    auto *pm = hooks_.performanceManager ? hooks_.performanceManager() : nullptr;
    discardToggle->setChecked(pm ? pm->isDiscardEnabled() : settings.value(QStringLiteral("performance/discardEnabled"), true).toBool());
  }
  if (refreshExtensions_) refreshExtensions_();
  if (refreshStartup_) refreshStartup_();
  const QString activeTheme = dalinira::layout::appearanceThemeToString(
      dalinira::layout::currentAppearanceTheme());
  for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"), QStringLiteral("system")}) {
    if (auto *btn = findChild<QToolButton *>(QStringLiteral("settings-theme-%1").arg(themeId))) {
      const QSignalBlocker blocker(btn);
      btn->setChecked(themeId == activeTheme);
    }
  }
  syncLayoutSelection();
  syncBookmarkBarControls();
}

void SettingsPage::ensureSection(int index) {
  auto it = sectionFactories_.find(index);
  if (it == sectionFactories_.end()) return;
  auto factory = std::move(it.value());
  sectionFactories_.erase(it);  // section callbacks may re-enter category selection
  auto *scroll = qobject_cast<QScrollArea *>(content_->widget(index));
  if (!scroll) return;
  scroll->setWidget(factory());
  applySettingsAppearance(scroll);
  dalinira::i18n::retranslateWidgetTree(scroll);
}

void SettingsPage::selectCategory(int row) {
  if (row < 0 || row >= sidebar_->count()) return;
  const QVariant contentIndex = sidebar_->item(row)->data(Qt::UserRole);
  if (contentIndex.isValid()) {
    ensureSection(contentIndex.toInt());
    content_->setCurrentIndex(contentIndex.toInt());
    if (contentStack_ && row == categoryIndexes_.value(Category::Content, -1)) {
      contentStack_->setCurrentIndex(0);
      if (updateContentSubtitles_) updateContentSubtitles_();
    }
    if (privacyStack_ && row == categoryIndexes_.value(Category::Privacy, -1)) {
      privacyStack_->setCurrentIndex(0);
      if (updatePrivacySubtitles_) updatePrivacySubtitles_();
      if (refreshPrivacy_) refreshPrivacy_();
    }
    if (row == categoryIndexes_.value(Category::Passwords, -1)) {
      if (refreshPasswords_) refreshPasswords_();
    }
    if (row == categoryIndexes_.value(Category::History, -1)) {
      if (refreshHistory_) refreshHistory_();
    }
    if (row == categoryIndexes_.value(Category::Bookmarks, -1)) {
      if (refreshBookmarks_) refreshBookmarks_();
    }
    if (row == categoryIndexes_.value(Category::WebApps, -1) && refreshWebApps_)
      refreshWebApps_();
    if (row == categoryIndexes_.value(Category::Startup, -1)) {
      if (refreshStartup_) refreshStartup_();
      if (refreshDefaultBrowser_) refreshDefaultBrowser_();
    }
  }
}

QWidget *SettingsPage::createStartupSection() {
  using namespace dalinira::startup;
  const QString geckoNewTabPrefix = QStringLiteral("ui_gecko/browser/geckoNewTab/");

  auto makeThemedIconBadge = [](QWidget *parent, BrowserIcon icon, int size = 18) {
    auto *btn = new QToolButton(parent);
    btn->setIcon(BrowserIcons::icon(icon));
    btn->setIconSize(QSize(size, size));
    btn->setFixedSize(size + 4, size + 4);
    btn->setFocusPolicy(Qt::NoFocus);
    btn->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    btn->setStyleSheet(QStringLiteral("QToolButton { border: none; background: transparent; padding: 0; }"));
    return btn;
  };

  auto *page = new QWidget;
  page->setObjectName(QStringLiteral("settings-section"));
  auto *outer = new QHBoxLayout(page);
  outer->setContentsMargins(22, 20, 22, 32);
  outer->addStretch(1);
  auto *column = new QWidget(page);
  column->setMaximumWidth(kContentMaxWidth);
  column->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  auto *layout = new QVBoxLayout(column);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(16);

  // Page Heading with Home icon (Firefox Nightly "Home and startup" layout)
  auto *headingRow = new QWidget(column);
  auto *headingLayout = new QHBoxLayout(headingRow);
  headingLayout->setContentsMargins(0, 0, 0, 2);
  headingLayout->setSpacing(10);
  auto *headingIcon = makeThemedIconBadge(headingRow, BrowserIcon::Home, 22);
  auto *heading = new QLabel(
      QStringLiteral("<h2>%1</h2><p>%2</p>")
          .arg(I18n::text(QStringLiteral("settings.category.startup")).toHtmlEscaped(),
               I18n::text(QStringLiteral("settings.description.startup")).toHtmlEscaped()),
      headingRow);
  heading->setWordWrap(true);
  heading->setObjectName(QStringLiteral("settings-heading"));
  headingLayout->addWidget(headingIcon, 0, Qt::AlignTop);
  headingLayout->addWidget(heading, 1);
  layout->addWidget(headingRow);

  // =========================================================================
  // Card A: Varsayılan tarayıcı (Default browser)
  // =========================================================================
  auto *defaultCard = makeCard(page);
  defaultCard->setObjectName(QStringLiteral("settings-card"));
  auto *defaultBody = new QWidget(defaultCard);
  auto *defaultLayout = new QVBoxLayout(defaultBody);
  defaultLayout->setContentsMargins(20, 18, 20, 18);
  defaultLayout->setSpacing(12);

  auto *defaultTitle = new QLabel(I18n::text(QStringLiteral("settings.home.default_browser_card")), defaultBody);
  defaultTitle->setObjectName(QStringLiteral("settings-home-card-header"));
  defaultLayout->addWidget(defaultTitle);

  auto *banner = new QFrame(defaultBody);
  banner->setObjectName(QStringLiteral("settings-default-browser-banner"));
  auto *bannerLayout = new QHBoxLayout(banner);
  bannerLayout->setContentsMargins(16, 14, 16, 14);
  bannerLayout->setSpacing(14);

  auto *appLogo = new QLabel(banner);
  appLogo->setPixmap(BrowserIcons::appIcon().pixmap(40, 40));
  appLogo->setFixedSize(44, 44);
  appLogo->setAlignment(Qt::AlignCenter);
  bannerLayout->addWidget(appLogo, 0, Qt::AlignVCenter);

  auto *defaultStatusLabel = new QLabel(I18n::text(QStringLiteral("settings.home.default_checking")), banner);
  defaultStatusLabel->setObjectName(QStringLiteral("settings-default-browser-status"));
  defaultStatusLabel->setWordWrap(true);
  bannerLayout->addWidget(defaultStatusLabel, 1, Qt::AlignVCenter);

  auto *defaultBadge = new QLabel(I18n::text(QStringLiteral("settings.home.default_badge")), banner);
  defaultBadge->setObjectName(QStringLiteral("settings-default-browser-badge"));
  defaultBadge->hide();
  bannerLayout->addWidget(defaultBadge, 0, Qt::AlignVCenter);

  auto *makeDefaultBtn = new QPushButton(I18n::text(QStringLiteral("app.make_default")), banner);
  makeDefaultBtn->setObjectName(QStringLiteral("settings-primary-pill-btn"));
  makeDefaultBtn->setProperty("daliniraHomeMakeDefault", true);
  makeDefaultBtn->setCursor(Qt::PointingHandCursor);
  makeDefaultBtn->setAccessibleName(I18n::text(QStringLiteral("app.make_default_title")));
  bannerLayout->addWidget(makeDefaultBtn, 0, Qt::AlignVCenter);
  defaultLayout->addWidget(banner);

  auto *defaultErrorLabel = new QLabel(defaultBody);
  defaultErrorLabel->setObjectName(QStringLiteral("settings-inline-error"));
  defaultErrorLabel->setWordWrap(true);
  defaultErrorLabel->hide();
  defaultLayout->addWidget(defaultErrorLabel);

  cardLayout(defaultCard)->addWidget(defaultBody);
  layout->addWidget(defaultCard);

  auto lastDefaultStatus = std::make_shared<int>(-1);
  const QPointer<QLabel> statusGuard(defaultStatusLabel);
  const QPointer<QLabel> badgeGuard(defaultBadge);
  const QPointer<QLabel> errGuard(defaultErrorLabel);
  const QPointer<QPushButton> btnGuard(makeDefaultBtn);

  const auto applyDefaultStatusUi = [statusGuard, badgeGuard, errGuard, btnGuard, lastDefaultStatus](
                                        dalinira::core::DefaultBrowserStatus status,
                                        const QString &errorKey = {}) {
    if (!statusGuard || !badgeGuard || !errGuard || !btnGuard) return;
    *lastDefaultStatus = static_cast<int>(status);
    btnGuard->setEnabled(true);
    switch (status) {
      case dalinira::core::DefaultBrowserStatus::Default:
        statusGuard->setText(I18n::text(QStringLiteral("settings.home.default_is_default")));
        badgeGuard->setText(I18n::text(QStringLiteral("settings.home.default_badge")));
        badgeGuard->show();
        btnGuard->hide();
        errGuard->hide();
        break;
      case dalinira::core::DefaultBrowserStatus::NotDefault:
        statusGuard->setText(I18n::text(QStringLiteral("settings.home.default_not_default")));
        badgeGuard->hide();
        btnGuard->show();
        if (errorKey.isEmpty()) {
          errGuard->hide();
        } else {
          errGuard->setText(I18n::text(errorKey));
          errGuard->show();
        }
        break;
      case dalinira::core::DefaultBrowserStatus::Unsupported:
        statusGuard->setText(I18n::text(QStringLiteral("settings.home.default_unsupported")));
        badgeGuard->hide();
        btnGuard->hide();
        errGuard->setText(I18n::text(QStringLiteral("app.default_browser_manual")));
        errGuard->show();
        break;
      case dalinira::core::DefaultBrowserStatus::Error:
        statusGuard->setText(I18n::text(QStringLiteral("settings.home.default_not_default")));
        badgeGuard->hide();
        btnGuard->show();
        errGuard->setText(I18n::text(errorKey.isEmpty() ? QStringLiteral("settings.home.default_check_failed") : errorKey));
        errGuard->show();
        break;
    }
  };

  refreshDefaultBrowser_ = [this, applyDefaultStatusUi, statusGuard, btnGuard] {
    if (!statusGuard || !btnGuard) return;
    auto *integration = new dalinira::core::SystemDefaultBrowserIntegration(this);
    if (!integration->isSupported()) {
      integration->deleteLater();
      applyDefaultStatusUi(dalinira::core::DefaultBrowserStatus::Unsupported);
      return;
    }
    const QPointer<SettingsPage> selfGuard(this);
    integration->checkDefaultBrowser([selfGuard, integration, applyDefaultStatusUi](
                                         dalinira::core::DefaultBrowserStatus status) {
      integration->deleteLater();
      if (!selfGuard) return;
      applyDefaultStatusUi(status);
    });
  };

  connect(makeDefaultBtn, &QPushButton::clicked, this, [this, btnGuard, applyDefaultStatusUi] {
    if (!btnGuard) return;
    btnGuard->setEnabled(false);
    auto *integration = new dalinira::core::SystemDefaultBrowserIntegration(this);
    const QPointer<SettingsPage> selfGuard(this);
    integration->requestDefaultBrowser([selfGuard, integration, applyDefaultStatusUi](
                                           dalinira::core::DefaultBrowserResult result) {
      integration->deleteLater();
      if (!selfGuard) return;
      if (result == dalinira::core::DefaultBrowserResult::Success ||
          result == dalinira::core::DefaultBrowserResult::AlreadyDefault) {
        QSettings s;
        s.remove(QString::fromLatin1(dalinira::core::kDefaultBrowserPromptDisabledKey));
        s.remove(QString::fromLatin1(dalinira::core::kDefaultBrowserLastPromptUtcKey));
        applyDefaultStatusUi(dalinira::core::DefaultBrowserStatus::Default);
      } else if (result == dalinira::core::DefaultBrowserResult::Unsupported) {
        applyDefaultStatusUi(dalinira::core::DefaultBrowserStatus::Unsupported);
      } else {
        applyDefaultStatusUi(dalinira::core::DefaultBrowserStatus::NotDefault,
                             QStringLiteral("settings.home.default_set_failed"));
      }
    });
  });

  // =========================================================================
  // Card B: Başlangıç (Startup)
  // =========================================================================
  auto *startupCard = makeCard(page);
  auto *startupBody = new QWidget(startupCard);
  auto *startupLayout = new QVBoxLayout(startupBody);
  startupLayout->setContentsMargins(20, 18, 20, 18);
  startupLayout->setSpacing(12);

  auto *startupTitle = new QLabel(I18n::text(QStringLiteral("settings.startup.behavior_card")), startupBody);
  startupTitle->setObjectName(QStringLiteral("settings-home-card-header"));
  startupLayout->addWidget(startupTitle);

  auto *restoreCheck = new QCheckBox(I18n::text(QStringLiteral("settings.startup.restore_tabs")), startupBody);
  restoreCheck->setObjectName(QStringLiteral("settings-startup-restore-session"));
  restoreCheck->setAccessibleName(I18n::text(QStringLiteral("settings.startup.restore_tabs_accessible")));
  restoreCheck->setToolTip(I18n::text(QStringLiteral("settings.startup.restore_tabs_desc")));
  restoreCheck->setCursor(Qt::PointingHandCursor);
  startupLayout->addWidget(restoreCheck);

  auto *alwaysCheckDefault = new QCheckBox(I18n::text(QStringLiteral("settings.startup.always_check_default")), startupBody);
  alwaysCheckDefault->setObjectName(QStringLiteral("settings-startup-always-check-default"));
  alwaysCheckDefault->setAccessibleName(I18n::text(QStringLiteral("settings.startup.always_check_default")));
  alwaysCheckDefault->setCursor(Qt::PointingHandCursor);
  startupLayout->addWidget(alwaysCheckDefault);

  cardLayout(startupCard)->addWidget(startupBody);
  layout->addWidget(startupCard);

  connect(restoreCheck, &QCheckBox::toggled, this, [](bool value) {
    QSettings s;
    s.setValue(QString::fromLatin1(kRestoreSessionKey), value);
    s.sync();
  });
  connect(alwaysCheckDefault, &QCheckBox::toggled, this, [](bool value) {
    QSettings s;
    s.setValue(QString::fromLatin1(dalinira::core::kDefaultBrowserPromptDisabledKey), !value);
    s.sync();
  });

  // =========================================================================
  // Card C: Ana sayfa (Homepage)
  // =========================================================================
  auto *homepageCard = makeCard(page);
  auto *homepageBody = new QWidget(homepageCard);
  auto *homepageLayout = new QVBoxLayout(homepageBody);
  homepageLayout->setContentsMargins(20, 18, 20, 18);
  homepageLayout->setSpacing(12);

  auto *hpHeaderRow = new QWidget(homepageBody);
  auto *hpHeaderLayout = new QHBoxLayout(hpHeaderRow);
  hpHeaderLayout->setContentsMargins(0, 0, 0, 2);
  hpHeaderLayout->setSpacing(8);
  hpHeaderLayout->addWidget(makeThemedIconBadge(hpHeaderRow, BrowserIcon::Window, 18), 0, Qt::AlignVCenter);
  auto *hpTitle = new QLabel(I18n::text(QStringLiteral("settings.home.homepage_card")), hpHeaderRow);
  hpTitle->setObjectName(QStringLiteral("settings-home-card-header"));
  hpHeaderLayout->addWidget(hpTitle, 1);
  homepageLayout->addWidget(hpHeaderRow);

  auto populateTargetCombo = [](QComboBox *combo) {
    const QVariant currentData = combo->currentData();
    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(I18n::text(QStringLiteral("settings.home.option_dalinira_home")), QString::fromLatin1(kModeHome));
    combo->addItem(I18n::text(QStringLiteral("settings.home.option_blank_page")), QString::fromLatin1(kModeBlank));
    combo->addItem(I18n::text(QStringLiteral("settings.home.option_custom_url")), QString::fromLatin1(kModeCustom));
    const int idx = combo->findData(currentData);
    if (idx >= 0) combo->setCurrentIndex(idx);
  };

  auto *newWinLabel = new QLabel(I18n::text(QStringLiteral("settings.home.new_windows")), homepageBody);
  newWinLabel->setObjectName(QStringLiteral("settings-home-field-label"));
  homepageLayout->addWidget(newWinLabel);

  auto *newWinCombo = new QComboBox(homepageBody);
  newWinCombo->setObjectName(QStringLiteral("settings-homepage-new-windows"));
  newWinCombo->setAccessibleName(I18n::text(QStringLiteral("settings.home.new_windows")));
  newWinCombo->setMinimumWidth(260);
  newWinCombo->setMaximumWidth(380);
  populateTargetCombo(newWinCombo);
  homepageLayout->addWidget(newWinCombo, 0, Qt::AlignLeft);

  auto *newWinCustomBox = new QWidget(homepageBody);
  newWinCustomBox->setObjectName(QStringLiteral("settings-homepage-new-windows-custom"));
  auto *newWinCustomLayout = new QVBoxLayout(newWinCustomBox);
  newWinCustomLayout->setContentsMargins(0, 2, 0, 4);
  newWinCustomLayout->setSpacing(6);
  auto *newWinInputRow = new QWidget(newWinCustomBox);
  auto *newWinInputLayout = new QHBoxLayout(newWinInputRow);
  newWinInputLayout->setContentsMargins(0, 0, 0, 0);
  newWinInputLayout->setSpacing(8);
  auto *newWinUrlEdit = new QLineEdit(newWinInputRow);
  newWinUrlEdit->setObjectName(QStringLiteral("settings-homepage-new-windows-url"));
  newWinUrlEdit->setPlaceholderText(I18n::text(QStringLiteral("settings.home.custom_url_placeholder")));
  newWinUrlEdit->setAccessibleName(I18n::text(QStringLiteral("settings.home.new_windows")));
  newWinUrlEdit->setMaximumWidth(420);
  auto *newWinSaveBtn = new QPushButton(I18n::text(QStringLiteral("common.save")), newWinInputRow);
  newWinSaveBtn->setObjectName(QStringLiteral("settings-homepage-new-windows-save"));
  newWinSaveBtn->setCursor(Qt::PointingHandCursor);
  newWinInputLayout->addWidget(newWinUrlEdit, 1);
  newWinInputLayout->addWidget(newWinSaveBtn, 0);
  newWinInputLayout->addStretch(0);
  auto *newWinMsg = new QLabel(newWinCustomBox);
  newWinMsg->setObjectName(QStringLiteral("settings-inline-error"));
  newWinMsg->setWordWrap(true);
  newWinMsg->hide();
  newWinCustomLayout->addWidget(newWinInputRow);
  newWinCustomLayout->addWidget(newWinMsg);
  homepageLayout->addWidget(newWinCustomBox);

  auto *newTabLabel = new QLabel(I18n::text(QStringLiteral("settings.home.new_tabs")), homepageBody);
  newTabLabel->setObjectName(QStringLiteral("settings-home-field-label"));
  homepageLayout->addWidget(newTabLabel);

  auto *newTabCombo = new QComboBox(homepageBody);
  newTabCombo->setObjectName(QStringLiteral("settings-homepage-new-tabs"));
  newTabCombo->setAccessibleName(I18n::text(QStringLiteral("settings.home.new_tabs")));
  newTabCombo->setMinimumWidth(260);
  newTabCombo->setMaximumWidth(380);
  populateTargetCombo(newTabCombo);
  homepageLayout->addWidget(newTabCombo, 0, Qt::AlignLeft);

  auto *newTabCustomBox = new QWidget(homepageBody);
  newTabCustomBox->setObjectName(QStringLiteral("settings-homepage-new-tabs-custom"));
  auto *newTabCustomLayout = new QVBoxLayout(newTabCustomBox);
  newTabCustomLayout->setContentsMargins(0, 2, 0, 4);
  newTabCustomLayout->setSpacing(6);
  auto *newTabInputRow = new QWidget(newTabCustomBox);
  auto *newTabInputLayout = new QHBoxLayout(newTabInputRow);
  newTabInputLayout->setContentsMargins(0, 0, 0, 0);
  newTabInputLayout->setSpacing(8);
  auto *newTabUrlEdit = new QLineEdit(newTabInputRow);
  newTabUrlEdit->setObjectName(QStringLiteral("settings-homepage-new-tabs-url"));
  newTabUrlEdit->setPlaceholderText(I18n::text(QStringLiteral("settings.home.custom_url_placeholder")));
  newTabUrlEdit->setAccessibleName(I18n::text(QStringLiteral("settings.home.new_tabs")));
  newTabUrlEdit->setMaximumWidth(420);
  auto *newTabSaveBtn = new QPushButton(I18n::text(QStringLiteral("common.save")), newTabInputRow);
  newTabSaveBtn->setObjectName(QStringLiteral("settings-homepage-new-tabs-save"));
  newTabSaveBtn->setCursor(Qt::PointingHandCursor);
  newTabInputLayout->addWidget(newTabUrlEdit, 1);
  newTabInputLayout->addWidget(newTabSaveBtn, 0);
  newTabInputLayout->addStretch(0);
  auto *newTabMsg = new QLabel(newTabCustomBox);
  newTabMsg->setObjectName(QStringLiteral("settings-inline-error"));
  newTabMsg->setWordWrap(true);
  newTabMsg->hide();
  newTabCustomLayout->addWidget(newTabInputRow);
  newTabCustomLayout->addWidget(newTabMsg);
  homepageLayout->addWidget(newTabCustomBox);

  auto *restoreDefaultsBtn = new QPushButton(I18n::text(QStringLiteral("settings.home.restore_defaults")), homepageBody);
  restoreDefaultsBtn->setObjectName(QStringLiteral("settings-pill-btn"));
  restoreDefaultsBtn->setProperty("daliniraHomeRestoreDefaults", true);
  restoreDefaultsBtn->setIcon(BrowserIcons::icon(BrowserIcon::Reset));
  restoreDefaultsBtn->setIconSize(QSize(15, 15));
  restoreDefaultsBtn->setCursor(Qt::PointingHandCursor);
  homepageLayout->addWidget(restoreDefaultsBtn, 0, Qt::AlignLeft);

  cardLayout(homepageCard)->addWidget(homepageBody);
  layout->addWidget(homepageCard);

  const auto commitCustomUrl = [](QLineEdit *edit, QLabel *msg, const char *modeKey, const char *urlKey) {
    QUrl parsed;
    QString errKey;
    if (!validateCustomStartUrl(edit->text(), &parsed, &errKey)) {
      msg->setObjectName(QStringLiteral("settings-inline-error"));
      msg->style()->unpolish(msg);
      msg->style()->polish(msg);
      msg->setText(I18n::text(errKey));
      msg->show();
      return false;
    }
    const QString canonical = parsed.toString(QUrl::FullyEncoded);
    edit->setText(canonical);
    QSettings s;
    s.setValue(QString::fromLatin1(modeKey), QString::fromLatin1(kModeCustom));
    s.setValue(QString::fromLatin1(urlKey), canonical);
    s.sync();
    msg->setObjectName(QStringLiteral("settings-inline-ok"));
    msg->style()->unpolish(msg);
    msg->style()->polish(msg);
    msg->setText(I18n::text(QStringLiteral("settings.home.custom_url_saved")));
    msg->show();
    return true;
  };

  connect(newWinCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [newWinCombo, newWinCustomBox, newWinUrlEdit, newWinMsg](int) {
    const QString mode = newWinCombo->currentData().toString();
    const bool isCustom = mode == QLatin1String(kModeCustom);
    newWinCustomBox->setVisible(isCustom);
    newWinMsg->hide();
    QSettings s;
    s.setValue(QString::fromLatin1(kNewWindowModeKey), mode);
    s.sync();
    if (isCustom && newWinUrlEdit->text().trimmed().isEmpty()) {
      newWinUrlEdit->setFocus();
    }
  });
  connect(newWinSaveBtn, &QPushButton::clicked, this, [commitCustomUrl, newWinUrlEdit, newWinMsg] {
    commitCustomUrl(newWinUrlEdit, newWinMsg, kNewWindowModeKey, kNewWindowCustomUrlKey);
  });
  connect(newWinUrlEdit, &QLineEdit::returnPressed, this, [commitCustomUrl, newWinUrlEdit, newWinMsg] {
    commitCustomUrl(newWinUrlEdit, newWinMsg, kNewWindowModeKey, kNewWindowCustomUrlKey);
  });

  connect(newTabCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [newTabCombo, newTabCustomBox, newTabUrlEdit, newTabMsg](int) {
    const QString mode = newTabCombo->currentData().toString();
    const bool isCustom = mode == QLatin1String(kModeCustom);
    newTabCustomBox->setVisible(isCustom);
    newTabMsg->hide();
    QSettings s;
    s.setValue(QString::fromLatin1(kNewTabModeKey), mode);
    s.sync();
    if (isCustom && newTabUrlEdit->text().trimmed().isEmpty()) {
      newTabUrlEdit->setFocus();
    }
  });
  connect(newTabSaveBtn, &QPushButton::clicked, this, [commitCustomUrl, newTabUrlEdit, newTabMsg] {
    commitCustomUrl(newTabUrlEdit, newTabMsg, kNewTabModeKey, kNewTabCustomUrlKey);
  });
  connect(newTabUrlEdit, &QLineEdit::returnPressed, this, [commitCustomUrl, newTabUrlEdit, newTabMsg] {
    commitCustomUrl(newTabUrlEdit, newTabMsg, kNewTabModeKey, kNewTabCustomUrlKey);
  });

  // =========================================================================
  // Card D: DaliNira Ana Sayfası (DaliNira Home — synced with GeckoNewTabController)
  // =========================================================================
  auto *homeContentCard = makeCard(page);
  auto *homeContentBody = new QWidget(homeContentCard);
  auto *homeContentLayout = new QVBoxLayout(homeContentBody);
  homeContentLayout->setContentsMargins(20, 18, 20, 18);
  homeContentLayout->setSpacing(12);

  auto *homeHeaderRow = new QWidget(homeContentBody);
  auto *homeHeaderLayout = new QHBoxLayout(homeHeaderRow);
  homeHeaderLayout->setContentsMargins(0, 0, 0, 2);
  homeHeaderLayout->setSpacing(8);
  homeHeaderLayout->addWidget(makeThemedIconBadge(homeHeaderRow, BrowserIcon::Home, 18), 0, Qt::AlignVCenter);
  auto *homeContentTitle = new QLabel(I18n::text(QStringLiteral("settings.home.dalinira_home_card")), homeHeaderRow);
  homeContentTitle->setObjectName(QStringLiteral("settings-home-card-header"));
  homeHeaderLayout->addWidget(homeContentTitle, 1);
  homeContentLayout->addWidget(homeHeaderRow);

  auto makeToggleLine = [&](const QString &labelKey, const QString &objName, GlowToggleSwitch **toggleOut) {
    auto *row = new QWidget(homeContentBody);
    auto *rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 2, 0, 2);
    rowLayout->setSpacing(12);
    auto *toggle = new GlowToggleSwitch(row);
    toggle->setObjectName(objName);
    toggle->setAccessibleName(I18n::text(labelKey));
    auto *lbl = new QLabel(I18n::text(labelKey), row);
    lbl->setObjectName(QStringLiteral("settings-home-toggle-label"));
    lbl->setWordWrap(true);
    rowLayout->addWidget(toggle, 0, Qt::AlignVCenter);
    rowLayout->addWidget(lbl, 1, Qt::AlignVCenter);
    *toggleOut = toggle;
    return row;
  };

  GlowToggleSwitch *searchToggle = nullptr;
  homeContentLayout->addWidget(makeToggleLine(
      QStringLiteral("settings.home.search_toggle"),
      QStringLiteral("settings-home-search-toggle"), &searchToggle));

  GlowToggleSwitch *shortcutsToggle = nullptr;
  homeContentLayout->addWidget(makeToggleLine(
      QStringLiteral("settings.home.shortcuts_toggle"),
      QStringLiteral("settings-home-shortcuts-toggle"), &shortcutsToggle));

  auto *shortcutRowsBox = new QWidget(homeContentBody);
  auto *shortcutRowsLayout = new QHBoxLayout(shortcutRowsBox);
  shortcutRowsLayout->setContentsMargins(64, 0, 0, 4);
  shortcutRowsLayout->setSpacing(12);
  auto *shortcutRowsLabel = new QLabel(I18n::text(QStringLiteral("newtab.shortcut_rows")), shortcutRowsBox);
  shortcutRowsLabel->setObjectName(QStringLiteral("settings-home-field-label"));
  auto *shortcutRowsCombo = new QComboBox(shortcutRowsBox);
  shortcutRowsCombo->setObjectName(QStringLiteral("settings-home-shortcut-rows"));
  shortcutRowsCombo->setAccessibleName(I18n::text(QStringLiteral("newtab.shortcut_rows")));
  shortcutRowsCombo->setMinimumWidth(140);
  auto populateRowsCombo = [](QComboBox *combo) {
    const QVariant cur = combo->currentData();
    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(I18n::text(QStringLiteral("newtab.rows_1")), 1);
    combo->addItem(I18n::text(QStringLiteral("newtab.rows_2")), 2);
    const int idx = combo->findData(cur);
    if (idx >= 0) combo->setCurrentIndex(idx);
  };
  populateRowsCombo(shortcutRowsCombo);
  shortcutRowsLayout->addWidget(shortcutRowsLabel, 0, Qt::AlignVCenter);
  shortcutRowsLayout->addWidget(shortcutRowsCombo, 0, Qt::AlignVCenter);
  shortcutRowsLayout->addStretch(1);
  homeContentLayout->addWidget(shortcutRowsBox);

  GlowToggleSwitch *widgetsMasterToggle = nullptr;
  homeContentLayout->addWidget(makeToggleLine(
      QStringLiteral("settings.home.widgets_toggle"),
      QStringLiteral("settings-home-widgets-toggle"), &widgetsMasterToggle));

  auto *widgetsIndent = new QWidget(homeContentBody);
  auto *widgetsIndentLayout = new QVBoxLayout(widgetsIndent);
  widgetsIndentLayout->setContentsMargins(64, 0, 0, 4);
  widgetsIndentLayout->setSpacing(8);

  auto *clockWidgetCheck = new QCheckBox(I18n::text(QStringLiteral("settings.home.widget_clock_date")), widgetsIndent);
  clockWidgetCheck->setObjectName(QStringLiteral("settings-home-widget-clock"));
  clockWidgetCheck->setCursor(Qt::PointingHandCursor);
  widgetsIndentLayout->addWidget(clockWidgetCheck);

  auto *bookmarksWidgetCheck = new QCheckBox(I18n::text(QStringLiteral("newtab.widget_bookmarks")), widgetsIndent);
  bookmarksWidgetCheck->setObjectName(QStringLiteral("settings-home-widget-bookmarks"));
  bookmarksWidgetCheck->setCursor(Qt::PointingHandCursor);
  widgetsIndentLayout->addWidget(bookmarksWidgetCheck);

  auto *recentWidgetRow = new QWidget(widgetsIndent);
  auto *recentWidgetRowLayout = new QHBoxLayout(recentWidgetRow);
  recentWidgetRowLayout->setContentsMargins(0, 0, 0, 0);
  recentWidgetRowLayout->setSpacing(10);

  auto *recentWidgetCheck = new QCheckBox(I18n::text(QStringLiteral("newtab.widget_recent")), recentWidgetRow);
  recentWidgetCheck->setObjectName(QStringLiteral("settings-home-widget-recent"));
  recentWidgetCheck->setCursor(Qt::PointingHandCursor);

  auto *clearRecentWidgetBtn = new QPushButton(I18n::text(QStringLiteral("settings.home.clear_recent_visited")), recentWidgetRow);
  clearRecentWidgetBtn->setObjectName(QStringLiteral("settings-pill-btn"));
  clearRecentWidgetBtn->setProperty("daliniraHomeClearRecent", true);
  clearRecentWidgetBtn->setIcon(BrowserIcons::icon(BrowserIcon::Brush));
  clearRecentWidgetBtn->setIconSize(QSize(14, 14));
  clearRecentWidgetBtn->setToolTip(I18n::text(QStringLiteral("newtab.widget_recent_clear")));
  clearRecentWidgetBtn->setAccessibleName(I18n::text(QStringLiteral("newtab.widget_recent_clear")));
  clearRecentWidgetBtn->setCursor(Qt::PointingHandCursor);

  recentWidgetRowLayout->addWidget(recentWidgetCheck, 0, Qt::AlignVCenter);
  recentWidgetRowLayout->addWidget(clearRecentWidgetBtn, 0, Qt::AlignVCenter);
  recentWidgetRowLayout->addStretch(1);
  widgetsIndentLayout->addWidget(recentWidgetRow);

  auto *downloadsWidgetCheck = new QCheckBox(I18n::text(QStringLiteral("newtab.downloads")), widgetsIndent);
  downloadsWidgetCheck->setObjectName(QStringLiteral("settings-home-widget-downloads"));
  downloadsWidgetCheck->setCursor(Qt::PointingHandCursor);
  widgetsIndentLayout->addWidget(downloadsWidgetCheck);

  auto *sleepingWidgetCheck = new QCheckBox(I18n::text(QStringLiteral("newtab.widget_sleeping")), widgetsIndent);
  sleepingWidgetCheck->setObjectName(QStringLiteral("settings-home-widget-sleeping"));
  sleepingWidgetCheck->setCursor(Qt::PointingHandCursor);
  widgetsIndentLayout->addWidget(sleepingWidgetCheck);

  auto *widgetLayoutRow = new QWidget(widgetsIndent);
  auto *widgetLayoutBox = new QHBoxLayout(widgetLayoutRow);
  widgetLayoutBox->setContentsMargins(0, 6, 0, 0);
  widgetLayoutBox->setSpacing(12);

  auto *widgetSizeLabel = new QLabel(I18n::text(QStringLiteral("newtab.widget_size")), widgetLayoutRow);
  widgetSizeLabel->setObjectName(QStringLiteral("settings-home-field-label"));
  auto *widgetSizeCombo = new QComboBox(widgetLayoutRow);
  widgetSizeCombo->setObjectName(QStringLiteral("settings-home-widget-size"));
  widgetSizeCombo->setAccessibleName(I18n::text(QStringLiteral("newtab.widget_size")));
  widgetSizeCombo->setMinimumWidth(120);
  auto populateWidgetSizeCombo = [](QComboBox *combo) {
    const QVariant cur = combo->currentData();
    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(I18n::text(QStringLiteral("newtab.widget_size_compact")), QStringLiteral("compact"));
    combo->addItem(I18n::text(QStringLiteral("newtab.widget_size_medium")), QStringLiteral("medium"));
    combo->addItem(I18n::text(QStringLiteral("newtab.widget_size_large")), QStringLiteral("large"));
    const int idx = combo->findData(cur);
    if (idx >= 0) combo->setCurrentIndex(idx);
  };
  populateWidgetSizeCombo(widgetSizeCombo);

  auto *widgetPosLabel = new QLabel(I18n::text(QStringLiteral("newtab.widget_position")), widgetLayoutRow);
  widgetPosLabel->setObjectName(QStringLiteral("settings-home-field-label"));
  auto *widgetPosCombo = new QComboBox(widgetLayoutRow);
  widgetPosCombo->setObjectName(QStringLiteral("settings-home-widget-position"));
  widgetPosCombo->setAccessibleName(I18n::text(QStringLiteral("newtab.widget_position")));
  widgetPosCombo->setMinimumWidth(120);
  auto populateWidgetPosCombo = [](QComboBox *combo) {
    const QVariant cur = combo->currentData();
    const QSignalBlocker blocker(combo);
    combo->clear();
    combo->addItem(I18n::text(QStringLiteral("newtab.widget_pos_bottom")), QStringLiteral("bottom"));
    combo->addItem(I18n::text(QStringLiteral("newtab.widget_pos_left")), QStringLiteral("left"));
    combo->addItem(I18n::text(QStringLiteral("newtab.widget_pos_right")), QStringLiteral("right"));
    const int idx = combo->findData(cur);
    if (idx >= 0) combo->setCurrentIndex(idx);
  };
  populateWidgetPosCombo(widgetPosCombo);

  widgetLayoutBox->addWidget(widgetSizeLabel, 0, Qt::AlignVCenter);
  widgetLayoutBox->addWidget(widgetSizeCombo, 0, Qt::AlignVCenter);
  widgetLayoutBox->addSpacing(8);
  widgetLayoutBox->addWidget(widgetPosLabel, 0, Qt::AlignVCenter);
  widgetLayoutBox->addWidget(widgetPosCombo, 0, Qt::AlignVCenter);
  widgetLayoutBox->addStretch(1);
  widgetsIndentLayout->addWidget(widgetLayoutRow);

  homeContentLayout->addWidget(widgetsIndent);

  auto *homeActionsRow = new QWidget(homeContentBody);
  auto *homeActionsLayout = new QHBoxLayout(homeActionsRow);
  homeActionsLayout->setContentsMargins(0, 6, 0, 0);
  homeActionsLayout->setSpacing(10);
  auto *customizeBgBtn = new QPushButton(I18n::text(QStringLiteral("settings.home.customize_background")), homeActionsRow);
  customizeBgBtn->setObjectName(QStringLiteral("settings-pill-btn"));
  customizeBgBtn->setProperty("daliniraHomeCustomizeBg", true);
  customizeBgBtn->setIcon(BrowserIcons::icon(BrowserIcon::Image));
  customizeBgBtn->setIconSize(QSize(15, 15));
  customizeBgBtn->setCursor(Qt::PointingHandCursor);
  customizeBgBtn->setEnabled(profileService_ && !profileService_->isPrivate() &&
                             profileService_->newTabBackgroundStore() != nullptr);

  auto *openCustomizerBtn = new QPushButton(I18n::text(QStringLiteral("settings.home.open_newtab_customizer")), homeActionsRow);
  openCustomizerBtn->setObjectName(QStringLiteral("settings-pill-btn"));
  openCustomizerBtn->setProperty("daliniraHomeOpenCustomizer", true);
  openCustomizerBtn->setIcon(BrowserIcons::icon(BrowserIcon::Settings));
  openCustomizerBtn->setIconSize(QSize(15, 15));
  openCustomizerBtn->setCursor(Qt::PointingHandCursor);

  homeActionsLayout->addWidget(customizeBgBtn);
  homeActionsLayout->addWidget(openCustomizerBtn);
  homeActionsLayout->addStretch(1);
  homeContentLayout->addWidget(homeActionsRow);

  auto *bgStatusLabel = new QLabel(homeContentBody);
  bgStatusLabel->setObjectName(QStringLiteral("settings-row-description"));
  bgStatusLabel->setWordWrap(true);
  bgStatusLabel->hide();
  homeContentLayout->addWidget(bgStatusLabel);

  cardLayout(homeContentCard)->addWidget(homeContentBody);
  layout->addWidget(homeContentCard);
  layout->addStretch(1);

  outer->addWidget(column, 2);
  outer->addStretch(1);

  // Sync helper: reads all Home & Startup preferences from QSettings (single source of truth)
  const QPointer<QWidget> sectionGuard(page);
  const auto syncStartupControls = [this, sectionGuard, geckoNewTabPrefix, restoreCheck, alwaysCheckDefault,
                                    newWinCombo, newWinCustomBox, newWinUrlEdit, newWinMsg,
                                    newTabCombo, newTabCustomBox, newTabUrlEdit, newTabMsg,
                                    searchToggle, shortcutsToggle, shortcutRowsBox, shortcutRowsCombo,
                                    widgetsMasterToggle, clockWidgetCheck, bookmarksWidgetCheck,
                                    recentWidgetCheck, clearRecentWidgetBtn, downloadsWidgetCheck, sleepingWidgetCheck,
                                    widgetSizeCombo, widgetPosCombo] {
    if (!sectionGuard) return;
    QSettings s;
    {
      const QSignalBlocker b(restoreCheck);
      restoreCheck->setChecked(s.value(QString::fromLatin1(kRestoreSessionKey), true).toBool());
    }
    {
      const QSignalBlocker b(alwaysCheckDefault);
      alwaysCheckDefault->setChecked(
          !s.value(QString::fromLatin1(dalinira::core::kDefaultBrowserPromptDisabledKey), false).toBool());
    }
    {
      const QString mode = newWindowMode(s);
      const QSignalBlocker b(newWinCombo);
      const int idx = newWinCombo->findData(mode);
      newWinCombo->setCurrentIndex(idx >= 0 ? idx : 0);
      newWinCustomBox->setVisible(mode == QLatin1String(kModeCustom));
      const QSignalBlocker eb(newWinUrlEdit);
      newWinUrlEdit->setText(newWindowCustomUrl(s));
      newWinMsg->hide();
    }
    {
      const QString mode = newTabMode(s);
      const QSignalBlocker b(newTabCombo);
      const int idx = newTabCombo->findData(mode);
      newTabCombo->setCurrentIndex(idx >= 0 ? idx : 0);
      newTabCustomBox->setVisible(mode == QLatin1String(kModeCustom));
      const QSignalBlocker eb(newTabUrlEdit);
      newTabUrlEdit->setText(newTabCustomUrl(s));
      newTabMsg->hide();
    }
    {
      const QSignalBlocker b(searchToggle);
      searchToggle->setChecked(s.value(geckoNewTabPrefix + QStringLiteral("searchVisible"), true).toBool());
    }
    {
      const bool showShortcuts = s.value(QStringLiteral("ui_gecko/browser/showFrequentSites"), true).toBool();
      const QSignalBlocker b(shortcutsToggle);
      shortcutsToggle->setChecked(showShortcuts);
      shortcutRowsBox->setEnabled(showShortcuts);
    }
    {
      const int rows = s.value(geckoNewTabPrefix + QStringLiteral("shortcutRows"), 2).toInt() == 1 ? 1 : 2;
      const QSignalBlocker b(shortcutRowsCombo);
      const int idx = shortcutRowsCombo->findData(rows);
      shortcutRowsCombo->setCurrentIndex(idx >= 0 ? idx : 1);
    }
    const bool showClock = s.value(geckoNewTabPrefix + QStringLiteral("clock"), true).toBool();
    const bool showBookmarks = s.value(geckoNewTabPrefix + QStringLiteral("showBookmarksWidget"), false).toBool();
    const bool showRecent = s.value(geckoNewTabPrefix + QStringLiteral("showRecentWidget"), false).toBool();
    const bool showDownloads = s.value(QStringLiteral("ui_gecko/browser/showDownloadsCard"), false).toBool();
    const bool showSleeping = s.value(geckoNewTabPrefix + QStringLiteral("showSleepingWidget"), false).toBool();
    {
      const QSignalBlocker b1(clockWidgetCheck);
      const QSignalBlocker b2(bookmarksWidgetCheck);
      const QSignalBlocker b3(recentWidgetCheck);
      const QSignalBlocker b4(downloadsWidgetCheck);
      const QSignalBlocker b5(sleepingWidgetCheck);
      const QSignalBlocker bm(widgetsMasterToggle);
      clockWidgetCheck->setChecked(showClock);
      bookmarksWidgetCheck->setChecked(showBookmarks);
      recentWidgetCheck->setChecked(showRecent);
      downloadsWidgetCheck->setChecked(showDownloads);
      sleepingWidgetCheck->setChecked(showSleeping);
      widgetsMasterToggle->setChecked(showClock || showBookmarks || showRecent || showDownloads || showSleeping);
    }
    {
      const QString sz = s.value(geckoNewTabPrefix + QStringLiteral("widgetSize"), QStringLiteral("compact")).toString();
      const QSignalBlocker b(widgetSizeCombo);
      const int idx = widgetSizeCombo->findData(sz);
      widgetSizeCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    {
      const QString pos = s.value(geckoNewTabPrefix + QStringLiteral("widgetPosition"), QStringLiteral("bottom")).toString();
      const QSignalBlocker b(widgetPosCombo);
      const int idx = widgetPosCombo->findData(pos);
      widgetPosCombo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    clearRecentWidgetBtn->setEnabled(
        profileService_ && !profileService_->isPrivate() &&
        !GeckoNewTabController::recentVisitedWidgetEntries(profileService_, 1).isEmpty());
  };

  refreshStartup_ = syncStartupControls;
  syncStartupControls();
  refreshDefaultBrowser_();

  const auto syncAfterHomeChange = [this] {
    if (hooks_.syncNewTabs) hooks_.syncNewTabs();
    // Keep Appearance › New Tab controls in sync when already built.
    if (auto *frequent = findChild<QCheckBox *>(QStringLiteral("settings-frequent-sites"))) {
      const QSignalBlocker b(frequent);
      frequent->setChecked(dalinira::ui_profile::getVisualValue(QStringLiteral("browser/showFrequentSites"), true).toBool());
    }
    if (auto *dl = findChild<QCheckBox *>(QStringLiteral("settings-show-downloads-card"))) {
      const QSignalBlocker b(dl);
      dl->setChecked(QSettings().value(QStringLiteral("ui_gecko/browser/showDownloadsCard"), true).toBool());
    }
  };

  connect(restoreDefaultsBtn, &QPushButton::clicked, this, [syncStartupControls] {
    QSettings s;
    restoreHomepageDefaults(s);
    syncStartupControls();
  });

  connect(searchToggle, &QCheckBox::toggled, this, [geckoNewTabPrefix, syncAfterHomeChange](bool checked) {
    QSettings s;
    s.setValue(geckoNewTabPrefix + QStringLiteral("searchVisible"), checked);
    s.sync();
    syncAfterHomeChange();
  });

  connect(shortcutsToggle, &QCheckBox::toggled, this, [shortcutRowsBox, syncAfterHomeChange](bool checked) {
    QSettings s;
    s.setValue(QStringLiteral("ui_gecko/browser/showFrequentSites"), checked);
    s.sync();
    shortcutRowsBox->setEnabled(checked);
    syncAfterHomeChange();
  });

  connect(shortcutRowsCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [geckoNewTabPrefix, shortcutRowsCombo, syncAfterHomeChange](int) {
    const int rows = shortcutRowsCombo->currentData().toInt() == 1 ? 1 : 2;
    QSettings s;
    s.setValue(geckoNewTabPrefix + QStringLiteral("shortcutRows"), rows);
    s.sync();
    syncAfterHomeChange();
  });

  const auto updateMasterWidgetToggle = [widgetsMasterToggle, clockWidgetCheck, bookmarksWidgetCheck,
                                         recentWidgetCheck, downloadsWidgetCheck, sleepingWidgetCheck] {
    const bool any = clockWidgetCheck->isChecked() || bookmarksWidgetCheck->isChecked() ||
                     recentWidgetCheck->isChecked() || downloadsWidgetCheck->isChecked() ||
                     sleepingWidgetCheck->isChecked();
    const QSignalBlocker b(widgetsMasterToggle);
    widgetsMasterToggle->setChecked(any);
  };

  connect(widgetsMasterToggle, &QCheckBox::toggled, this,
          [geckoNewTabPrefix, clockWidgetCheck, bookmarksWidgetCheck, recentWidgetCheck,
           downloadsWidgetCheck, sleepingWidgetCheck, syncAfterHomeChange](bool checked) {
    QSettings s;
    if (!checked) {
      s.setValue(geckoNewTabPrefix + QStringLiteral("clock"), false);
      s.setValue(geckoNewTabPrefix + QStringLiteral("date"), false);
      s.setValue(geckoNewTabPrefix + QStringLiteral("showBookmarksWidget"), false);
      s.setValue(geckoNewTabPrefix + QStringLiteral("showRecentWidget"), false);
      s.setValue(QStringLiteral("ui_gecko/browser/showDownloadsCard"), false);
      s.setValue(QStringLiteral("ui_gecko/browser/cards"), false);
      s.setValue(geckoNewTabPrefix + QStringLiteral("showSleepingWidget"), false);
    } else {
      // Enabling the master toggle turns on the default Clock/Date + Downloads widgets.
      s.setValue(geckoNewTabPrefix + QStringLiteral("clock"), true);
      s.setValue(geckoNewTabPrefix + QStringLiteral("date"), true);
      s.setValue(QStringLiteral("ui_gecko/browser/showDownloadsCard"), true);
      s.setValue(QStringLiteral("ui_gecko/browser/cards"), true);
    }
    s.sync();
    {
      const QSignalBlocker b1(clockWidgetCheck);
      const QSignalBlocker b2(bookmarksWidgetCheck);
      const QSignalBlocker b3(recentWidgetCheck);
      const QSignalBlocker b4(downloadsWidgetCheck);
      const QSignalBlocker b5(sleepingWidgetCheck);
      clockWidgetCheck->setChecked(s.value(geckoNewTabPrefix + QStringLiteral("clock"), true).toBool());
      bookmarksWidgetCheck->setChecked(s.value(geckoNewTabPrefix + QStringLiteral("showBookmarksWidget"), false).toBool());
      recentWidgetCheck->setChecked(s.value(geckoNewTabPrefix + QStringLiteral("showRecentWidget"), false).toBool());
      downloadsWidgetCheck->setChecked(s.value(QStringLiteral("ui_gecko/browser/showDownloadsCard"), true).toBool());
      sleepingWidgetCheck->setChecked(s.value(geckoNewTabPrefix + QStringLiteral("showSleepingWidget"), false).toBool());
    }
    syncAfterHomeChange();
  });

  connect(clockWidgetCheck, &QCheckBox::toggled, this,
          [geckoNewTabPrefix, updateMasterWidgetToggle, syncAfterHomeChange](bool checked) {
    QSettings s;
    s.setValue(geckoNewTabPrefix + QStringLiteral("clock"), checked);
    s.setValue(geckoNewTabPrefix + QStringLiteral("date"), checked);
    s.sync();
    updateMasterWidgetToggle();
    syncAfterHomeChange();
  });
  connect(bookmarksWidgetCheck, &QCheckBox::toggled, this,
          [geckoNewTabPrefix, updateMasterWidgetToggle, syncAfterHomeChange](bool checked) {
    QSettings s;
    s.setValue(geckoNewTabPrefix + QStringLiteral("showBookmarksWidget"), checked);
    s.sync();
    updateMasterWidgetToggle();
    syncAfterHomeChange();
  });
  connect(recentWidgetCheck, &QCheckBox::toggled, this,
          [geckoNewTabPrefix, updateMasterWidgetToggle, syncAfterHomeChange](bool checked) {
    QSettings s;
    s.setValue(geckoNewTabPrefix + QStringLiteral("showRecentWidget"), checked);
    s.sync();
    updateMasterWidgetToggle();
    syncAfterHomeChange();
  });
  connect(clearRecentWidgetBtn, &QPushButton::clicked, this,
          [this, clearRecentWidgetBtn, syncAfterHomeChange] {
    if (!profileService_ || profileService_->isPrivate()) return;
    GeckoNewTabController::clearRecentVisitedWidget(profileService_);
    clearRecentWidgetBtn->setEnabled(false);
    syncAfterHomeChange();
  });
  connect(downloadsWidgetCheck, &QCheckBox::toggled, this,
          [updateMasterWidgetToggle, syncAfterHomeChange](bool checked) {
    QSettings s;
    s.setValue(QStringLiteral("ui_gecko/browser/showDownloadsCard"), checked);
    s.setValue(QStringLiteral("ui_gecko/browser/cards"), checked);
    s.sync();
    updateMasterWidgetToggle();
    syncAfterHomeChange();
  });
  connect(sleepingWidgetCheck, &QCheckBox::toggled, this,
          [geckoNewTabPrefix, updateMasterWidgetToggle, syncAfterHomeChange](bool checked) {
    QSettings s;
    s.setValue(geckoNewTabPrefix + QStringLiteral("showSleepingWidget"), checked);
    s.sync();
    updateMasterWidgetToggle();
    syncAfterHomeChange();
  });
  connect(widgetSizeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [geckoNewTabPrefix, widgetSizeCombo, syncAfterHomeChange](int) {
    const QString sz = widgetSizeCombo->currentData().toString();
    if (sz.isEmpty()) return;
    QSettings s;
    s.setValue(geckoNewTabPrefix + QStringLiteral("widgetSize"), sz);
    s.sync();
    syncAfterHomeChange();
  });
  connect(widgetPosCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [geckoNewTabPrefix, widgetPosCombo, syncAfterHomeChange](int) {
    const QString pos = widgetPosCombo->currentData().toString();
    if (pos.isEmpty()) return;
    QSettings s;
    s.setValue(geckoNewTabPrefix + QStringLiteral("widgetPosition"), pos);
    s.sync();
    syncAfterHomeChange();
  });

  connect(customizeBgBtn, &QPushButton::clicked, this, [this, bgStatusLabel, syncAfterHomeChange] {
    auto *store = (profileService_ && !profileService_->isPrivate())
        ? profileService_->newTabBackgroundStore() : nullptr;
    if (!store) return;
    const QString path = QFileDialog::getOpenFileName(
        this, I18n::text(QStringLiteral("newtab.choose_background")),
        QStandardPaths::writableLocation(QStandardPaths::PicturesLocation),
        I18n::text(QStringLiteral("newtab.image_filter")));
    if (path.isEmpty()) return;
    const auto imported = store->importImage(path);
    if (imported.ok()) {
      QSettings s;
      s.setValue(QStringLiteral("ui_gecko/browser/backgroundSource"), QStringLiteral("custom"));
      s.setValue(QStringLiteral("ui_gecko/browser/backgroundVisible"), true);
      s.setValue(QStringLiteral("ui_gecko/browser/geckoNewTab/theme"), QStringLiteral("flow"));
      s.setValue(QStringLiteral("ui_gecko/browser/backgroundPreferenceSet"), true);
      s.sync();
      bgStatusLabel->setText(I18n::text(QStringLiteral("newtab.background_applied")));
      bgStatusLabel->show();
      syncAfterHomeChange();
    } else {
      bgStatusLabel->setText(imported.message);
      bgStatusLabel->show();
    }
  });

  connect(openCustomizerBtn, &QPushButton::clicked, this, [this] {
    if (hooks_.openNewTabCustomizer) {
      hooks_.openNewTabCustomizer();
    } else {
      emit navigateRequested(defaultHomeUrl());
    }
  });

  languageRefreshers_.push_back(
      [sectionGuard, populateTargetCombo, populateRowsCombo, populateWidgetSizeCombo,
       populateWidgetPosCombo, newWinCombo, newTabCombo, shortcutRowsCombo,
       widgetSizeCombo, widgetPosCombo, newWinUrlEdit, newTabUrlEdit,
       applyDefaultStatusUi, lastDefaultStatus] {
        if (!sectionGuard) return;
        populateTargetCombo(newWinCombo);
        populateTargetCombo(newTabCombo);
        populateRowsCombo(shortcutRowsCombo);
        populateWidgetSizeCombo(widgetSizeCombo);
        populateWidgetPosCombo(widgetPosCombo);
        newWinUrlEdit->setPlaceholderText(I18n::text(QStringLiteral("settings.home.custom_url_placeholder")));
        newTabUrlEdit->setPlaceholderText(I18n::text(QStringLiteral("settings.home.custom_url_placeholder")));
        if (*lastDefaultStatus >= 0) {
          applyDefaultStatusUi(static_cast<dalinira::core::DefaultBrowserStatus>(*lastDefaultStatus));
        }
      });

  return page;
}

QWidget *SettingsPage::createAppearanceSection() {
  Section section = makeSection(I18n::text(QStringLiteral("settings.category.appearance")), I18n::text(QStringLiteral("settings.appearance.description")));

  auto *themeCard = makeCard(section.page, I18n::text(QStringLiteral("settings.appearance.theme")));
  auto *themeContainer = new QWidget(themeCard);
  auto *themeOuter = new QHBoxLayout(themeContainer);
  themeOuter->setContentsMargins(18, 14, 18, 14);
  // One segmented switch (light | dark | device); a click applies at once.
  auto *themeSwitch = new QFrame(themeContainer);
  themeSwitch->setObjectName(QStringLiteral("settings-theme-switch"));
  auto *themeLayout = new QHBoxLayout(themeSwitch);
  themeLayout->setContentsMargins(4, 4, 4, 4);
  themeLayout->setSpacing(4);
  themeOuter->addWidget(themeSwitch, 1);
  auto *themeGroup = new QButtonGroup(themeContainer);
  themeGroup->setExclusive(true);
  const QString currentTheme = dalinira::layout::appearanceThemeToString(
      dalinira::layout::currentAppearanceTheme());
  struct ThemeOption { QString id; QString label; QString icon; };
  const std::array<ThemeOption, 3> themes{{
      {QStringLiteral("light"), I18n::text(QStringLiteral("settings.appearance.theme_light")), QStringLiteral(":/browser-icons/sun.svg")},
      {QStringLiteral("dark"), I18n::text(QStringLiteral("settings.appearance.theme_dark")), QStringLiteral(":/browser-icons/moon.svg")},
      {QStringLiteral("system"), I18n::text(QStringLiteral("settings.appearance.theme_system")), QStringLiteral(":/browser-icons/laptop.svg")}}};
  for (int i = 0; i < static_cast<int>(themes.size()); ++i) {
    auto *option = new QToolButton(themeSwitch);
    option->setObjectName(QStringLiteral("settings-theme-%1").arg(themes[i].id));
    option->setText(themes[i].label);
    option->setAccessibleName(themes[i].label);
    option->setIcon(dalinira::settings::twoToneIcon(themes[i].icon, QColor(QStringLiteral("#7f93a8")), QColor(QStringLiteral("#0b1620"))));
    option->setIconSize(QSize(16, 16));
    option->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    option->setCheckable(true);
    option->setChecked(themes[i].id == currentTheme);
    option->setCursor(Qt::PointingHandCursor);
    option->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    themeGroup->addButton(option, i);
    themeLayout->addWidget(option, 1);
  }
  connect(themeGroup, &QButtonGroup::idClicked, this, [this, themes](int index) {
    if (index < 0 || index >= static_cast<int>(themes.size())) return;
    const QString id = themes[index].id;
    const auto theme = dalinira::layout::appearanceThemeFromString(id);
    dalinira::layout::setPersistedAppearanceTheme(theme);
    dalinira::layout::applyApplicationTheme(qobject_cast<QApplication *>(qApp), theme);
    dalinira::theme::applyActiveThemeToApplicationPalette(qobject_cast<QApplication *>(qApp));
    refreshAppearance();
    if (hooks_.setTheme) hooks_.setTheme(id);
  });
  addRow(themeCard, themeContainer);
  section.layout->addWidget(themeCard);

  // --------------------------------------------------------------------------
  // Card 1: SEKME GÖRÜNÜMÜ VE TARZLARI (Tab Styles)
  // --------------------------------------------------------------------------
  auto *tabStyleCard = makeCard(section.page, I18n::text(QStringLiteral("settings.appearance.tab_style_card")));
  auto *tabStyleContainer = new QWidget(tabStyleCard);
  tabStyleContainer->setObjectName(QStringLiteral("settings-tab-style-container"));
  auto *tabStyleLayout = new QVBoxLayout(tabStyleContainer);
  tabStyleLayout->setContentsMargins(18, 14, 18, 14);
  tabStyleLayout->setSpacing(10);

  struct TabStyleInfo {
    QString id;
    QString title;
    QString badge;
    QString description;
  };

  const std::vector<TabStyleInfo> tabStyles = {
    { QStringLiteral("chrome_curved"),
      I18n::text(QStringLiteral("common.standard")),
      I18n::text(QStringLiteral("common.default")),
      I18n::text(QStringLiteral("settings.appearance.tab_style_standard_desc")) },
    { QStringLiteral("floating_pill"),
      I18n::text(QStringLiteral("settings.appearance.tab_style_pill")),
      QString(),
      I18n::text(QStringLiteral("settings.appearance.tab_style_pill_desc")) }
  };

  const QString currentStyleStr = dalinira::desktop_tabs::tabStylePreferenceValue(
      dalinira::desktop_tabs::tabStyleFromPreference(
          dalinira::ui_profile::getVisualValue(QStringLiteral("browser/tabStyle"),
                                               QStringLiteral("chrome_curved")).toString()));

  QVector<QFrame *> styleFrameWidgets;
  QVector<QRadioButton *> styleRadioButtons;
  auto *styleBtnGroup = new QButtonGroup(tabStyleContainer);
  // One row of compact cards, each with its tab's shape.
  auto *styleGrid = new QGridLayout;
  styleGrid->setHorizontalSpacing(12);
  styleGrid->setVerticalSpacing(12);
  for (size_t i = 0; i < tabStyles.size(); ++i) {
    const auto &info = tabStyles[i];
    auto *radio = new QRadioButton;
    radio->setObjectName(QStringLiteral("settings-tab-style-%1").arg(info.id));
    auto *preview = new dalinira::settings::AppearancePreview(dalinira::desktop_tabs::tabStyleFromPreference(info.id));
    auto *frame = previewCard(tabStyleContainer, preview, info.title, info.badge, info.description, radio,
                              info.id == currentStyleStr);
    styleBtnGroup->addButton(radio, static_cast<int>(i));
    styleRadioButtons.push_back(radio);
    styleGrid->addWidget(frame, 0, static_cast<int>(i));
    styleFrameWidgets.push_back(frame);
  }
  for (int column = 0; column < static_cast<int>(tabStyles.size()); ++column) styleGrid->setColumnStretch(column, 1);
  tabStyleLayout->addLayout(styleGrid);

  auto updateTabStyleSelection = [this, tabStyles, styleFrameWidgets, styleRadioButtons](int index) {
    if (index < 0 || index >= static_cast<int>(tabStyles.size())) return;
    const QString selectedId = tabStyles[index].id;
    for (int i = 0; i < static_cast<int>(styleFrameWidgets.size()); ++i) {
      const bool isSelected = (i == index);
      styleFrameWidgets[i]->setProperty("selected", isSelected);
      styleFrameWidgets[i]->style()->unpolish(styleFrameWidgets[i]);
      styleFrameWidgets[i]->style()->polish(styleFrameWidgets[i]);
      if (styleRadioButtons[i]->isChecked() != isSelected) {
        styleRadioButtons[i]->setChecked(isSelected);
      }
    }
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/tabStyle"), selectedId);
    if (hooks_.refreshTabStyle) hooks_.refreshTabStyle();
  };

  connect(styleBtnGroup, &QButtonGroup::idClicked, this, updateTabStyleSelection);

  addRow(tabStyleCard, tabStyleContainer);
  section.layout->addWidget(tabStyleCard);

  // --------------------------------------------------------------------------
  // Card: TARAYICI DÜZENİ VE PANELLER (Browser Layout & Panels)
  // --------------------------------------------------------------------------
  auto *layoutCard = makeCard(section.page, I18n::text(QStringLiteral("settings.appearance.layout_card")));
  auto *layoutContainer = new QWidget(layoutCard);
  layoutContainer->setObjectName(QStringLiteral("settings-layout-container"));
  auto *layoutVBox = new QVBoxLayout(layoutContainer);
  layoutVBox->setContentsMargins(18, 14, 18, 14);
  layoutVBox->setSpacing(10);

  struct LayoutOptionInfo {
    QString id;
    QString title;
    QString badge;
    QString description;
  };

  const std::vector<LayoutOptionInfo> layoutOptions = {
    { QStringLiteral("classic"),
      I18n::text(QStringLiteral("onboarding.layout_classic_name")),
      I18n::text(QStringLiteral("onboarding.layout_classic_badge")),
      I18n::text(QStringLiteral("onboarding.layout_classic_desc")) },
    { QStringLiteral("left_panel"),
      I18n::text(QStringLiteral("onboarding.layout_left_name")),
      I18n::text(QStringLiteral("onboarding.layout_left_badge")),
      I18n::text(QStringLiteral("onboarding.layout_left_desc")) },
    { QStringLiteral("right_panel"),
      I18n::text(QStringLiteral("onboarding.layout_right_name")),
      I18n::text(QStringLiteral("onboarding.layout_right_badge")),
      I18n::text(QStringLiteral("onboarding.layout_right_desc")) },
    { QStringLiteral("floating_panel"),
      I18n::text(QStringLiteral("onboarding.layout_floating_name")),
      I18n::text(QStringLiteral("onboarding.layout_floating_badge")),
      I18n::text(QStringLiteral("onboarding.layout_floating_desc")) }
  };

  const QString currentLayoutStr = selectedLayoutId();

  QVector<QFrame *> layoutFrameWidgets;
  QVector<QRadioButton *> layoutRadioButtons;
  auto *layoutBtnGroup = new QButtonGroup(layoutContainer);
  // One row of compact cards, each with a small window sketch.
  auto *layoutGrid = new QGridLayout;
  layoutGrid->setHorizontalSpacing(12);
  layoutGrid->setVerticalSpacing(12);
  for (size_t i = 0; i < layoutOptions.size(); ++i) {
    const auto &info = layoutOptions[i];
    auto *radio = new QRadioButton;
    radio->setObjectName(QStringLiteral("settings-layout-%1").arg(info.id));
    auto *frame = previewCard(layoutContainer, new dalinira::settings::AppearancePreview(info.id), info.title, info.badge,
                              info.description, radio, info.id == currentLayoutStr);
    layoutBtnGroup->addButton(radio, static_cast<int>(i));
    layoutRadioButtons.push_back(radio);
    layoutGrid->addWidget(frame, 0, static_cast<int>(i));
    layoutFrameWidgets.push_back(frame);
  }
  for (int column = 0; column < static_cast<int>(layoutOptions.size()); ++column) layoutGrid->setColumnStretch(column, 1);
  layoutVBox->addLayout(layoutGrid);

  // Auto-hide side tabs (Zen-style): the docked side layouts only.
  auto *autoHide = new QCheckBox(layoutContainer);
  autoHide->setObjectName(QStringLiteral("settings-side-panel-auto-hide"));
  autoHide->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.side_tabs_auto_hide")));
  autoHide->setAccessibleDescription(I18n::text(QStringLiteral("settings.appearance.side_tabs_auto_hide_desc")));
  autoHide->setChecked(dalinira::layout::sidePanelAutoHideEnabled(dalinira::layout::layoutModeFromString(selectedLayoutId())));
  const auto sideLayout = [](const QString &id) { return id != QLatin1String("classic"); };
  autoHide->setEnabled(sideLayout(currentLayoutStr));
  connect(autoHide, &QCheckBox::toggled, this, [this](bool enabled) {
    if (hooks_.setSidePanelAutoHide) hooks_.setSidePanelAutoHide(enabled);
    else dalinira::layout::setSidePanelAutoHideEnabled(enabled);
  });
  QWidget *autoHideRow = settingRow(layoutContainer, I18n::text(QStringLiteral("settings.appearance.side_tabs_auto_hide")),
                                    I18n::text(QStringLiteral("settings.appearance.side_tabs_auto_hide_desc")), autoHide);
  if (autoHideRow->layout()) autoHideRow->layout()->setContentsMargins(4, 8, 4, 0);
  layoutVBox->addWidget(autoHideRow);

  auto updateLayoutSelection = [this, layoutOptions, layoutFrameWidgets, layoutRadioButtons, autoHide, sideLayout](int index) {
    if (index < 0 || index >= static_cast<int>(layoutOptions.size())) return;
    const QString selectedId = layoutOptions[index].id;
    for (int i = 0; i < static_cast<int>(layoutFrameWidgets.size()); ++i) {
      const bool isSelected = (i == index);
      layoutFrameWidgets[i]->setProperty("selected", isSelected);
      layoutFrameWidgets[i]->style()->unpolish(layoutFrameWidgets[i]);
      layoutFrameWidgets[i]->style()->polish(layoutFrameWidgets[i]);
      if (layoutRadioButtons[i]->isChecked() != isSelected) {
        layoutRadioButtons[i]->setChecked(isSelected);
      }
    }
    if (selectedId == QLatin1String("floating_panel")) {
      if (hooks_.setSidePanelAutoHide) hooks_.setSidePanelAutoHide(true);
      else dalinira::layout::setSidePanelAutoHideEnabled(true);
    }
    dalinira::layout::setPersistedLayoutMode(dalinira::layout::layoutModeFromString(selectedId));
    // Every layout-card selection re-applies that layout's bookmarks bar
    // default and persists it (Classic: New Tab Only; others: Always Hide).
    dalinira::layout::setPersistedBookmarkBarMode(selectedId == QLatin1String("classic")
        ? dalinira::layout::BookmarkBarMode::NewTabOnly : dalinira::layout::BookmarkBarMode::Never);
    autoHide->setEnabled(sideLayout(selectedId));
    {
      const QSignalBlocker blocker(autoHide);
      autoHide->setChecked(dalinira::layout::sidePanelAutoHideEnabled(dalinira::layout::layoutModeFromString(selectedId)));
    }
    if (hooks_.setLayoutMode) hooks_.setLayoutMode(selectedId);
    syncLayoutSelection();
    syncBookmarkBarControls();
  };

  connect(layoutBtnGroup, &QButtonGroup::idClicked, this, updateLayoutSelection);

  addRow(layoutCard, layoutContainer);
  section.layout->addWidget(layoutCard);

  // --------------------------------------------------------------------------
  // Card: BOOKMARKS BAR (one preference, browser/bookmarkBarVisibility; the
  // Bookmarks section shows the same choice)
  // --------------------------------------------------------------------------
  {
    using dalinira::layout::BookmarkBarMode;
    auto *barCard = makeCard(section.page, I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_card")));
    auto *barContainer = new QWidget(barCard);
    barContainer->setObjectName(QStringLiteral("settings-bookmark-bar-container"));
    auto *barVBox = new QVBoxLayout(barContainer);
    barVBox->setContentsMargins(18, 14, 18, 14);
    barVBox->setSpacing(10);

    struct BarModeInfo {
      BookmarkBarMode mode;
      QString title;
      QString description;
    };
    const std::vector<BarModeInfo> barModes = {
      { BookmarkBarMode::AlwaysShow,
        I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_always")),
        I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_always_desc")) },
      { BookmarkBarMode::NewTabOnly,
        I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_new_tab")),
        I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_new_tab_desc")) },
      { BookmarkBarMode::AutoHideFloating,
        I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_floating")),
        I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_floating_desc")) },
      { BookmarkBarMode::Never,
        I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_never")),
        I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_never_desc")) }
    };
    const BookmarkBarMode currentBarMode = dalinira::layout::currentBookmarkBarMode(dalinira::layout::layoutModeFromString(selectedLayoutId()));

    QVector<QFrame *> barFrames;
    QVector<QRadioButton *> barRadios;
    QVector<QLabel *> barBadges;
    auto *barGroup = new QButtonGroup(barContainer);
    for (size_t i = 0; i < barModes.size(); ++i) {
      const auto &info = barModes[i];
      auto *frame = new ClickableFrame(barContainer);
      frame->setObjectName(QStringLiteral("settings-mode-card"));
      const bool isSelected = info.mode == currentBarMode;
      frame->setProperty("selected", isSelected);
      frame->setCursor(Qt::PointingHandCursor);

      auto *fLayout = new QHBoxLayout(frame);
      fLayout->setContentsMargins(16, 12, 16, 12);
      fLayout->setSpacing(12);

      auto *radio = new QRadioButton(frame);
      radio->setChecked(isSelected);
      radio->setAccessibleName(info.title);
      radio->setAccessibleDescription(info.description);
      radio->setObjectName(QStringLiteral("settings-bookmark-bar-mode-%1").arg(dalinira::layout::bookmarkBarModeToString(info.mode)));
      barGroup->addButton(radio, static_cast<int>(i));
      barRadios.push_back(radio);
      frame->clicked = [radio] { radio->click(); };

      auto *textBox = new QWidget(frame);
      auto *tLayout = new QVBoxLayout(textBox);
      tLayout->setContentsMargins(0, 0, 0, 0);
      tLayout->setSpacing(2);
      auto *titleRow = new QWidget(textBox);
      auto *trLayout = new QHBoxLayout(titleRow);
      trLayout->setContentsMargins(0, 0, 0, 0);
      trLayout->setSpacing(8);
      auto *titleLabel = new QLabel(info.title, titleRow);
      titleLabel->setObjectName(QStringLiteral("settings-mode-title"));
      trLayout->addWidget(titleLabel);
      auto *badgeLabel = new QLabel(I18n::text(QStringLiteral("common.default")), titleRow);
      badgeLabel->setObjectName(QStringLiteral("settings-mode-badge"));
      badgeLabel->setVisible(!dalinira::layout::hasExplicitBookmarkBarMode() && isSelected);
      barBadges.push_back(badgeLabel);
      trLayout->addWidget(badgeLabel);
      trLayout->addStretch(1);
      auto *descLabel = new QLabel(info.description, textBox);
      descLabel->setObjectName(QStringLiteral("settings-mode-desc"));
      descLabel->setWordWrap(true);
      tLayout->addWidget(titleRow);
      tLayout->addWidget(descLabel);

      fLayout->addWidget(radio, 0, Qt::AlignVCenter);
      fLayout->addWidget(textBox, 1, Qt::AlignVCenter);
      barVBox->addWidget(frame);
      barFrames.push_back(frame);
    }

    // Floating mode only: shown while it is selected.
    using dalinira::layout::FloatingBookmarkBarOptions;
    const FloatingBookmarkBarOptions storedOptions = dalinira::layout::currentFloatingBookmarkBarOptions();
    auto *floatingOptions = new QWidget(barContainer);
    floatingOptions->setObjectName(QStringLiteral("settings-bookmark-bar-floating-options"));
    auto *optionsLayout = new QVBoxLayout(floatingOptions);
    optionsLayout->setContentsMargins(0, 0, 0, 0);
    optionsLayout->setSpacing(0);
    const QString msSuffix = I18n::text(QStringLiteral("settings.appearance.milliseconds_suffix"));

    auto *revealSpin = new QSpinBox(floatingOptions);
    revealSpin->setObjectName(QStringLiteral("settings-bookmark-bar-reveal-delay"));
    revealSpin->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_reveal_delay")));
    revealSpin->setRange(0, FloatingBookmarkBarOptions::kMaxRevealDelayMs);
    revealSpin->setSingleStep(50);
    revealSpin->setSuffix(msSuffix);
    revealSpin->setValue(storedOptions.revealDelayMs);
    auto *hideSpin = new QSpinBox(floatingOptions);
    hideSpin->setObjectName(QStringLiteral("settings-bookmark-bar-hide-delay"));
    hideSpin->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_hide_delay")));
    hideSpin->setRange(FloatingBookmarkBarOptions::kMinHideDelayMs, FloatingBookmarkBarOptions::kMaxHideDelayMs);
    hideSpin->setSingleStep(100);
    hideSpin->setSuffix(msSuffix);
    hideSpin->setValue(storedOptions.hideDelayMs);
    auto *animate = new QCheckBox(floatingOptions);
    animate->setObjectName(QStringLiteral("settings-bookmark-bar-animation"));
    animate->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_animation")));
    animate->setChecked(storedOptions.animated);

    const auto addOptionRow = [floatingOptions, optionsLayout](const QString &titleKey, const QString &descKey, QWidget *control) {
      QWidget *row = settingRow(floatingOptions, I18n::text(titleKey), I18n::text(descKey), control);
      if (row->layout()) row->layout()->setContentsMargins(4, 8, 4, 0);
      optionsLayout->addWidget(row);
    };
    addOptionRow(QStringLiteral("settings.appearance.bookmarks_bar_reveal_delay"),
                 QStringLiteral("settings.appearance.bookmarks_bar_reveal_delay_desc"), revealSpin);
    addOptionRow(QStringLiteral("settings.appearance.bookmarks_bar_hide_delay"),
                 QStringLiteral("settings.appearance.bookmarks_bar_hide_delay_desc"), hideSpin);
    addOptionRow(QStringLiteral("settings.appearance.bookmarks_bar_animation"),
                 QStringLiteral("settings.appearance.bookmarks_bar_animation_desc"), animate);
    floatingOptions->setVisible(currentBarMode == BookmarkBarMode::AutoHideFloating);
    barVBox->addWidget(floatingOptions);

    const QPointer<QWidget> guard(barContainer);
    const auto syncBar = [this, guard, barModes, barFrames, barRadios, barBadges, floatingOptions, revealSpin, hideSpin, animate] {
      if (!guard) return;
      const BookmarkBarMode mode = dalinira::layout::currentBookmarkBarMode(dalinira::layout::layoutModeFromString(selectedLayoutId()));
      for (int i = 0; i < static_cast<int>(barFrames.size()); ++i) {
        const bool isSelected = barModes[i].mode == mode;
        barBadges[i]->setVisible(!dalinira::layout::hasExplicitBookmarkBarMode() && isSelected);
        if (barFrames[i]->property("selected").toBool() != isSelected) {
          barFrames[i]->setProperty("selected", isSelected);
          barFrames[i]->style()->unpolish(barFrames[i]);
          barFrames[i]->style()->polish(barFrames[i]);
        }
        const QSignalBlocker blocker(barRadios[i]);
        barRadios[i]->setChecked(isSelected);
      }
      floatingOptions->setVisible(mode == BookmarkBarMode::AutoHideFloating);
      const FloatingBookmarkBarOptions options = dalinira::layout::currentFloatingBookmarkBarOptions();
      const QSignalBlocker revealBlocker(revealSpin);
      const QSignalBlocker hideBlocker(hideSpin);
      const QSignalBlocker animateBlocker(animate);
      revealSpin->setValue(options.revealDelayMs);
      hideSpin->setValue(options.hideDelayMs);
      animate->setChecked(options.animated);
    };
    bookmarkBarSyncers_.push_back(syncBar);

    connect(barGroup, &QButtonGroup::idClicked, this, [this, barModes](int index) {
      if (index < 0 || index >= static_cast<int>(barModes.size())) return;
      dalinira::layout::setPersistedBookmarkBarMode(barModes[index].mode);
      if (hooks_.refreshBookmarkBarVisibility) hooks_.refreshBookmarkBarVisibility();
      else syncBookmarkBarControls();
    });
    const auto saveFloatingOptions = [this, revealSpin, hideSpin, animate] {
      FloatingBookmarkBarOptions options;
      options.revealDelayMs = revealSpin->value();
      options.hideDelayMs = hideSpin->value();
      options.animated = animate->isChecked();
      dalinira::layout::setPersistedFloatingBookmarkBarOptions(options);
      if (hooks_.refreshBookmarkBarVisibility) hooks_.refreshBookmarkBarVisibility();
    };
    connect(revealSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [saveFloatingOptions](int) { saveFloatingOptions(); });
    connect(hideSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [saveFloatingOptions](int) { saveFloatingOptions(); });
    connect(animate, &QCheckBox::toggled, this, [saveFloatingOptions](bool) { saveFloatingOptions(); });

    addRow(barCard, barContainer);
    section.layout->addWidget(barCard);
  }

  // --------------------------------------------------------------------------
  // Card 2: YENİ SEKME (New Tab)
  // --------------------------------------------------------------------------
  auto *card = makeCard(section.page, I18n::text(QStringLiteral("settings.appearance.new_tab_card")));
  auto *frequent = new QCheckBox(card); frequent->setObjectName(QStringLiteral("settings-frequent-sites")); frequent->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.show_frequent_sites")));
  frequent->setChecked(dalinira::ui_profile::getVisualValue(QStringLiteral("browser/showFrequentSites"), true).toBool());
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.appearance.show_frequent_sites")), I18n::text(QStringLiteral("settings.appearance.show_frequent_sites_desc")), frequent, BrowserIcon::Content, true));
  auto *source = new QComboBox(card);
  source->setObjectName(QStringLiteral("settings-top-sites-source"));
  source->setAccessibleName(I18n::text(QStringLiteral("newtab.top_sites_source")));
  source->addItem(I18n::text(QStringLiteral("newtab.source_frequent")), QStringLiteral("frequent"));
  source->addItem(I18n::text(QStringLiteral("newtab.source_custom")), QStringLiteral("custom"));
  source->addItem(I18n::text(QStringLiteral("newtab.source_bookmarks")), QStringLiteral("bookmarks"));
  source->setCurrentIndex(source->findData(dalinira::newtab::shortcuts::source()));
  addRow(card, settingRow(card, I18n::text(QStringLiteral("newtab.top_sites_source")), I18n::text(QStringLiteral("settings.appearance.top_sites_source_desc")), source));
  QSlider *panel = nullptr; QLabel *panelValue = nullptr;
  QWidget *panelControl = sliderControl(&panel, &panelValue, std::clamp(dalinira::ui_profile::getVisualValue(QStringLiteral("browser/frequentSitesPanelOpacity"), 72).toInt(), 0, 100), card);
  panel->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.panel_opacity")));
  panel->setObjectName(QStringLiteral("settings-frequent-panel-opacity"));
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.appearance.panel_opacity")), I18n::text(QStringLiteral("settings.appearance.panel_opacity_desc")), panelControl));
  QSlider *icons = nullptr; QLabel *iconValue = nullptr;
  QWidget *iconControl = sliderControl(&icons, &iconValue, std::clamp(dalinira::ui_profile::getVisualValue(QStringLiteral("browser/frequentSitesIconOpacity"), 82).toInt(), 0, 100), card);
  icons->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.icon_opacity")));
  icons->setObjectName(QStringLiteral("settings-frequent-icon-opacity"));
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.appearance.icon_opacity")), I18n::text(QStringLiteral("settings.appearance.icon_opacity_desc")), iconControl));
  auto *restore = new QPushButton(I18n::text(QStringLiteral("common.restore")), card); restore->setObjectName(QStringLiteral("settings-restore-frequent-sites")); restore->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.restore_removed_sites_accessible")));
  restore->setEnabled(!hiddenFrequentSitesOfEngine(profileService_).isEmpty());
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.appearance.removed_sites")), I18n::text(QStringLiteral("settings.appearance.removed_sites_desc")), restore, BrowserIcon::Reset, true));

  const NewTabCardSettings storedCards = storedNewTabCardSettings();
  const bool showDownloadsVal = storedCards.showDownloads;
  auto *showDownloads = new QCheckBox(card);
  showDownloads->setObjectName(QStringLiteral("settings-show-downloads-card"));
  showDownloads->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.show_downloads_card")));
  showDownloads->setChecked(showDownloadsVal);
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.appearance.show_downloads_card")), I18n::text(QStringLiteral("settings.appearance.show_downloads_card_desc")), showDownloads, BrowserIcon::Download, true));

  auto *reset = new QPushButton(I18n::text(QStringLiteral("common.reset")), card); reset->setProperty("danger", true); reset->setAccessibleName(I18n::text(QStringLiteral("settings.appearance.reset_new_tab_accessible")));
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.appearance.reset_new_tab")), I18n::text(QStringLiteral("settings.appearance.reset_new_tab_desc")), reset));
  section.layout->addWidget(card); section.layout->addStretch();
  const auto save = [this, frequent, source, panel, icons, showDownloads] {
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/topSitesSource"), source->currentData().toString());
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/showFrequentSites"), frequent->isChecked());
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/frequentSitesPanelOpacity"), panel->value());
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/frequentSitesIconOpacity"), icons->value());
    storeNewTabCardSettings({showDownloads->isChecked()});
    if (hooks_.syncNewTabs) hooks_.syncNewTabs();
  };
  connect(panel, &QSlider::valueChanged, panelValue, [panelValue](int value) { panelValue->setText(QStringLiteral("%1%").arg(value)); });
  connect(icons, &QSlider::valueChanged, iconValue, [iconValue](int value) { iconValue->setText(QStringLiteral("%1%").arg(value)); });
  connect(source, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [save](int) { save(); });
  connect(frequent, &QCheckBox::toggled, this, [save](bool) { save(); });
  // Every change is saved (drag, click on the track, keys, wheel), once the
  // value rests: a drag does not write and resync the New Tabs on each step.
  auto *sliderSave = new QTimer(this);
  sliderSave->setSingleShot(true);
  sliderSave->setInterval(200);
  connect(sliderSave, &QTimer::timeout, this, save);
  connect(panel, &QSlider::valueChanged, sliderSave, qOverload<>(&QTimer::start));
  connect(icons, &QSlider::valueChanged, sliderSave, qOverload<>(&QTimer::start));
  connect(showDownloads, &QCheckBox::toggled, this, [save](bool) { save(); });
  connect(restore, &QPushButton::clicked, this, [this, restore] {
    dalinira::ui_profile::removeVisualValue(QStringLiteral("browser/hiddenFrequentSites"));
    // The engine's own list, as the New Tab's "Restore" uses.
    if (profileService_)
      profileService_->restoreHiddenFrequentSites(dalinira::engine::engineKey(dalinira::engine::EngineBackend::selectedEngineType()));
    restore->setEnabled(false);
    if (hooks_.syncNewTabs) hooks_.syncNewTabs();
  });
  const auto resetAppearance = [this, save, frequent, source, panel, icons, restore, showDownloads, updateTabStyleSelection] {
    dalinira::ui_profile::removeVisualValue(QStringLiteral("browser/hiddenFrequentSites"));
    if (profileService_)
      profileService_->restoreHiddenFrequentSites(dalinira::engine::engineKey(dalinira::engine::EngineBackend::selectedEngineType()));
    source->setCurrentIndex(0);
    frequent->setChecked(true);
    panel->setValue(72);
    icons->setValue(82);
    restore->setEnabled(false);
    showDownloads->setChecked(true);
    save();
    updateTabStyleSelection(0);
  };
  connect(reset, &QPushButton::clicked, this, resetAppearance); connect(this, &SettingsPage::appearanceResetRequested, this, resetAppearance);
  return section.page;
}


QWidget *SettingsPage::createSearchSection() {
  Section section = makeSection(I18n::text(QStringLiteral("settings.category.search")), I18n::text(QStringLiteral("settings.search.description")));
  auto *card = makeCard(section.page, I18n::text(QStringLiteral("settings.search.card")));
  auto *engine = new QComboBox(card);
  engine->setObjectName(QStringLiteral("settings-search-engine"));
  engine->setAccessibleName(I18n::text(QStringLiteral("settings.search.default_engine")));
  engine->setIconSize(QSize(18, 18));
  const auto &builtIns = dalinira::core::searchEngineDefinitions();
  const int builtInCount = static_cast<int>(builtIns.size());
  for (const auto &def : builtIns) {
    const QString id = QString::fromLatin1(def.id);
    engine->addItem(BrowserIcons::searchEngineIcon(id), id);
  }
  const auto resolveCustomIcon = [this](const QString &urlTemplate) -> QIcon {
    if (profileService_) {
      const QUrl origin = searchEngineOriginUrl(urlTemplate);
      if (origin.isValid()) {
        const QIcon cached = cachedNewTabFavicon(profileService_, origin);
        if (!cached.isNull()) return cached;
        const QIcon preset = platformPresetFavicon(origin);
        if (!preset.isNull()) return preset;
      }
    }
    return BrowserIcons::icon(BrowserIcon::Search);
  };
  if (profileService_) {
    for (const auto &custom : profileService_->customSearchEngines()) {
      engine->addItem(resolveCustomIcon(custom.urlTemplate), custom.name);
    }
  }
  engine->setCurrentText(hooks_.searchEngine ? hooks_.searchEngine() : QStringLiteral("DuckDuckGo"));
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.search.default_engine")), I18n::text(QStringLiteral("settings.search.default_engine_desc")), engine, BrowserIcon::Search, true));
  auto *suggestions = new QCheckBox(card); suggestions->setObjectName(QStringLiteral("settings-search-suggestions")); suggestions->setAccessibleName(I18n::text(QStringLiteral("settings.search.enable_suggestions"))); suggestions->setChecked(profileService_ ? profileService_->searchSuggestions()->isEnabled() : QSettings().value(QStringLiteral("browser/searchSuggestionsEnabled"), false).toBool()); suggestions->setEnabled(!profileService_ || !profileService_->isPrivate());
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.search.suggestions")), I18n::text(QStringLiteral("settings.search.suggestions_desc")), suggestions));
  auto *clearSearches = new QPushButton(I18n::text(QStringLiteral("common.clear")), card); clearSearches->setProperty("danger", true); clearSearches->setAccessibleName(I18n::text(QStringLiteral("settings.search.clear_history_accessible"))); clearSearches->setEnabled(profileService_ != nullptr);
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.search.history")), I18n::text(QStringLiteral("settings.search.history_desc")), clearSearches, BrowserIcon::History, true));
  section.layout->addWidget(card);

  auto *customCard = makeCard(section.page, I18n::text(QStringLiteral("settings.search.custom_engines_card")));
  auto *customList = new QListWidget(customCard);
  customList->setObjectName(QStringLiteral("custom-search-engine-list"));
  customList->setIconSize(QSize(20, 20));
  customList->setMinimumHeight(120);
  auto *buttons = new QWidget(customCard);
  auto *buttonsLayout = new QHBoxLayout(buttons);
  buttonsLayout->setContentsMargins(0, 0, 0, 0);
  auto *addCustom = new QPushButton(I18n::text(QStringLiteral("common.add")), buttons);
  auto *editCustom = new QPushButton(I18n::text(QStringLiteral("common.edit")), buttons);
  auto *removeCustom = new QPushButton(I18n::text(QStringLiteral("common.delete")), buttons);
  buttonsLayout->addWidget(addCustom);
  buttonsLayout->addWidget(editCustom);
  buttonsLayout->addWidget(removeCustom);
  buttonsLayout->addStretch();
  auto *customBox = new QWidget(customCard);
  auto *customLayout = new QVBoxLayout(customBox);
  customLayout->setContentsMargins(18, 10, 18, 14);
  customLayout->addWidget(customList);
  customLayout->addWidget(buttons);
  addRow(customCard, customBox);
  section.layout->addWidget(customCard);
  section.layout->addStretch();

  const QPointer<QListWidget> customListPtr(customList);
  const QPointer<QComboBox> enginePtr(engine);
  const auto applyCustomEngineIcon = [this, customListPtr, enginePtr, resolveCustomIcon](const QString &name, const QString &urlTemplate) {
    if (!customListPtr || !enginePtr) return;
    const QIcon icon = resolveCustomIcon(urlTemplate);
    for (int i = 0; i < customListPtr->count(); ++i) {
      if (auto *item = customListPtr->item(i); item && item->data(Qt::UserRole).toString() == name) {
        item->setIcon(icon);
      }
    }
    const int comboIndex = enginePtr->findText(name);
    if (comboIndex >= 0) enginePtr->setItemIcon(comboIndex, icon);
    if (enginePtr->currentText() == name && hooks_.setSearchEngine) hooks_.setSearchEngine(name);
  };

  const auto refreshCustom = [this, customList, engine, builtInCount, resolveCustomIcon, applyCustomEngineIcon] {
    const QString selected = hooks_.searchEngine ? hooks_.searchEngine() : engine->currentText();
    const QString selectedCustom = customList->currentItem()
        ? customList->currentItem()->data(Qt::UserRole).toString()
        : QString{};
    {
      const QSignalBlocker blocker(engine);
      customList->clear();
      while (engine->count() > builtInCount) engine->removeItem(builtInCount);
      if (profileService_) {
        const bool allowNetworkFetch = QGuiApplication::platformName() != QLatin1String("offscreen");
        for (const auto &custom : profileService_->customSearchEngines()) {
          const QIcon icon = resolveCustomIcon(custom.urlTemplate);
          auto *item = new QListWidgetItem(icon, QStringLiteral("%1\n%2").arg(custom.name, custom.urlTemplate), customList);
          item->setData(Qt::UserRole, custom.name);
          item->setData(Qt::UserRole + 1, custom.urlTemplate);
          if (!selectedCustom.isEmpty() && custom.name == selectedCustom) customList->setCurrentItem(item);
          engine->addItem(icon, custom.name);
          const QUrl origin = searchEngineOriginUrl(custom.urlTemplate);
          if (allowNetworkFetch && origin.isValid() && cachedNewTabFavicon(profileService_, origin).isNull()) {
            const QString engineName = custom.name;
            const QString tmpl = custom.urlTemplate;
            requestSearchEngineFavicon(profileService_, origin, this, [applyCustomEngineIcon, engineName, tmpl] {
              applyCustomEngineIcon(engineName, tmpl);
            });
          }
        }
      }
      const int index = engine->findText(selected);
      engine->setCurrentIndex(index >= 0 ? index : 0);
    }
  };
  refreshCustom();

  const auto editEngine = [this, customList, refreshCustom](bool editing) {
    if (!profileService_) return;
    QListWidgetItem *selected = customList->currentItem();
    if (editing && !selected) return;
    const QString oldName = editing ? selected->data(Qt::UserRole).toString() : QString{};
    bool ok = false;
    const QString name = QInputDialog::getText(this, I18n::text(QStringLiteral("settings.search.custom_engine_title")),
        I18n::text(QStringLiteral("settings.search.name_label")), QLineEdit::Normal, oldName, &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    const QString oldTemplate = editing ? selected->data(Qt::UserRole + 1).toString() : QStringLiteral("https://example.com/search?q=%s");
    const QString urlTemplate = QInputDialog::getText(this, I18n::text(QStringLiteral("settings.search.custom_engine_title")),
        I18n::text(QStringLiteral("settings.search.url_label")), QLineEdit::Normal, oldTemplate, &ok).trimmed();
    if (!ok) return;
    if (!profileService_->saveCustomSearchEngine(name, urlTemplate, oldName)) {
      QMessageBox::warning(this, I18n::text(QStringLiteral("settings.search.invalid_engine_title")),
          I18n::text(QStringLiteral("settings.search.invalid_engine_message")));
      return;
    }
    refreshCustom();
    if (hooks_.syncNewTabs) hooks_.syncNewTabs();
  };
  connect(engine, &QComboBox::currentTextChanged, this, [this](const QString &value) { QSettings().setValue(QStringLiteral("browser/searchEngine"), value); if (hooks_.setSearchEngine) hooks_.setSearchEngine(value); });
  connect(suggestions, &QCheckBox::toggled, this, [this](bool value) { if (profileService_) profileService_->setSearchSuggestionsEnabled(value); else QSettings().setValue(QStringLiteral("browser/searchSuggestionsEnabled"), value); if (hooks_.syncNewTabs) hooks_.syncNewTabs(); });
  connect(clearSearches, &QPushButton::clicked, this, [this] { if (profileService_) profileService_->clearSearchHistory(); if (hooks_.syncNewTabs) hooks_.syncNewTabs(); });
  connect(addCustom, &QPushButton::clicked, this, [editEngine] { editEngine(false); });
  connect(editCustom, &QPushButton::clicked, this, [editEngine] { editEngine(true); });
  connect(removeCustom, &QPushButton::clicked, this, [this, customList, refreshCustom] {
    if (!profileService_ || !customList->currentItem()) return;
    profileService_->removeCustomSearchEngine(customList->currentItem()->data(Qt::UserRole).toString());
    refreshCustom();
    if (hooks_.syncNewTabs) hooks_.syncNewTabs();
  });
  return section.page;
}

QWidget *SettingsPage::createPasswordsSection() {
  Section section = makeSection(I18n::text(QStringLiteral("settings.category.passwords")),
                                I18n::text(QStringLiteral("settings.description.passwords")));
  auto *card = makeCard(section.page, I18n::text(QStringLiteral("settings.passwords.card")));

  auto *open = new QPushButton(I18n::text(QStringLiteral("settings.passwords.open_manager")), card);
  open->setObjectName(QStringLiteral("settings-primary-pill-btn"));
  open->setCursor(Qt::PointingHandCursor);
  auto *vaultRow = settingRow(card, I18n::text(QStringLiteral("settings.passwords.local_vault")),
                              I18n::text(QStringLiteral("settings.passwords.local_vault_desc")),
                              open, BrowserIcon::LangPassword, true);
  addRow(card, vaultRow);

  auto *autofillSwitch = new GlowToggleSwitch(card);
  autofillSwitch->setObjectName(QStringLiteral("settings-passwords-autofill"));
  autofillSwitch->setAccessibleName(I18n::text(QStringLiteral("lang_password.autofill_toggle")));
  autofillSwitch->setChecked(profileService_ ? profileService_->isPasswordAutofillEnabled() : true);
  autofillSwitch->setEnabled(profileService_ && !profileService_->isPrivate());
  addRow(card, settingRow(card, I18n::text(QStringLiteral("lang_password.autofill_toggle")),
                          I18n::text(QStringLiteral("lang_password.autofill_desc")),
                          autofillSwitch, BrowserIcon::Password, true));

  auto *statusValue = new QLabel(card);
  statusValue->setObjectName(QStringLiteral("settings-value"));
  addRow(card, settingRow(card, I18n::text(QStringLiteral("lang_password.vault_lock_card")),
                          I18n::text(QStringLiteral("lang_password.posture_local_only")),
                          statusValue, BrowserIcon::Settings, true));

  section.layout->addWidget(card);
  section.layout->addStretch();

  const auto syncPasswords = [this, autofillSwitch, statusValue] {
    if (!profileService_) return;
    {
      const QSignalBlocker blocker(autofillSwitch);
      autofillSwitch->setChecked(profileService_->isPasswordAutofillEnabled());
      autofillSwitch->setEnabled(!profileService_->isPrivate());
    }
    auto *vault = profileService_->credentialVault();
    if (profileService_->isPrivate()) {
      statusValue->setText(I18n::text(QStringLiteral("lang_password.vault_status_private")));
    } else if (!vault || !vault->exists()) {
      statusValue->setText(I18n::text(QStringLiteral("lang_password.vault_status_none")));
    } else if (vault->isLocked()) {
      statusValue->setText(I18n::text(QStringLiteral("lang_password.vault_status_locked")));
    } else {
      statusValue->setText(I18n::text(QStringLiteral("lang_password.vault_status_unlocked")));
    }
  };
  refreshPasswords_ = syncPasswords;
  syncPasswords();

  if (profileService_) {
    connect(autofillSwitch, &QCheckBox::toggled, profileService_, &BrowserProfileService::setPasswordAutofillEnabled);
    connect(profileService_, &BrowserProfileService::passwordAutofillChanged, this, syncPasswords);
    if (auto *vault = profileService_->credentialVault()) {
      connect(vault, &CredentialVaultManager::lockStateChanged, this, syncPasswords);
      connect(vault, &CredentialVaultManager::changed, this, syncPasswords);
    }
  }
  connect(open, &QPushButton::clicked, this, [this] { emit navigateRequested(QUrl(QStringLiteral("dalinira://lang-password"))); });
  return section.page;
}

QWidget *SettingsPage::createDownloadsSection() {
  Section section = makeSection(I18n::text(QStringLiteral("menu.downloads")), I18n::text(QStringLiteral("settings.downloads.description")));
  auto *card = makeCard(section.page, I18n::text(QStringLiteral("settings.downloads.preferences_card")));
  auto *folder = new QLineEdit(card); folder->setAccessibleName(I18n::text(QStringLiteral("settings.downloads.folder"))); folder->setReadOnly(true); folder->setMinimumWidth(190); folder->setMaximumWidth(360); folder->setText(profileService_->configuredDownloadDirectory()); folder->setPlaceholderText(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
  auto *choose = new QPushButton(I18n::text(QStringLiteral("common.change")), card); choose->setAccessibleName(I18n::text(QStringLiteral("settings.downloads.change_folder")));
  auto *folderControl = new QWidget(card); auto *folderLayout = new QHBoxLayout(folderControl); folderLayout->setContentsMargins(0,0,0,0); folderLayout->setSpacing(8); folderLayout->addWidget(folder, 1); folderLayout->addWidget(choose);
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.downloads.location")), I18n::text(QStringLiteral("settings.downloads.location_desc")), folderControl, BrowserIcon::Folder, true));
  auto *ask = new QCheckBox(card); ask->setAccessibleName(I18n::text(QStringLiteral("settings.downloads.ask_location"))); ask->setChecked(profileService_->asksDownloadLocation());
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.downloads.ask_location")), I18n::text(QStringLiteral("settings.downloads.ask_location_desc")), ask));
  section.layout->addWidget(card);
  auto *activity = makeCard(section.page, I18n::text(QStringLiteral("settings.downloads.session_card")));
  auto *list = new QListWidget(activity); list->setObjectName(QStringLiteral("settings-data-list")); list->setAccessibleName(I18n::text(QStringLiteral("settings.downloads.session_list"))); list->setMinimumHeight(180);
  auto *container = new QWidget(activity); auto *containerLayout = new QVBoxLayout(container); containerLayout->setContentsMargins(18, 10, 18, 8); containerLayout->addWidget(list);
  addRow(activity, container);
  auto *policy = new QLabel(I18n::text(QStringLiteral("settings.downloads.policy_notice")), activity); policy->setObjectName(QStringLiteral("settings-row-description")); policy->setWordWrap(true); policy->setContentsMargins(18, 0, 18, 14); cardLayout(activity)->addWidget(policy);
  section.layout->addWidget(activity); section.layout->addStretch();
  const auto refresh = [this, list] { list->clear(); for (const BrowserDownloadEntry &entry : profileService_->recentDownloads()) { auto *item = new QListWidgetItem(BrowserIcons::icon(BrowserIcon::Download), QStringLiteral("%1\n%2").arg(entry.fileName, I18n::retranslated(entry.state)), list); item->setToolTip(entry.path); item->setSizeHint(QSize(0, 52)); } if (!list->count()) { auto *item = new QListWidgetItem(I18n::text(QStringLiteral("settings.downloads.empty")), list); item->setFlags(Qt::NoItemFlags); } }; refresh();
  connect(profileService_, &BrowserProfileService::downloadsChanged, this, refresh);
  languageRefreshers_.push_back(refresh);
  connect(choose, &QPushButton::clicked, this, [this, folder] {
    QString current = folder->text().trimmed();
    if (current.isEmpty() || !QDir(current).exists()) {
      current = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    }
    current = QDir::cleanPath(current);
    if (!current.endsWith(QLatin1Char('/'))) current += QLatin1Char('/');
    QFileDialog dialog(this, I18n::text(QStringLiteral("settings.downloads.choose_folder")));
    dialog.setFileMode(QFileDialog::Directory);
    dialog.setOption(QFileDialog::ShowDirsOnly, true);
    dialog.setDirectory(current);
    dialog.selectFile(QString{});
    dialog.setLabelText(QFileDialog::Accept, I18n::text(QStringLiteral("settings.bookmarks.choose_folder_title")));
    if (dialog.exec() == QDialog::Accepted) {
      const QStringList selected = dialog.selectedFiles();
      QString chosen = !selected.isEmpty() ? QDir::cleanPath(selected.first()) : dialog.directory().absolutePath();
      if (!chosen.isEmpty() && QFileInfo(chosen).isDir()) {
        folder->setText(chosen);
        profileService_->setDownloadDirectory(chosen);
      }
    }
  });
  connect(ask, &QCheckBox::toggled, this, [this](bool value) { profileService_->setAsksDownloadLocation(value); });
  return section.page;
}

QWidget *SettingsPage::createBookmarksSection() {
  Section section = makeSection(I18n::text(QStringLiteral("menu.bookmarks")), I18n::text(QStringLiteral("settings.bookmarks.description")));

  auto *barCard = makeCard(section.page, I18n::text(QStringLiteral("settings.bookmarks.bar_card")));
  auto *visibilityCombo = new QComboBox(barCard);
  visibilityCombo->setObjectName(QStringLiteral("settings-bookmark-bar-visibility"));
  visibilityCombo->addItem(I18n::text(QStringLiteral("settings.bookmarks.show_on_new_tab_only")), QStringLiteral("new_tab"));
  visibilityCombo->addItem(I18n::text(QStringLiteral("settings.bookmarks.show_always")), QStringLiteral("always"));
  visibilityCombo->addItem(I18n::text(QStringLiteral("settings.appearance.bookmarks_bar_floating")), QStringLiteral("floating"));
  visibilityCombo->addItem(I18n::text(QStringLiteral("settings.bookmarks.show_never")), QStringLiteral("never"));

  // The same preference as Appearance → Bookmarks bar; a missing or unknown
  // value follows the current layout until the user makes an explicit choice.
  const auto showStoredBarMode = [this, visibilityCombo] {
    const int bmIdx = visibilityCombo->findData(
        dalinira::layout::bookmarkBarModeToString(dalinira::layout::currentBookmarkBarMode(dalinira::layout::layoutModeFromString(selectedLayoutId()))));
    const QSignalBlocker blocker(visibilityCombo);
    if (bmIdx >= 0) visibilityCombo->setCurrentIndex(bmIdx);
  };
  showStoredBarMode();
  bookmarkBarSyncers_.push_back([guard = QPointer<QComboBox>(visibilityCombo), showStoredBarMode] {
    if (guard) showStoredBarMode();
  });

  connect(visibilityCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, visibilityCombo](int idx) {
    dalinira::layout::setPersistedBookmarkBarMode(
        dalinira::layout::bookmarkBarModeFromString(visibilityCombo->itemData(idx).toString()));
    if (hooks_.refreshBookmarkBarVisibility) hooks_.refreshBookmarkBarVisibility();
    else syncBookmarkBarControls();
  });

  QWidget *barRow = settingRow(
      barCard,
      I18n::text(QStringLiteral("menu.bookmarks_bar")),
      I18n::text(QStringLiteral("settings.bookmarks.bar_visibility_desc")),
      visibilityCombo,
      BrowserIcon::Bookmark,
      true);
  addRow(barCard, barRow);
  // The description names the bookmarks-bar shortcut currently assigned.
  if (auto *barDescription = barRow->findChild<QLabel *>(QStringLiteral("settings-row-description"))) {
    const auto describeBar = [barDescription] {
      const QString key = dalinira::KeyboardShortcutService::primaryText(QStringLiteral("bookmarks.toggle_bar"));
      const QString text = I18n::text(QStringLiteral("settings.bookmarks.bar_visibility_desc"));
      barDescription->setText(key.isEmpty() ? text : QStringLiteral("%1 (%2)").arg(text, key));
    };
    describeBar();
    connect(&dalinira::KeyboardShortcutService::instance(), &dalinira::KeyboardShortcutService::shortcutsChanged,
            barDescription, describeBar);
    languageRefreshers_.push_back(describeBar);
  }
  section.layout->addWidget(barCard);

  auto *card = makeCard(section.page, I18n::text(QStringLiteral("settings.bookmarks.saved_card")));
  auto *tree = new QTreeWidget(card);
  tree->setObjectName(QStringLiteral("settings-bookmark-tree"));
  tree->setColumnCount(2);
  tree->setHeaderLabels({I18n::text(QStringLiteral("settings.bookmarks.column_name")), I18n::text(QStringLiteral("settings.bookmarks.column_location"))});
  tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  tree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
  tree->setMinimumHeight(280);

  auto *addFolderBtn = new QPushButton(I18n::text(QStringLiteral("settings.bookmarks.new_folder_button")), card);
  auto *addBmBtn = new QPushButton(I18n::text(QStringLiteral("settings.bookmarks.new_bookmark_button")), card);
  auto *moveToFolderBtn = new QPushButton(I18n::text(QStringLiteral("settings.bookmarks.move_to_folder_button")), card);
  auto *remove = new QPushButton(I18n::text(QStringLiteral("settings.bookmarks.delete_selected")), card);
  remove->setProperty("danger", true);
  auto *importBtn = new QPushButton(I18n::text(QStringLiteral("settings.bookmarks.import_html")), card);
  auto *exportBtn = new QPushButton(I18n::text(QStringLiteral("settings.bookmarks.export_html")), card);

  auto *btnLayout = new QHBoxLayout;
  btnLayout->setContentsMargins(0, 0, 0, 0);
  btnLayout->setSpacing(8);
  btnLayout->addWidget(addFolderBtn);
  btnLayout->addWidget(addBmBtn);
  btnLayout->addWidget(moveToFolderBtn);
  btnLayout->addWidget(remove);
  btnLayout->addWidget(importBtn);
  btnLayout->addWidget(exportBtn);
  btnLayout->addStretch();

  auto *container = new QWidget(card);
  auto *layout = new QVBoxLayout(container);
  layout->setContentsMargins(18, 10, 18, 14);
  layout->setSpacing(10);
  layout->addWidget(tree);
  layout->addLayout(btnLayout);
  addRow(card, container);
  section.layout->addWidget(card);
  section.layout->addStretch();

  const auto refresh = [this, tree] {
    tree->clear();
    if (!profileService_) return;

    const QStringList folders = profileService_->bookmarkFolders();
    const auto items = profileService_->bookmarkItems();

    QHash<QString, QTreeWidgetItem *> folderTreeItems;
    for (const QString &folderName : folders) {
      auto *folderItem = new QTreeWidgetItem(tree);
      folderItem->setText(0, folderName);
      folderItem->setText(1, I18n::text(QStringLiteral("settings.bookmarks.folder_marker")));
      folderItem->setIcon(0, BrowserIcons::icon(BrowserIcon::Folder));
      folderItem->setData(0, Qt::UserRole, folderName);
      folderItem->setData(0, Qt::UserRole + 2, true); // isFolder = true
      folderTreeItems.insert(folderName, folderItem);
    }

    for (const auto &item : items) {
      QTreeWidgetItem *parent = item.folder.isEmpty() ? nullptr : folderTreeItems.value(item.folder, nullptr);
      auto *bmItem = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree);
      const QString title = item.title.isEmpty() ? item.url.host() : item.title;
      bmItem->setText(0, title);
      bmItem->setText(1, item.url.toDisplayString());
      bmItem->setIcon(0, BrowserIcons::icon(BrowserIcon::Bookmark));
      bmItem->setData(0, Qt::UserRole, item.url);
      bmItem->setData(0, Qt::UserRole + 1, item.folder);
      bmItem->setData(0, Qt::UserRole + 2, false); // isFolder = false
      bmItem->setToolTip(0, item.url.toDisplayString());
      bmItem->setToolTip(1, item.url.toDisplayString());
    }

    tree->expandAll();
  };
  refreshBookmarks_ = refresh;
  refresh();

  connect(tree, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *item) {
    if (!item) return;
    const bool isFolder = item->data(0, Qt::UserRole + 2).toBool();
    if (isFolder) {
      item->setExpanded(!item->isExpanded());
    } else {
      const QUrl url = item->data(0, Qt::UserRole).toUrl();
      if (url.isValid()) emit navigateRequested(url);
    }
  });

  connect(addFolderBtn, &QPushButton::clicked, this, [this, refresh] {
    bool ok = false;
    const QString name = QInputDialog::getText(this, I18n::text(QStringLiteral("bookmark.add_folder_title")), I18n::text(QStringLiteral("bookmark.folder_name_prompt")), QLineEdit::Normal, QString(), &ok);
    if (ok && !name.trimmed().isEmpty() && profileService_) {
      profileService_->createBookmarkFolder(name.trimmed());
      refresh();
      if (hooks_.refreshBookmarks) hooks_.refreshBookmarks();
    }
  });

  connect(addBmBtn, &QPushButton::clicked, this, [this, refresh] {
    if (!profileService_) return;
    bool ok = false;
    const QString urlStr = QInputDialog::getText(this, I18n::text(QStringLiteral("settings.bookmarks.add_bookmark_title")), I18n::text(QStringLiteral("bookmark.url_label")), QLineEdit::Normal, QStringLiteral("https://"), &ok);
    if (!ok || urlStr.trimmed().isEmpty()) return;
    const QUrl url = QUrl::fromUserInput(urlStr.trimmed());
    if (!url.isValid()) return;

    QStringList folders = {I18n::text(QStringLiteral("settings.bookmarks.root_folder"))};
    folders.append(profileService_->bookmarkFolders());
    const QString chosen = QInputDialog::getItem(this, I18n::text(QStringLiteral("settings.bookmarks.choose_folder_title")), I18n::text(QStringLiteral("settings.bookmarks.target_folder")), folders, 0, false, &ok);
    const QString folder = (ok && chosen != I18n::text(QStringLiteral("settings.bookmarks.root_folder"))) ? chosen : QString();

    profileService_->addBookmark(url, url.host(), folder);
    refresh();
    if (hooks_.refreshBookmarks) hooks_.refreshBookmarks();
  });

  connect(moveToFolderBtn, &QPushButton::clicked, this, [this, tree, refresh] {
    auto *item = tree->currentItem();
    if (!item || !profileService_) return;
    const bool isFolder = item->data(0, Qt::UserRole + 2).toBool();
    if (isFolder) return;
    const QUrl url = item->data(0, Qt::UserRole).toUrl();
    if (!url.isValid()) return;

    QStringList folders = {I18n::text(QStringLiteral("settings.bookmarks.root_folder"))};
    folders.append(profileService_->bookmarkFolders());
    bool ok = false;
    const QString chosen = QInputDialog::getItem(this, I18n::text(QStringLiteral("settings.bookmarks.move_to_folder_title")), I18n::text(QStringLiteral("settings.bookmarks.target_folder")), folders, 0, false, &ok);
    if (ok) {
      const QString folder = (chosen == I18n::text(QStringLiteral("settings.bookmarks.root_folder"))) ? QString() : chosen;
      profileService_->moveBookmarkToFolder(url, folder);
      refresh();
      if (hooks_.refreshBookmarks) hooks_.refreshBookmarks();
    }
  });

  connect(remove, &QPushButton::clicked, this, [this, tree, refresh] {
    auto *item = tree->currentItem();
    if (!item || !profileService_) return;
    const bool isFolder = item->data(0, Qt::UserRole + 2).toBool();
    if (isFolder) {
      const QString folderName = item->data(0, Qt::UserRole).toString();
      profileService_->removeBookmarkFolder(folderName, true);
    } else {
      const QUrl url = item->data(0, Qt::UserRole).toUrl();
      if (url.isValid()) profileService_->removeBookmark(url);
    }
    refresh();
    if (hooks_.refreshBookmarks) hooks_.refreshBookmarks();
  });

  connect(importBtn, &QPushButton::clicked, this, [this, refresh] {
    const QString filePath = QFileDialog::getOpenFileName(this, I18n::text(QStringLiteral("settings.bookmarks.import_title")), QDir::homePath(), I18n::text(QStringLiteral("settings.bookmarks.html_filter")));
    if (filePath.isEmpty() || !profileService_) return;
    QFile file(filePath);
    if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
      profileService_->importBookmarksFromHtml(QString::fromUtf8(file.readAll()));
      refresh();
      if (hooks_.refreshBookmarks) hooks_.refreshBookmarks();
    }
  });

  connect(exportBtn, &QPushButton::clicked, this, [this] {
    if (!profileService_) return;
    const QString filePath = QFileDialog::getSaveFileName(this, I18n::text(QStringLiteral("settings.bookmarks.export_title")), QDir::homePath() + QStringLiteral("/bookmarks.html"), I18n::text(QStringLiteral("settings.bookmarks.html_filter")));
    if (filePath.isEmpty()) return;
    QFile file(filePath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Text)) {
      file.write(profileService_->exportBookmarksToHtml().toUtf8());
    }
  });

  return section.page;
}

QWidget *SettingsPage::createHistorySection() {
  Section section = makeSection(I18n::text(QStringLiteral("menu.history")), I18n::text(QStringLiteral("settings.history.description")));
  auto *card = makeCard(section.page, I18n::text(QStringLiteral("settings.history.recent_card")));

  auto *searchEdit = new QLineEdit(card);
  searchEdit->setObjectName(QStringLiteral("history-search-input"));
  searchEdit->setPlaceholderText(I18n::text(QStringLiteral("settings.history.search_placeholder")));
  searchEdit->setClearButtonEnabled(true);

  auto *list = new QListWidget(card);
  list->setObjectName(QStringLiteral("history-list-widget"));
  list->setAccessibleName(I18n::text(QStringLiteral("settings.history.list")));
  list->setMinimumHeight(280);
  list->setContextMenuPolicy(Qt::CustomContextMenu);

  auto *removeSelected = new QPushButton(I18n::text(QStringLiteral("settings.history.delete_selected")), card);
  removeSelected->setObjectName(QStringLiteral("history-delete-selected-button"));
  removeSelected->setProperty("danger", true);
  auto *clear = new QPushButton(I18n::text(QStringLiteral("menu.clear_history")), card);
  clear->setObjectName(QStringLiteral("history-clear-all-button"));
  clear->setProperty("danger", true);

  auto *btnLayout = new QHBoxLayout;
  btnLayout->setContentsMargins(0, 0, 0, 0);
  btnLayout->setSpacing(8);
  btnLayout->addWidget(removeSelected);
  btnLayout->addWidget(clear);
  btnLayout->addStretch();

  auto *container = new QWidget(card);
  auto *layout = new QVBoxLayout(container);
  layout->setContentsMargins(18, 10, 18, 14);
  layout->setSpacing(10);
  layout->addWidget(searchEdit);
  layout->addWidget(list);
  layout->addLayout(btnLayout);
  addRow(card, container);
  section.layout->addWidget(card);
  section.layout->addStretch();

  const auto refresh = [this, list, searchEdit] {
    list->clear();
    if (!profileService_) return;
    const QString q = searchEdit->text().trimmed();
    const auto entries = q.isEmpty() ? profileService_->recentHistory() : profileService_->searchHistory(q);
    for (const BrowserHistoryEntry &entry : entries) {
      const QString title = entry.title.isEmpty() ? entry.url.host() : entry.title;
      const QString timeStr = entry.visitedAt.isValid()
          ? entry.visitedAt.toLocalTime().toString(QStringLiteral("dd.MM.yyyy HH:mm"))
          : QStringLiteral("-");
      auto *item = new QListWidgetItem(BrowserIcons::icon(BrowserIcon::History),
          QStringLiteral("%1\n%2  ·  %3").arg(title, entry.url.toDisplayString(), timeStr), list);
      item->setData(Qt::UserRole, entry.url);
      item->setData(Qt::UserRole + 1, entry.visitedAt);
      item->setToolTip(entry.url.toDisplayString());
      item->setSizeHint(QSize(0, 56));
    }
    if (!list->count()) {
      auto *item = new QListWidgetItem(q.isEmpty() ? I18n::text(QStringLiteral("menu.history_empty")) : I18n::text(QStringLiteral("settings.history.no_matches")), list);
      item->setFlags(Qt::NoItemFlags);
    }
  };
  refreshHistory_ = refresh;
  refresh();

  connect(searchEdit, &QLineEdit::textChanged, this, [refresh] { refresh(); });
  connect(list, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
    if (!item) return;
    const QUrl url = item->data(Qt::UserRole).toUrl();
    if (url.isValid()) emit navigateRequested(url);
  });

  const auto deleteCurrentItem = [this, list, refresh] {
    auto *item = list->currentItem();
    if (!item || !profileService_) return;
    const QUrl url = item->data(Qt::UserRole).toUrl();
    const QDateTime dt = item->data(Qt::UserRole + 1).toDateTime();
    if (url.isValid()) {
      profileService_->removeHistoryEntry(url, dt);
      refresh();
      if (hooks_.syncNewTabs) hooks_.syncNewTabs();
    }
  };

  connect(removeSelected, &QPushButton::clicked, this, deleteCurrentItem);
  connect(clear, &QPushButton::clicked, this, [this, refresh] {
    if (!profileService_) return;
    profileService_->clearHistory();
    refresh();
    if (hooks_.syncNewTabs) hooks_.syncNewTabs();
  });

  connect(list, &QListWidget::customContextMenuRequested, this, [this, list, deleteCurrentItem](const QPoint &pos) {
    auto *item = list->itemAt(pos);
    if (!item) return;
    const QUrl url = item->data(Qt::UserRole).toUrl();
    if (!url.isValid()) return;

    QMenu menu(this);
    menu.setStyleSheet(QStringLiteral("QMenu{background:#1b232d;color:#e8eef5;border:1px solid #3a4857;border-radius:6px;padding:4px;} QMenu::item{padding:4px 20px;} QMenu::item:selected{background:#2a3644;}"));
    QAction *openAct = menu.addAction(I18n::text(QStringLiteral("menu.open")));
    QAction *copyAct = menu.addAction(I18n::text(QStringLiteral("context.copy_link_address")));
    menu.addSeparator();
    QAction *deleteAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Close), I18n::text(QStringLiteral("menu.delete_from_history")));

    QAction *chosen = menu.exec(list->mapToGlobal(pos));
    if (chosen == openAct) {
      emit navigateRequested(url);
    } else if (chosen == copyAct) {
      QGuiApplication::clipboard()->setText(url.toDisplayString());
    } else if (chosen == deleteAct) {
      list->setCurrentItem(item);
      deleteCurrentItem();
    }
  });

  return section.page;
}

QWidget *SettingsPage::createExtensionsSection() {
  Section section = makeSection(
      I18n::text(QStringLiteral("settings.category.extensions")),
      I18n::text(QStringLiteral("settings.extensions.description")));

  auto *installedCard = makeCard(section.page, I18n::text(QStringLiteral("settings.extensions.installed_card")));
  auto *listHost = new QWidget(installedCard);
  listHost->setObjectName(QStringLiteral("settings-extensions-list"));
  auto *listLayout = new QVBoxLayout(listHost);
  listLayout->setContentsMargins(0, 0, 0, 0);
  listLayout->setSpacing(0);
  cardLayout(installedCard)->addWidget(listHost);

  auto *refreshBar = new QWidget(installedCard);
  auto *refreshBarLayout = new QHBoxLayout(refreshBar);
  refreshBarLayout->setContentsMargins(18, 10, 18, 12);
  refreshBarLayout->addStretch(1);
  auto *refreshBtn = new QPushButton(I18n::text(QStringLiteral("settings.extensions.refresh_button")), refreshBar);
  refreshBtn->setObjectName(QStringLiteral("settings-extensions-refresh"));
  refreshBarLayout->addWidget(refreshBtn);
  addRow(installedCard, refreshBar);
  section.layout->addWidget(installedCard);

  auto *policyCard = makeCard(section.page, I18n::text(QStringLiteral("settings.extensions.policy_card")));
  addRow(policyCard, settingRow(
      policyCard,
      I18n::text(QStringLiteral("settings.extensions.policy_signing_title")),
      I18n::text(QStringLiteral("settings.extensions.policy_signing_desc")),
      nullptr, BrowserIcon::Privacy, true));
  addRow(policyCard, settingRow(
      policyCard,
      I18n::text(QStringLiteral("settings.extensions.policy_curated_title")),
      I18n::text(QStringLiteral("settings.extensions.policy_curated_desc")),
      nullptr, BrowserIcon::Tools, false));
  section.layout->addWidget(policyCard);
  section.layout->addStretch();

  const auto rebuildList = [this, listHost, listLayout] {
    QLayoutItem *item = nullptr;
    while ((item = listLayout->takeAt(0)) != nullptr) {
      if (item->widget()) item->widget()->deleteLater();
      delete item;
    }

    const QList<ExtensionEntry> entries = hooks_.extensions ? hooks_.extensions() : QList<ExtensionEntry>{};
    if (entries.isEmpty()) {
      auto *emptyRow = new QWidget(listHost);
      auto *emptyLayout = new QHBoxLayout(emptyRow);
      emptyLayout->setContentsMargins(18, 16, 18, 16);
      auto *emptyLbl = new QLabel(I18n::text(QStringLiteral("settings.extensions.empty")), emptyRow);
      emptyLbl->setObjectName(QStringLiteral("settings-site-empty"));
      emptyLbl->setWordWrap(true);
      emptyLayout->addWidget(emptyLbl, 1);
      listLayout->addWidget(emptyRow);
      return;
    }

    for (int i = 0; i < entries.size(); ++i) {
      const ExtensionEntry &entry = entries[i];
      if (i > 0) {
        auto *sep = new QFrame(listHost);
        sep->setObjectName(QStringLiteral("settings-row-separator"));
        sep->setFrameShape(QFrame::HLine);
        sep->setFixedHeight(1);
        listLayout->addWidget(sep);
      }

      auto *row = new QWidget(listHost);
      row->setObjectName(QStringLiteral("settings-row"));
      auto *rowLayout = new QHBoxLayout(row);
      rowLayout->setContentsMargins(18, 14, 18, 14);
      rowLayout->setSpacing(14);

      auto *iconLbl = new QLabel(row);
      iconLbl->setPixmap(BrowserIcons::icon(BrowserIcon::Tools).pixmap(20, 20));
      iconLbl->setFixedSize(22, 22);
      rowLayout->addWidget(iconLbl, 0, Qt::AlignTop);

      auto *infoCol = new QVBoxLayout();
      infoCol->setContentsMargins(0, 0, 0, 0);
      infoCol->setSpacing(5);

      auto *titleLine = new QHBoxLayout();
      titleLine->setContentsMargins(0, 0, 0, 0);
      titleLine->setSpacing(8);

      const QString displayTitle = entry.version.isEmpty()
          ? entry.name
          : QStringLiteral("%1 · v%2").arg(entry.name, entry.version);
      auto *nameLbl = new QLabel(displayTitle, row);
      nameLbl->setObjectName(QStringLiteral("settings-row-title"));
      titleLine->addWidget(nameLbl);

      const QString statusText = !entry.installed
          ? I18n::text(QStringLiteral("settings.extensions.status_not_installed"))
          : (entry.active && !entry.userDisabled
                 ? I18n::text(QStringLiteral("settings.extensions.status_active"))
                 : I18n::text(QStringLiteral("settings.extensions.status_disabled")));
      auto *statusBadge = new QLabel(statusText, row);
      statusBadge->setObjectName(QStringLiteral("settings-mode-badge"));
      titleLine->addWidget(statusBadge);

      if (entry.signedVerified) {
        auto *signedBadge = new QLabel(I18n::text(QStringLiteral("settings.extensions.badge_signed")), row);
        signedBadge->setObjectName(QStringLiteral("settings-mode-badge"));
        titleLine->addWidget(signedBadge);
      }
      if (entry.curatedPolicy) {
        auto *policyBadge = new QLabel(I18n::text(QStringLiteral("settings.extensions.badge_curated")), row);
        policyBadge->setObjectName(QStringLiteral("settings-mode-badge"));
        titleLine->addWidget(policyBadge);
      }
      titleLine->addStretch(1);
      infoCol->addLayout(titleLine);

      QString descText = entry.summary;
      if (!entry.id.isEmpty()) {
        descText = descText.isEmpty() ? entry.id : QStringLiteral("%1 (%2)").arg(descText, entry.id);
      }
      auto *descLbl = new QLabel(descText, row);
      descLbl->setObjectName(QStringLiteral("settings-row-description"));
      descLbl->setWordWrap(true);
      infoCol->addWidget(descLbl);

      if (!entry.permissions.isEmpty()) {
        QStringList shownPerms = entry.permissions.mid(0, 6);
        if (entry.permissions.size() > 6) {
          shownPerms.append(QStringLiteral("+%1").arg(entry.permissions.size() - 6));
        }
        auto *permsLbl = new QLabel(
            QStringLiteral("%1: %2").arg(I18n::text(QStringLiteral("settings.extensions.permissions_label")),
                                         shownPerms.join(QStringLiteral(", "))),
            row);
        permsLbl->setObjectName(QStringLiteral("settings-row-description"));
        permsLbl->setWordWrap(true);
        infoCol->addWidget(permsLbl);
      }
      rowLayout->addLayout(infoCol, 1);

      auto *controls = new QHBoxLayout();
      controls->setContentsMargins(0, 0, 0, 0);
      controls->setSpacing(8);

      if (entry.installed && entry.active && entry.hasOptions && hooks_.openExtensionOptions) {
        auto *optionsBtn = new QPushButton(I18n::text(QStringLiteral("settings.extensions.open_options")), row);
        const QString extId = entry.id;
        connect(optionsBtn, &QPushButton::clicked, this, [this, extId] {
          if (hooks_.openExtensionOptions) hooks_.openExtensionOptions(extId);
        });
        controls->addWidget(optionsBtn);
      }

      if (entry.installed && entry.curatedPolicy && hooks_.checkExtensionUpdate) {
        auto *checkBtn = new QPushButton(I18n::text(QStringLiteral("settings.extensions.check_updates")), row);
        const QString extId = entry.id;
        connect(checkBtn, &QPushButton::clicked, this, [this, extId] {
          if (hooks_.checkExtensionUpdate) hooks_.checkExtensionUpdate(extId);
        });
        controls->addWidget(checkBtn);
      }

      if (!entry.availableUpdateVersion.isEmpty() && hooks_.installExtensionUpdate) {
        auto *updateBtn = new QPushButton(I18n::text(QStringLiteral("extensions.update.install_now")), row);
        updateBtn->setToolTip(I18n::text(QStringLiteral("extensions.update.available"))
                                  .arg(entry.name, entry.availableUpdateVersion, entry.version));
        const QString extId = entry.id;
        connect(updateBtn, &QPushButton::clicked, this, [this, extId] {
          if (hooks_.installExtensionUpdate) hooks_.installExtensionUpdate(extId);
        });
        controls->addWidget(updateBtn);
      }

      if (entry.installed) {
        auto *toggle = new GlowToggleSwitch(row);
        toggle->setChecked(!entry.userDisabled);
        toggle->setEnabled(entry.canToggle && static_cast<bool>(hooks_.setExtensionEnabled));
        toggle->setAccessibleName(entry.name);
        const QString extId = entry.id;
        connect(toggle, &QCheckBox::toggled, this, [this, extId](bool checked) {
          if (hooks_.setExtensionEnabled) hooks_.setExtensionEnabled(extId, checked);
        });
        controls->addWidget(toggle);
      }

      if (entry.installed && entry.canRemove && hooks_.removeExtension) {
        auto *removeBtn = new QPushButton(I18n::text(QStringLiteral("common.remove")), row);
        removeBtn->setProperty("danger", true);
        const QString extId = entry.id;
        const QString extName = entry.name;
        connect(removeBtn, &QPushButton::clicked, this, [this, extId, extName] {
          if (QMessageBox::question(
                  this, extName,
                  I18n::text(QStringLiteral("settings.extensions.remove_confirm")).arg(extName),
                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes) {
            if (hooks_.removeExtension) hooks_.removeExtension(extId);
          }
        });
        controls->addWidget(removeBtn);
      }

      rowLayout->addLayout(controls);
      listLayout->addWidget(row);
    }
  };

  refreshExtensions_ = rebuildList;
  connect(refreshBtn, &QPushButton::clicked, this, [this, rebuildList] {
    if (hooks_.refreshExtensions) hooks_.refreshExtensions();
    rebuildList();
  });
  rebuildList();
  return section.page;
}

QWidget *SettingsPage::createWebAppsSection() {
  using dalinira::core::WebAppInstaller;
  Section section = makeSection(I18n::text(QStringLiteral("webapp.manage.title")),
                                I18n::text(QStringLiteral("webapp.manage.description")));
  auto *card = makeCard(section.page);
  section.layout->addWidget(card);
  section.layout->addWidget(createWebAppQuickLauncherCard(section.page));
  section.layout->addStretch();

  const auto configureDialog = [](QMessageBox &dialog, const QString &titleKey, const QString &messageKey,
                                  const QString &appName) {
    auto &language = dalinira::i18n::LanguageManager::instance();
    dialog.setTextFormat(Qt::PlainText);
    const auto refresh = [&dialog, titleKey, messageKey, appName] {
      const bool rtl = dalinira::i18n::LanguageManager::instance().activeLanguage().isRtl();
      dialog.setLayoutDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
      dialog.setWindowTitle(dalinira::i18n::bindComposed(&dialog, "window_title", titleKey));
      dialog.setText(I18n::text(messageKey).arg(rtl ? QChar(0x2068) + appName + QChar(0x2069) : appName));
      dalinira::i18n::retranslateWidgetTree(&dialog);
    };
    connect(&language, &dalinira::i18n::LanguageManager::languageChanged, &dialog, refresh);
    refresh();
  };
  refreshWebApps_ = [this, card, page = section.page, configureDialog] {
    const auto language = dalinira::i18n::LanguageManager::instance().activeLanguage();
    const bool rtl = language.isRtl();
    page->setLayoutDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
    if (auto *heading = page->findChild<QLabel *>(QStringLiteral("settings-heading")))
      heading->setAlignment(Qt::AlignLeading | Qt::AlignTop);
    auto *list = cardLayout(card);
    while (auto *item = list->takeAt(0)) {
      if (auto *widget = item->widget()) {
        widget->hide();
        widget->deleteLater();
      }
      delete item;
    }
    const WebAppInstaller installer(profileService_->profilePath(),
                                    WebAppInstaller::defaultApplicationsDirectory(), {});
    const auto apps = installer.installedApps();
    if (apps.isEmpty()) {
      auto *empty = new QLabel(I18n::text(QStringLiteral("webapp.manage.empty")), card);
      empty->setObjectName(QStringLiteral("settings-site-empty"));
      empty->setWordWrap(true);
      empty->setContentsMargins(18, 16, 18, 16);
      list->addWidget(empty);
      return;
    }
    const QLocale locale(language.code);
    for (const auto &app : apps) {
      const QImage image = installer.installedIcon(app);
      const QIcon icon = image.isNull() ? BrowserIcons::icon(BrowserIcon::Website) : QIcon(QPixmap::fromImage(image));
      auto *row = new QWidget(card);
      row->setObjectName(QStringLiteral("settings-row"));
      row->setProperty("webAppId", app.id);
      auto *layout = new QHBoxLayout(row);
      layout->setContentsMargins(18, 14, 18, 14);
      layout->setSpacing(14);
      auto *picture = new QLabel(row);
      picture->setPixmap(icon.pixmap(QSize(32, 32), devicePixelRatioF()));
      layout->addWidget(picture, 0, Qt::AlignTop);

      auto *info = new QVBoxLayout();
      const auto label = [row, info](const QString &text, const QString &style) {
        auto *widget = new QLabel(row);
        widget->setTextFormat(Qt::PlainText);
        widget->setText(text);
        widget->setWordWrap(true);
        widget->setAlignment(Qt::AlignLeading | Qt::AlignVCenter);
        widget->setProperty(dalinira::i18n::kSkipRetranslationProperty, true);
        widget->setObjectName(style);
        info->addWidget(widget);
      };
      const auto address = [rtl](const QString &value) {
        return rtl ? QChar(0x2066) + value + QChar(0x2069) : value;
      };
      label(app.name, QStringLiteral("settings-row-title"));
      label(I18n::text(QStringLiteral("webapp.manage.start_url")).arg(address(app.startUrl.toDisplayString())),
            QStringLiteral("settings-row-description"));
      const QString origin = app.startUrl.toDisplayString(QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment);
      label(I18n::text(QStringLiteral("webapp.manage.origin")).arg(address(origin)), QStringLiteral("settings-row-description"));
      if (app.installedAt.isValid())
        label(I18n::text(QStringLiteral("webapp.manage.installed_at"))
                  .arg(locale.toString(app.installedAt.toLocalTime().date(), QLocale::ShortFormat)),
              QStringLiteral("settings-row-description"));
      layout->addLayout(info, 1);

      auto *open = new QPushButton(row);
      dalinira::i18n::bindText(open, QStringLiteral("webapp.manage.open"));
      open->setObjectName(QStringLiteral("settings-web-app-open"));
      open->setEnabled(static_cast<bool>(hooks_.openWebApp));
      const auto showWarning = [this, app, configureDialog](const QString &title, const QString &message) {
        QMessageBox warning(QMessageBox::Warning, {}, {}, QMessageBox::NoButton, this);
        auto *close = warning.addButton(QString(), QMessageBox::RejectRole);
        dalinira::i18n::bindText(close, QStringLiteral("common.close"));
        warning.setDefaultButton(close);
        warning.setEscapeButton(close);
        configureDialog(warning, title, message, app.name);
        warning.exec();
      };
      connect(open, &QPushButton::clicked, this, [this, app, showWarning] {
        if (hooks_.openWebApp(app.id)) return;
        showWarning(QStringLiteral("webapp.manage.title"), QStringLiteral("webapp.manage.open_failed"));
        refreshWebApps_();
      });
      layout->addWidget(open);
      auto *remove = new QPushButton(row);
      dalinira::i18n::bindText(remove, QStringLiteral("common.remove"));
      remove->setObjectName(QStringLiteral("settings-web-app-remove"));
      remove->setProperty("danger", true);
      connect(remove, &QPushButton::clicked, this, [this, installer, app, icon, configureDialog, showWarning] {
        QMessageBox confirm(this);
        confirm.setIconPixmap(icon.pixmap(QSize(48, 48), devicePixelRatioF()));
        auto *cancel = confirm.addButton(QString(), QMessageBox::RejectRole);
        auto *accept = confirm.addButton(QString(), QMessageBox::DestructiveRole);
        dalinira::i18n::bindText(cancel, QStringLiteral("common.cancel"));
        dalinira::i18n::bindText(accept, QStringLiteral("common.remove"));
        confirm.setDefaultButton(cancel);
        confirm.setEscapeButton(cancel);
        configureDialog(confirm, QStringLiteral("webapp.manage.remove_title"),
                        QStringLiteral("webapp.manage.remove_confirm"), app.name);
        confirm.exec();
        if (confirm.clickedButton() != accept) return;
        if (!installer.uninstall(app)) {
          showWarning(QStringLiteral("webapp.manage.remove_title"), QStringLiteral("webapp.manage.remove_failed"));
        } else {
          dalinira::webapp::WebAppQuickLauncherSettings::instance().removeAppShortcut(app.id);
          emit webAppsChanged();
        }
        refreshWebApps_();
      });
      layout->addWidget(remove);
      addRow(card, row);
    }
  };
  return section.page;
}

QWidget *SettingsPage::createWebAppQuickLauncherCard(QWidget *parent) {
  using dalinira::core::WebAppInstaller;
  using dalinira::webapp::WebAppQuickLauncherSettings;
  auto &settings = WebAppQuickLauncherSettings::instance();
  auto *group = new QWidget(parent);
  group->setProperty("webAppQuickLauncherCard", true);
  auto *layout = new QVBoxLayout(group);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(12);

  auto *general = makeCard(group);
  layout->addWidget(general);
  auto *generalTitle = new QLabel(general);
  generalTitle->setObjectName(QStringLiteral("settings-card-title"));
  dalinira::i18n::bindText(generalTitle, QStringLiteral("webapp.quick.open"));
  cardLayout(general)->addWidget(generalTitle);
  auto *shown = new GlowToggleSwitch(general);
  shown->setObjectName(QStringLiteral("settings-web-app-quick-enabled"));
  auto *toggleRow = settingRow(general, I18n::text(QStringLiteral("webapp.quick.settings_show")), {}, shown);
  addRow(general, toggleRow);
  connect(shown, &QCheckBox::toggled, &settings, &WebAppQuickLauncherSettings::setEnabled);

  using Preferences = WebAppQuickLauncherSettings;
  auto *behaviorCard = makeCard(group);
  layout->addWidget(behaviorCard);
  auto *behaviorTitle = new QLabel(behaviorCard);
  behaviorTitle->setObjectName(QStringLiteral("settings-card-title"));
  dalinira::i18n::bindText(behaviorTitle, QStringLiteral("webapp.quick.behavior"));
  cardLayout(behaviorCard)->addWidget(behaviorTitle);
  const auto addBehaviorRow = [behaviorCard](const QString &key, QWidget *control) {
    auto *row = settingRow(behaviorCard, I18n::text(key), {}, control);
    auto *label = row->findChild<QLabel *>(QStringLiteral("settings-row-title"));
    dalinira::i18n::bindText(label, key);
    const auto accessibleName = [control, key] { control->setAccessibleName(I18n::text(key)); };
    connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged,
            control, accessibleName);
    accessibleName();
    addRow(behaviorCard, row);
  };
  const auto makeBehaviorCombo = [behaviorCard, addBehaviorRow](const QString &key, const QStringList &choices) {
    auto *combo = new QComboBox(behaviorCard);
    for (const QString &choice : choices) combo->addItem(I18n::text(choice));
    connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged,
            combo, [combo, choices] {
      for (int i = 0; i < choices.size(); ++i) combo->setItemText(i, I18n::text(choices[i]));
    });
    addBehaviorRow(key, combo);
    return combo;
  };
  auto *gesture = makeBehaviorCombo(QStringLiteral("webapp.quick.gesture"), {
      QStringLiteral("webapp.quick.gesture_click"), QStringLiteral("webapp.quick.gesture_hover"),
      QStringLiteral("webapp.quick.gesture_drag")});
  auto *edge = makeBehaviorCombo(QStringLiteral("webapp.quick.edge"), {
      QStringLiteral("webapp.quick.edge_right"), QStringLiteral("webapp.quick.edge_left")});
  auto *fullscreen = makeBehaviorCombo(QStringLiteral("media_player.fullscreen"), {
      QStringLiteral("webapp.quick.fullscreen_hidden"), QStringLiteral("webapp.quick.fullscreen_handle")});
  auto *autoHide = new GlowToggleSwitch(behaviorCard);
  addBehaviorRow(QStringLiteral("webapp.quick.auto_hide"), autoHide);
  const auto makeBehaviorSpin = [behaviorCard, addBehaviorRow](const QString &key, int min, int max,
                                                              const QString &suffix = {}) {
    auto *spin = new QSpinBox(behaviorCard);
    spin->setRange(min, max);
    spin->setKeyboardTracking(false);
    spin->setSuffix(suffix);
    addBehaviorRow(key, spin);
    return spin;
  };
  auto *idle = makeBehaviorSpin(QStringLiteral("webapp.quick.idle_seconds"),
                                Preferences::kMinIdleSeconds, Preferences::kMaxIdleSeconds);
  auto *wakeWidth = makeBehaviorSpin(QStringLiteral("webapp.quick.wake_width"),
                                     Preferences::kMinWakeWidth, Preferences::kMaxWakeWidth, QStringLiteral(" px"));
  auto *wakeHeight = makeBehaviorSpin(QStringLiteral("webapp.quick.wake_height"),
                                      Preferences::kMinWakeHeightPercent, Preferences::kMaxWakeHeightPercent,
                                      QStringLiteral(" %"));
  auto *appHideRow = new QWidget(behaviorCard);
  auto *appHideLayout = new QHBoxLayout(appHideRow);
  appHideLayout->setContentsMargins(0, 0, 0, 0);
  auto *hideApp = new QComboBox(appHideRow);
  hideApp->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  hideApp->setMinimumContentsLength(14);
  auto *appHidden = new GlowToggleSwitch(appHideRow);
  appHideLayout->addWidget(hideApp, 1);
  appHideLayout->addWidget(appHidden);
  addBehaviorRow(QStringLiteral("webapp.quick.hide_for_app"), appHideRow);
  hideApp->setAccessibleName(I18n::text(QStringLiteral("webapp.manage.title")));
  appHidden->setAccessibleName(I18n::text(QStringLiteral("webapp.quick.hide_for_app")));
  const auto saveBehavior = [&settings, gesture, edge, fullscreen, autoHide, idle, wakeWidth, wakeHeight] {
    settings.setBehavior({static_cast<Preferences::Gesture>(gesture->currentIndex()),
        static_cast<Preferences::Edge>(edge->currentIndex()),
        static_cast<Preferences::Fullscreen>(fullscreen->currentIndex()), autoHide->isChecked(),
        idle->value(), wakeWidth->value(), wakeHeight->value()});
  };
  for (auto *combo : {gesture, edge, fullscreen})
    connect(combo, &QComboBox::activated, group, saveBehavior);
  for (auto *spin : {idle, wakeWidth, wakeHeight})
    connect(spin, &QSpinBox::valueChanged, group, saveBehavior);
  connect(autoHide, &QCheckBox::toggled, group, saveBehavior);
  const auto refreshHidden = [&settings, hideApp, appHidden] {
    const QSignalBlocker blocker(appHidden);
    const QString id = hideApp->currentData().toString();
    hideApp->setEnabled(!id.isEmpty());
    appHidden->setEnabled(!id.isEmpty());
    appHidden->setChecked(settings.appHidden(id));
    hideApp->setAccessibleName(I18n::text(QStringLiteral("webapp.manage.title")));
    appHidden->setAccessibleName(I18n::text(QStringLiteral("webapp.quick.hide_for_app")));
  };
  const auto refreshBehavior = [&settings, gesture, edge, fullscreen, autoHide, idle, wakeWidth, wakeHeight,
                                refreshHidden] {
    const auto value = settings.behavior();
    const QSignalBlocker blockHide(autoHide), blockIdle(idle), blockWidth(wakeWidth), blockHeight(wakeHeight);
    gesture->setCurrentIndex(static_cast<int>(value.gesture));
    edge->setCurrentIndex(static_cast<int>(value.edge));
    fullscreen->setCurrentIndex(static_cast<int>(value.fullscreen));
    autoHide->setChecked(value.autoHide);
    idle->setValue(value.idleSeconds);
    idle->setEnabled(value.autoHide);
    wakeWidth->setValue(value.wakeWidth);
    wakeHeight->setValue(value.wakeHeightPercent);
    refreshHidden();
  };
  connect(hideApp, &QComboBox::currentIndexChanged, group, refreshHidden);
  connect(appHidden, &QCheckBox::toggled, group, [&settings, hideApp](bool hidden) {
    settings.setAppHidden(hideApp->currentData().toString(), hidden);
  });
  connect(&settings, &WebAppQuickLauncherSettings::behaviorChanged, group, refreshBehavior);

  auto *card = makeCard(group);
  layout->addWidget(card);
  auto *shortcutsTitle = new QLabel(card);
  shortcutsTitle->setObjectName(QStringLiteral("settings-card-title"));
  dalinira::i18n::bindText(shortcutsTitle, QStringLiteral("webapp.quick.settings_order"));
  cardLayout(card)->addWidget(shortcutsTitle);

  auto *editor = new QWidget(card);
  auto *editorLayout = new QVBoxLayout(editor);
  editorLayout->setContentsMargins(18, 10, 18, 10);
  auto *list = new WebAppShortcutList(editor);
  list->setObjectName(QStringLiteral("settings-web-app-quick-shortcuts"));
  list->setDragDropMode(QAbstractItemView::InternalMove);
  list->setDefaultDropAction(Qt::MoveAction);
  list->setSelectionMode(QAbstractItemView::SingleSelection);
  list->setIconSize(QSize(24, 24));
  list->setMinimumHeight(150);
  list->setMaximumHeight(230);
  editorLayout->addWidget(list);
  auto *actions = new QHBoxLayout;
  editorLayout->addLayout(actions);
  auto *up = new QToolButton(editor);
  auto *down = new QToolButton(editor);
  up->setAutoRaise(true);
  down->setAutoRaise(true);
  auto *remove = new QPushButton(editor);
  auto *reset = new QPushButton(editor);
  reset->setObjectName(QStringLiteral("settings-web-app-quick-reset"));
  dalinira::i18n::bindText(remove, QStringLiteral("common.remove"));
  dalinira::i18n::bindText(reset, QStringLiteral("webapp.quick.reset_all"));
  actions->addWidget(up);
  actions->addWidget(down);
  actions->addWidget(remove);
  actions->addStretch();
  actions->addWidget(reset);
  addRow(card, editor);

  const auto listOrder = [list] {
    QStringList order;
    for (int i = 0; i < list->count(); ++i) order << list->item(i)->data(Qt::UserRole).toString();
    return order;
  };
  list->orderChanged = [list, listOrder, &settings] {
    // The view finishes its native drag before repopulating from preferences.
    QTimer::singleShot(0, list, [listOrder, &settings] { settings.setOrder(listOrder()); });
  };
  const auto move = [list, listOrder, &settings](int delta) {
    const int index = list->currentRow();
    const int target = index + delta;
    if (index < 0 || target < 0 || target >= list->count()) return;
    QStringList order = listOrder();
    order.move(index, target);
    settings.setOrder(order);
  };
  connect(up, &QToolButton::clicked, list, [move] { move(-1); });
  connect(down, &QToolButton::clicked, list, [move] { move(1); });
  connect(remove, &QPushButton::clicked, list, [list, &settings] {
    if (!list->currentItem()) return;
    QStringList selected = settings.items();
    selected.removeAll(list->currentItem()->data(Qt::UserRole).toString());
    settings.setItems(selected);
  });
  connect(reset, &QPushButton::clicked, &settings, &WebAppQuickLauncherSettings::resetToDefaults);
  const auto updateActions = [list, up, down, remove] {
    const int row = list->currentRow();
    up->setEnabled(row > 0);
    down->setEnabled(row >= 0 && row + 1 < list->count());
    remove->setEnabled(row >= 0);
  };
  connect(list, &QListWidget::currentRowChanged, list, updateActions);

  const WebAppInstaller installer(profileService_ ? profileService_->profilePath() : QString(), {}, {});
  struct Picker {
    QComboBox *combo;
    QPushButton *add;
    QLabel *label;
    QString titleKey;
  };
  const auto makePicker = [card, installer, &settings](const QString &titleKey) {
    auto *controls = new QWidget(card);
    auto *controlsLayout = new QHBoxLayout(controls);
    controlsLayout->setContentsMargins(0, 0, 0, 0);
    auto *combo = new QComboBox(controls);
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->setMinimumContentsLength(14);
    combo->setIconSize(QSize(24, 24));
    auto *add = new QPushButton(controls);
    dalinira::i18n::bindText(add, QStringLiteral("common.add"));
    controlsLayout->addWidget(combo, 1);
    controlsLayout->addWidget(add);
    auto *row = settingRow(card, I18n::text(titleKey), {}, controls);
    addRow(card, row);
    connect(add, &QPushButton::clicked, combo, [combo, installer, &settings] {
      const QString id = combo->currentData().toString();
      if (id.isEmpty()) return;
      const QString appId = WebAppQuickLauncherSettings::appIdFromShortcut(id);
      if (!appId.isEmpty() && !installer.find(appId)) return;
      QStringList selected = settings.items();
      selected << id;
      settings.setItems(selected);
    });
    return Picker{combo, add, row->findChild<QLabel *>(QStringLiteral("settings-row-title")), titleKey};
  };
  const Picker features = makePicker(QStringLiteral("shortcuts.category.dalinira"));
  const Picker platforms = makePicker(QStringLiteral("webapp.manage.title"));
  const auto refresh = [group, toggleRow, shown, list, up, down, features, platforms, installer,
                        hideApp, refreshHidden, updateActions, &settings] {
    const bool rtl = dalinira::i18n::LanguageManager::instance().activeLanguage().isRtl();
    group->setLayoutDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
    const QSignalBlocker blockToggle(shown);
    shown->setChecked(settings.enabled());
    const QString showText = I18n::text(QStringLiteral("webapp.quick.settings_show"));
    toggleRow->findChild<QLabel *>(QStringLiteral("settings-row-title"))->setText(showText);
    shown->setAccessibleName(showText);
    list->setAccessibleName(I18n::text(QStringLiteral("webapp.quick.settings_order")));
    up->setIcon(BrowserIcons::icon(BrowserIcon::ChevronUp));
    down->setIcon(BrowserIcons::icon(BrowserIcon::ChevronDown));
    up->setToolTip(I18n::text(QStringLiteral("webapp.quick.settings_move_up")));
    down->setToolTip(I18n::text(QStringLiteral("webapp.quick.settings_move_down")));
    up->setAccessibleName(up->toolTip());
    down->setAccessibleName(down->toolTip());

    struct Shortcut {
      QString title;
      QIcon icon;
    };
    const QStringList selected = settings.items();
    const QString focusedId = list->currentItem() ? list->currentItem()->data(Qt::UserRole).toString() : QString();
    const QString currentFeature = features.combo->currentData().toString();
    const QString currentPlatform = platforms.combo->currentData().toString();
    const QString currentHideApp = hideApp->currentData().toString();
    const QSignalBlocker blockHideApp(hideApp);
    list->clear();
    features.combo->clear();
    platforms.combo->clear();
    hideApp->clear();
    QHash<QString, Shortcut> shortcuts;
    const auto addChoice = [&](const Picker &picker, const QString &id, const QString &title, const QIcon &icon) {
      shortcuts.insert(id, {title, icon});
      if (!selected.contains(id)) picker.combo->addItem(icon, title, id);
    };
    for (const QString &id : WebAppQuickLauncherSettings::knownItems()) {
      const BrowserIcon icon = id == QLatin1String("downloads") ? BrowserIcon::Download
                             : id == QLatin1String("song_recognition") ? BrowserIcon::Pulse : BrowserIcon::Audio;
      addChoice(features, id, I18n::text(WebAppQuickLauncherSettings::itemTitleKey(id)), BrowserIcons::icon(icon));
    }
    for (const auto &app : installer.installedApps()) {
      const QImage image = installer.installedIcon(app);
      const QIcon icon = image.isNull() ? BrowserIcons::icon(BrowserIcon::Website) : QIcon(QPixmap::fromImage(image));
      addChoice(platforms, WebAppQuickLauncherSettings::appShortcutId(app.id), app.name, icon);
      hideApp->addItem(icon, app.name, app.id);
    }
    for (const QString &id : selected) {
      const auto shortcut = shortcuts.constFind(id);
      if (shortcut == shortcuts.cend()) continue;
      auto *item = new QListWidgetItem(shortcut->icon, shortcut->title, list);
      item->setData(Qt::UserRole, id);
      item->setFlags(item->flags() & ~Qt::ItemIsDropEnabled);
      item->setSizeHint(QSize(0, 34));
      if (id == focusedId) list->setCurrentItem(item);
    }
    if (list->currentRow() < 0 && list->count()) list->setCurrentRow(0);
    const auto finishPicker = [](const Picker &picker, const QString &previous) {
      const QString title = I18n::text(picker.titleKey);
      picker.label->setText(title);
      picker.combo->setAccessibleName(title);
      const int index = picker.combo->findData(previous);
      if (index >= 0) picker.combo->setCurrentIndex(index);
      picker.combo->setEnabled(picker.combo->count() > 0);
      picker.add->setEnabled(picker.combo->isEnabled());
    };
    finishPicker(features, currentFeature);
    finishPicker(platforms, currentPlatform);
    const int hiddenIndex = hideApp->findData(currentHideApp);
    if (hiddenIndex >= 0) hideApp->setCurrentIndex(hiddenIndex);
    refreshHidden();
    updateActions();
  };
  connect(&settings, &WebAppQuickLauncherSettings::changed, group, refresh);
  connect(&settings, &WebAppQuickLauncherSettings::installedAppsChanged, group,
          [this, refresh](const QString &path) {
    if (profileService_ && profileService_->profilePath() == path) refresh();
  });
  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged, group,
          refresh);
  refresh();
  refreshBehavior();
  return group;
}

QWidget *SettingsPage::createAccessibilitySection() {
  Section section = makeSection(I18n::text(QStringLiteral("settings.category.accessibility")), I18n::text(QStringLiteral("settings.accessibility.description")));
  section.layout->addWidget(placeholderPanel(section.page, BrowserIcon::Accessibility, I18n::text(QStringLiteral("settings.accessibility.placeholder_title")), I18n::text(QStringLiteral("settings.accessibility.placeholder_desc"))));
  section.layout->addStretch(); return section.page;
}

QWidget *SettingsPage::createSystemSection() {
  Section section = makeSection(I18n::text(QStringLiteral("settings.category.system")), I18n::text(QStringLiteral("settings.system.description")));

  auto *card = makeCard(section.page, I18n::text(QStringLiteral("settings.system.runtime_card")));
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.system.profile_storage")), I18n::text(QStringLiteral("settings.system.profile_storage_desc")), nullptr, BrowserIcon::Settings, true));
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.system.security_policy")), I18n::text(QStringLiteral("settings.system.security_policy_desc")), nullptr));
  auto *defaultBrowserBtn = new QPushButton(I18n::text(QStringLiteral("app.make_default")), card);
  defaultBrowserBtn->setObjectName(QStringLiteral("settings-make-default-browser"));
  defaultBrowserBtn->setAccessibleName(I18n::text(QStringLiteral("app.make_default_title")));
  connect(defaultBrowserBtn, &QPushButton::clicked, this, [this] {
    auto *integration = new dalinira::core::SystemDefaultBrowserIntegration(this);
    integration->requestDefaultBrowser([this, integration](dalinira::core::DefaultBrowserResult result) {
      integration->deleteLater();
      if (result == dalinira::core::DefaultBrowserResult::Success
          || result == dalinira::core::DefaultBrowserResult::AlreadyDefault) {
        QMessageBox::information(this, I18n::text(QStringLiteral("app.default_browser_title")),
                                 I18n::text(QStringLiteral("app.default_browser_done")));
      } else {
        QMessageBox::information(this, I18n::text(QStringLiteral("app.default_browser_title")),
                                 I18n::text(QStringLiteral("app.default_browser_manual")));
      }
    });
  });
  addRow(card, settingRow(card, I18n::text(QStringLiteral("app.default_browser_title")),
                          I18n::text(QStringLiteral("app.make_default_prompt")),
                          defaultBrowserBtn, BrowserIcon::Settings, true));
  section.layout->addWidget(card);

  section.layout->addStretch();
  return section.page;
}

QWidget *SettingsPage::createResetSection() {
  Section section = makeSection(I18n::text(QStringLiteral("settings.category.reset")), I18n::text(QStringLiteral("settings.reset.description")));
  auto *onboardingCard = makeCard(section.page, I18n::text(QStringLiteral("settings.reset.onboarding_card")));
  auto *reopenOnboarding = new QPushButton(
      I18n::text(QStringLiteral("settings.reset.onboarding_button")), onboardingCard);
  reopenOnboarding->setObjectName(QStringLiteral("settings-reopen-onboarding"));
  addRow(onboardingCard, settingRow(
      onboardingCard,
      I18n::text(QStringLiteral("settings.reset.onboarding_title")),
      I18n::text(QStringLiteral("settings.reset.onboarding_desc")),
      reopenOnboarding,
      BrowserIcon::Settings,
      true));
  section.layout->addWidget(onboardingCard);

  auto *card = makeCard(section.page, I18n::text(QStringLiteral("settings.appearance.new_tab_card")));
  auto *reset = new QPushButton(I18n::text(QStringLiteral("settings.appearance.reset_new_tab_accessible")), card); reset->setProperty("danger", true);
  addRow(card, settingRow(card, I18n::text(QStringLiteral("settings.appearance.reset_new_tab")), I18n::text(QStringLiteral("settings.reset.appearance_desc")), reset, BrowserIcon::Reset, true));
  section.layout->addWidget(card);

  auto *perfCard = makeCard(section.page, I18n::text(QStringLiteral("settings.reset.performance_card")));
  auto *resetPerf = new QPushButton(I18n::text(QStringLiteral("settings.reset.performance_button")), perfCard);
  resetPerf->setProperty("danger", true);
  addRow(perfCard, settingRow(
      perfCard,
      I18n::text(QStringLiteral("settings.reset.performance_title")),
      I18n::text(QStringLiteral("settings.reset.performance_desc")),
      resetPerf,
      BrowserIcon::Performance,
      true));
  section.layout->addWidget(perfCard);
  section.layout->addStretch();

  connect(reset, &QPushButton::clicked, this, &SettingsPage::appearanceResetRequested);
  connect(reopenOnboarding, &QPushButton::clicked, this, [this] {
    if (hooks_.reopenOnboarding) hooks_.reopenOnboarding();
  });
  connect(resetPerf, &QPushButton::clicked, this, [this] {
    auto *pm = hooks_.performanceManager ? hooks_.performanceManager() : nullptr;
    if (pm) {
      pm->setPolicyMode(dalinira::PerformancePolicyMode::Balanced);
      pm->setDiscardEnabled(true);
      pm->setSiteAllowlist({});
      pm->setSleepAfterMs(0);
      pm->setSleepMediaTabs(false);
    } else {
      QSettings s;
      s.setValue(QStringLiteral("performance/policyMode"), QStringLiteral("balanced"));
      s.setValue(QStringLiteral("performance/discardEnabled"), true);
      s.remove(QStringLiteral("performance/siteAllowlist"));
      s.remove(QStringLiteral("performance/sleepAfterSeconds"));
      s.remove(QStringLiteral("performance/sleepMediaTabs"));
    }
    refreshPreferences();
  });
  return section.page;
}

QWidget *SettingsPage::createListeningSection() {
  Section section = makeSection(I18n::text(QStringLiteral("settings.pulse.title")), I18n::text(QStringLiteral("settings.pulse.description")));

  auto *settings = new SongFinderSettings(section.page);

  // Card 1: Platform & Hassasiyet
  auto *card1 = makeCard(section.page, I18n::text(QStringLiteral("settings.pulse.platform_card")));

  auto *platformCombo = new QComboBox(card1);
  platformCombo->setObjectName(QStringLiteral("settings-listen-platform"));
  platformCombo->addItem(QStringLiteral("YouTube"), QStringLiteral("youtube"));
  platformCombo->addItem(QStringLiteral("YouTube Music"), QStringLiteral("ytmusic"));
  platformCombo->setCurrentIndex(settings->openPlatform() == SongFinderSettings::OpenPlatform::YouTubeMusic ? 1 : 0);
  connect(platformCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [settings](int idx) {
    settings->setOpenPlatform(idx == 1 ? SongFinderSettings::OpenPlatform::YouTubeMusic : SongFinderSettings::OpenPlatform::YouTube);
    settings->save();
  });
  addRow(card1, settingRow(card1, I18n::text(QStringLiteral("pulse.open_found_song")), I18n::text(QStringLiteral("pulse.open_found_song_desc")), platformCombo));

  auto *sensitivityCombo = new QComboBox(card1);
  sensitivityCombo->setObjectName(QStringLiteral("settings-listen-sensitivity"));
  sensitivityCombo->addItem(I18n::text(QStringLiteral("pulse.sensitivity_normal")), QStringLiteral("normal"));
  sensitivityCombo->addItem(I18n::text(QStringLiteral("pulse.sensitivity_background")), QStringLiteral("background"));
  sensitivityCombo->addItem(I18n::text(QStringLiteral("pulse.sensitivity_max")), QStringLiteral("max"));
  sensitivityCombo->addItem(I18n::text(QStringLiteral("common.custom")), QStringLiteral("custom"));
  int sIdx = 1;
  switch (settings->sensitivityMode()) {
    case SongFinderSettings::SensitivityMode::Normal: sIdx = 0; break;
    case SongFinderSettings::SensitivityMode::Background: sIdx = 1; break;
    case SongFinderSettings::SensitivityMode::MaxAccuracy: sIdx = 2; break;
    case SongFinderSettings::SensitivityMode::Custom: sIdx = 3; break;
  }
  sensitivityCombo->setCurrentIndex(sIdx);

  auto *intervalSpin = new QSpinBox(card1);
  intervalSpin->setObjectName(QStringLiteral("settings-listen-interval"));
  intervalSpin->setRange(1, 120);
  intervalSpin->setSuffix(QStringLiteral(" sn"));
  intervalSpin->setValue(settings->requestIntervalSecs());

  auto *bufferSpin = new QSpinBox(card1);
  bufferSpin->setObjectName(QStringLiteral("settings-listen-buffer"));
  bufferSpin->setRange(4, 30);
  bufferSpin->setSuffix(QStringLiteral(" sn"));
  bufferSpin->setValue(settings->bufferSizeSecs());

  connect(sensitivityCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [settings, intervalSpin, bufferSpin](int idx) {
    SongFinderSettings::SensitivityMode mode = SongFinderSettings::SensitivityMode::Custom;
    if (idx == 0) { mode = SongFinderSettings::SensitivityMode::Normal; intervalSpin->setValue(8); bufferSpin->setValue(10); }
    else if (idx == 1) { mode = SongFinderSettings::SensitivityMode::Background; intervalSpin->setValue(6); bufferSpin->setValue(12); }
    else if (idx == 2) { mode = SongFinderSettings::SensitivityMode::MaxAccuracy; intervalSpin->setValue(6); bufferSpin->setValue(16); }
    settings->setSensitivityMode(mode);
    settings->save();
  });

  connect(intervalSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [settings](int val) {
    settings->setRequestIntervalSecs(val);
    settings->save();
  });

  connect(bufferSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [settings](int val) {
    settings->setBufferSizeSecs(val);
    settings->save();
  });

  addRow(card1, settingRow(card1, I18n::text(QStringLiteral("pulse.sensitivity")), I18n::text(QStringLiteral("pulse.sensitivity_desc")), sensitivityCombo));
  addRow(card1, settingRow(card1, I18n::text(QStringLiteral("pulse.request_interval")), I18n::text(QStringLiteral("pulse.request_interval_desc")), intervalSpin));
  addRow(card1, settingRow(card1, I18n::text(QStringLiteral("pulse.buffer_size")), I18n::text(QStringLiteral("pulse.buffer_size_desc")), bufferSpin));
  section.layout->addWidget(card1);

  // Card 2: Davranışlar
  auto *card2 = makeCard(section.page, I18n::text(QStringLiteral("settings.pulse.behavior_card")));

  auto *noDuplicatesCheck = new QCheckBox(card2);
  noDuplicatesCheck->setObjectName(QStringLiteral("settings-listen-noduplicates"));
  noDuplicatesCheck->setChecked(settings->noDuplicates());
  connect(noDuplicatesCheck, &QCheckBox::toggled, this, [settings](bool checked) {
    settings->setNoDuplicates(checked);
    settings->save();
  });
  addRow(card2, settingRow(card2, I18n::text(QStringLiteral("pulse.skip_duplicates")), I18n::text(QStringLiteral("pulse.skip_duplicates_desc")), noDuplicatesCheck));

  auto *webFallbackCheck = new QCheckBox(card2);
  webFallbackCheck->setObjectName(QStringLiteral("settings-listen-webfallback"));
  webFallbackCheck->setChecked(settings->webMetadataFallback());
  connect(webFallbackCheck, &QCheckBox::toggled, this, [settings](bool checked) {
    settings->setWebMetadataFallback(checked);
    settings->save();
  });
  addRow(card2, settingRow(card2, I18n::text(QStringLiteral("pulse.web_tab_fallback")), I18n::text(QStringLiteral("pulse.web_tab_fallback_desc")), webFallbackCheck));

  auto *autoStopCheck = new QCheckBox(card2);
  autoStopCheck->setObjectName(QStringLiteral("settings-listen-autostop"));
  autoStopCheck->setChecked(settings->autoStopOnResult());
  connect(autoStopCheck, &QCheckBox::toggled, this, [settings](bool checked) {
    settings->setAutoStopOnResult(checked);
    settings->save();
  });
  addRow(card2, settingRow(card2, I18n::text(QStringLiteral("pulse.stop_on_found")), I18n::text(QStringLiteral("pulse.stop_on_found_desc")), autoStopCheck));

  auto *autoOpenCheck = new QCheckBox(card2);
  autoOpenCheck->setObjectName(QStringLiteral("settings-listen-autoopen"));
  autoOpenCheck->setChecked(settings->autoOpenOnResult());
  connect(autoOpenCheck, &QCheckBox::toggled, this, [settings](bool checked) {
    settings->setAutoOpenOnResult(checked);
    settings->save();
  });
  addRow(card2, settingRow(card2, I18n::text(QStringLiteral("pulse.auto_search_on_found")), I18n::text(QStringLiteral("pulse.auto_search_on_found_desc")), autoOpenCheck));

  auto *rememberDeviceCheck = new QCheckBox(card2);
  rememberDeviceCheck->setObjectName(QStringLiteral("settings-listen-rememberdevice"));
  rememberDeviceCheck->setChecked(settings->rememberAudioDevice());
  connect(rememberDeviceCheck, &QCheckBox::toggled, this, [settings](bool checked) {
    settings->setRememberAudioDevice(checked);
    settings->save();
  });
  addRow(card2, settingRow(card2, I18n::text(QStringLiteral("pulse.remember_source")), I18n::text(QStringLiteral("pulse.remember_source_desc")), rememberDeviceCheck));

  auto *autoPruneCheck = new QCheckBox(card2);
  autoPruneCheck->setObjectName(QStringLiteral("settings-listen-autoprune"));
  autoPruneCheck->setChecked(settings->autoPruneHistory());
  connect(autoPruneCheck, &QCheckBox::toggled, this, [settings](bool checked) {
    settings->setAutoPruneHistory(checked);
    settings->save();
  });
  addRow(card2, settingRow(card2, I18n::text(QStringLiteral("pulse.limit_history")), I18n::text(QStringLiteral("pulse.limit_history_desc")), autoPruneCheck));

  section.layout->addWidget(card2);
  section.layout->addStretch();
  return section.page;
}

QWidget *SettingsPage::createAboutSection() {
  Section section = makeSection(I18n::text(QStringLiteral("settings.about.title")), I18n::text(QStringLiteral("settings.about.description")));
  auto *card = makeCard(section.page);
  auto *about = new QWidget(card);
  auto *layout = new QHBoxLayout(about);
  layout->setContentsMargins(24, 22, 24, 22);
  layout->setSpacing(20);

  auto *logo = new QLabel(about);
  logo->setPixmap(qApp->windowIcon().pixmap(72, 72));
  logo->setFixedSize(76, 76);
  logo->setAccessibleName(I18n::text(QStringLiteral("settings.about.logo")));

  // "Gecko <milestone>" from the running host's runtime.
  auto *backend = dalinira::engine::EngineBackend::instance();
  const QString engine = backend && !backend->versionString().isEmpty() ? backend->versionString() : QStringLiteral("Gecko");

  auto *details = new QLabel(about);
  dalinira::i18n::bindText(details, QStringLiteral("settings.about.details_html"),
                           {QStringLiteral(DALINIRA_BROWSER_VERSION), engine, QString::fromLatin1(qVersion())});
  details->setObjectName(QStringLiteral("settings-about-details"));
  details->setWordWrap(true);
  const auto navigateToAboutUrl = [this](const QUrl &url) { emit navigateRequested(url); };
  dalinira::about_links::wireLabel(details, this, navigateToAboutUrl);

  layout->addWidget(logo, 0, Qt::AlignTop);
  layout->addWidget(details, 1);
  addRow(card, about);
  section.layout->addWidget(card);

  // GitHub Hızlı Bağlantılar Kartı
  auto *linksCard = makeCard(section.page, I18n::text(QStringLiteral("settings.about.developer_card")));
  auto *btnContainer = new QWidget(linksCard);
  auto *btnLayout = new QHBoxLayout(btnContainer);
  btnLayout->setContentsMargins(18, 12, 18, 14);
  btnLayout->setSpacing(12);

  auto *profileBtn = new QPushButton(I18n::text(QStringLiteral("settings.about.github_profile")), linksCard);
  profileBtn->setObjectName(QStringLiteral("settings-about-github-profile"));
  profileBtn->setIcon(BrowserIcons::icon(BrowserIcon::Privacy));
  profileBtn->setCursor(Qt::PointingHandCursor);
  profileBtn->setStyleSheet(QStringLiteral(
      "QPushButton {"
      "  background-color: #21262d;"
      "  color: #c9d1d9;"
      "  border: 1px solid #30363d;"
      "  border-radius: 8px;"
      "  padding: 8px 16px;"
      "  font-weight: 600;"
      "  font-size: 13px;"
      "}"
      "QPushButton:hover {"
      "  background-color: #30363d;"
      "  color: #ffffff;"
      "  border-color: #8b949e;"
      "}"));
  dalinira::about_links::wireButton(profileBtn, dalinira::about_links::Destination::GitHubProfile,
                                    this, navigateToAboutUrl);

  auto *repoBtn = new QPushButton(I18n::text(QStringLiteral("settings.about.github_repo")), linksCard);
  repoBtn->setObjectName(QStringLiteral("settings-primary-pill-btn"));
  repoBtn->setIcon(BrowserIcons::icon(BrowserIcon::Save));
  repoBtn->setCursor(Qt::PointingHandCursor);
  dalinira::about_links::wireButton(repoBtn, dalinira::about_links::Destination::Repository,
                                    this, navigateToAboutUrl);

  btnLayout->addWidget(profileBtn);
  btnLayout->addWidget(repoBtn);
  btnLayout->addStretch();
  addRow(linksCard, btnContainer);

  section.layout->addWidget(linksCard);

  auto *feedbackCard = makeCard(section.page, I18n::text(QStringLiteral("settings.about.feedback_card")));
  auto *feedbackContainer = new QWidget(feedbackCard);
  auto *feedbackLayout = new QVBoxLayout(feedbackContainer);
  feedbackLayout->setContentsMargins(18, 12, 18, 14);
  feedbackLayout->setSpacing(10);

  auto *feedbackButtons = new QWidget(feedbackContainer);
  auto *feedbackButtonsLayout = new QHBoxLayout(feedbackButtons);
  feedbackButtonsLayout->setContentsMargins(0, 0, 0, 0);
  feedbackButtonsLayout->setSpacing(12);

  auto *bugReport = new QPushButton(
      I18n::text(QStringLiteral("settings.about.feedback_bug_report")), feedbackButtons);
  bugReport->setObjectName(QStringLiteral("settings-feedback-bug-report"));
  bugReport->setCursor(Qt::PointingHandCursor);
  bugReport->setAccessibleName(bugReport->text());

  auto *featureRequest = new QPushButton(
      I18n::text(QStringLiteral("settings.about.feedback_feature_request")), feedbackButtons);
  featureRequest->setObjectName(QStringLiteral("settings-feedback-feature-request"));
  featureRequest->setCursor(Qt::PointingHandCursor);
  featureRequest->setAccessibleName(featureRequest->text());

  auto *sendEmail = new QPushButton(
      I18n::text(QStringLiteral("settings.about.feedback_send_email")), feedbackButtons);
  sendEmail->setObjectName(QStringLiteral("settings-feedback-send-email"));
  sendEmail->setCursor(Qt::PointingHandCursor);
  sendEmail->setAccessibleName(sendEmail->text());
  sendEmail->setToolTip(dalinira::about_links::feedbackEmailAddress());
  sendEmail->setIcon(BrowserIcons::icon(BrowserIcon::Mail));  // follows the theme
  sendEmail->setIconSize(QSize(16, 16));

  feedbackButtonsLayout->addWidget(bugReport);
  feedbackButtonsLayout->addWidget(featureRequest);
  feedbackButtonsLayout->addWidget(sendEmail);
  feedbackButtonsLayout->addStretch();

  auto *privacyNote = new QLabel(
      I18n::text(QStringLiteral("settings.about.feedback_privacy_note")), feedbackContainer);
  privacyNote->setObjectName(QStringLiteral("settings-row-description"));
  privacyNote->setWordWrap(true);

  feedbackLayout->addWidget(feedbackButtons);
  feedbackLayout->addWidget(privacyNote);
  addRow(feedbackCard, feedbackContainer);
  section.layout->addWidget(feedbackCard);

  dalinira::about_links::wireButton(bugReport, dalinira::about_links::Destination::BugReport,
                                    this, navigateToAboutUrl);
  dalinira::about_links::wireButton(featureRequest,
                                    dalinira::about_links::Destination::FeatureRequest,
                                    this, navigateToAboutUrl);
  // Version and engine name only; the user reviews the draft and presses Send.
  dalinira::about_links::wireEmailButton(
      sendEmail, this,
      [engine] {
        return dalinira::about_links::emailUrl(
            I18n::text(QStringLiteral("settings.about.feedback_email_subject")),
            I18n::text(QStringLiteral("settings.about.feedback_email_body"))
                .arg(QStringLiteral(DALINIRA_BROWSER_VERSION), engine));
      },
      [this](const QUrl &url) { emit emailRequested(url); });

  section.layout->addStretch();
  return section.page;
}

void SettingsPage::applyFilter(const QString &query) {
  const QString term = query.trimmed().toCaseFolded();
  int firstMatchRow = -1;
  for (int contentIndex = 0; contentIndex < content_->count(); ++contentIndex) {
    // Keywords follow the active UI language; English keywords always match
    // too, so a search typed in English works in every language.
    const QString keywords = searchKeywords_.value(contentIndex);
    const QString keywordKey = dalinira::i18n::LanguageManager::instance().keyForText(keywords);
    QString searchable = keywordKey.isEmpty()
        ? keywords
        : I18n::text(keywordKey) + QLatin1Char(' ')
              + dalinira::i18n::LanguageManager::instance().translateIn(QStringLiteral("en"), keywordKey);
    const int row = contentSidebarRows_.value(contentIndex, -1);
    if (row >= 0) searchable += QLatin1Char(' ') + sidebar_->item(row)->text();
    if (!term.isEmpty()) ensureSection(contentIndex);  // search includes labels in every category
    QWidget *page = content_->widget(contentIndex);
    for (const QLabel *label : page->findChildren<QLabel *>()) searchable += QLatin1Char(' ') + label->text();
    for (const QAbstractButton *button : page->findChildren<QAbstractButton *>()) searchable += QLatin1Char(' ') + button->text();
    for (const QComboBox *box : page->findChildren<QComboBox *>()) for (int option = 0; option < box->count(); ++option) searchable += QLatin1Char(' ') + box->itemText(option);
    for (const QLineEdit *edit : page->findChildren<QLineEdit *>()) searchable += QLatin1Char(' ') + edit->placeholderText() + QLatin1Char(' ') + edit->text();
    const int sidebarRow = contentSidebarRows_.value(contentIndex, -1);
    const bool match = term.isEmpty() || searchable.toCaseFolded().contains(term);
    if (sidebarRow >= 0) sidebar_->item(sidebarRow)->setHidden(!match);
    if (match && firstMatchRow < 0) firstMatchRow = sidebarRow;
  }
  if (!term.isEmpty() && firstMatchRow >= 0) sidebar_->setCurrentRow(firstMatchRow);
}
