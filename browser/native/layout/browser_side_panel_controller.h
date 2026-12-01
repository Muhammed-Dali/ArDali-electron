#pragma once

#include <QObject>
#include <QPointer>
#include <QVector>
#include <functional>
#include "browser_layout.h"
#include "browser_side_panel.h"
#include "engine/engine_view.h"

namespace dalinira::layout {
class BrowserLayoutController;

// The window publishes snapshots; this controller projects them into the panel.
// It neither owns tabs nor selects/navigates them, and never presents Gecko.
class BrowserSidePanelController : public QObject {
  Q_OBJECT
 public:
  struct TabState {
    SidePanelTabInfo info;
    QPointer<engine::EngineView> view;
    QUrl quickAccessUrl;
  };
  struct PageState {
    quint64 tabId = 0;
    QPointer<engine::EngineView> view;
    bool newTab = false;
    bool loading = false;
  };
  using BackgroundPath = std::function<QString()>;

  BrowserSidePanelController(BrowserSidePanel *panel, BrowserLayoutController *layout,
                             BackgroundPath backgroundPath = {}, QObject *parent = nullptr);
  static BrowserLayoutMode initialLayoutMode();
  static BrowserLayoutMode preferredDockedMode();
  void applyLayoutMode(BrowserLayoutMode mode, bool animated);
  void setTabs(const QVector<TabState> &tabs, int activeIndex);
  void setTabs(const QVector<TabState> &tabs, int activeIndex, const QVector<SidePanelQuickAccessItem> &items);
  void setQuickAccessIcon(const QUrl &url, const QIcon &icon);
  void setActivePage(const PageState &page);
  void refreshBackdrop();

 private:
  void updateBackdrop();
  void updateTabProjection();
  bool canShowBackdrop() const;
  QPointer<BrowserSidePanel> panel_;
  QPointer<BrowserLayoutController> layout_;
  BackgroundPath backgroundPath_;
  PageState page_;
  quint64 pageRevision_ = 0;
  bool backdropQueued_ = false;
  QVector<TabState> tabs_;
  QVector<SidePanelQuickAccessItem> quickAccess_;
  int activeIndex_ = -1;
};
}  // namespace dalinira::layout
