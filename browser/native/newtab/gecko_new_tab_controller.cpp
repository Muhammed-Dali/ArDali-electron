#include "newtab/gecko_new_tab_controller.h"
#include "browser_window.h"
#include "core/browser_profile_service.h"
#include "core/search_engine_definition.h"
#include "core/search_suggestion_service.h"
#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_performance_manager.h"
#include "downloads/download_ui_model.h"
#include "engine/gecko/gecko_engine_view.h"
#include "engine/gecko/gecko_session.h"
#include "i18n/i18n.h"
#include "layout/browser_layout.h"
#include "layout/theme_catalog.h"
#include "newtab/new_tab_asset_resolver.h"
#include "newtab/new_tab_background_store.h"
#include "newtab/new_tab_html.h"
#include "newtab/new_tab_scheme.h"
#include "newtab/new_tab_shortcuts.h"
#include "settings/settings_page.h"
#include <QApplication>
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFileDialog>
#include <QFileInfo>
#include <QIcon>
#include <QImage>
#include <QImageReader>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
namespace {
const QString prefix = QStringLiteral("ui_gecko/browser/geckoNewTab/");
bool web(const QUrl &u) {
  return u.isValid() && !u.host().isEmpty() && u.userName().isEmpty() &&
         u.password().isEmpty() &&
         (u.scheme() == QLatin1String("http") ||
          u.scheme() == QLatin1String("https"));
}
QString visualPath(const QString &key) {
  if (key == QLatin1String("appTheme"))
    return QStringLiteral("appearance/theme");
  if (key == QLatin1String("backgroundSource"))
    return QStringLiteral("ui_gecko/browser/backgroundSource");
  if (key == QLatin1String("backgroundVisible"))
    return QStringLiteral("ui_gecko/browser/backgroundVisible");
  if (key == QLatin1String("shortcuts"))
    return QStringLiteral("ui_gecko/browser/showFrequentSites");
  // The same values as Settings › Appearance (and the other engines' keys).
  if (key == QLatin1String("frequentPanelOpacity"))
    return QStringLiteral("ui_gecko/browser/frequentSitesPanelOpacity");
  if (key == QLatin1String("frequentIconOpacity"))
    return QStringLiteral("ui_gecko/browser/frequentSitesIconOpacity");
  if (key == QLatin1String("showDownloadsCard"))
    return QStringLiteral("ui_gecko/browser/") + key;
  return prefix + key;
}
bool validWidgetOrder(const QString &value) {
  const QStringList parts = value.split(QLatin1Char(','));
  static const QStringList kWidgets = {
      QStringLiteral("downloads"), QStringLiteral("bookmarks"),
      QStringLiteral("recent"), QStringLiteral("sleeping")};
  if (parts.size() != kWidgets.size())
    return false;
  for (const QString &w : kWidgets)
    if (!parts.contains(w))
      return false;
  return true;
}
QJsonObject defaults() {
  return {{"theme", "plain"},
          {"appTheme", "system"},
          {"resolvedAppTheme", "dark"},
          {"activeThemeId", "default"},
          {"backgroundSource", "builtin"},
          {"customColor", "#1e3a5f"},
          {"backgroundFit", "cover"},
          {"backgroundVisible", false},
          {"searchVisible", true},
          {"clock", true},
          {"date", true},
          {"shortcuts", true},
          {"shortcutRows", 2},
          {"dim", 0},
          {"frequentPanelOpacity", 72},
          {"frequentIconOpacity", 82},
          {"clockStyle", "wall"},
          {"clockPosition", "top-right"},
          {"clockFormat", "auto"},
          {"showDownloadsCard", false},
          {"showBookmarksWidget", false},
          {"showRecentWidget", false},
          {"showSleepingWidget", false},
          {"widgetOrder", "downloads,bookmarks,recent,sleeping"},
          {"widgetSize", "compact"},
          {"widgetPosition", "bottom"}};
}
const QStringList &builtinBackgroundSources() {
  static const QStringList sources = {
      QStringLiteral("builtin"),
      QStringLiteral("dalinira-prism"),
      QStringLiteral("dalinira-aurora-wave"),
      QStringLiteral("dalinira-obsidian"),
      QStringLiteral("abstract-ribbons"),
      QStringLiteral("abstract-geo"),
      QStringLiteral("abstract-waves"),
      QStringLiteral("abstract-mesh"),
      QStringLiteral("space-eclipse"),
      QStringLiteral("space-nebula"),
      QStringLiteral("space-ringed"),
      QStringLiteral("space-galaxy"),
      QStringLiteral("nature-mountains"),
      QStringLiteral("nature-forest"),
      QStringLiteral("nature-lake"),
      QStringLiteral("nature-waterfall"),
      QStringLiteral("photo-storm-sky"),
      QStringLiteral("photo-golden-dunes"),
      QStringLiteral("photo-ocean-horizon"),
      QStringLiteral("photo-alpine-dawn"),
      QStringLiteral("gradient-violet"),
      QStringLiteral("gradient-aurora"),
      QStringLiteral("gradient-ocean"),
      QStringLiteral("gradient-sunset"),
      QStringLiteral("gradient-emerald-night"),
      QStringLiteral("gradient-rose-gold"),
      QStringLiteral("solid-indigo"),
      QStringLiteral("solid-magenta"),
      QStringLiteral("solid-teal"),
      QStringLiteral("solid-ember"),
      QStringLiteral("solid-sky"),
      QStringLiteral("solid-slate"),
      QStringLiteral("minimal-paper"),
      QStringLiteral("minimal-mist"),
      QStringLiteral("minimal-charcoal"),
      QStringLiteral("minimal-horizon"),
      QStringLiteral("custom"),
      QStringLiteral("custom-color"),
  };
  return sources;
}
bool validVisual(const QString &key, const QJsonValue &value) {
  if (key == QLatin1String("customColor")) {
    static const QRegularExpression hex(
        QStringLiteral("\\A#[0-9a-fA-F]{6}\\z"));
    return value.isString() && hex.match(value.toString()).hasMatch();
  }
  if (key == QLatin1String("activeThemeId"))
    return value.isString() && dalinira::theme::isValidThemeId(value.toString());
  if (key == QLatin1String("backgroundSource")) {
    if (!value.isString())
      return false;
    const QString s = value.toString();
    return builtinBackgroundSources().contains(s) ||
           NewTabBackgroundStore::isValidGalleryImageId(s);
  }
  if (key == QLatin1String("widgetOrder"))
    return value.isString() && validWidgetOrder(value.toString());
  if (key == QLatin1String("shortcutRows"))
    return value.isDouble() && value.toDouble() == value.toInt(-1) &&
           (value.toInt() == 1 || value.toInt() == 2);
  const auto base = defaults().value(key);
  if (base.isBool())
    return value.isBool();
  if (base.isDouble())
    return value.isDouble() && value.toDouble() == value.toInt(-1) &&
           value.toInt() >= 0 &&
           value.toInt() <= (key == QLatin1String("dim") ? 80 : 100);
  const QHash<QString, QStringList> choices{
      {"theme", {"plain", "flow"}},
      {"appTheme", {"system", "light", "dark"}},
      {"resolvedAppTheme", {"light", "dark"}},
      {"backgroundFit", {"cover", "contain", "center"}},
      {"clockStyle",
       {"classic", "digital", "flip", "minimal", "modern-analog", "neon",
        "wall"}},
      {"clockPosition",
       {"auto", "center", "top-left", "top-right", "bottom-left",
        "bottom-right"}},
      {"clockFormat", {"auto", "12", "24"}},
      {"widgetSize", {"compact", "medium", "large"}},
      {"widgetPosition", {"bottom", "left", "right"}}};
  return value.isString() && choices.value(key).contains(value.toString());
}
// A stored visual setting as its default's JSON type. QSettings' INI backend
// returns what this controller wrote as typed values (bool, int) as strings
// after a restart ("true", "72"); the host accepts only the exact types.
// Anything unrecognised or out of range is the default.
QJsonValue storedVisual(const QString &key, const QVariant &stored) {
  const QJsonValue fallback = defaults().value(key);
  if (!stored.isValid())
    return fallback;
  QJsonValue value;
  if (fallback.isBool()) {
    if (stored.typeId() == QMetaType::Bool)
      value = stored.toBool();
    else if (stored.toString() == QLatin1String("true") ||
             stored.toString() == QLatin1String("false"))
      value = stored.toString() == QLatin1String("true");
  } else if (fallback.isDouble()) {
    bool ok = false;
    const int number = stored.toString().toInt(&ok);
    if (ok)
      value = number;
  } else if (stored.canConvert<QString>()) {
    value = stored.toString();
  }
  return validVisual(key, value) ? value : fallback;
}
bool exactAction(const QJsonObject &action, const QStringList &keys) {
  if (action.size() != keys.size())
    return false;
  for (auto it = action.begin(); it != action.end(); ++it)
    if (!keys.contains(it.key()))
      return false;
  return true;
}
// Message budgets: one IPC frame is at most 64 KiB.
constexpr int kStateBudget = 56 * 1024;
constexpr int kSuggestionBudget = 56 * 1024;
constexpr int kIconBytes =
    3000; // raw PNG; under the host's 8192-character data URL limit
int compactSize(const QJsonValue &value) {
  return value.isObject() ? QJsonDocument(value.toObject())
                                .toJson(QJsonDocument::Compact)
                                .size()
                          : QJsonDocument(value.toArray())
                                .toJson(QJsonDocument::Compact)
                                .size();
}
// Drops icons (from the last entry) until `list` fits `budget` with `rest`.
void fitIcons(QJsonArray &list, int rest, int budget) {
  for (qsizetype i = list.size() - 1;
       i >= 0 && rest + compactSize(list) > budget; --i) {
    QJsonObject entry = list[i].toObject();
    entry.remove(QStringLiteral("icon"));
    list[i] = entry;
  }
}
// Cached re-encoded JPEG data URLs for profile-stored backgrounds & thumbnails.
// Keyed by path + size + mtime so theme switches never re-decode images.
QString cachedImageDataUrl(const QString &path, int maxWidth, int maxHeight,
                           int quality) {
  static QHash<QString, QString> cache;
  const QFileInfo info(path);
  if (!info.exists())
    return {};
  const QString key = path + QLatin1Char('|') + QString::number(info.size()) +
                      QLatin1Char('|') +
                      QString::number(info.lastModified().toMSecsSinceEpoch()) +
                      QLatin1Char('|') + QString::number(maxWidth);
  const auto it = cache.constFind(key);
  if (it != cache.cend())
    return it.value();
  QImageReader reader(path);
  const QSize size = reader.size();
  if (size.isValid() && (size.width() > maxWidth || size.height() > maxHeight))
    reader.setScaledSize(size.scaled(maxWidth, maxHeight, Qt::KeepAspectRatio));
  QString data;
  const QImage image = reader.read();
  if (!image.isNull()) {
    QByteArray jpeg;
    QBuffer buffer(&jpeg);
    if (buffer.open(QIODevice::WriteOnly) &&
        image.convertToFormat(QImage::Format_RGB32).save(&buffer, "JPEG", quality) &&
        jpeg.size() <= 3 * 1024 * 1024)
      data = QStringLiteral("data:image/jpeg;base64,") +
             QString::fromLatin1(jpeg.toBase64());
  }
  if (cache.size() > 32)
    cache.clear();
  cache.insert(key, data);
  return data;
}
QString customBackgroundData(const QString &path) {
  return cachedImageDataUrl(path, 1920, 1200, 82);
}
QString itemId(const QUrl &u) {
  return QString::fromLatin1(
      QCryptographicHash::hash(u.toEncoded(), QCryptographicHash::Sha256)
          .toHex()
          .left(32));
}
} // namespace
GeckoNewTabController::GeckoNewTabController(
    dalinira::engine::GeckoEngineView *view, BrowserWindow *window,
    BrowserProfileService *profile)
    : QObject(view), view_(view), window_(window), profile_(profile) {
  connect(view, &dalinira::engine::GeckoEngineView::newTabRequested, this,
          [this] { refresh(true); });
  connect(view, &dalinira::engine::GeckoEngineView::internalAction, this,
          [this](const QJsonObject &event) { action(event); });
  if (profile_) {
    connect(profile_, &BrowserProfileService::searchEngineChanged, this,
            [this] { scheduleRefresh(); });
    connect(profile_, &BrowserProfileService::searchSuggestionsChanged, this,
            [this](bool) { scheduleRefresh(); });
    connect(profile_, &BrowserProfileService::historyChanged, this,
            [this] { scheduleRefresh(); });
    connect(profile_, &BrowserProfileService::bookmarksChanged, this,
            [this] { scheduleRefresh(); });
    connect(profile_, &BrowserProfileService::downloadsChanged, this,
            [this] { scheduleRefresh(); });
  }
  if (window_) {
    if (auto *dlModel = window_->downloadUiModel()) {
      connect(dlModel, &DownloadUiModel::changed, this,
              [this] { scheduleRefresh(); });
    }
    if (auto *tm = window_->tabManager()) {
      connect(tm, &TabManager::tabRemoved, this,
              [this](TabManager::TabId) { scheduleRefresh(); });
      if (auto *perf = tm->performanceManager()) {
        connect(perf, &dalinira::TabPerformanceManager::tabLifecycleStateChanged, this,
                [this](TabManager::TabId, dalinira::TabLifecycleState) { scheduleRefresh(); });
        connect(perf, &dalinira::TabPerformanceManager::tabDiscarded, this,
                [this](TabManager::TabId) { scheduleRefresh(); });
        connect(perf, &dalinira::TabPerformanceManager::tabRestored, this,
                [this](TabManager::TabId) { scheduleRefresh(); });
        connect(perf, &dalinira::TabPerformanceManager::tabFrozen, this,
                [this](TabManager::TabId) { scheduleRefresh(); });
        connect(perf, &dalinira::TabPerformanceManager::tabResumed, this,
                [this](TabManager::TabId) { scheduleRefresh(); });
      }
    }
  }
}
void GeckoNewTabController::scheduleRefresh() {
  if (refreshScheduled_)
    return;
  refreshScheduled_ = true;
  QPointer<GeckoNewTabController> guard(this);
  QTimer::singleShot(0, this, [guard] {
    if (!guard)
      return;
    guard->refreshScheduled_ = false;
    guard->refresh(false);
  });
}
bool GeckoNewTabController::suggestionsAllowed() const {
  return profile_ && !profile_->isPrivate() && window_ &&
         !window_->isIncognito();
}
bool GeckoNewTabController::suggestionsEnabled() const {
  return suggestionsAllowed() && profile_->searchSuggestions() &&
         profile_->searchSuggestions()->isEnabled();
}
QString GeckoNewTabController::faviconData(const QUrl &url, int maxBytes) {
  if (!profile_ || !web(url))
    return {};
  QIcon icon = cachedNewTabFavicon(profile_, url);
  if (icon.isNull())
    icon = platformPresetFavicon(url);
  if (icon.isNull())
    return {};
  const QString key = url.toString(QUrl::FullyEncoded);
  const auto memo = iconMemo_.constFind(key);
  if (memo != iconMemo_.cend() && memo->first == icon.cacheKey())
    return memo->second;
  QString data;
  // Decoded by Qt and re-encoded as a small PNG: only pixels reach the page.
  for (const int size : {48, 32}) {
    // At device pixel ratio 1: on a HiDPI desktop pixmap(size) is larger.
    const QImage image = icon.pixmap(QSize(size, size), 1.0)
                             .toImage()
                             .convertToFormat(QImage::Format_ARGB32);
    if (image.isNull() || image.width() > size || image.height() > size)
      continue;
    QByteArray png;
    QBuffer buffer(&png);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG") ||
        png.isEmpty())
      continue;
    if (png.size() <= maxBytes) {
      data = QStringLiteral("data:image/png;base64,") +
             QString::fromLatin1(png.toBase64());
      break;
    }
  }
  if (iconMemo_.size() > 256)
    iconMemo_.clear();
  iconMemo_.insert(key, {icon.cacheKey(), data});
  return data;
}
void GeckoNewTabController::setWindow(BrowserWindow *window) {
  window_ = window;
}
bool GeckoNewTabController::active() const {
  return view_ && window_ && view_->isEngineActive() && view_->isVisible() &&
         window_->isVisible() && !window_->isMinimized() &&
         view_->window() == window_ &&
         (window_->isActiveWindow() || QApplication::activeWindow() == window_);
}
QJsonObject GeckoNewTabController::currentVisualState() {
  QJsonObject visual = defaults();
  QSettings settings;
  for (auto i = visual.begin(); i != visual.end(); ++i) {
    if (i.key() == QLatin1String("appTheme") ||
        i.key() == QLatin1String("resolvedAppTheme") ||
        i.key() == QLatin1String("activeThemeId"))
      continue;
    QVariant stored = settings.value(visualPath(i.key()));
    // Values this New Tab kept under its own key before they were shared.
    if (!stored.isValid())
      stored = settings.value(prefix + i.key());
    i.value() = storedVisual(i.key(), stored);
  }
  visual.insert(
      QStringLiteral("appTheme"),
      dalinira::layout::appearanceThemeToString(
          dalinira::layout::currentAppearanceTheme()));
  visual.insert(QStringLiteral("resolvedAppTheme"),
                dalinira::layout::applicationUsesLightTheme()
                    ? QStringLiteral("light")
                    : QStringLiteral("dark"));
  visual.insert(QStringLiteral("activeThemeId"),
                dalinira::theme::activeThemeId());
  return visual;
}
QList<BrowserHistoryEntry> GeckoNewTabController::recentVisitedWidgetEntries(
    const BrowserProfileService *profile, int limit) {
  QList<BrowserHistoryEntry> result;
  if (!profile || profile->isPrivate() || limit <= 0)
    return result;
  QSettings settings;
  const qint64 clearedSecs =
      settings.value(prefix + QStringLiteral("recentClearedAtSecs"), 0)
          .toLongLong();
  const QStringList clearedSameSecUrls =
      settings.value(prefix + QStringLiteral("recentClearedSameSecUrls"))
          .toStringList();
  const bool clearedInclusive =
      settings.value(prefix + QStringLiteral("recentClearedInclusive"), false)
          .toBool();
  QHash<QString, bool> seen;
  for (const auto &h : profile->recentHistory()) {
    if (result.size() >= limit)
      break;
    if (!web(h.url))
      continue;
    if (clearedSecs > 0) {
      if (!h.visitedAt.isValid())
        continue;
      const qint64 visitedSecs = h.visitedAt.toUTC().toSecsSinceEpoch();
      if (visitedSecs < clearedSecs)
        continue;
      if (visitedSecs == clearedSecs &&
          (clearedInclusive ||
           clearedSameSecUrls.contains(h.url.toString(QUrl::FullyEncoded))))
        continue;
    }
    const QString id = itemId(h.url);
    if (seen.contains(id))
      continue;
    seen.insert(id, true);
    result.append(h);
  }
  return result;
}
void GeckoNewTabController::clearRecentVisitedWidget(
    const BrowserProfileService *profile) {
  if (profile && profile->isPrivate())
    return;
  qint64 clearedSecs = QDateTime::currentSecsSinceEpoch();
  QStringList sameSecUrls;
  if (profile) {
    const auto allHistory = profile->recentHistory();
    for (const auto &h : allHistory) {
      if (!h.visitedAt.isValid())
        continue;
      const qint64 ts = h.visitedAt.toUTC().toSecsSinceEpoch();
      if (ts > clearedSecs)
        clearedSecs = ts;
    }
    for (const auto &h : allHistory) {
      if (!h.visitedAt.isValid())
        continue;
      if (h.visitedAt.toUTC().toSecsSinceEpoch() == clearedSecs) {
        const QString encoded = h.url.toString(QUrl::FullyEncoded);
        if (!sameSecUrls.contains(encoded))
          sameSecUrls.append(encoded);
      }
    }
  }
  QSettings settings;
  settings.setValue(prefix + QStringLiteral("recentClearedAtSecs"),
                    clearedSecs);
  settings.setValue(prefix + QStringLiteral("recentClearedSameSecUrls"),
                    sameSecUrls);
  settings.setValue(prefix + QStringLiteral("recentClearedInclusive"),
                    profile == nullptr);
  settings.sync();
}
void GeckoNewTabController::refresh(bool document) {
  if (!view_)
    return;
  QJsonArray providers, configuration;
  QString configured = profile_ ? profile_->configuredSearchEngineId()
                                : QStringLiteral("Google");
  for (const auto &id : {"Google", "DuckDuckGo", "Startpage", "Mojeek"})
    providers.append(QJsonObject{{"id", id}, {"label", id}});
  if (profile_)
    for (const auto &p : profile_->customSearchEngines()) {
      configuration.append(
          QJsonObject{{"id", p.name}, {"template", p.urlTemplate}});
      // The legacy setter aliases these names even for a custom provider.
      if (QStringList{QStringLiteral("bing"), QStringLiteral("brave"),
                      QStringLiteral("brave search")}
              .contains(p.name.toLower()))
        continue;
      providers.append(QJsonObject{{"id", p.name}, {"label", p.name}});
    }
  QJsonObject visual = currentVisualState();
  QSettings settings;
  auto *backgroundStore =
      profile_ ? profile_->newTabBackgroundStore() : nullptr;
  const bool customBackground =
      backgroundStore && backgroundStore->hasValidManagedImage();
  const QVector<NewTabBackgroundStore::GalleryImage> galleryImages =
      backgroundStore ? backgroundStore->listGalleryImages()
                      : QVector<NewTabBackgroundStore::GalleryImage>{};
  QString currentBgKey;
  if (customBackground) {
    const QFileInfo bgInfo(backgroundStore->managedImagePath());
    currentBgKey = backgroundStore->managedImagePath() + QLatin1Char('|') +
                   QString::number(bgInfo.size()) + QLatin1Char('|') +
                   QString::number(bgInfo.lastModified().toMSecsSinceEpoch());
  }
  for (const auto &g : galleryImages) {
    const QFileInfo gi(g.imagePath);
    currentBgKey += QLatin1Char(';') + g.id + QLatin1Char(':') +
                    QString::number(gi.size()) + QLatin1Char(':') +
                    QString::number(gi.lastModified().toMSecsSinceEpoch());
  }
  // A changed background reloads the New Tab document only in a tab that shows
  // New Tab; a web page must never be replaced.
  if (!document && !state_.isEmpty() && currentBgKey != lastCustomBackgroundKey_ &&
      view_ && view_->showsNewTab()) {
    document = true;
  }
  if (document) {
    lastCustomBackgroundKey_ = currentBgKey;
  }
  const QString activeBgSource = visual.value("backgroundSource").toString();
  if (activeBgSource == QLatin1String("custom") && !customBackground) {
    visual.insert("backgroundSource", QStringLiteral("builtin"));
  } else if (NewTabBackgroundStore::isValidGalleryImageId(activeBgSource) &&
             (!backgroundStore || !backgroundStore->hasValidGalleryImage(activeBgSource))) {
    visual.insert("backgroundSource", QStringLiteral("builtin"));
  }
  const int maxShortcuts =
      (visual.value("shortcutRows").toInt(2) == 1) ? 5 : 10;
  QJsonArray items;
  QHash<QString, QUrl> mapping;
  QHash<QString, QString> names;
  const auto add = [&](const QString &name, const QUrl &url,
                       bool pinned = false) {
    if (items.size() >= maxShortcuts || !web(url))
      return;
    const QString id = itemId(url);
    if (mapping.contains(id))
      return;
    mapping.insert(id, url);
    const QString cleanName = name.left(180);
    names.insert(id, cleanName);
    QJsonObject item{{"id", id},
                     {"name", cleanName},
                     {"url", url.toString(QUrl::FullyEncoded)}};
    if (pinned)
      item.insert("pinned", true);
    const QString icon = faviconData(url, kIconBytes);
    if (!icon.isEmpty())
      item.insert("icon", icon);
    items.append(item);
  };
  const QString source =
      settings
          .value(QStringLiteral("ui_gecko/browser/topSitesSource"),
                 QStringLiteral("frequent"))
          .toString();
  if (source == QLatin1String("custom")) {
    for (const auto &item :
         QJsonDocument::fromJson(
             settings.value(QStringLiteral("ui_gecko/browser/customShortcuts"))
                 .toByteArray())
             .array()) {
      const auto o = item.toObject();
      add(o.value("name").toString(), QUrl(o.value("url").toString()), false);
    }
  } else {
    // Pinned shortcuts appear first and are never overwritten by automatic
    // suggestions.
    for (const auto &item : dalinira::newtab::shortcuts::loadPinned()) {
      const auto o = item.toObject();
      add(o.value("name").toString(), QUrl(o.value("url").toString()), true);
    }
    if (profile_ && source == QLatin1String("bookmarks")) {
      for (const auto &item :
           profile_->quickAccessItems(QStringLiteral("gecko")))
        add(item.title.isEmpty() ? item.url.host() : item.title, item.url,
            false);
    } else if (profile_) {
      for (const auto &item :
           profile_->frequentSites(20, QStringLiteral("gecko")))
        if (!profile_->isFrequentSiteHidden(item.url, QStringLiteral("gecko")))
          add(item.title.isEmpty() ? item.url.host() : item.title, item.url,
              false);
    }
  }
  QJsonArray widgetBookmarksArr;
  QHash<QString, QUrl> widgetBookmarksMap;
  if (profile_ && visual.value("showBookmarksWidget").toBool()) {
    const auto allBookmarks = profile_->bookmarkItems();
    for (const auto &b : allBookmarks) {
      if (widgetBookmarksArr.size() >= 5 || !web(b.url))
        continue;
      const QString id = itemId(b.url);
      if (widgetBookmarksMap.contains(id))
        continue;
      widgetBookmarksMap.insert(id, b.url);
      QJsonObject entry{
          {"id", id},
          {"name", (b.title.isEmpty() ? b.url.host() : b.title).left(180)},
          {"url", b.url.toString(QUrl::FullyEncoded)}};
      const QString icon = faviconData(b.url, 2048);
      if (!icon.isEmpty())
        entry.insert("icon", icon);
      widgetBookmarksArr.append(entry);
    }
  }
  QJsonArray widgetRecentArr;
  QHash<QString, QUrl> widgetRecentMap;
  if (profile_ && suggestionsAllowed() &&
      visual.value("showRecentWidget").toBool()) {
    const auto visibleRecent = recentVisitedWidgetEntries(profile_, 5);
    for (const auto &h : visibleRecent) {
      const QString id = itemId(h.url);
      if (widgetRecentMap.contains(id))
        continue;
      widgetRecentMap.insert(id, h.url);
      QJsonObject entry{
          {"id", id},
          {"name", (h.title.isEmpty() ? h.url.host() : h.title).left(180)},
          {"url", h.url.toString(QUrl::FullyEncoded)}};
      const QString icon = faviconData(h.url, 2048);
      if (!icon.isEmpty())
        entry.insert("icon", icon);
      widgetRecentArr.append(entry);
    }
  }
  int sleepingTabs = 0;
  for (QWidget *topLevel : QApplication::topLevelWidgets()) {
    if (auto *bw = qobject_cast<BrowserWindow *>(topLevel)) {
      sleepingTabs += bw->sleepingTabCount();
    }
  }
  const int downloadsCount =
      window_ ? window_->totalDownloadCount()
              : (profile_ ? profile_->recentDownloadCount() : 0);
  bool supported = false;
  for (const auto &p : providers)
    if (p.toObject().value("id") == configured)
      supported = true;
  QJsonArray galleryArr;
  for (const auto &g : galleryImages) {
    galleryArr.append(QJsonObject{{"id", g.id}, {"name", g.name.left(64)}});
  }
  const QJsonObject themesPayload = dalinira::theme::buildNewTabThemesPayload(
      dalinira::layout::applicationUsesLightTheme());
  QJsonObject next{
      {"providerId", configured},
      {"providerLabel", configured},
      {"placeholder",
       supported ? dalinira::core::searchEnginePlaceholderText(configured)
                 : configured + QStringLiteral(" (unsupported provider)")},
      {"providers", providers},
      {"items", items},
      {"source", source},
      {"visual", visual},
      {"themes", themesPayload},
      {"suggestions", suggestionsEnabled()},
      {"suggestionsAllowed", suggestionsAllowed()},
      {"removeLabel",
       I18n::text(QStringLiteral("newtab.delete_search_history_item"))
           .left(180)},
      {"cards", QJsonObject{{"downloads", downloadsCount}}},
      {"widgets", QJsonObject{{"sleepingTabs", sleepingTabs},
                              {"bookmarks", widgetBookmarksArr},
                              {"recent", widgetRecentArr}}},
      {"background", QJsonObject{{"custom", customBackground},
                                 {"allowed", suggestionsAllowed() &&
                                                 backgroundStore != nullptr},
                                 {"status", backgroundStatus_.left(240)},
                                 {"gallery", galleryArr}}}};
  {
    if (compactSize(next) > kStateBudget) {
      QJsonObject widgetsObj = next.value("widgets").toObject();
      QJsonObject rest = next;
      rest.remove("widgets");
      fitIcons(widgetRecentArr, compactSize(rest) + compactSize(widgetBookmarksArr), kStateBudget);
      widgetsObj.insert("recent", widgetRecentArr);
      fitIcons(widgetBookmarksArr, compactSize(rest) + compactSize(widgetRecentArr), kStateBudget);
      widgetsObj.insert("bookmarks", widgetBookmarksArr);
      next.insert("widgets", widgetsObj);
    }
    QJsonObject rest = next;
    rest.remove("items");
    fitIcons(items, compactSize(rest), kStateBudget);
    next.insert("items", items);
  }
  if (!suggestionsEnabled()) {
    suggestionId_ = -1;
    suggestionQuery_.clear();
    suggestionRows_ = {};
  }
  QJsonObject old = state_;
  old.remove("revision");
  const QByteArray signature =
      QJsonDocument(configuration).toJson(QJsonDocument::Compact);
  const bool changed = old != next || signature != providerConfiguration_;
  providerConfiguration_ = signature;
  if (changed || state_.isEmpty()) {
    next.insert("revision", static_cast<qint64>(++revision_));
    state_ = next;
    items_ = mapping;
    itemNames_ = names;
    widgetBookmarks_ = widgetBookmarksMap;
    widgetRecent_ = widgetRecentMap;
  }
  if (document) {
    QString markup = newTabHtml(configured, {}, {}, 0, false, {},
                                NewTabTransport::GeckoDocument);
    const QString assets =
        resolveNewTabAssetsDirectory(QCoreApplication::applicationDirPath());
    // Fixed resolver names only: there is no page-selected path or network
    // fallback.
    for (const QString &name :
         {QStringLiteral("dalinira-flow-blue.png"),
          QStringLiteral("dalinira-browser.png"), QStringLiteral("google.ico"),
          QStringLiteral("duckduckgo.ico"), QStringLiteral("startpage.ico"),
          QStringLiteral("mojeek.ico"), QStringLiteral("icons/settings.svg"),
          QStringLiteral("icons/close.svg"),
          QStringLiteral("icons/appearance.svg"),
          QStringLiteral("icons/search.svg"), QStringLiteral("icons/grid.svg"),
          QStringLiteral("icons/clock.svg"),
          QStringLiteral("icons/cards.svg")}) {
      NewTabStaticAsset asset;
      if (!newTabStaticAsset(QLatin1Char('/') + name, &asset))
        continue;
      const QByteArray bytes = readNewTabStaticAsset(asset, assets);
      if (bytes.size() > 4 * 1024 * 1024)
        continue;
      const QString data = QStringLiteral("data:%1;base64,%2")
                               .arg(QString::fromLatin1(asset.mimeType),
                                    QString::fromLatin1(bytes.toBase64()));
      markup.replace(name, data);
    }
    QString injectedImages;
    if (customBackground) {
      const QString image =
          customBackgroundData(backgroundStore->managedImagePath());
      if (!image.isEmpty())
        injectedImages += QStringLiteral(
            "<img id=\"dng-custom-background\" hidden alt=\"\" src=\"%1\">")
            .arg(image);
    }
    for (const auto &g : galleryImages) {
      const QString thumb =
          cachedImageDataUrl(g.thumbnailPath, 480, 270, 80);
      if (!thumb.isEmpty())
        injectedImages += QStringLiteral(
            "<img id=\"dng-gallery-thumb-%1\" hidden alt=\"\" src=\"%2\">")
            .arg(g.id, thumb);
      // Only embed full-res data for the active gallery image (keeps bundle & RAM tiny).
      if (g.id == activeBgSource) {
        const QString full =
            cachedImageDataUrl(g.imagePath, 1920, 1200, 82);
        if (!full.isEmpty())
          injectedImages += QStringLiteral(
              "<img id=\"dng-gallery-full-%1\" hidden alt=\"\" src=\"%2\">")
              .arg(g.id, full);
      }
    }
    if (!injectedImages.isEmpty()) {
      markup.replace(QStringLiteral("<main class=\"page\" id=\"page\">"),
                     injectedImages + QStringLiteral("<main class=\"page\" id=\"page\">"));
    }
    view_->prepareNewTab(markup.toUtf8(), state_);
  } else if (changed)
    view_->updateNewTabState(state_);
}
void GeckoNewTabController::action(const QJsonObject &event) {
  if (!active() || !profile_)
    return;
  refresh();
  // Committed actions name state (items, rows) of one revision; a suggestion
  // query only reads the live switch (checked below), so it is not dropped by
  // a state refresh that happens while the user types.
  const bool suggestionQuery = event.value("action").toObject().value("kind") ==
                               QLatin1String("suggest");
  if (!suggestionQuery &&
      event.value("revision").toInteger() != static_cast<qint64>(revision_))
    return;
  const QJsonObject a = event.value("action").toObject();
  const QString kind = a.value("kind").toString();
  QStringList keys{"kind"};
  if (kind == QLatin1String("search"))
    keys << "query";
  else if (kind == QLatin1String("speed-dial") ||
           kind == QLatin1String("shortcut-remove") ||
           kind == QLatin1String("site-remove") ||
           kind == QLatin1String("shortcut-pin"))
    keys << "itemId";
  else if (kind == QLatin1String("shortcut-reorder"))
    keys << "fromIndex" << "toIndex";
  else if (kind == QLatin1String("widget-open"))
    keys << "widget" << "itemId";
  else if (kind == QLatin1String("sites-restore") ||
           kind == QLatin1String("reset-defaults") ||
           kind == QLatin1String("open-home-settings") ||
           kind == QLatin1String("recent-clear"))
    ;
  else if (kind == QLatin1String("background")) {
    keys << "op";
    if (a.contains(QStringLiteral("imageId")))
      keys << "imageId";
  } else if (kind == QLatin1String("theme-select") ||
             kind == QLatin1String("custom-theme-delete")) {
    keys << "themeId";
  } else if (kind == QLatin1String("custom-theme-save")) {
    keys << "id" << "name" << "accent" << "accentSecondary" << "background"
         << "text" << "card" << "border" << "gradientStart" << "gradientEnd";
  } else if (kind == QLatin1String("visual"))
    keys << "key" << "value";
  else if (kind == QLatin1String("provider") || kind == QLatin1String("source"))
    keys << "value";
  else if (kind == QLatin1String("shortcut-add"))
    keys << "name" << "url";
  else if (kind == QLatin1String("shortcut-edit"))
    keys << "itemId" << "name" << "url";
  else if (kind == QLatin1String("suggest"))
    keys << "id" << "query";
  else if (kind == QLatin1String("suggestion") ||
           kind == QLatin1String("suggestion-remove"))
    keys << "id" << "index";
  else if (kind == QLatin1String("suggestions"))
    keys << "value";
  else
    return;
  if (!exactAction(a, keys))
    return;
  const auto integer = [&a](const char *key, qint64 max) {
    const QJsonValue v = a.value(QLatin1String(key));
    return v.isDouble() &&
                   v.toDouble() == static_cast<double>(v.toInteger(-1)) &&
                   v.toInteger(-1) >= 0 && v.toInteger(-1) <= max
               ? v.toInteger(-1)
               : qint64(-1);
  };
  for (const auto &key : keys) {
    const auto value = a.value(key);
    if ((kind == QLatin1String("visual") ||
         kind == QLatin1String("suggestions")) &&
        key == QLatin1String("value"))
      continue;
    if (key == QLatin1String("id") || key == QLatin1String("index") ||
        key == QLatin1String("fromIndex") || key == QLatin1String("toIndex"))
      continue;
    if (!value.isString())
      return;
    const auto text = value.toString();
    for (qsizetype i = 0; i < text.size(); ++i) {
      const auto c = text.at(i);
      if (c.unicode() < 32 || c.unicode() == 127)
        return;
      if (c.isHighSurrogate()) {
        if (++i >= text.size() || !text.at(i).isLowSurrogate())
          return;
      } else if (c.isLowSurrogate())
        return;
    }
  }
  // Request ids count per New Tab document: a new document starts afresh.
  const QString instance = event.value("instance").toString();
  const bool rowKind = kind == QLatin1String("suggest") ||
                       kind == QLatin1String("suggestion") ||
                       kind == QLatin1String("suggestion-remove");
  if (rowKind && instance != suggestionInstance_) {
    if (kind != QLatin1String("suggest"))
      return;
    suggestionInstance_ = instance;
    suggestionId_ = -1;
    suggestionQuery_.clear();
    suggestionRows_ = {};
  }
  QJsonObject effect;
  std::function<void()> apply;
  if (kind == QLatin1String("suggest")) {
    // Not committed: only the latest request is answered, as data.
    const qint64 id = integer("id", 2147483647);
    const QString query = a.value("query").toString();
    if (!suggestionsEnabled() || id <= 0 || id <= suggestionId_ ||
        query.size() > 256 || query.trimmed().isEmpty())
      return;
    requestSuggestions(static_cast<int>(id), query);
    return;
  }
  if (kind == QLatin1String("suggestion") ||
      kind == QLatin1String("suggestion-remove")) {
    const qint64 index = integer("index", 11);
    if (!suggestionsEnabled() || integer("id", 2147483647) != suggestionId_ ||
        suggestionId_ <= 0 || index < 0 || index >= suggestionRows_.size())
      return;
    const QJsonObject row = suggestionRows_.at(index).toObject();
    const QString type = row.value("type").toString();
    const QString text = row.value("text").toString().simplified().left(256);
    const QUrl url(row.value("url").toString());
    if (!web(url))
      return;
    if (kind == QLatin1String("suggestion-remove")) {
      if (row.value("removable") != QJsonValue(true))
        return;
      const int id = suggestionId_;
      const QString query = suggestionQuery_;
      effect = {{"kind", "preference"}};
      apply = [this, type, text, url, id, query] {
        if (profile_ && profile_->removeSuggestion(type, text, url) &&
            suggestionId_ == id)
          requestSuggestions(id, query);
      };
    } else if (QStringList{QStringLiteral("search"), QStringLiteral("remote"),
                           QStringLiteral("search-history")}
                   .contains(type)) {
      // As activateSearchSuggestion: the final query, its search URL once.
      const QUrl search = profile_->searchUrlForEngine(
          profile_->configuredSearchEngineId(), text);
      if (text.isEmpty() || !web(search))
        return;
      if (suggestionsAllowed())
        profile_->recordSearch(text);
      effect = {{"kind", "navigate"},
                {"url", search.toString(QUrl::FullyEncoded)}};
    } else {
      effect = {{"kind", "navigate"},
                {"url", url.toString(QUrl::FullyEncoded)}};
    }
  } else if (kind == QLatin1String("suggestions")) {
    if (!suggestionsAllowed() || !a.value("value").isBool())
      return;
    const bool value = a.value("value").toBool();
    effect = {{"kind", "preference"}};
    apply = [this, value] {
      if (profile_)
        profile_->setSearchSuggestionsEnabled(value);
    };
  } else if (kind == QLatin1String("search")) {
    const QString provider = state_.value("providerId").toString();
    if (profile_->configuredSearchEngineId() != provider)
      return;
    bool known = false;
    for (const auto &p : state_.value("providers").toArray())
      if (p.toObject().value("id") == provider)
        known = true;
    const QString query = a.value("query").toString().trimmed();
    if (!known || query.isEmpty() || query.toUtf8().size() > 4096)
      return;
    const QUrl url = profile_->searchUrlForEngine(provider, query);
    if (!web(url))
      return;
    effect = {{"kind", "navigate"}, {"url", url.toString(QUrl::FullyEncoded)}};
  } else if (kind == QLatin1String("speed-dial")) {
    const QUrl url = items_.value(a.value("itemId").toString());
    if (!web(url))
      return;
    effect = {{"kind", "navigate"}, {"url", url.toString(QUrl::FullyEncoded)}};
  } else if (kind == QLatin1String("widget-open")) {
    const QString widget = a.value("widget").toString();
    const QString itemIdStr = a.value("itemId").toString();
    const QUrl url =
        widget == QLatin1String("bookmarks") ? widgetBookmarks_.value(itemIdStr)
        : widget == QLatin1String("recent")  ? widgetRecent_.value(itemIdStr)
                                             : QUrl{};
    if (!web(url))
      return;
    effect = {{"kind", "navigate"}, {"url", url.toString(QUrl::FullyEncoded)}};
  } else if (kind == QLatin1String("shortcut-pin")) {
    const QString itemIdStr = a.value("itemId").toString();
    const QUrl url = items_.value(itemIdStr);
    if (!web(url))
      return;
    const QString title = itemNames_.value(itemIdStr, url.host());
    effect = {{"kind", "preference"}};
    apply = [title, url] {
      if (dalinira::newtab::shortcuts::isPinned(url))
        dalinira::newtab::shortcuts::unpin(url);
      else
        dalinira::newtab::shortcuts::pin(title, url);
    };
  } else if (kind == QLatin1String("shortcut-reorder")) {
    const qint64 from = integer("fromIndex", 9);
    const qint64 to = integer("toIndex", 9);
    if (from < 0 || to < 0 || from == to)
      return;
    const QString source = state_.value("source").toString();
    effect = {{"kind", "preference"}};
    apply = [source, from, to] {
      if (source == QLatin1String("custom")) {
        dalinira::newtab::shortcuts::reorder(static_cast<int>(from),
                                             static_cast<int>(to));
      } else {
        dalinira::newtab::shortcuts::reorderPinned(static_cast<int>(from),
                                                   static_cast<int>(to));
      }
    };
  } else if (kind == QLatin1String("open-home-settings")) {
    effect = {{"kind", "preference"}};
    apply = [this] {
      if (window_) window_->showSettings(SettingsPage::Category::Startup);
    };
  } else if (kind == QLatin1String("recent-clear")) {
    effect = {{"kind", "preference"}};
    apply = [this] {
      clearRecentVisitedWidget(profile_);
    };
  } else if (kind == QLatin1String("reset-defaults")) {
    effect = {{"kind", "preference"}};
    apply = [this] {
      QSettings s;
      const QJsonObject def = defaults();
      for (auto it = def.begin(); it != def.end(); ++it) {
        if (it.key() == QLatin1String("appTheme") ||
            it.key() == QLatin1String("resolvedAppTheme") ||
            it.key() == QLatin1String("activeThemeId"))
          continue;
        s.setValue(visualPath(it.key()), it.value().toVariant());
      }
      s.setValue(QStringLiteral("ui_gecko/browser/backgroundPreferenceSet"),
                 false);
      s.setValue(QStringLiteral("ui_gecko/browser/cards"), false);
      s.sync();
      dalinira::theme::setActiveThemeId(QStringLiteral("default"));
      BrowserWindow::applyAppearanceToAllWindows(
          dalinira::layout::appearanceThemeToString(
              dalinira::layout::currentAppearanceTheme()));
      if (profile_)
        profile_->restoreHiddenFrequentSites(QStringLiteral("gecko"));
    };
  } else if (kind == QLatin1String("theme-select")) {
    const QString themeId = a.value("themeId").toString();
    if (!dalinira::theme::isValidThemeId(themeId))
      return;
    effect = {{"kind", "preference"}};
    apply = [themeId] {
      if (dalinira::theme::setActiveThemeId(themeId)) {
        BrowserWindow::applyAppearanceToAllWindows(
            dalinira::layout::appearanceThemeToString(
                dalinira::layout::currentAppearanceTheme()));
      }
    };
  } else if (kind == QLatin1String("custom-theme-save")) {
    dalinira::theme::ThemeDefinition def;
    def.id = a.value("id").toString();
    def.name = a.value("name").toString().trimmed();
    def.accent = a.value("accent").toString();
    def.accentSecondary = a.value("accentSecondary").toString();
    def.background = a.value("background").toString();
    def.text = a.value("text").toString();
    def.card = a.value("card").toString();
    def.border = a.value("border").toString();
    def.gradientStart = a.value("gradientStart").toString();
    def.gradientEnd = a.value("gradientEnd").toString();
    if (def.name.isEmpty() || def.name.size() > 48 ||
        (!def.id.isEmpty() && dalinira::theme::isBuiltinThemeId(def.id)))
      return;
    effect = {{"kind", "preference"}};
    apply = [def] {
      const QString savedId = dalinira::theme::saveCustomTheme(def);
      if (!savedId.isEmpty()) {
        dalinira::theme::setActiveThemeId(savedId);
        BrowserWindow::applyAppearanceToAllWindows(
            dalinira::layout::appearanceThemeToString(
                dalinira::layout::currentAppearanceTheme()));
      }
    };
  } else if (kind == QLatin1String("custom-theme-delete")) {
    const QString themeId = a.value("themeId").toString();
    if (dalinira::theme::isBuiltinThemeId(themeId) ||
        !themeId.startsWith(QLatin1String("custom-")))
      return;
    effect = {{"kind", "preference"}};
    apply = [themeId] {
      if (dalinira::theme::deleteCustomTheme(themeId)) {
        BrowserWindow::applyAppearanceToAllWindows(
            dalinira::layout::appearanceThemeToString(
                dalinira::layout::currentAppearanceTheme()));
      }
    };
  } else if (kind == QLatin1String("provider")) {
    const QString value = a.value("value").toString();
    bool known = false;
    for (const auto &p : state_.value("providers").toArray())
      if (p.toObject().value("id") == value)
        known = true;
    if (!known)
      return;
    effect = {{"kind", "preference"}};
    apply = [this, value] {
      if (profile_)
        profile_->setSearchEngine(value);
    };
  } else if (kind == QLatin1String("site-remove")) {
    // A frequent site is hidden for this engine; a bookmarks-bar card leaves
    // the bar (the ☆ state), as the other engines' card menu does.
    const QString source = state_.value("source").toString();
    const QUrl url = items_.value(a.value("itemId").toString());
    if (!web(url) || (source != QLatin1String("frequent") &&
                      source != QLatin1String("bookmarks")))
      return;
    effect = {{"kind", "preference"}};
    apply = [this, url, source] {
      if (!profile_)
        return;
      if (source == QLatin1String("frequent"))
        profile_->hideFrequentSite(url, QStringLiteral("gecko"));
      else
        profile_->removeQuickAccess(url, QStringLiteral("gecko"));
    };
  } else if (kind == QLatin1String("sites-restore")) {
    if (state_.value("source") != QLatin1String("frequent"))
      return;
    effect = {{"kind", "preference"}};
    apply = [this] {
      if (profile_)
        profile_->restoreHiddenFrequentSites(QStringLiteral("gecko"));
    };
  } else if (kind == QLatin1String("background")) {
    const QString op = a.value("op").toString();
    const QString imageId = a.value("imageId").toString();
    auto *store = profile_->newTabBackgroundStore();
    const bool validOp =
        (op == QLatin1String("pick") || op == QLatin1String("remove") ||
         op == QLatin1String("pick-gallery")) && imageId.isEmpty();
    const bool validGalleryOp =
        (op == QLatin1String("replace-gallery") ||
         op == QLatin1String("remove-gallery")) &&
        NewTabBackgroundStore::isValidGalleryImageId(imageId);
    if (!store || !suggestionsAllowed() || (!validOp && !validGalleryOp))
      return;
    effect = {{"kind", "preference"}};
    apply = [this, op, imageId] { changeBackground(op, imageId); };
  } else if (kind == QLatin1String("source")) {
    const QString value = a.value("value").toString();
    if (!QStringList{QStringLiteral("frequent"), QStringLiteral("bookmarks"),
                     QStringLiteral("custom")}
             .contains(value))
      return;
    effect = {{"kind", "preference"}};
    apply = [value] {
      QSettings s;
      s.setValue(QStringLiteral("ui_gecko/browser/topSitesSource"), value);
    };
  } else if (kind.startsWith(QLatin1String("shortcut-"))) {
    if (state_.value("source") != QLatin1String("custom"))
      return;
    QSettings settings;
    const auto stored =
        QJsonDocument::fromJson(
            settings.value(QStringLiteral("ui_gecko/browser/customShortcuts"))
                .toByteArray())
            .array();
    QJsonArray entries;
    const QString name = a.value("name").toString().trimmed();
    const QUrl target =
        dalinira::newtab::shortcuts::validatedUrl(a.value("url").toString());
    const QUrl original = items_.value(a.value("itemId").toString());
    bool found = false;
    if (kind != QLatin1String("shortcut-remove") &&
        (name.isEmpty() || name.size() > 180 || !web(target) ||
         a.value("url").toString().toUtf8().size() > 2048))
      return;
    if (kind != QLatin1String("shortcut-add") && !web(original))
      return;
    for (const auto &v : stored) {
      const auto o = v.toObject();
      const QUrl u =
          dalinira::newtab::shortcuts::validatedUrl(o.value("url").toString());
      if (!web(u))
        continue;
      if (kind != QLatin1String("shortcut-add") && u == original) {
        found = true;
        if (kind == QLatin1String("shortcut-edit"))
          entries.append(QJsonObject{
              {"name", name}, {"url", target.toString(QUrl::FullyEncoded)}});
        continue;
      }
      if (kind != QLatin1String("shortcut-remove") && u == target)
        return;
      entries.append(o);
    }
    if (kind == QLatin1String("shortcut-add")) {
      if (entries.size() >= 10)
        return;
      entries.append(QJsonObject{{"name", name},
                                 {"url", target.toString(QUrl::FullyEncoded)}});
    } else if (!found)
      return;
    const QByteArray serialized =
        QJsonDocument(entries).toJson(QJsonDocument::Compact);
    effect = {{"kind", "preference"}};
    apply = [serialized] {
      QSettings s;
      s.setValue(QStringLiteral("ui_gecko/browser/customShortcuts"),
                 serialized);
    };
  } else if (kind == QLatin1String("visual")) {
    const QString key = a.value("key").toString();
    if (key == QLatin1String("resolvedAppTheme") ||
        key == QLatin1String("activeThemeId") || !defaults().contains(key) ||
        !validVisual(key, a.value("value")))
      return;
    const QJsonValue value = a.value("value");
    effect = {{"kind", "preference"}};
    if (key == QLatin1String("backgroundSource")) {
      const QString bgVal = value.toString();
      auto *store = profile_->newTabBackgroundStore();
      if (bgVal == QLatin1String("custom") &&
          !(store && store->hasValidManagedImage()))
        return;
      if (NewTabBackgroundStore::isValidGalleryImageId(bgVal) &&
          !(store && store->hasValidGalleryImage(bgVal)))
        return;
    }
    const bool needsDocumentReload =
        key == QLatin1String("backgroundSource") &&
        NewTabBackgroundStore::isValidGalleryImageId(value.toString());
    apply = [this, key, value, needsDocumentReload] {
      if (key == QLatin1String("appTheme")) {
        const QString themeStr = value.toString();
        dalinira::layout::setPersistedAppearanceTheme(
            dalinira::layout::appearanceThemeFromString(themeStr));
        BrowserWindow::applyAppearanceToAllWindows(themeStr);
        return;
      }
      QSettings s;
      s.setValue(visualPath(key), value.toVariant());
      if (key == QLatin1String("showDownloadsCard"))
        s.setValue(QStringLiteral("ui_gecko/browser/cards"), value.toBool());
      if (key == QLatin1String("backgroundVisible"))
        s.setValue(QStringLiteral("ui_gecko/browser/backgroundPreferenceSet"),
                   true);
      if (key == QLatin1String("customColor")) {
        s.setValue(visualPath(QStringLiteral("backgroundSource")),
                   QStringLiteral("custom-color"));
        s.setValue(visualPath(QStringLiteral("theme")), QStringLiteral("flow"));
        s.setValue(visualPath(QStringLiteral("backgroundVisible")), true);
        s.setValue(QStringLiteral("ui_gecko/browser/backgroundPreferenceSet"),
                   true);
      }
      if (key == QLatin1String("backgroundSource")) {
        s.setValue(visualPath(QStringLiteral("theme")), QStringLiteral("flow"));
        s.setValue(visualPath(QStringLiteral("backgroundVisible")), true);
        s.setValue(QStringLiteral("ui_gecko/browser/backgroundPreferenceSet"),
                   true);
      }
      s.sync();
      if (needsDocumentReload)
        refresh(true);
    };
  } else
    return;
  const quint64 revision = revision_;
  QPointer<GeckoNewTabController> guard(this);
  view_->commitNewTabAction(event, effect, [guard, revision, apply] {
    if (!guard)
      return;
    guard->refresh();
    if (guard && guard->active() && guard->revision_ == revision && apply) {
      apply();
      if (guard) {
        guard->refresh();
        // Propagate preference changes immediately to other open New Tab
        // views across all windows without waiting for the fallback timer.
        for (QWidget *topLevel : QApplication::topLevelWidgets()) {
          if (auto *browserWindow = qobject_cast<BrowserWindow *>(topLevel)) {
            const auto controllers =
                browserWindow->findChildren<GeckoNewTabController *>();
            for (GeckoNewTabController *other : controllers) {
              if (other && other != guard.data())
                other->refreshNow();
            }
            const auto settingsPages =
                browserWindow->findChildren<SettingsPage *>();
            for (SettingsPage *page : settingsPages) {
              if (page) page->refreshPreferences();
            }
          }
        }
      }
    }
  });
}
// The file picker and the shared background store, as the other engines'
// New Tab uses them; the New Tab is then shown again with the new image.
void GeckoNewTabController::changeBackground(const QString &op,
                                             const QString &imageId) {
  auto *store = profile_ ? profile_->newTabBackgroundStore() : nullptr;
  if (!store || !window_ || !view_ || backgroundPickerOpen_)
    return;
  if (op == QLatin1String("pick") || op == QLatin1String("pick-gallery") ||
      op == QLatin1String("replace-gallery")) {
    backgroundPickerOpen_ = true;
    const QPointer<GeckoNewTabController> guard(this);
    const QPointer<BrowserWindow> owner(window_);
    const QPointer<dalinira::engine::GeckoEngineView> source(view_);
    const QUrl document = view_->url();
    const QString path = QFileDialog::getOpenFileName(
        window_, I18n::text(QStringLiteral("newtab.choose_background")),
        QStandardPaths::writableLocation(QStandardPaths::PicturesLocation),
        I18n::text(QStringLiteral("newtab.image_filter")));
    if (!guard)
      return; // the owner/tab may have closed in the dialog's event loop
    backgroundPickerOpen_ = false;
    if (!owner || !source || !profile_ || source->url() != document ||
        owner->currentEngineView() != source || !source->isVisible())
      return;
    owner->activateWindow();
    source->setFocus(Qt::OtherFocusReason);
    if (path.isEmpty()) {
      setBackgroundStatus({});
      return;
    }
    auto *currentStore = profile_->newTabBackgroundStore();
    if (!currentStore)
      return;
    if (op == QLatin1String("pick")) {
      const auto imported = currentStore->importImage(path);
      finishBackgroundChange(
          imported.ok(), imported.ok() ? QStringLiteral("custom") : QString(),
          imported.ok() ? I18n::text(QStringLiteral("newtab.background_applied"))
                        : imported.message);
      return;
    }
    const auto imported =
        (op == QLatin1String("replace-gallery"))
            ? currentStore->replaceGalleryImage(imageId, path)
            : currentStore->importGalleryImage(path);
    finishBackgroundChange(
        imported.ok(), imported.ok() ? imported.imageId : QString(),
        imported.ok() ? I18n::text(QStringLiteral("newtab.background_applied"))
                      : imported.message);
    return;
  }
  if (op == QLatin1String("remove-gallery")) {
    const bool removed = store->removeGalleryImage(imageId);
    QSettings s;
    const QString currentSrc =
        s.value(visualPath(QStringLiteral("backgroundSource"))).toString();
    const QString nextSrc =
        (currentSrc == imageId) ? QStringLiteral("builtin") : QString();
    finishBackgroundChange(
        removed, nextSrc,
        I18n::text(removed ? QStringLiteral("newtab.background_removed")
                           : QStringLiteral("newtab.background_remove_failed")));
    return;
  }
  const bool removed = store->removeManagedImage();
  finishBackgroundChange(
      removed, removed ? QStringLiteral("builtin") : QString(),
      I18n::text(removed ? QStringLiteral("newtab.background_removed")
                         : QStringLiteral("newtab.background_remove_failed")));
}

