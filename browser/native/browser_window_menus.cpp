#include "bookmarks/bookmark_visuals.h"
#include "bookmarks/bookmarks_library.h"
#include "bookmarks/bookmark_editor.h"
#include "browser_window.h"
#include "desktop_tabs/tab_performance_manager.h"
#include "browser_window_internal.h"
#include "core/browser_icons.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "desktop_tabs/tab_group_model.h"
#include "passwords/credential_vault.h"
#include "passwords/credential_vault_manager.h"
#include "engine/engine_view.h"
#include "engine/gecko/gecko_engine_view.h"
#include "engine/gecko/gecko_backend.h"
#include "engine/gecko/gecko_session.h"
#include "i18n/i18n.h"
#include "layout/bookmark_bar_controller.h"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCursor>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QGuiApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QSettings>
#include <QToolButton>

using dalinira::i18n::I18n;

namespace {
// "Show bookmarks bar" is checked where the bar is available: on New Tab in
// the default mode (as before), on every page when always shown or floating.
bool bookmarkBarShownHere(bool newTabActive, dalinira::layout::BrowserLayoutMode layout) {
  using dalinira::layout::BookmarkBarMode;
  switch (dalinira::layout::currentBookmarkBarMode(layout)) {
    case BookmarkBarMode::AlwaysShow:
    case BookmarkBarMode::AutoHideFloating: return true;
    case BookmarkBarMode::NewTabOnly: return newTabActive;
    case BookmarkBarMode::Never: return false;
  }
  return false;
}
}  // namespace

