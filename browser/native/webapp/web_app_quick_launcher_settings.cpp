#include "webapp/web_app_quick_launcher_settings.h"

#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <algorithm>

namespace dalinira::webapp {

namespace {
const QString kEnabledKey = QStringLiteral("webApps/quickLauncher/enabled");
const QString kItemsKey = QStringLiteral("webApps/quickLauncher/items");
const QString kOrderKey = QStringLiteral("webApps/quickLauncher/order");
const QString kBehaviorGroup = QStringLiteral("webApps/quickLauncher/behavior");
const QString kHiddenAppsKey = QStringLiteral("webApps/quickLauncher/hiddenApps");
const auto kAppPrefix = QLatin1String("app:");

int readNumber(const QSettings &settings, const QString &key, int fallback, int min, int max) {
  bool ok = false;
  const int value = settings.value(key).toInt(&ok);
  return ok && value >= min && value <= max ? value : fallback;
}
}  // namespace

WebAppQuickLauncherSettings &WebAppQuickLauncherSettings::instance() {
  static WebAppQuickLauncherSettings settings;
  return settings;
}

WebAppQuickLauncherSettings::Behavior WebAppQuickLauncherSettings::behavior() const {
  QSettings settings;
  settings.beginGroup(kBehaviorGroup);
  Behavior result;
  result.gesture = static_cast<Gesture>(readNumber(settings, QStringLiteral("gesture"), 0, 0, 2));
  result.edge = static_cast<Edge>(readNumber(settings, QStringLiteral("edge"), 0, 0, 1));
  result.fullscreen = static_cast<Fullscreen>(readNumber(settings, QStringLiteral("fullscreen"), 0, 0, 1));
  const QString autoHide = settings.value(QStringLiteral("autoHide"), true).toString();
  result.autoHide = autoHide != QLatin1String("false") && autoHide != QLatin1String("0");
  result.idleSeconds = readNumber(settings, QStringLiteral("idleSeconds"), result.idleSeconds,
                                  kMinIdleSeconds, kMaxIdleSeconds);
  result.wakeWidth = readNumber(settings, QStringLiteral("wakeWidth"), result.wakeWidth,
                                kMinWakeWidth, kMaxWakeWidth);
  result.wakeHeightPercent = readNumber(settings, QStringLiteral("wakeHeightPercent"), result.wakeHeightPercent,
                                        kMinWakeHeightPercent, kMaxWakeHeightPercent);
  return result;
}

void WebAppQuickLauncherSettings::setBehavior(const Behavior &value) {
  Behavior next = value;
  next.gesture = static_cast<Gesture>(std::clamp(static_cast<int>(next.gesture), 0, 2));
  next.edge = static_cast<Edge>(std::clamp(static_cast<int>(next.edge), 0, 1));
  next.fullscreen = static_cast<Fullscreen>(std::clamp(static_cast<int>(next.fullscreen), 0, 1));
  next.idleSeconds = std::clamp(next.idleSeconds, kMinIdleSeconds, kMaxIdleSeconds);
  next.wakeWidth = std::clamp(next.wakeWidth, kMinWakeWidth, kMaxWakeWidth);
  next.wakeHeightPercent = std::clamp(next.wakeHeightPercent, kMinWakeHeightPercent, kMaxWakeHeightPercent);
  if (next == behavior()) return;
  QSettings settings;
  settings.beginGroup(kBehaviorGroup);
  settings.setValue(QStringLiteral("gesture"), static_cast<int>(next.gesture));
  settings.setValue(QStringLiteral("edge"), static_cast<int>(next.edge));
  settings.setValue(QStringLiteral("fullscreen"), static_cast<int>(next.fullscreen));
  settings.setValue(QStringLiteral("autoHide"), next.autoHide);
  settings.setValue(QStringLiteral("idleSeconds"), next.idleSeconds);
  settings.setValue(QStringLiteral("wakeWidth"), next.wakeWidth);
  settings.setValue(QStringLiteral("wakeHeightPercent"), next.wakeHeightPercent);
  emit behaviorChanged();
}

bool WebAppQuickLauncherSettings::appHidden(const QString &appId) const {
  return !appIdFromShortcut(appShortcutId(appId)).isEmpty() &&
         QSettings().value(kHiddenAppsKey).toStringList().contains(appId);
}

void WebAppQuickLauncherSettings::setAppHidden(const QString &appId, bool hidden) {
  if (appIdFromShortcut(appShortcutId(appId)).isEmpty()) return;
  QSettings settings;
  QStringList ids = settings.value(kHiddenAppsKey).toStringList();
  if (hidden == ids.contains(appId)) return;
  if (hidden) ids.append(appId);
  else ids.removeAll(appId);
  settings.setValue(kHiddenAppsKey, ids);
  emit behaviorChanged();
}

QStringList WebAppQuickLauncherSettings::knownItems() {
  return {QStringLiteral("downloads"), QStringLiteral("song_recognition"), QStringLiteral("sound_effects")};
}

// Literal keys: the localization audit finds every key in the code.
QString WebAppQuickLauncherSettings::itemTitleKey(const QString &id) {
  if (id == QLatin1String("downloads")) return QStringLiteral("webapp.quick.downloads");
  if (id == QLatin1String("song_recognition")) return QStringLiteral("webapp.quick.song_recognition");
  return QStringLiteral("webapp.quick.sound_effects");
}

QString WebAppQuickLauncherSettings::itemDescriptionKey(const QString &id) {
  if (id == QLatin1String("downloads")) return QStringLiteral("webapp.quick.downloads_description");
  if (id == QLatin1String("song_recognition")) return QStringLiteral("webapp.quick.song_recognition_description");
  return QStringLiteral("webapp.quick.sound_effects_description");
}

QString WebAppQuickLauncherSettings::appShortcutId(const QString &appId) {
  return kAppPrefix + appId;
}

QString WebAppQuickLauncherSettings::appIdFromShortcut(const QString &shortcutId) {
  static const QRegularExpression pattern(QStringLiteral("\\Aapp:([0-9a-f]{16})\\z"));
  return pattern.match(shortcutId).captured(1);
}

QStringList WebAppQuickLauncherSettings::sanitize(const QStringList &items) {
  const QStringList known = knownItems();
  QStringList result;
  QSet<QString> seen;
  for (const QString &id : items) {
    if (seen.contains(id) || (!known.contains(id) && appIdFromShortcut(id).isEmpty())) continue;
    seen.insert(id);
    result << id;
  }
  return result;
}

bool WebAppQuickLauncherSettings::enabled() const {
  return QSettings().value(kEnabledKey, true).toBool();
}

void WebAppQuickLauncherSettings::setEnabled(bool enabled) {
  if (this->enabled() == enabled) return;
  QSettings().setValue(kEnabledKey, enabled);
  emit changed();
}

QStringList WebAppQuickLauncherSettings::items() const {
  QSettings settings;
  if (!settings.contains(kItemsKey)) return defaultItems();
  return sanitize(settings.value(kItemsKey).toStringList());
}

void WebAppQuickLauncherSettings::setItems(const QStringList &items) {
  const QStringList next = sanitize(items);
  QSettings settings;
  // Remember the position of hidden built-ins. App shortcuts are opt-in
  // list entries, so a removed app ID is dropped from both preferences.
  const QStringList builtIns = knownItems();
  const QStringList previousOrder = this->order();
  QStringList order = next;
  for (const QString &id : previousOrder)
    if (builtIns.contains(id) && !order.contains(id)) order << id;
  if (next == this->items() && order == previousOrder) return;
  settings.setValue(kItemsKey, next);
  settings.setValue(kOrderKey, order);
  emit changed();
}

QStringList WebAppQuickLauncherSettings::order() const {
  const QStringList selected = items();
  QStringList order = sanitize(QSettings().value(kOrderKey).toStringList());
  order.removeIf([&selected](const QString &id) {
    return !appIdFromShortcut(id).isEmpty() && !selected.contains(id);
  });
  for (const QString &id : selected)
    if (!order.contains(id)) order << id;
  for (const QString &id : knownItems())
    if (!order.contains(id)) order << id;
  return order;
}

void WebAppQuickLauncherSettings::setOrder(const QStringList &order) {
  QStringList full = sanitize(order);
  const QStringList shown = items();
  full.removeIf([&shown](const QString &id) {
    return !appIdFromShortcut(id).isEmpty() && !shown.contains(id);
  });
  for (const QString &id : shown)
    if (!full.contains(id)) full << id;
  for (const QString &id : knownItems())
    if (!full.contains(id)) full << id;
  QStringList nextItems;
  for (const QString &id : full)
    if (shown.contains(id)) nextItems << id;
  QSettings settings;
  if (full == this->order() && nextItems == shown) return;
  settings.setValue(kOrderKey, full);
  settings.setValue(kItemsKey, nextItems);
  emit changed();
}

void WebAppQuickLauncherSettings::removeAppShortcut(const QString &appId) {
  const QString shortcut = appShortcutId(appId);
  QStringList selected = items();
  if (selected.removeAll(shortcut)) setItems(selected);
  setAppHidden(appId, false);
}

void WebAppQuickLauncherSettings::resetToDefaults() {
  QSettings settings;
  settings.remove(kEnabledKey);
  settings.remove(kItemsKey);
  settings.remove(kOrderKey);
  settings.remove(kBehaviorGroup);
  settings.remove(kHiddenAppsKey);
  settings.beginGroup(QStringLiteral("webApps"));
  for (const QString &appId : settings.childGroups()) {
    if (!appIdFromShortcut(appShortcutId(appId)).isEmpty())
      settings.remove(appId + QStringLiteral("/quickLauncherY"));
  }
  settings.endGroup();
  emit changed();
  emit behaviorChanged();
}

}  // namespace dalinira::webapp
