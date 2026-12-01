#include "browser_window.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "engine/engine_view.h"
#include "layout/browser_side_panel_controller.h"
#include <QSet>

namespace {
QString shortcutKey(const QUrl &url) {
  return url.toString(QUrl::FullyEncoded);
}
bool sameDocument(const QUrl &left, const QUrl &right) {
  QUrl a = left.adjusted(QUrl::NormalizePathSegments);
  QUrl b = right.adjusted(QUrl::NormalizePathSegments);
  if (a.path().isEmpty()) a.setPath(QStringLiteral("/"));
  if (b.path().isEmpty()) b.setPath(QStringLiteral("/"));
  return a == b;
}
}

QVector<dalinira::layout::SidePanelQuickAccessItem> BrowserWindow::refreshSidePanelQuickAccess() {
  QVector<dalinira::layout::SidePanelQuickAccessItem> rows;
  const auto saved = services_.profileService
      ? services_.profileService->quickAccessItems(currentEngineScope())
      : QList<BrowserProfileService::QuickAccessItem>{};
  QHash<QString, QUrl> savedUrls;
  for (const auto &item : saved) savedUrls.insert(shortcutKey(item.url), item.url);
  QSet<QString> bound;
  // One live owner per saved site in this window, independent of its current
  // navigation URL. Removing a shortcut releases its tab back to Open Tabs.
  for (auto &tab : tabs_) {
    if (tab.quickAccessUrl.isEmpty()) continue;
    const QString key = shortcutKey(tab.quickAccessUrl);
    if (!savedUrls.contains(key) || bound.contains(key)) tab.quickAccessUrl = QUrl{};
    else { tab.quickAccessUrl = savedUrls.value(key); bound.insert(key); }
  }
  const int active = tabStrip_ ? tabStrip_->currentIndex() : -1;
  for (const auto &item : saved) {
    const QString key = shortcutKey(item.url);
    // Converting the normal layout (or pinning an already-open website)
    // adopts its existing page instead of loading a duplicate browser tab.
    if (navigationInSidePanel() && !bound.contains(key)) {
      int match = -1;
      for (int i = 0; i < tabs_.size(); ++i) {
        const auto &tab = tabs_[i];
        if (tab.isInternal || tab.isTransferProxy || !tab.quickAccessUrl.isEmpty() || !sameDocument(tabActionUrl(i), item.url)) continue;
        if (match < 0 || i == active) match = i;
        if (i == active) break;
      }
      if (match >= 0) { tabs_[match].quickAccessUrl = item.url; bound.insert(key); }
    }
    rows.append({item.url, item.title.isEmpty() ? item.url.host() : item.title, bookmarkFavicon(item.url)});
  }
  return rows;
}

void BrowserWindow::activateQuickAccessSite(const QUrl &url) {
  if (!services_.profileService) return;
  QUrl savedUrl;
  for (const auto &item : services_.profileService->quickAccessItems(currentEngineScope()))
    if (shortcutKey(item.url) == shortcutKey(url)) { savedUrl = item.url; break; }
  if (savedUrl.isEmpty()) return;  // The shortcut may have been removed meanwhile.
  refreshSidePanelQuickAccess();
  for (int i = 0; i < tabs_.size(); ++i) {
    if (tabs_[i].quickAccessUrl == savedUrl) { switchTab(i); return; }
  }
  const int index = addNewTab(savedUrl);
  if (index >= 0 && index < tabs_.size()) tabs_[index].quickAccessUrl = savedUrl;
  updateSidePanelTabs();
  updateBookmarkButtonState();
}

QUrl BrowserWindow::currentQuickAccessSite() const {
  const int index = tabStrip_ ? tabStrip_->currentIndex() : -1;
  return navigationInSidePanel() && index >= 0 && index < tabs_.size() ? tabs_[index].quickAccessUrl : QUrl{};
}
