// The web app window's quick-access button (webapp/web_app_quick_launcher.h)
// and feature panel (webapp/web_app_panel_host.h): downloads, song
// recognition and sound effects for the app's page, inside the app window.
// The page stays the window's current tab under the panel: never hidden,
// switched or reloaded, so its media keeps playing.
#include "browser_window.h"

#include "core/browser_icons.h"
#include "core/browser_profile_service.h"
#include "core/web_app_installer.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "downloads/media_platform_registry.h"
#include "engine/gecko/gecko_engine_view.h"
#include "i18n/i18n.h"
#include "pulse/song_finder_settings_page.h"
#include "webapp/web_app_panel_host.h"
#include "webapp/web_app_quick_launcher.h"
#include "webapp/web_app_quick_launcher_settings.h"

#include <QSettings>
#include <QPixmap>
#include <QStackedWidget>
#include <QTimer>

#include <algorithm>
#include <utility>

using dalinira::i18n::I18n;
using dalinira::core::WebAppInstaller;
using dalinira::webapp::WebAppPanelHost;
using dalinira::webapp::WebAppQuickLauncher;
using dalinira::webapp::WebAppQuickLauncherSettings;

namespace {
QIcon quickItemIcon(const QString &id) {
  if (id == QLatin1String("downloads")) return BrowserIcons::icon(BrowserIcon::Download);
  if (id == QLatin1String("song_recognition")) return BrowserIcons::icon(BrowserIcon::Pulse);
  if (id == QLatin1String("sound_effects")) return BrowserIcons::icon(BrowserIcon::Audio);
  return {};
}

bool hasMediaScope(const QUrl &url, const QString &appName) {
  const QString host = MediaPlatformRegistry::canonicalHost(url);
  static const QStringList mediaDomains{
      QStringLiteral("youtube.com"), QStringLiteral("youtu.be"), QStringLiteral("youtube-nocookie.com"),
      QStringLiteral("spotify.com"), QStringLiteral("spotify.link"), QStringLiteral("netflix.com"),
      QStringLiteral("disneyplus.com"), QStringLiteral("primevideo.com"), QStringLiteral("tiktok.com"),
      QStringLiteral("instagram.com"), QStringLiteral("instagr.am"), QStringLiteral("twitch.tv"),
      QStringLiteral("vimeo.com"), QStringLiteral("dailymotion.com"), QStringLiteral("soundcloud.com"),
      QStringLiteral("deezer.com"), QStringLiteral("bandcamp.com"), QStringLiteral("music.apple.com"),
      QStringLiteral("tv.apple.com"), QStringLiteral("hulu.com"), QStringLiteral("max.com"),
      QStringLiteral("hbomax.com"), QStringLiteral("crunchyroll.com"), QStringLiteral("bilibili.com")};
  const auto matches = [&host](const QString &domain) { return MediaPlatformRegistry::matchesDomain(host, domain); };
  if (std::any_of(mediaDomains.cbegin(), mediaDomains.cend(), matches) || MediaPlatformRegistry::isDirectMediaUrl(url))
    return true;

  // Amazon storefronts share their hosts with Prime Video. A store URL or
  // an arbitrary manifest name is insufficient to classify a storefront.
  static const QStringList amazonDomains{
      QStringLiteral("amazon.com"), QStringLiteral("amazon.co.uk"), QStringLiteral("amazon.de"),
      QStringLiteral("amazon.fr"), QStringLiteral("amazon.it"), QStringLiteral("amazon.es"),
      QStringLiteral("amazon.ca"), QStringLiteral("amazon.com.tr"), QStringLiteral("amazon.co.jp"),
      QStringLiteral("amazon.com.au"), QStringLiteral("amazon.in"), QStringLiteral("amazon.com.br")};
  if (!std::any_of(amazonDomains.cbegin(), amazonDomains.cend(), matches)) return false;
  const QString path = url.path();
  const auto under = [&path](const QString &prefix) {
    return path == prefix || path.startsWith(prefix + QLatin1Char('/'));
  };
  return under(QStringLiteral("/gp/video")) || under(QStringLiteral("/primevideo")) ||
         (under(QStringLiteral("/video")) && appName.contains(QLatin1String("prime video"), Qt::CaseInsensitive));
}

bool isMediaPlatform(const BrowserTabInfo &tab) {
  if (!tab.webApp || !tab.engineView) return false;
  const auto &app = *tab.webApp;
  if (hasMediaScope(app.startUrl, app.name) || hasMediaScope(app.scope, app.name)) return true;
  const auto *view = qobject_cast<dalinira::engine::GeckoEngineView *>(tab.engineView.data());
  const QUrl current = tab.engineView->url();
  return WebAppInstaller::isInScope(app, current) &&
         (hasMediaScope(current, app.name) || tab.engineView->isAudible() || (view && view->isMediaPlaying()));
}
}  // namespace

