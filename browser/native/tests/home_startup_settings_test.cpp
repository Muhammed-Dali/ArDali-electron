#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>

#include <cassert>
#include <iostream>

#include "browser_icons.h"
#include "core/browser_policy.h"
#include "core/browser_profile_service.h"
#include "core/default_browser_integration.h"
#include "core/startup_preferences.h"
#include "desktop_tabs/tab_performance_manager.h"
#include "glow_toggle_switch.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include "browser_window.h"
#include "layout/browser_layout.h"
#include "layout/theme_catalog.h"
#include "newtab/gecko_new_tab_controller.h"
#include "newtab/new_tab_background_store.h"
#include "newtab/new_tab_html.h"
#include "session/session_store.h"
#include "settings/settings_page.h"

namespace {

void pumpEvents(int ms = 40) {
  QEventLoop loop;
  QTimer::singleShot(ms, &loop, &QEventLoop::quit);
  loop.exec();
}

void check(bool condition, const char *msg) {
  if (!condition) {
    std::cerr << "[FAIL] " << msg << std::endl;
    std::exit(1);
  }
}

void testStartupUrlValidationAndResolution() {
  using namespace dalinira::startup;

  QUrl out;
  QString err;
  // Valid URLs
  check(validateCustomStartUrl(QStringLiteral("example.com"), &out, &err) &&
            out == QUrl(QStringLiteral("https://example.com")),
        "bare domain normalizes to https");
  check(validateCustomStartUrl(QStringLiteral("https://dalinira.org/start"), &out, &err) &&
            out == QUrl(QStringLiteral("https://dalinira.org/start")),
        "https URL accepted");
  check(validateCustomStartUrl(QStringLiteral("http://localhost:8080/page"), &out, &err) &&
            out == QUrl(QStringLiteral("http://localhost:8080/page")),
        "http localhost with port accepted");
  check(validateCustomStartUrl(QStringLiteral("localhost:3000/app"), &out, &err) &&
            out == QUrl(QStringLiteral("https://localhost:3000/app")),
        "localhost:port without scheme accepted");

  // Dangerous & invalid URLs rejected
  check(!validateCustomStartUrl(QStringLiteral(""), &out, &err) &&
            err == QLatin1String("settings.home.custom_url_empty"),
        "empty URL rejected");
  for (const QString &unsafe : {
           QStringLiteral("javascript:alert(1)"),
           QStringLiteral("JAVASCRIPT:void(0)"),
           QStringLiteral("data:text/html,<h1>x</h1>"),
           QStringLiteral("file:///etc/passwd"),
           QStringLiteral("about:config"),
           QStringLiteral("chrome://settings"),
           QStringLiteral("blob:https://example.com/123"),
           QStringLiteral("vbscript:msgbox(1)"),
           QStringLiteral("ftp://example.com/file"),
       }) {
    err.clear();
    check(!validateCustomStartUrl(unsafe, &out, &err) &&
              err == QLatin1String("settings.home.custom_url_invalid_scheme"),
          "unsafe scheme rejected");
  }
  check(!validateCustomStartUrl(QStringLiteral("https://user:pass@example.com"), &out, &err),
        "credentials in URL rejected");
  check(!validateCustomStartUrl(QStringLiteral("not a url"), &out, &err),
        "invalid host rejected");

  // Independent resolution for New Windows vs New Tabs
  QSettings s;
  restoreHomepageDefaults(s);
  check(resolveNewWindowUrl(s, false) == defaultHomeUrl(), "default new window is DaliNira Home");
  check(resolveNewTabUrl(s, false) == defaultHomeUrl(), "default new tab is DaliNira Home");

  s.setValue(QString::fromLatin1(kNewWindowModeKey), QString::fromLatin1(kModeCustom));
  s.setValue(QString::fromLatin1(kNewWindowCustomUrlKey), QStringLiteral("https://example.org/"));
  s.setValue(QString::fromLatin1(kNewTabModeKey), QString::fromLatin1(kModeBlank));
  s.sync();

  check(resolveNewWindowUrl(s, false) == QUrl(QStringLiteral("https://example.org/")),
        "new window resolves custom URL");
  check(resolveNewTabUrl(s, false) == blankPageUrl(),
        "new tab independently resolves blank page");
  check(resolveNewWindowUrl(s, true) == defaultHomeUrl(),
        "incognito new window stays isolated on default home");
  check(resolveNewTabUrl(s, true) == defaultHomeUrl(),
        "incognito new tab stays isolated on default home");

  // Invalid custom URL falls back safely to default home
  s.setValue(QString::fromLatin1(kNewWindowCustomUrlKey), QStringLiteral("javascript:alert(1)"));
  s.sync();
  check(resolveNewWindowUrl(s, false) == defaultHomeUrl(),
        "corrupted/unsafe stored custom URL falls back safely");

  restoreHomepageDefaults(s);
  check(resolveNewWindowUrl(s, false) == defaultHomeUrl() &&
            resolveNewTabUrl(s, false) == defaultHomeUrl(),
        "restoreHomepageDefaults resets both targets");
  std::cout << "[PASS] Startup URL validation & independent window/tab resolution" << std::endl;
}

void testSessionRestorePersistence(const QString &profileDir) {
  SessionStore store(profileDir);
  QVector<SavedTab> input;
  SavedTab t1;
  t1.url = QUrl(QStringLiteral("https://example.com/"));
  t1.title = QStringLiteral("Example");
  t1.pinned = true;
  t1.active = false;
  SavedTab t2;
  t2.url = QUrl(QStringLiteral("https://mozilla.org/"));
  t2.title = QStringLiteral("Mozilla");
  t2.active = true;
  SavedTab t3;
  t3.url = QUrl(QStringLiteral("https://sleeping.example.com/"));
  t3.title = QStringLiteral("Sleeping");
  t3.sleeping = true;
  input << t1 << t2 << t3;

  check(store.saveSavedTabs(input), "SessionStore saved tabs");
  const QVector<SavedTab> loaded = store.load();
  check(loaded.size() == 3, "SessionStore loaded 3 tabs");
  check(loaded[0].pinned && loaded[0].url == t1.url, "pinned tab preserved");
  check(loaded[1].active && loaded[1].url == t2.url, "active tab preserved");
  check(loaded[2].sleeping && loaded[2].url == t3.url, "sleeping tab state preserved");
  std::cout << "[PASS] SessionStore save/restore with pinned & sleeping tabs" << std::endl;
}

void testHomeStartupSettingsUi(const QString &profileDir) {
  auto &lm = dalinira::i18n::LanguageManager::instance();
  lm.setLanguagePreference(QStringLiteral("tr"));

  // Verify Home SVG icon resource loads cleanly
  check(QFile::exists(BrowserIcons::resourcePath(BrowserIcon::Home)),
        "home.svg exists in Qt resources");
  const QPixmap homePm = BrowserIcons::icon(BrowserIcon::Home).pixmap(20, 20);
  check(!homePm.isNull() && homePm.width() > 0, "BrowserIcon::Home renders non-empty pixmap");

  BrowserPolicy policy;
  BrowserProfileService profile(profileDir, &policy, nullptr, false);
  profile.addBookmark(QUrl(QStringLiteral("https://keepme.example.com")), QStringLiteral("Keep Me"));

  int syncNewTabsCount = 0;
  int openCustomizerCount = 0;
  SettingsPage::Hooks hooks;
  hooks.syncNewTabs = [&syncNewTabsCount] { ++syncNewTabsCount; };
  hooks.openNewTabCustomizer = [&openCustomizerCount] { ++openCustomizerCount; };

  SettingsPage page(&profile, std::move(hooks));
  page.resize(1100, 820);
  page.show();
  pumpEvents(60);

  // 1 & 2. Startup sidebar item is first, titled "Ana Sayfa ve Başlangıç", with Home icon
  auto *sidebar = page.findChild<QListWidget *>(QStringLiteral("settings-sidebar"));
  check(sidebar != nullptr && sidebar->count() > 0, "sidebar exists");
  auto *firstItem = sidebar->item(0);
  check(firstItem && firstItem->text() == I18n::text(QStringLiteral("settings.category.startup")),
        "first sidebar item uses localized Home and startup title");
  check(firstItem->text() == QStringLiteral("Ana Sayfa ve Başlangıç"),
        "Turkish sidebar title is Ana Sayfa ve Başlangıç");
  check(!firstItem->icon().isNull(), "first sidebar item has icon");

  // 3. Default browser integration async check completes without crash
  {
    dalinira::core::SystemDefaultBrowserIntegration integration;
    bool callbackFired = false;
    integration.checkDefaultBrowser([&callbackFired](dalinira::core::DefaultBrowserStatus) {
      callbackFired = true;
    });
    for (int i = 0; i < 30 && !callbackFired; ++i) pumpEvents(25);
    check(callbackFired, "SystemDefaultBrowserIntegration::checkDefaultBrowser invokes callback");
  }

  // 4. Startup checkboxes persist
  auto *restoreCheck = page.findChild<QCheckBox *>(QStringLiteral("settings-startup-restore-session"));
  auto *alwaysCheck = page.findChild<QCheckBox *>(QStringLiteral("settings-startup-always-check-default"));
  check(restoreCheck != nullptr && alwaysCheck != nullptr, "startup checkboxes exist");
  restoreCheck->setChecked(false);
  check(!QSettings().value(QStringLiteral("browser/restoreSession"), true).toBool(),
        "restoreSession=false persisted");
  restoreCheck->setChecked(true);
  check(QSettings().value(QStringLiteral("browser/restoreSession"), false).toBool(),
        "restoreSession=true persisted");

  alwaysCheck->setChecked(false);
  check(QSettings().value(QString::fromLatin1(dalinira::core::kDefaultBrowserPromptDisabledKey), false).toBool(),
        "disabling alwaysCheck sets defaultBrowserPromptDisabled=true");
  alwaysCheck->setChecked(true);
  check(!QSettings().value(QString::fromLatin1(dalinira::core::kDefaultBrowserPromptDisabledKey), true).toBool(),
        "enabling alwaysCheck sets defaultBrowserPromptDisabled=false");

  // 6, 7, 8. Homepage new windows & new tabs + custom URL validation
  auto *winCombo = page.findChild<QComboBox *>(QStringLiteral("settings-homepage-new-windows"));
  auto *tabCombo = page.findChild<QComboBox *>(QStringLiteral("settings-homepage-new-tabs"));
  auto *winUrl = page.findChild<QLineEdit *>(QStringLiteral("settings-homepage-new-windows-url"));
  auto *winSave = page.findChild<QPushButton *>(QStringLiteral("settings-homepage-new-windows-save"));
  auto *tabUrl = page.findChild<QLineEdit *>(QStringLiteral("settings-homepage-new-tabs-url"));
  auto *tabSave = page.findChild<QPushButton *>(QStringLiteral("settings-homepage-new-tabs-save"));
  check(winCombo && tabCombo && winUrl && winSave && tabUrl && tabSave,
        "homepage controls exist");

  winCombo->setCurrentIndex(winCombo->findData(QStringLiteral("custom")));
  winUrl->setText(QStringLiteral("javascript:alert(1)"));
  winSave->click();
  check(QSettings().value(QStringLiteral("browser/newWindowCustomUrl")).toString().isEmpty(),
        "unsafe javascript: URL not persisted from UI");

  winUrl->setText(QStringLiteral("example.com/home"));
  winSave->click();
  check(QSettings().value(QStringLiteral("browser/newWindowCustomUrl")).toString() ==
            QStringLiteral("https://example.com/home"),
        "valid custom new-window URL persisted");

  tabCombo->setCurrentIndex(tabCombo->findData(QStringLiteral("blank")));
  check(dalinira::startup::resolveNewTabUrl() == QUrl(QStringLiteral("about:blank")),
        "new tab mode set to blank independently");
  check(dalinira::startup::resolveNewWindowUrl() == QUrl(QStringLiteral("https://example.com/home")),
        "new window custom URL unaffected by new tab change");

  // 9. Restore defaults resets only homepage/newtab settings, preserves bookmarks & restoreSession
  QPushButton *restoreBtn = nullptr;
  for (auto *btn : page.findChildren<QPushButton *>()) {
    if (btn->property("daliniraHomeRestoreDefaults").toBool()) restoreBtn = btn;
  }
  check(restoreBtn != nullptr, "restore defaults button exists");
  restoreBtn->click();
  check(dalinira::startup::resolveNewWindowUrl() == dalinira::startup::defaultHomeUrl(),
        "new window reset to default");
  check(dalinira::startup::resolveNewTabUrl() == dalinira::startup::defaultHomeUrl(),
        "new tab reset to default");
  check(profile.bookmarkItems().size() == 1, "bookmarks preserved on homepage restore defaults");
  check(QSettings().value(QStringLiteral("browser/restoreSession"), false).toBool(),
        "restoreSession preserved on homepage restore defaults");

  // 10 & 11. DaliNira Home content sync with GeckoNewTabController keys
  auto *searchToggle = page.findChild<QCheckBox *>(QStringLiteral("settings-home-search-toggle"));
  auto *shortcutsToggle = page.findChild<QCheckBox *>(QStringLiteral("settings-home-shortcuts-toggle"));
  auto *rowsCombo = page.findChild<QComboBox *>(QStringLiteral("settings-home-shortcut-rows"));
  auto *widgetsToggle = page.findChild<QCheckBox *>(QStringLiteral("settings-home-widgets-toggle"));
  auto *clockCheck = page.findChild<QCheckBox *>(QStringLiteral("settings-home-widget-clock"));
  auto *bookmarksCheck = page.findChild<QCheckBox *>(QStringLiteral("settings-home-widget-bookmarks"));
  auto *recentCheck = page.findChild<QCheckBox *>(QStringLiteral("settings-home-widget-recent"));
  auto *downloadsCheck = page.findChild<QCheckBox *>(QStringLiteral("settings-home-widget-downloads"));
  auto *sleepingCheck = page.findChild<QCheckBox *>(QStringLiteral("settings-home-widget-sleeping"));
  auto *widgetSizeCombo = page.findChild<QComboBox *>(QStringLiteral("settings-home-widget-size"));
  auto *widgetPosCombo = page.findChild<QComboBox *>(QStringLiteral("settings-home-widget-position"));
  check(searchToggle && shortcutsToggle && rowsCombo && widgetsToggle &&
            clockCheck && bookmarksCheck && recentCheck && downloadsCheck && sleepingCheck &&
            widgetSizeCombo && widgetPosCombo,
        "DaliNira Home controls exist");
  check(!downloadsCheck->isChecked(), "downloads card defaults to off");

  const int beforeSync = syncNewTabsCount;
  searchToggle->setChecked(false);
  check(!QSettings().value(QStringLiteral("ui_gecko/browser/geckoNewTab/searchVisible"), true).toBool(),
        "searchVisible synced to GeckoNewTabController key");
  shortcutsToggle->setChecked(false);
  check(!QSettings().value(QStringLiteral("ui_gecko/browser/showFrequentSites"), true).toBool(),
        "showFrequentSites synced");
  shortcutsToggle->setChecked(true);
  rowsCombo->setCurrentIndex(rowsCombo->findData(1));
  check(QSettings().value(QStringLiteral("ui_gecko/browser/geckoNewTab/shortcutRows"), 2).toInt() == 1,
        "shortcutRows=1 synced");

  bookmarksCheck->setChecked(true);
  recentCheck->setChecked(true);
  sleepingCheck->setChecked(true);
  downloadsCheck->setChecked(true);
  downloadsCheck->setChecked(false);
  clockCheck->setChecked(false);
  widgetSizeCombo->setCurrentIndex(widgetSizeCombo->findData(QStringLiteral("medium")));
  widgetPosCombo->setCurrentIndex(widgetPosCombo->findData(QStringLiteral("left")));
  check(QSettings().value(QStringLiteral("ui_gecko/browser/geckoNewTab/showBookmarksWidget"), false).toBool(),
        "showBookmarksWidget synced");
  check(QSettings().value(QStringLiteral("ui_gecko/browser/geckoNewTab/showRecentWidget"), false).toBool(),
        "showRecentWidget synced");
  check(QSettings().value(QStringLiteral("ui_gecko/browser/geckoNewTab/showSleepingWidget"), false).toBool(),
        "showSleepingWidget synced");
  check(!QSettings().value(QStringLiteral("ui_gecko/browser/showDownloadsCard"), true).toBool(),
        "showDownloadsCard synced");
  check(!QSettings().value(QStringLiteral("ui_gecko/browser/geckoNewTab/clock"), true).toBool(),
        "clock synced");
  check(QSettings().value(QStringLiteral("ui_gecko/browser/geckoNewTab/widgetSize")).toString() ==
            QStringLiteral("medium"),
        "widgetSize synced");
  check(QSettings().value(QStringLiteral("ui_gecko/browser/geckoNewTab/widgetPosition")).toString() ==
            QStringLiteral("left"),
        "widgetPosition synced");
  check(syncNewTabsCount > beforeSync, "syncNewTabs hook invoked on Home changes");

  // External change in QSettings reflects back via refreshPreferences()
  QSettings().setValue(QStringLiteral("ui_gecko/browser/geckoNewTab/showBookmarksWidget"), false);
  page.refreshPreferences();
  check(!bookmarksCheck->isChecked(), "refreshPreferences reflects external New Tab change");

  // Open customizer button invokes hook
  QPushButton *openCustBtn = nullptr;
  for (auto *btn : page.findChildren<QPushButton *>()) {
    if (btn->property("daliniraHomeOpenCustomizer").toBool()) openCustBtn = btn;
  }
  check(openCustBtn != nullptr, "open customizer button exists");
  openCustBtn->click();
  check(openCustomizerCount == 1, "openNewTabCustomizer hook invoked");

  // 11b. Recent-visited widget card & Settings clear brush button (clears ONLY recent widget, preserves full history)
  profile.recordHistory(QUrl(QStringLiteral("https://example.org/one")),
                        QStringLiteral("Example One"), false, QStringLiteral("gecko"));
  profile.recordHistory(QUrl(QStringLiteral("https://example.net/two")),
                        QStringLiteral("Example Two"), false, QStringLiteral("gecko"));
  check(GeckoNewTabController::recentVisitedWidgetEntries(&profile).size() == 2,
        "recentVisitedWidgetEntries exposes recorded visits before clearing");
  page.refreshPreferences();

  QPushButton *clearRecentBtn = nullptr;
  for (auto *btn : page.findChildren<QPushButton *>()) {
    if (btn->property("daliniraHomeClearRecent").toBool()) clearRecentBtn = btn;
  }
  check(clearRecentBtn != nullptr, "Home & Startup recent clear brush button exists");
  check(!clearRecentBtn->icon().isNull(), "clear recent button carries monochrome Brush icon");
  check(clearRecentBtn->isEnabled(), "clear recent button enabled when recent visits exist");

  const int syncBeforeClear = syncNewTabsCount;
  clearRecentBtn->click();
  check(syncNewTabsCount == syncBeforeClear + 1, "clear recent button invokes syncNewTabs");
  check(!clearRecentBtn->isEnabled(), "clear recent button disables once list is empty");
  check(GeckoNewTabController::recentVisitedWidgetEntries(&profile).isEmpty(),
        "recent-visited widget list is empty after clearing");
  check(profile.recentHistory().size() == 2,
        "clearing recent widget preserves full browser history");
  check(profile.bookmarkItems().size() == 1,
        "clearing recent widget preserves bookmarks");

  // New visits recorded after clearing reappear even within the same second
  profile.recordHistory(QUrl(QStringLiteral("https://example.com/fresh")),
                        QStringLiteral("Fresh Visit"), false, QStringLiteral("gecko"));
  const auto afterFresh = GeckoNewTabController::recentVisitedWidgetEntries(&profile);
  check(afterFresh.size() == 1 && afterFresh.first().url == QUrl(QStringLiteral("https://example.com/fresh")),
        "new visit after clearing appears in recent widget while older visits stay cleared");
  page.refreshPreferences();
  check(clearRecentBtn->isEnabled(), "refreshPreferences re-enables clear recent button on new visits");

  // Verify New Tab HTML contains the top-right brush clear button on the recent widget card
  const QString newTabMarkup = newTabHtml(
      QStringLiteral("Google"), {}, {}, 0, false, {}, NewTabTransport::GeckoDocument);
  check(newTabMarkup.contains(QStringLiteral("id=\"recent-widget-clear\"")) &&
            newTabMarkup.contains(QStringLiteral("class=\"widget-action-btn\"")) &&
            newTabMarkup.contains(QStringLiteral("id=\"recent-widget-clear-drawer\"")),
        "New Tab HTML includes top-right recent-widget-clear brush button and drawer clear button");
  check(!BrowserIcons::icon(BrowserIcon::Brush).pixmap(QSize(16, 16)).isNull(),
        "BrowserIcon::Brush renders a valid monochrome pixmap");

  // 12. Light and Dark theme switching
  dalinira::layout::applyApplicationTheme(qobject_cast<QApplication *>(qApp), dalinira::layout::AppearanceTheme::Light);
  page.refreshAppearance();
  pumpEvents(20);
  check(dalinira::layout::applicationUsesLightTheme(), "Light theme applied");

  dalinira::layout::applyApplicationTheme(qobject_cast<QApplication *>(qApp), dalinira::layout::AppearanceTheme::Dark);
  page.refreshAppearance();
  pumpEvents(20);
  check(!dalinira::layout::applicationUsesLightTheme(), "Dark theme applied");

  // 13. All 4 languages (TR / EN / FR / AR + RTL)
  const QList<QPair<QString, QString>> expectedTitles = {
      {QStringLiteral("tr"), QStringLiteral("Ana Sayfa ve Başlangıç")},
      {QStringLiteral("en"), QStringLiteral("Home and startup")},
      {QStringLiteral("fr"), QStringLiteral("Accueil et démarrage")},
      {QStringLiteral("ar"), QStringLiteral("الصفحة الرئيسية وبدء التشغيل")},
  };
  for (const auto &[lang, expected] : expectedTitles) {
    lm.setLanguagePreference(lang);
    pumpEvents(20);
    check(sidebar->item(0)->text() == expected, "sidebar item translates cleanly across all 4 languages");
    check(winCombo->itemText(0) == I18n::text(QStringLiteral("settings.home.option_dalinira_home")),
          "homepage combo retranslates cleanly");
    if (lang == QLatin1String("ar")) {
      // DaliNira keeps Qt::LeftToRight globally (enforced by localization_ui_test);
      // also verify the Home & Startup layout stays valid when mirrored to RTL.
      check(qApp->layoutDirection() == Qt::LeftToRight, "DaliNira global LTR policy preserved");
      page.setLayoutDirection(Qt::RightToLeft);
      pumpEvents(15);
      check(page.isRightToLeft() && sidebar->isVisible() && winCombo->isVisible(),
            "Arabic Home & Startup layout remains valid in RTL");
      page.setLayoutDirection(Qt::LeftToRight);
    } else {
      check(qApp->layoutDirection() == Qt::LeftToRight, "LTR languages keep LeftToRight");
    }
  }

  // 14. Small window layout check
  lm.setLanguagePreference(QStringLiteral("tr"));
  page.resize(720, 540);
  pumpEvents(20);
  check(page.width() == 720 && sidebar->isVisible(), "compact window layout stays valid");
  std::cout << "[PASS] Home & Startup SettingsPage UI, sync, themes, 4 languages & RTL" << std::endl;
}

void testNewTabCentralizedThemeSync() {
  using namespace dalinira::layout;
  auto *app = qobject_cast<QApplication *>(qApp);
  check(app != nullptr, "QApplication instance available");

  // Seed user wallpaper/gradient & widget customizations; theme switches must preserve all of them.
  {
    QSettings s;
    s.setValue(QStringLiteral("ui_gecko/browser/backgroundSource"), QStringLiteral("gradient-sunset"));
    s.setValue(QStringLiteral("ui_gecko/browser/backgroundVisible"), true);
    s.setValue(QStringLiteral("ui_gecko/browser/geckoNewTab/theme"), QStringLiteral("flow"));
    s.setValue(QStringLiteral("ui_gecko/browser/geckoNewTab/widgetSize"), QStringLiteral("medium"));
    s.setValue(QStringLiteral("ui_gecko/browser/geckoNewTab/widgetPosition"), QStringLiteral("left"));
    // Plant a stale legacy appTheme key to verify single source of truth ignores it.
    s.setValue(QStringLiteral("ui_gecko/browser/geckoNewTab/appTheme"), QStringLiteral("dark"));
    s.sync();
  }

  // 1. Explicit Light theme
  setPersistedAppearanceTheme(AppearanceTheme::Light);
  applyApplicationTheme(app, AppearanceTheme::Light);
  check(applicationUsesLightTheme(), "Light theme sets applicationUsesLightTheme() == true");
  {
    const QJsonObject visual = GeckoNewTabController::currentVisualState();
    check(visual.value(QStringLiteral("appTheme")).toString() == QStringLiteral("light"),
          "Gecko visual appTheme is light");
    check(visual.value(QStringLiteral("resolvedAppTheme")).toString() == QStringLiteral("light"),
          "Gecko visual resolvedAppTheme is light");
    check(visual.value(QStringLiteral("backgroundSource")).toString() == QStringLiteral("gradient-sunset"),
          "Light theme preserves selected gradient wallpaper");
    check(visual.value(QStringLiteral("backgroundVisible")).toBool() == true,
          "Light theme preserves backgroundVisible");
    check(visual.value(QStringLiteral("theme")).toString() == QStringLiteral("flow"),
          "Light theme preserves flow background mode");
    check(visual.value(QStringLiteral("widgetSize")).toString() == QStringLiteral("medium") &&
              visual.value(QStringLiteral("widgetPosition")).toString() == QStringLiteral("left"),
          "Light theme preserves widget size and position");

    const QString html = newTabHtml(QStringLiteral("Google"), {}, {}, 0, false, {},
                                    NewTabTransport::GeckoDocument);
    check(html.contains(QStringLiteral("data-theme=\"light\"")),
          "newTabHtml emits data-theme=\"light\" in Light mode");
    check(html.contains(QStringLiteral("html[data-theme=\"light\"]{")) &&
              html.contains(QStringLiteral("--ntp-surface:rgba(255,255,255,")) &&
              html.contains(QStringLiteral("--ntp-card-bg:rgba(255,255,255,")) &&
              html.contains(QStringLiteral("--ntp-shortcut-icon-rgb:255,255,255")),
          "newTabHtml defines central light tokens for search box, widget cards, and shortcut icons");
    check(html.contains(QStringLiteral("background:var(--ntp-surface)")) &&
              html.contains(QStringLiteral("background:var(--ntp-card-bg)")) &&
              html.contains(QStringLiteral("background:rgba(var(--ntp-shortcut-icon-rgb),var(--frequent-icon-alpha))")) &&
              html.contains(QStringLiteral("background:var(--ntp-customize-bg)")),
          "New Tab UI surfaces consume centralized theme tokens regardless of wallpaper");
    check(!html.contains(QStringLiteral("html[data-theme=\"light\"] body.plain .search")) &&
              !html.contains(QStringLiteral("html[data-theme=\"light\"] body.plain .cards article")) &&
              !html.contains(QStringLiteral("html[data-theme=\"light\"] body.plain .shortcut-icon")),
          "Light theme rules for search, cards, and shortcut icons are not restricted to plain canvas");
  }

  // 2. Explicit Dark theme
  setPersistedAppearanceTheme(AppearanceTheme::Dark);
  applyApplicationTheme(app, AppearanceTheme::Dark);
  check(!applicationUsesLightTheme(), "Dark theme sets applicationUsesLightTheme() == false");
  {
    const QJsonObject visual = GeckoNewTabController::currentVisualState();
    check(visual.value(QStringLiteral("appTheme")).toString() == QStringLiteral("dark"),
          "Gecko visual appTheme is dark");
    check(visual.value(QStringLiteral("resolvedAppTheme")).toString() == QStringLiteral("dark"),
          "Gecko visual resolvedAppTheme is dark");
    check(visual.value(QStringLiteral("backgroundSource")).toString() == QStringLiteral("gradient-sunset") &&
              visual.value(QStringLiteral("backgroundVisible")).toBool() == true &&
              visual.value(QStringLiteral("widgetSize")).toString() == QStringLiteral("medium") &&
              visual.value(QStringLiteral("widgetPosition")).toString() == QStringLiteral("left"),
          "Dark theme preserves wallpaper and widget customizations");

    const QString html = newTabHtml(QStringLiteral("Google"), {}, {}, 0, false, {},
                                    NewTabTransport::GeckoDocument);
    check(html.contains(QStringLiteral("data-theme=\"dark\"")),
          "newTabHtml emits data-theme=\"dark\" in Dark mode");
  }

  // 3. System theme
  setPersistedAppearanceTheme(AppearanceTheme::System);
  applyApplicationTheme(app, AppearanceTheme::System);
  const bool expectedSystemLight = !isDarkAppearance(AppearanceTheme::System);
  check(applicationUsesLightTheme() == expectedSystemLight,
        "System theme matches isDarkAppearance(AppearanceTheme::System)");
  {
    const QJsonObject visual = GeckoNewTabController::currentVisualState();
    check(visual.value(QStringLiteral("appTheme")).toString() == QStringLiteral("system"),
          "Gecko visual appTheme is system");
    check(visual.value(QStringLiteral("resolvedAppTheme")).toString() ==
              (expectedSystemLight ? QStringLiteral("light") : QStringLiteral("dark")),
          "Gecko visual resolvedAppTheme matches resolved system color scheme");
    check(visual.value(QStringLiteral("backgroundSource")).toString() == QStringLiteral("gradient-sunset") &&
              visual.value(QStringLiteral("backgroundVisible")).toBool() == true &&
              visual.value(QStringLiteral("widgetSize")).toString() == QStringLiteral("medium") &&
              visual.value(QStringLiteral("widgetPosition")).toString() == QStringLiteral("left"),
          "System theme preserves wallpaper and widget customizations");

    const QString html = newTabHtml(QStringLiteral("Google"), {}, {}, 0, false, {},
                                    NewTabTransport::GeckoDocument);
    const QString expectedAttr = expectedSystemLight ? QStringLiteral("data-theme=\"light\"")
                                                     : QStringLiteral("data-theme=\"dark\"");
    check(html.contains(expectedAttr), "newTabHtml matches resolved System theme");
  }

  std::cout << "[PASS] Centralized New Tab theme sync (Light/Dark/System) & wallpaper preservation" << std::endl;
}

void testThemeGalleryHexagonsAndWallpaperStore(const QString &profileDir) {
  using namespace dalinira::theme;
  using namespace dalinira::layout;

  // 1. All 28 built-in presets exist across Classic (6), Colorful (14), Gradient (8)
  const auto &presets = builtinThemes();
  check(presets.size() == 28, "28 built-in theme presets registered");
  int classicCount = 0, colorfulCount = 0, gradientCount = 0;
  for (const auto &t : presets) {
    if (t.category == QLatin1String("classic")) ++classicCount;
    else if (t.category == QLatin1String("colorful")) ++colorfulCount;
    else if (t.category == QLatin1String("gradient")) ++gradientCount;
    check(isValidHexColor(t.accent) && isValidHexColor(t.background) &&
              isValidHexColor(t.gradientStart) && isValidHexColor(t.gradientEnd),
          "every built-in theme has valid hex colors");
    // Verify safe text contrast in BOTH light and dark appearance modes
    const auto lightResolved = resolveTheme(t, true);
    const auto darkResolved = resolveTheme(t, false);
    check(contrastRatio(lightResolved.text, lightResolved.toolbarBg) >= 4.5,
          "built-in theme maintains >=4.5:1 contrast in Light mode");
    check(contrastRatio(darkResolved.text, darkResolved.toolbarBg) >= 4.5,
          "built-in theme maintains >=4.5:1 contrast in Dark mode");
  }
  check(classicCount == 6 && colorfulCount == 14 && gradientCount == 8,
        "theme category counts match 6 classic + 14 colorful + 8 gradient");

  // 2. Selecting built-in theme persists and propagates to Gecko visual state & payload
  check(setActiveThemeId(QStringLiteral("purple")), "select built-in purple theme");
  check(activeThemeId() == QStringLiteral("purple"), "purple theme persisted");
  {
    const QJsonObject visual = GeckoNewTabController::currentVisualState();
    check(visual.value(QStringLiteral("activeThemeId")).toString() == QStringLiteral("purple"),
          "GeckoNewTabController exposes activeThemeId == purple");
    const QJsonObject payload = buildNewTabThemesPayload(true);
    check(payload.value(QStringLiteral("active")).toObject().value(QStringLiteral("id")).toString() ==
              QStringLiteral("purple"),
          "New Tab themes payload reflects active purple theme");
  }

  // 3. Built-in themes cannot be deleted or overwritten
  check(!deleteCustomTheme(QStringLiteral("default")), "default built-in theme cannot be deleted");
  check(!deleteCustomTheme(QStringLiteral("purple")), "purple built-in theme cannot be deleted");

  // 4. Custom theme CRUD (create, contrast-safety, edit/rename, activate, delete)
  ThemeDefinition custom;
  custom.name = QStringLiteral("Okyanus Gecesi");
  custom.accent = QStringLiteral("#22d3ee");
  custom.accentSecondary = QStringLiteral("#3b82f6");
  custom.background = QStringLiteral("#101826");
  custom.text = QStringLiteral("#111927"); // intentionally low-contrast on dark bg
  custom.card = QStringLiteral("#182436");
  custom.border = QStringLiteral("#2d4363");
  custom.gradientStart = QStringLiteral("#0ea5e9");
  custom.gradientEnd = QStringLiteral("#6366f1");
  const QString customId = saveCustomTheme(custom);
  check(customId.startsWith(QLatin1String("custom-")), "custom theme created with custom-* id");
  const ThemeDefinition loaded = themeById(customId);
  check(loaded.name == QStringLiteral("Okyanus Gecesi"), "custom theme persisted");
  check(contrastRatio(QColor(loaded.text), QColor(loaded.background)) >= 4.5,
        "low-contrast custom theme text auto-adjusted to >=4.5:1");
  check(setActiveThemeId(customId) && activeThemeId() == customId, "custom theme activated");

  // Rename/Edit existing custom theme
  ThemeDefinition edited = loaded;
  edited.name = QStringLiteral("Okyanus Gecesi v2");
  edited.accent = QStringLiteral("#38bdf8");
  check(saveCustomTheme(edited) == customId, "custom theme updated in-place");
  check(themeById(customId).name == QStringLiteral("Okyanus Gecesi v2"), "custom theme rename persisted");

  // Deleting active custom theme falls back safely to default
  check(deleteCustomTheme(customId), "custom theme deleted");
  check(activeThemeId() == QStringLiteral("default"), "deleting active custom theme resets to default");

  // 5. Hexagonal cards & 9 wallpaper categories present in generated New Tab HTML
  const QString html = newTabHtml(QStringLiteral("Google"), {}, {}, 0, false, {},
                                  NewTabTransport::GeckoDocument);
  check(html.contains(QStringLiteral("clip-path:polygon(50% 0%,93.3% 25%,93.3% 75%,50% 100%,6.7% 75%,6.7% 25%)")),
        "true regular hexagon clip-path present for theme cards");
  check(html.contains(QStringLiteral("id=\"quick-hex-themes\"")) &&
            html.contains(QStringLiteral("id=\"open-themes-gallery\"")) &&
            html.contains(QStringLiteral("data-category-panel=\"themes\"")) &&
            html.contains(QStringLiteral("id=\"custom-theme-builder\"")),
        "theme gallery, quick hex row, and custom theme builder present");
  for (const QString &cat : {QStringLiteral("dalinira"), QStringLiteral("abstract"),
                             QStringLiteral("space"), QStringLiteral("nature"),
                             QStringLiteral("photography"), QStringLiteral("gradient"),
                             QStringLiteral("colors"), QStringLiteral("minimal"),
                             QStringLiteral("my-images")}) {
    check(html.contains(QStringLiteral("data-wp-category=\"") + cat + QLatin1Char('"')),
          "wallpaper category tile present in main drawer");
    check(html.contains(QStringLiteral("data-wp-tab=\"") + cat + QLatin1Char('"')),
          "wallpaper category tab present in wallpaper subpanel");
  }

  // 6. NewTabBackgroundStore multi-image gallery import, replace, remove & corrupt fallback
  NewTabBackgroundStore store(profileDir);
  QImage sample1(320, 180, QImage::Format_RGB32);
  sample1.fill(QColor(0x22, 0x44, 0x88));
  const QString src1 = profileDir + QStringLiteral("/sample1.png");
  check(sample1.save(src1, "PNG"), "sample1.png created");
  const auto imp1 = store.importGalleryImage(src1);
  check(imp1.ok() && NewTabBackgroundStore::isValidGalleryImageId(imp1.imageId),
        "gallery image imported");
  check(store.hasValidGalleryImage(imp1.imageId) && store.listGalleryImages().size() == 1,
        "gallery image & thumbnail validated on disk");

  QImage sample2(400, 225, QImage::Format_RGB32);
  sample2.fill(QColor(0x88, 0x33, 0x44));
  const QString src2 = profileDir + QStringLiteral("/sample2.jpg");
  check(sample2.save(src2, "JPEG"), "sample2.jpg created");
  const auto rep1 = store.replaceGalleryImage(imp1.imageId, src2);
  check(rep1.ok() && rep1.imageId == imp1.imageId && store.listGalleryImages().size() == 1,
        "gallery image replaced cleanly");

  // Corrupt file graceful fallback
  {
    QFile corrupt(store.galleryImagePath(imp1.imageId));
    check(corrupt.open(QIODevice::WriteOnly | QIODevice::Truncate), "open gallery image to simulate corruption");
    corrupt.write("not-a-valid-image");
    corrupt.close();
    check(!store.hasValidGalleryImage(imp1.imageId) && store.listGalleryImages().isEmpty(),
          "corrupt gallery image safely skipped");
  }
  check(store.removeGalleryImage(imp1.imageId), "gallery image removed cleanly");

  std::cout << "[PASS] Theme gallery (28 presets + custom CRUD + WCAG contrast), hexagons & 9-category wallpaper store" << std::endl;
}

void testUnifiedSettingsAndControlAccents(QApplication &app, const QString &profileDir) {
  using namespace dalinira::theme;
  using dalinira::layout::AppearanceTheme;

  // 1. Every built-in theme must produce WCAG AA (>= 4.5:1) accentFg on accent
  //    in both Light and Dark mode, plus valid computed semantic UI tokens.
  const QVector<ThemeDefinition> builtIns = builtinThemes();
  for (const ThemeDefinition &t : builtIns) {
    for (bool isLight : {false, true}) {
      const ResolvedThemePalette p = resolveTheme(t, isLight);
      check(contrastRatio(p.accentFg, p.accent) >= 4.5,
            "resolved theme accentFg meets WCAG AA >= 4.5:1 contrast on accent");
      check(p.accentHover.isValid() && p.accentFocus.isValid() &&
                p.accentSoftBg.isValid() && p.accentSoftBorder.isValid() &&
                p.accentSoftText.isValid(),
            "resolved theme computes complete accent UI tokens");
    }
  }

  // 2. Preserve user wallpaper, widget settings, and shortcuts while switching themes
  {
    QSettings s;
    s.setValue(QStringLiteral("newtab/backgroundMode"), QStringLiteral("preset"));
    s.setValue(QStringLiteral("newtab/wallpaperId"), QStringLiteral("nature-alpine"));
    s.setValue(QStringLiteral("newtab/widgetCardSize"), QStringLiteral("compact"));
    s.setValue(QStringLiteral("newtab/widgetCardPosition"), QStringLiteral("left"));
    s.sync();
  }

  BrowserProfileService profileService(profileDir, nullptr);
  SettingsPage page(&profileService, SettingsPage::Hooks{});

  // 3. Apply Red theme in Dark mode and verify SettingsPage + QApplication palette
  check(setActiveThemeId(QStringLiteral("red")), "activate red theme");
  dalinira::layout::applyApplicationTheme(&app, AppearanceTheme::Dark);
  applyActiveThemeToApplicationPalette(&app);
  page.refreshAppearance();
  pumpEvents(25);

  const ResolvedThemePalette redDark = resolveActiveTheme(false);
  check(app.palette().color(QPalette::Highlight).name(QColor::HexRgb).compare(
            redDark.accent.name(QColor::HexRgb), Qt::CaseInsensitive) == 0,
        "QApplication QPalette::Highlight matches active red theme accent");
  const QString redDarkCss = page.styleSheet();
  check(redDarkCss.contains(redDark.accent.name(QColor::HexRgb), Qt::CaseInsensitive),
        "SettingsPage stylesheet uses active red accent in dark mode");
  check(redDarkCss.contains(redDark.accentSoftText.name(QColor::HexRgb), Qt::CaseInsensitive),
        "SettingsPage stylesheet uses active red soft text for selected category");
  check(!redDarkCss.contains(QStringLiteral("#58a6c7"), Qt::CaseInsensitive) &&
            !redDarkCss.contains(QStringLiteral("#1f6feb"), Qt::CaseInsensitive),
        "SettingsPage dark stylesheet has no hardcoded blue/teal accent fallback");
  check(redDarkCss.contains(QStringLiteral("#f28b82"), Qt::CaseInsensitive) &&
            redDarkCss.contains(QStringLiteral("#7ee2a8"), Qt::CaseInsensitive),
        "SettingsPage dark mode preserves semantic error and success colors");

  // 4. Standard UI icon tints Selected state with active accent while keeping Normal neutral;
  //    brand icon (LangPassword) preserves its original pixels across theme switches.
  const QImage homeNormalRed =
      BrowserIcons::icon(BrowserIcon::Home).pixmap(QSize(24, 24), QIcon::Normal).toImage();
  const QImage homeSelectedRed =
      BrowserIcons::icon(BrowserIcon::Home).pixmap(QSize(24, 24), QIcon::Selected).toImage();
  check(!homeNormalRed.isNull() && !homeSelectedRed.isNull() && homeNormalRed != homeSelectedRed,
        "standard UI Home icon renders distinct Selected accent vs Normal neutral state");

  const QImage langBrandRed =
      BrowserIcons::icon(BrowserIcon::LangPassword).pixmap(QSize(24, 24), QIcon::Selected).toImage();

  // Render checked GlowToggleSwitch under Red theme
  GlowToggleSwitch toggle(QStringLiteral("Test"));
  toggle.resize(toggle.sizeHint());
  toggle.setChecked(true);
  QImage toggleRedImg(toggle.size(), QImage::Format_ARGB32);
  toggleRedImg.fill(Qt::transparent);
  toggle.render(&toggleRedImg);

  // Render a real checked QCheckBox inside SettingsPage under Red theme:
  // box interior must remain neutral dark (NOT solid red) while the inner checkmark stroke is red.
  QCheckBox *sampleCb = nullptr;
  for (QCheckBox *cb : page.findChildren<QCheckBox *>()) {
    if (!dynamic_cast<GlowToggleSwitch *>(cb)) {
      sampleCb = cb;
      break;
    }
  }
  check(sampleCb != nullptr, "SettingsPage has standard QCheckBox controls");
  sampleCb->setChecked(true);
  sampleCb->resize(180, 26);
  auto renderCheckboxIndicator = [](QCheckBox *cb) {
    QImage img(cb->size(), QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    cb->render(&img);
    return img;
  };
  const QImage cbRedImg = renderCheckboxIndicator(sampleCb);
  {
    int neutralInterior = 0;
    int redMark = 0;
    for (int y = 2; y < cbRedImg.height() - 2; ++y) {
      for (int x = 0; x < std::min(24, cbRedImg.width()); ++x) {
        const QColor c = cbRedImg.pixelColor(x, y);
        if (c.alpha() < 200) continue;
        if (c.red() < 55 && c.green() < 60 && c.blue() < 75) ++neutralInterior;
        if (c.red() > 165 && c.red() > c.green() + 55 && c.red() > c.blue() + 55) ++redMark;
      }
    }
    check(neutralInterior > 80 && redMark > 12 && neutralInterior > redMark,
          "checked QCheckBox keeps neutral interior with red checkmark stroke (not solid red box)");
  }

  // 5. Switch live on open SettingsPage to Green, Purple, and Blue (Light mode)
  for (const QString &themeId : {QStringLiteral("green"), QStringLiteral("purple"), QStringLiteral("blue")}) {
    const bool isLight = (themeId == QStringLiteral("blue"));
    check(setActiveThemeId(themeId), "switch active theme live");
    dalinira::layout::applyApplicationTheme(
        &app, isLight ? AppearanceTheme::Light : AppearanceTheme::Dark);
    applyActiveThemeToApplicationPalette(&app);
    page.refreshAppearance();
    pumpEvents(20);

    const ResolvedThemePalette expected = resolveActiveTheme(isLight);
    check(app.palette().color(QPalette::Highlight).name(QColor::HexRgb).compare(
              expected.accent.name(QColor::HexRgb), Qt::CaseInsensitive) == 0,
          "QPalette::Highlight updates immediately on theme switch");
    const QString css = page.styleSheet();
    check(css.contains(expected.accent.name(QColor::HexRgb), Qt::CaseInsensitive),
          "open SettingsPage stylesheet updates immediately to new theme accent");
    if (isLight) {
      check(css.contains(QStringLiteral("#b42318"), Qt::CaseInsensitive) &&
                css.contains(QStringLiteral("#1a7f37"), Qt::CaseInsensitive),
            "SettingsPage light mode preserves semantic error and success colors");
      const QImage cbLightBlueImg = renderCheckboxIndicator(sampleCb);
      int lightInterior = 0;
      int blueMark = 0;
      for (int y = 2; y < cbLightBlueImg.height() - 2; ++y) {
        for (int x = 0; x < std::min(24, cbLightBlueImg.width()); ++x) {
          const QColor c = cbLightBlueImg.pixelColor(x, y);
          if (c.alpha() < 200) continue;
          if (c.red() > 225 && c.green() > 225 && c.blue() > 225) ++lightInterior;
          if (c.blue() > 140 && c.blue() > c.red() + 45) ++blueMark;
        }
      }
      check(lightInterior > 80 && blueMark > 12 && lightInterior > blueMark,
            "checked QCheckBox in Light mode keeps white interior with blue checkmark stroke");
    }
    if (themeId == QStringLiteral("green")) {
      const QImage langBrandGreen =
          BrowserIcons::icon(BrowserIcon::LangPassword).pixmap(QSize(24, 24), QIcon::Selected).toImage();
      check(langBrandRed == langBrandGreen,
            "LangPassword brand icon pixels remain untouched across theme changes");

      QImage toggleGreenImg(toggle.size(), QImage::Format_ARGB32);
      toggleGreenImg.fill(Qt::transparent);
      toggle.render(&toggleGreenImg);
      check(toggleRedImg != toggleGreenImg,
            "GlowToggleSwitch active paint tracks theme accent live");

      const QImage cbGreenImg = renderCheckboxIndicator(sampleCb);
      int greenMark = 0;
      for (int y = 2; y < cbGreenImg.height() - 2; ++y) {
        for (int x = 0; x < std::min(24, cbGreenImg.width()); ++x) {
          const QColor c = cbGreenImg.pixelColor(x, y);
          if (c.alpha() < 200) continue;
          if (c.green() > 140 && c.green() > c.red() + 40) ++greenMark;
        }
      }
      check(greenMark > 12 && cbRedImg != cbGreenImg,
            "checked QCheckBox checkmark stroke updates live to green theme accent");
    }
  }

  // 6. Verify user wallpaper & widget preferences were never reset by theme switching
  {
    QSettings s;
    check(s.value(QStringLiteral("newtab/backgroundMode")).toString() == QStringLiteral("preset"),
          "user backgroundMode preserved across theme changes");
    check(s.value(QStringLiteral("newtab/wallpaperId")).toString() == QStringLiteral("nature-alpine"),
          "user wallpaperId preserved across theme changes");
    check(s.value(QStringLiteral("newtab/widgetCardSize")).toString() == QStringLiteral("compact"),
          "user widgetCardSize preserved across theme changes");
    check(s.value(QStringLiteral("newtab/widgetCardPosition")).toString() == QStringLiteral("left"),
          "user widgetCardPosition preserved across theme changes");
  }

  // Restore clean default state
  setActiveThemeId(QStringLiteral("default"));
  dalinira::layout::applyApplicationTheme(&app, AppearanceTheme::Dark);
  applyActiveThemeToApplicationPalette(&app);

  std::cout << "[PASS] Unified Settings, Toggle, Icon, Brand-Safety & Contrast Accents across all 28 themes" << std::endl;
}

}  // namespace

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  app.setOrganizationName(QStringLiteral("DaliNiraHomeStartupTest"));
  app.setApplicationName(QStringLiteral("DaliNiraBrowserTest"));

  QTemporaryDir tempDir;
  check(tempDir.isValid(), "temp dir valid");
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tempDir.path());
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings().clear();

  dalinira::i18n::LanguageManager::instance().initialize();

  testStartupUrlValidationAndResolution();
  testSessionRestorePersistence(tempDir.path());
  testHomeStartupSettingsUi(tempDir.path());
  testNewTabCentralizedThemeSync();
  testThemeGalleryHexagonsAndWallpaperStore(tempDir.path());
  testUnifiedSettingsAndControlAccents(app, tempDir.path());

  std::cout << "ALL HOME & STARTUP TESTS PASSED!" << std::endl;
  return 0;
}
