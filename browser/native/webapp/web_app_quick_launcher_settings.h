#pragma once

#include <QObject>
#include <QString>
#include <QStringList>

namespace dalinira::webapp {

// The web app windows' quick-access button preferences (shared by every
// installed app): shown or not, and which items it fans out, in order (as a
// phone's floating launcher). Changes reach open app windows live.
class WebAppQuickLauncherSettings final : public QObject {
  Q_OBJECT
 public:
  static WebAppQuickLauncherSettings &instance();

  enum class Gesture { Click, Hover, Drag };
  enum class Edge { Right, Left };
  enum class Fullscreen { Hidden, Handle };
  struct Behavior {
    Gesture gesture = Gesture::Click;
    Edge edge = Edge::Right;
    Fullscreen fullscreen = Fullscreen::Hidden;
    bool autoHide = true;
    int idleSeconds = 3;
    int wakeWidth = 56;
    int wakeHeightPercent = 30;
    bool operator==(const Behavior &) const = default;
  };
  static constexpr int kMinIdleSeconds = 1;
  static constexpr int kMaxIdleSeconds = 60;
  static constexpr int kMinWakeWidth = 12;
  static constexpr int kMaxWakeWidth = 96;
  static constexpr int kMinWakeHeightPercent = 10;
  static constexpr int kMaxWakeHeightPercent = 100;

  Behavior behavior() const;
  void setBehavior(const Behavior &behavior);
  bool appHidden(const QString &appId) const;
  void setAppHidden(const QString &appId, bool hidden);

  // Built-in shortcuts in their default order. Installed apps are opt-in.
  static QStringList knownItems();
  static QStringList defaultItems() { return knownItems(); }
  // The i18n key of an item's name.
  static QString itemTitleKey(const QString &id);
  static QString itemDescriptionKey(const QString &id);
  static QString appShortcutId(const QString &appId);
  static QString appIdFromShortcut(const QString &shortcutId);

  bool enabled() const;
  void setEnabled(bool enabled);
  // The shown items, in order (unknown and repeated ids dropped).
  QStringList items() const;
  void setItems(const QStringList &items);
  // Hidden items keep their place in this order for when they come back.
  QStringList order() const;
  void setOrder(const QStringList &order);
  void removeAppShortcut(const QString &appId);
  void resetToDefaults();

  static QStringList sanitize(const QStringList &items);

 signals:
  void changed();
  void behaviorChanged();
  void installedAppsChanged(const QString &profilePath);

 private:
  WebAppQuickLauncherSettings() = default;
};

}  // namespace dalinira::webapp
