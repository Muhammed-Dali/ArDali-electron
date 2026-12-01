#pragma once
#include <QIcon>
#include <QUrl>
#include <QVector>
#include <QWidget>
class QLabel;
class QTreeWidget;
class QTreeWidgetItem;
namespace dalinira::layout {

// One row of the sidebar bookmarks tree: a folder (children) or a page (url).
struct SidePanelBookmarkNode {
  QString title;
  QString folder;  // folder path (toolbar, toolbar/News, menu, ...) for folder rows
  QUrl url;        // valid for page rows
  QIcon icon;
  QVector<SidePanelBookmarkNode> children;
};

// Sidebar view of the saved bookmarks (Toolbar, Menu, Other), independent of
// the bookmarks bar visibility setting. Quick Access is a separate widget.
class SidePanelBookmarksWidget : public QWidget {
  Q_OBJECT
 public:
  explicit SidePanelBookmarksWidget(QWidget *parent = nullptr);
  void setRoots(const QVector<SidePanelBookmarkNode> &roots);
  void setIconForHost(const QUrl &url, const QIcon &icon);
 signals:
  void activated(const QUrl &url, bool newTab);
 private:
  QLabel *heading_ = nullptr;
  QTreeWidget *tree_ = nullptr;
};
}  // namespace dalinira::layout