void BrowserWindow::showMainMenu() {
  QMenu menu(this);
  menu.setStyleSheet(QStringLiteral("QMenu{background:#1b232d;color:#e8eef5;border:1px solid #3a4857;border-radius:9px;padding:6px;} QMenu::item{min-height:25px;padding:5px 30px 5px 30px;border-radius:6px;} QMenu::item:selected{background:#2b3947;} QMenu::item:disabled{color:#6f7b87;} QMenu::separator{height:1px;background:#33404d;margin:6px 8px;} QMenu::icon{padding-left:7px;}"));
  menu.setToolTipsVisible(true);  // why an engine-unsupported item is disabled

  QAction *newTab = menu.addAction(BrowserIcons::icon(BrowserIcon::NewTab), I18n::text(QStringLiteral("menu.new_tab")));
  addShortcutHint(newTab, QStringLiteral("tabs.new"));
  QAction *newWindow = menu.addAction(BrowserIcons::icon(BrowserIcon::Window), I18n::text(QStringLiteral("menu.new_window")));
  newWindow->setObjectName(QStringLiteral("newWindowAction"));
  addShortcutHint(newWindow, QStringLiteral("window.new"));
  QAction *incognito = menu.addAction(BrowserIcons::icon(BrowserIcon::Incognito), I18n::text(QStringLiteral("menu.new_incognito_window")));
  incognito->setObjectName(QStringLiteral("newIncognitoWindowAction"));
  addShortcutHint(incognito, QStringLiteral("window.new_incognito"));
  incognito->setToolTip(shortcutTooltip(QStringLiteral("menu.new_incognito_tooltip"), QStringLiteral("window.new_incognito")));

  menu.addSeparator();
  QAction *passwords = menu.addAction(BrowserIcons::icon(BrowserIcon::LangPassword), QStringLiteral("Lang Password"));
  QAction *fillPassword = menu.addAction(BrowserIcons::icon(BrowserIcon::Password), I18n::text(QStringLiteral("menu.fill_password")));
  fillPassword->setObjectName(QStringLiteral("fillPasswordAction"));
  const int currentTabIndex = tabStrip_ ? tabStrip_->currentIndex() : -1;
  const QUrl actionUrl = currentTabIndex >= 0 ? tabActionUrl(currentTabIndex) : QUrl{};
  const bool canFillPassword = !isActiveTabTor() && !isIncognito() && currentEngineView() != nullptr &&
      !currentEngineView()->isPrivateBrowsing() && !currentEngineView()->isLoading() &&
      !currentEngineView()->documentId().isEmpty() &&
      !CredentialVault::canonicalHttpsOrigin(actionUrl).isEmpty() &&
      CredentialVault::canonicalHttpsOrigin(currentEngineView()->url()) ==
          CredentialVault::canonicalHttpsOrigin(actionUrl) &&
      services_.profileService && services_.profileService->isPasswordAutofillEnabled() &&
      services_.profileService->credentialVault() &&
      services_.profileService->credentialVault()->hasMatchingCredential(actionUrl);
  enableForEngine(fillPassword, dalinira::engine::EngineCapability::PasswordAutofill, canFillPassword);
  QAction *history = menu.addAction(BrowserIcons::icon(BrowserIcon::History), I18n::text(QStringLiteral("menu.history")));
  addShortcutHint(history, QStringLiteral("history.open"));

  QMenu *bookmarksMenu = menu.addMenu(BrowserIcons::icon(BrowserIcon::Bookmark), I18n::text(QStringLiteral("menu.bookmarks")));
  QUrl bookmarkPage = currentTabUrl();
  if (auto *view = qobject_cast<dalinira::engine::GeckoEngineView *>(currentEngineView())) bookmarkPage = view->documentUrl();
  const bool savedPage = services_.profileService && services_.profileService->isBookmarked(bookmarkPage);
  connect(bookmarksMenu->addAction(BookmarkVisuals::icon(savedPage ? BrowserIcon::BookmarkEdit : BrowserIcon::BookmarkAdd), I18n::text(QStringLiteral("library.edit_bookmark"))), &QAction::triggered, this, &BrowserWindow::toggleCurrentBookmark);
  populateBookmarkLocationsMenu(bookmarksMenu);
  bookmarksMenu->addSeparator();
  QAction *toggleBar = bookmarksMenu->addAction(BookmarkVisuals::icon(BrowserIcon::BookmarksToolbar), I18n::text(QStringLiteral("menu.bookmarks_bar")));
  addShortcutHint(toggleBar, QStringLiteral("bookmarks.toggle_bar"));
  toggleBar->setCheckable(true);
  toggleBar->setChecked(bookmarkBarShownHere(isCurrentTabNewTab(), currentLayoutMode()));
  connect(toggleBar, &QAction::triggered, this, &BrowserWindow::toggleBookmarkBar);

  bookmarksMenu->addSeparator();
  QAction *importBookmarksAct = bookmarksMenu->addAction(BookmarkVisuals::icon(BrowserIcon::BookmarksImport), I18n::text(QStringLiteral("menu.import_bookmarks")));
  connect(importBookmarksAct, &QAction::triggered, this, [this] {
    if (!services_.profileService) return;
    const QString filePath = QFileDialog::getOpenFileName(this,
        I18n::text(QStringLiteral("bookmarks.import_title")),
        QDir::homePath(),
        I18n::text(QStringLiteral("settings.bookmarks.html_filter")));
    if (filePath.isEmpty()) return;
    showBookmarksLibrary();
    bookmarksLibrary_->importFromFile(filePath);
  });

  QAction *exportBookmarksAct = bookmarksMenu->addAction(BookmarkVisuals::icon(BrowserIcon::BookmarksExport), I18n::text(QStringLiteral("menu.export_bookmarks")));
  connect(exportBookmarksAct, &QAction::triggered, this, [this] {
    if (!services_.profileService) return;
    const QString filePath = QFileDialog::getSaveFileName(this,
        I18n::text(QStringLiteral("bookmarks.export_title")),
        QDir::homePath() + QStringLiteral("/bookmarks.html"),
        I18n::text(QStringLiteral("settings.bookmarks.html_filter")));
    if (filePath.isEmpty()) return;
    showBookmarksLibrary();
    bookmarksLibrary_->exportToFile(filePath);
  });

  QAction *downloads = menu.addAction(BrowserIcons::icon(BrowserIcon::Download), I18n::text(QStringLiteral("menu.downloads")));
  addShortcutHint(downloads, QStringLiteral("downloads.open"));

  menu.addSeparator();
  QMenu *zoom = menu.addMenu(BrowserIcons::icon(BrowserIcon::Zoom), I18n::text(QStringLiteral("menu.zoom")));
  QAction *zoomOut = zoom->addAction(QStringLiteral("−"));
  const qreal curZoom = currentEngineView() ? currentEngineView()->zoomFactor() : 1.0;
  QAction *zoomReset = zoom->addAction(QStringLiteral("%%%1").arg(qRound(curZoom * 100.0)));
  QAction *zoomIn = zoom->addAction(QStringLiteral("+"));
  const bool hasWebContent = currentEngineView() != nullptr;
  zoomOut->setEnabled(hasWebContent);
  zoomReset->setEnabled(hasWebContent);
  zoomIn->setEnabled(hasWebContent);
  addShortcutHint(zoomOut, QStringLiteral("zoom.out"));
  addShortcutHint(zoomReset, QStringLiteral("zoom.reset"));
  addShortcutHint(zoomIn, QStringLiteral("zoom.in"));

  menu.addSeparator();
  QAction *print = menu.addAction(BrowserIcons::icon(BrowserIcon::Print), I18n::text(QStringLiteral("menu.print")));
  print->setObjectName(QStringLiteral("printPageAction"));
  addShortcutHint(print, QStringLiteral("page.print"));
  enableForEngine(print, dalinira::engine::EngineCapability::Print, hasWebContent);
  connect(print, &QAction::triggered, this, &BrowserWindow::printCurrentPage);

  QAction *printPdf = menu.addAction(I18n::text(QStringLiteral("menu.print_pdf")));
  printPdf->setObjectName(QStringLiteral("printPdfAction"));
  enableForEngine(printPdf, dalinira::engine::EngineCapability::PrintToPdf, hasWebContent);
  connect(printPdf, &QAction::triggered, this, &BrowserWindow::printCurrentPageToPdf);

  QAction *find = menu.addAction(BrowserIcons::icon(BrowserIcon::Search), I18n::text(QStringLiteral("menu.find_in_page")));
  addShortcutHint(find, QStringLiteral("find.open"));
  find->setEnabled(hasWebContent);
  connect(find, &QAction::triggered, this, &BrowserWindow::showFindBar);

  QAction *translate = menu.addAction(BrowserIcons::icon(BrowserIcon::Language),
      I18n::text(QStringLiteral("menu.translate_page")));
  translate->setObjectName(QStringLiteral("translatePageAction"));
  QUrl currentUrl = currentEngineView() ? currentEngineView()->url() : QUrl{};
  if ((currentUrl.isEmpty() || !currentUrl.isValid())
      && currentTabIndex >= 0 && currentTabIndex < tabs_.size()) {
    currentUrl = tabs_[currentTabIndex].url;
  }
  enableForEngine(translate, dalinira::engine::EngineCapability::Translation, hasWebContent
      && (currentUrl.scheme() == QLatin1String("http") || currentUrl.scheme() == QLatin1String("https")));
  connect(translate, &QAction::triggered, this, &BrowserWindow::showTranslatePopup);

  QAction *save = menu.addAction(BrowserIcons::icon(BrowserIcon::Save), I18n::text(QStringLiteral("context.save_page_as")));
  save->setObjectName(QStringLiteral("savePageAction"));
  addShortcutHint(save, QStringLiteral("page.save"));
  enableForEngine(save, savePageCapability(), hasWebContent);
  connect(save, &QAction::triggered, this, &BrowserWindow::saveCurrentPage);

  QMenu *tools = menu.addMenu(BrowserIcons::icon(BrowserIcon::Tools), I18n::text(QStringLiteral("menu.other_tools")));
  QAction *reader = tools->addAction(I18n::text(QStringLiteral("menu.reader_mode")));
  reader->setEnabled(!isActiveTabTor() && hasWebContent && currentUrl.scheme().startsWith(QLatin1String("http")));
  connect(reader, &QAction::triggered, this, &BrowserWindow::showReaderMode);
  QAction *capture = tools->addAction(I18n::text(QStringLiteral("menu.capture_page")));
  capture->setEnabled(!isActiveTabTor() && hasWebContent);
  connect(capture, &QAction::triggered, this, &BrowserWindow::captureVisiblePage);

  QAction *extensionsSettings = tools->addAction(I18n::text(QStringLiteral("settings.category.extensions")));
  connect(extensionsSettings, &QAction::triggered, this, [this] {
    showSettings(SettingsPage::Category::Extensions);
  });

  auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
      dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
  const QPointer<dalinira::engine::GeckoSession> session(gecko ? gecko->session() : nullptr);
  if (!isIncognito() && session && session->isUBlockOriginInstalled()) {
    const QString title = QStringLiteral("uBlock Origin");
    auto *ubo = tools->addMenu(title);
    const auto manage = [this, session, title](const QString &operation) {
      if (!session || !session->isUBlockOriginInstalled()) return;
      auto *request = session->manageUBlockOrigin(operation);
      connect(request, &dalinira::engine::GeckoRequest::finished, this, [this, title](const QString &status) {
        if (status != QLatin1String("completed"))
          QMessageBox::warning(this, title, I18n::text(QStringLiteral("extensions.manage_failed")));
      });
    };
    const bool disabled = session->isUBlockOriginUserDisabled();
    auto *toggle = ubo->addAction(I18n::text(QStringLiteral("extensions.enabled")));
    toggle->setCheckable(true);
    toggle->setChecked(!disabled);
    connect(toggle, &QAction::triggered, this, [manage, disabled] {
      manage(disabled ? QStringLiteral("enable") : QStringLiteral("disable"));
    });
    auto *remove = ubo->addAction(I18n::text(QStringLiteral("common.remove")));
    connect(remove, &QAction::triggered, this, [this, manage, title] {
      if (QMessageBox::question(this, title, I18n::text(QStringLiteral("extensions.remove_ubo_confirm")),
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
        manage(QStringLiteral("uninstall"));
    });
  }

  menu.addSeparator();
  QAction *help = menu.addAction(BrowserIcons::icon(BrowserIcon::Help), I18n::text(QStringLiteral("menu.help"))); help->setEnabled(false);
  QAction *audioEffectsAction = menu.addAction(QIcon(QStringLiteral(":/side-widget-icons/sound-effects.svg")), I18n::text(QStringLiteral("menu.audio_effects")));
  QAction *eqPresetsAction = menu.addAction(QIcon(QStringLiteral(":/side-widget-icons/eq-presets.svg")), I18n::text(QStringLiteral("menu.eq_presets")));
  if (services_.profileService && !isIncognito()) {
    QAction *webApps = menu.addAction(BrowserIcons::icon(BrowserIcon::Grid), I18n::text(QStringLiteral("webapp.manage.title")));
    connect(webApps, &QAction::triggered, this, [this] { showSettings(SettingsPage::Category::WebApps); });
  }
  QAction *settings = menu.addAction(BrowserIcons::icon(BrowserIcon::Settings), I18n::text(QStringLiteral("menu.settings")));
  QAction *quit = menu.addAction(BrowserIcons::icon(BrowserIcon::Exit), I18n::text(QStringLiteral("menu.exit")));

  connect(newTab, &QAction::triggered, this, [this] { openConfiguredNewTab(); });
  connect(newWindow, &QAction::triggered, this, [this] {
    openNewWindow();
  });
  connect(incognito, &QAction::triggered, this, [this] {
    openIncognitoWindow();
  });
  connect(passwords, &QAction::triggered, this, &BrowserWindow::showPasswords);
  connect(fillPassword, &QAction::triggered, this, &BrowserWindow::fillCurrentPageFromVault);
  connect(history, &QAction::triggered, this, [this] { showSettings(SettingsPage::Category::History); });
  connect(downloads, &QAction::triggered, this, [this] { showDownloadsMenu(); });
  connect(zoomOut, &QAction::triggered, this, [this] { changeCurrentZoom(-0.1); });
  connect(zoomReset, &QAction::triggered, this, [this] { setCurrentZoom(1.0); });
  connect(zoomIn, &QAction::triggered, this, [this] { changeCurrentZoom(0.1); });
  connect(audioEffectsAction, &QAction::triggered, this, &BrowserWindow::showAudioEffects);
  connect(eqPresetsAction, &QAction::triggered, this, &BrowserWindow::showEqPresetBrowser);
  addShortcutHint(passwords, QStringLiteral("dalinira.passwords"));
  addShortcutHint(audioEffectsAction, QStringLiteral("dalinira.audio_effects"));
  addShortcutHint(settings, QStringLiteral("settings.open"));
  connect(settings, &QAction::triggered, this, [this] { showSettings(); });
  connect(quit, &QAction::triggered, qApp, &QCoreApplication::quit);

  const QPoint execPos = mainMenuBtn_ ? mainMenuBtn_->mapToGlobal(QPoint(0, mainMenuBtn_->height())) : QCursor::pos();
  menu.exec(execPos);
}

void BrowserWindow::showHistoryMenu() {
  if (!services_.profileService) return;
  QMenu menu(this);
  menu.setStyleSheet(QStringLiteral("QMenu{background:#1b232d;color:#e8eef5;border:1px solid #3a4857;border-radius:9px;padding:6px;} QMenu::item{min-height:25px;padding:5px 30px 5px 30px;border-radius:6px;} QMenu::item:disabled{color:#6f7b87;}"));

  QAction *openAllHistory = menu.addAction(BrowserIcons::icon(BrowserIcon::History),
      I18n::text(QStringLiteral("menu.show_full_history")) + shortcutMenuHint(QStringLiteral("history.open")));
  connect(openAllHistory, &QAction::triggered, this, [this] {
    showSettings(SettingsPage::Category::History);
  });
  menu.addSeparator();

  if (!isIncognito() && services_.profileService->hasClosedTabs()) {
    QAction *restoreTab = menu.addAction(BrowserIcons::icon(BrowserIcon::History),
        I18n::text(QStringLiteral("menu.reopen_closed_tab")) + shortcutMenuHint(QStringLiteral("tabs.reopen_closed")));
    connect(restoreTab, &QAction::triggered, this, &BrowserWindow::restoreLastClosedTab);
    menu.addSeparator();
  }

  const auto entries = services_.profileService->recentHistory();
  if (entries.isEmpty()) {
    QAction *empty = menu.addAction(I18n::text(QStringLiteral("menu.history_empty")));
    empty->setEnabled(false);
  } else {
    for (const auto &entry : entries.mid(0, std::min<qsizetype>(30, entries.size()))) {
      const QString label = entry.title.isEmpty() ? entry.url.host() : entry.title;
      QMenu *itemMenu = menu.addMenu(label.left(90));
      itemMenu->setStyleSheet(menu.styleSheet());
      QAction *openAct = itemMenu->addAction(I18n::text(QStringLiteral("menu.open")));
      openAct->setToolTip(QStringLiteral("%1\n%2").arg(entry.url.toDisplayString(), entry.visitedAt.toLocalTime().toString(QStringLiteral("dd.MM.yyyy HH:mm"))));
      connect(openAct, &QAction::triggered, this, [this, url = entry.url] {
        navigateCurrentTab(url);
      });
      QAction *openNewTabAct = itemMenu->addAction(I18n::text(QStringLiteral("menu.open_in_new_tab")));
      connect(openNewTabAct, &QAction::triggered, this, [this, url = entry.url] {
        addNewTab(url);
      });
      QAction *deleteAct = itemMenu->addAction(BrowserIcons::icon(BrowserIcon::Close), I18n::text(QStringLiteral("menu.delete_from_history")));
      connect(deleteAct, &QAction::triggered, this, [this, url = entry.url, visitedAt = entry.visitedAt] {
        if (services_.profileService) {
          services_.profileService->removeHistoryEntry(url, visitedAt);
        }
      });
    }
    menu.addSeparator();
    QAction *clear = menu.addAction(I18n::text(QStringLiteral("menu.clear_history")));
    connect(clear, &QAction::triggered, this, [this] {
      if (services_.profileService) services_.profileService->clearHistory();
    });
  }
  menu.exec(QCursor::pos());
}

void BrowserWindow::showDownloadsMenu() {
  showMediaDownloads();
}

void BrowserWindow::onTabContextMenuRequested(int index, const QPoint &globalPos) {
  closeActiveContentContextMenu();  // one context menu at a time
  if (index < 0 || index >= tabs_.size()) return;
  const auto &tab = tabs_[index];
  const uint64_t tabId = tab.id;

  QMenu menu(this);
  if (tab.isTor) {
    connect(menu.addAction(I18n::text(QStringLiteral("tor.context_new_tab"))), &QAction::triggered, this,
            [this] { openTorTab(); });
    connect(menu.addAction(I18n::text(QStringLiteral("tab.context.reload"))), &QAction::triggered, this,
            [this, tabId] {
      const int current = findIndexByTabId(tabId);
      if (current >= 0 && tabs_[current].engineView) tabs_[current].engineView->reload();
    });
    connect(menu.addAction(I18n::text(QStringLiteral("tab.context.close"))), &QAction::triggered, this,
            [this, tabId] { closeTab(findIndexByTabId(tabId)); });
    menu.exec(globalPos);
    return;
  }
  menu.setStyleSheet(QStringLiteral(
      "QMenu { background-color: #1b232d; color: #e8eef5; border: 1px solid #3a4857; border-radius: 9px; padding: 6px 4px; font-size: 13px; }"
      "QMenu::item { min-height: 25px; padding: 4px 26px 4px 12px; border-radius: 6px; margin: 1px 3px; }"
      "QMenu::item:selected { background-color: #2b3947; color: #ffffff; }"
      "QMenu::item:disabled { color: #6f7b87; background-color: transparent; }"
      "QMenu::separator { height: 1px; background-color: #33404d; margin: 5px 8px; }"
      "QMenu::icon { padding-left: 6px; }"
  ));

  // 1. Sağa yeni sekme
  QAction *newTabRight = menu.addAction(BrowserIcons::icon(BrowserIcon::NewTab), I18n::text(QStringLiteral("tab.context.new_tab_right")));
  connect(newTabRight, &QAction::triggered, this, [this, index] {
    openConfiguredNewTab(index + 1);
  });

  // 2. Mevcut sekmeyle yeni bölünmüş görünüm
  QAction *splitViewAction = menu.addAction(BrowserIcons::icon(BrowserIcon::Cards), I18n::text(QStringLiteral("tab.context.split_view")));
  splitViewAction->setEnabled(false);

  // 3. Sekmeyi yeni gruba ekle / Sekmeyi gruptan çıkar / Gruplar alt menüsü
  if (tab.groupId.has_value() && groupModel_ && groupModel_->hasGroup(*tab.groupId)) {
    QAction *ungroup = menu.addAction(BrowserIcons::icon(BrowserIcon::Grid), I18n::text(QStringLiteral("tab.context.ungroup")));
    connect(ungroup, &QAction::triggered, this, [this, tabId] {
      if (groupModel_) {
        const int idx = findIndexByTabId(tabId);
        if (idx >= 0 && tabs_[idx].groupId.has_value()) {
          const QUuid gid = *tabs_[idx].groupId;
          groupModel_->removeTabFromGroup(tabId);
          tabs_[idx].groupId = std::nullopt;
          if (groupModel_->groupTabCount(gid) == 0) {
            groupModel_->removeGroup(gid);
          }
          tabStrip_->update();
        }
      }
    });
  } else {
    const auto groups = groupModel_ ? groupModel_->allGroups() : QList<dalinira::desktop_tabs::TabGroup>{};
    if (groups.isEmpty()) {
      QAction *newGroup = menu.addAction(BrowserIcons::icon(BrowserIcon::Grid), I18n::text(QStringLiteral("tab.context.add_to_new_group")));
      connect(newGroup, &QAction::triggered, this, [this, tabId] {
        createGroupFromExistingTab(tabId);
      });
    } else {
      QMenu *groupSub = menu.addMenu(BrowserIcons::icon(BrowserIcon::Grid), I18n::text(QStringLiteral("tab.context.add_to_group")));
      groupSub->setStyleSheet(menu.styleSheet());
      QAction *createGroupAct = groupSub->addAction(I18n::text(QStringLiteral("tab.context.new_group")));
      connect(createGroupAct, &QAction::triggered, this, [this, tabId] {
        createGroupFromExistingTab(tabId);
      });
      groupSub->addSeparator();
      for (const auto &g : groups) {
        QString title = g.name.trimmed().isEmpty() ? I18n::text(QStringLiteral("tabgroup.unnamed")) : g.name;
        QAction *gAct = groupSub->addAction(title);
        const QUuid gid = g.id;
        connect(gAct, &QAction::triggered, this, [this, tabId, gid] {
          if (groupModel_) {
            const int idx = findIndexByTabId(tabId);
            if (idx >= 0) {
              tabs_[idx].groupId = gid;
              groupModel_->setTabGroup(tabId, gid);
              tabStrip_->update();
            }
          }
        });
      }
    }
  }

  // 4. Sekmeyi yeni pencereye taşı
  QAction *moveWindow = menu.addAction(BrowserIcons::icon(BrowserIcon::Window), I18n::text(QStringLiteral("tab.context.move_to_new_window")));
  moveWindow->setEnabled(tabs_.size() > 1 && canMoveTabToAnotherWindow(tabId));
  connect(moveWindow, &QAction::triggered, this, [this, tabId] {
    auto *newWin = createWindow(services_, this);
    newWin->show();
    transferTabTo(tabId, newWin, 0);
  });

  menu.addSeparator();

  // 5. Yeniden Yükle
  QAction *reloadAct = menu.addAction(I18n::text(QStringLiteral("tab.context.reload")));
  addShortcutHint(reloadAct, QStringLiteral("navigation.reload"));
  connect(reloadAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabs_[idx].engineView) {
      tabs_[idx].engineView->reload();
    }
  });

  // 6. Yinele
  QAction *duplicateAct = menu.addAction(I18n::text(QStringLiteral("tab.context.duplicate")));
  connect(duplicateAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0) {
      addNewTab(tabActionUrl(idx), idx + 1);
    }
  });

  // 7. Sabitle / Sabitlemeyi kaldır
  const bool isPinned = tab.isPinned;
  QAction *pinAct = menu.addAction(isPinned
      ? I18n::text(QStringLiteral("tab.context.unpin"))
      : I18n::text(QStringLiteral("tab.context.pin")));
  connect(pinAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0) {
      toggleTabPin(idx);
    }
  });

  // 8. Sitenin sesini kapat / Sitenin sesini aç
  const bool isMuted = tab.engineView && tab.engineView->isAudioMuted();
  QAction *muteAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Audio),
                                    isMuted
                                        ? I18n::text(QStringLiteral("tab.context.unmute"))
                                        : I18n::text(QStringLiteral("tab.context.mute")));
  // An engine page that cannot be muted gets no dead item.
  muteAct->setEnabled(!tab.engineView || tab.engineView->supportsAudioMute());
  connect(muteAct, &QAction::triggered, this, [this, tabId, isMuted] {
    const int idx = findIndexByTabId(tabId);
    if (idx < 0) return;
    const bool newMuted = !isMuted;
    if (auto *engineView = tabs_[idx].engineView.data()) {
      engineView->setAudioMuted(newMuted);
      tabStrip_->setTabAudible(idx, !newMuted && engineView->isAudible());
    }
  });

  // 8b. Uyku / Bellek: the shared tab sleeping actions.
  QMenu *sleepMenu = menu.addMenu(BrowserIcons::icon(BrowserIcon::Performance),
                                  I18n::text(QStringLiteral("tab.context.sleep_menu")));
  sleepMenu->setStyleSheet(menu.styleSheet());
  populateTabSleepMenu(sleepMenu, index);

  menu.addSeparator();

  const bool bookmarked = services_.profileService && services_.profileService->isBookmarked(tab.url);
  QAction *bookmarkAct = menu.addAction(BookmarkVisuals::icon(bookmarked ? BrowserIcon::BookmarkEdit : BrowserIcon::BookmarkAdd),
      I18n::text(QStringLiteral("library.edit_bookmark")));
  bookmarkAct->setObjectName(QStringLiteral("tabBookmarkAction"));
  bookmarkAct->setEnabled(tab.url.scheme() == QLatin1String("http") || tab.url.scheme() == QLatin1String("https"));
  connect(bookmarkAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx < 0) return;
    QUrl url = tabs_[idx].url;
    if (auto *view = qobject_cast<dalinira::engine::GeckoEngineView *>(tabs_[idx].engineView.data())) url = view->documentUrl();
    editBookmark(url, tabs_[idx].title);
  });

  // 10. Cihazıma gönder
  QAction *sendDeviceAct = menu.addAction(I18n::text(QStringLiteral("tab.context.send_to_device")));
  sendDeviceAct->setEnabled(false);

  menu.addSeparator();

  // 11. Sekmeleri dikey olarak göster
  QAction *verticalTabsAct = menu.addAction(I18n::text(QStringLiteral("tab.context.vertical_tabs")));
  verticalTabsAct->setEnabled(false);

  menu.addSeparator();

  // 12. Kapat
  QAction *closeAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Close),
      I18n::text(QStringLiteral("tab.context.close")) + shortcutMenuHint(QStringLiteral("tabs.close")));
  connect(closeAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0) {
      closeTab(idx);
    }
  });

  // Kapatılan sekmeyi yeniden aç
  QAction *reopenClosedAct = menu.addAction(BrowserIcons::icon(BrowserIcon::History),
      I18n::text(QStringLiteral("tab.context.reopen_closed")) + shortcutMenuHint(QStringLiteral("tabs.reopen_closed")));
  reopenClosedAct->setEnabled(!isIncognito() && services_.profileService && services_.profileService->hasClosedTabs());
  connect(reopenClosedAct, &QAction::triggered, this, &BrowserWindow::restoreLastClosedTab);

  // 13. Diğer sekmeleri kapat
  QAction *closeOthersAct = menu.addAction(I18n::text(QStringLiteral("tab.context.close_others")));
  closeOthersAct->setEnabled(tabs_.size() > 1);
  connect(closeOthersAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0) {
      closeOtherTabs(idx);
    }
  });

  // 14. Sağdaki sekmeleri kapat
  QAction *closeRightAct = menu.addAction(I18n::text(QStringLiteral("tab.context.close_right")));
  closeRightAct->setEnabled(index < tabs_.size() - 1);
  connect(closeRightAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0) {
      closeTabsToRight(idx);
    }
  });

  menu.exec(globalPos);
}

