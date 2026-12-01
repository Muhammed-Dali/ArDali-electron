#include "bookmarks_library.h"
#include "bookmark_editor.h"
#include "bookmark_visuals.h"
#include <QToolBar>
#include <QToolButton>
#include <QMenu>
#include <QTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include "downloads/download_ui_model.h"
#include "downloads/download_desktop_actions.h"
#include "newtab/new_tab_scheme.h"
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QDir>
#include <QSaveFile>
#include "core/browser_profile_service.h"
#include "core/browser_icons.h"
#include "i18n/i18n.h"
#include <QCloseEvent>
#include <QCoreApplication>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPalette>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <algorithm>
using dalinira::i18n::I18n;
namespace {
QString t(const char *key) { return I18n::text(QString::fromLatin1(key)); }
QTreeWidgetItem *node(QTreeWidgetItem *parent, const QString &label, const QString &key) {
  auto *item = new QTreeWidgetItem(parent, {label});
  item->setData(0, Qt::UserRole, key); item->setIcon(0, BookmarkVisuals::icon(BrowserIcon::Folder)); return item;
}
}

BookmarksLibrary::BookmarksLibrary(BrowserProfileService *profile, QWidget *parent, MediaDownloadService *media)
    : QMainWindow(parent, Qt::Window), profile_(profile) {
  downloads_ = new DownloadUiModel(profile, media, this);
  setObjectName(QStringLiteral("bookmarksLibrary")); setAttribute(Qt::WA_DeleteOnClose);
  setWindowTitle(t("library.title")); resize(1080, 740); setMinimumSize(720, 480);
  refreshAppearance();
  auto *root = new QWidget(this); root->setObjectName(QStringLiteral("libraryRoot")); setCentralWidget(root);
  auto *layout = new QVBoxLayout(root); layout->setContentsMargins(16, 16, 16, 16); layout->setSpacing(12);
  auto *top = new QHBoxLayout;
  auto *heading = new QLabel(t("library.title"), root); auto font = heading->font(); font.setPointSize(18); heading->setFont(font);
  top->addWidget(heading); top->addStretch();
  search_ = new QLineEdit(root); search_->setObjectName(QStringLiteral("librarySearch")); search_->setPlaceholderText(t("library.search")); search_->setClearButtonEnabled(true); search_->setMinimumWidth(240);
  auto *searchAction = search_->addAction(BookmarkVisuals::icon(BrowserIcon::Search), QLineEdit::LeadingPosition);
  searchAction->setToolTip(t("library.search"));
  connect(searchAction, &QAction::triggered, search_, [this] { search_->setFocus(); search_->selectAll(); });
  top->addWidget(search_);
  layout->addLayout(top);
  auto *toolbar = new QToolBar(root); toolbar->setObjectName(QStringLiteral("libraryToolbar")); toolbar->setMovable(false);
  toolbar->setIconSize(QSize(16,16)); toolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  layout->addWidget(toolbar);

  auto *importButton = new QPushButton(t("menu.import_bookmarks"), root); importButton->setObjectName(QStringLiteral("libraryImport")); toolbar->addWidget(importButton); BookmarkVisuals::button(importButton, BrowserIcon::BookmarksImport);
  auto *exportButton = new QPushButton(t("menu.export_bookmarks"), root); exportButton->setObjectName(QStringLiteral("libraryExport")); toolbar->addWidget(exportButton); BookmarkVisuals::button(exportButton, BrowserIcon::BookmarksExport);
  const auto safeFilter = [](const QString &localized, const QString &fallback) {
    return (localized.contains(QLatin1Char('(')) && localized.contains(QLatin1String("*."))) ? localized : fallback;
  };
  connect(importButton, &QPushButton::clicked, this, [this, safeFilter] {
    QFileDialog dialog(this, t("bookmarks.import_title")); dialog.setOption(QFileDialog::DontUseNativeDialog);
    dialog.setFileMode(QFileDialog::ExistingFile);
    dialog.setNameFilter(safeFilter(t("settings.bookmarks.html_filter"), QStringLiteral("HTML (*.html *.htm)")));
    if (dialog.exec() == QDialog::Accepted) importFromFile(dialog.selectedFiles().value(0));
  });
  connect(exportButton, &QPushButton::clicked, this, [this, safeFilter] {
    QFileDialog dialog(this, t("bookmarks.export_title")); dialog.setOption(QFileDialog::DontUseNativeDialog);
    dialog.setAcceptMode(QFileDialog::AcceptSave); dialog.setDefaultSuffix(QStringLiteral("html"));
    dialog.setNameFilter(safeFilter(t("settings.bookmarks.html_filter"), QStringLiteral("HTML (*.html *.htm)")));
    dialog.selectFile(QStringLiteral("bookmarks.html"));
    if (dialog.exec() == QDialog::Accepted) exportToFile(dialog.selectedFiles().value(0));
  });
  auto *backup = new QPushButton(t("library.backup"), root); backup->setObjectName(QStringLiteral("libraryBackup"));
  BookmarkVisuals::button(backup, BrowserIcon::BookmarksBackup); toolbar->addWidget(backup);
  connect(backup, &QPushButton::clicked, this, [this, safeFilter] {
    QFileDialog dialog(this, t("library.backup")); dialog.setOption(QFileDialog::DontUseNativeDialog);
    dialog.setAcceptMode(QFileDialog::AcceptSave); dialog.setDefaultSuffix(QStringLiteral("json"));
    dialog.setNameFilter(safeFilter(t("library.backup_filter"), QStringLiteral("JSON (*.json)")));
    dialog.selectFile(QStringLiteral("bookmarks-backup.json"));
    if (dialog.exec() == QDialog::Accepted) backupToFile(dialog.selectedFiles().value(0));
  });
  auto *organize = new QToolButton(toolbar); organize->setObjectName(QStringLiteral("libraryOrganize"));
  organize->setText(t("library.organize")); BookmarkVisuals::button(organize, BrowserIcon::BookmarksOrganize);
  organize->setProperty("bookmarkPopup", true); organize->setToolButtonStyle(Qt::ToolButtonTextBesideIcon); organize->setPopupMode(QToolButton::InstantPopup);
  auto *organizeMenu = new QMenu(organize); BookmarkVisuals::menu(organizeMenu); organize->setMenu(organizeMenu); toolbar->addWidget(organize);
  auto *views = new QToolButton(toolbar); views->setObjectName(QStringLiteral("libraryViews")); views->setText(t("library.views"));
  BookmarkVisuals::button(views, BrowserIcon::Cards); views->setToolButtonStyle(Qt::ToolButtonTextBesideIcon); views->setProperty("bookmarkPopup", true); views->setPopupMode(QToolButton::InstantPopup);
  auto *viewsMenu = new QMenu(views); BookmarkVisuals::menu(viewsMenu); views->setMenu(viewsMenu); toolbar->addWidget(views);
  splitter_ = new QSplitter(root); splitter_->setObjectName(QStringLiteral("librarySplitter")); splitter_->setChildrenCollapsible(false);
  tree_ = new QTreeWidget(splitter_); tree_->setObjectName(QStringLiteral("libraryTree")); tree_->setHeaderHidden(true); tree_->setMinimumWidth(170);
  BookmarkVisuals::tree(tree_);
  detailsSplitter_ = new QSplitter(Qt::Vertical, splitter_); detailsSplitter_->setObjectName(QStringLiteral("libraryDetailsSplitter")); detailsSplitter_->setChildrenCollapsible(false);
  items_ = new QTreeWidget(detailsSplitter_); items_->setObjectName(QStringLiteral("libraryItems")); items_->setRootIsDecorated(false);
  items_->setHeaderLabels({t("library.name"), t("library.url"), t("library.tags"), t("library.added")});
  items_->setIconSize(QSize(16,16)); items_->setMouseTracking(true); items_->setUniformRowHeights(true);
  items_->header()->setSectionResizeMode(QHeaderView::Interactive); items_->setColumnWidth(0, 220); items_->setColumnWidth(1, 270); items_->setColumnWidth(2, 160);
  items_->setSortingEnabled(true); items_->sortItems(0, Qt::AscendingOrder);
  editor_ = new BookmarkEditor(profile_, detailsSplitter_); editor_->hide();
  splitter_->setStretchFactor(0, 0); splitter_->setStretchFactor(1, 1); splitter_->setSizes({240, 800}); detailsSplitter_->setSizes({420, 240});
  layout->addWidget(splitter_, 1);
  auto *actions = new QHBoxLayout;
  auto button = [&](const char *key, const char *name) { auto *b = new QPushButton(t(key), root); b->setObjectName(QString::fromLatin1(name)); actions->addWidget(b); return b; };
  newBookmark_ = button("library.new_bookmark", "libraryNewBookmark");
  newFolder_ = button("library.new_folder", "libraryNewFolder");
  renameFolder_ = button("library.rename_short", "libraryRenameFolder");
  removeFolder_ = button("library.remove_folder_short", "libraryRemoveFolder");
  actions->addStretch();
  downloadAction_ = button("library.pause", "libraryDownloadAction");
  downloadCancel_ = button("library.cancel", "libraryDownloadCancel");
  reveal_ = button("library.reveal", "libraryReveal");
  open_ = button("library.open", "libraryOpen"); remove_ = button("library.remove", "libraryRemove"); layout->addLayout(actions);
  BookmarkVisuals::button(newBookmark_, BrowserIcon::BookmarkAdd);
  BookmarkVisuals::button(newFolder_, BrowserIcon::Folder);
  BookmarkVisuals::button(renameFolder_, BrowserIcon::BookmarkEdit);
  BookmarkVisuals::button(removeFolder_, BrowserIcon::Trash);
  BookmarkVisuals::button(remove_, BrowserIcon::Trash);
  BookmarkVisuals::button(open_, BrowserIcon::ArrowRight);
  BookmarkVisuals::button(reveal_, BrowserIcon::FolderOpen);
  BookmarkVisuals::button(downloadAction_, BrowserIcon::Play);
  BookmarkVisuals::button(downloadCancel_, BrowserIcon::Stop);
  for (auto *control : {newBookmark_, newFolder_, renameFolder_, removeFolder_, remove_}) {
    auto *action = organizeMenu->addAction(control->icon(), control->text()); action->setObjectName(control->objectName() + QStringLiteral("Action"));
    connect(action, &QAction::triggered, control, &QPushButton::click);
    connect(organizeMenu, &QMenu::aboutToShow, action, [action, control] { action->setEnabled(control->isEnabled() && control->isVisible()); });
  }
  for (int column : {1, 2, 3}) {
    auto *action = viewsMenu->addAction(BookmarkVisuals::icon(column == 2 ? BrowserIcon::Tags : column == 3 ? BrowserIcon::Clock : BrowserIcon::Website),
                                      column == 1 ? t("library.url") : column == 2 ? t("library.tags") : t("library.added"));
    action->setObjectName(QStringLiteral("libraryColumn%1").arg(column)); action->setCheckable(true);
    connect(viewsMenu, &QMenu::aboutToShow, action, [this, action, column] {
      action->setText(items_->headerItem()->text(column)); action->setChecked(!items_->isColumnHidden(column));
      const auto kind = column == 1 ? (section_ == "downloads" ? BrowserIcon::FolderOpen : BrowserIcon::Website)
                        : column == 3 || section_ == "history" ? BrowserIcon::Clock
                        : section_ == "downloads" ? BrowserIcon::Download : BrowserIcon::Tags;
      action->setIcon(BookmarkVisuals::icon(kind));
      action->setEnabled(column != 3 || (section_ != "history" && section_ != "downloads"));
    });
    connect(action, &QAction::triggered, this, [this, column](bool visible) { items_->setColumnHidden(column, !visible); });
  }
  viewsMenu->addSeparator();
  auto *sort = viewsMenu->addAction(BookmarkVisuals::icon(BrowserIcon::BookmarksOrganize), t("library.sort_name"));
  sort->setObjectName(QStringLiteral("librarySortName"));
  connect(sort, &QAction::triggered, this, [this] { items_->setSortingEnabled(true); items_->sortItems(0, Qt::AscendingOrder); });
  connect(tree_, &QTreeWidget::itemExpanded, this, [](QTreeWidgetItem *item) {
    const auto key = item->data(0, Qt::UserRole).toString(); if (key.startsWith("folder:")) item->setIcon(0, BookmarkVisuals::folderIcon(key.mid(7), true));
  });
  connect(tree_, &QTreeWidget::itemCollapsed, this, [](QTreeWidgetItem *item) {
    const auto key = item->data(0, Qt::UserRole).toString(); if (key.startsWith("folder:")) item->setIcon(0, BookmarkVisuals::folderIcon(key.mid(7)));
  });
  status_ = new QLabel(root); status_->setObjectName(QStringLiteral("libraryStatus")); status_->setWordWrap(true); layout->addWidget(status_);
  connect(downloadAction_, &QPushButton::clicked, this, [this] {
    auto *row = items_->currentItem(); if (!row) return;
    const auto key = row->data(0, Qt::UserRole + 2).toString();
    const auto action = downloadAction_->property("downloadAction").toString();
    const bool ok = action == "pause" ? downloads_->pause(key) : action == "resume" ? downloads_->resume(key) : downloads_->retry(key);
    status_->setText(t(ok ? "library.action_done" : "library.action_failed"));
  });
  connect(downloadCancel_, &QPushButton::clicked, this, [this] {
    if (auto *row = items_->currentItem()) {
      const bool ok = downloads_->cancel(row->data(0, Qt::UserRole + 2).toString());
      status_->setText(t(ok ? "library.action_done" : "library.action_failed"));
    }
  });
  connect(reveal_, &QPushButton::clicked, this, [this] {
    if (auto *row = items_->currentItem()) {
      const bool ok = DownloadDesktopActions::revealInFolder(row->data(0, Qt::UserRole).toUrl().toLocalFile());
      status_->setText(t(ok ? "library.action_done" : "library.action_failed"));
    }
  });
  connect(profile_, &BrowserProfileService::historyChanged, this, [this] { if (section_ == "history") refreshItems(); });
  connect(downloads_, &DownloadUiModel::changed, this, [this] { if (section_ == "downloads") refreshItems(); });
  connect(search_, &QLineEdit::textChanged, this, &BookmarksLibrary::refreshItems);
  connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
    if (!item) return;
    section_ = item->data(0, Qt::UserRole).toString(); refreshItems();
  });
  connect(items_, &QTreeWidget::currentItemChanged, this, &BookmarksLibrary::selectItem);
  connect(items_, &QTreeWidget::itemActivated, this, [this] { openSelected(); });
  connect(open_, &QPushButton::clicked, this, &BookmarksLibrary::openSelected);
  connect(remove_, &QPushButton::clicked, this, &BookmarksLibrary::removeSelected);
  connect(newFolder_, &QPushButton::clicked, this, &BookmarksLibrary::createFolder);
  connect(renameFolder_, &QPushButton::clicked, this, &BookmarksLibrary::renameFolder);
  connect(removeFolder_, &QPushButton::clicked, this, &BookmarksLibrary::removeFolder);
  connect(newBookmark_, &QPushButton::clicked, this, [this] { openBookmarkEditor(profile_, {}, {}, currentFolder(), this); });
  connect(editor_, &BookmarkEditor::saved, this, [this](const QUrl &url) {
    for (int i = 0; i < items_->topLevelItemCount(); ++i)
      if (items_->topLevelItem(i)->data(0, Qt::UserRole).toUrl() == url) items_->setCurrentItem(items_->topLevelItem(i));
  });
  connect(profile_, &BrowserProfileService::bookmarksChanged, this, &BookmarksLibrary::rebuildTree);
  auto *find = new QShortcut(QKeySequence::Find, this); connect(find, &QShortcut::activated, search_, qOverload<>(&QWidget::setFocus));
  auto *removeShortcut = new QShortcut(QKeySequence::Delete, items_); removeShortcut->setContext(Qt::WidgetShortcut);
  connect(removeShortcut, &QShortcut::activated, this, &BookmarksLibrary::removeSelected);
  const QSettings settings; restoreGeometry(settings.value(QStringLiteral("bookmarks/libraryGeometry")).toByteArray());
  splitter_->restoreState(settings.value(QStringLiteral("bookmarks/librarySplitter")).toByteArray());
  detailsSplitter_->restoreState(settings.value(QStringLiteral("bookmarks/libraryDetailsSplitter")).toByteArray());
  items_->header()->restoreState(settings.value(QStringLiteral("bookmarks/libraryColumns")).toByteArray());
  rebuildTree();
}
void BookmarksLibrary::refreshAppearance() {
  const bool light = qobject_cast<QGuiApplication *>(QCoreApplication::instance()) &&
                     QGuiApplication::palette().color(QPalette::Window).lightness() >= 128;
  if (light) {
    setStyleSheet(QStringLiteral(
      "QMainWindow, QWidget#libraryRoot {background:#f7f9fc;color:#17212b;}"
      "QTreeWidget,QLineEdit,QComboBox {background:#ffffff;color:#17212b;border:1px solid #c7d1dc;border-radius:5px;padding:5px;}"
      "QTreeWidget::item {min-height:28px;padding:2px 4px;} QTreeWidget::item:hover {background:#edf2f7;} QTreeWidget::item:selected {background:#e1efff;color:#0f5fa8;}"
      "QPushButton {padding:7px 12px;border:1px solid #c2ceda;border-radius:6px;background:#e8eef5;color:#243343;}"
      "QPushButton:hover {background:#dce6f0;} QPushButton:disabled {color:#8b99a8;}"
      "QLabel {color:#17212b;} QHeaderView::section {background:#eef2f7;color:#243343;padding:7px;border:0;border-bottom:1px solid #d6dee8;}"
      "QToolButton[bookmarkPopup=\"true\"]{padding-right:20px;} QToolButton::menu-indicator{image:url(:/browser-icons/chevron-down.svg);subcontrol-origin:padding;subcontrol-position:right center;width:10px;height:10px;right:4px;}"
      "QSplitter::handle {background:#d6dee8;} QToolBar{background:transparent;border:0;spacing:4px;} QToolButton{padding:6px 10px;border:0;border-radius:5px;color:#243343;} QToolButton:hover{background:#e1e8f0;} QToolButton:pressed,QToolButton:checked{background:#d4e7fd;}"));
  } else {
    setStyleSheet(QStringLiteral(
      "QMainWindow, QWidget#libraryRoot {background:#1c1b22;color:#e8eef5;}"
      "QTreeWidget,QLineEdit,QComboBox {background:#242832;color:#e8eef5;border:1px solid #424553;border-radius:5px;padding:5px;}"
      "QTreeWidget::item {min-height:28px;padding:2px 4px;} QTreeWidget::item:hover {background:#2d3746;} QTreeWidget::item:selected {background:#354860;color:white;}"
      "QPushButton {padding:7px 12px;border:1px solid #515566;border-radius:6px;background:#2b303c;color:#eef3fa;}"
      "QPushButton:hover {background:#3a4b62;} QPushButton:disabled {color:#9398a3;}"
      "QLabel {color:#e8eef5;} QHeaderView::section {background:#2b303c;color:#e8eef5;padding:7px;border:0;}"
      "QToolButton[bookmarkPopup=\"true\"]{padding-right:20px;} QToolButton::menu-indicator{image:url(:/browser-icons/chevron-down.svg);subcontrol-origin:padding;subcontrol-position:right center;width:10px;height:10px;right:4px;}"
      "QSplitter::handle {background:#343744;} QToolBar{background:transparent;border:0;spacing:4px;} QToolButton{padding:6px 10px;border:0;border-radius:5px;color:#e8eef5;} QToolButton:hover{background:#354860;} QToolButton:pressed,QToolButton:checked{background:#405774;}"));
  }
  for (QMenu *menu : findChildren<QMenu *>()) {
    BookmarkVisuals::menu(menu);
  }
}

