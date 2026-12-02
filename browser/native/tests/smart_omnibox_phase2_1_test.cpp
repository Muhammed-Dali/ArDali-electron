#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <QUrl>
#include <QUrlQuery>
#include <QTcpServer>
#include <QTcpSocket>
#include <QEventLoop>
#include <QTimer>
#include <QImage>
#include <QIcon>
#include <QPixmap>
#include <QBuffer>

#include <cassert>
#include <iostream>

#include "core/browser_profile_data_provider.h"
#include "core/browser_profile_service.h"
#include "core/navigation_candidate.h"
#include "core/suggestion_remove_delegate.h"
#include "newtab/new_tab_suggest_command.h"
#include "newtab/new_tab_shortcuts.h"
#include "engine/engine_backend.h"
#include <QListView>
#include <QStandardItemModel>
#include <QStyleFactory>
#include <QCompleter>
#include <QLineEdit>
#include "core/search_engine_definition.h"
#include "newtab/new_tab_html.h"
#include "newtab/new_tab_background_store.h"
#include "newtab/new_tab_scheme.h"

namespace {

class MockProfileDataProvider final : public dalinira::core::IBrowserProfileDataProvider {
 public:
  QList<BrowserHistoryEntry> history;
  QList<BrowserFrequentSite> frequent;
  QList<QUrl> bookmarkUrls;

