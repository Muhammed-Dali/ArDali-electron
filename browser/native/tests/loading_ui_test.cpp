#include <QApplication>
#include <QCheckBox>
#include <QListWidget>
#include <QLabel>
#include <QTemporaryDir>
#include <QToolButton>
#include <iostream>
#include "browser_window.h"
#include "recording_engine_backend.h"
#include "core/browser_icons.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "desktop_tabs/tab_throbber.h"
#include "settings/settings_page.h"

#define CHECK(condition) do { if (!(condition)) { std::cerr << "Failed at line " << __LINE__ << ": " << #condition << std::endl; std::abort(); } } while (false)

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  dalinira::test::ScopedRecordingBackend backend;
  QTemporaryDir directory;
  CHECK(directory.isValid());
  BrowserProfileService profile(directory.path(), nullptr);
  BrowserServices services;
  services.profileService = &profile;
  TabManager manager;
  services.tabManager = &manager;
  BrowserWindow window(services);
  auto &throbber = TabThrobber::instance();
  const int index = window.addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
  CHECK(index >= 0);
  auto *view = static_cast<dalinira::test::RecordingView *>(window.tabInfo(index).engineView.data());
  CHECK(view);
  auto *strip = window.tabStrip();
  const auto finish = [&](bool ok, const QColor &color) {
    emit view->loadFinished(ok);
    CHECK(!throbber.isLoading(view));
    CHECK(!strip->isTabLoading(index));
    CHECK(strip->tabIcon(index).pixmap(16, 16).toImage().pixelColor(8, 8) == color);
  };
  const auto favicon = [&](QColor color) {
    QPixmap pixmap(16, 16); pixmap.fill(color);
    emit view->iconChanged(QIcon(pixmap));
  };

  // The signal arrives while the record still has New Tab's URL.
  emit view->loadStarted();
  CHECK(throbber.isThrobberVisible(view) && strip->isTabLoading(index));
  view->load(QUrl(QStringLiteral("https://first.example/")));
  favicon(Qt::red);
  const auto previousFrame = strip->tabIcon(index).pixmap(16, 16).toImage();
  CHECK(QMetaObject::invokeMethod(&throbber, "onTimerTick", Qt::DirectConnection));
  CHECK(strip->tabIcon(index).pixmap(16, 16).toImage() != previousFrame);
  CHECK(window.tabInfo(index).icon.pixmap(16, 16).toImage().pixelColor(8, 8) == Qt::red);
  auto *sideList = window.findChild<QListWidget *>(QStringLiteral("sidePanelTabList"));
  CHECK(sideList && sideList->count() > index);
  auto *sideRow = sideList->itemWidget(sideList->item(index));
  CHECK(sideRow);
  auto *sideIcon = sideRow->findChild<QLabel *>(QStringLiteral("sidePanelTabIcon"));
  CHECK(sideIcon && sideIcon->pixmap().toImage() == strip->tabIcon(index).pixmap(16, 16).toImage());
  finish(true, Qt::red);
  for (bool ok : {true, false}) {
    emit view->loadStarted(); // reload and failed refresh
    CHECK(throbber.isThrobberVisible(view));
    finish(ok, Qt::red); // same-site icon survives without a new favicon event
  }
  emit view->loadStarted();
  view->load(QUrl(QStringLiteral("https://redirect.example/")));
  favicon(Qt::blue);
  emit view->loadStarted(); // replacement navigation before the previous finish
  CHECK(throbber.isThrobberVisible(view));
  view->load(QUrl(QStringLiteral("https://final.example/")));
  favicon(Qt::green);
  const int background = window.addNewTab(QUrl(QStringLiteral("https://background.example/")));
  auto *other = window.tabInfo(background).engineView.data();
  emit other->loadStarted();
  window.switchTab(background);
  CHECK(throbber.isThrobberVisible(view) && throbber.isThrobberVisible(other));
  finish(true, Qt::green);
  CHECK(throbber.isThrobberVisible(other));
  emit other->loadFinished(false);
  CHECK(!throbber.isTimerActive());
  window.switchTab(index);
  emit view->loadStarted();
  emit view->webProcessTerminated(1);
  CHECK(!throbber.isLoading(view) && !strip->isTabLoading(index));
  CHECK(strip->tabIcon(index).cacheKey() == window.tabInfo(index).icon.cacheKey());
  emit view->loadStarted();
  favicon(Qt::blue);
  view->load(QUrl(QStringLiteral("https://no-icon.example/")));
  emit view->iconChanged(QIcon());
  emit view->loadFinished(false);
  CHECK(!throbber.isLoading(view));
  CHECK(strip->tabIcon(index).cacheKey() == window.tabInfo(index).icon.cacheKey());
  CHECK(strip->tabIcon(index).pixmap(16, 16).toImage().pixelColor(8, 8) != Qt::blue);

  const auto bee = BrowserIcons::icon(BrowserIcon::LangPassword).pixmap(24, 24).toImage();
  CHECK(!bee.isNull());
  CHECK(bee == QIcon(QStringLiteral(":/side-widget-icons/lang-password.png")).pixmap(24, 24).toImage());
  CHECK(bee != BrowserIcons::appIcon().pixmap(24, 24).toImage());
  CHECK(BrowserIcons::tintedIcon(BrowserIcon::LangPassword, Qt::red, Qt::blue, Qt::gray).pixmap(24, 24).toImage() == bee);
  auto *shield = window.findChild<QToolButton *>(QStringLiteral("passwordsButton"));
  CHECK(shield && shield->icon().pixmap(24, 24).toImage() == bee);
  window.addNewTab(QUrl(QStringLiteral("dalinira://blocker")));
  const int blocker = strip->currentIndex();
  CHECK(window.tabInfo(blocker).internalId == QLatin1String("settings"));
  window.addNewTab(QUrl(QStringLiteral("dalinira://passwords")));
  const int passwordsTab = strip->currentIndex();
  CHECK(window.tabInfo(passwordsTab).internalId == QLatin1String("lang-password"));
  CHECK(strip->tabIcon(passwordsTab).pixmap(24, 24).toImage() == bee);
  auto *page = window.findChild<LangPasswordPage *>();
  CHECK(page);
  auto *navigation = page->findChild<QListWidget *>(QStringLiteral("lang-password-navigation"));
  CHECK(navigation && navigation->count() == 4 && navigation->currentRow() == 0);
  window.navigateCurrentTab(QUrl(QStringLiteral("dalinira://lang-password")));
  CHECK(window.findChildren<LangPasswordPage *>().size() == 1);
  // Lang Password must stay focused on password management (no general browser privacy toggles).
  CHECK(!page->findChild<QCheckBox *>(QStringLiteral("lang-password-fingerprinting")));
  CHECK(!page->findChild<QCheckBox *>(QStringLiteral("lang-password-cookie-notices")));
  CHECK(page->findChild<QCheckBox *>(QStringLiteral("lang-password-autofill-toggle")));

  QTemporaryDir privateDirectory;
  CHECK(privateDirectory.isValid());
  BrowserProfileService privateProfile(privateDirectory.path(), nullptr, nullptr, true);
  LangPasswordPage privatePage(&privateProfile);
  auto *privateAutofill = privatePage.findChild<QCheckBox *>(QStringLiteral("lang-password-autofill-toggle"));
  CHECK(privateAutofill && !privateAutofill->isEnabled());
  CHECK(!privatePage.findChild<QCheckBox *>(QStringLiteral("lang-password-fingerprinting")));
  CHECK(!privatePage.findChild<QCheckBox *>(QStringLiteral("lang-password-cookie-notices")));
  std::cout << "PASS: New Tab navigation, reload, failure, redirect, rapid navigation, tab switching, crash, favicon restoration and Lang Password UI\n";
}
