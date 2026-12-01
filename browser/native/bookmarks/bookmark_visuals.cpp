#include "bookmark_visuals.h"
#include "core/browser_profile_service.h"
#include "newtab/new_tab_scheme.h"
#include <QAbstractButton>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QMenu>
#include <QPainter>
#include <QPalette>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTreeWidget>

namespace {
class NavigationStyle final : public QProxyStyle {
 public:
  NavigationStyle() : QProxyStyle(QStyleFactory::create(QStringLiteral("Fusion"))) {}
  void drawPrimitive(PrimitiveElement element, const QStyleOption *option,
                     QPainter *painter, const QWidget *widget) const override {
    if (element != PE_IndicatorBranch) return QProxyStyle::drawPrimitive(element, option, painter, widget);
    if (!(option->state & State_Children)) return;
    const auto id = option->state & State_Open ? BrowserIcon::ChevronDown : BrowserIcon::ChevronRight;
    const QRect bounds(option->rect.center() - QPoint(6, 6), QSize(12, 12));
    BookmarkVisuals::icon(id).paint(painter, bounds, Qt::AlignCenter, option->state & State_MouseOver ? QIcon::Active : QIcon::Normal);
  }
};
}
QIcon BookmarkVisuals::icon(BrowserIcon id) { return BrowserIcons::icon(id); }
QIcon BookmarkVisuals::folderIcon(const QString &path, bool expanded) {
  if (path == QLatin1String("toolbar")) return icon(BrowserIcon::BookmarksToolbar);
  if (path == QLatin1String("menu")) return icon(BrowserIcon::BookmarksMenu);
  if (path == QLatin1String("other")) return icon(BrowserIcon::BookmarksOther);
  return icon(expanded ? BrowserIcon::FolderOpen : BrowserIcon::Folder);
}
QIcon BookmarkVisuals::favicon(BrowserProfileService *profile, const QUrl &url) {
  const auto cached = cachedNewTabFavicon(profile, url);
  return cached.isNull() ? icon(BrowserIcon::Website) : cached;
}
void BookmarkVisuals::button(QAbstractButton *button, BrowserIcon id) {
  button->setIcon(icon(id)); button->setIconSize(QSize(iconSize, iconSize));
  button->setProperty("bookmarkIcon", int(id));
}
void BookmarkVisuals::menu(QMenu *menu) {
  const bool light = qobject_cast<QGuiApplication *>(QCoreApplication::instance()) &&
                     QGuiApplication::palette().color(QPalette::Window).lightness() >= 128;
  if (light) {
    menu->setStyleSheet(QStringLiteral(
      "QMenu{background:#ffffff;color:#17212b;border:1px solid #c7d1dc;border-radius:8px;padding:4px;}"
      "QMenu::item{min-height:24px;padding:3px 28px 3px 8px;margin:1px 2px;border-radius:4px;}"
      "QMenu::icon{padding-left:8px;} QMenu::item:selected{background:#e1efff;color:#0f5fa8;}"
      "QMenu::item:disabled{color:#8b99a8;} QMenu::separator{height:1px;background:#e1e6ec;margin:4px 8px;}"));
  } else {
    menu->setStyleSheet(QStringLiteral(
      "QMenu{background:#242832;color:#e8eef5;border:1px solid #424553;border-radius:8px;padding:4px;}"
      "QMenu::item{min-height:24px;padding:3px 28px 3px 8px;margin:1px 2px;border-radius:4px;}"
      "QMenu::icon{padding-left:8px;} QMenu::item:selected{background:#354860;color:#fff;}"
      "QMenu::item:disabled{color:#8793a3;} QMenu::separator{height:1px;background:#424553;margin:4px 8px;}"));
  }
}
void BookmarkVisuals::tree(QTreeWidget *tree) {
  auto *style = new NavigationStyle; style->setParent(tree); tree->setStyle(style);
  tree->setIconSize(QSize(iconSize, iconSize)); tree->setIndentation(20);
  tree->setMouseTracking(true); tree->setUniformRowHeights(true);
}