void GeckoNewTabController::finishBackgroundChange(bool ok,
                                                   const QString &selectedSource,
                                                   const QString &message) {
  if (ok && !selectedSource.isEmpty()) {
    QSettings s;
    s.setValue(visualPath(QStringLiteral("backgroundSource")), selectedSource);
    s.setValue(visualPath(QStringLiteral("backgroundVisible")), true);
    s.setValue(visualPath(QStringLiteral("theme")), QStringLiteral("flow"));
    s.setValue(QStringLiteral("ui_gecko/browser/backgroundPreferenceSet"),
               true);
    s.sync();
  }
  setBackgroundStatus(message);
  if (ok)
    refresh(true);
}

void GeckoNewTabController::setBackgroundStatus(const QString &message) {
  backgroundStatus_ = message;
  refresh();
  if (message.isEmpty())
    return;
  QPointer<GeckoNewTabController> guard(this);
  QTimer::singleShot(6000, this, [guard, message] {
    if (guard && guard->backgroundStatus_ == message) {
      guard->backgroundStatus_.clear();
      guard->refresh();
    }
  });
}

void GeckoNewTabController::requestSuggestions(int requestId,
                                               const QString &query) {
  if (!window_ || !view_ || !suggestionsEnabled())
    return;
  suggestionId_ = requestId;
  suggestionQuery_ = query;
  suggestionRows_ = {};
  QPointer<GeckoNewTabController> guard(this);
  window_->requestEngineNewTabSuggestions(
      view_, query, requestId,
      [guard](int id, const QString &text, const QJsonArray &rows) {
        if (guard)
          guard->deliverSuggestions(id, text, rows);
      });
}
void GeckoNewTabController::deliverSuggestions(int requestId,
                                               const QString &query,
                                               const QJsonArray &rows) {
  if (!view_ || requestId != suggestionId_ || query != suggestionQuery_ ||
      !suggestionsEnabled())
    return;
  // Native keeps the full rows; the page gets text, URL, type, removability
  // and, for site rows, a cached icon (never the dalinira:// favicon URL).
  QJsonArray kept, page;
  for (const auto &value : rows) {
    const QJsonObject row = value.toObject();
    const QUrl url(row.value("url").toString());
    if (kept.size() >= 12 || !web(url) || !row.value("text").isString() ||
        !row.value("type").isString())
      continue;
    kept.append(row);
    QJsonObject shown{{"text", row.value("text").toString().left(256)},
                      {"url", url.toString(QUrl::FullyEncoded)},
                      {"type", row.value("type").toString()},
                      {"removable", row.value("removable").toBool()}};
    if (!QStringList{QStringLiteral("remote"), QStringLiteral("search"),
                     QStringLiteral("search-history")}
             .contains(shown.value("type").toString())) {
      const QString icon = faviconData(url, kIconBytes);
      if (!icon.isEmpty())
        shown.insert("icon", icon);
    }
    page.append(shown);
  }
  fitIcons(page, 512 + query.toUtf8().size(), kSuggestionBudget);
  if (512 + query.toUtf8().size() + compactSize(page) > kSuggestionBudget)
    return;
  suggestionRows_ = kept;
  view_->deliverNewTabSuggestions(requestId, query, page);
}