QString BrowserWindow::webAppQuickLauncherPositionKey() const {
  return webApp_ ? QStringLiteral("webApps/%1/quickLauncherY").arg(webApp_->id) : QString();
}

void BrowserWindow::setupWebAppQuickLauncher() {
  if (!webApp_ || webAppQuickLauncher_ || !pageStack_) return;
  // The panel first: the button is created after it and stays above it.
  webAppPanel_ = new WebAppPanelHost(this, pageStack_);
  webAppPanel_->setBackIcon(BrowserIcons::backIcon());
  webAppPanel_->setBackToolTip(I18n::text(QStringLiteral("webapp.panel.back")));
  webAppPanel_->setOverlayHook([this](QWidget *panel) {
    keepOverlayAboveNativePage(panel);
    // The button above the panel.
    if (webAppQuickLauncher_) webAppQuickLauncher_->relayout();
  });
  connect(webAppPanel_, &WebAppPanelHost::openedChanged, this, [this](bool opened) {
    updateWebAppTitleBar();
    if (!opened) {
      if (auto *view = currentEngineView()) view->setFocus(Qt::OtherFocusReason);
    }
  });

  webAppQuickLauncher_ = new WebAppQuickLauncher(this, pageStack_, this);
  webAppQuickLauncher_->setOverlayHook([this](QWidget *button) { keepOverlayAboveNativePage(button); });
  webAppQuickLauncher_->setMainIcons(BrowserIcons::icon(BrowserIcon::Grid), BrowserIcons::icon(BrowserIcon::Close));
  connect(webAppQuickLauncher_, &WebAppQuickLauncher::verticalFractionChanged, this, [this](double fraction) {
    QSettings().setValue(webAppQuickLauncherPositionKey(), fraction);
  });
  connect(webAppQuickLauncher_, &WebAppQuickLauncher::itemTriggered, this, &BrowserWindow::triggerWebAppQuickItem);
  connect(&WebAppQuickLauncherSettings::instance(), &WebAppQuickLauncherSettings::changed, this,
          &BrowserWindow::applyWebAppQuickLauncherSettings);
  connect(&WebAppQuickLauncherSettings::instance(), &WebAppQuickLauncherSettings::behaviorChanged, this,
          &BrowserWindow::applyWebAppQuickLauncherBehavior);
  connect(&WebAppQuickLauncherSettings::instance(), &WebAppQuickLauncherSettings::installedAppsChanged, this,
          [this](const QString &path) {
    if (services_.profileService && services_.profileService->profilePath() == path)
      applyWebAppQuickLauncherSettings();
  });
  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged, this,
          &BrowserWindow::applyWebAppQuickLauncherSettings);
  applyWebAppQuickLauncherSettings();
}

void BrowserWindow::applyWebAppQuickLauncherSettings() {
  if (!webAppQuickLauncher_) return;
  auto &settings = WebAppQuickLauncherSettings::instance();
  const WebAppInstaller installer(services_.profileService ? services_.profileService->profilePath() : QString(),
                                  {}, {});
  QVector<WebAppQuickLauncher::Item> items;
  for (const QString &id : settings.items()) {
    const QString appId = WebAppQuickLauncherSettings::appIdFromShortcut(id);
    if (appId.isEmpty()) {
      items.push_back({id, quickItemIcon(id), I18n::text(WebAppQuickLauncherSettings::itemTitleKey(id)), true});
      continue;
    }
    const auto app = installer.find(appId);
    if (!app) continue;
    const QImage image = installer.installedIcon(*app);
    const QIcon icon = image.isNull() ? BrowserIcons::icon(BrowserIcon::Website) : QIcon(QPixmap::fromImage(image));
    items.push_back({id, icon, app->name, image.isNull()});
  }
  // Settings: always the ring's last button, so the preferences stay
  // reachable from the widget whatever items are chosen (not a
  // configurable item: it cannot be removed by mistake).
  if (!items.isEmpty())
    items.push_back({QStringLiteral("settings"), BrowserIcons::icon(BrowserIcon::Settings),
                     I18n::text(QStringLiteral("webapp.quick.settings")), true});
  webAppQuickLauncher_->setItems(items);
  webAppQuickLauncher_->setMainToolTips(I18n::text(QStringLiteral("webapp.quick.open")),
                                        I18n::text(QStringLiteral("webapp.quick.close")));
  webAppQuickLauncher_->setPageToolTips(I18n::text(QStringLiteral("webapp.quick.previous_page")),
                                        I18n::text(QStringLiteral("webapp.quick.next_page")));
  if (webAppPanel_) {
    webAppPanel_->setBackToolTip(I18n::text(QStringLiteral("webapp.panel.back")));
  }
  applyWebAppQuickLauncherBehavior();
}

