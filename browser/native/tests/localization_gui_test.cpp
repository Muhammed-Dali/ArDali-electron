// Chromium localization GUI validation, run once through
// scripts/safe-gui-test.sh (one window, local pages only, hard timeout).
//
// Cycles tr -> en -> ar -> fr on a single open BrowserWindow (live switch, no
// tab recreation) and checks: main toolbar, the New Tab document, Settings
// (General/Privacy/Performance/Languages), Audio Effects, a tab context menu,
// tab hover-card text and the translation popup. Arabic must keep the browser
// chrome left-to-right. A screenshot per language/page is written to
// gui-test-logs/ for visual review.

#include "audio/audio_effects_page.h"
#include "browser_profile_service.h"
#include "browser_window.h"
#include "desktop_tabs/tab_hover_card.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "engine/engine_backend.h"
#include "engine/engine_storage_manager.h"
#include "engine/gecko/gecko_backend.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include "i18n/widget_i18n.h"
#include "settings_page.h"
#include "translate/translate_bubble_popup.h"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QGroupBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QSettings>
#include <QScrollArea>
#include <QScrollBar>
#include <QPlainTextEdit>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QToolButton>

#include <sys/resource.h>

#include <functional>
#include <iostream>
#include <memory>

using dalinira::i18n::LanguageManager;

namespace {

int failures = 0;

void check(bool condition, const QString &message) {
  if (condition) return;
  ++failures;
  std::cout << "FAIL: " << message.toStdString() << std::endl;
}

bool waitUntil(const std::function<bool()> &condition, int timeoutMs) {
  QElapsedTimer timer;
  timer.start();
  while (!condition()) {
    if (timer.elapsed() > timeoutMs) return false;
    QApplication::processEvents(QEventLoop::AllEvents, 50);
  }
  return true;
}

QVariant runInTab(BrowserWindow &window, int index, const QString &script) {
  auto state = std::make_shared<std::pair<bool, QVariant>>(false, QVariant());
  const BrowserTabInfo &tab = window.tabInfo(index);
  const auto done = [state](const QVariant &value) { state->first = true; state->second = value; };
  if (tab.engineView) tab.engineView->runJavaScript(script, done);
  waitUntil([state] { return state->first; }, 5000);
  return state->second;
}

QStringList visibleTexts(QWidget *root) {
  QStringList texts;
  QList<QWidget *> widgets{root};
  widgets.append(root->findChildren<QWidget *>());
  for (QWidget *widget : std::as_const(widgets)) {
    texts << widget->toolTip() << widget->accessibleName();
    if (auto *label = qobject_cast<QLabel *>(widget)) texts << label->text();
    if (auto *button = qobject_cast<QAbstractButton *>(widget)) texts << button->text();
    if (auto *group = qobject_cast<QGroupBox *>(widget)) texts << group->title();
    if (auto *edit = qobject_cast<QLineEdit *>(widget)) texts << edit->placeholderText();
    if (auto *combo = qobject_cast<QComboBox *>(widget))
      for (int i = 0; i < combo->count(); ++i) texts << combo->itemText(i);
    if (auto *list = qobject_cast<QListWidget *>(widget))
      for (int i = 0; i < list->count(); ++i) texts << list->item(i)->text();
  }
  return texts;
}

bool shows(QWidget *root, const QString &expected) {
  const QString escaped = expected.toHtmlEscaped();
  for (const QString &text : visibleTexts(root))
    if (text == expected || text.contains(escaped)) return true;
  return false;
}

int tabIndexFor(BrowserWindow &window, const QString &internalId) {
  for (int i = 0; i < window.tabCount(); ++i)
    if (window.tabInfo(i).internalId == internalId) return i;
  return -1;
}

void snapshot(QWidget *widget, const QString &name) {
  QDir().mkpath(QStringLiteral("gui-test-logs"));
  widget->grab().save(QStringLiteral("gui-test-logs/localization-%1.png").arg(name));
}

}  // namespace