  QList<BrowserHistoryEntry> recentHistory() const override { return history; }
  QList<BrowserFrequentSite> frequentSites(int limit) const override {
    return limit > 0 ? frequent.mid(0, limit) : QList<BrowserFrequentSite>{};
  }
  QList<QUrl> bookmarks() const override { return bookmarkUrls; }
};

QJsonObject storedHistoryEntry(const QString &directory) {
  QSettings settings(directory + QStringLiteral("/browser-preferences.ini"), QSettings::IniFormat);
  settings.sync();
  const QJsonDocument document = QJsonDocument::fromJson(
      settings.value(QStringLiteral("history/entries")).toByteArray());
  assert(document.isArray() && !document.array().isEmpty());
  return document.array().first().toObject();
}

void testSuggestionRemoval() {
  using namespace dalinira::engine;
  EngineBackend::setSelectedEngineType(EngineType::Gecko);
  QTemporaryDir directory;
  const QUrl url(QStringLiteral("https://history.example/item"));
  const QUrl other(QStringLiteral("https://history.example/other"));
  {
    BrowserProfileService service(directory.path(), nullptr);
    service.recordSearch(QStringLiteral("saved query"));
    service.recordHistory(url, QStringLiteral("Item"), true);
    service.recordHistory(other, QStringLiteral("Other"), true);
    assert(!service.removeSuggestion(QStringLiteral("remote"), QStringLiteral("saved query"), url));
    assert(!service.removeSuggestion(QStringLiteral("bookmark"), QStringLiteral("Item"), url));
    assert(service.removeSuggestion(QStringLiteral("search-history"), QStringLiteral("saved query"), QUrl{}));
    assert(service.removeSuggestion(QStringLiteral("history"), QStringLiteral("Item"), url));
    assert(service.recentSearches().isEmpty());
    for (const auto &entry : service.recentHistory()) assert(entry.url != url);
    const QUrl root(QStringLiteral("https://history.example/"));
    assert(service.removeSuggestion(QStringLiteral("frequent"), QStringLiteral("Site"), root));
    for (const auto &entry : service.frequentSites()) assert(entry.url != root);
  }
  {
    BrowserProfileService reopened(directory.path(), nullptr);
    assert(reopened.recentSearches().isEmpty());
    assert(reopened.recentHistory().size() == 1 && reopened.recentHistory().first().url == other);
    assert(!reopened.removeSuggestion(QStringLiteral("history"), {}, url));
  }
  {
    BrowserProfileService privateService(directory.path(), nullptr, nullptr, true);
    assert(!privateService.removeSuggestion(QStringLiteral("history"), {}, other));
  }
  auto command = NewTabSuggestCommand::parse(QUrl(QStringLiteral("dalinira://suggest?op=delete-suggestion&type=history&url=https%3A%2F%2Fhistory.example%2Fitem&id=1")));
  assert(command.op == NewTabSuggestCommand::Op::DeleteSuggestion && command.url == url);
  assert(NewTabSuggestCommand::parse(QUrl(QStringLiteral("dalinira://suggest?op=delete-suggestion&type=remote&q=test&id=1"))).op == NewTabSuggestCommand::Op::Invalid);
  assert(NewTabSuggestCommand::parse(QUrl(QStringLiteral("dalinira://suggest?op=delete-suggestion&type=history&url=javascript%3Aalert(1)&id=1"))).op == NewTabSuggestCommand::Op::Invalid);

  assert(SuggestionRemoveDelegate::usesHistoryIcon(QStringLiteral("history")));
  assert(SuggestionRemoveDelegate::usesHistoryIcon(QStringLiteral("search-history")));
  assert(SuggestionRemoveDelegate::usesHistoryIcon(QStringLiteral("frequent")));
  assert(!SuggestionRemoveDelegate::usesHistoryIcon(QStringLiteral("remote")));
  assert(!SuggestionRemoveDelegate::usesHistoryIcon(QStringLiteral("search")));

  QListView view;
  QStandardItemModel model;
  auto *history = new QStandardItem(QStringLiteral("History"));
  history->setData(true, SuggestionRemoveDelegate::RemovableRole);
  model.appendRow(history);
  model.appendRow(new QStandardItem(QStringLiteral("Provider")));
  view.setModel(&model);
  int removals = 0;
  int activations = 0;
  QObject::connect(&view, &QListView::clicked, [&] { ++activations; });
  auto *delegate = new SuggestionRemoveDelegate(&view, [&](const QModelIndex &index) {
    assert(index.row() == 0);
    ++removals;
    model.removeRow(index.row());
  });
  view.setItemDelegate(delegate);
  view.resize(300, 100);
  view.show();
  QApplication::processEvents();
  const auto click = [&](const QPoint &pos) {
    QMouseEvent press(QEvent::MouseButtonPress, pos, pos, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, pos, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &press);
    QApplication::sendEvent(view.viewport(), &release);
  };
  click(SuggestionRemoveDelegate::removeRect(view.visualRect(model.index(1, 0))).center());
  assert(removals == 0 && activations == 1);
  const auto hover = [&](const QPoint &pos) {
    QMouseEvent move(QEvent::MouseMove, pos, pos, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(view.viewport(), &move);
  };
  hover(view.visualRect(model.index(0, 0)).center());
  assert(view.currentIndex() == model.index(0, 0));
  hover(view.visualRect(model.index(1, 0)).center());
  assert(view.currentIndex() == model.index(1, 0));
  hover(SuggestionRemoveDelegate::removeRect(view.visualRect(model.index(0, 0))).center());
  assert(view.currentIndex() == model.index(0, 0) && activations == 1);
  QEvent leave(QEvent::Leave);
  QApplication::sendEvent(view.viewport(), &leave);
  assert(!view.currentIndex().isValid() && view.selectionModel()->selectedIndexes().isEmpty());
  hover(view.visualRect(model.index(0, 0)).center());
  assert(view.currentIndex() == model.index(0, 0));

  // The selected panel must extend beneath the remove control, including
  // the trailing edge. Text elision must not shrink that panel.
  auto *style = QStyleFactory::create(QStringLiteral("Fusion"));
  assert(style);
  style->setParent(&view);
  view.setStyle(style);
  QStyleOptionViewItem option;
  option.initFrom(&view);
  option.widget = &view;
  option.rect = QRect(0, 0, 300, 30);
  option.state |= QStyle::State_Selected | QStyle::State_Active | QStyle::State_Enabled;
  option.palette.setColor(QPalette::Highlight, QColor(50, 100, 150));
  QImage painted(option.rect.size(), QImage::Format_ARGB32);
  painted.fill(Qt::black);
  QPainter painter(&painted);
  delegate->paint(&painter, option, model.index(0, 0));
  painter.end();
  const QRect remove = SuggestionRemoveDelegate::removeRect(option.rect);
  assert(option.rect.contains(remove));
  assert(remove.center().y() == option.rect.center().y());
  // Fusion shades the highlight slightly; compare the panel at the same y.
  const QColor panel = painted.pixelColor(100, option.rect.center().y());
  assert(panel != QColor(Qt::black));
  assert(painted.pixelColor(option.rect.right() - 2, option.rect.center().y()) == panel);
  assert(painted.pixelColor(remove.left() + 1, option.rect.center().y()) == panel);
  // Pressing X and releasing over the label cancels removal and activation.
  const QPoint cancelX = SuggestionRemoveDelegate::removeRect(view.visualRect(model.index(0, 0))).center();
  const QPoint label = view.visualRect(model.index(0, 0)).center();
  QMouseEvent cancelPress(QEvent::MouseButtonPress, cancelX, cancelX, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent cancelRelease(QEvent::MouseButtonRelease, label, label, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(view.viewport(), &cancelPress);
  QApplication::sendEvent(view.viewport(), &cancelRelease);
  assert(removals == 0 && activations == 1 && model.rowCount() == 2);
  click(SuggestionRemoveDelegate::removeRect(view.visualRect(model.index(0, 0))).center());
  assert(removals == 1 && activations == 1 && model.rowCount() == 1);
  // Use the actual QCompleter popup/proxy too: moving to the X must
  // preserve the typed input, and removing must not emit activation.
  QLineEdit input;
  QStandardItemModel completions;
  auto *saved = new QStandardItem(QStringLiteral("saved query"));
  saved->setData(true, SuggestionRemoveDelegate::RemovableRole);
  completions.appendRow(saved);
  auto *secondSaved = new QStandardItem(QStringLiteral("second saved query"));
  secondSaved->setData(true, SuggestionRemoveDelegate::RemovableRole);
  completions.appendRow(secondSaved);
  completions.appendRow(new QStandardItem(QStringLiteral("provider query")));
  QCompleter completer(&completions);
  completer.setCompletionMode(QCompleter::UnfilteredPopupCompletion);
  input.setCompleter(&completer);
  auto *popup = completer.popup();
  int completed = 0;
  int highlighted = 0;
  QObject::connect(&completer, qOverload<const QModelIndex &>(&QCompleter::activated), [&] { ++completed; });
  // Observe preview even when the offscreen platform changes input focus.
  QObject::connect(&completer, qOverload<const QString &>(&QCompleter::highlighted), [&](const QString &text) {
    ++highlighted;
    input.setText(text);
  });
  int popupRemovals = 0;
  popup->setItemDelegate(new SuggestionRemoveDelegate(popup, [&](const QModelIndex &index) {
    assert(index.data().toString() == (popupRemovals == 0
        ? QStringLiteral("saved query") : QStringLiteral("second saved query")));
    ++popupRemovals;
    // Match the browser's clear/repopulate/complete refresh after deletion.
    completions.clear();
    if (popupRemovals == 1) {
      auto *remaining = new QStandardItem(QStringLiteral("second saved query"));
      remaining->setData(true, SuggestionRemoveDelegate::RemovableRole);
      completions.appendRow(remaining);
    }
    completions.appendRow(new QStandardItem(QStringLiteral("provider query")));
    completer.complete();
  }));
  input.setText(QStringLiteral("typed"));
  input.show();
  input.setFocus();
  completer.complete();
  QApplication::processEvents();
  const auto savedIndex = popup->model()->index(0, 0);
  const QPoint x = SuggestionRemoveDelegate::removeRect(popup->visualRect(savedIndex)).center();
  const QPoint secondX = SuggestionRemoveDelegate::removeRect(popup->visualRect(popup->model()->index(1, 0))).center();
  QMouseEvent secondMove(QEvent::MouseMove, secondX, secondX, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(popup->viewport(), &secondMove);
  QMouseEvent move(QEvent::MouseMove, x, x, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(popup->viewport(), &move);
  assert(popup->currentIndex() == savedIndex && input.text() == QStringLiteral("typed") && highlighted == 0);
  assert(popup->viewport()->cursor().shape() == Qt::PointingHandCursor);
  QApplication::sendEvent(popup->viewport(), &leave);
  assert(!popup->currentIndex().isValid() && popup->selectionModel()->selectedIndexes().isEmpty());
  assert(popup->viewport()->cursor().shape() != Qt::PointingHandCursor);
  assert(input.text() == QStringLiteral("typed") && highlighted == 0);
  QApplication::sendEvent(popup->viewport(), &move);
  assert(popup->currentIndex() == savedIndex && popup->viewport()->cursor().shape() == Qt::PointingHandCursor);
  QMouseEvent press(QEvent::MouseButtonPress, x, x, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent release(QEvent::MouseButtonRelease, x, x, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(popup->viewport(), &press);
  QApplication::sendEvent(popup->viewport(), &release);
  assert(completions.rowCount() == 2 && popupRemovals == 1 && completed == 0 && highlighted == 0 && input.text() == QStringLiteral("typed"));
  QApplication::processEvents();
  const QPoint refreshedRemove = SuggestionRemoveDelegate::removeRect(
      popup->visualRect(popup->model()->index(0, 0))).center();
  QMouseEvent refreshedMove(QEvent::MouseMove, refreshedRemove, refreshedRemove,
                            Qt::NoButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(popup->viewport(), &refreshedMove);
  QMouseEvent refreshedDoubleClick(QEvent::MouseButtonDblClick, refreshedRemove, refreshedRemove,
                                   Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
  QMouseEvent refreshedRelease(QEvent::MouseButtonRelease, refreshedRemove, refreshedRemove,
                               Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
  QApplication::sendEvent(popup->viewport(), &refreshedDoubleClick);
  QApplication::sendEvent(popup->viewport(), &refreshedRelease);
  assert(completions.rowCount() == 1 && popupRemovals == 2 && completed == 0 && highlighted == 0 && input.text() == QStringLiteral("typed"));
  QApplication::sendEvent(popup->viewport(), &move);
  assert(popup->viewport()->cursor().shape() != Qt::PointingHandCursor);
  // Keyboard selection still provides the normal completion preview.
  popup->selectionModel()->clearSelection();
  popup->setCurrentIndex(popup->model()->index(0, 0));
  assert(highlighted > 0 && input.text() == QStringLiteral("provider query"));
  QApplication::sendEvent(popup->viewport(), &press);
  QApplication::sendEvent(popup->viewport(), &release);
  assert(completed == 1 && popupRemovals == 2);
  EngineBackend::setSelectedEngineType(EngineType::Gecko);
}

void testHistoryTitleAndTypedEvidence() {
  QTemporaryDir directory;
  assert(directory.isValid());
  BrowserProfileService service(directory.path(), nullptr);
  const QUrl url(QStringLiteral("https://www.ebay.com/item/42#details"));

  service.recordHistory(url, QString{}, false);
  const auto initialHistory = service.recentHistory();
  const auto initialSites = service.frequentSites();
  assert(initialHistory.size() == 1);
  assert(initialSites.size() == 1);
  assert(initialHistory.first().title == QStringLiteral("www.ebay.com"));
  const QDateTime visitedAt = initialHistory.first().visitedAt;
  const QDateTime lastVisitedAt = initialSites.first().lastVisitedAt;
  const int visitCount = initialSites.first().visitCount;

  assert(service.updateHistoryTitle(url, QStringLiteral("  eBay — Electronics  ")));
  const auto updatedHistory = service.recentHistory();
  const auto updatedSites = service.frequentSites();
  assert(updatedHistory.first().title == QStringLiteral("eBay — Electronics"));
  assert(updatedSites.first().title == QStringLiteral("eBay — Electronics"));
  assert(updatedHistory.first().visitedAt == visitedAt);
  assert(updatedSites.first().lastVisitedAt == lastVisitedAt);
  assert(updatedSites.first().visitCount == visitCount);

  assert(!service.updateHistoryTitle(url, QString{}));
  assert(!service.updateHistoryTitle(url, QStringLiteral("Yeni Sekme")));
  assert(service.recentHistory().first().title == QStringLiteral("eBay — Electronics"));

  service.recordHistory(url, QString{}, true);
  assert(service.frequentSites().first().typedCount == 1);
  QJsonObject stored = storedHistoryEntry(directory.path());
  assert(stored.value(QStringLiteral("isTyped")).toBool());
  assert(stored.value(QStringLiteral("typedCount")).toInt() == 1);

  service.recordHistory(url, QString{}, true);
  assert(service.frequentSites().first().typedCount == 2);
  stored = storedHistoryEntry(directory.path());
  assert(stored.value(QStringLiteral("typedCount")).toInt() == 2);
}

void testBackwardCompatibleTypedCount() {
  QTemporaryDir directory;
  assert(directory.isValid());
  const QString preferencesPath = directory.path() + QStringLiteral("/browser-preferences.ini");
  {
    QSettings settings(preferencesPath, QSettings::IniFormat);
    const QJsonObject oldSite{
        {QStringLiteral("key"), QStringLiteral("example.com")},
        {QStringLiteral("url"), QStringLiteral("https://example.com/")},
        {QStringLiteral("iconLookupUrl"), QStringLiteral("https://example.com/page")},
        {QStringLiteral("title"), QStringLiteral("Example")},
        {QStringLiteral("visitCount"), 3},
        {QStringLiteral("lastVisitedAt"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}};
    settings.setValue(QStringLiteral("history/frequentSites"),
                      QJsonDocument(QJsonArray{oldSite}).toJson(QJsonDocument::Compact));
    settings.sync();
  }

  BrowserProfileService service(directory.path(), nullptr);
  const auto sites = service.frequentSites(6, QStringLiteral("chromium"));
  assert(sites.size() == 1);
  assert(sites.first().typedCount == 0);
}

void testSearchHistoryPersistenceAndClearing() {
  QTemporaryDir directory;
  assert(directory.isValid());
  BrowserProfileService service(directory.path(), nullptr);

  service.recordSearch(QStringLiteral("  arch   aur giriş  "));
  service.recordSearch(QStringLiteral("youtube müzik"));
  service.recordSearch(QStringLiteral("arch aur giriş"));
  const QStringList recent = service.recentSearches();
  assert(recent.size() == 2);
  assert(recent.first() == QStringLiteral("arch aur giriş"));
  assert(service.recentSearches(QStringLiteral("aur"), 5) == QStringList{QStringLiteral("arch aur giriş")});
  assert(service.removeSearchHistory(QStringLiteral("youtube müzik")));
  assert(!service.removeSearchHistory(QStringLiteral("bulunmayan sorgu")));
  assert(service.recentSearches() == QStringList{QStringLiteral("arch aur giriş")});
  {
    BrowserProfileService reloaded(directory.path(), nullptr);
    assert(reloaded.recentSearches() == QStringList{QStringLiteral("arch aur giriş")});
  }

  service.clearSearchHistory();
  assert(service.recentSearches().isEmpty());
  service.recordSearch(QStringLiteral("temizlenecek sorgu"));
  service.clearHistory();
  assert(service.recentSearches().isEmpty());

  BrowserProfileService privateService(directory.path() + QStringLiteral("/private"), nullptr, nullptr, true);
  privateService.recordSearch(QStringLiteral("gizli sorgu"));
  assert(privateService.recentSearches().isEmpty());
}

void testAntiPoisoningConfidence() {
  dalinira::core::NavigationCandidate passive;
  passive.hasExactTokenMatch = true;
  passive.isExactDomainMatch = true;
  passive.visitCount = 1;
  assert(dalinira::core::CandidateScoringConfig::calculateConfidence(passive) == 0.40);
  assert(dalinira::core::CandidateScoringConfig::calculateConfidence(passive)
         < dalinira::core::CandidateScoringConfig::kMinConfidenceThreshold);

  dalinira::core::NavigationCandidate typed = passive;
  typed.typedCount = 1;
  typed.hasTypedEvidence = true;
  assert(dalinira::core::CandidateScoringConfig::calculateConfidence(typed) == 0.85);
  assert(dalinira::core::CandidateScoringConfig::calculateConfidence(typed)
         >= dalinira::core::CandidateScoringConfig::kMinConfidenceThreshold);
}

void testNewTabDataAndScriptSafety() {
  MockProfileDataProvider profile;
  profile.frequent.append({QStringLiteral("Yeni Sekme"), QUrl(QStringLiteral("file:///tmp/nope")),
                           QUrl{}, 99, 0, QDateTime::currentDateTimeUtc()});
  profile.frequent.append({QStringLiteral("  Example  "),
                           QUrl(QStringLiteral("https://user:password@example.com/?token=secret#section")),
                           QUrl{}, 8, 2, QDateTime::currentDateTimeUtc()});
  for (int i = 0; i < 7; ++i) {
    profile.frequent.append({QStringLiteral("Site %1").arg(i),
                             QUrl(QStringLiteral("https://site%1.example/").arg(i)), QUrl{},
                             i + 1, 0, QDateTime::currentDateTimeUtc()});
  }
  profile.bookmarkUrls = {
      QUrl(QStringLiteral("javascript:alert(1)")),
      QUrl(QStringLiteral("https://user:password@bookmark.example/path#private")),
      QUrl(QStringLiteral("http://two.example/")), QUrl(QStringLiteral("https://three.example/")),
      QUrl(QStringLiteral("https://four.example/")), QUrl(QStringLiteral("https://five.example/")),
      QUrl(QStringLiteral("https://six.example/")), QUrl(QStringLiteral("https://seven.example/"))};

  const QJsonArray frequent = collectNewTabFrequentSites(&profile);
  const QJsonArray bookmarks = collectNewTabBookmarks(&profile);
  assert(frequent.size() == 6);
  assert(bookmarks.size() == 6);
  assert(frequent.first().toObject().value(QStringLiteral("name")).toString() == QStringLiteral("Example"));
  const QString frequentUrl = frequent.first().toObject().value(QStringLiteral("url")).toString();
  assert(!frequentUrl.contains(QStringLiteral("user")));
  assert(!frequentUrl.contains(QStringLiteral("password")));
  assert(!frequentUrl.contains(QStringLiteral("token")));
  const QUrl faviconUrl(frequent.first().toObject().value(QStringLiteral("icon")).toString());
  const QUrl faviconPage(QUrlQuery(faviconUrl).queryItemValue(QStringLiteral("page"), QUrl::FullyDecoded));
  assert(faviconPage.scheme() == QStringLiteral("https"));
  assert(faviconPage.host() == QStringLiteral("example.com"));
  assert(faviconPage.userName().isEmpty() && faviconPage.password().isEmpty());
  assert(!faviconPage.toString().contains(QStringLiteral("token")));
  const QString bookmarkUrl = bookmarks.first().toObject().value(QStringLiteral("url")).toString();
  assert(!bookmarkUrl.contains(QStringLiteral("user")));
  assert(!bookmarkUrl.contains(QStringLiteral("password")));
  assert(!bookmarkUrl.contains(QLatin1Char('#')));

  const QString maliciousTitle = QStringLiteral("attack</script><script>alert(1)</script>");
  const QJsonArray malicious{QJsonObject{{QStringLiteral("url"), QStringLiteral("https://safe.example/")},
                                         {QStringLiteral("name"), maliciousTitle},
                                         {QStringLiteral("title"), maliciousTitle}}};
  const QString html = newTabHtml(QStringLiteral("Google"), malicious, bookmarks, 4);
  assert(html.contains(QStringLiteral("search-history")));
  assert(html.contains(QStringLiteral("suggestionCommand('activate'")));
  assert(html.contains(QStringLiteral("suggestion-remove")));
  assert(html.contains(QStringLiteral("suggestionCommandUrl('delete-suggestion'")));
  assert(html.contains(QStringLiteral("attack<\\/script><script>alert(1)<\\/script>")));
  assert(!html.contains(maliciousTitle));
  assert(html.contains(QStringLiteral("window.daliniraTopSiteSources")));
  assert(html.contains(QStringLiteral("id=\"downloads-card-value\">4")));
  assert(html.contains(QStringLiteral("İstatistik kartlarını göster")));
  assert(html.contains(QStringLiteral("const button=document.createElement('a')")));
  assert(html.contains(QStringLiteral("button.href=suggestionCommandUrl('activate'")));
  assert(html.contains(QStringLiteral("button.onpointerdown=event=>")));
  assert(html.contains(QStringLiteral("remove.onpointerdown=event=>")));
  assert(html.contains(QStringLiteral("query.addEventListener('input',scheduleSuggestions)")));
  assert(html.contains(QStringLiteral("suggestionRequestTimer=setTimeout(requestSuggestions,80)")));
  assert(html.contains(QStringLiteral("if(document.activeElement!==query&&!suggestionList.matches(':hover'))closeSuggestions()")));
  assert(html.contains(QStringLiteral("query.setSelectionRange(suggestionTypedValue.length,completion.length)")));
  assert(html.contains(QStringLiteral("id=\"dalinira-navigation-bridge\"")));
  assert(html.contains(QStringLiteral("bridge.src='dalinira://navigate?q='")));
  assert(html.contains(QStringLiteral("encodeURIComponent(window.navigationCapability)")));

  const QString updateScript = newTabTopSitesUpdateScript(frequent, bookmarks);
  assert(updateScript.contains(QStringLiteral("window.renderFrequentSites")));
  assert(updateScript.contains(QStringLiteral("https://example.com/")));
}

}  // namespace

static void testPlaceholdersAndCachedFavicon() {
  const QString generatedNewTab = newTabHtml(
      QStringLiteral("DuckDuckGo"), {}, {}, 0, true, QStringLiteral("asset-capability"));
  assert(generatedNewTab.contains(QStringLiteral("dalinira://newtab-background?op=")));
  assert(generatedNewTab.contains(QStringLiteral("const managedBackgroundCapability=\"asset-capability\"")));
  assert(generatedNewTab.contains(QStringLiteral("managed-background-thumbnail'+managedQuery")));
  assert(generatedNewTab.contains(QStringLiteral("dalinira://background-preference?source=")));
  assert(!generatedNewTab.contains(QStringLiteral("__BACKGROUND_VISIBLE_DEFAULT__")));
  assert(!generatedNewTab.contains(QStringLiteral("__BACKGROUND_PREF_SET_DEFAULT__")));
  assert(!generatedNewTab.contains(QStringLiteral("__BACKGROUND_SOURCE_DEFAULT__")));
  assert(!generatedNewTab.contains(QStringLiteral("window.daliniraNewTabCommand=")));
  assert(dalinira::core::searchEngineIconAsset(QStringLiteral("Google")) == QStringLiteral("google.ico"));
  assert(dalinira::core::searchEngineIconAsset(QStringLiteral("DuckDuckGo")) == QStringLiteral("duckduckgo.ico"));
  assert(dalinira::core::searchEngineIconAsset(QStringLiteral("Startpage")) == QStringLiteral("startpage.ico"));
  assert(dalinira::core::searchEngineIconAsset(QStringLiteral("Mojeek")) == QStringLiteral("mojeek.ico"));
  assert(dalinira::core::searchEngineIconAsset(QStringLiteral("Brave Search")) == QStringLiteral("google.ico"));
  assert(dalinira::core::searchEngineIconAsset(QStringLiteral("Bing")) == QStringLiteral("google.ico"));
  assert(dalinira::core::searchEngineResourcePath(QStringLiteral("Google")) == QStringLiteral(":/search-engines/google.ico"));
  assert(searchEnginePlaceholder(QStringLiteral("Google")) == QStringLiteral("Google'da arayın veya URL'yi yazın"));
  assert(searchEnginePlaceholder(QStringLiteral("DuckDuckGo")) == QStringLiteral("DuckDuckGo'da arayın veya URL'yi yazın"));
  assert(searchEnginePlaceholder(QStringLiteral("Startpage")) == QStringLiteral("Startpage'de arayın veya URL'yi yazın"));
  assert(searchEnginePlaceholder(QStringLiteral("Mojeek")) == QStringLiteral("Mojeek'te arayın veya URL'yi yazın"));
  assert(searchEnginePlaceholder(QStringLiteral("Brave Search")) == QStringLiteral("Google'da arayın veya URL'yi yazın"));
  assert(searchEnginePlaceholder(QStringLiteral("Bing")) == QStringLiteral("Google'da arayın veya URL'yi yazın"));
  QTemporaryDir dir;
  BrowserProfileService service(dir.path(), nullptr);
  assert(service.searchEngine() == QStringLiteral("DuckDuckGo"));
  service.setSearchEngine(QStringLiteral("Startpage"));
  assert(service.searchEngine() == QStringLiteral("Startpage"));
  service.setSearchEngine(QStringLiteral("Mojeek"));
  assert(service.searchEngine() == QStringLiteral("Mojeek"));
  service.setSearchEngine(QStringLiteral("Brave Search"));
  assert(service.searchEngine() == QStringLiteral("Google"));
  service.setSearchEngine(QStringLiteral("Bing"));
  assert(service.searchEngine() == QStringLiteral("Google"));
  service.setSearchEngine(QStringLiteral("DuckDuckGo"));
  QImage image(32, 32, QImage::Format_ARGB32);
  image.fill(Qt::green);
  const QString managedBackgroundFixture = dir.path() + QStringLiteral("/managed-background.png");
  assert(image.save(managedBackgroundFixture, "PNG"));
  assert(service.newTabBackgroundStore()->importImage(managedBackgroundFixture).ok());

  const QUrl url(QStringLiteral("http://127.0.0.1:45678/"));
  retainNewTabFaviconProfile(&service);
  cacheNewTabFavicon(&service, url, QIcon(QPixmap::fromImage(image)));
  assert(!cachedNewTabFavicon(&service, url).isNull());

  service.recordHistory(url, QStringLiteral("Fixture"));
  service.recordHistory(url, QStringLiteral("Fixture"));
  service.recordHistory(QUrl(QStringLiteral("https://uncached.invalid/")), QStringLiteral("Uncached"));
  service.recordHistory(QUrl(QStringLiteral("https://uncached.invalid/")), QStringLiteral("Uncached"));

  const QJsonArray frequentSites = collectNewTabFrequentSites(&service);
  assert(!frequentSites.isEmpty());
  const QString duckHtml = newTabHtml(
      service.searchEngine(),
      frequentSites,
      collectNewTabBookmarks(&service),
      0,
      true,
      QStringLiteral("cap-bg"),
      NewTabTransport::GeckoDocument);
  assert(duckHtml.contains(searchEnginePlaceholder(QStringLiteral("DuckDuckGo"))));
  assert(duckHtml.contains(QStringLiteral("top-sites-strip")));
  assert(duckHtml.contains(QStringLiteral("icons/settings.svg")));
  assert(duckHtml.contains(QStringLiteral("color-background-card")));
  assert(duckHtml.contains(QStringLiteral("data-clock-style=\"classic\"")));
  assert(duckHtml.contains(QStringLiteral("data-clock-style=\"digital\"")));
  assert(duckHtml.contains(QStringLiteral("data-clock-style=\"minimal\"")));
  assert(duckHtml.contains(QStringLiteral("data-clock-style=\"flip\"")));
  assert(duckHtml.contains(QStringLiteral("data-clock-style=\"wall\"")));
  assert(duckHtml.contains(QStringLiteral("data-clock-style=\"modern-analog\"")));
  assert(duckHtml.contains(QStringLiteral("data-clock-style=\"neon\"")));
  assert(duckHtml.contains(QStringLiteral("data-engine=\"Startpage\"")));
  assert(duckHtml.contains(QStringLiteral("data-engine=\"Mojeek\"")));
  assert(!duckHtml.contains(QStringLiteral("data-engine=\"Bing\"")));
  assert(!duckHtml.contains(QStringLiteral("data-engine=\"Brave Search\"")));

  // The cached site's tile (the two sites tie on visits and visit second, so
  // their order is not part of this check).
  QUrl iconUrl;
  for (const QJsonValue &site : frequentSites)
    if (QUrl(site.toObject().value(QStringLiteral("url")).toString()) == url)
      iconUrl = QUrl(site.toObject().value(QStringLiteral("icon")).toString());
  assert(iconUrl.isValid());
  QUrl resolvedPage;
  assert(authorizeNewTabFaviconUrl(&service, iconUrl, &resolvedPage));
  assert(resolvedPage == url);

  for (bool unsafePage : {false, true}) {
    QUrl deniedUrl(iconUrl);
    QUrlQuery query(deniedUrl);
    if (unsafePage) {
      query.removeAllQueryItems(QStringLiteral("page"));
      query.addQueryItem(QStringLiteral("page"), QStringLiteral("file:///tmp/nope"));
    } else {
      query.removeAllQueryItems(QStringLiteral("cap"));
    }
    deniedUrl.setQuery(query);
    QUrl deniedPage;
    assert(!authorizeNewTabFaviconUrl(&service, deniedUrl, &deniedPage));
  }
  releaseNewTabFaviconProfile(&service);
}

void testPrivacyAndContentSettingsPolicies() {
  QTemporaryDir directory;
  assert(directory.isValid());

  BrowserProfileService service(directory.path(), nullptr);

  // 1. Permission Defaults
  assert(service.permissionDefaultPolicy(QStringLiteral("geolocation")) == QStringLiteral("prompt"));
  assert(service.permissionDefaultPolicy(QStringLiteral("camera")) == QStringLiteral("prompt"));
  assert(service.permissionDefaultPolicy(QStringLiteral("microphone")) == QStringLiteral("prompt"));
  assert(service.permissionDefaultPolicy(QStringLiteral("notifications")) == QStringLiteral("quiet"));

  service.setPermissionDefaultPolicy(QStringLiteral("geolocation"), QStringLiteral("deny"));
  assert(service.permissionDefaultPolicy(QStringLiteral("geolocation")) == QStringLiteral("deny"));

  service.setPermissionDefaultPolicy(QStringLiteral("camera"), QStringLiteral("deny"));
  assert(service.permissionDefaultPolicy(QStringLiteral("camera")) == QStringLiteral("deny"));

  service.setPermissionDefaultPolicy(QStringLiteral("notifications"), QStringLiteral("deny"));
  assert(service.permissionDefaultPolicy(QStringLiteral("notifications")) == QStringLiteral("deny"));

  // 2. Auto-revoke unused permissions
  assert(service.autoRevokeUnusedPermissions() == true);
  service.setAutoRevokeUnusedPermissions(false);
  assert(service.autoRevokeUnusedPermissions() == false);
  service.setAutoRevokeUnusedPermissions(true);
  assert(service.autoRevokeUnusedPermissions() == true);

  // 3. Content Settings: Cookies
  assert(service.cookiePolicy() == QStringLiteral("third_party"));
  service.setCookiePolicy(QStringLiteral("block_all"));
  assert(service.cookiePolicy() == QStringLiteral("block_all"));
  service.setCookiePolicy(QStringLiteral("allow_all"));
  assert(service.cookiePolicy() == QStringLiteral("allow_all"));

  // 4. Content Settings: JavaScript
  assert(service.isJavascriptEnabled() == true);
  service.setJavascriptEnabled(false);
  assert(service.isJavascriptEnabled() == false);

  // 5. Content Settings: Images
  assert(service.isAutoLoadImagesEnabled() == true);
  service.setAutoLoadImagesEnabled(false);
  assert(service.isAutoLoadImagesEnabled() == false);

  // 6. Content Settings: Pop-ups
  assert(service.arePopupsAllowed() == false);
  service.setPopupsAllowed(true);
  assert(service.arePopupsAllowed() == true);

  // 7. Content Settings: Sound & PDF
  assert(service.isSoundAllowed() == true);
  service.setSoundAllowed(false);
  assert(service.isSoundAllowed() == false);

  assert(service.openPdfInBrowser() == true);
  service.setOpenPdfInBrowser(false);
  assert(service.openPdfInBrowser() == false);

  // 8. Persistence across profile reload
  {
    BrowserProfileService reloaded(directory.path(), nullptr);
    assert(reloaded.permissionDefaultPolicy(QStringLiteral("geolocation")) == QStringLiteral("deny"));
    assert(reloaded.permissionDefaultPolicy(QStringLiteral("camera")) == QStringLiteral("deny"));
    assert(reloaded.permissionDefaultPolicy(QStringLiteral("notifications")) == QStringLiteral("deny"));
    assert(reloaded.cookiePolicy() == QStringLiteral("allow_all"));
    assert(reloaded.isJavascriptEnabled() == false);
    assert(reloaded.isAutoLoadImagesEnabled() == false);
    assert(reloaded.arePopupsAllowed() == true);
    assert(reloaded.isSoundAllowed() == false);
    assert(reloaded.openPdfInBrowser() == false);
    assert(reloaded.autoRevokeUnusedPermissions() == true);
  }
}

static void testNewTabTemplateKeepsScriptPlaceholders() {
  // The engine <option>s are filled by name: the page script's own '%1'
  // placeholders (accessible names, tooltips) must reach the page intact.
  for (const QString &engine : {QStringLiteral("Google"), QStringLiteral("DuckDuckGo"),
                                QStringLiteral("Startpage"), QStringLiteral("Mojeek")}) {
    const QString html = newTabHtml(engine);
    assert(html.count(QStringLiteral(".replace('%1',")) == 3);
    assert(!html.contains(QStringLiteral(".replace('',")) && !html.contains(QStringLiteral(".replace(' selected',")));
    assert(html.contains(QStringLiteral("<option selected>%1</option>").arg(engine)));
    assert(html.count(QStringLiteral("<option selected>")) == 1);
    assert(!html.contains(QStringLiteral("__SELECTED_")));
  }
  std::cout << "[PASS] New Tab template keeps the page script's %1 placeholders" << std::endl;
}

static void testPhase2_2C_NewTabCardHidingOnSearchFocus() {
  const QString html = newTabHtml(QStringLiteral("Google"));
  assert(html.contains(QStringLiteral(".cards{position:relative;")));
  assert(html.contains(QStringLiteral("transition:opacity .2s ease,transform .2s ease,visibility 0s linear 0s")));
  assert(html.contains(QStringLiteral(".page.search-focused .cards{opacity:0;transform:translateY(-10px);visibility:hidden;pointer-events:none;")));
  assert(html.contains(QStringLiteral("transition:opacity .18s ease,transform .2s ease,visibility 0s linear .2s")));
  assert(html.contains(QStringLiteral("id=\"cards\"")));
  assert(html.contains(QStringLiteral("id=\"downloads-card-value\"")));
  assert(html.contains(QStringLiteral("İndirmeler")));
  assert(!html.contains(QStringLiteral("İzleme parametresi koruması")));
  assert(html.contains(QStringLiteral("query.addEventListener('focus'")));
  assert(html.contains(QStringLiteral("classList.add('search-focused')")));
  assert(html.contains(QStringLiteral("query.addEventListener('blur'")));
}

void testFrequentSitesAlgorithmAndEligibility() {
  QTemporaryDir directory;
  assert(directory.isValid());
  BrowserProfileService service(directory.path(), nullptr);

  // 1. First / accidental visit -> site does NOT appear in New Tab cards
  const QUrl siteA(QStringLiteral("https://custom-domain-alpha.com/home"));
  service.recordHistory(siteA, QStringLiteral("Alpha Home"), false);
  QJsonArray cardsAfterOneVisit = collectNewTabFrequentSites(&service);
  const auto containsHost = [](const QJsonArray &cards, const QString &host) {
    for (const QJsonValue &val : cards) {
      if (QUrl(val.toObject().value(QStringLiteral("url")).toString()).host() == host) return true;
    }
    return false;
  };
  assert(!containsHost(cardsAfterOneVisit, QStringLiteral("custom-domain-alpha.com"))
         && "First accidental visit must NOT appear in New Tab frequent cards");

  // 2. Second / repeated visit -> site becomes eligible and appears
  service.recordHistory(QUrl(QStringLiteral("https://custom-domain-alpha.com/features")),
                        QStringLiteral("Alpha Features"), false);
  QJsonArray cardsAfterTwoVisits = collectNewTabFrequentSites(&service);
  assert(containsHost(cardsAfterTwoVisits, QStringLiteral("custom-domain-alpha.com"))
         && "Second visit makes site eligible for New Tab frequent cards");

  // 3. Deduplication: multiple URLs from the same origin result in exactly 1 card
  service.recordHistory(QUrl(QStringLiteral("https://custom-domain-alpha.com/login")),
                        QStringLiteral("Sign in to Alpha"), false);
  service.recordHistory(QUrl(QStringLiteral("https://custom-domain-alpha.com/search?q=test")),
                        QStringLiteral("Alpha Search"), false);
  QJsonArray dedupedCards = collectNewTabFrequentSites(&service);
  int alphaCardCount = 0;
  for (const QJsonValue &val : dedupedCards) {
    if (QUrl(val.toObject().value(QStringLiteral("url")).toString()).host() == QStringLiteral("custom-domain-alpha.com")) {
      ++alphaCardCount;
    }
  }
  assert(alphaCardCount == 1 && "Multiple URLs from the same origin must deduplicate into 1 card");

  // 4. Rapid reloads vs steady usage: rapid reloads are damped
  const QDateTime now = QDateTime::currentDateTimeUtc();
  const double rapidScore = dalinira::core::frequent_sites::calculateScore(10, 0, now, 8, now);
  const double steadyScore = dalinira::core::frequent_sites::calculateScore(4, 0, now, 0, now);
  assert(steadyScore > rapidScore && "Steady visits must outrank a burst of rapid reloads");

  // 5. Recency decay: recent active site ranks above stale site
  const QDateTime fortyDaysAgo = now.addDays(-40);
  const double staleScore = dalinira::core::frequent_sites::calculateScore(10, 0, fortyDaysAgo, 0, now);
  const double recentScore = dalinira::core::frequent_sites::calculateScore(3, 0, now, 0, now);
  assert(recentScore > staleScore && "Actively visited recent site must rank above very old stale visits");

  // 6. Private/incognito browsing must never affect frequent sites ranking
  QTemporaryDir privateDir;
  assert(privateDir.isValid());
  BrowserProfileService privateService(privateDir.path(), nullptr, nullptr, true, nullptr);
  privateService.recordHistory(QUrl(QStringLiteral("https://incognito-secret.com/")),
                               QStringLiteral("Secret"), false);
  privateService.recordHistory(QUrl(QStringLiteral("https://incognito-secret.com/")),
                               QStringLiteral("Secret"), false);
  assert(privateService.frequentSites().isEmpty()
         && "Private browsing must not record frequent sites");
  assert(collectNewTabFrequentSites(&privateService).isEmpty()
         && "Private browsing must not create New Tab cards");

  // 7. Internal and auth callback URLs must never appear
  service.recordHistory(QUrl(QStringLiteral("dalinira://settings")), QStringLiteral("Settings"), false);
  service.recordHistory(QUrl(QStringLiteral("file:///tmp/malicious.html")), QStringLiteral("Local File"), false);
  service.recordHistory(QUrl(QStringLiteral("https://auth.company.com/oauth/callback?code=xyz")),
                        QStringLiteral("OAuth Handshake"), false);
  QJsonArray filteredCards = collectNewTabFrequentSites(&service);
  assert(!containsHost(filteredCards, QStringLiteral("auth.company.com")));
  for (const QJsonValue &val : filteredCards) {
    const QString cardUrl = val.toObject().value(QStringLiteral("url")).toString();
    assert(!cardUrl.startsWith(QStringLiteral("dalinira://")));
    assert(!cardUrl.startsWith(QStringLiteral("file://")));
    assert(!cardUrl.contains(QStringLiteral("callback")));
  }

  // 8. Manual Quick Access appears immediately without a visit threshold.
  const QUrl quickAccessUrl(QStringLiteral("https://instant-quick-access.org/"));
  assert(service.addQuickAccess(quickAccessUrl, QStringLiteral("Instant Quick Access")));
  assert(containsHost(collectNewTabQuickAccess(&service), quickAccessUrl.host())
         && "Manually added Quick Access cards appear immediately without visit threshold");
  assert(!containsHost(collectNewTabFrequentSites(&service), quickAccessUrl.host())
         && "Automatic Frequent Sites still enforce the eligibility threshold");

  // 9. Persistence across reload
  BrowserProfileService reloadedService(directory.path(), nullptr);
  QJsonArray reloadedCards = collectNewTabFrequentSites(&reloadedService);
  assert(containsHost(reloadedCards, QStringLiteral("custom-domain-alpha.com"))
         && "Frequent sites ranking must survive profile restart");

  // 10. Arbitrary non-hardcoded site generates proper favicon lookup URL
  const QString iconField = reloadedCards.first().toObject().value(QStringLiteral("icon")).toString();
  assert(iconField.startsWith(QStringLiteral("dalinira://newtab/favicon?"))
         && "Arbitrary sites use the shared favicon model");
  assert(iconField.contains(QStringLiteral("custom-domain-alpha.com"))
         && "Favicon lookup URL points to the arbitrary site's origin");
}

void testFrequentSitesPersistentSuppression() {
  QTemporaryDir directory;
  assert(directory.isValid());
  BrowserProfileService service(directory.path(), nullptr);

  const auto containsHost = [](const QJsonArray &cards, const QString &host) {
    for (const QJsonValue &val : cards) {
      if (QUrl(val.toObject().value(QStringLiteral("url")).toString()).host().toLower() == host.toLower()) {
        return true;
      }
    }
    return false;
  };

  // 1. Visit custom-site-1.com twice to make it eligible
  const QUrl site1Url(QStringLiteral("https://custom-site-1.com/"));
  service.recordHistory(site1Url, QStringLiteral("Site 1"), false);
  service.recordHistory(site1Url, QStringLiteral("Site 1"), false);

  // Visit custom-site-2.com twice to make it eligible
  const QUrl site2Url(QStringLiteral("https://custom-site-2.com/"));
  service.recordHistory(site2Url, QStringLiteral("Site 2"), false);
  service.recordHistory(site2Url, QStringLiteral("Site 2"), false);

  QJsonArray initialCards = collectNewTabFrequentSites(&service);
  assert(containsHost(initialCards, QStringLiteral("custom-site-1.com")) && "Site 1 must appear");
  assert(containsHost(initialCards, QStringLiteral("custom-site-2.com")) && "Site 2 must appear");
  const int initialHistoryCount = service.recentHistory().size();
  assert(initialHistoryCount >= 2);

  // 2. Remove frequent-site card: hide site 1
  assert(service.hideFrequentSite(site1Url) && "hideFrequentSite must succeed");
  assert(service.isFrequentSiteHidden(site1Url) && "Site 1 must report hidden");
  assert(service.isFrequentSiteHidden(QUrl(QStringLiteral("https://custom-site-1.com/features")))
         && "Subpages on same origin must report hidden");

  // 3. Site immediately disappears from New Tab cards
  QJsonArray cardsAfterHide = collectNewTabFrequentSites(&service);
  assert(!containsHost(cardsAfterHide, QStringLiteral("custom-site-1.com"))
         && "Hidden site must disappear from New Tab cards");
  assert(containsHost(cardsAfterHide, QStringLiteral("custom-site-2.com"))
         && "Unrelated domain must remain unaffected");

  // 4. Opening another New Tab: collectNewTabFrequentSites keeps it hidden
  QJsonArray secondNewTabCards = collectNewTabFrequentSites(&service);
  assert(!containsHost(secondNewTabCards, QStringLiteral("custom-site-1.com"))
         && "Opening another New Tab keeps site hidden");

  // 5. Normal history remains completely intact (not deleted)
  assert(service.recentHistory().size() == initialHistoryCount
         && "Hiding a card must NOT delete browsing history");

  // 6. Further visits do not automatically unsuppress it
  for (int i = 0; i < 10; ++i) {
    service.recordHistory(QUrl(QStringLiteral("https://custom-site-1.com/heavy-usage")),
                          QStringLiteral("Heavy usage"), false);
  }
  QJsonArray cardsAfterHeavyVisits = collectNewTabFrequentSites(&service);
  assert(!containsHost(cardsAfterHeavyVisits, QStringLiteral("custom-site-1.com"))
         && "Additional visits must NEVER automatically unsuppress a user-removed site");

  // 7. Same-origin subpages remain suppressed
  service.recordHistory(QUrl(QStringLiteral("https://custom-site-1.com/subpage/detail")),
                        QStringLiteral("Detail"), false);
  service.recordHistory(QUrl(QStringLiteral("https://custom-site-1.com/subpage/detail")),
                        QStringLiteral("Detail"), false);
  assert(!containsHost(collectNewTabFrequentSites(&service), QStringLiteral("custom-site-1.com"))
         && "Same-origin subpages remain suppressed");

  // 8. Profile reload / browser restart persistence
  {
    BrowserProfileService reloadedService(directory.path(), nullptr);
    assert(reloadedService.isFrequentSiteHidden(site1Url)
           && "Hidden state must survive profile service restart");
    assert(reloadedService.hiddenFrequentSites().contains(QStringLiteral("custom-site-1.com"))
           && "Canonical key must be in hiddenFrequentSites list");
    QJsonArray reloadedCards = collectNewTabFrequentSites(&reloadedService);
    assert(!containsHost(reloadedCards, QStringLiteral("custom-site-1.com"))
           && "Hidden site remains suppressed after restart");
    assert(containsHost(reloadedCards, QStringLiteral("custom-site-2.com"))
           && "Other site remains visible after restart");
  }

  // 9. Chromium and WebKit share identical backend pipeline:
  // Both engines consume collectNewTabFrequentSites(&service) and window.daliniraFrequentSiteConfig.hiddenSites
  {
    QStringList hiddenList = service.hiddenFrequentSites();
    assert(hiddenList.contains(QStringLiteral("custom-site-1.com"))
           && "Shared profile provides suppression list to both engines");
  }

  // 10. Removing a Quick Access card leaves frequent site suppression alone.
  const QUrl manualUrl(QStringLiteral("https://manual-pin.org/"));
  assert(service.addQuickAccess(manualUrl, QStringLiteral("Manual Pin")));
  assert(containsHost(collectNewTabQuickAccess(&service), manualUrl.host()));
  assert(service.removeQuickAccess(manualUrl));
  assert(!containsHost(collectNewTabQuickAccess(&service), manualUrl.host())
         && "Quick Access card is removed");
  assert(!service.isFrequentSiteHidden(manualUrl)
         && "Removing a Quick Access card must NOT add to hiddenFrequentSites");

  // 11. Private/incognito profile cannot corrupt normal preferences
  {
    BrowserProfileService privateService(directory.path(), nullptr, nullptr, true, nullptr);
    assert(!privateService.hideFrequentSite(site2Url)
           && "Private mode must reject hiding to prevent persistent modification");
    assert(!privateService.restoreHiddenFrequentSites()
           && "Private mode must reject restore");
  }

  // 12. Restore hidden frequent sites
  assert(service.restoreHiddenFrequentSites() && "restoreHiddenFrequentSites must succeed");
  assert(!service.isFrequentSiteHidden(site1Url) && "Site 1 must no longer be hidden");
  QJsonArray restoredCards = collectNewTabFrequentSites(&service);
  assert(containsHost(restoredCards, QStringLiteral("custom-site-1.com"))
         && "Restored site reappears in New Tab cards");
}

void testFrequentSitesEngineIsolationAndQuickAccess() {
  // Gecko is the only engine: the per-engine workspaces of the retired
  // Chromium and WebKit engines no longer exist. Their keys (and an empty
  // key) are the Gecko scope, so nothing recorded under an old engine name can
  // form a hidden second workspace; Gecko's own frequent sites, suppression,
  // Quick Access, persistence and the legacy unscoped data keep their
  // guarantees.
  QTemporaryDir directory;
  assert(directory.isValid());

  const auto containsCardHost = [](const QJsonArray &cards, const QString &host) {
    for (const QJsonValue &v : cards) {
      if (QUrl(v.toObject().value(QStringLiteral("url")).toString()).host().contains(host, Qt::CaseInsensitive)) {
        return true;
      }
    }
    return false;
  };
  const auto containsFrequentHost = [](const QList<BrowserFrequentSite> &sites, const QString &host) {
    for (const BrowserFrequentSite &s : sites) {
      if (s.url.host().contains(host, Qt::CaseInsensitive)) return true;
    }
    return false;
  };
  const QString gecko = QStringLiteral("gecko");
  const QStringList retired{QStringLiteral("chromium"), QStringLiteral("webkit"), QString()};

  // 1. One scope: visits recorded under any key are Gecko's, and every key reads them
  {
    BrowserProfileService service(directory.path(), nullptr, nullptr, false, nullptr);
    const QUrl amazonUrl(QStringLiteral("https://www.amazon.com/"));
    const QUrl instagramUrl(QStringLiteral("https://www.instagram.com/"));
    for (int i = 0; i < 3; ++i) service.recordHistory(amazonUrl, QStringLiteral("Amazon"), true, gecko);
    for (int i = 0; i < 3; ++i) service.recordHistory(instagramUrl, QStringLiteral("Instagram"), true, QStringLiteral("webkit"));
    for (const QString &key : retired + QStringList{gecko}) {
      assert(containsFrequentHost(service.frequentSites(10, key), QStringLiteral("amazon.com")));
      assert(containsFrequentHost(service.frequentSites(10, key), QStringLiteral("instagram.com")));
      assert(containsCardHost(collectNewTabFrequentSites(&service, 6, key), QStringLiteral("amazon.com")));
    }

    // 2. Suppression: hiding and restoring act on Gecko's one list
    const QUrl githubUrl(QStringLiteral("https://github.com/"));
    for (int i = 0; i < 3; ++i) service.recordHistory(githubUrl, QStringLiteral("GitHub"), true, gecko);
    assert(containsCardHost(collectNewTabFrequentSites(&service, 6, gecko), QStringLiteral("github.com")));
    assert(service.hideFrequentSite(githubUrl, QStringLiteral("chromium")));
    assert(service.isFrequentSiteHidden(githubUrl, gecko));
    assert(!containsCardHost(collectNewTabFrequentSites(&service, 6, gecko), QStringLiteral("github.com")));
    assert(service.restoreHiddenFrequentSites(gecko));
    assert(!service.isFrequentSiteHidden(githubUrl, QStringLiteral("chromium")));
    assert(containsCardHost(collectNewTabFrequentSites(&service, 6, gecko), QStringLiteral("github.com")));

    // 3. Current profiles store new bookmarks and Quick Access pins separately.
    const QUrl bookmarkUrl(QStringLiteral("https://shared-bookmark.org/"));
    assert(service.addBookmark(bookmarkUrl, QStringLiteral("Shared Bookmark")));
    assert(service.isBookmarked(bookmarkUrl));
    assert(!service.quickAccess(gecko).contains(bookmarkUrl));
    const QUrl quick(QStringLiteral("https://gecko-quick.org/"));
    assert(service.addQuickAccess(quick, QStringLiteral("Gecko Quick"), gecko));
    assert(service.quickAccess(gecko).contains(quick));
    assert(service.quickAccess(QStringLiteral("webkit")).contains(quick));
    assert(!service.isBookmarked(quick));  // bookmarks are not polluted
    assert(service.removeQuickAccess(quick, QStringLiteral("chromium")));
    assert(!service.quickAccess(gecko).contains(quick));
    assert(service.isBookmarked(bookmarkUrl));
    const QUrl kept(QStringLiteral("https://kept-quick.org/"));
    assert(service.addQuickAccess(kept, QStringLiteral("Kept"), gecko));
  }

  // 4. Persistence across restart
  {
    BrowserProfileService reloaded(directory.path(), nullptr, nullptr, false, nullptr);
    assert(containsFrequentHost(reloaded.frequentSites(10, gecko), QStringLiteral("amazon.com")));
    assert(containsFrequentHost(reloaded.frequentSites(10, gecko), QStringLiteral("instagram.com")));
    assert(reloaded.quickAccess(gecko).contains(QUrl(QStringLiteral("https://kept-quick.org/"))));
  }

  // 5. Legacy unscoped data (builds before per-engine scopes) becomes Gecko's;
  //    clearing history also removes it, so it cannot come back.
  {
    QTemporaryDir legacyDir;
    assert(legacyDir.isValid());
    const QString iniPath = QDir(legacyDir.path()).filePath(QStringLiteral("browser-preferences.ini"));
    const QUrl legacyBookmark(QStringLiteral("https://legacy-bookmark.org/"));
    {
      QSettings legacySettings(iniPath, QSettings::IniFormat);
      legacySettings.setValue(QStringLiteral("bookmarks/urls"), QStringList{legacyBookmark.toString()});
      QJsonArray legacySites{
        QJsonObject{
          {QStringLiteral("url"), QStringLiteral("https://legacy-site.com/")},
          {QStringLiteral("title"), QStringLiteral("Legacy Site")},
          {QStringLiteral("visitCount"), 10},
          {QStringLiteral("lastVisited"), QString::number(QDateTime::currentSecsSinceEpoch())},
          {QStringLiteral("score"), 100.0}
        }
      };
      legacySettings.setValue(QStringLiteral("history/frequentSites"),
                              QJsonDocument(legacySites).toJson(QJsonDocument::Compact));
      legacySettings.setValue(QStringLiteral("newtab/hiddenFrequentSites"),
                              QStringList{QStringLiteral("hidden-legacy.com")});
      legacySettings.sync();
    }

    BrowserProfileService migratedService(legacyDir.path(), nullptr, nullptr, false, nullptr);
    assert(migratedService.isBookmarked(legacyBookmark));
    assert(migratedService.quickAccess(gecko).contains(legacyBookmark));
    assert(containsFrequentHost(migratedService.frequentSites(10, gecko), QStringLiteral("legacy-site.com")));
    assert(migratedService.hiddenFrequentSites(gecko).contains(QStringLiteral("hidden-legacy.com")));
    migratedService.clearHistory();
    assert(!containsFrequentHost(migratedService.frequentSites(10, gecko), QStringLiteral("legacy-site.com")));
  }

  // 6. Shortcut geometry and rendering hooks.
  {
    const QString html = newTabHtml(QStringLiteral("Google"));
    assert(html.contains(QStringLiteral(".shortcut-wrap{position:relative;width:112px;min-width:112px;flex:0 0 112px;"
                                       "transition:transform 210ms cubic-bezier(.2,.9,.3,1)}")));
    assert(html.contains(QStringLiteral(".shortcut{display:flex;flex-direction:column;align-items:center;justify-content:flex-start;box-sizing:border-box;text-decoration:none;font:inherit;width:112px;height:112px;border:0;border-radius:4px")));
    assert(html.contains(QStringLiteral(".shortcut-icon{display:flex;align-items:center;justify-content:center;width:48px;height:48px;min-width:48px;min-height:48px;margin:0 auto 16px;border-radius:50%")));
    assert(html.contains(QStringLiteral("window.renderFrequentSites=renderFrequentSites;")));
    assert(html.contains(QStringLiteral("window.applyFrequentConfig=applyFrequentConfig;")));
    assert(html.contains(QStringLiteral("window.render=render;")));
  }
}

void testCustomShortcuts(bool runtime) {
  using namespace dalinira::engine;
  namespace shortcuts = dalinira::newtab::shortcuts;
  QTemporaryDir directory;
  assert(directory.isValid());
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
  QCoreApplication::setOrganizationName(QStringLiteral("DaliNiraShortcutTest"));
  QCoreApplication::setApplicationName(QStringLiteral("Shortcuts"));
  for (const auto engine : {EngineType::Gecko}) {
    EngineBackend::setSelectedEngineType(engine);
    assert(shortcuts::load().isEmpty());
    assert(!shortcuts::add({}, QStringLiteral("https://example.com")));
    assert(!shortcuts::add(QStringLiteral("Bad"), QStringLiteral("javascript:alert(1)")));
    assert(!shortcuts::add(QStringLiteral("Bad"), QStringLiteral("file:///etc/passwd")));
    assert(!shortcuts::add(QStringLiteral("Bad"), QStringLiteral("https://user:secret@example.com")));
    assert(shortcuts::add(QStringLiteral("Example"), QStringLiteral("example.com")));
    assert(shortcuts::source() == QStringLiteral("custom"));
    assert(shortcuts::load().first().toObject().value(QStringLiteral("name")) == QStringLiteral("Example"));
    assert(!shortcuts::add(QStringLiteral("Duplicate"), QStringLiteral("https://example.com")));
    assert(shortcuts::edit(QStringLiteral("https://example.com"), QStringLiteral("Updated"), QStringLiteral("https://updated.example")));
    assert(!shortcuts::edit(QStringLiteral("https://missing.example"), QStringLiteral("Missing"), QStringLiteral("https://other.example")));
    assert(shortcuts::edit(QStringLiteral("https://updated.example"), QStringLiteral("Example"), QStringLiteral("https://example.com")));
    QSettings reopened;
    const auto persisted = QJsonDocument::fromJson(reopened.value(dalinira::ui_profile::scopedKey(QStringLiteral("browser/customShortcuts"))).toByteArray()).array();
    assert(persisted.size() == 1);
    assert(shortcuts::add(QStringLiteral("</script><script>window.shortcutInjected=true</script>"), QStringLiteral("https://safe.example")));
    assert(shortcuts::add(QStringLiteral("__BACKGROUND_SOURCE_DEFAULT__"), QStringLiteral("https://literal.example")));
    const QString html = newTabHtml(QStringLiteral("Google"));
    assert(html.contains(QStringLiteral("\"name\":\"__BACKGROUND_SOURCE_DEFAULT__\"")));
    assert(!html.contains(QStringLiteral("</script><script>window.shortcutInjected")));
    shortcuts::remove(QUrl(QStringLiteral("https://example.com")));
    assert(shortcuts::load().size() == 2);
    for (int i = 2; i < shortcuts::limit; ++i)
      assert(shortcuts::add(QStringLiteral("Site %1").arg(i), QStringLiteral("https://site%1.example").arg(i)));
    assert(!shortcuts::add(QStringLiteral("Overflow"), QStringLiteral("https://overflow.example")));
    dalinira::ui_profile::removeVisualValue(QStringLiteral("browser/customShortcuts"));
    dalinira::ui_profile::removeVisualValue(QStringLiteral("browser/topSitesSource"));
  }
  if (!runtime) return;
  QImage fixtureImage(32, 32, QImage::Format_ARGB32);fixtureImage.fill(Qt::green);
  QByteArray fixturePng;QBuffer fixtureBuffer(&fixturePng);fixtureBuffer.open(QIODevice::WriteOnly);assert(fixtureImage.save(&fixtureBuffer, "PNG"));
  QTcpServer iconServer;assert(iconServer.listen(QHostAddress::LocalHost));
  int faviconRequests = 0;
  QObject::connect(&iconServer, &QTcpServer::newConnection, &iconServer, [&] {
    while (auto *socket = iconServer.nextPendingConnection()) {
      QObject::connect(socket, &QTcpSocket::readyRead, socket, [&,socket] {
        const QByteArray request = socket->readAll();if(request.isEmpty())return;
        assert(request.startsWith("GET /favicon.ico "));assert(!request.toLower().contains("referer:"));++faviconRequests;
        socket->write("HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: " + QByteArray::number(fixturePng.size()) + "\r\nConnection: close\r\n\r\n" + fixturePng);socket->disconnectFromHost();
      });
      QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }
  });
  const QString fixtureUrl = QStringLiteral("http://127.0.0.1:%1/").arg(iconServer.serverPort());
  BrowserProfileService iconProfile(directory.path()+QStringLiteral("/icons"), nullptr);
  retainNewTabFaviconProfile(&iconProfile);
  assert(shortcuts::add(QStringLiteral("My example"), fixtureUrl));
  QEventLoop fetchLoop;
  bool fetched = false;
  requestNewTabShortcutFavicon(&iconProfile, QUrl(fixtureUrl), &iconServer, [&] {
    fetched = true;
    fetchLoop.quit();
  });
  QTimer::singleShot(6000, &fetchLoop, &QEventLoop::quit);
  fetchLoop.exec();
  assert(fetched);
  assert(faviconRequests > 0);
  assert(!cachedNewTabFavicon(&iconProfile, QUrl(fixtureUrl)).isNull());
  const QString iconUrlString = newTabFaviconUrl(&iconProfile, QUrl(fixtureUrl));
  QUrl resolvedShortcutPage;
  assert(authorizeNewTabFaviconUrl(&iconProfile, QUrl(iconUrlString), &resolvedShortcutPage));
  assert(resolvedShortcutPage == QUrl(fixtureUrl));
  releaseNewTabFaviconProfile(&iconProfile);
  std::cout << "Custom shortcut storage and UI tests passed" << std::endl;
}

int main(int argc, char *argv[]) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QApplication app(argc, argv);

  if (app.arguments().contains(QStringLiteral("--newtab-shortcuts")) || app.arguments().contains(QStringLiteral("--newtab-shortcuts-storage"))) {
    testCustomShortcuts(app.arguments().contains(QStringLiteral("--newtab-shortcuts")));
    return 0;
  }
  testSuggestionRemoval();
  if (app.arguments().contains(QStringLiteral("--suggestion-removal"))) return 0;
  std::cerr << "Running testHistoryTitleAndTypedEvidence" << std::endl;
  testHistoryTitleAndTypedEvidence();
  std::cerr << "Running testBackwardCompatibleTypedCount" << std::endl;
  testBackwardCompatibleTypedCount();
  std::cerr << "Running testSearchHistoryPersistenceAndClearing" << std::endl;
  testSearchHistoryPersistenceAndClearing();
  std::cerr << "Running testAntiPoisoningConfidence" << std::endl;
  testAntiPoisoningConfidence();
  std::cerr << "Running testNewTabDataAndScriptSafety" << std::endl;
  testNewTabDataAndScriptSafety();
  std::cerr << "Running testPlaceholdersAndCachedFavicon" << std::endl;
  testPlaceholdersAndCachedFavicon();
  std::cerr << "Running testPrivacyAndContentSettingsPolicies" << std::endl;
  testPrivacyAndContentSettingsPolicies();
  std::cerr << "Running testPhase2_2C_NewTabCardHidingOnSearchFocus" << std::endl;
  testNewTabTemplateKeepsScriptPlaceholders();
  testPhase2_2C_NewTabCardHidingOnSearchFocus();
  std::cerr << "Running testFrequentSitesAlgorithmAndEligibility" << std::endl;
  testFrequentSitesAlgorithmAndEligibility();
  std::cerr << "Running testFrequentSitesPersistentSuppression" << std::endl;
  testFrequentSitesPersistentSuppression();
  std::cerr << "Running testFrequentSitesEngineIsolationAndQuickAccess" << std::endl;
  testFrequentSitesEngineIsolationAndQuickAccess();

  std::cout << "Smart Omnibox Phase 2.1 and Phase 2.2C tests passed" << std::endl;
  return 0;
}