void BrowserWindow::applyWebAppQuickLauncherBehavior() {
  if (!webAppQuickLauncher_ || !webApp_) return;
  const auto &settings = WebAppQuickLauncherSettings::instance();
  const auto behavior = settings.behavior();
  const auto *tab = activeWebAppTab();
  const QString &appId = tab ? tab->webApp->id : webApp_->id;
  const bool fullscreen = isFullScreen();
  if (fullscreen && webAppPanel_) webAppPanel_->closePanel();
  const bool hiddenFullscreen = fullscreen && behavior.fullscreen == WebAppQuickLauncherSettings::Fullscreen::Hidden;
  webAppQuickLauncher_->setBehavior(behavior, fullscreen && !hiddenFullscreen);
  bool saved = false;
  const double fraction = QSettings().value(webAppQuickLauncherPositionKey()).toDouble(&saved);
  webAppQuickLauncher_->setVerticalFraction(saved ? fraction : 0.5);
  webAppQuickLauncher_->setSuspended(!settings.enabled() || !webAppQuickLauncher_->hasItems() ||
                                    settings.appHidden(appId) || hiddenFullscreen);
}

void BrowserWindow::triggerWebAppQuickItem(const QString &id, QWidget *) {
  if (!webApp_) return;
  if (id == QLatin1String("downloads")) showMediaDownloads();
  else if (id == QLatin1String("song_recognition")) showSongFinder();
  else if (id == QLatin1String("sound_effects")) showAudioEffects();
  else if (id == QLatin1String("settings")) showWebAppPanelPage(QStringLiteral("settings"));
  else if (services_.profileService) {
    const QString appId = WebAppQuickLauncherSettings::appIdFromShortcut(id);
    if (appId.isEmpty()) return;
    const WebAppInstaller installer(services_.profileService->profilePath(), {}, {});
    if (const auto app = installer.find(appId))
      activateWebAppPlatform(*app);
    else
      QTimer::singleShot(0, this, [installer, appId] {
        if (!installer.find(appId)) WebAppQuickLauncherSettings::instance().removeAppShortcut(appId);
      });
  }
}

const BrowserTabInfo *BrowserWindow::activeWebAppTab() const {
  if (!webApp_ || !tabStrip_) return nullptr;
  const int index = tabStrip_->currentIndex();
  return index >= 0 && index < tabs_.size() && tabs_[index].webApp ? &tabs_[index] : nullptr;
}

void BrowserWindow::updateWebAppMediaFocus(const BrowserTabInfo &active) {
  if (!active.webApp || !active.engineView) return;
  if (isMediaPlatform(active)) {
    // A media view may still be playing after an earlier visit to a tool
    // app. Quiet every other media platform in this window before resuming
    // sound on the selected one.
    for (const BrowserTabInfo &tab : std::as_const(tabs_)) {
      if (tab.id == active.id || !isMediaPlatform(tab)) continue;
      if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(tab.engineView.data()))
        gecko->setInactiveMediaSuspended(true);
    }
  }
  if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(active.engineView.data()))
    gecko->setInactiveMediaSuspended(false);
}

bool BrowserWindow::activateWebAppPlatform(const dalinira::core::InstalledWebApp &app, const QUrl &page) {
  if (!webApp_ || isSwitchingTab_ || property("daliniraTabClosing").toBool()) return false;
  const QUrl target = page.isEmpty() ? app.startUrl : page;
  if (WebAppInstaller::navigationAction(app, target, QStringLiteral("document"), QStringLiteral("GET"), true) !=
      WebAppInstaller::NavigationAction::Allow) return false;

  if (webAppPanel_ && webAppPanel_->isOpen()) webAppPanel_->closePanel();
  for (int index = 0; index < tabs_.size(); ++index) {
    const auto &tab = tabs_[index];
    if (tab.webApp && tab.webApp->id == app.id && tab.engineView) {
      switchTab(index);
      return true;
    }
  }
  // A platform starts on first use. Existing views keep their own Gecko
  // history and participate in the normal tab lifecycle and memory policy.
  return addPageTab(target, -1, false, app.name, true, &app) >= 0;
}

