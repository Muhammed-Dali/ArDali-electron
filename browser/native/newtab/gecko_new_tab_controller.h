#pragma once
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QPair>
#include <QObject>
#include <QPointer>
#include <QUrl>
#include "core/browser_profile_data_provider.h"
class BrowserWindow;
class BrowserProfileService;
namespace dalinira::engine {
class GeckoEngineView;
}
class GeckoNewTabController final : public QObject {
  Q_OBJECT
public:
  GeckoNewTabController(dalinira::engine::GeckoEngineView *view,
                        BrowserWindow *window, BrowserProfileService *profile);
  // The view moved to another browser window (M3-B8 Phase 1d): its New Tab
  // acts for that window from now on.
  void setWindow(BrowserWindow *window);
  // Pushes updated profile/preference state to the open New Tab immediately.
  void refreshNow() { refresh(false); }
  // Coalesces bursts of profile/window signals into a single refresh without
  // spinning an idle polling timer.
  void scheduleRefresh();
  // Returns the visual preference payload (including central appTheme and
  // resolvedAppTheme) sent to Gecko New Tab documents.
  static QJsonObject currentVisualState();
  // Returns recent-visited entries eligible for the New Tab "Recent pages"
  // widget card after applying the card-only clear marker (without modifying
  // full browser history).
  static QList<BrowserHistoryEntry> recentVisitedWidgetEntries(
      const BrowserProfileService *profile, int limit = 5);
  // Clears only the New Tab "Recent pages" widget list while keeping the
  // browser's full History intact.
  static void clearRecentVisitedWidget(const BrowserProfileService *profile);

private:
  void refresh(bool document = false);
  void action(const QJsonObject &event);
  bool active() const;
  bool suggestionsAllowed() const;
  bool suggestionsEnabled() const;
  // A bounded PNG data URL of the page's icon from DaliNira's shared favicon
  // cache (or a packaged preset), re-encoded here; empty when there is none.
  QString faviconData(const QUrl &url, int maxBytes);
  // Imports ("pick", "pick-gallery"), replaces ("replace-gallery"), or removes
  // ("remove", "remove-gallery") user New Tab backgrounds.
  void changeBackground(const QString &op, const QString &imageId = {});
  void finishBackgroundChange(bool ok, const QString &selectedSource, const QString &message);
  bool backgroundPickerOpen_ = false;
  void setBackgroundStatus(const QString &message);
  void requestSuggestions(int requestId, const QString &query);
  void deliverSuggestions(int requestId, const QString &query, const QJsonArray &rows);
  QPointer<dalinira::engine::GeckoEngineView> view_;
  QPointer<BrowserWindow> window_;
  QPointer<BrowserProfileService> profile_;
  QJsonObject state_;
  QHash<QString, QUrl> items_;
  QHash<QString, QString> itemNames_;
  QHash<QString, QUrl> widgetBookmarks_;
  QHash<QString, QUrl> widgetRecent_;
  bool refreshScheduled_ = false;
  quint64 revision_ = 0;
  QByteArray providerConfiguration_;
  // The latest suggestion request and the rows native delivered for it: a
  // page choice names a row by index and is checked against these.
  QString suggestionInstance_;  // the New Tab document the ids belong to
  int suggestionId_ = -1;
  QString suggestionQuery_;
  QJsonArray suggestionRows_;
  QHash<QString, QPair<qint64, QString>> iconMemo_;
  QString backgroundStatus_;  // the last upload/remove result, shown for a few seconds
  QString lastCustomBackgroundKey_;
};