// Bookmark actions never mutate New Tab shortcuts.
void BrowserWindow::showBookmarkContextMenu(const QUrl &url, const QString &title, const QPoint &globalPos) {
  closeActiveContentContextMenu();
  QMenu menu(this); BookmarkVisuals::menu(&menu);
  if (url.isValid() && !url.isEmpty()) {
    connect(menu.addAction(BookmarkVisuals::icon(BrowserIcon::NewTab), I18n::text(QStringLiteral("bookmark.open_tab"))), &QAction::triggered, this, [this, url] { addNewTab(url); });
    connect(menu.addAction(BookmarkVisuals::icon(BrowserIcon::Window), I18n::text(QStringLiteral("bookmark.open_window"))), &QAction::triggered, this, [this, url] {
      auto *window = new BrowserWindow(services_); window->placeRelativeTo(this); window->addNewTab(url); window->show();
    });
    connect(menu.addAction(BookmarkVisuals::icon(BrowserIcon::Incognito), I18n::text(QStringLiteral("bookmark.open_incognito"))), &QAction::triggered, this, [this, url] { openIncognitoWindow(url); });
    connect(menu.addAction(BookmarkVisuals::icon(services_.profileService && services_.profileService->isBookmarked(url) ? BrowserIcon::BookmarkEdit : BrowserIcon::BookmarkAdd), I18n::text(QStringLiteral("library.edit_bookmark"))), &QAction::triggered, this, [this, url, title] { editBookmark(url, title); });
    connect(menu.addAction(BookmarkVisuals::icon(BrowserIcon::Clipboard), I18n::text(QStringLiteral("bookmark.copy"))), &QAction::triggered, this, [url] { QGuiApplication::clipboard()->setText(url.toString()); });
    connect(menu.addAction(BookmarkVisuals::icon(BrowserIcon::Trash), I18n::text(QStringLiteral("bookmark.delete"))), &QAction::triggered, this, [this, url] { if (services_.profileService) services_.profileService->removeBookmark(url); });
    menu.addSeparator();
  }
  connect(menu.addAction(BookmarkVisuals::icon(BrowserIcon::BookmarkAdd), I18n::text(QStringLiteral("library.new_bookmark"))), &QAction::triggered, this, [this] { editBookmark(QUrl{}); });
  connect(menu.addAction(BookmarkVisuals::icon(BrowserIcon::Folder), I18n::text(QStringLiteral("library.new_folder"))), &QAction::triggered, this, [this] {
    if (!services_.profileService) return;
    bool ok = false;
    const auto name = QInputDialog::getText(this, I18n::text(QStringLiteral("library.new_folder")), I18n::text(QStringLiteral("library.name")), QLineEdit::Normal, {}, &ok).trimmed();
    if (ok && !name.isEmpty() && !name.contains('/')) services_.profileService->createBookmarkFolder(QStringLiteral("toolbar/") + name);
  });
  auto *visibility = menu.addMenu(BookmarkVisuals::icon(BrowserIcon::BookmarksToolbar), I18n::text(QStringLiteral("menu.bookmarks_bar")));
  BookmarkVisuals::menu(visibility);
  using namespace dalinira::layout;
  for (auto mode : {BookmarkBarMode::AlwaysShow, BookmarkBarMode::NewTabOnly, BookmarkBarMode::AutoHideFloating, BookmarkBarMode::Never}) {
    QString key;
    switch (mode) {
      case BookmarkBarMode::AlwaysShow: key = QStringLiteral("settings.appearance.bookmarks_bar_always"); break;
      case BookmarkBarMode::NewTabOnly: key = QStringLiteral("settings.appearance.bookmarks_bar_new_tab"); break;
      case BookmarkBarMode::AutoHideFloating: key = QStringLiteral("settings.appearance.bookmarks_bar_floating"); break;
      case BookmarkBarMode::Never: key = QStringLiteral("settings.appearance.bookmarks_bar_never"); break;
    }
    auto *action = visibility->addAction(I18n::text(key)); action->setCheckable(true); action->setChecked(currentBookmarkBarMode(currentLayoutMode()) == mode);
    connect(action, &QAction::triggered, this, [mode] { setPersistedBookmarkBarMode(mode); applyBookmarkBarModeToAllWindows(); });
  }
  menu.exec(globalPos);
}

