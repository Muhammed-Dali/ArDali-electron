#include "bookmarks/bookmark_visuals.h"
#include "bookmarks/bookmarks_library.h"
#include "browser_window.h"
#include "core/browser_profile_service.h"
#include "downloads/download_desktop_actions.h"
#include "downloads/general_download_manager.h"
#include "i18n/i18n.h"
#include "layout/bookmark_bar_controller.h"
#include "layout/browser_layout_controller.h"
#include "layout/browser_side_panel.h"
#include "newtab/new_tab_scheme.h"
#include "recording_engine_backend.h"
#include <QApplication>
#include <QBuffer>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHostAddress>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeWidget>
#include <iostream>
using dalinira::layout::BrowserLayoutMode;
#define CHECK(c)                                                               \
  do {                                                                         \
    if (!(c)) {                                                                \
      std::cerr << "Failed at " << __LINE__ << ": " << #c << '\n';             \
      return 1;                                                                \
    }                                                                          \
  } while (false)

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  const char *step = "storage";
  QTimer::singleShot(30000, [&] {
    auto *modal = QApplication::activeModalWidget();
    auto *popup = QApplication::activePopupWidget();
    std::cerr << "Timed out at " << step << "; modal="
              << (modal ? modal->objectName().toStdString() : "none")
              << "; popup="
              << (popup ? popup->objectName().toStdString() : "none")
              << std::endl;
    std::exit(2);
  });
  const QList<BrowserIcon> requiredIcons{BrowserIcon::BookmarkAdd,
                                         BrowserIcon::BookmarkEdit,
                                         BrowserIcon::Search,
                                         BrowserIcon::Clock,
                                         BrowserIcon::BookmarksLibrary,
                                         BrowserIcon::History,
                                         BrowserIcon::Download,
                                         BrowserIcon::Tags,
                                         BrowserIcon::Folder,
                                         BrowserIcon::FolderOpen,
                                         BrowserIcon::BookmarksImport,
                                         BrowserIcon::BookmarksExport,
                                         BrowserIcon::BookmarksBackup,
                                         BrowserIcon::BookmarksOrganize,
                                         BrowserIcon::Cards,
                                         BrowserIcon::Trash,
                                         BrowserIcon::BookmarksToolbar,
                                         BrowserIcon::BookmarksMenu,
                                         BrowserIcon::BookmarksOther,
                                         BrowserIcon::Website,
                                         BrowserIcon::Pause,
                                         BrowserIcon::ArrowRight,
                                         BrowserIcon::Reload,
                                         BrowserIcon::Stop,
                                         BrowserIcon::ChevronRight,
                                         BrowserIcon::ChevronDown};
  for (auto id : requiredIcons) {
    CHECK(BrowserIcons::resourcePath(id).isEmpty() ||
          QFile::exists(BrowserIcons::resourcePath(id)));
    for (qreal scale : {1.0, 1.5, 2.0, 3.0})
      for (auto mode :
           {QIcon::Normal, QIcon::Active, QIcon::Selected, QIcon::Disabled}) {
        const auto image = BookmarkVisuals::icon(id)
                               .pixmap(QSize(16, 16), scale, mode)
                               .toImage();
        CHECK(!image.isNull() && image.width() == qRound(16 * scale));
        int visible = 0;
        for (int y = 0; y < image.height(); ++y)
          for (int x = 0; x < image.width(); ++x)
            visible += image.pixelColor(x, y).alpha() > 32;
        CHECK(visible > 10);
      }
  }
  {
    QPixmap sheet(780, ((requiredIcons.size() + 2) / 3) * 56);
    sheet.fill(QColor("#1c1b22"));
    QPainter painter(&sheet);
    painter.setPen(QColor("#e8eef5"));
    QFont font = painter.font();
    font.setPointSize(8);
    painter.setFont(font);
    for (int i = 0; i < requiredIcons.size(); ++i) {
      const int x = (i % 3) * 260 + 8, y = (i / 3) * 56;
      const auto icon = BookmarkVisuals::icon(requiredIcons[i]);
      int modeX = x;
      for (auto mode : {QIcon::Normal, QIcon::Active, QIcon::Disabled}) {
        icon.paint(&painter, QRect(modeX, y + 16, 24, 24), Qt::AlignCenter,
                   mode);
        modeX += 28;
      }
      painter.drawText(
          x + 88, y + 32,
          BrowserIcons::resourcePath(requiredIcons[i]).isEmpty()
              ? QStringLiteral("generated %1").arg(int(requiredIcons[i]))
              : QFileInfo(BrowserIcons::resourcePath(requiredIcons[i]))
                    .baseName());
    }
    painter.end();
    CHECK(sheet.save(QStringLiteral("bookmark-icon-audit.png")));
  }
  QSet<QByteArray> rootGlyphs;
  for (const auto &root : BrowserProfileService::bookmarkRoots()) {
    const auto image =
        BookmarkVisuals::folderIcon(root).pixmap(32, 32).toImage();
    rootGlyphs.insert(QCryptographicHash::hash(
        QByteArray(reinterpret_cast<const char *>(image.constBits()),
                   image.sizeInBytes()),
        QCryptographicHash::Sha256));
  }
  CHECK(rootGlyphs.size() == 3);
  dalinira::test::ScopedRecordingBackend backend;
  if (app.arguments().contains(QStringLiteral("--favicon-http"))) {
    QTemporaryDir data;
    BrowserProfileService profile(data.path(), nullptr);
    QTcpServer server;
    CHECK(server.listen(QHostAddress::LocalHost));
    QImage image(24, 24, QImage::Format_ARGB32);
    image.fill(QColor("#35b0df"));
    QByteArray png;
    QBuffer buffer(&png);
    CHECK(buffer.open(QIODevice::WriteOnly));
    CHECK(image.save(&buffer, "PNG"));
    bool fetched = false;
    QObject::connect(&server, &QTcpServer::newConnection, &app, [&] {
      while (auto *socket = server.nextPendingConnection()) {
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
          if (socket->property("responded").toBool())
            return;
          const auto request =
              socket->property("request").toByteArray() + socket->readAll();
          socket->setProperty("request", request);
          if (!request.contains("\r\n\r\n") ||
              !request.startsWith("GET /favicon.ico "))
            return;
          socket->setProperty("responded", true);
          fetched = true;
          socket->write(
              "HTTP/1.1 200 OK\r\nContent-Type: image/png\r\nContent-Length: " +
              QByteArray::number(png.size()) + "\r\nConnection: close\r\n\r\n" +
              png);
          socket->disconnectFromHost();
        });
        QObject::connect(socket, &QTcpSocket::disconnected, socket,
                         &QObject::deleteLater);
      }
    });
    const QUrl site(
        QStringLiteral("http://127.0.0.1:%1/page").arg(server.serverPort()));
    CHECK(profile.addBookmark(site, "HTTP favicon fixture", "other"));
    TabManager tabs;
    BrowserServices services;
    services.profileService = &profile;
    services.tabManager = &tabs;
    BrowserWindow window(services);
    window.show();
    window.showBookmarksLibrary();
    auto *library = window.findChild<BookmarksLibrary *>("bookmarksLibrary");
    CHECK(library);
    library->selectSection(QStringLiteral("folder:other"));
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < 4000 &&
           cachedNewTabFavicon(&profile, site).isNull()) {
      QApplication::processEvents();
      QThread::msleep(2);
    }
    CHECK(fetched && !cachedNewTabFavicon(&profile, site).isNull());
    auto *rows = library->findChild<QTreeWidget *>("libraryItems");
    CHECK(rows->topLevelItemCount() == 1);
    CHECK(rows->topLevelItem(0)->icon(0).pixmap(16, 16).toImage().pixelColor(
              8, 8) == QColor("#35b0df"));
    const auto fallback =
        BookmarkVisuals::favicon(&profile, QUrl("https://uncached.invalid/"))
            .pixmap(16, 16)
            .toImage();
    CHECK(fallback ==
          BookmarkVisuals::icon(BrowserIcon::Website).pixmap(16, 16).toImage());
    std::cout << "PASS real HTTP favicon fetched on the site's port, cached "
                 "and displayed in Other Bookmarks; reliable globe fallback\n";
    return 0;
  }
  QTemporaryDir directory;
  CHECK(directory.isValid());
  const QUrl old("https://legacy.example/"), nested("https://nested.example/"),
      pin("https://pin.example/");
  {
    QSettings settings(directory.path() + "/browser-preferences.ini",
                       QSettings::IniFormat);
    settings.setValue("bookmarks/urls",
                      QStringList{old.toString(), nested.toString()});
    settings.setValue(
        "bookmarks/items",
        QJsonDocument(
            QJsonArray{QJsonObject{{"url", old.toString()},
                                   {"title", "Legacy"},
                                   {"folder", ""},
                                   {"dateAdded", "2025-01-02T03:04:05Z"}},
                       QJsonObject{{"url", nested.toString()},
                                   {"title", "Nested"},
                                   {"folder", "Work/Docs"},
                                   {"dateAdded", "2025-01-02T03:04:05Z"}}})
            .toJson());
    settings.setValue("bookmarks/folders", QStringList{"Empty"});
  }
  {
    BrowserProfileService profile(directory.path(), nullptr);
    CHECK(profile.bookmarkItems().size() == 2);
    CHECK(profile.bookmarkItems()[0].folder == "toolbar");
    CHECK(profile.bookmarkItems()[1].folder == "toolbar/Work/Docs");
    CHECK(profile.bookmarkFolders().contains("toolbar/Empty"));
    CHECK(profile.bookmarkFolders().contains("toolbar/Work"));
    CHECK(profile.quickAccess().size() == 1 && profile.quickAccess()[0] == old);
    CHECK(profile.addQuickAccess(pin));
    const auto pins = profile.quickAccess();
    CHECK(profile.updateBookmark(nested, nested, "Changed", "menu/Research/Qt",
                                 {"qt", "work", "qt"}));
    CHECK(profile.bookmarkItems()[1].tags == QStringList({"qt", "work"}));
    CHECK(profile.bookmarkItems()[1].dateAdded ==
          QDateTime::fromString("2025-01-02T03:04:05Z", Qt::ISODate));
    CHECK(profile.renameBookmarkFolder("menu/Research", "other/Archive"));
    CHECK(profile.bookmarkItems()[1].folder == "other/Archive/Qt");
    CHECK(!profile.renameBookmarkFolder("other", "menu/Invalid"));
    CHECK(profile.removeBookmark(old));
    CHECK(profile.quickAccess() == pins);
    CHECK(profile.removeQuickAccess(pin));
    CHECK(profile.isBookmarked(nested));
    CHECK(profile.bookmarkItems()[0].tags.size() == 2);
  }
  {
    BrowserProfileService profile(directory.path(), nullptr);
    CHECK(profile.bookmarkItems().size() == 1);
    CHECK(profile.bookmarkItems()[0].folder == "other/Archive/Qt");
    CHECK(profile.bookmarkItems()[0].tags == QStringList({"qt", "work"}));
    CHECK(profile.quickAccess().size() == 1 && profile.quickAccess()[0] == old);
    CHECK(profile.createBookmarkFolder("other/Archive/Empty"));
    CHECK(profile.removeBookmarkFolder("other/Archive", false));
    CHECK(profile.bookmarkItems()[0].folder == "other");
    CHECK(profile.bookmarkItems()[0].tags.size() == 2);
    CHECK(!profile.removeBookmarkFolder("toolbar"));
  }
  {
    QTemporaryDir fresh;
    BrowserProfileService profile(fresh.path(), nullptr);
    CHECK(profile.quickAccess().isEmpty());
    int bookmarksChanged = 0, quickAccessChanged = 0;
    QObject::connect(&profile, &BrowserProfileService::bookmarksChanged,
                     [&] { ++bookmarksChanged; });
    QObject::connect(&profile, &BrowserProfileService::quickAccessChanged,
                     [&] { ++quickAccessChanged; });
    CHECK(profile.addBookmark(old));
    CHECK(profile.quickAccess().isEmpty());
    CHECK(bookmarksChanged == 1 && quickAccessChanged == 0);
    CHECK(profile.addQuickAccess(pin));
    CHECK(bookmarksChanged == 1 && quickAccessChanged == 1);
    CHECK(profile.addBookmark(nested));
    CHECK(profile.addQuickAccess(old));
    const auto pins = profile.quickAccess();
    CHECK(profile.moveBookmark(nested, 0));
    CHECK(profile.bookmarkItems()[0].url == nested &&
          profile.quickAccess() == pins);
    const auto bookmarks = profile.bookmarks();
    CHECK(profile.moveQuickAccess(pin, 1));
    CHECK(profile.bookmarks() == bookmarks);
    CHECK(profile.quickAccess() == QList<QUrl>({old, pin}));
  }
  {
    // Migration preserves historical rows sharing a URL or differing only
    // in a fragment; it must not silently deduplicate the user's file.
    QTemporaryDir duplicates;
    {
      QSettings settings(duplicates.filePath("browser-preferences.ini"),
                         QSettings::IniFormat);
      settings.setValue(
          "bookmarks/items",
          QJsonDocument(
              QJsonArray{QJsonObject{{"url", "https://anchor.example/#one"},
                                     {"title", "One"},
                                     {"folder", "A"}},
                         QJsonObject{{"url", "https://anchor.example/#two"},
                                     {"title", "Two"},
                                     {"folder", "B"}}})
              .toJson());
    }
    {
      BrowserProfileService profile(duplicates.path(), nullptr);
      CHECK(profile.bookmarkItems().size() == 2);
    }
    {
      BrowserProfileService profile(duplicates.path(), nullptr);
      CHECK(profile.bookmarkItems().size() == 2);
    }
  }
  {
    QTemporaryDir uiData;
    const QString downloadedPath = uiData.filePath("download.txt");
    {
      QFile file(downloadedPath);
      CHECK(file.open(QIODevice::WriteOnly));
      file.write("fixture");
    }
    const auto completedId = QUuid::createUuid(),
               pausedId = QUuid::createUuid();
    {
      QFile file(uiData.filePath("general-downloads.json"));
      CHECK(file.open(QIODevice::WriteOnly));
      file.write(
          QJsonDocument(
              QJsonArray{
                  QJsonObject{{"id", completedId.toString()},
                              {"url", "https://download.example/done"},
                              {"fileName", "download.txt"},
                              {"targetPath", downloadedPath},
                              {"state", int(GeneralDownloadState::Completed)},
                              {"status", "Completed"}},
                  QJsonObject{{"id", pausedId.toString()},
                              {"url", "https://download.example/paused"},
                              {"fileName", "paused.txt"},
                              {"targetPath", uiData.filePath("paused.txt")},
                              {"state", int(GeneralDownloadState::Paused)}}})
              .toJson());
    }
    BrowserProfileService profile(uiData.path(), nullptr);
    DownloadDesktopActions::setDesktopLaunchEnabled(false);

    CHECK(profile.addQuickAccess(pin));
    CHECK(profile.addBookmark(old, "Toolbar", "toolbar"));
    CHECK(profile.addBookmark(nested, "Nested", "menu/Work/Docs"));
    TabManager tabs;
    BrowserServices services;
    services.profileService = &profile;
    services.tabManager = &tabs;
    dalinira::layout::setPersistedBookmarkBarMode(
        dalinira::layout::BookmarkBarMode::AlwaysShow);
    BrowserWindow window(services);
    window.resize(1100, 750);
    window.show();
    window.addNewTab(QUrl("https://initial.example/"));
    auto settle = [] {
      for (int i = 0; i < 8; ++i)
        QApplication::processEvents();
      QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    };
    settle();
    auto *bar = window.bookmarkBar();
    CHECK(bar && bar->isVisible());
    auto find = [&](const QUrl &url) -> QToolButton * {
      for (auto *button :
           bar->findChildren<QToolButton *>("bookmarkItemButton"))
        if (button->property("dalinira-bookmark-url").toUrl() == url &&
            !button->isHidden())
          return button;
      return nullptr;
    };
    CHECK(find(old) && !find(pin) && !find(nested));
    find(old)->click();
    settle();
    CHECK(window.currentEngineView()->url() == old);
    CHECK(profile.moveBookmarkToFolder(old, "other"));
    settle();
    CHECK(!find(old));
    CHECK(profile.moveBookmarkToFolder(old, "toolbar"));
    settle();
    CHECK(find(old));
    const auto pinsBefore = profile.quickAccess();
    auto *star = window.findChild<QToolButton *>("bookmark-button");
    CHECK(star);
    step = "editor";
    std::cerr << "UI: " << step << std::endl;
    star->click();
    settle();
    QPointer<QDialog> editor =
        window.findChild<QDialog *>("bookmarkEditorDialog");
    CHECK(editor && editor->isVisible());
    CHECK(editor->findChild<QPushButton *>("bookmarkSave")
              ->property("bookmarkIcon")
              .toInt() == int(BrowserIcon::Save));
    CHECK(editor->findChild<QPushButton *>("bookmarkNewFolder")
              ->property("bookmarkIcon")
              .toInt() == int(BrowserIcon::Folder));

    editor->findChild<QLineEdit *>("bookmarkName")->setText("Edited title");
    editor->findChild<QLineEdit *>("bookmarkTags")->setText("qt, ui");
    auto *folder = editor->findChild<QComboBox *>("bookmarkFolder");
    folder->setCurrentIndex(folder->findData("menu/Work/Docs"));
    editor->findChild<QPushButton *>("bookmarkSave")->click();
    settle();
    CHECK(!editor || !editor->isVisible());
    CHECK(profile.bookmarkItems()[0].title == "Edited title");
    CHECK(profile.bookmarkItems()[0].folder == "menu/Work/Docs");
    CHECK(profile.bookmarkItems()[0].tags == QStringList({"qt", "ui"}));
    CHECK(!find(old) && profile.quickAccess() == pinsBefore);
    // Reopening edits the same bookmark; Cancel commits nothing.
    CHECK(window.triggerBrowserAction(QStringLiteral("bookmarks.add_current")));
    settle();
    editor = window.findChild<QDialog *>("bookmarkEditorDialog");
    CHECK(editor && editor->isVisible());
    editor->findChild<QLineEdit *>("bookmarkName")->setText("Cancelled");
    editor->reject();
    settle();
    CHECK(profile.bookmarkItems()[0].title == "Edited title");
    // Invalid and duplicate URLs leave the editor open and storage intact.
    window.editBookmark(QUrl("https://new.example/"), "New");
    settle();
    editor = window.findChild<QDialog *>("bookmarkEditorDialog");
    CHECK(editor);
    editor->findChild<QLineEdit *>("bookmarkUrl")->setText("file:///tmp/test");
    editor->findChild<QPushButton *>("bookmarkSave")->click();
    settle();
    CHECK(editor && editor->isVisible() && profile.bookmarkItems().size() == 2);
    editor->reject();
    settle();
    step = "layout menus";
    std::cerr << "UI: " << step << std::endl;
    for (auto mode :
         {BrowserLayoutMode::FloatingSidebar,
          BrowserLayoutMode::VerticalTabsRight, BrowserLayoutMode::Classic}) {
      window.applyLayoutMode(mode);
      window.layoutController()->setAutoHideEnabled(false);
      settle();
      CHECK(bar->isVisible());
      if (mode != BrowserLayoutMode::Classic) {
        auto *bookmarksButton =
            window.findChild<QToolButton *>("sidePanelBookmarksBtn");
        CHECK(bookmarksButton && bookmarksButton->isVisible());
        bookmarksButton->click();
        settle();
        auto *popup = window.findChild<QMenu *>("sidebarBookmarksMenu");
        CHECK(popup && popup->isVisible() && popup->actions().size() >= 3);
        CHECK(
            popup->grab().save(QStringLiteral("bookmarks-sidebar-menu-%1x.png")
                                   .arg(qApp->devicePixelRatio())));
        popup->close();
        settle();
      }
      QMenu menu;
      window.populateBookmarkLocationsMenu(&menu);
      CHECK(menu.actions().size() >= 3);
      const auto roots = BrowserProfileService::bookmarkRoots();
      for (int i = 0; i < roots.size(); ++i) {
        CHECK(
            menu.actions()[i]->menu()->property("bookmarkFolder").toString() ==
            roots[i]);
        CHECK(menu.actions()[i]->icon().pixmap(16, 16).toImage() ==
              BookmarkVisuals::folderIcon(roots[i]).pixmap(16, 16).toImage());
      }

      QAction *nestedAction = nullptr;
      for (auto *action : menu.findChildren<QAction *>())
        if (action->property("dalinira-bookmark-url").toUrl() == nested)
          nestedAction = action;
      CHECK(nestedAction);
      nestedAction->trigger();
      settle();
      CHECK(window.currentEngineView()->url() == nested);
      CHECK(profile.quickAccess() == QList<QUrl>{pin});
    }
    bool mainMenuIcons = false;
    QTimer::singleShot(0, [&] {
      auto *mainMenu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!mainMenu)
        return;
      for (auto *action : mainMenu->actions()) {
        if (action->text() !=
                dalinira::i18n::I18n::text(QStringLiteral("menu.bookmarks")) ||
            !action->menu())
          continue;
        auto *bookmarksMenu = action->menu();
        mainMenuIcons = true;
        const auto first = bookmarksMenu->actions().value(0);
        const auto expected =
            BookmarkVisuals::icon(profile.isBookmarked(window.currentTabUrl())
                                      ? BrowserIcon::BookmarkEdit
                                      : BrowserIcon::BookmarkAdd);
        if (!first || first->icon().pixmap(16, 16).toImage() !=
                          expected.pixmap(16, 16).toImage())
          mainMenuIcons = false;
        for (auto *entry : bookmarksMenu->actions())
          if (!entry->isSeparator() && entry->icon().isNull())
            mainMenuIcons = false;
        bookmarksMenu->popup(
            mainMenu->mapToGlobal(QPoint(mainMenu->width(), 0)));
        QApplication::processEvents();
        bookmarksMenu->grab().save(QStringLiteral("bookmarks-main-menu-%1x.png")
                                       .arg(qApp->devicePixelRatio()));
        bookmarksMenu->close();
        break;
      }
      mainMenu->close();
    });
    window.showMainMenu();
    settle();
    CHECK(mainMenuIcons);
    // Use the actual tab context menu to edit a non-current tab.
    step = "tab context menu";
    std::cerr << "UI: " << step << std::endl;
    const int targetTab = window.addNewTab(QUrl("https://context.example/"));
    QTimer::singleShot(0, [&] {
      if (auto *menu =
              qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
        for (auto *action : menu->actions())
          if (action->objectName() == "tabBookmarkAction") {
            action->trigger();
            break;
          }
        menu->close();
      }
    });
    window.switchTab(0);
    window.onTabContextMenuRequested(targetTab, QPoint(100, 100));
    settle();
    editor = window.findChild<QDialog *>("bookmarkEditorDialog");
    CHECK(editor && editor->isVisible());
    CHECK(editor->findChild<QLineEdit *>("bookmarkUrl")->text() ==
          "https://context.example/");
    editor->reject();
    settle();
    CHECK(!profile.isBookmarked(QUrl("https://context.example/")) &&
          profile.quickAccess() == pinsBefore);
    step = "visibility modes";
    std::cerr << "UI: " << step << std::endl;
    using namespace dalinira::layout;
    const int webTab = window.addNewTab(QUrl("https://visibility.example/"));
    const int newTab = window.addNewTab(QUrl("dalinira://newtab/"));
    for (auto layout :
         {BrowserLayoutMode::Classic, BrowserLayoutMode::FloatingSidebar}) {
      window.applyLayoutMode(layout);
      settle();
      for (auto mode :
           {BookmarkBarMode::AlwaysShow, BookmarkBarMode::NewTabOnly,
            BookmarkBarMode::AutoHideFloating, BookmarkBarMode::Never}) {
        setPersistedBookmarkBarMode(mode);
        BrowserWindow::applyBookmarkBarModeToAllWindows();
        window.switchTab(webTab);
        settle();
        auto *controller = window.bookmarkBarController();
        CHECK(controller->mode() == mode);
        CHECK(controller->presentation() ==
              resolveBookmarkBarPresentation(mode, false, false));
        window.switchTab(newTab);
        settle();
        CHECK(controller->presentation() ==
              resolveBookmarkBarPresentation(mode, true, false));
        if (mode == BookmarkBarMode::AutoHideFloating) {
          CHECK(window.focusBookmarkBar());
          settle();
          CHECK(controller->presentation() ==
                BookmarkBarPresentation::FloatingRevealed);
        }
      }
    }
    setPersistedBookmarkBarMode(BookmarkBarMode::AlwaysShow);
    BrowserWindow::applyBookmarkBarModeToAllWindows();
    window.applyLayoutMode(BrowserLayoutMode::Classic);
    settle();
    step = "library";
    std::cerr << "UI: " << step << std::endl;
    const auto tabCount = window.tabCount();
    CHECK(window.triggerBrowserAction(QStringLiteral("bookmarks.manager")));
    settle();
    auto *library = window.findChild<BookmarksLibrary *>("bookmarksLibrary");
    CHECK(library && library->isWindow() && library->isVisible());
    CHECK(window.tabCount() == tabCount);
    auto *libraryTree = library->findChild<QTreeWidget *>("libraryTree");
    auto *libraryItems = library->findChild<QTreeWidget *>("libraryItems");
    CHECK(libraryTree && libraryItems);
    for (QTreeWidgetItemIterator it(libraryTree); *it; ++it) {
      const auto key = (*it)->data(0, Qt::UserRole).toString();
      if (!key.startsWith("folder:"))
        continue;
      CHECK((*it)->icon(0).pixmap(16, 16).toImage() ==
            BookmarkVisuals::folderIcon(key.mid(7), (*it)->isExpanded())
                .pixmap(16, 16)
                .toImage());
    }

    for (auto *control : library->findChildren<QAbstractButton *>()) {
      if (!control->property("bookmarkIcon").isValid())
        continue;
      const auto image = control->icon().pixmap(16, 16).toImage();
      int pixels = 0;
      for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
          pixels += image.pixelColor(x, y).alpha() > 32;
      CHECK(pixels > 10);
    }

    auto selectSection = [&](const QString &key) {
      for (QTreeWidgetItemIterator it(libraryTree); *it; ++it)
        if ((*it)->data(0, Qt::UserRole).toString() == key) {
          libraryTree->setCurrentItem(*it);
          settle();
          return true;
        }
      return false;
    };
    CHECK(selectSection("tag:qt"));
    CHECK(libraryItems->topLevelItemCount() == 1 &&
          libraryItems->topLevelItem(0)->text(0) == "Edited title");
    QPixmap favicon(16, 16);
    favicon.fill(QColor("#35b0df"));
    const QIcon icon(favicon);
    // DaliNira's own icon (a tab's placeholder) is never stored as a site's
    // favicon; a real favicon still is.
    {
      if (QGuiApplication::windowIcon().isNull()) {
        QPixmap appPixmap(16, 16);
        appPixmap.fill(QColor("#d04a2a"));
        QGuiApplication::setWindowIcon(QIcon(appPixmap));
      }
      const QUrl noFaviconSite(QStringLiteral("https://no-favicon.example/"));
      cacheNewTabFavicon(&profile, noFaviconSite, QGuiApplication::windowIcon());
      CHECK(cachedNewTabFavicon(&profile, noFaviconSite).isNull());
      cacheNewTabFavicon(&profile, noFaviconSite, icon);
      CHECK(!cachedNewTabFavicon(&profile, noFaviconSite).isNull());
    }
    cacheNewTabFavicon(&profile, old, icon);
    window.updateBookmarkIconsForUrl(old, icon);
    CHECK(libraryItems->topLevelItem(0)
              ->icon(0)
              .pixmap(16, 16)
              .toImage()
              .pixelColor(8, 8) == QColor("#35b0df"));

    libraryItems->setCurrentItem(libraryItems->topLevelItem(0));
    settle();
    CHECK(library->findChild<QLineEdit *>("bookmarkName")->isVisible());
    library->findChild<QLineEdit *>("bookmarkName")->setText("Library edit");
    library->findChild<QPushButton *>("bookmarkSave")->click();
    settle();
    CHECK(profile.bookmarkItems()[0].title == "Library edit");
    auto *search = library->findChild<QLineEdit *>("librarySearch");
    search->setText("no match");
    settle();
    CHECK(libraryItems->topLevelItemCount() == 0);
    search->setText("ui");
    settle();
    CHECK(libraryItems->topLevelItemCount() == 1);
    search->clear();
    settle();
    libraryItems->setCurrentItem(libraryItems->topLevelItem(0));
    settle();
    library->findChild<QPushButton *>("libraryOpen")->click();
    settle();
    CHECK(window.tabCount() == tabCount + 1 &&
          window.currentEngineView()->url() == old);
    CHECK(selectSection("folder:toolbar"));
    step = "folder dialog";
    std::cerr << "UI: " << step << std::endl;
    QTimer::singleShot(0, [] {
      if (auto *dialog =
              qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
        dialog->setTextValue("From UI");
        dialog->accept();
      }
    });
    library->findChild<QPushButton *>("libraryNewFolder")->click();
    settle();
    CHECK(profile.bookmarkFolders().contains("toolbar/From UI"));
    CHECK(selectSection("folder:toolbar/From UI"));
    QTimer::singleShot(0, [] {
      if (auto *dialog =
              qobject_cast<QInputDialog *>(QApplication::activeModalWidget())) {
        dialog->setTextValue("Renamed UI");
        dialog->accept();
      }
    });
    library->findChild<QPushButton *>("libraryRenameFolder")->click();
    settle();
    CHECK(profile.bookmarkFolders().contains("toolbar/Renamed UI"));
    CHECK(!profile.bookmarkFolders().contains("toolbar/From UI"));
    CHECK(selectSection("tag:qt"));
    libraryItems->setCurrentItem(libraryItems->topLevelItem(0));
    settle();
    auto *splitter = library->findChild<QSplitter *>("librarySplitter");
    splitter->setSizes({310, 700});
    settle();
    CHECK(splitter->sizes()[0] >= 300);
    library->resize(850, 650);
    settle();
    CHECK(library->grab().save(QStringLiteral("bookmarks-library.png")));
    CHECK(library->grab().save(QStringLiteral("bookmarks-library-%1x.png")
                                   .arg(qApp->devicePixelRatio())));
    // History is a live projection of the existing history service.
    step = "history";
    std::cerr << "UI: " << step << std::endl;
    CHECK(selectSection("history"));
    const QUrl visited("https://history.example/entry");
    profile.recordHistory(visited, "History from service");
    settle();
    CHECK(libraryItems->topLevelItemCount() >= 1);
    search->setText("History from service");
    settle();
    CHECK(libraryItems->topLevelItemCount() == 1);
    libraryItems->setCurrentItem(libraryItems->topLevelItem(0));
    settle();
    library->findChild<QPushButton *>("libraryOpen")->click();
    settle();
    CHECK(window.currentEngineView()->url() == visited);
    library->findChild<QPushButton *>("libraryRemove")->click();
    settle();
    CHECK(profile.searchHistory("History from service").isEmpty());
    search->clear();
    settle();
    step = "downloads";
    std::cerr << "UI: " << step << std::endl;
    CHECK(selectSection("downloads"));
    CHECK(libraryItems->topLevelItemCount() == 2);
    QTreeWidgetItem *completed = nullptr, *paused = nullptr;
    for (int i = 0; i < libraryItems->topLevelItemCount(); ++i) {
      auto *row = libraryItems->topLevelItem(i);
      if (row->text(0) == "download.txt")
        completed = row;
      if (row->text(0) == "paused.txt")
        paused = row;
    }
    CHECK(completed && paused);
    libraryItems->setCurrentItem(completed);
    settle();
    CHECK(library->findChild<QPushButton *>("libraryOpen")->isEnabled());
    library->findChild<QPushButton *>("libraryOpen")->click();
    settle();
    CHECK(!library->findChild<QLabel *>("libraryStatus")->text().isEmpty());
    library->findChild<QPushButton *>("libraryReveal")->click();
    settle();
    libraryItems->setCurrentItem(paused);
    settle();
    CHECK(library->findChild<QPushButton *>("libraryDownloadAction")
              ->isVisible());
    CHECK(library->findChild<QPushButton *>("libraryDownloadAction")
              ->property("downloadAction")
              .toString() == "resume");
    library->findChild<QPushButton *>("libraryDownloadCancel")->click();
    {
      QElapsedTimer timer;
      timer.start();
      while (timer.elapsed() < 180) {
        QApplication::processEvents();
        QThread::msleep(2);
      }
    }
    CHECK(profile.downloadManager()->job(pausedId).state ==
          GeneralDownloadState::Cancelled);
    library->findChild<QPushButton *>("libraryRemove")->click();
    {
      QElapsedTimer timer;
      timer.start();
      while (timer.elapsed() < 180) {
        QApplication::processEvents();
        QThread::msleep(2);
      }
    }
    CHECK(profile.downloadManager()->jobs().size() == 1);
    CHECK(QFile::exists(downloadedPath));
    step = "export dialog";
    std::cerr << "UI: " << step << std::endl;
    // QFileDialog construction can process events before exec() shows it on
    // X11. Wait for the visible modal instead of consuming a one-shot early.
    auto chooseFile = [](const QString &path) {
      auto *timer = new QTimer(qApp);
      timer->setInterval(20);
      auto configured = std::make_shared<bool>(false);
      QObject::connect(
          timer, &QTimer::timeout, qApp, [timer, path, configured] {
            auto *dialog =
                qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
            if (!dialog || !dialog->isVisible())
              return;
            // Directory models load asynchronously on both platform plugins.
            // Point the visible chooser at the requested file once and wait
            // until its chosen path and enabled confirmation button agree with
            // it.
            const QFileInfo file(path);
            auto *name =
                dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            if (!name || !buttons)
              return;
            if (!*configured) {
              *configured = true;
              dialog->setDirectory(file.absolutePath());
              dialog->selectFile(file.absoluteFilePath());
              if (name->text() != file.fileName())
                name->setText(file.fileName());
            } else if (dialog->selectedFiles().value(0) !=
                       file.absoluteFilePath()) {
              dialog->selectFile(file.absoluteFilePath());
              if (name->text() != file.fileName())
                name->setText(file.fileName());
            }
            auto *confirm =
                buttons->button(dialog->acceptMode() == QFileDialog::AcceptSave
                                    ? QDialogButtonBox::Save
                                    : QDialogButtonBox::Open);
            if (!confirm || !confirm->isEnabled() ||
                dialog->selectedFiles().value(0) != file.absoluteFilePath())
              return;
            timer->stop();
            confirm->click();
            timer->deleteLater();
          });
      timer->start();
    };
    const QString exportPath = uiData.filePath("export.html");
    chooseFile(exportPath);
    library->findChild<QPushButton *>("libraryExport")->click();
    settle();
    CHECK(QFile::exists(exportPath));
    const QString backupPath = uiData.filePath("visual-backup.json");
    chooseFile(backupPath);
    library->findChild<QPushButton *>("libraryBackup")->click();
    settle();
    {
      QFile file(backupPath);
      CHECK(file.open(QIODevice::ReadOnly));
      const auto json = QJsonDocument::fromJson(file.readAll()).object();
      CHECK(json.value("format").toString() == "DaliNira bookmarks");
      CHECK(json.value("items").toArray().size() ==
            profile.bookmarkItems().size());
      CHECK(json.value("folders").toArray().contains("toolbar/Renamed UI"));
    }
    CHECK(selectSection("folder:toolbar"));
    auto *organize = library->findChild<QToolButton *>("libraryOrganize");
    CHECK(organize && organize->property("bookmarkIcon").toInt() ==
                          int(BrowserIcon::BookmarksOrganize));
    QTimer::singleShot(0, [&] {
      auto *menu = organize->menu();
      for (auto *action : menu->actions())
        if (action->objectName() == "libraryNewBookmarkAction") {
          action->trigger();
          break;
        }
      menu->close();
    });
    organize->click();
    settle();
    QPointer<QDialog> newDialog =
        library->findChild<QDialog *>("bookmarkEditorDialog");
    CHECK(newDialog && newDialog->isVisible());
    newDialog->reject();
    settle();
    auto *views = library->findChild<QToolButton *>("libraryViews");
    CHECK(views &&
          views->property("bookmarkIcon").toInt() == int(BrowserIcon::Cards));
    QTimer::singleShot(0, [&] {
      for (auto *action : views->menu()->actions())
        if (action->objectName() == "libraryColumn1") {
          action->trigger();
          break;
        }
      views->menu()->close();
    });
    views->click();
    settle();
    CHECK(libraryItems->isColumnHidden(1));
    QTimer::singleShot(0, [&] {
      for (auto *action : views->menu()->actions())
        if (action->objectName() == "libraryColumn1") {
          action->trigger();
          break;
        }
      views->menu()->close();
    });
    views->click();
    settle();
    CHECK(!libraryItems->isColumnHidden(1));
    for (QTreeWidgetItemIterator it(libraryTree); *it; ++it) {
      const auto key = (*it)->data(0, Qt::UserRole).toString();
      if (key.startsWith("folder:") && key.mid(7).contains('/') &&
          (*it)->childCount() > 0) {
        libraryTree->collapseItem(*it);
        settle();
        CHECK((*it)->icon(0).pixmap(16, 16).toImage() ==
              BookmarkVisuals::folderIcon(key.mid(7), false)
                  .pixmap(16, 16)
                  .toImage());
        libraryTree->expandItem(*it);
        settle();
        CHECK((*it)->icon(0).pixmap(16, 16).toImage() ==
              BookmarkVisuals::folderIcon(key.mid(7), true)
                  .pixmap(16, 16)
                  .toImage());
        break;
      }
    }

    step = "import dialog";
    std::cerr << "UI: " << step << std::endl;
    const QUrl importedUrl("https://import.example/entry?a=1&b=2");
    const QString importPath = uiData.filePath("import.html");
    {
      QFile file(importPath);
      CHECK(file.open(QIODevice::WriteOnly));
      file.write("<DL><p><DT><H3 "
                 "PERSONAL_TOOLBAR_FOLDER='true'>Toolbar</"
                 "H3><DL><DT><H3>Imported &amp; Empty</H3><DL></DL><DT><A "
                 "TAGS='test,import' ADD_DATE='1700000000' "
                 "HREF='https://import.example/entry?a=1&amp;b=2'>A &amp; "
                 "B</A></DL></DL>");
    }
    chooseFile(importPath);
    library->findChild<QPushButton *>("libraryImport")->click();
    settle();
    CHECK(profile.isBookmarked(importedUrl));
    CHECK(profile.bookmarkFolders().contains("toolbar/Imported & Empty"));
    CHECK(find(importedUrl));
    CHECK(!library->importFromFile(uiData.filePath("missing.html")));
    CHECK(!library->exportToFile(uiData.filePath("missing/output.html")));
    QTemporaryDir roundtrip;
    BrowserProfileService roundtripProfile(roundtrip.path(), nullptr);
    const auto html = profile.exportBookmarksToHtml();
    CHECK(roundtripProfile.importBookmarksFromHtml(html) ==
          profile.bookmarkItems().size());
    CHECK(roundtripProfile.importBookmarksFromHtml(html) == 0);
    CHECK(roundtripProfile.bookmarkFolders() == profile.bookmarkFolders());
    for (const auto &item : profile.bookmarkItems()) {
      bool found = false;
      for (const auto &copy : roundtripProfile.bookmarkItems())
        if (copy.url == item.url) {
          CHECK(copy.title == item.title && copy.folder == item.folder &&
                copy.tags == item.tags && copy.dateAdded == item.dateAdded);
          found = true;
        }
      CHECK(found);
    }
    CHECK(roundtripProfile.quickAccess().isEmpty());
    CHECK(profile.quickAccess() == pinsBefore);
    library->close();
    settle();
    CHECK(window.triggerBrowserAction(QStringLiteral("bookmarks.manager")));
    settle();
    library = window.findChild<BookmarksLibrary *>("bookmarksLibrary");
    CHECK(library && library->isVisible());
    CHECK(library->findChild<QSplitter *>("librarySplitter")->sizes()[0] > 200);
    library->close();
    settle();
  }
  std::cout << "PASS toolbar and menus: correct location, immediate movement, "
               "real activation in Classic and Sidebar\n";
  std::cout << "PASS storage: roots, nested folders, tags, migration, restart, "
               "independent Quick Access\n";
}
