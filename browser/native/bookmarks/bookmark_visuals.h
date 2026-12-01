#pragma once
#include "core/browser_icons.h"
#include <QString>
class QAbstractButton;
class QMenu;
class QTreeWidget;
class BrowserProfileService;
class QUrl;
namespace BookmarkVisuals {
inline constexpr int iconSize = 16;
inline constexpr int rowHeight = 28;
QIcon icon(BrowserIcon id);
QIcon folderIcon(const QString &path, bool expanded = false);
QIcon favicon(BrowserProfileService *profile, const QUrl &url);
void button(QAbstractButton *button, BrowserIcon id);
void menu(QMenu *menu);
void tree(QTreeWidget *tree);
}