bool BrowserWindow::webAppPanelBack() {
  return webAppPanel_ && webAppPanel_->isOpen() && webAppPanel_->back();
}

void BrowserWindow::showWebAppPanelPage(const QString &id, const QUrl &mediaUrl, bool analyze,
                                        int settingsCategory) {
  if (!webApp_ || !webAppPanel_) return;
  if (id == QLatin1String("settings")) {
    // The browser's own Settings page (one system), opened where the Quick
    // Access preferences are unless another category was asked for.
    const auto category = settingsCategory < 0 ? SettingsPage::Category::WebApps
                                               : static_cast<SettingsPage::Category>(settingsCategory);
    if (category == SettingsPage::Category::Bookmarks) {
      triggerBrowserAction(QStringLiteral("bookmarks.manager"));
      return;
    }
    if (!webAppSettingsPage_) webAppSettingsPage_ = createSettingsPage(category);
    else {
      webAppSettingsPage_->refreshPreferences();
      webAppSettingsPage_->setCategory(category);
    }
    webAppPanel_->push(webAppSettingsPage_, QStringLiteral("menu.settings"));
  } else if (id == QLatin1String("downloads")) {
    if (!services_.mediaDownload) return;
    if (!webAppDownloadsPage_) {
      webAppDownloadsPage_ = new MediaDownloadPage(services_.mediaDownload, services_.profileService, nullptr, true);
      connect(webAppDownloadsPage_, &MediaDownloadPage::internalMediaOpenRequested, this, &BrowserWindow::openLocalMedia);
    }
    webAppDownloadsPage_->setSourceUrl(mediaUrl, analyze);
    webAppPanel_->push(webAppDownloadsPage_, QStringLiteral("newtab.downloads"));
  } else if (id == QLatin1String("song_recognition")) {
    if (!webAppSongFinderPage_) {
      webAppSongFinderPage_ = new SongFinderPage(services_.songRecognition, nullptr, true);
      connect(webAppSongFinderPage_, &SongFinderPage::openPreferencesRequested, this,
              [this] { showWebAppPanelPage(QStringLiteral("song_recognition_settings")); });
      // A result's search: in a browser window.
      connect(webAppSongFinderPage_, &SongFinderPage::openUrlRequested, this,
              [this](const QUrl &url) { openInBrowserWindow(url); });
    }
    webAppPanel_->push(webAppSongFinderPage_, QStringLiteral("webapp.quick.song_recognition"));
  } else if (id == QLatin1String("song_recognition_settings")) {
    if (!webAppSongSettingsPage_) {
      webAppSongSettingsPage_ = new SongFinderSettingsPage(services_.songFinderSettings);
      connect(webAppSongSettingsPage_, &SongFinderSettingsPage::closeTabRequested, this,
              [this] { webAppPanelBack(); });
    }
    webAppPanel_->push(webAppSongSettingsPage_, QStringLiteral("pulse.settings_tab_title"));
  } else if (id == QLatin1String("sound_effects")) {
    if (!webAppAudioEffectsPage_) {
      webAppAudioEffectsPage_ = new AudioEffectsPage(services_.audioEffects);
      webAppAudioEffectsPage_->setPlatformMeterSource([this] {
        const auto *tab = activeWebAppTab();
        return tab ? tab->engineView.data() : nullptr;
      });
      connect(webAppAudioEffectsPage_, &AudioEffectsPage::eqPresetBrowserRequested, this,
              [this] { showWebAppPanelPage(QStringLiteral("eq_presets")); });
    }
    webAppPanel_->push(webAppAudioEffectsPage_, QStringLiteral("menu.audio_effects"));
  } else if (id == QLatin1String("eq_presets")) {
    if (!webAppEqPresetPage_) webAppEqPresetPage_ = new EqPresetPage(services_.audioEffects);
    webAppPanel_->push(webAppEqPresetPage_, QStringLiteral("menu.eq_presets"));
  }
  // The button above the panel's pages.
  if (webAppQuickLauncher_) webAppQuickLauncher_->relayout();
}
