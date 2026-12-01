#include "side_panel_bookmarks_widget.h"
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include <QGuiApplication>
#include <QLabel>
#include <QSet>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace dalinira::layout {
namespace {
constexpr int kUrlRole = Qt::UserRole + 1;
constexpr int kFolderRole = Qt::UserRole + 2;

void addNode(QTreeWidgetItem *parent, const SidePanelBookmarkNode &node) {
  auto *item = new QTreeWidgetItem(parent);
  item->setText(0, node.title);
  item->setIcon(0, node.icon);
  if (node.url.isValid()) {
    item->setData(0, kUrlRole, node.url);
    item->setToolTip(0, node.url.toDisplayString());
  } else {
    item->setData(0, kFolderRole, node.folder);
  }
  for (const auto &child : node.children) addNode(item, child);
}
void collectExpanded(QTreeWidgetItem *item, QSet<QString> &out) {
  if (!item->data(0, kFolderRole).isNull() && item->isExpanded()) out.insert(item->data(0, kFolderRole).toString());
  for (int i = 0; i < item->childCount(); ++i) collectExpanded(item->child(i), out);
}
void restoreExpanded(QTreeWidgetItem *item, const QSet<QString> &open, bool first) {
  const QString folder = item->data(0, kFolderRole).toString();
  if (!folder.isEmpty()) item->setExpanded(open.contains(folder) || (first && !folder.contains('/')));
  for (int i = 0; i < item->childCount(); ++i) restoreExpanded(item->child(i), open, false);
}
void setIcons(QTreeWidgetItem *item, const QUrl &url, const QString &host, const QIcon &icon) {
  const QUrl own = item->data(0, kUrlRole).toUrl();
  if (own.isValid() && own.host().toLower() == host) item->setIcon(0, icon);
  for (int i = 0; i < item->childCount(); ++i) setIcons(item->child(i), url, host, icon);
}
}  // namespace

SidePanelBookmarksWidget::SidePanelBookmarksWidget(QWidget *parent) : QWidget(parent) {
  setObjectName(QStringLiteral("sidePanelBookmarks"));
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 2, 0, 4);
  layout->setSpacing(3);
  heading_ = new QLabel(this);
  heading_->setContentsMargins(4, 4, 4, 2);
  layout->addWidget(heading_);
  tree_ = new QTreeWidget(this);
  tree_->setObjectName(QStringLiteral("sidePanelBookmarksTree"));
  tree_->setHeaderHidden(true);
  tree_->setFrameShape(QFrame::NoFrame);
  tree_->setIndentation(12);
  tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  tree_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  tree_->setMaximumHeight(220);
  layout->addWidget(tree_);
  connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item, int) {
    const QUrl url = item->data(0, kUrlRole).toUrl();
    if (url.isValid()) {
      emit activated(url, QGuiApplication::keyboardModifiers() & (Qt::ControlModifier | Qt::MetaModifier));
    } else {
      item->setExpanded(!item->isExpanded());
    }
  });
  const auto translate = [this] {
    heading_->setText(dalinira::i18n::I18n::text(QStringLiteral("settings.category.bookmarks")));
    setAccessibleName(heading_->text());
  };
  connect(&dalinira::i18n::LanguageManager::instance(), &dalinira::i18n::LanguageManager::languageChanged, this, translate);
  translate();
  hide();
}

void SidePanelBookmarksWidget::setRoots(const QVector<SidePanelBookmarkNode> &roots) {
  QSet<QString> open;
  for (int i = 0; i < tree_->topLevelItemCount(); ++i) collectExpanded(tree_->topLevelItem(i), open);
  const bool hadItems = tree_->topLevelItemCount() > 0;
  tree_->clear();
  for (const auto &root : roots) {
    auto *item = new QTreeWidgetItem(tree_);
    item->setText(0, root.title);
    item->setIcon(0, root.icon);
    item->setData(0, kFolderRole, root.folder);
    for (const auto &child : root.children) addNode(item, child);
  }
  for (int i = 0; i < tree_->topLevelItemCount(); ++i)
    restoreExpanded(tree_->topLevelItem(i), open, !hadItems && i == 0);
  setVisible(!roots.isEmpty());
}

void SidePanelBookmarksWidget::setIconForHost(const QUrl &url, const QIcon &icon) {
  if (icon.isNull() || !url.isValid()) return;
  for (int i = 0; i < tree_->topLevelItemCount(); ++i) setIcons(tree_->topLevelItem(i), url, url.host().toLower(), icon);
}
}  // namespace dalinira::layout
