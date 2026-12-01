#pragma once

#include <QHash>
#include <QStringList>
#include <QUrl>
#include <QWidget>

#include "browser_icons.h"

#include <functional>
#include <vector>

class BrowserProfileService;
class QComboBox;
class QLineEdit;
class QLabel;
class QListWidget;
class QShowEvent;
class QStackedWidget;
class PrivacyDetailSubpage;
class SitePermissionDetailSubpage;

namespace dalinira {
class TabPerformanceManager;
}

// Trusted native browser chrome. It is never loaded into a web renderer and
// intentionally exposes no QObject or settings bridge to web content.
class SettingsPage final : public QWidget {
  Q_OBJECT
 public:
  enum class Category {
    Startup,
    Appearance,
    Performance,
    Content,
    Privacy,
    Search,
    Passwords,
    Bookmarks,
    History,
    Downloads,
    Languages,
    Extensions,
    Accessibility,
    Shortcuts,
    System,
    Reset,
    Listening,
    About,
    WebApps
  };

  struct ExtensionEntry {
    QString id;
    QString name;
    QString summary;
    QString version;
    QStringList permissions;
    bool installed = false;
    bool active = false;
    bool userDisabled = false;
    bool signedVerified = false;
    int signedState = -1;
    bool curatedPolicy = false;
    bool hasOptions = false;
    bool canToggle = false;
    bool canRemove = false;
    QString availableUpdateVersion;
  };

  struct Hooks {
    std::function<QString()> searchEngine;
    std::function<void(const QString &)> setSearchEngine;
    std::function<void()> syncNewTabs;
    std::function<void()> openNewTabCustomizer;
    std::function<void()> refreshBookmarks;
    std::function<void()> refreshBookmarkBarVisibility;
    std::function<void()> refreshTabStyle;
    std::function<QString()> layoutMode;
    std::function<void(const QString &)> setLayoutMode;
    std::function<void(const QString &)> setTheme;
    std::function<void(bool)> setSidePanelAutoHide;
    std::function<void()> reopenOnboarding;
    std::function<dalinira::TabPerformanceManager *()> performanceManager;
    std::function<QList<ExtensionEntry>()> extensions;
    std::function<void()> refreshExtensions;
    std::function<void(const QString &id, bool enabled)> setExtensionEnabled;
    std::function<void(const QString &id)> removeExtension;
    std::function<void(const QString &id)> openExtensionOptions;
    std::function<void(const QString &id)> checkExtensionUpdate;
    std::function<void(const QString &id)> installExtensionUpdate;
    std::function<bool(const QString &id)> openWebApp;
    // Decides the Privacy & Security page's "Restore defaults" confirmation
    // (tests inject the answer instead of a modal dialog). Unset: DaliNira's
    // standard confirmation dialog, with Cancel as the default button.
    std::function<bool(QWidget *parent, const QString &title, const QString &text)> confirmPrivacyReset;
  };

  SettingsPage(BrowserProfileService *profileService, Hooks hooks, QWidget *parent = nullptr);
  void setCategory(Category category);
  void refreshPreferences();
  void refreshAppearance();
  void syncLayoutSelection();
  // Shows the stored bookmarks bar preference (changed in another window,
  // in the other section, or by the bookmarks bar shortcut).
  void syncBookmarkBarControls();

 signals:
  void navigateRequested(const QUrl &url);
  // A mailto: draft for the user's own mail client, never a tab navigation.
  void emailRequested(const QUrl &url);
  void appearanceResetRequested();
  void webAppsChanged();

 protected:
  void showEvent(QShowEvent *event) override;

 private:
  QString selectedLayoutId() const;
  QWidget *createStartupSection();
  QWidget *createAppearanceSection();
  QWidget *createPerformanceSection();
  QWidget *createContentSection();
  QWidget *createPrivacySection();
  QWidget *createSearchSection();
  QWidget *createPasswordsSection();
  QWidget *createDownloadsSection();
  QWidget *createBookmarksSection();
  QWidget *createHistorySection();
  QWidget *createLanguagesSection();
  QWidget *createExtensionsSection();
  QWidget *createWebAppsSection();
  // Web app windows' quick-access button: shown or not, items and their order.
  QWidget *createWebAppQuickLauncherCard(QWidget *parent);
  QWidget *createAccessibilitySection();
  QWidget *createShortcutsSection();
  QWidget *createSystemSection();
  QWidget *createResetSection();
  QWidget *createListeningSection();
  QWidget *createAboutSection();
  void addCategory(Category category, BrowserIcon icon, const QString &name, const QString &keywords, std::function<QWidget *()> factory);
  void addSidebarSeparator();
  void ensureSection(int index);
  void selectCategory(int index);
  void applyFilter(const QString &query);
  void retranslateUi();

  BrowserProfileService *profileService_ = nullptr;
  Hooks hooks_;
  QListWidget *sidebar_ = nullptr;
  QStackedWidget *content_ = nullptr;
  QLineEdit *search_ = nullptr;
  QLabel *title_ = nullptr;
  QComboBox *uiLangCombo_ = nullptr;
  QStackedWidget *contentStack_ = nullptr;
  SitePermissionDetailSubpage *contentSubpage_ = nullptr;
  std::function<void()> updateContentSubtitles_;
  QStackedWidget *privacyStack_ = nullptr;
  PrivacyDetailSubpage *privacySubpage_ = nullptr;
  std::function<void()> updatePrivacySubtitles_;
  std::function<void()> refreshPrivacy_;
  std::function<void()> refreshPasswords_;
  std::function<void()> refreshHistory_;
  std::function<void()> refreshBookmarks_;
  std::function<void()> refreshExtensions_;
  std::function<void()> refreshWebApps_;
  std::function<void()> refreshStartup_;
  std::function<void()> refreshDefaultBrowser_;
  // Lists built from composed/runtime strings; re-run after a language switch.
  std::vector<std::function<void()>> languageRefreshers_;
  // Appearance and Bookmarks both show the bookmarks bar preference.
  std::vector<std::function<void()>> bookmarkBarSyncers_;
  QHash<int, std::function<QWidget *()>> sectionFactories_;
  QHash<Category, int> categoryIndexes_;
  QHash<int, QString> searchKeywords_;
  QHash<int, int> contentSidebarRows_;
};