void BrowserWindow::populateTabSleepMenu(QMenu *sleepMenu, int index) {
  if (!sleepMenu || index < 0 || index >= tabs_.size()) return;
  const BrowserTabInfo &tab = tabs_[index];
  const uint64_t tabId = tab.id;
  auto *perf = services_.tabManager ? services_.tabManager->performanceManager() : nullptr;

  // Sleep and Wake follow the tab's real lifecycle state: exactly one of them
  // is available (neither on a tab that may not sleep, e.g. the current one).
  QAction *sleepAct = sleepMenu->addAction(I18n::text(QStringLiteral("tab.context.sleep_tab")));
  sleepAct->setObjectName(QStringLiteral("tab-sleep"));
  sleepAct->setEnabled(perf && perf->canSleepNow(tab.uuid));
  connect(sleepAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0) sleepTabAt(idx);
  });
  QAction *wakeAct = sleepMenu->addAction(I18n::text(QStringLiteral("tab.context.wake_tab")));
  wakeAct->setObjectName(QStringLiteral("tab-wake"));
  wakeAct->setEnabled(perf && perf->canWakeNow(tab.uuid));
  connect(wakeAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0) wakeTabAt(idx);
  });

  const QString site = dalinira::TabPerformanceManager::normalizeSitePattern(tab.url.host());
  const bool webSite = !tab.isInternal && dalinira::TabPerformanceManager::isSupportedWebScheme(tab.url);
  QAction *neverAct = sleepMenu->addAction(I18n::text(QStringLiteral("tab.context.never_sleep_site")));
  neverAct->setObjectName(QStringLiteral("tab-never-sleep-site"));
  neverAct->setCheckable(true);
  neverAct->setChecked(perf && webSite && perf->siteAllowlist().contains(site));
  neverAct->setEnabled(perf && webSite && !site.isEmpty());
  connect(neverAct, &QAction::toggled, this, [this, tabId](bool checked) {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0) setNeverSleepSite(idx, checked);
  });
  QAction *sleepOthersAct = sleepMenu->addAction(I18n::text(QStringLiteral("tab.context.sleep_other_tabs")));
  sleepOthersAct->setObjectName(QStringLiteral("tab-sleep-others"));
  sleepOthersAct->setEnabled(perf && tabs_.size() > 1);
  connect(sleepOthersAct, &QAction::triggered, this, [this, tabId] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0) sleepOtherTabs(idx);
  });
  sleepMenu->addSeparator();
  const int sleepingCount = perf ? perf->sleepingTabs().size() : 0;
  QAction *manageAct = sleepMenu->addAction(
      sleepingCount > 0
          ? I18n::text(QStringLiteral("tab.context.manage_sleeping_count")).arg(sleepingCount)
          : I18n::text(QStringLiteral("tab.context.manage_sleeping")));
  manageAct->setObjectName(QStringLiteral("tab-manage-sleeping"));
  connect(manageAct, &QAction::triggered, this, &BrowserWindow::showSleepingTabsManager);
}