int main(int argc, char **argv) {
  if (qEnvironmentVariableIntValue("DALINIRA_GUI_KEEP_CORES") != 1) {
    const rlimit none{0, 0};
    setrlimit(RLIMIT_CORE, &none);
  }
  bool useWebKit = false;
  for (int i = 1; i < argc; ++i) useWebKit = useWebKit || QByteArray(argv[i]) == "--webkit";
  if (useWebKit) return 77;
  dalinira::engine::EngineBackend::setSelectedEngineType(dalinira::engine::EngineType::Gecko);
  qunsetenv("DALINIRA_UI_LANGUAGE");
  QApplication app(argc, argv);
  app.setOrganizationName(QStringLiteral("DaliNiraTest"));
  app.setApplicationName(QStringLiteral("LocalizationGuiTest"));
  QTemporaryDir tempDir;
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tempDir.path());

  auto &lm = LanguageManager::instance();
  lm.initialize();
  dalinira::i18n::installApplicationRetranslator();
  lm.setLanguagePreference(QStringLiteral("tr"));

  BrowserProfileService profileService(tempDir.path() + QStringLiteral("/profile"), nullptr, nullptr, false);
  dalinira::engine::EngineStorageManager engineStorage(tempDir.path() + QStringLiteral("/engine"));
  auto backend = std::make_unique<dalinira::engine::GeckoBackend>(dalinira::engine::GeckoBackend::Config{}, &app);
  if (!backend->initialize(engineStorage)) return 77;
  dalinira::engine::EngineBackend::registerBackend(dalinira::engine::EngineType::Gecko, std::move(backend));
  BrowserServices services;
  services.profileService = &profileService;

  int result = 0;
  {
  BrowserWindow window(services, true);
  window.resize(1280, 820);
  window.show();
  const int newTabIndex = window.addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
  window.showSettings();
  window.showAudioEffects();
  window.showPasswords();
  check(waitUntil([&] { return window.findChild<SettingsPage *>() && window.findChild<AudioEffectsPage *>()
                           && window.findChild<LangPasswordPage *>(); }, 5000),
        QStringLiteral("internal pages opened"));
  auto *settings = window.findChild<SettingsPage *>();
  auto *audio = window.findChild<AudioEffectsPage *>();
  TranslateBubblePopup translatePopup(&window);

  for (const QString &language : {QStringLiteral("tr"), QStringLiteral("en"), QStringLiteral("ar"),
                                  QStringLiteral("fr")}) {
    std::cout << "[" << language.toStdString() << "]" << std::endl;
    lm.setLanguagePreference(language);
    QApplication::processEvents();

    // Arabic text, left-to-right browser chrome.
    check(QGuiApplication::layoutDirection() == Qt::LeftToRight, language + QStringLiteral(": app LTR"));
    check(!window.isRightToLeft() && !window.tabStrip()->isRightToLeft(), language + QStringLiteral(": window LTR"));


    // Main toolbar.
    check(shows(&window, lm.translateIn(language, QStringLiteral("toolbar.main_menu"))),
          language + QStringLiteral(": toolbar main menu tooltip"));
    check(shows(&window, lm.translateIn(language, QStringLiteral("toolbar.passwords"))),
          language + QStringLiteral(": toolbar passwords tooltip"));

    // New Tab (Chromium): reloaded in place by the language switch.
    window.switchTab(newTabIndex);
    QApplication::processEvents();
    const bool loaded = waitUntil([&] {
      return runInTab(window, newTabIndex, QStringLiteral("document.documentElement.lang")).toString() == language
          && runInTab(window, newTabIndex, QStringLiteral("document.readyState")).toString() == QLatin1String("complete");
    }, 15000);
    check(loaded, language + QStringLiteral(": New Tab reloaded in the new language"));
    const QString json = runInTab(window, newTabIndex, QStringLiteral(
        "JSON.stringify({dir:document.documentElement.dir,bodyDir:getComputedStyle(document.body).direction,"
        "placeholder:document.querySelector('#query')?.placeholder||'',"
        "customize:document.querySelector('#customization-title')?.textContent||'',"
        "restore:document.querySelector('#restore-frequent-sites')?.textContent||'',"
        "frequent:document.querySelector('#shortcuts')?.getAttribute('aria-label')||''})")).toString();
    std::cout << "  newtab " << json.toStdString() << std::endl;
    const QJsonObject ntp = QJsonDocument::fromJson(json.toUtf8()).object();
    check(ntp.value(QStringLiteral("dir")).toString() == QLatin1String("ltr"), language + QStringLiteral(": New Tab dir=ltr"));
    check(ntp.value(QStringLiteral("bodyDir")).toString() == QLatin1String("ltr"), language + QStringLiteral(": New Tab body ltr"));
    // The engine the window actually uses (profile preference, DuckDuckGo by
    // default) on both Chromium and WebKitGTK.
    const QString newTabSearchEngine = window.currentSearchEngine();
    check(ntp.value(QStringLiteral("placeholder")).toString()
              == lm.translateIn(language, QStringLiteral("newtab.search_placeholder_")
                                              + newTabSearchEngine.toLower()),
          language + QStringLiteral(": New Tab search placeholder"));
    check(ntp.value(QStringLiteral("customize")).toString() == lm.translateIn(language, QStringLiteral("newtab.customize_title")),
          language + QStringLiteral(": New Tab customization title"));
    check(ntp.value(QStringLiteral("restore")).toString() == lm.translateIn(language, QStringLiteral("common.restore")),
          language + QStringLiteral(": New Tab restore hidden sites"));
    check(ntp.value(QStringLiteral("frequent")).toString() == lm.translateIn(language, QStringLiteral("newtab.frequent_sites")),
          language + QStringLiteral(": New Tab frequent sites"));
    snapshot(&window, language + QStringLiteral("-newtab"));

    // Settings pages that were already open before the switch.
    const int settingsIndex = tabIndexFor(window, QStringLiteral("settings"));
    window.switchTab(settingsIndex);
    check(window.tabInfo(settingsIndex).title == lm.translateIn(language, QStringLiteral("menu.settings")),
          language + QStringLiteral(": Settings tab title"));
    struct Page { SettingsPage::Category category; const char *name; QStringList keys; };
    const QList<Page> pages{
        {SettingsPage::Category::Startup, "general", {QStringLiteral("settings.startup.restore_tabs")}},
        {SettingsPage::Category::Content, "content", {QStringLiteral("settings.privacy.permissions_card")}},
        {SettingsPage::Category::Privacy, "privacy", {QStringLiteral("settings.privacy.hero_title"),
                                                      QStringLiteral("settings.privacy.cookies_and_site_data")}},
        {SettingsPage::Category::Performance, "memory", {QStringLiteral("settings.performance.tab_sleep_card"),
                                                         QStringLiteral("settings.performance.never_sleep_card")}},
        {SettingsPage::Category::Languages, "languages", {QStringLiteral("settings.languages.preferred"),
                                                          QStringLiteral("settings.languages.spellcheck")}},
    };
    for (const Page &page : pages) {
      settings->setCategory(page.category);
      QApplication::processEvents();
      for (const QString &key : page.keys)
        check(shows(settings, lm.translateIn(language, key)), QStringLiteral("%1: Settings %2").arg(language, key));
      snapshot(&window, language + QStringLiteral("-settings-") + QString::fromLatin1(page.name));
    }

    // Audio Effects page.
    window.switchTab(tabIndexFor(window, QStringLiteral("audio-effects")));
    QApplication::processEvents();
    check(shows(audio, lm.translateIn(language, QStringLiteral("audio.presets"))), language + QStringLiteral(": audio presets"));
    check(shows(audio, lm.translateIn(language, QStringLiteral("audio.module_eq32"))), language + QStringLiteral(": audio module list"));
    snapshot(&window, language + QStringLiteral("-audio"));

    // Tab context menu, created after the switch.
    QStringList menuTexts;
    QTimer::singleShot(400, &app, [&] {
      if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
        for (QAction *action : menu->actions()) menuTexts << action->text();
        snapshot(menu, language + QStringLiteral("-tab-context-menu"));
        menu->close();
      }
    });
    window.onTabContextMenuRequested(newTabIndex, window.mapToGlobal(QPoint(120, 20)));
    check(menuTexts.contains(lm.translateIn(language, QStringLiteral("tab.context.new_tab_right"))),
          language + QStringLiteral(": tab context menu"));
    check(menuTexts.contains(lm.translateIn(language, QStringLiteral("tab.context.sleep_menu"))),
          language + QStringLiteral(": sleep/memory submenu"));

    // Tab hover-card text for the live New Tab.
    const dalinira::TabResourceText hover = dalinira::describeTabResources(window.tabResourceSnapshot(newTabIndex));
    check(!hover.activity.isEmpty() && lm.keyForText(hover.activity).startsWith(QLatin1String("tab.hover.")),
          language + QStringLiteral(": hover card state ") + hover.activity);
    check(lm.translationsOf(lm.keyForText(hover.activity)).contains(hover.activity)
              && hover.activity == lm.translateIn(language, lm.keyForText(hover.activity)),
          language + QStringLiteral(": hover card in UI language"));

    // Translation popup (static strings follow the UI language).
    QApplication::processEvents();
    check(shows(&translatePopup, lm.translateIn(language, QStringLiteral("translate.open_settings"))),
          language + QStringLiteral(": translation popup"));
  }

  std::cout << (failures ? "FAILED" : "PASS") << ": Gecko localization GUI validation ("
            << failures << " failures)" << std::endl;
  result = failures ? 1 : 0;
  window.close();
  QApplication::processEvents();
  }
  dalinira::engine::EngineBackend::shutdown();
  return result;
}