void BookmarksLibrary::closeEvent(QCloseEvent *event) {
  QSettings settings; settings.setValue(QStringLiteral("bookmarks/libraryGeometry"), saveGeometry());
  settings.setValue(QStringLiteral("bookmarks/librarySplitter"), splitter_->saveState());
  settings.setValue(QStringLiteral("bookmarks/libraryDetailsSplitter"), detailsSplitter_->saveState());
  settings.setValue(QStringLiteral("bookmarks/libraryColumns"), items_->header()->saveState());
  QMainWindow::closeEvent(event);
}
QString BookmarksLibrary::currentFolder() const { return section_.startsWith("folder:") ? section_.mid(7) : QStringLiteral("toolbar"); }
void BookmarksLibrary::rebuildTree() {
  QSignalBlocker block(tree_); tree_->clear();
  auto *root = tree_->invisibleRootItem();
  node(root, t("menu.history"), QStringLiteral("history"))->setIcon(0, BookmarkVisuals::icon(BrowserIcon::History));
  node(root, t("menu.downloads"), QStringLiteral("downloads"))->setIcon(0, BookmarkVisuals::icon(BrowserIcon::Download));
  node(root, t("library.recent"), QStringLiteral("recent"))->setIcon(0, BookmarkVisuals::icon(BrowserIcon::Clock));
  auto *tags = node(root, t("library.tag_collection"), QStringLiteral("tags"));
  tags->setIcon(0, BookmarkVisuals::icon(BrowserIcon::Tags));
  QSet<QString> allTags; for (const auto &item : profile_->bookmarkItems()) for (const auto &tag : item.tags) allTags.insert(tag);
  auto sortedTags = allTags.values(); sortedTags.sort();
  for (const auto &tag : sortedTags) node(tags, tag, QStringLiteral("tag:") + tag)->setIcon(0, BookmarkVisuals::icon(BrowserIcon::Tags));
  auto *bookmarks = node(root, t("library.all_bookmarks"), QStringLiteral("bookmarks"));
  bookmarks->setIcon(0, BookmarkVisuals::icon(BrowserIcon::BookmarksLibrary));
  QMap<QString, QTreeWidgetItem *> folders;
  auto orderedFolders = BrowserProfileService::bookmarkRoots();
  for (const auto &folder : profile_->bookmarkFolders()) if (!orderedFolders.contains(folder)) orderedFolders.append(folder);
  for (const auto &folder : orderedFolders) {
    const bool isRoot = BrowserProfileService::bookmarkRoots().contains(folder);
    auto *parent = isRoot ? bookmarks : folders.value(folder.section('/', 0, -2), bookmarks);
    folders[folder] = node(parent, isRoot ? BrowserProfileService::bookmarkFolderLabel(folder) : folder.section('/', -1), QStringLiteral("folder:") + folder);
    folders[folder]->setIcon(0, BookmarkVisuals::folderIcon(folder));
  }
  tree_->expandAll();
  // Tree signals are blocked during rebuild; synchronize the initial open
  // folder glyphs explicitly instead of waiting for the first user toggle.
  for (auto it = folders.cbegin(); it != folders.cend(); ++it)
    it.value()->setIcon(0, BookmarkVisuals::folderIcon(it.key(), it.value()->isExpanded()));
  QTreeWidgetItemIterator it(tree_); QTreeWidgetItem *selected = nullptr;
  while (*it) { if ((*it)->data(0, Qt::UserRole).toString() == section_) selected = *it; ++it; }
  if (!selected) { section_ = QStringLiteral("bookmarks"); selected = bookmarks; }
  tree_->setCurrentItem(selected); refreshItems();
}
void BookmarksLibrary::updateFavicon(const QUrl &url, const QIcon &icon) {
  if (icon.isNull() || url.host().isEmpty()) return;
  for (int i = 0; i < items_->topLevelItemCount(); ++i) {
    auto *row = items_->topLevelItem(i);
    if (row->data(0, Qt::UserRole).toUrl().host().compare(url.host(), Qt::CaseInsensitive) == 0) row->setIcon(0, icon);
  }
}
void BookmarksLibrary::selectSection(const QString &section) {
  section_ = section; rebuildTree();
}
void BookmarksLibrary::refreshItems() {
  const auto selected = items_->currentItem() ? items_->currentItem()->data(0, Qt::UserRole).toUrl() : QUrl{};
  const auto selectedKey = items_->currentItem() ? items_->currentItem()->data(0, Qt::UserRole + 2).toString() : QString{};
  QSignalBlocker block(items_); items_->clear();
  const auto query = search_->text().trimmed();
  const bool history = section_ == "history", downloads = section_ == "downloads";
  const bool bookmarksSection = !history && !downloads;
  newBookmark_->setVisible(bookmarksSection); newFolder_->setVisible(bookmarksSection);
  renameFolder_->setVisible(bookmarksSection); removeFolder_->setVisible(bookmarksSection);
  renameFolder_->setEnabled(section_.startsWith("folder:") && currentFolder().contains('/'));
  removeFolder_->setEnabled(renameFolder_->isEnabled());
  downloadAction_->hide(); downloadCancel_->hide(); reveal_->setVisible(downloads);
  items_->setHeaderLabels({t("library.name"), t("library.url"),
                           downloads ? t("library.state") : history ? t("library.visited") : t("library.tags"), t("library.added")});
  items_->setColumnHidden(3, history || downloads);
  items_->setSortingEnabled(section_ != "recent" && !downloads && !history);
  auto add = [&](const QStringList &text, const QUrl &url, const QIcon &icon, const QString &key = QString{}) {
    if (!query.isEmpty() && !text.join(' ').contains(query, Qt::CaseInsensitive)) return static_cast<QTreeWidgetItem *>(nullptr);
    auto *row = new QTreeWidgetItem(items_, text); row->setData(0, Qt::UserRole, url); row->setData(0, Qt::UserRole + 2, key); row->setIcon(0, icon);
    if ((!key.isEmpty() && key == selectedKey) || (key.isEmpty() && url == selected)) items_->setCurrentItem(row);
    return row;
  };
  if (history) {
    for (const auto &entry : profile_->searchHistory(query, 10000)) {
      const auto icon = cachedNewTabFavicon(profile_, entry.url);
      auto *row = add({entry.title, entry.url.toDisplayString(), entry.visitedAt.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))}, entry.url, icon.isNull() ? BookmarkVisuals::icon(BrowserIcon::History) : icon);
      if (row) row->setData(0, Qt::UserRole + 1, entry.visitedAt);
    }
  } else if (downloads) {
    for (const auto &entry : downloads_->items()) {
      auto *row = add({entry.title, entry.localPath, entry.statusText}, QUrl::fromLocalFile(entry.localPath), BookmarkVisuals::icon(BrowserIcon::Download), entry.key);
      if (row) { row->setData(0, Qt::UserRole + 3, int(entry.state)); row->setData(0, Qt::UserRole + 4, int(entry.source)); }
    }
  } else {
    const QString folder = section_.startsWith("folder:") ? currentFolder() : QString{};
    if (!folder.isEmpty() || (section_ == "bookmarks" && query.isEmpty())) {
      for (const auto &path : profile_->bookmarkFolders()) {
        if (folder.isEmpty() ? !BrowserProfileService::bookmarkRoots().contains(path) : (!path.startsWith(folder + '/') || path.count('/') != folder.count('/') + 1)) continue;
        auto *row = add({BrowserProfileService::bookmarkRoots().contains(path) ? BrowserProfileService::bookmarkFolderLabel(path) : path.section('/', -1), {}, {}, {}}, {}, BookmarkVisuals::folderIcon(path), QStringLiteral("folder:") + path);
        if (row) row->setData(0, Qt::UserRole + 5, path);
      }
    }
    auto bookmarks = profile_->bookmarkItems();
    if (section_ == "recent") std::stable_sort(bookmarks.begin(), bookmarks.end(), [](const auto &a, const auto &b) { return a.dateAdded > b.dateAdded; });
    for (const auto &item : bookmarks) {
      if (section_ == "bookmarks" && query.isEmpty()) continue;
      if (!folder.isEmpty() && item.folder != folder) continue;
      if (section_.startsWith("tag:") && !item.tags.contains(section_.mid(4))) continue;
      if (section_ == "tags" && item.tags.isEmpty()) continue;
      const auto icon = cachedNewTabFavicon(profile_, item.url);
      const auto host = item.url.host();
      if (icon.isNull() && !requestedFavicons_.contains(host)) {
        requestedFavicons_.insert(host);
        QTimer::singleShot(0, this, [this, url = item.url] { emit faviconRequested(url); });
      }

      add({item.title, item.url.toDisplayString(), item.tags.join(QStringLiteral(", ")), item.dateAdded.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"))}, item.url, icon.isNull() ? BookmarkVisuals::icon(BrowserIcon::Website) : icon);
    }
  }
  selectItem();
}
void BookmarksLibrary::selectItem() {
  auto *row = items_->currentItem(); const bool downloads = section_ == "downloads";
  const bool folder = row && !row->data(0, Qt::UserRole + 5).toString().isEmpty();
  open_->setEnabled(row && (!downloads || (row->data(0, Qt::UserRole + 3).toInt() == int(DownloadUiState::Completed) && QFileInfo::exists(row->data(0, Qt::UserRole).toUrl().toLocalFile()))));
  remove_->setEnabled(row && (!folder || row->data(0, Qt::UserRole + 5).toString().contains('/')) &&
      (!downloads || (row->data(0, Qt::UserRole + 4).toInt() != int(DownloadUiSource::NativeFallback) &&
       (row->data(0, Qt::UserRole + 3).toInt() == int(DownloadUiState::Completed) || row->data(0, Qt::UserRole + 3).toInt() == int(DownloadUiState::Failed) || row->data(0, Qt::UserRole + 3).toInt() == int(DownloadUiState::Cancelled)))));
  const bool editable = row && !folder && !downloads && section_ != "history";
  editor_->setVisible(editable);
  if (editable) editor_->setBookmark(row->data(0, Qt::UserRole).toUrl());
  downloadAction_->hide(); downloadCancel_->hide(); reveal_->setVisible(downloads);
  reveal_->setEnabled(downloads && row && QFileInfo(row->data(0, Qt::UserRole).toUrl().toLocalFile()).absoluteDir().exists());
  if (!downloads || !row) return;
  const auto state = DownloadUiState(row->data(0, Qt::UserRole + 3).toInt());
  const auto source = DownloadUiSource(row->data(0, Qt::UserRole + 4).toInt());
  QString action;
  if (source == DownloadUiSource::General && (state == DownloadUiState::Queued || state == DownloadUiState::Downloading)) action = QStringLiteral("pause");
  if (source == DownloadUiSource::General && state == DownloadUiState::Paused) action = QStringLiteral("resume");
  if (source != DownloadUiSource::NativeFallback && (state == DownloadUiState::Failed || state == DownloadUiState::Cancelled)) action = QStringLiteral("retry");
  downloadAction_->setVisible(!action.isEmpty()); downloadAction_->setText(action == "pause" ? t("library.pause") : action == "resume" ? t("library.resume") : t("library.retry")); downloadAction_->setProperty("downloadAction", action);
  BookmarkVisuals::button(downloadAction_, action == "pause" ? BrowserIcon::Pause : action == "resume" ? BrowserIcon::Play : BrowserIcon::Reload);
  downloadCancel_->setVisible(source != DownloadUiSource::NativeFallback && (state == DownloadUiState::Queued || state == DownloadUiState::Downloading || state == DownloadUiState::Paused || state == DownloadUiState::Processing));
}
void BookmarksLibrary::openSelected() {
  auto *row = items_->currentItem(); if (!row) return;
  const auto folder = row->data(0, Qt::UserRole + 5).toString();
  if (!folder.isEmpty()) { selectSection(QStringLiteral("folder:") + folder); return; }
  const auto url = row->data(0, Qt::UserRole).toUrl();
  if (section_ == "downloads") {
    if (!open_->isEnabled()) return;
    const bool ok = DownloadDesktopActions::openFile(url.toLocalFile()); status_->setText(t(ok ? "library.action_done" : "library.action_failed"));
  } else emit openUrlRequested(url);
}
void BookmarksLibrary::removeSelected() {
  auto *row = items_->currentItem(); if (!row || !remove_->isEnabled()) return;
  const auto folder = row->data(0, Qt::UserRole + 5).toString();
  if (!folder.isEmpty()) {
    if (QMessageBox::question(this, t("library.remove_folder"), t("library.confirm_remove_folder")) == QMessageBox::Yes) profile_->removeBookmarkFolder(folder);
  } else if (section_ == "history") profile_->removeHistoryEntry(row->data(0, Qt::UserRole).toUrl(), row->data(0, Qt::UserRole + 1).toDateTime());
  else if (section_ == "downloads") {
    const bool ok = downloads_->remove(row->data(0, Qt::UserRole + 2).toString()); status_->setText(t(ok ? "library.action_done" : "library.action_failed"));
  } else profile_->removeBookmark(row->data(0, Qt::UserRole).toUrl());
}
bool BookmarksLibrary::backupToFile(const QString &path) {
  QJsonArray items;
  for (const auto &item : profile_->bookmarkItems()) items.append(QJsonObject{
      {"title", item.title}, {"url", item.url.toString(QUrl::FullyEncoded)}, {"folder", item.folder},
      {"dateAdded", item.dateAdded.toUTC().toString(Qt::ISODate)}, {"tags", QJsonArray::fromStringList(item.tags)}});
  const auto bytes = QJsonDocument(QJsonObject{{"format", "DaliNira bookmarks"}, {"version", 1},
      {"folders", QJsonArray::fromStringList(profile_->bookmarkFolders())}, {"items", items}}).toJson();
  QSaveFile output(path);
  if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit()) {
    status_->setText(t("library.file_error")); return false;
  }
  status_->setText(t("library.action_done")); return true;
}
bool BookmarksLibrary::importFromFile(const QString &path) {
  QFile input(path);
  if (!input.open(QIODevice::ReadOnly)) { status_->setText(t("library.file_error")); return false; }
  const int count = profile_->importBookmarksFromHtml(QString::fromUtf8(input.readAll()));
  status_->setText(I18n::text(QStringLiteral("bookmarks.imported_count")).arg(count)); return true;
}
bool BookmarksLibrary::exportToFile(const QString &path) {
  QSaveFile output(path);
  const auto html = profile_->exportBookmarksToHtml().toUtf8();
  if (!output.open(QIODevice::WriteOnly) || output.write(html) != html.size() || !output.commit()) { status_->setText(t("library.file_error")); return false; }
  status_->setText(t("bookmarks.exported_success")); return true;
}
void BookmarksLibrary::createFolder() {
  bool ok = false;
  const auto name = QInputDialog::getText(this, t("library.new_folder"), t("library.name"), QLineEdit::Normal, {}, &ok).trimmed();
  if (!ok || name.isEmpty()) return;
  const auto path = currentFolder() + '/' + name;
  if (name.contains('/') || !profile_->createBookmarkFolder(path)) { QMessageBox::warning(this, t("library.new_folder"), t("library.invalid_folder")); return; }
  selectSection(QStringLiteral("folder:") + path);
}
void BookmarksLibrary::renameFolder() {
  const auto from = currentFolder(); if (!from.contains('/')) return;
  bool ok = false;
  const auto name = QInputDialog::getText(this, t("library.rename_folder"), t("library.name"), QLineEdit::Normal, from.section('/', -1), &ok).trimmed();
  if (!ok || name.isEmpty()) return;
  const auto to = from.section('/', 0, -2) + '/' + name;
  if (name.contains('/') || !profile_->renameBookmarkFolder(from, to)) { QMessageBox::warning(this, t("library.rename_folder"), t("library.invalid_folder")); return; }
  selectSection(QStringLiteral("folder:") + to);
}
void BookmarksLibrary::removeFolder() {
  const auto folder = currentFolder(); if (!folder.contains('/')) return;
  if (QMessageBox::question(this, t("library.remove_folder"), t("library.confirm_remove_folder")) == QMessageBox::Yes) profile_->removeBookmarkFolder(folder);
}
