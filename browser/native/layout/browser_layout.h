#pragma once

#include <QString>
#include <QSettings>

class QApplication;

namespace dalinira::layout {

enum class BrowserLayoutMode {
  Classic,
  VerticalTabsLeft,
  VerticalTabsRight,
  FloatingSidebar,

  // Source compatibility for the Step 4 names. They intentionally map to
  // the same real layouts rather than creating a second set of modes.
  LeftPanel = VerticalTabsLeft,
  RightPanel = VerticalTabsRight,
  VerticalTabs = VerticalTabsLeft,
  FloatingPanel = FloatingSidebar
};

enum class AppearanceTheme { System, Light, Dark };

QString layoutModeToString(BrowserLayoutMode mode);
BrowserLayoutMode layoutModeFromString(const QString &str, BrowserLayoutMode defaultMode = BrowserLayoutMode::Classic);

BrowserLayoutMode currentLayoutMode();
void setPersistedLayoutMode(BrowserLayoutMode mode);

QString appearanceThemeToString(AppearanceTheme theme);
AppearanceTheme appearanceThemeFromString(
    const QString &str, AppearanceTheme defaultTheme = AppearanceTheme::System);
AppearanceTheme currentAppearanceTheme();
void setPersistedAppearanceTheme(AppearanceTheme theme);
bool isDarkAppearance(AppearanceTheme theme);
void applyApplicationTheme(QApplication *application, AppearanceTheme theme);
// The application palette is light (the light theme, or a light system
// theme). Widget palettes are not used: a style sheet pins those.
bool applicationUsesLightTheme();
// Every popup menu of the application gets rounded corners (a translucent
// window, so the style sheet's border-radius shows) and, under the light
// theme, the light form of DaliNira's dark menu colors. Installed once.
void installMenuAppearance(QApplication *application);

} // namespace dalinira::layout
