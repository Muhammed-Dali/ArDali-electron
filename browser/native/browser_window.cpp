#include "bookmarks/bookmark_visuals.h"
#include "bookmarks/bookmarks_library.h"
#include "bookmarks/bookmark_editor.h"
#include <QEventLoopLocker>
#include "core/proxy_policy.h"
#include <QDesktopServices>
#include <QDir>
#include <QDateTime>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QCompleter>
#include <QStandardItemModel>
#include <QAbstractItemView>
#include <QCursor>
#include <QToolTip>
#include <QGuiApplication>
#include <QRegion>
#include <QScreen>
#include "core/search_suggestion_service.h"
#include "core/suggestion_remove_delegate.h"
#include "newtab/new_tab_shortcuts.h"
#include "newtab/new_tab_suggest_command.h"
#include "core/search_engine_definition.h"
#include "core/default_browser_integration.h"
#include "core/startup_preferences.h"
#include "browser_window.h"
#include "passwords/lang_password_popup.h"
#include "webapp/web_app_panel_host.h"
#include "webapp/web_app_quick_launcher_settings.h"
#include "window/caption_button.h"
#include "browser_window_internal.h"
#include "engine/engine_backend.h"
#include "engine/engine_view.h"
#include "engine/gecko/gecko_backend.h"
#include "engine/x11_top_level_geometry.h"
#include "engine/gecko/gecko_session.h"
#include "engine/gecko/gecko_engine_view.h"
#include "engine/gecko/gecko_presentation_surface.h"
#include "tor/tor_jailed_gecko_host.h"
#include "tor/tor_new_tab_page.h"
#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
#include "engine/gecko/wayland/gecko_wayland_host_connection.h"
#include "engine/gecko/wayland/gecko_wayland_page_window.h"
#include "engine/gecko/wayland/gecko_wayland_subsurface_stacking.h"
#endif
#include "newtab/gecko_new_tab_controller.h"
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QImageReader>
#include <QBuffer>
#include <QProcess>
#include "i18n/i18n.h"
#include "i18n/language_manager.h"
#include "i18n/widget_i18n.h"
#include "onboarding/onboarding_view.h"
#include "onboarding/onboarding_manager.h"
#include "onboarding/browser_data_importer.h"
#include "onboarding/search_privacy_step.h"
#include "engine/engine_resolver.h"
#include "layout/browser_layout.h"
#include "layout/theme_catalog.h"
#include "desktop_tabs/tab_appearance.h"
#include "layout/bookmark_bar_controller.h"
#include "layout/browser_layout_controller.h"
#include "layout/browser_side_panel_controller.h"
#include "layout/navigation_controls_controller.h"
#include "layout/browser_side_panel.h"

using dalinira::i18n::LanguageManager;
using dalinira::i18n::I18n;

#include <QApplication>
#include <QHBoxLayout>
#include <QDialog>
#include <QDeadlineTimer>
#include <QFrame>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QLabel>
#include <QIcon>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
#include <QAction>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QMessageBox>
#include <QInputDialog>
#include <QMouseEvent>
#include <QProgressBar>
#include <QResizeEvent>
#include <QStackedWidget>
#include <QStyle>
#include <QPainter>
#include <QPainterPath>
#include <QParallelAnimationGroup>
#include <QGraphicsOpacityEffect>
#include <QPropertyAnimation>
#include <QSettings>
#include <QScopedValueRollback>
#include <QToolButton>
#include <QToolBar>
#include <QUrl>
#include <QScopeGuard>
#include <QUrlQuery>
#include <QJsonObject>
#include <memory>
#include <QJsonArray>
#include <QJsonDocument>
#include <QWindow>
#include <atomic>
#include <algorithm>
#include <utility>

#include "desktop_tabs/tab_drag_controller.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "desktop_tabs/tab_window_registry.h"
#include "desktop_tabs/tab_search_popup.h"
#include "desktop_tabs/tab_group_model.h"
#include "desktop_tabs/tab_group_popup.h"
#include "desktop_tabs/tab_group_launcher_popup.h"
#include "desktop_tabs/tab_hover_card.h"
#include "desktop_tabs/tab_performance_manager.h"
#include "desktop_tabs/tab_throbber.h"
#include "core/browser_icons.h"
#include "core/web_app_installer.h"
#include "core/browser_ui_metrics.h"
#include "core/address_input_resolver.h"
#include "core/domain_normalizer.h"
#include "core/composite_navigation_candidate_provider.h"
#include "core/history_candidate_provider.h"
#include "core/bookmark_candidate_provider.h"
#include "core/frequent_sites_candidate_provider.h"
#include "core/adult_content_protection.h"
#include "core/engine_ui_profile.h"
#include "newtab/new_tab_html.h"
#include "newtab/new_tab_background_store.h"
#include "newtab/new_tab_scheme.h"
#include "core/site_protection_service.h"
#include "passwords/credential_vault_manager.h"
#include "pulse/song_finder_settings_page.h"
#include "downloads/download_desktop_actions.h"
#include "downloads/download_toolbar_ui.h"
#include "downloads/download_ui_model.h"
#include "downloads/local_media_delivery.h"
#include "downloads/media_page_url_resolver.h"
#include "translate/translate_service.h"
#include "desktop_tabs/find_bar_widget.h"
#include "core/bookmark_bar_reorder.h"
#include <QShortcut>
#include <QCheckBox>
#include <QSignalBlocker>
#include <QtMath>
#include <cmath>
#include <QPrinter>
#include <QPrintDialog>
#include <QFileDialog>
#include <QPushButton>
#include <QTextBrowser>
#include <QVBoxLayout>

namespace {
static std::atomic<uint64_t> s_tabIdSequence{1};

class TorTabPage final : public QStackedWidget {
 public:
  using QStackedWidget::QStackedWidget;

 protected:
  void resizeEvent(QResizeEvent *event) override {
    // Match the Tor host's default letterbox grid so its rendered content
    // covers the entire nested Wayland buffer. The surrounding margins
    // belong to Qt and stay outside the embedded web viewport.
    const QSize available = event->size();
    const int horizontal = available.width() - stepped(available.width(), 200);
    const int vertical = available.height() - stepped(available.height(), 100);
    setContentsMargins(horizontal / 2, vertical / 2,
                       horizontal - horizontal / 2, vertical - vertical / 2);
    QStackedWidget::resizeEvent(event);
  }

 private:
  static int stepped(int dimension, int middleStep) {
    if (dimension <= 50) return dimension;
    // Keep in step with DaliNiraLetterboxMath.sys.mjs. Tor uses its default grid.
    const int step = dimension <= 500 ? 50 : dimension <= 1600 ? middleStep : 200;
    return dimension - dimension % step;
  }
};

bool startDetachedBrowserQuietly(const QString &program,
                                 const QStringList &arguments) {
  QProcess process;
  process.setProgram(program);
  process.setArguments(arguments);
  process.setStandardOutputFile(QProcess::nullDevice());
  process.setStandardErrorFile(QProcess::nullDevice());
  return process.startDetached();
}

// NOTE: isNewTabUrl is defined inline in browser_window_internal.h


QString navigationUrlKey(const QUrl &url) {
  if (!url.isValid()) return {};
  return url.adjusted(QUrl::NormalizePathSegments | QUrl::RemoveFragment | QUrl::StripTrailingSlash)
      .toString(QUrl::FullyEncoded);
}

// A new window's place when nothing is restored: a regular desktop browser
// window, not an edge-to-edge one. About two thirds of the
// work area wide and four fifths high, within 1350x900 and above the minimum
// size, centered on the screen under the pointer (logical pixels, so HiDPI
// screens get the same proportions).
QRect defaultWindowGeometry() {
  QScreen *screen = QGuiApplication::screenAt(QCursor::pos());
  if (!screen) screen = QGuiApplication::primaryScreen();
  const QRect available = screen ? screen->availableGeometry() : QRect(0, 0, 1280, 800);
  const int width = qBound(qMin(640, available.width()), available.width() * 2 / 3,
                           qMin(1350, available.width()));
  const int height = qBound(qMin(420, available.height()), available.height() * 4 / 5,
                            qMin(900, available.height()));
  QRect geometry(0, 0, width, height);
  geometry.moveCenter(available.center());
  return geometry;
}

const QString kMainWindowGeometryKey = QStringLiteral("browser/mainWindowGeometry");

// The available areas of all screens, the primary screen first.
QList<QRect> allAvailableAreas() {
  QList<QRect> areas;
  if (QScreen *primary = QGuiApplication::primaryScreen()) areas.append(primary->availableGeometry());
  for (QScreen *screen : QGuiApplication::screens()) {
    if (screen != QGuiApplication::primaryScreen()) areas.append(screen->availableGeometry());
  }
  if (areas.isEmpty()) areas.append(QRect(0, 0, 1280, 800));
  return areas;
}

constexpr int kCascadeOffset = 24;

void updateWindowCornerMask(QWidget *window) {
  // The supported product transport is X11. Its native shape clips the
  // foreign page and chrome together, without a translucent backing store.
  // Other platforms leave the outer shape to their compositor.
  if (QGuiApplication::platformName() != QLatin1String("xcb")) return;
  if (window->isMaximized() || window->isFullScreen()) {
    window->clearMask();
  } else {
    QPainterPath outline;
    outline.addRoundedRect(QRectF(window->rect()), 10, 10);
    window->setMask(QRegion(outline.toFillPolygon().toPolygon()));
  }
}
}  // namespace

QRect windowGeometryFittingAreas(const QRect &geometry, const QList<QRect> &areas,
                                 const QSize &minimum) {
  if (areas.isEmpty() || !geometry.isValid()) return geometry;
  // A window entirely inside the union of the screens is never touched, even
  // when it or its title strip spans two monitors.
  QRegion outside(geometry);
  for (const QRect &area : areas) outside -= area;
  if (outside.isEmpty()) return geometry;
  // Otherwise: the screen it overlaps most (else the one under its centre,
  // else the first, the primary), shrunk only where too large, then moved the
  // least needed to fit.
  QRect target = areas.first();
  qint64 best = 0;
  for (const QRect &area : areas) {
    const QRect part = geometry.intersected(area);
    const qint64 size = part.isValid() ? qint64(part.width()) * part.height() : 0;
    if (size > best) { best = size; target = area; }
  }
  if (best == 0) {
    for (const QRect &area : areas) {
      if (area.contains(geometry.center())) { target = area; break; }
    }
  }
  // No usable area to fit into: never an empty window.
  if (target.isEmpty()) return geometry;
  const int width = qMax(qMin(minimum.width(), target.width()), qMin(geometry.width(), target.width()));
  const int height = qMax(qMin(minimum.height(), target.height()), qMin(geometry.height(), target.height()));
  const int x = qBound(target.left(), geometry.x(), target.right() - width + 1);
  const int y = qBound(target.top(), geometry.y(), target.bottom() - height + 1);
  return QRect(x, y, width, height);
}

Qt::Edges windowResizeEdges(const QSize &size, const QPoint &pos, Qt::WindowStates state) {
  if (state & (Qt::WindowMaximized | Qt::WindowFullScreen)) return {};
  Qt::Edges edges;
  const int margin = 6;
  if (pos.x() <= margin) edges |= Qt::LeftEdge;
  if (pos.x() >= size.width() - margin) edges |= Qt::RightEdge;
  if (pos.y() <= margin) edges |= Qt::TopEdge;
  if (pos.y() >= size.height() - margin) edges |= Qt::BottomEdge;
  return edges;
}

void BrowserWindow::addInspectAction(QMenu &menu) {
  // Developer tools exist only where the engine declares them; the Gecko host
  // has none (no remote debugging is exposed), so no "Inspect" item is added.
  Q_UNUSED(menu);
}

void BrowserWindow::showContentContextMenu(std::unique_ptr<QMenu> menu, const QPoint &globalPos) {
  auto *source = currentEngineView();
  if (!source) {
    menu->exec(globalPos);
    return;
  }

  // Gecko pages belong to another native client (the host) whose menu
  // requests keep arriving while a menu is open. A nested exec() per
  // request left older menus alive beneath the latest one. Keep one owned
  // popup instead, and let Qt's normal popup input handling dismiss it.
  closeActiveContentContextMenu();
  if (auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget())) popup->close();
  QMenu *popup = menu.release();
  activeContentContextMenu_ = popup;
  popup->setObjectName(QStringLiteral("geckoContentContextMenu"));
  connect(popup, &QMenu::aboutToHide, popup, &QObject::deleteLater);
  connect(source, &dalinira::engine::EngineView::loadStarted, popup, &QMenu::close);
  connect(source, &dalinira::engine::EngineView::urlChanged, popup, &QMenu::close);
  connect(source, &dalinira::engine::EngineView::webProcessTerminated, popup, &QMenu::close);
  connect(source, &dalinira::engine::EngineView::contextMenuDismissRequested, popup, &QMenu::close);
  connect(source, &QObject::destroyed, popup, &QMenu::close);
  popup->popup(globalPos);
}

void BrowserWindow::scheduleProtectionReload() {
  // Policy changes reach Gecko synchronously from the settings signals (its
  // set_privacy_policy IPC), but the auto-reload signal fired before some of
  // them: a page reloaded under its old policy. Reload on the next turn,
  // once, for the page shown now: several signals of one change (the
  // shield's own request and the automatic one) collapse into one reload,
  // and a tab switched away from in between is left alone.
  if (protectionReloadPending_) return;
  protectionReloadPending_ = true;
  QPointer<dalinira::engine::EngineView> engineView = currentEngineView();
  QTimer::singleShot(0, this, [this, engineView] {
    protectionReloadPending_ = false;
    if (engineView && engineView == currentEngineView()) {
      engineView->reload();
    }
  });
}

void BrowserWindow::closeActiveContentContextMenu() {
  if (activeContentContextMenu_) activeContentContextMenu_->close();
}

void BrowserWindow::showLinkContextMenu(const QUrl &linkUrl, const QString &linkText, const QPoint &globalPos) {
  Q_UNUSED(linkText);
  auto ownedMenu = std::make_unique<QMenu>(this);
  QMenu &menu = *ownedMenu;
  menu.setStyleSheet(QStringLiteral(
      "QMenu { background-color: #1b232d; color: #e8eef5; border: 1px solid #3a4857; border-radius: 9px; padding: 6px 4px; font-size: 13px; }"
      "QMenu::item { min-height: 25px; padding: 4px 26px 4px 12px; border-radius: 6px; margin: 1px 3px; }"
      "QMenu::item:selected { background-color: #2b3947; color: #ffffff; }"
      "QMenu::item:disabled { color: #6f7b87; background-color: transparent; }"
      "QMenu::separator { height: 1px; background-color: #33404d; margin: 5px 8px; }"
      "QMenu::icon { padding-left: 6px; }"
  ));
  menu.setToolTipsVisible(true);  // why an engine-unsupported item is disabled

  // A link this menu opens goes through the same Adult Protection check as
  // the address bar (the host's page loads are checked on their own).
  QUrl openUrl = linkUrl;
  if (currentEngineView()) {
    const bool adultProtection = services_.profileService ? services_.profileService->isAdultContentProtectionEnabled() : true;
    if (adultProtection && dalinira::core::AdultContentProtectionService::instance().isBlocked(linkUrl))
      openUrl = QUrl(QStringLiteral("dalinira://blocked/adult"));
  }

  // 1. Bağlantıyı yeni sekmede aç
  QAction *openTabAct = menu.addAction(BrowserIcons::icon(BrowserIcon::NewTab), I18n::text(QStringLiteral("context.open_link_tab")));
  openTabAct->setObjectName(QStringLiteral("contextOpenLinkTabAction"));
  connect(openTabAct, &QAction::triggered, this, [this, openUrl] {
    int nextSlot = tabStrip() ? tabStrip()->currentIndex() + 1 : -1;
    addNewTab(openUrl, nextSlot, false, QString{}, false);
  });

  // 2. Bağlantıyı yeni pencerede aç
  QAction *openWinAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Window), I18n::text(QStringLiteral("context.open_link_window")));
  connect(openWinAct, &QAction::triggered, this, [this, openUrl] {
    auto *newWin = BrowserWindow::createWindow(services(), this);
    newWin->addNewTab(openUrl);
    newWin->show();
  });

  // 3. Bağlantıyı Gizli pencerede aç (only where the engine has private pages)
  if (currentEngineSupports(dalinira::engine::EngineCapability::PrivateProfile)) {
    QAction *incognitoAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Incognito), I18n::text(QStringLiteral("context.open_link_incognito")));
    incognitoAct->setObjectName(QStringLiteral("contextOpenLinkIncognitoAction"));
    connect(incognitoAct, &QAction::triggered, this, [this, openUrl] {
      openIncognitoWindow(openUrl);
    });
  }

  menu.addSeparator();

  // 4. Bağlantıyı farklı kaydet...: the engine's own download path
  QAction *saveAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Save), I18n::text(QStringLiteral("context.save_link_as")));
  saveAct->setObjectName(QStringLiteral("contextSaveLinkAction"));
  // Gecko's downloadUrl accepts only HTTP(S).
  const QString scheme = linkUrl.scheme();
  const bool supportedUrl = linkUrl.isValid() && !linkUrl.isEmpty() &&
      (scheme == QLatin1String("http") || scheme == QLatin1String("https"));
  enableForEngine(saveAct, dalinira::engine::EngineCapability::Downloads, supportedUrl);
  if (!supportedUrl && currentEngineSupports(dalinira::engine::EngineCapability::Downloads))
    saveAct->setToolTip(I18n::text(QStringLiteral("context.save_link_unavailable_url")));
  connect(saveAct, &QAction::triggered, this, [this, linkUrl] {
    if (auto *engineView = currentEngineView()) engineView->downloadUrl(linkUrl);
  });

  // 5. Bağlantı adresini kopyala
  QAction *copyAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Clipboard), I18n::text(QStringLiteral("context.copy_link_address")));
  connect(copyAct, &QAction::triggered, [linkUrl] {
    QGuiApplication::clipboard()->setText(linkUrl.toString());
  });

  QAction *bookmarkLink = menu.addAction(BookmarkVisuals::icon(services_.profileService && services_.profileService->isBookmarked(linkUrl) ? BrowserIcon::BookmarkEdit : BrowserIcon::BookmarkAdd), I18n::text(QStringLiteral("library.edit_bookmark")));
  connect(bookmarkLink, &QAction::triggered, this, [this, linkUrl] { editBookmark(linkUrl, linkUrl.host()); });

  menu.addSeparator();

  // 7. İncele
  addInspectAction(menu);

  showContentContextMenu(std::move(ownedMenu), globalPos);
}

void BrowserWindow::showSelectionContextMenu(const QString &selectedText, const QPoint &globalPos) {
  auto ownedMenu = std::make_unique<QMenu>(this);
  QMenu &menu = *ownedMenu;
  menu.setStyleSheet(QStringLiteral(
      "QMenu { background-color: #1b232d; color: #e8eef5; border: 1px solid #3a4857; border-radius: 9px; padding: 6px 4px; font-size: 13px; }"
      "QMenu::item { min-height: 25px; padding: 4px 26px 4px 12px; border-radius: 6px; margin: 1px 3px; }"
      "QMenu::item:selected { background-color: #2b3947; color: #ffffff; }"
      "QMenu::item:disabled { color: #6f7b87; background-color: transparent; }"
      "QMenu::separator { height: 1px; background-color: #33404d; margin: 5px 8px; }"
      "QMenu::icon { padding-left: 6px; }"
  ));

  if (!selectedText.isEmpty()) {
    QAction *copyAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Clipboard), I18n::text(QStringLiteral("context.copy")));
    copyAct->setShortcut(QKeySequence::Copy);
    connect(copyAct, &QAction::triggered, [selectedText] {
      QGuiApplication::clipboard()->setText(selectedText);
    });

    const QString engine = currentSearchEngine();
    const QString truncated = selectedText.length() > 24 ? selectedText.left(21) + QStringLiteral("...") : selectedText;
    QAction *searchAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Search),
                                        I18n::text(QStringLiteral("context.search_for")).arg(engine, truncated));
    connect(searchAct, &QAction::triggered, this, [this, selectedText] {
      int nextSlot = tabStrip() ? tabStrip()->currentIndex() + 1 : -1;
      addNewTab(QUrl(QStringLiteral("dalinira://newtab/")), nextSlot);
      navigateFromUserInput(selectedText);
    });

    menu.addSeparator();
  }

  addInspectAction(menu);

  showContentContextMenu(std::move(ownedMenu), globalPos);
}

void BrowserWindow::showEditableContextMenu(dalinira::engine::EngineView *view, int editFlags,
                                            const QPoint &globalPos) {
  if (!view || view != currentEngineView()) return;
  auto ownedMenu = std::make_unique<QMenu>(this);
  QMenu &menu = *ownedMenu;
  menu.setStyleSheet(QStringLiteral(
      "QMenu { background-color: #1b232d; color: #e8eef5; border: 1px solid #3a4857; border-radius: 9px; padding: 6px 4px; font-size: 13px; }"
      "QMenu::item { min-height: 25px; padding: 4px 26px 4px 12px; border-radius: 6px; margin: 1px 3px; }"
      "QMenu::item:selected { background-color: #2b3947; color: #ffffff; }"
      "QMenu::item:disabled { color: #6f7b87; background-color: transparent; }"
      "QMenu::separator { height: 1px; background-color: #33404d; margin: 5px 8px; }"
      "QMenu::icon { padding-left: 6px; }"
  ));
  const QPointer<dalinira::engine::EngineView> target(view);
  const auto add = [&menu, target](const QString &key, QKeySequence::StandardKey shortcut, bool enabled,
                                   const QString &command) {
    QAction *action = menu.addAction(I18n::text(key));
    action->setShortcut(shortcut);
    action->setShortcutContext(Qt::WidgetShortcut);  // a label only: the page owns the keys
    action->setEnabled(enabled);
    QObject::connect(action, &QAction::triggered, &menu, [target, command] {
      if (target) target->runContextMenuEdit(command);
    });
  };
  add(QStringLiteral("omnibox.context.undo"), QKeySequence::Undo, editFlags & dalinira::engine::EditCanUndo,
      QStringLiteral("undo"));
  menu.addSeparator();
  add(QStringLiteral("omnibox.context.cut"), QKeySequence::Cut, editFlags & dalinira::engine::EditCanCut,
      QStringLiteral("cut"));
  add(QStringLiteral("context.copy"), QKeySequence::Copy, editFlags & dalinira::engine::EditCanCopy,
      QStringLiteral("copy"));
  add(QStringLiteral("omnibox.context.paste"), QKeySequence::Paste,
      !QGuiApplication::clipboard()->text().isEmpty(), QStringLiteral("paste"));
  add(QStringLiteral("omnibox.context.delete"), QKeySequence::Delete, editFlags & dalinira::engine::EditCanDelete,
      QStringLiteral("delete"));
  menu.addSeparator();
  add(QStringLiteral("omnibox.context.select_all"), QKeySequence::SelectAll,
      editFlags & dalinira::engine::EditCanSelectAll, QStringLiteral("selectAll"));
  showContentContextMenu(std::move(ownedMenu), globalPos);
}

void BrowserWindow::showPageContextMenu(const QPoint &globalPos) {
  auto ownedMenu = std::make_unique<QMenu>(this);
  QMenu &menu = *ownedMenu;
  menu.setStyleSheet(QStringLiteral(
      "QMenu { background-color: #1b232d; color: #e8eef5; border: 1px solid #3a4857; border-radius: 9px; padding: 6px 4px; font-size: 13px; }"
      "QMenu::item { min-height: 25px; padding: 4px 26px 4px 12px; border-radius: 6px; margin: 1px 3px; }"
      "QMenu::item:selected { background-color: #2b3947; color: #ffffff; }"
      "QMenu::item:disabled { color: #6f7b87; background-color: transparent; }"
      "QMenu::separator { height: 1px; background-color: #33404d; margin: 5px 8px; }"
      "QMenu::icon { padding-left: 6px; }"
  ));

  bool canBack = false;
  bool canFwd = false;
  if (auto *ev = currentEngineView()) {
    canBack = ev->canGoBack();
    canFwd = ev->canGoForward();
  }

  QAction *backAct = menu.addAction(BrowserIcons::icon(BrowserIcon::ArrowLeft), I18n::text(QStringLiteral("context.back")));
  backAct->setEnabled(canBack);
  connect(backAct, &QAction::triggered, this, &BrowserWindow::onBackClicked);

  QAction *forwardAct = menu.addAction(I18n::text(QStringLiteral("context.forward")));
  forwardAct->setEnabled(canFwd);
  connect(forwardAct, &QAction::triggered, this, &BrowserWindow::onForwardClicked);

  QAction *reloadAct = menu.addAction(I18n::text(QStringLiteral("context.reload")));
  addShortcutHint(reloadAct, QStringLiteral("navigation.reload"));
  connect(reloadAct, &QAction::triggered, this, &BrowserWindow::onReloadOrStopClicked);

  menu.addSeparator();

  menu.setToolTipsVisible(true);  // why an engine-unsupported item is disabled

  QAction *savePageAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Save), I18n::text(QStringLiteral("context.save_page_as")));
  savePageAct->setObjectName(QStringLiteral("contextSavePageAction"));
  addShortcutHint(savePageAct, QStringLiteral("page.save"));
  enableForEngine(savePageAct, savePageCapability(), true);
  connect(savePageAct, &QAction::triggered, this, &BrowserWindow::saveCurrentPage);

  QAction *printAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Print), I18n::text(QStringLiteral("context.print")));
  printAct->setObjectName(QStringLiteral("contextPrintAction"));
  addShortcutHint(printAct, QStringLiteral("page.print"));
  enableForEngine(printAct, dalinira::engine::EngineCapability::Print, true);
  connect(printAct, &QAction::triggered, this, &BrowserWindow::printCurrentPage);

  QAction *captureAct = menu.addAction(I18n::text(QStringLiteral("context.capture_page")));
  connect(captureAct, &QAction::triggered, this, &BrowserWindow::captureVisiblePage);

  QAction *readerAct = menu.addAction(I18n::text(QStringLiteral("context.reader_mode")));
  const QUrl pageUrl = currentTabUrl();
  readerAct->setEnabled(pageUrl.scheme() == QLatin1String("http") || pageUrl.scheme() == QLatin1String("https"));
  connect(readerAct, &QAction::triggered, this, &BrowserWindow::showReaderMode);

  QAction *translateAct = menu.addAction(BrowserIcons::icon(BrowserIcon::Language),
      I18n::text(QStringLiteral("context.translate_page")));
  translateAct->setObjectName(QStringLiteral("contextTranslatePageAction"));
  enableForEngine(translateAct, dalinira::engine::EngineCapability::Translation,
                  pageUrl.scheme() == QLatin1String("http") || pageUrl.scheme() == QLatin1String("https"));
  connect(translateAct, &QAction::triggered, this, &BrowserWindow::showTranslatePopup);

  menu.addSeparator();

  QAction *viewSourceAct = menu.addAction(I18n::text(QStringLiteral("context.view_source")));
  addShortcutHint(viewSourceAct, QStringLiteral("page.view_source"));
  connect(viewSourceAct, &QAction::triggered, this, &BrowserWindow::viewCurrentPageSource);

  addInspectAction(menu);

  showContentContextMenu(std::move(ownedMenu), globalPos);
}

BrowserWindow::BrowserWindow(const BrowserServices &services, bool isCaptureShell, QWidget *parent)
    : QMainWindow(parent), services_(services), isCaptureShell_(isCaptureShell) {
  setObjectName(QStringLiteral("BrowserWindow"));
  setWindowFlag(Qt::FramelessWindowHint, true);
  setAttribute(Qt::WA_Hover, true);
  setMouseTracking(true);
  setMinimumSize(640, 420);
  setGeometry(defaultWindowGeometry());
  lastNormalSize_ = size();
  lastNormalGeometry_ = geometry();
  setProperty("daliniraRestoredSize", lastNormalSize_);

  currentWorkspaceEngine_ = dalinira::engine::EngineBackend::selectedEngineType();

  auto composite = std::make_unique<dalinira::core::CompositeNavigationCandidateProvider>(this);
  composite->addProvider(std::make_shared<dalinira::core::BookmarkCandidateProvider>(services_.profileService, services_.profileService, composite.get()));
  composite->addProvider(std::make_shared<dalinira::core::FrequentSitesCandidateProvider>(services_.profileService, services_.profileService, composite.get()));
  composite->addProvider(std::make_shared<dalinira::core::HistoryCandidateProvider>(services_.profileService, services_.profileService, composite.get()));
  composite->addProvider(std::make_shared<dalinira::core::BootstrapWellKnownSiteProvider>());
  candidateProvider_ = std::move(composite);

  setupUi();
  downloadUiModel_ = new DownloadUiModel(services_.profileService, services_.mediaDownload, this);
  downloadPopup_ = new DownloadPopup(downloadUiModel_, this);
  connect(downloadUiModel_, &DownloadUiModel::changed, this, [this] {
    updateDownloadToolbar();
    syncNewTabViews();
  });
  connect(downloadUiModel_, &DownloadUiModel::downloadStarted, this, [this](const QString &) {
    if (QApplication::activeWindow() == this || isActiveWindow()) showDownloadStartedAnimation();
  });
  connect(downloadUiModel_, &DownloadUiModel::downloadCompleted, this, [this](const QString &) {
    if (mediaDownload_) mediaDownload_->acknowledge(downloadAnimationsEnabled());
  });
  connect(downloadUiModel_, &DownloadUiModel::downloadFailed, this, [this](const QString &) {
    if (mediaDownload_) mediaDownload_->acknowledge(downloadAnimationsEnabled());
  });
  connect(downloadPopup_, &DownloadPopup::openDownloadsRequested, this,
          [this] { showMediaDownloads(); });
  connect(downloadPopup_, &DownloadPopup::openMediaDownloadRequested, this,
          [this](const QUrl &url) { showMediaDownloads(url, true); });
  connect(downloadPopup_, &DownloadPopup::openLocalMediaRequested, this,
          &BrowserWindow::openLocalMedia);
  updateDownloadToolbar();
  setupStyle();
  setupTabStripSignals();
  if (services_.tabManager && services_.tabManager->performanceManager()) {
    // Sleeping tabs look asleep in the strip.
    connect(services_.tabManager->performanceManager(), &dalinira::TabPerformanceManager::tabLifecycleStateChanged,
            this, [this](TabManager::TabId id, dalinira::TabLifecycleState) { syncTabSleepingIndicator(id); });
  }
  if (services_.profileService) {
    connect(services_.profileService, &BrowserProfileService::searchSuggestionsChanged, this, [this](bool) {
      syncNewTabViews();
      if (omnibox_->hasFocus()) updateOmniboxSuggestions(omnibox_->text());
    });
    connect(services_.profileService, &BrowserProfileService::searchEngineChanged, this, [this](const QString &) {
      services_.profileService->searchSuggestions()->cancel();
      syncNewTabViews();
      if (omnibox_->hasFocus()) updateOmniboxSuggestions(omnibox_->text());
    });
    connect(services_.profileService, &BrowserProfileService::downloadsChanged,
            this, &BrowserWindow::syncNewTabViews);
  }

  connect(&TabThrobber::instance(), &TabThrobber::throbberTick, this, &BrowserWindow::onThrobberTick);

  // Register in global registry for tab drag & attach
  dalinira::desktop_tabs::TabWindowRegistry::instance().registerWindow(this, tabStrip_);

  if (services_.privateProfileOwner) {
    // Keep the shared private profile alive until this window's page children
    // have been destroyed, including when its tabs move to another window.
    auto *lifetime = new QObject(this);
    connect(lifetime, &QObject::destroyed, [owner = services_.privateProfileOwner] {});
  }
  if (isCaptureShell_) {
    setProperty("daliniraDragCaptureShell", true);
  }

  if (qApp) {
    qApp->installEventFilter(this);
  }
}

BrowserWindow::~BrowserWindow() {
  if (auto *tor = torService()) tor->disconnect(this);
  if (torBackend_) {
    torBackend_->session()->disconnect(this);
    torBackend_->session()->forceStopHost(QStringLiteral("Tor window closed"));
  }
  if (hasOverrideCursor_) {
    QGuiApplication::restoreOverrideCursor();
    hasOverrideCursor_ = false;
  }
  if (qApp) {
    qApp->removeEventFilter(this);
  }
  // The load line's position filters watch widgets that outlive this body.
  if (bodyContainer_) bodyContainer_->removeEventFilter(this);
  if (centralWidget()) centralWidget()->removeEventFilter(this);
  progressBar_ = nullptr;
  if (hoverCard_) {
    hoverCard_->hideCard();
    delete hoverCard_;
    hoverCard_ = nullptr;
  }
  tabSessionGrants_.clear();
  dalinira::desktop_tabs::TabWindowRegistry::instance().unregisterWindow(this);
}

void BrowserWindow::setupUi() {
  using Metrics = dalinira::ui::BrowserChromeMetrics;

  auto *central = new QWidget(this);
  central->setObjectName(QStringLiteral("centralRoot"));
  central->setMouseTracking(true);
  auto *rootLayout = new QVBoxLayout(central);
  rootLayout->setContentsMargins(0, 0, 0, 0);
  rootLayout->setSpacing(0);

  // 1. Chrome Unified Titlebar / Top Bar
  topBar_ = new QWidget(central);
  topBar_->setObjectName(QStringLiteral("topBar"));
  topBar_->setFixedHeight(Metrics::topBarHeight);
  topBar_->setMouseTracking(true);
  auto *topLayout = new QHBoxLayout(topBar_);
  topLayout->setContentsMargins(Metrics::spacingMedium, 0, 0, 0);
  topLayout->setSpacing(Metrics::spacingSmall);

  // Tab Search Button (Chrome top-left)
  tabSearchBtn_ = new QToolButton(topBar_);
  tabSearchBtn_->setObjectName(QStringLiteral("tabSearchBtn"));
  tabSearchBtn_->setText(QString::fromUtf8("⌵"));
  tabSearchBtn_->setToolTip(shortcutTooltip(QStringLiteral("toolbar.search_tabs"), QStringLiteral("tabs.search")));
  tabSearchBtn_->setFixedSize(Metrics::tabSearchButtonSize,
                              Metrics::tabSearchButtonSize);
  connect(tabSearchBtn_, &QToolButton::clicked, this, &BrowserWindow::toggleTabSearchPopup);
  topLayout->addWidget(tabSearchBtn_, 0, Qt::AlignVCenter);

  // Every keyboard shortcut comes from KeyboardShortcutService: one QShortcut
  // per action, rebound in place when the user changes it in Settings.
  setupBrowserShortcuts();

  // Tab Strip (TabStripWidget)
  tabStrip_ = new dalinira::desktop_tabs::TabStripWidget(topBar_);
  tabStrip_->setObjectName(QStringLiteral("tabStrip"));
  tabStrip_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  groupModel_ = new dalinira::desktop_tabs::TabGroupModel(this);
  tabStrip_->setGroupModel(groupModel_);
  connect(tabStrip_, &dalinira::desktop_tabs::TabStripWidget::groupChipClicked,
          this, [this](const QUuid &groupId, const QPoint &globalPos) {
    showTabGroupPopup(groupId, globalPos);
  });
  topLayout->addWidget(tabStrip_, 1, Qt::AlignBottom);

  // Window Caption Controls (Chrome top-right: Minimize, Maximize, Close)
  auto *captionBox = new QWidget(topBar_);
  captionBox->setObjectName(QStringLiteral("captionBox"));
  captionBox->setFixedHeight(Metrics::topBarHeight);
  auto *captionLayout = new QHBoxLayout(captionBox);
  captionLayout->setContentsMargins(0, 0, 0, 0);
  captionLayout->setSpacing(0);

  using dalinira::window_chrome::CaptionButton;
  minBtn_ = new CaptionButton(CaptionButton::Kind::Minimize, captionBox);
  minBtn_->setObjectName(QStringLiteral("captionMinimize"));
  minBtn_->setToolTip(I18n::text(QStringLiteral("toolbar.minimize")));
  minBtn_->setAccessibleName(I18n::text(QStringLiteral("toolbar.minimize")));
  minBtn_->setFixedSize(Metrics::captionCellWidth, Metrics::topBarHeight);

  maxBtn_ = new CaptionButton(CaptionButton::Kind::Maximize, captionBox);
  maxBtn_->setObjectName(QStringLiteral("captionMaximize"));
  maxBtn_->setToolTip(I18n::text(QStringLiteral("toolbar.maximize")));
  maxBtn_->setAccessibleName(I18n::text(QStringLiteral("toolbar.maximize")));
  maxBtn_->setFixedSize(Metrics::captionCellWidth, Metrics::topBarHeight);

  closeBtn_ = new CaptionButton(CaptionButton::Kind::Close, captionBox);
  closeBtn_->setObjectName(QStringLiteral("captionClose"));
  closeBtn_->setToolTip(I18n::text(QStringLiteral("common.close")));
  closeBtn_->setAccessibleName(I18n::text(QStringLiteral("common.close")));
  closeBtn_->setFixedSize(Metrics::captionCellWidth, Metrics::topBarHeight);

  captionLayout->addWidget(minBtn_);
  captionLayout->addWidget(maxBtn_);
  captionLayout->addWidget(closeBtn_);
  topLayout->addWidget(captionBox, 0, Qt::AlignTop | Qt::AlignRight);

  rootLayout->addWidget(topBar_);

  // Connect Window Caption Buttons
  connect(minBtn_, &QAbstractButton::clicked, this, &BrowserWindow::onMinimizeClicked);
  connect(maxBtn_, &QAbstractButton::clicked, this, &BrowserWindow::onMaximizeRestoreClicked);
  connect(closeBtn_, &QAbstractButton::clicked, this, &BrowserWindow::onCloseWindowClicked);

  // 2. Navigation Bar
  navBar_ = new QWidget(central);
  navBar_->setObjectName(QStringLiteral("navBar"));
  navBar_->setFixedHeight(Metrics::navigationBarHeight);
  auto *navLayout = new QHBoxLayout(navBar_);
  navLayout->setContentsMargins(Metrics::spacingMedium, (Metrics::navigationBarHeight - Metrics::navigationButtonSize) / 2, Metrics::spacingMedium, (Metrics::navigationBarHeight - Metrics::navigationButtonSize) / 2);
  navLayout->setSpacing(Metrics::spacingSmall);

  const auto configureNavigationButton = [](QToolButton *button) {
    button->setFixedSize(Metrics::navigationButtonSize,
                         Metrics::navigationButtonSize);
    button->setIconSize(QSize(Metrics::navigationIconSize,
                              Metrics::navigationIconSize));
  };

  backBtn_ = new QToolButton(navBar_);
  backBtn_->setObjectName(QStringLiteral("backBtn"));
  backBtn_->setIcon(BrowserIcons::backIcon());
  backBtn_->setToolTip(shortcutTooltip(QStringLiteral("toolbar.back"), QStringLiteral("navigation.back")));
  backBtn_->setEnabled(false);
  configureNavigationButton(backBtn_);
  navLayout->addWidget(backBtn_);

  forwardBtn_ = new QToolButton(navBar_);
  forwardBtn_->setObjectName(QStringLiteral("forwardBtn"));
  forwardBtn_->setIcon(BrowserIcons::forwardIcon());
  forwardBtn_->setToolTip(shortcutTooltip(QStringLiteral("toolbar.forward"), QStringLiteral("navigation.forward")));
  forwardBtn_->setEnabled(false);
  configureNavigationButton(forwardBtn_);
  navLayout->addWidget(forwardBtn_);

  reloadBtn_ = new QToolButton(navBar_);
  reloadBtn_->setObjectName(QStringLiteral("reloadBtn"));
  reloadBtn_->setIcon(BrowserIcons::reloadIcon());
  reloadBtn_->setToolTip(shortcutTooltip(QStringLiteral("toolbar.reload"), QStringLiteral("navigation.reload")));
  configureNavigationButton(reloadBtn_);
  navLayout->addWidget(reloadBtn_);

  bookmarkBtn_ = new QToolButton(navBar_);
  bookmarkBtn_->setObjectName(QStringLiteral("bookmark-button"));
  bookmarkBtn_->setIcon(BrowserIcons::bookmarkIcon(false));
  bookmarkBtn_->setToolTip(I18n::text(QStringLiteral("toolbar.bookmark_add")));
  configureNavigationButton(bookmarkBtn_);
  bookmarkBtn_->setIconSize(QSize(24, 24));

  // Google Search / Omnibox
  omnibox_ = new QLineEdit(navBar_);
  omnibox_->setObjectName(QStringLiteral("omnibox"));
  omnibox_->setAccessibleName(I18n::text(QStringLiteral("shortcuts.action.navigation_focus_address")));
  omnibox_->setPlaceholderText(searchEnginePlaceholder(currentSearchEngine()));
  omnibox_->setClearButtonEnabled(true);
  omnibox_->setFixedHeight(Metrics::omniboxHeight);
  omnibox_->setMaximumWidth(1100);
  omnibox_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  // DaliNira's own address-bar menu (edit actions, paste and go/search, search
  // engines) instead of QLineEdit's standard one.
  omnibox_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(omnibox_, &QWidget::customContextMenuRequested, this, &BrowserWindow::showOmniboxContextMenu);
  searchEngineAction_ = omnibox_->addAction(BrowserIcons::searchEngineIcon(currentSearchEngine()), QLineEdit::LeadingPosition);
  searchEngineAction_->setToolTip(I18n::text(QStringLiteral("toolbar.search_engine")).arg(currentSearchEngine()));
  connect(searchEngineAction_, &QAction::triggered, this, [this] {
    toggleSiteControlsBubble();
  });
  translateAction_ = omnibox_->addAction(BrowserIcons::icon(BrowserIcon::Language), QLineEdit::TrailingPosition);
  translateAction_->setObjectName(QStringLiteral("translateAction"));
  translateAction_->setToolTip(I18n::text(QStringLiteral("toolbar.translate_page")));
  translateAction_->setVisible(false);
  connect(translateAction_, &QAction::triggered, this, [this] {
    if (translateBubble_ && translateBubble_->isVisible()) {
      dismissTranslateBubble();
    } else {
      showTranslatePopup();
    }
  });
  // An installable web app (web-app-v1): install the site as an app, as in
  // Chrome and Brave.
  installAppAction_ = omnibox_->addAction(BrowserIcons::icon(BrowserIcon::WebAppInstall), QLineEdit::TrailingPosition);
  installAppAction_->setObjectName(QStringLiteral("installAppAction"));
  installAppAction_->setVisible(false);
  connect(installAppAction_, &QAction::triggered, this, &BrowserWindow::showWebAppPopup);
  if (services_.profileService) {
    connect(services_.profileService, &BrowserProfileService::searchEngineChanged, this, [this](const QString &) {
      updateSearchEngineIcon();
    });
  }
  // Brave-style: the bookmark button and the address field sit centred in the
  // toolbar; the space beyond the field's maximum width is shared equally on
  // both sides. The spacers have no stretch of their own: below that maximum
  // the field takes all the room and the buttons keep their 4px spacing
  // (stretch 1 against the field's 10 opened a width-dependent gap).
  navLayout->addStretch(0);
  navLayout->addWidget(bookmarkBtn_);
  navLayout->addWidget(omnibox_, 10);
  navLayout->addStretch(0);

  // Feature buttons in Toolbar
  zoomButton_ = new QToolButton(navBar_);
  zoomButton_->setObjectName(QStringLiteral("zoomButton"));
  zoomButton_->setIcon(BrowserIcons::icon(BrowserIcon::Zoom));
  zoomButton_->setToolTip(I18n::text(QStringLiteral("toolbar.zoom")));
  configureNavigationButton(zoomButton_);
  zoomButton_->hide();
  navLayout->addWidget(zoomButton_);

  findButton_ = new QToolButton(navBar_);
  findButton_->setObjectName(QStringLiteral("findInPageButton"));
  findButton_->setIcon(BrowserIcons::icon(BrowserIcon::FindInPage));
  findButton_->setToolTip(I18n::text(QStringLiteral("toolbar.find_in_page")));
  configureNavigationButton(findButton_);
  connect(findButton_, &QToolButton::clicked, this, &BrowserWindow::showFindBar);
  // The find popup hangs under this button; follow it when the toolbar reflows.
  findButton_->installEventFilter(this);
  navLayout->addWidget(findButton_);

  auto *siteProtection = services_.profileService ? services_.profileService->siteProtection() : nullptr;

  extensionActionButton_ = new QToolButton(navBar_);
  extensionActionButton_->setObjectName(QStringLiteral("ublockOriginButton"));
  configureNavigationButton(extensionActionButton_);
  extensionActionButton_->hide();
  navLayout->addWidget(extensionActionButton_);
  connect(extensionActionButton_, &QToolButton::clicked, this, [this] {
    if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(currentEngineView()))
      gecko->clickExtensionAction();
  });

  // Pulse (Song recognition) Button
  pulseButton_ = new PulseToolbarButton(services_.songRecognition, services_.songFinderSettings, navBar_);
  configureNavigationButton(pulseButton_);
  navLayout->addWidget(pulseButton_);

  // Unified Downloads entry point; media analysis remains opt-in/event-driven.
  mediaDownload_ = new DownloadToolbarButton(navBar_);
  mediaDownload_->setObjectName(QStringLiteral("mediaDownloadButton"));
  configureNavigationButton(mediaDownload_);
  navLayout->addWidget(mediaDownload_);

  // Password Manager Button
  passwordsBtn_ = new QToolButton(navBar_);
  passwordsBtn_->setObjectName(QStringLiteral("passwordsButton"));
  passwordsBtn_->setIcon(BrowserIcons::icon(BrowserIcon::LangPassword));
  passwordsBtn_->setToolTip(QStringLiteral("Lang Password"));
  configureNavigationButton(passwordsBtn_);
  navLayout->addWidget(passwordsBtn_);

  // Tor Network Button (OFF by default; zero Tor processes started until explicitly enabled)
  if (!services_.torService) {
    ownedTorService_ = new dalinira::tor::TorBrowserService(this);
  }
  if (auto *tor = torService()) {
    // Tor tabs run on their own private compositor inside this process, which
    // needs Qt on a native Wayland connection (never X11/XWayland).
    bool nativeWayland = false;
#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
    auto *wayland = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>() : nullptr;
    nativeWayland = QGuiApplication::platformName().startsWith(QLatin1String("wayland")) && wayland &&
                    wayland->display() != nullptr;
#endif
    if (!nativeWayland && QGuiApplication::platformName() != QLatin1String("offscreen")) {
      tor->setTorTabsUnavailableReason(I18n::text(QStringLiteral("tor.wayland_required")));
    }
  }
  torButton_ = new dalinira::tor::TorToolbarButton(torService(), navBar_);
  configureNavigationButton(torButton_);
  navLayout->addWidget(torButton_);
  connect(torButton_, &dalinira::tor::TorToolbarButton::newTorTabRequested, this, [this] {
    openTorTab();
  });
  if (auto *tor = torService()) {
    connect(tor, &dalinira::tor::TorBrowserService::stateChanged, this,
            [this](dalinira::tor::TorSessionState state) {
      if (state == dalinira::tor::TorSessionState::Disabled) {
        stopTorTabSession({});
        closeTorTabs();
      }
      updateTorTabVisuals();
    });
    connect(tor, &dalinira::tor::TorBrowserService::failClosedNotified, this,
            [this](const QString &reason) { stopTorTabSession(reason); });
    connect(tor, &dalinira::tor::TorBrowserService::newIdentityCompleted, this, [this] {
      stopTorTabSession({});
      if (closeTorTabs(true)) openTorTab();
    });
  }

  // Main Menu (Hamburger) Button
  mainMenuBtn_ = new QToolButton(navBar_);
  mainMenuBtn_->setObjectName(QStringLiteral("mainMenuButton"));
  mainMenuBtn_->setText(QString::fromUtf8("☰"));
  mainMenuBtn_->setToolTip(I18n::text(QStringLiteral("toolbar.main_menu")));
  configureNavigationButton(mainMenuBtn_);
  navLayout->addWidget(mainMenuBtn_);
  connectExtensionUpdateNotices();

  rootLayout->addWidget(navBar_);

  // Bookmark Bar (Under navigation bar)
  bookmarkBar_ = new QToolBar(central);
  bookmarkBar_->setObjectName(QStringLiteral("bookmark-bar"));
  bookmarkBar_->setMovable(false);
  bookmarkBar_->setIconSize(QSize(Metrics::bookmarkIconSize,
                                  Metrics::bookmarkIconSize));
  bookmarkBar_->setFixedHeight(Metrics::bookmarkBarHeight);
  bookmarkBar_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  if (bookmarkBar_->layout()) {
    bookmarkBar_->layout()->setContentsMargins(6, 0, 6, 0);
    bookmarkBar_->layout()->setSpacing(3);
  }
  bookmarkBar_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(bookmarkBar_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
    showBookmarkContextMenu(QUrl(), QString(), bookmarkBar_->mapToGlobal(pos));
  });
  // Bookmark order belongs to the library and never reorders New Tab shortcuts.
  bookmarkReorder_ = new BookmarkBarReorder(bookmarkBar_, [this](const QUrl &url, int toIndex) {
    if (services_.profileService) services_.profileService->moveBookmark(url, toIndex);
  }, this);
  rootLayout->addWidget(bookmarkBar_);

  renderBookmarks();
  bookmarkBar_->setVisible(false);
  updateBookmarkBarVisibility();

  // 3. Thin loading progress bar (Chrome blue accent)
  // The load indicator is a line over the bottom edge of the chrome, a child
  // of the root widget and not part of its layout: showing or hiding it never
  // moves the page area (a native child window that would have to relayout).
  progressBar_ = new QProgressBar(central);
  progressBar_->setObjectName(QStringLiteral("loadProgressBar"));
  progressBar_->setFixedHeight(Metrics::progressLineHeight);
  progressBar_->setTextVisible(false);
  progressBar_->setRange(0, 100);
  progressBar_->hide();

  // 3b. Tor Tab Visual Separation Banner (hidden for normal tabs; shown only on Tor tabs)
  torBanner_ = new dalinira::tor::TorTabBanner(torService(), central);
  torBanner_->hide();
  rootLayout->addWidget(torBanner_);

  // 4. Main Body Container (SidePanel & Page Content Stack)
  bodyContainer_ = new QWidget(central);
  bodyContainer_->setObjectName(QStringLiteral("bodyContainer"));
  bodyLayout_ = new QHBoxLayout(bodyContainer_);
  bodyLayout_->setContentsMargins(0, 0, 0, 0);
  bodyLayout_->setSpacing(0);

  sidePanel_ = new dalinira::layout::BrowserSidePanel(bodyContainer_);
  sidePanel_->hide();

  pageStack_ = new QStackedWidget(bodyContainer_);
  pageStack_->setObjectName(QStringLiteral("pageStack"));
  pageStack_->setStyleSheet(QStringLiteral("#pageStack { background-color: #07111f; }"));
  bodyLayout_->addWidget(pageStack_, 1);
  sidePanel_->setBackdropPageArea(pageStack_);

  rootLayout->addWidget(bodyContainer_, 1);
  bodyContainer_->installEventFilter(this);
  central->installEventFilter(this);

  layoutController_ = new dalinira::layout::BrowserLayoutController(
      this, bodyContainer_, bodyLayout_, sidePanel_, pageStack_, topBar_, tabStrip_, navBar_, this);
  if (currentWorkspaceEngine_ == dalinira::engine::EngineType::Gecko)
    layoutController_->setNativeOverlayHost(this);
  const QPointer<BrowserProfileService> panelProfile(services_.profileService);
  sidePanelController_ = new dalinira::layout::BrowserSidePanelController(
      sidePanel_, layoutController_, [panelProfile] {
        return panelProfile && panelProfile->newTabBackgroundStore()
            ? panelProfile->newTabBackgroundStore()->managedImagePath() : QString();
      }, this);
  dalinira::layout::NavigationControlsController::Controls controls;
  controls.navigationBar = navBar_;
  controls.topBar = topBar_;
  controls.address = omnibox_;
  controls.back = backBtn_;
  controls.forward = forwardBtn_;
  controls.reload = reloadBtn_;
  controls.bookmark = bookmarkBtn_;
  controls.menu = mainMenuBtn_;
  controls.minimize = minBtn_;
  controls.maximize = maxBtn_;
  controls.close = closeBtn_;
  navigationControls_ = new dalinira::layout::NavigationControlsController(controls, sidePanel_, layoutController_, this);
  applyLayoutMode(dalinira::layout::BrowserSidePanelController::initialLayoutMode());

  // The bookmarks bar keeps its row under the navigation bar, or floats over
  // the top of the page (auto-hide mode) without resizing it.
  bookmarkBarController_ = new dalinira::layout::BookmarkBarController(
      bookmarkBar_, rootLayout, navBar_, bodyContainer_, pageStack_, this);
  connect(bookmarkReorder_, &BookmarkBarReorder::dragActiveChanged, bookmarkBarController_,
          &dalinira::layout::BookmarkBarController::setDragActive);
  // A Gecko page is the host's foreign X11 window: as the window's other
  // overlays (keepOverlayAboveNativePage), the floating bar is a native child
  // of the window, stacked above it.
  if (currentWorkspaceEngine_ == dalinira::engine::EngineType::Gecko)
    bookmarkBarController_->setNativeOverlayHost(this);
  applyBookmarkBarPresentation();

  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::tabSelected, this, &BrowserWindow::switchTab);
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::tabCloseRequested, this, &BrowserWindow::closeTab);
  // The panel's pin toggle flips the shared auto-hide preference.
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::pinToggleRequested, this, [this] {
    if (layoutController_) applySidePanelAutoHideToAllWindows(layoutController_->isPinned());
  });
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::tabContextMenuRequested,
          this, &BrowserWindow::onTabContextMenuRequested);
  // A side tab's hover card is the classic strip's card (same memory lines).
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::tabHovered, this, &BrowserWindow::onTabHovered);
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::tabHoverLeave, this, &BrowserWindow::onTabHoverLeave);
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::tabMoved, this, &BrowserWindow::moveTab);
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::tabDetachRequested,
          this, [this](int index, const QPoint &globalPosition) {
    if (index < 0 || index >= tabs_.size() || !canMoveTabToAnotherWindow(tabs_[index].id)) return;

    QScreen *screen = QGuiApplication::screenAt(globalPosition);
    if (!screen) screen = QGuiApplication::primaryScreen();
    const QRect available = screen ? screen->availableGeometry()
                                   : QRect(0, 0, 1200, 800);
    const int minimumWidth = qMin(720, available.width());
    const int maximumWidth = qMin(1200, available.width());
    const int minimumHeight = qMin(520, available.height());
    const int maximumHeight = qMin(800, available.height());
    const QSize detachedSize(
        qBound(minimumWidth, available.width() * 3 / 5, maximumWidth),
        qBound(minimumHeight, available.height() * 3 / 5, maximumHeight));
    QPoint detachedPosition = globalPosition - QPoint(detachedSize.width() / 3, 28);
    detachedPosition.setX(qBound(available.left(), detachedPosition.x(),
                                 available.right() - detachedSize.width() + 1));
    detachedPosition.setY(qBound(available.top(), detachedPosition.y(),
                                 available.bottom() - detachedSize.height() + 1));

    auto *destination = createWindow(services_);
    destination->resize(detachedSize);
    destination->move(detachedPosition);

    destination->show();
    if (!transferSidePanelTabTo(tabs_[index].id, destination, 0)) {
      destination->close();  // deletes it (createWindow)
    } else {
      destination->raise();
    }
  });
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::tabTransferRequested,
          this, [this](dalinira::layout::BrowserSidePanel *sourcePanel,
                      int sourceIndex, int targetIndex) {
    auto *sourceWindow = sourcePanel
        ? qobject_cast<BrowserWindow *>(sourcePanel->window()) : nullptr;
    if (!sourceWindow || sourceIndex < 0 || sourceIndex >= sourceWindow->tabCount()) return;
    sourceWindow->transferSidePanelTabTo(
        sourceWindow->tabInfo(sourceIndex).id, this, targetIndex);
  });
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::newTabRequested, this, [this] {
    openConfiguredNewTab();
  });
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::bookmarksRequested, this, [this] {
    auto *menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("sidebarBookmarksMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    populateBookmarkLocationsMenu(menu);
    menu->popup(QCursor::pos());
  });
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::bookmarkActivated, this,
          [this](const QUrl &url, bool newTab) { openBookmarkUrl(url, newTab); });
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::quickAccessActivated, this, &BrowserWindow::activateQuickAccessSite);
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::quickAccessRemoveRequested, this, [this](const QUrl &url) {
    if (services_.profileService) services_.profileService->removeQuickAccess(url, currentEngineScope());
  });
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::historyRequested, this, [this] {
    showSettings(SettingsPage::Category::History);
  });
  connect(sidePanel_, &dalinira::layout::BrowserSidePanel::settingsRequested, this, [this] {
    showSettings();
  });

  setCentralWidget(central);

  // Connect navigation buttons
  connect(backBtn_, &QToolButton::clicked, this, &BrowserWindow::onBackClicked);
  connect(forwardBtn_, &QToolButton::clicked, this, &BrowserWindow::onForwardClicked);
  connect(reloadBtn_, &QToolButton::clicked, this, &BrowserWindow::onReloadOrStopClicked);
  if (homeBtn_) connect(homeBtn_, &QToolButton::clicked, this, &BrowserWindow::onHomeClicked);
  suggestionModel_ = new QStandardItemModel(this);
  suggestionCompleter_ = new QCompleter(suggestionModel_, this);
  suggestionCompleter_->setCompletionMode(QCompleter::UnfilteredPopupCompletion);
  suggestionCompleter_->setMaxVisibleItems(10);
  suggestionPopup_ = suggestionCompleter_->popup();
  omnibox_->setCompleter(suggestionCompleter_);
  suggestionPopup_->setObjectName(QStringLiteral("omnibox-suggestions"));
  suggestionPopup_->setStyleSheet(QStringLiteral(
      // The lower part of one card with the focused address field (as in
      // Brave): the field's focus border continues around it, no top edge.
      "#omnibox-suggestions { background:#16151d; color:#fbfbfe;"
      " border:2px solid #8ab4f8; border-top:none;"
      " border-bottom-left-radius:12px; border-bottom-right-radius:12px;"
      " padding:4px 0 6px; outline:none; }"
      "#omnibox-suggestions::item { min-height:28px; padding:3px 8px; }"
      "#omnibox-suggestions::item:selected { background:rgba(138, 180, 248, 0.16); color:#fbfbfe; }"));
  suggestionPopup_->setItemDelegate(new SuggestionRemoveDelegate(suggestionPopup_, [this](const QModelIndex &index) {
    if (!usesPersistentProfile() || !services_.profileService) return;
    const QString input = omnibox_->text();
    if (services_.profileService->removeSuggestion(index.data(Qt::UserRole + 2).toString(),
            index.data(Qt::DisplayRole).toString(), index.data(Qt::UserRole + 1).toUrl()))
      updateOmniboxSuggestions(input);
  }));
  connect(suggestionCompleter_, qOverload<const QModelIndex &>(&QCompleter::activated), this,
          [this](const QModelIndex &index) {
            activateSuggestion(index.data(Qt::UserRole + 1).toUrl(), index.data(Qt::DisplayRole).toString(),
                               index.data(Qt::UserRole + 2).toString());
          });
  connect(omnibox_, &QLineEdit::textEdited, this, &BrowserWindow::updateOmniboxSuggestions);
  connect(omnibox_, &QLineEdit::returnPressed, this, &BrowserWindow::onOmniboxReturnPressed);

  // Connect feature buttons
  if (siteProtection) {
    connect(siteProtection, &SiteProtectionService::autoReloadRequested, this, &BrowserWindow::scheduleProtectionReload);
    // A site's policy changed: only a shown page of that site (or a subdomain)
    // reloads, in whichever window shows it; unrelated pages keep their state.
    connect(siteProtection, &SiteProtectionService::siteAutoReloadRequested, this, [this](const QString &site) {
      QString host = currentTabUrl().host().toLower();
      if (host.endsWith(QLatin1Char('.'))) host.chop(1);
      const QString clean = site.toLower();
      if (!clean.isEmpty() && (host == clean || host.endsWith(QLatin1Char('.') + clean))) scheduleProtectionReload();
    });
  }

  connect(pulseButton_, &PulseToolbarButton::openFullPageRequested, this, &BrowserWindow::showSongFinder);
  connect(pulseButton_, &PulseToolbarButton::openSettingsRequested, this, &BrowserWindow::showSongFinderSettings);
  connect(pulseButton_, &PulseToolbarButton::openUrlRequested, this, [this](const QUrl &url) {
    addNewTab(url);
  });
  if (services_.songRecognition) {
    connect(services_.songRecognition, &SongRecognitionService::stateChanged, this,
            [this](SongRecognitionService::State state, const QString &) {
      if (state != SongRecognitionService::State::Listening) return;
      QWidget *active = qApp ? qApp->activeWindow() : nullptr;
      bool belongsToThisWindow = isActiveWindow();
      for (QWidget *widget = active; widget && !belongsToThisWindow; widget = widget->parentWidget()) {
        belongsToThisWindow = widget == this;
      }
      if (!belongsToThisWindow) return;
      if (webApp_) {
        services_.songRecognition->clearWebContextMetadata();
        return;
      }
      const int index = tabStrip_ ? tabStrip_->currentIndex() : -1;
      if (index < 0 || index >= tabs_.size() || !tabs_[index].engineView || tabs_[index].isInternal) {
        services_.songRecognition->clearWebContextMetadata();
        return;
      }
      QString cleanTitle = tabs_[index].title.trimmed();
      if (cleanTitle.endsWith(QStringLiteral(" - YouTube"), Qt::CaseInsensitive)) cleanTitle.chop(10);
      const QStringList parts = cleanTitle.split(QStringLiteral(" - "));
      if (parts.size() >= 2) {
        services_.songRecognition->setWebContextMetadata(
            parts.mid(1).join(QStringLiteral(" - ")).trimmed(), parts.first().trimmed());
      } else {
        services_.songRecognition->setWebContextMetadata(cleanTitle, QString());
      }
    });
  }

  connect(mediaDownload_, &QToolButton::clicked, this, [this] {
    if (!downloadPopup_) return;
    if (downloadPopup_->isVisible()) {
      downloadPopup_->hide();
    } else {
      const QUrl activeUrl = currentActiveWebUrl();
      const bool pageHasMedia = currentTabAudible();
      if (!activeUrl.isEmpty() && MediaPlatformRegistry::shouldAutoAnalyzeMedia(activeUrl, pageHasMedia)) {
        const QString pageTitle = currentTabTitle();
        // Resolve while the source page is still the active tab. The popup's
        // second click must only forward this captured permalink; it must not
        // depend on whichever tab happens to be active later.
        resolveActiveMediaPageUrl(activeUrl, [this, activeUrl, pageTitle](const QUrl &resolvedUrl) {
          if (!downloadPopup_ || !mediaDownload_) return;
          if (MediaPlatformRegistry::isGenericPlatformFeedUrl(resolvedUrl)) {
            downloadPopup_->setSuggestedMedia(QUrl{}, QString{});
          } else {
            const QString popupDetail = resolvedUrl != activeUrl
                ? resolvedUrl.toDisplayString(QUrl::RemoveScheme | QUrl::RemoveQuery
                                              | QUrl::RemoveFragment).left(160)
                : pageTitle;
            downloadPopup_->setSuggestedMedia(resolvedUrl, popupDetail);
          }
          downloadPopup_->showAnchored(mediaDownload_, false);
        });
        return;
      } else {
        downloadPopup_->setSuggestedMedia(QUrl{}, QString{});
      }
      downloadPopup_->showAnchored(mediaDownload_, false);
    }
  });

  connect(passwordsBtn_, &QToolButton::clicked, this, &BrowserWindow::toggleLangPasswordPopup);
  connect(bookmarkBtn_, &QToolButton::clicked, this, &BrowserWindow::toggleCurrentBookmark);
  connect(mainMenuBtn_, &QToolButton::clicked, this, &BrowserWindow::showMainMenu);
  if (services_.profileService) {
    connect(services_.profileService, &BrowserProfileService::bookmarksChanged, this, &BrowserWindow::renderBookmarks);
    connect(services_.profileService, &BrowserProfileService::quickAccessChanged, this, [this] {
      updateSidePanelTabs();
      syncNewTabViews();
    });
    connect(services_.profileService, &BrowserProfileService::historyChanged, this, &BrowserWindow::syncNewTabViews);
  }

  connect(zoomButton_, &QToolButton::clicked, this, &BrowserWindow::showZoomPopup);
}

void BrowserWindow::setupStyle() {
  using Metrics = dalinira::ui::BrowserChromeMetrics;
  // Style-sheet literals that mirror BrowserChromeMetrics tokens.
  const auto tokens = [](QString css) {
    return css.replace(QStringLiteral("%HOVER_RADIUS%"), QString::number(Metrics::hoverRadius))
        .replace(QStringLiteral("%PILL_RADIUS%"), QString::number(Metrics::radiusPill))
        .replace(QStringLiteral("%SP_ADDR_RADIUS%"), QString::number(Metrics::sidePanelAddressRadius))
        .replace(QStringLiteral("%BUTTON%"), QString::number(Metrics::navigationButtonSize));
  };
  setStyleSheet(tokens(QStringLiteral(
      "QMainWindow { background-color: #1c1b22; }"
      "#centralRoot { background-color: #1c1b22; }"
      "#topBar { background-color: #1c1b22; }"
      "#tabStrip { background-color: #1c1b22; }"
      "#pageStack { background-color: #07111f; }"
      "#tabSearchBtn {"
      "  color: #c4c7c5;"
      "  background: transparent;"
      "  border: none;"
      "  border-radius: %HOVER_RADIUS%px;"
      "  font-size: 13px;"
      "  font-weight: bold;"
      "}"
      "#tabSearchBtn:hover { background-color: rgba(255, 255, 255, 0.12); }"
      "#captionBox { background: transparent; }"
      "#topBar[sidePanelHeader=\"true\"] { background-color: #08090c; }"
      "#navBar {"
      "  background-color: #2b2a33;"
      "  border: none;"
      "}"
      "#bookmark-bar {"
      "  background-color: #2b2a33;"
      "  border: none;"
      "  border-bottom: 1px solid #1c1b22;"
      "  spacing: 3px;"
      "  padding: 0px 6px;"
      "  min-height: 34px;"
      "  max-height: 34px;"
      "}"
      "#bookmark-bar[floatingCard=\"true\"] {"
      "  border: 1px solid rgba(255, 255, 255, 0.10);"
      "  border-radius: 10px;"
      "}"
      "#bookmark-bar QToolButton {"
      "  color: #d8dce0;"
      "  background: transparent;"
      "  border: none;"
      "  border-radius: 4px;"
      "  padding: 2px 7px;"
      "  font-size: 12px;"
      "  font-weight: 500;"
      "  min-width: 20px;"
      "  max-width: 220px;"
      "  min-height: 22px;"
      "  max-height: 22px;"
      "  qproperty-toolButtonStyle: ToolButtonTextBesideIcon;"
      "}"
      "#bookmark-bar QToolButton:hover {"
      "  background-color: rgba(255, 255, 255, 0.12);"
      "  color: #ffffff;"
      "}"
      "#bookmark-bar #appsButton {"
      "  min-width: 28px;"
      "  max-width: 28px;"
      "  min-height: 22px;"
      "  max-height: 22px;"
      "  padding: 2px;"
      "  border-radius: 4px;"
      "  qproperty-toolButtonStyle: ToolButtonIconOnly;"
      "}"
      "#bookmark-bar #bookmarkItemButton {"
      "  padding-right: 3px;"
      "  border-top-right-radius: 0px;"
      "  border-bottom-right-radius: 0px;"
      "}"
      "#bookmark-bar #bookmarkRemoveButton {"
      "  color: #aeb7c2;"
      "  min-width: 20px; max-width: 20px;"
      "  min-height: 22px; max-height: 22px;"
      "  padding: 2px;"
      "  border-top-left-radius: 0px;"
      "  border-bottom-left-radius: 0px;"
      "  qproperty-toolButtonStyle: ToolButtonIconOnly;"
      "}"
      "#bookmark-bar #bookmarkRemoveButton:hover {"
      "  color: #ffffff;"
      "  background-color: rgba(220, 65, 65, 0.42);"
      "}"
      "#mediaDownloadButton[activeMedia=\"true\"] {"
      "  color: #4fc3f7;"
      "  background-color: rgba(79, 195, 247, 0.22);"
      "  border-radius: %HOVER_RADIUS%px;"
      "}"
      "#navBar > QToolButton, #tabSearchBtn {"
      "  color: #fbfbfe;"
      "  background: transparent;"
      "  border: none;"
      "  border-radius: %HOVER_RADIUS%px;"
      "  min-width: %BUTTON%px;"
      "  max-width: %BUTTON%px;"
      "  min-height: %BUTTON%px;"
      "  max-height: %BUTTON%px;"
      "  font-size: 18px;"
      "  font-weight: bold;"
      "}"
      "#navBar > QToolButton:hover, #tabSearchBtn:hover {"
      "  background-color: rgba(255, 255, 255, 0.12);"
      "}"
      "#navBar > QToolButton:pressed, #tabSearchBtn:pressed {"
      "  background-color: rgba(255, 255, 255, 0.18);"
      "}"
      "#navBar > QToolButton:checked, #tabSearchBtn:checked {"
      "  background-color: rgba(138, 180, 248, 0.20);"
      "}"
      "#navBar > QToolButton:disabled, #tabSearchBtn:disabled { color: #5b5b66; }"
      "#omnibox {"
      "  background-color: #1c1b22;"
      "  color: #fbfbfe;"
      "  border: 1px solid #3c4043;"
      "  border-top-left-radius: %PILL_RADIUS%px;"
      "  border-top-right-radius: %PILL_RADIUS%px;"
      "  border-bottom-left-radius: %PILL_RADIUS%px;"
      "  border-bottom-right-radius: %PILL_RADIUS%px;"
      "  padding: 0px 10px;"
      "  font-size: 13px;"
      "  selection-background-color: #8ab4f8;"
      "  selection-color: #1c1b22;"
      "}"
      "#omnibox:focus {"
      "  border: 2px solid #8ab4f8;"
      "  border-top-left-radius: %PILL_RADIUS%px;"
      "  border-top-right-radius: %PILL_RADIUS%px;"
      "  border-bottom-left-radius: %PILL_RADIUS%px;"
      "  border-bottom-right-radius: %PILL_RADIUS%px;"
      "  background-color: #16151d;"
      "  padding: 0px 9px;"
      "}"
      "#omnibox[sidePanel=\"true\"], #omnibox:focus[sidePanel=\"true\"] {"
      "  border-top-left-radius: %SP_ADDR_RADIUS%px;"
      "  border-top-right-radius: %SP_ADDR_RADIUS%px;"
      "  border-bottom-left-radius: %SP_ADDR_RADIUS%px;"
      "  border-bottom-right-radius: %SP_ADDR_RADIUS%px;"
      "}"
      // Suggestions open (as in Brave): the field is the top of one card with
      // its list. Rounded top, no bottom edge; the list carries the rest.
      "#omnibox[suggestionsOpen=\"true\"], #omnibox:focus[suggestionsOpen=\"true\"] {"
      "  border-bottom: none;"
      "  border-top-left-radius: 12px;"
      "  border-top-right-radius: 12px;"
      "  border-bottom-left-radius: 0px;"
      "  border-bottom-right-radius: 0px;"
      "  padding-bottom: 2px;"
      "}"
      "#omnibox QToolButton {"
      "  background: transparent;"
      "  border: none;"
      "  border-radius: 4px;"
      "  min-width: 16px;"
      "  max-width: 24px;"
      "  min-height: 16px;"
      "  max-height: 24px;"
      "  padding: 0px;"
      "  margin: 0px;"
      "}"
      "#omnibox QToolButton:hover {"
      "  background-color: rgba(255, 255, 255, 0.10);"
      "}"
      "#loadProgressBar {"
      "  border: none;"
      "  background: transparent;"
      "  height: 2px;"
      "}"
      "#loadProgressBar::chunk {"
      "  background-color: #8ab4f8;"
      "}"
  )));
  const bool isLight = dalinira::layout::applicationUsesLightTheme();
  const auto themePalette = dalinira::theme::resolveActiveTheme(isLight);
  if (isLight) {
    setStyleSheet(styleSheet() + tokens(QStringLiteral(
        "QMainWindow, #centralRoot, #topBar, #tabStrip { background-color:#eef2f7; }"
        "#topBar[sidePanelHeader=\"true\"] { background-color:#f3f6fa; }"
        "#navBar, #bookmark-bar { background-color:#ffffff; color:#202a36; }"
        "#bookmark-bar { border-bottom:1px solid #d3dbe5; }"
        "#bookmark-bar[floatingCard=\"true\"] { border:1px solid #c7d1dc; border-radius:10px; }"
        "#bookmark-bar QToolButton,"
        "#navBar > QToolButton, #tabSearchBtn { color:#263442; }"
        "#navBar > QToolButton:hover,"
        "#tabSearchBtn:hover, #bookmark-bar QToolButton:hover { background-color:rgba(25,70,110,.10); color:#101820; }"
        "#navBar > QToolButton:pressed, #tabSearchBtn:pressed { background-color:rgba(25,70,110,.16); }"
        "#navBar > QToolButton:checked, #tabSearchBtn:checked { background-color:rgba(24,115,209,.16); }"
        "#omnibox { background:#f3f6fa; color:#17212b; border-color:#c1ccd8; selection-color:white; }"
        "#omnibox:focus { background:#ffffff; border-color:#1873d1; }"
        "#omnibox QToolButton:hover { background-color:rgba(25,70,110,.12); }"
        "#pageStack { background:#ffffff; }")));
  }
  if (!themePalette.isDefault) {
    const QColor hoverFill = isLight
                                 ? QColor(themePalette.accent.red(), themePalette.accent.green(), themePalette.accent.blue(), 26)
                                 : QColor(themePalette.accent.red(), themePalette.accent.green(), themePalette.accent.blue(), 42);
    const QColor outline = QColor(themePalette.accent.red(), themePalette.accent.green(), themePalette.accent.blue(), isLight ? 115 : 135);
    dalinira::desktop_tabs::setThemeTabColors(
        themePalette.activeTabBg, outline, hoverFill, themePalette.text, themePalette.mutedText);
    const QString accentRgbaHover = QStringLiteral("rgba(%1,%2,%3,%4)")
                                        .arg(themePalette.accent.red())
                                        .arg(themePalette.accent.green())
                                        .arg(themePalette.accent.blue())
                                        .arg(isLight ? QStringLiteral("0.14") : QStringLiteral("0.22"));
    const QString accentRgbaChecked = QStringLiteral("rgba(%1,%2,%3,%4)")
                                          .arg(themePalette.accent.red())
                                          .arg(themePalette.accent.green())
                                          .arg(themePalette.accent.blue())
                                          .arg(isLight ? QStringLiteral("0.20") : QStringLiteral("0.30"));
    setStyleSheet(styleSheet() + QStringLiteral(
        "QMainWindow, #centralRoot, #topBar, #tabStrip { background-color:%1; }"
        "#topBar[sidePanelHeader=\"true\"] { background-color:%1; }"
        "#navBar, #bookmark-bar { background-color:%2; color:%5; }"
        "#bookmark-bar { border-bottom:1px solid %4; }"
        "#bookmark-bar QToolButton, #navBar > QToolButton, #tabSearchBtn { color:%5; }"
        "#navBar > QToolButton:hover, #tabSearchBtn:hover, #bookmark-bar QToolButton:hover { background-color:%8; color:%5; }"
        "#navBar > QToolButton:checked, #tabSearchBtn:checked { background-color:%9; }"
        "#omnibox { background-color:%3; color:%5; border-color:%4; selection-background-color:%6; }"
        "#omnibox:focus { background-color:%7; border-color:%6; }"
        "#loadProgressBar::chunk { background-color:%6; }")
        .arg(themePalette.windowBg.name(QColor::HexRgb),
             themePalette.toolbarBg.name(QColor::HexRgb),
             themePalette.omniboxBg.name(QColor::HexRgb),
             themePalette.omniboxBorder.name(QColor::HexRgb),
             themePalette.text.name(QColor::HexRgb),
             themePalette.accent.name(QColor::HexRgb),
             themePalette.omniboxFocusBg.name(QColor::HexRgb),
             accentRgbaHover,
             accentRgbaChecked));
  } else {
    dalinira::desktop_tabs::clearThemeTabColors();
  }
  if (tabStrip_) tabStrip_->update();
  if (translateAction_) translateAction_->setIcon(BrowserIcons::icon(BrowserIcon::Language));
  if (sidePanel_) sidePanel_->refreshAppearance();
  if (findBar_) findBar_->refreshAppearance();
  if (tabSearchPopup_) tabSearchPopup_->refreshAppearance();
  if (tabGroupPopup_) tabGroupPopup_->refreshAppearance();
  if (tabGroupLauncherPopup_) tabGroupLauncherPopup_->refreshAppearance();
  if (hoverCard_) hoverCard_->refreshAppearance();
  if (siteControlsBubble_) siteControlsBubble_->refreshAppearance();
  if (permissionBubble_) permissionBubble_->refreshAppearance();
  if (bookmarksLibrary_) bookmarksLibrary_->refreshAppearance();
  updateInstallAppAction();
  refreshWebAppPopupTheme();
}

void BrowserWindow::setupTabStripSignals() {
  connect(tabStrip_, &dalinira::desktop_tabs::TabStripWidget::newTabRequested, this, [this] {
    openConfiguredNewTab();
  });

  connect(tabStrip_, &dalinira::desktop_tabs::TabStripWidget::tabCloseRequested, this, [this](int index) {
    closeTab(index);
  });

  connect(tabStrip_, &dalinira::desktop_tabs::TabStripWidget::currentChanged, this, [this](int index) {
    // A picker belongs to the tab it was opened on.
    switchTab(index);
  });

  connect(tabStrip_, &dalinira::desktop_tabs::TabStripWidget::tabMoved, this, [this](int from, int to) {
    moveTab(from, to);
  });

  connect(tabStrip_, &dalinira::desktop_tabs::TabStripWidget::tabHovered, this,
          &BrowserWindow::onTabHovered);

  connect(tabStrip_, &dalinira::desktop_tabs::TabStripWidget::tabHoverLeave, this,
          &BrowserWindow::onTabHoverLeave);

  connect(tabStrip_, &dalinira::desktop_tabs::TabStripWidget::dragInitiated, this,
          [this](int index, const QPoint &screenPosition, const QPoint &pressOffsetInTab, const QSize &) {
    if (hoverCard_) hoverCard_->hideCard();
    if (index < 0 || index >= tabs_.size()) return;
    const QPoint offsetInWindow = mapFromGlobal(screenPosition);
    dalinira::desktop_tabs::TabDragController::instance().handleMousePress(
        this, tabStrip_, index, screenPosition, pressOffsetInTab, offsetInWindow);
  });

  connect(tabStrip_, &dalinira::desktop_tabs::TabStripWidget::tabContextMenuRequested,
          this, &BrowserWindow::onTabContextMenuRequested);

  connect(&LanguageManager::instance(), &LanguageManager::languageChanged,
          this, &BrowserWindow::retranslateUi);
  retranslateUi();
}

namespace {
// Regenerates a New Tab in the current UI language.
void reloadNewTabDocument(dalinira::engine::EngineView *engineView) {
  if (engineView) engineView->reload();
}
}  // namespace

void BrowserWindow::retranslateUi() {
  updateWebAppTitleBar();
  // The application language is the authoritative target for both rendering
  // engines. A separate engine/profile preference must not make the two
  // browser modes offer different target languages.
  if (services_.profileService && services_.profileService->translateService()) {
    services_.profileService->translateService()->setDefaultTargetLanguage(
        LanguageManager::instance().activeLanguageCode());
  }
  for (auto &tab : tabs_) {
    if (isNewTabUrl(tab.url)) {
      tab.title = isIncognito()
          ? I18n::text(QStringLiteral("tab.new_private"))
          : I18n::text(QStringLiteral("tab.new"));
      const int index = findIndexByTabId(tab.id);
      if (index >= 0 && tabStrip_) tabStrip_->setTabTitle(index, tab.title);
      // The document is generated per request in the active language. A
      // background tab may be frozen by tab sleep, which drops a reload, and a
      // sleeping tab must not be woken just to relocalize it: reload the
      // visible New Tab now and the others when they are activated.
      if (index >= 0 && tabStrip_ && index == tabStrip_->currentIndex()) {
        reloadNewTabDocument(tab.engineView);
      } else {
        tab.pendingLanguageReload = true;
      }
    }
    if (!tab.translator) continue;
    tab.translator->reset();
    const QString scheme = tab.url.scheme().toLower();
    if (scheme == QLatin1String("http") || scheme == QLatin1String("https"))
      tab.translator->detectLanguage();
  }
  // Back, forward, reload and tab search tooltips name their current shortcut.
  refreshShortcutHints();
  if (zoomButton_) {
    zoomButton_->setToolTip(I18n::text(QStringLiteral("toolbar.zoom")));
  }
  if (translateAction_) {
    translateAction_->setToolTip(I18n::text(QStringLiteral("toolbar.translate_page")));
  }
  updateInstallAppAction();
  if (findButton_) {
    findButton_->setToolTip(I18n::text(QStringLiteral("toolbar.find_in_page")));
  }
  if (passwordsBtn_) {
    passwordsBtn_->setToolTip(QStringLiteral("Lang Password"));
  }
  if (mainMenuBtn_) {
    mainMenuBtn_->setToolTip(I18n::text(QStringLiteral("toolbar.main_menu")));
  }
  if (omnibox_) {
    // Keep Omnibox / address bar / URL input strictly LeftToRight even in RTL languages
    omnibox_->setLayoutDirection(Qt::LeftToRight);
    omnibox_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  }
  // Internal pages (Settings, Downloads, Pulse settings, ...) carry catalog
  // titles; web page titles are left alone.
  for (int index = 0; index < tabs_.size(); ++index) {
    BrowserTabInfo &tab = tabs_[index];
    if (tab.isTor && I18n::isTranslationOf(QStringLiteral("tor.tab_title"), tab.title)) {
      const QString title = I18n::text(QStringLiteral("tor.tab_title"));
      if (title != tab.title) {
        tab.title = title;
        if (tabStrip_) tabStrip_->setTabTitle(index, title);
        if (tabStrip_ && index == tabStrip_->currentIndex()) {
          setWindowTitle(windowTitleForPage(title));
        }
      }
      continue;
    }
    if (!tab.isInternal) continue;
    const QString title = I18n::retranslated(tab.title);
    if (title == tab.title) continue;
    tab.title = title;
    if (tabStrip_) tabStrip_->setTabTitle(index, title);
  }
  // Bookmark-bar tooltips are composed ("%1 (folder)"); rebuild the bar.
  renderBookmarks();
  updateBookmarkButtonState();
  updateExtensionAction();
  updateOmniboxLeadingIcon();
  updateSidePanelTabs();
}

// The browser's JavaScript setting and the site's "block scripts" policy, for
// a web page's own scripts (Gecko: the host's privacy policy).
bool BrowserWindow::pageScriptsAllowed(const QUrl &url) const {
  if (!services_.profileService) return true;
  if (!services_.profileService->isJavascriptEnabled()) return false;
  SiteProtectionService *blocker = services_.profileService->siteProtection();
  return !blocker || blocker->allowsPageScripts(url);
}

QUrl BrowserWindow::httpsUpgradeResult(const QList<QUrl> &urls, bool ok) {
  auto *blocker = services_.profileService ? services_.profileService->siteProtection() : nullptr;
  if (!blocker) return {};
  for (const QUrl &url : urls) {
    if (ok) {
      blocker->noteHttpsLoadSucceeded(url);
      continue;
    }
    const QUrl fallback = blocker->httpsUpgradeFallback(url);
    if (fallback.isValid()) return fallback;
  }
  return {};
}

int BrowserWindow::openConfiguredNewTab(int insertIndex) {
  if (isActiveTabTor()) return openTorTab();
  return addNewTab(dalinira::startup::resolveNewTabUrl(QSettings(), isIncognito()), insertIndex);
}

int BrowserWindow::addNewTab(const QUrl &url, int insertIndex, bool initiallyPinned,
                             const QString &initialTitle, bool activate) {
  return addPageTab(url, insertIndex, initiallyPinned, initialTitle, activate, nullptr);
}

int BrowserWindow::addPageTab(const QUrl &url, int insertIndex, bool initiallyPinned,
                             const QString &initialTitle, bool activate,
                             const dalinira::core::InstalledWebApp *app) {
  // Only registered platforms can enter a Web App window through Quick Access.
  // Other new tabs belong to a normal browser window.
  // A page-opened tab is first adopted here (the engine created it in this
  // window), then moved on.
  if (webApp_ && !app && !adoptingEnginePopup_) {
    openInBrowserWindow(url);
    return -1;
  }
  // The window's first tab is always the selected one.
  if (tabs_.isEmpty()) activate = true;
  QUrl targetUrl = url;
  if (targetUrl.isEmpty()) {
    targetUrl = QUrl(QStringLiteral("dalinira://newtab/"));
  }

  // Handle internal scheme navigations directly
  const QString scheme = targetUrl.scheme().toLower();
  const QString host = targetUrl.host().toLower();
  if (scheme == QLatin1String("dalinira") && host != QLatin1String("newtab")) {
    QScopedValueRollback<bool> keepNewTabs(suppressNewTabReuse_, true);
    if (host == QLatin1String("welcome") || host == QLatin1String("onboarding")) { showOnboarding(); return tabStrip_ ? tabStrip_->currentIndex() : 0; }
    if (host == QLatin1String("settings")) { showSettings(); return tabStrip_->currentIndex(); }
    if (host == QLatin1String("lang-password") || host == QLatin1String("passwords")) { showPasswords(); return tabStrip_->currentIndex(); }
    if (host == QLatin1String("audio-effects")) { showAudioEffects(); return tabStrip_->currentIndex(); }
    if (host == QLatin1String("eq-presets")) { showEqPresetBrowser(); return tabStrip_->currentIndex(); }
    if (host == QLatin1String("blocker")) { showSettings(SettingsPage::Category::Privacy); return tabStrip_->currentIndex(); }
    if (host == QLatin1String("downloads")) { showMediaDownloads(); return tabStrip_->currentIndex(); }
    if (host == QLatin1String("listen") || host == QLatin1String("pulse")) { showSongFinder(); return tabStrip_->currentIndex(); }
    if (host == QLatin1String("listen-settings")) { showSongFinderSettings(); return tabStrip_->currentIndex(); }
  }

  if (dalinira::engine::EngineBackend::instance()) {
    QUrl loadUrl = targetUrl;
    if (loadUrl.isEmpty()) {
      loadUrl = QUrl(QStringLiteral("dalinira://newtab/"));
    }

    auto *backend = dalinira::engine::EngineBackend::instance();
    auto *engineView = isIncognito()
        ? backend->createEphemeralView(pageStack_)
        : backend->createView(pageStack_);
    // An engine without private pages (Gecko) refuses a private view.
    if (!engineView) return -1;
    const uint64_t tabId = s_tabIdSequence.fetch_add(1);
    BrowserTabInfo info;
    info.id = tabId;
    info.title = initialTitle.trimmed().isEmpty()
        ? (isIncognito()
               ? I18n::text(QStringLiteral("tab.new_private"))
               : (loadUrl == QUrl(QStringLiteral("about:blank"))
                      ? I18n::text(QStringLiteral("settings.home.blank_page"))
                      : I18n::text(QStringLiteral("newtab.title"))))
        : initialTitle.trimmed();
    info.url = loadUrl;
    info.content = engineView;
    info.engineView = engineView;
    if (app) {
      info.webApp = *app;
      const dalinira::core::WebAppInstaller installer(
          services_.profileService ? services_.profileService->profilePath()
                                   : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation), {}, {});
      const QImage image = installer.installedIcon(*app);
      info.webAppIcon = image.isNull() ? BrowserIcons::appIcon() : QIcon(QPixmap::fromImage(image));
    }
    info.isInternal = LocalMediaDelivery::ownsPlayerUrl(targetUrl);
    if (info.isInternal) {
      info.internalId = QStringLiteral("local-media-player");
      engineView->setProperty("dalinira-trusted-local-media", true);
      engineView->setProperty("dalinira-local-media-url", targetUrl);
    }
    info.isPinned = initiallyPinned;
    info.icon = isIncognito() ? BrowserIcons::incognitoIcon() : BrowserIcons::appIcon();
    info.uuid = services_.tabManager
        ? services_.tabManager->registerEngineTab(engineView, this, false, info.title, loadUrl)
        : QUuid::createUuid();

    wireEngineViewSignals(engineView, tabId);

    const int index = (insertIndex >= 0 && insertIndex <= tabs_.size())
        ? insertIndex : tabs_.size();

    tabs_.insert(index, info);
    pageStack_->insertWidget(index, engineView);
    tabStrip_->insertTab(index, tabId, info.title, info.icon, info.isPinned);
    if (info.isPinned && services_.tabManager && services_.tabManager->performanceManager())
      services_.tabManager->performanceManager()->setTabPinned(info.uuid, true);

    if (services_.profileService && services_.profileService->siteProtection()) {
      const quint64 siteProtectionTabId = reinterpret_cast<quintptr>(engineView);
      services_.profileService->siteProtection()->registerTab(siteProtectionTabId, loadUrl);
    }

    // DaliNira's audio effects engine (the host's fixed audio actor).
    if (services_.audioEffects) services_.audioEffects->registerEngineView(engineView, loadUrl);

    if (activate) {
      switchTab(index);
    } else {
      // A background tab: its native surface stays hidden and unfocused (a
      // Gecko host tab is created unselected), the current tab keeps the page.
      engineView->setEngineActive(false);
      syncBackgroundTabInsertion();
    }
    // The tab is the selected stack page before it loads. A page-opened tab
    // is loaded by the engine itself, from its opener. Fresh Gecko tabs already
    // start on about:blank, so blank tabs stay clean without a host load_url.
    const bool skipBlankGeckoLoad =
        loadUrl == QUrl(QStringLiteral("about:blank")) &&
        qobject_cast<dalinira::engine::GeckoEngineView *>(engineView) != nullptr;
    if (!adoptingEnginePopup_ && !skipBlankGeckoLoad) engineView->load(loadUrl);
    if (!isNewTabUrl(loadUrl)) {
      if (services_.profileService && !services_.profileService->isSoundAllowed()) {
        engineView->setAudioMuted(true);
      }
      QSettings zoomSettings;
      int defaultZoomPct = zoomSettings.value(QStringLiteral("appearance/defaultZoomPercent"), 0).toInt();
      if (defaultZoomPct < 25 || defaultZoomPct > 500) {
        const QString legacy = zoomSettings.value(QStringLiteral("appearance/defaultZoom")).toString();
        const QRegularExpression digits(QStringLiteral("(\\d{2,3})"));
        const auto match = digits.match(legacy);
        defaultZoomPct = match.hasMatch() ? std::clamp(match.captured(1).toInt(), 25, 500) : 100;
      }
      if (defaultZoomPct != 100) engineView->setZoomFactor(static_cast<qreal>(defaultZoomPct) / 100.0);
    }
    if (isNewTabUrl(loadUrl) && qobject_cast<dalinira::engine::GeckoEngineView *>(engineView)) {
      // DNG-NEWTAB-DIAG: the new view once pending layout (a side panel
      // docking beside New Tab) has run; the view logs its document later.
      const QPointer<dalinira::engine::EngineView> guarded(engineView);
      QTimer::singleShot(0, this, [this, guarded] {
        static int lines = 0;
        if (!guarded || !pageStack_ || ++lines > 40) return;
        qWarning().noquote().nospace()
            << "DNG-NEWTAB-DIAG created current=" << (pageStack_->currentWidget() == guarded.data())
            << " visible=" << guarded->isVisible() << " view=" << guarded->width() << 'x' << guarded->height()
            << '+' << guarded->x() << '+' << guarded->y() << " page=" << pageStack_->width() << 'x'
            << pageStack_->height() << " pageNative=" << (pageStack_->internalWinId() != 0) << " panel="
            << (layoutController_ ? dalinira::layout::sidePanelStateName(layoutController_->sidePanelState())
                                  : QStringLiteral("none"));
      });
    }
    return index;
  }
  // No engine backend (a test window without one): no web page.
  return -1;
}

// After a tab was inserted without selecting it: the tab strip and the page
// stack already keep their selection, the side panel follows the new list.
void BrowserWindow::syncBackgroundTabInsertion() {
  if (sidePanel_ && tabStrip_) sidePanel_->setActiveTab(tabStrip_->currentIndex());
  updateSidePanelTabs();
}

// The connections and callbacks that tie an engine page to the window
// holding it. Made when the tab is created and again when it moves to
// another window (adoptTab).
void BrowserWindow::wireEngineViewSignals(dalinira::engine::EngineView *engineView, uint64_t tabId) {
  // A native page (the Gecko host's surface) reports pointer moves itself: the
  // side panel's edge reveal follows them, event-driven.
  connect(engineView, &dalinira::engine::EngineView::pagePointerMoved, this, [this, engineView](const QPoint &globalPos) {
    if (engineView->window() != this) return;
    if (layoutController_) layoutController_->updatePanelForPointer(globalPos);
    if (bookmarkBarController_) bookmarkBarController_->updateForPointer(globalPos);
  });

  connect(engineView, &dalinira::engine::EngineView::iconChanged, this, [this, tabId, engineView](const QIcon &icon) {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabs_[idx].engineView == engineView) {
      applyTabFavicon(idx, engineView, icon, true);
      syncNewTabViews();
    }
  });

  connect(engineView, &dalinira::engine::EngineView::urlChanged, this, [this, tabId, engineView](const QUrl &u) {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabs_[idx].engineView == engineView) {
      const QUrl previousUrl = tabs_[idx].url;
      if (u.isValid() && !u.isEmpty() && u.toString() != QLatin1String("about:blank")) {
        tabs_[idx].url = u;
      }
      const bool urlActuallyChanged = (tabs_[idx].url != previousUrl);
      if (services_.profileService && services_.profileService->siteProtection()) {
        services_.profileService->siteProtection()->updateTabUrl(reinterpret_cast<quintptr>(engineView), tabs_[idx].url);
      }
      if (services_.profileService && !isIncognito() && !tabs_[idx].isInternal) {
        bool isTyped = false;
        const QString scheme = u.scheme().toLower();
        if (scheme == QLatin1String("http") || scheme == QLatin1String("https")) {
          isTyped = !tabs_[idx].expectedTypedUrl.isEmpty()
              && navigationUrlKey(tabs_[idx].expectedTypedUrl) == navigationUrlKey(u);
          tabs_[idx].expectedTypedUrl = QUrl{};
        }
        services_.profileService->recordHistory(u, u.host(), isTyped,
                                                dalinira::engine::engineKey(engineView->engineType()));
      }
      if (services_.tabManager) services_.tabManager->updateUrl(tabs_[idx].uuid, tabs_[idx].url);
      if (isNewTabUrl(tabs_[idx].url) || tabs_[idx].url.scheme() == QLatin1String("moz-extension"))
        applyTabFavicon(idx, engineView, QIcon(), false);
      if (tabStrip_ && tabStrip_->currentIndex() == idx) {
        if (urlActuallyChanged) dismissWebAppPopup();
        if (u.isValid() && !u.isEmpty() && !isNewTabUrl(u) && u.scheme() != QLatin1String("dalinira")) {
          lastActiveWebUrl_ = u;
        }
        updateOmniboxForCurrentTab();
        updateTranslateActionVisibility();
        updateOmniboxLeadingIcon();
        refreshSiteControlsBubble();
        updateBookmarkButtonState();
        updateNavButtons();
        updateBookmarkBarVisibility();
        updateExtensionAction();
      }
      if (urlActuallyChanged) {
        if (tabStrip_ && tabStrip_->currentIndex() == idx) dismissTranslateBubble();
        tabs_[idx].translationOffered = false;
        if (tabs_[idx].translator) tabs_[idx].translator->reset();
      }
    }
  });

  connect(engineView, &dalinira::engine::EngineView::navigationStateChanged, this, [this, tabId, engineView] {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabs_[idx].engineView == engineView && tabStrip_ && tabStrip_->currentIndex() == idx) updateNavButtons();
  });

  connect(engineView, &dalinira::engine::EngineView::audibleChanged, this, [this, tabId, engineView](bool audible) {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabs_[idx].engineView == engineView) {
      if (tabStrip_) tabStrip_->setTabAudible(idx, audible);
      if (tabStrip_ && tabStrip_->currentIndex() == idx) {
        updateNavButtons();
      }
    }
  });

  connect(engineView, &dalinira::engine::EngineView::titleChanged, this, [this, tabId, engineView](const QString &t) {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabs_[idx].engineView == engineView) {
      QString displayTitle = t.trimmed();
      if (displayTitle.isEmpty()) {
        if (tabs_[idx].internalId == QLatin1String("local-media-player") && !tabs_[idx].title.isEmpty()) {
          displayTitle = tabs_[idx].title;
        } else {
          displayTitle = isIncognito() ? I18n::text(QStringLiteral("tab.new_private")) : I18n::text(QStringLiteral("newtab.title"));
        }
      }
      tabs_[idx].title = displayTitle;
      if (services_.profileService && !isIncognito() && !isNewTabUrl(tabs_[idx].url)) {
        services_.profileService->updateHistoryTitle(tabs_[idx].url, displayTitle);
      }
      if (tabStrip_) tabStrip_->setTabTitle(idx, displayTitle);
      if (services_.tabManager) services_.tabManager->updateTitle(tabs_[idx].uuid, displayTitle);
      updateSidePanelTabs();
      if (tabStrip_ && tabStrip_->currentIndex() == idx) {
        setWindowTitle(windowTitleForPage(displayTitle));
        updateWebAppTitleBar();
      }
    }
  });

  connect(engineView, &dalinira::engine::EngineView::loadStarted, this, [this, tabId, engineView]() {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabs_[idx].engineView == engineView) {
      tabs_[idx].isLoading = true;
      // loadStarted can precede urlChanged when leaving New Tab. The old
      // URL must not suppress animation for the navigation starting now.
      if (!tabs_[idx].isInternal) {
        TabThrobber::instance().startLoading(engineView, this);
        if (tabStrip_) tabStrip_->setTabLoading(idx, true);
      }
      if (tabStrip_ && tabStrip_->currentIndex() == idx) {
        dismissWebAppPopup();
        updateInstallAppAction();
        updateReloadStopButton(true);
        updateOmniboxLeadingIcon();
        updateBookmarkBarVisibility();
      }
    }
  });

  connect(engineView, &dalinira::engine::EngineView::loadProgress, this, [this, tabId](int progress) {
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabStrip_ && tabStrip_->currentIndex() == idx) {
      const bool loading = (progress < 100);
      if (progressBar_) {
        if (loading) {
          progressBar_->setValue(progress);
          progressBar_->show();
        } else {
          progressBar_->hide();
        }
      }
      updateReloadStopButton(loading);
    }
  });

  connect(engineView, &dalinira::engine::EngineView::loadFinished, this, [this, tabId, engineView](bool ok) {
    const QUrl httpFallback = httpsUpgradeResult({engineView->url()}, ok);
    if (httpFallback.isValid()) {
      const QPointer<dalinira::engine::EngineView> guarded(engineView);
      QMetaObject::invokeMethod(this, [guarded, httpFallback] { if (guarded) guarded->load(httpFallback); },
                                Qt::QueuedConnection);
    }
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabs_[idx].engineView == engineView) {
      tabs_[idx].isLoading = false;
      const QIcon cachedLoadIcon = TabThrobber::instance().cachedFavicon(engineView);
      TabThrobber::instance().finishLoading(engineView, ok);
      if (tabStrip_) {
        tabStrip_->setTabLoading(idx, false);
      }
      applyTabFavicon(idx, engineView, !cachedLoadIcon.isNull() ? cachedLoadIcon : engineView->icon(), false);
      if (tabStrip_ && tabStrip_->currentIndex() == idx) {
        if (progressBar_) progressBar_->hide();
        updateReloadStopButton(false);
        updateOmniboxLeadingIcon();
        updateNavButtons();
        updateExtensionAction();
        updateTranslateActionVisibility();
      }
      if (ok && isNewTabUrl(tabs_[idx].url)) syncNewTabViews();
      if (ok && !tabs_[idx].isInternal && !isNewTabUrl(tabs_[idx].url)) {
        const QString scheme = tabs_[idx].url.scheme().toLower();
        if ((scheme == QLatin1String("http") || scheme == QLatin1String("https")) &&
            services_.profileService && services_.profileService->translateService() &&
            services_.profileService->translateService()->isEnabled()) {
          if (auto *translator = getOrCreatePageTranslator(idx)) {
            translator->detectLanguage();
            // Single bounded retry if Gecko is still settling documentId / dynamic SPA text.
            const QUrl settledUrl = tabs_[idx].url;
            QTimer::singleShot(450, this, [this, tabId, settledUrl] {
              const int curIdx = findIndexByTabId(tabId);
              if (curIdx < 0 || tabs_[curIdx].url != settledUrl || tabs_[curIdx].translationOffered) return;
              auto *tr = tabs_[curIdx].translator.data();
              if (tr && tr->state() == PageTranslator::State::Idle) {
                tr->detectLanguage();
              }
            });
          }
        }
      }
    }
  });

  connect(engineView, &dalinira::engine::EngineView::newWindowRequested, this, [this](const QUrl &u) {
    if (u.isValid() && !u.isEmpty()) {
      addNewTab(u);
    }
  });

  connect(engineView, &dalinira::engine::EngineView::linkContextMenuRequested,
          this, &BrowserWindow::showLinkContextMenu);
  connect(engineView, &dalinira::engine::EngineView::selectionContextMenuRequested,
          this, &BrowserWindow::showSelectionContextMenu);
  connect(engineView, &dalinira::engine::EngineView::pageContextMenuRequested,
          this, &BrowserWindow::showPageContextMenu);
  connect(engineView, &dalinira::engine::EngineView::webAppChanged, this, [this, engineView] {
    if (engineView != currentEngineView()) return;
    dismissWebAppPopup();
    updateInstallAppAction();
  });
  connect(engineView, &dalinira::engine::EngineView::editableContextMenuRequested, this,
          [this, engineView](int editFlags, const QPoint &globalPos) {
    showEditableContextMenu(engineView, editFlags, globalPos);
  });

  if (auto *geckoView = qobject_cast<dalinira::engine::GeckoEngineView *>(engineView)) {
    connect(geckoView, &dalinira::engine::GeckoEngineView::loginSubmitted, this,
            [this, tabId, geckoView](const QString &, const QString &origin,
                                     const QString &username, const QString &password) {
      if (langPasswordInlineKey_) langPasswordInlineKey_->dismiss();
      if (isIncognito() || !services_.profileService) return;
      auto *vault = services_.profileService->credentialVault();
      // Requirement 1: Never save or prompt when no password vault exists.
      if (!vault || !vault->exists()) return;
      const int idx = findIndexByTabId(tabId);
      if (idx < 0 || idx >= tabs_.size() || tabs_[idx].isTor || tabs_[idx].isInternal ||
          tabs_[idx].engineView != geckoView || geckoView->isPrivateBrowsing()) {
        return;
      }
      if (!tabStrip_ || tabStrip_->currentIndex() != idx) return;
      const QUrl originUrl(origin);
      const QIcon siteIcon = resolveSiteIconForOrigin(idx, originUrl);
      if (!siteIcon.isNull()) {
        cacheNewTabFavicon(services_.profileService, originUrl, siteIcon);
      }
      // If vault is unlocked and an identical credential is already saved, skip prompting.
      if (!vault->isLocked()) {
        for (const CredentialMetadata &meta : vault->forOrigin(originUrl)) {
          if (meta.username.compare(username.trimmed(), Qt::CaseInsensitive) == 0 &&
              vault->hasSensitiveAuthorization(meta.vaultId)) {
            CredentialSecret existing;
            const bool revealed = vault->reveal(meta.id, &existing);
            const bool identical = revealed && existing.password == password;
            existing.wipe();
            if (identical) return;
          }
        }
      }
      if (auto *popup = ensureLangPasswordPopup()) {
        popup->showSavePrompt(passwordsBtn_, origin, username, password, siteIcon);
        if (siteIcon.isNull() && QGuiApplication::platformName() != QLatin1String("offscreen")) {
          fetchFaviconFromNetwork(originUrl, [this, origin](const QIcon &fetched) {
            if (!fetched.isNull() && langPasswordPopup_ && langPasswordPopup_->isVisible()) {
              langPasswordPopup_->updateSiteIcon(origin, fetched);
            }
          });
        }
      }
    });

    connect(geckoView, &dalinira::engine::GeckoEngineView::loginFormDetected, this,
            [this, tabId, geckoView](const QString &documentId, const QString &origin) {
      if (isIncognito() || !services_.profileService) return;
      const int idx = findIndexByTabId(tabId);
      if (idx < 0 || idx >= tabs_.size() || tabs_[idx].isTor || tabs_[idx].isInternal ||
          tabs_[idx].engineView != geckoView || geckoView->isPrivateBrowsing()) {
        return;
      }
      // Requirements 4 & 5: Record that this document has a login form, but
      // NEVER auto-open the password popup on page load.
      tabs_[idx].loginFormDocumentId = documentId;
      tabs_[idx].loginFormOrigin = origin;
    });

    connect(geckoView, &dalinira::engine::GeckoEngineView::loginFieldFocusChanged, this,
            [this, tabId, geckoView](const QString &documentId, const QString &origin,
                                     bool focused, const QPoint &globalAnchorPos, int fieldHeight) {
      if (!focused) {
        if (langPasswordInlineKey_ && !langPasswordInlineKey_->underMouse()) {
          langPasswordInlineKey_->dismiss();
        }
        return;
      }
      if (isIncognito() || !services_.profileService ||
          !services_.profileService->isPasswordAutofillEnabled()) {
        if (langPasswordInlineKey_) langPasswordInlineKey_->dismiss();
        return;
      }
      auto *vault = services_.profileService->credentialVault();
      const int idx = findIndexByTabId(tabId);
      if (idx < 0 || idx >= tabs_.size() || tabs_[idx].isTor || tabs_[idx].isInternal ||
          tabs_[idx].engineView != geckoView || geckoView->isPrivateBrowsing()) {
        if (langPasswordInlineKey_) langPasswordInlineKey_->dismiss();
        return;
      }
      tabs_[idx].loginFormDocumentId = documentId;
      tabs_[idx].loginFormOrigin = origin;
      if (!tabStrip_ || tabStrip_->currentIndex() != idx) return;
      // Requirements 3 & 7: Show the inline DaliNira key ONLY when the vault
      // exists AND actually has saved credentials for this origin.
      if (!vault || !vault->exists() || !vault->hasSavedOriginForUi(QUrl(origin))) {
        if (langPasswordInlineKey_) langPasswordInlineKey_->dismiss();
        return;
      }
      if (langPasswordPopup_ && langPasswordPopup_->isVisible() &&
          langPasswordPopup_->mode() == LangPasswordPopup::Mode::SavePrompt) {
        return;
      }
      if (QGuiApplication::platformName() == QLatin1String("offscreen")) return;
      if (auto *key = ensureLangPasswordInlineKey()) {
        key->showAtInput(globalAnchorPos, fieldHeight, origin, vault->isLocked());
      }
    });
  }

  connect(engineView, &dalinira::engine::EngineView::webProcessTerminated, this, [this, tabId, engineView](int reason) {
    qWarning() << "WebProcess terminated in tab" << tabId << "reason" << reason;
    const int idx = findIndexByTabId(tabId);
    if (idx >= 0 && tabs_[idx].engineView == engineView) {
      tabs_[idx].title = I18n::text(QStringLiteral("tab.process_terminated"));
      if (tabStrip_) tabStrip_->setTabTitle(idx, tabs_[idx].title);
      // A dead page never finishes loading; clear the loading UI so the tab
      // shows Reload instead of an endless Stop/throbber.
      tabs_[idx].isLoading = false;
      TabThrobber::instance().finishLoading(engineView, false);
      if (tabStrip_) tabStrip_->setTabLoading(idx, false);
      applyTabFavicon(idx, engineView, engineView->icon(), false);
      updateSidePanelTabs();
      if (tabStrip_ && tabStrip_->currentIndex() == idx) {
        if (progressBar_) progressBar_->hide();
        updateReloadStopButton(false);
      }
    }
  });

  connect(engineView, &dalinira::engine::EngineView::findResultFound, this, [this](int active, int total) {
    if (findBar_) {
      findBar_->setMatchCount(active, total);
    }
  });

  connect(engineView, &dalinira::engine::EngineView::fullScreenRequested, this, [this, engineView](bool on) {
    // Only the selected tab may take the window fullscreen.
    if (!on || currentEngineView() == engineView) setPageFullScreen(on, engineView);
  });

  connect(engineView, &dalinira::engine::EngineView::windowCloseRequested, this, [this, tabId] {
    closeTabForWindowClose(tabId);
  });

  connect(engineView, &dalinira::engine::EngineView::internalNavigationRequested,
          this, [this, engineView](const QUrl &internalUrl) {
    handleEngineInternalNavigation(engineView, internalUrl);
  });

  if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(engineView)) {
    connect(gecko, &dalinira::engine::GeckoEngineView::extensionActionChanged, this, [this, gecko] {
      if (gecko == currentEngineView()) updateExtensionAction();
    });
    // A private page's download goes to this private window's own profile,
    // never to the normal profile's download history.
    connect(gecko, &dalinira::engine::GeckoEngineView::privateDownloadRequested, this,
            [this](const dalinira::engine::EngineDownloadContext &context) {
      if (isIncognito() && context.isPrivate && services_.profileService && services_.profileService->isPrivate())
        services_.profileService->handleDownloadContext(context);
    });
    // One New Tab controller per view; a moved view's follows its window.
    if (auto *controller = gecko->findChild<GeckoNewTabController *>(QString(), Qt::FindDirectChildrenOnly))
      controller->setWindow(this);
    else
      new GeckoNewTabController(gecko, this, services_.profileService);
    // Adopt a tab already created by Gecko into this window.
    connect(gecko, &dalinira::engine::GeckoEngineView::contentTabOpened, this,
            [this](const QString &hostTabId, bool activate, bool) {
      auto *backend = qobject_cast<dalinira::engine::GeckoBackend *>(
          dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
      if (!backend) return;
      const bool leavesApp = webApp_ && !tabs_.isEmpty();
      BrowserWindow *owner = this;
      // A single host display needs no Gecko tab move. Adopt the existing
      // tab directly so the opener and its WindowProxy stay intact.
      if (leavesApp && !backend->session()->supportsMultiWindow()) {
        owner = findBrowserWindow(services_.profileService);
        if (!owner && s_browserWindowOpener) owner = s_browserWindowOpener({});
        if (!owner) return;
      }
      backend->adoptHostTab(hostTabId);
      // In a web app window the new tab stays in the background and moves
      // on to a normal browser window.
      const bool needsTransfer = leavesApp && owner == this;
      int index = -1;
      {
        QScopedValueRollback<bool> adopting(owner->adoptingEnginePopup_, true);
        index = owner->addNewTab(QUrl(QStringLiteral("about:blank")), -1, false, {}, activate && !needsTransfer);
      }
      backend->adoptHostTab({});
      if (needsTransfer && index >= 0 && index < tabs_.size()) {
        const uint64_t adoptedId = tabs_[index].id;
        QTimer::singleShot(0, this, [this, adoptedId] { moveTabToBrowserWindow(adoptedId); });
      } else if (owner != this && activate && index >= 0) {
        owner->raise();
        owner->activateWindow();
      }
    });
    auto *protection = services_.profileService ? services_.profileService->siteProtection() : nullptr;
    if (protection) {
      auto *backend = qobject_cast<dalinira::engine::GeckoBackend *>(
          dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
      if (backend) backend->bindPrivacyControls(protection);
    }
    connect(gecko, &dalinira::engine::GeckoEngineView::networkRequested, this,
            [this, gecko = QPointer<dalinira::engine::GeckoEngineView>(gecko), tabId,
             protection = QPointer<SiteProtectionService>(protection)](const QJsonObject &request) {
      if (!gecko || gecko->window() != this) return;
      const QString id = request.value(QStringLiteral("networkId")).toString();
      const QString destination = request.value(QStringLiteral("destination")).toString();
      const QString method = request.value(QStringLiteral("method")).toString();
      const QUrl url(request.value(QStringLiteral("url")).toString());
      if ((destination == QLatin1String("document") || destination == QLatin1String("iframe")) &&
          (!services_.profileService || services_.profileService->isAdultContentProtectionEnabled()) &&
          dalinira::core::AdultContentProtectionService::instance().isBlocked(url)) {
        gecko->answerNetwork(id, QStringLiteral("block"));
        return;
      }
      const auto decision = protection ? protection->decideRequest(url,
          QUrl(request.value(QStringLiteral("firstPartyUrl")).toString()), destination,
          method) : SiteProtectionService::NavigationDecision{};
      if (decision.block || !decision.redirect.userInfo().isEmpty()) {
        gecko->answerNetwork(id, QStringLiteral("block"));
        return;
      }
      const bool checkAppDocument = webApp_ && destination == QLatin1String("document");
      const int index = checkAppDocument ? findIndexByTabId(tabId) : -1;
      if (checkAppDocument && (index < 0 || tabs_[index].engineView != gecko)) {
        gecko->answerNetwork(id, QStringLiteral("block"));
        return;
      }
      if (index >= 0 && tabs_[index].webApp) {
        using Installer = dalinira::core::WebAppInstaller;
        const auto action = Installer::navigationAction(*tabs_[index].webApp, url, destination, method,
                                                        request.value(QStringLiteral("userNavigation")).toBool());
        if (action != Installer::NavigationAction::Allow) {
          auto *reply = gecko->answerNetwork(id, QStringLiteral("block"));
          if (reply && action == Installer::NavigationAction::OpenInBrowser) {
            // Only a live, cancelled navigation may open a tab. The target
            // enters the normal browser's request and protection pipeline.
            const QPointer<dalinira::engine::GeckoEngineView> source(gecko);
            connect(reply, &dalinira::engine::GeckoRequest::finished, this,
                    [this, source, url](const QString &status, const QJsonObject &) {
              if (status == QLatin1String("completed") && source && isVisible() &&
                  !property("daliniraTabClosing").toBool() && currentEngineView() == source)
                openInBrowserWindow(url);
            });
          }
          return;
        }
      }
      if (!decision.redirect.isEmpty()) {
        gecko->answerNetwork(id, QStringLiteral("redirect"), decision.redirect.toString(QUrl::FullyEncoded));
      } else {
        gecko->answerNetwork(id, QStringLiteral("allow"));
      }
    });
    connect(gecko, &dalinira::engine::GeckoEngineView::permissionRequested, this,
            [this, tabId, gecko](const QString &permissionId, const QString &kind, const QUrl &origin) {
      handleGeckoPermissionRequest(tabId, gecko, permissionId, kind, origin);
    });
    connect(gecko, &dalinira::engine::GeckoEngineView::permissionCancelled, this,
            &BrowserWindow::cancelGeckoPermissionRequest);
    if (webApp_) {
      const auto mediaChanged = [this, tabId] {
        const int index = findIndexByTabId(tabId);
        if (index < 0 || !tabs_[index].webApp) return;
        if (const auto *active = activeWebAppTab()) updateWebAppMediaFocus(*active);
      };
      connect(gecko, &dalinira::engine::EngineView::audibleChanged, this, mediaChanged);
      connect(gecko, &dalinira::engine::GeckoEngineView::mediaPlayingChanged, this, mediaChanged);
    }
  }
}

int BrowserWindow::addInternalTab(QWidget *page, const QString &title, const QIcon &icon,
                                  const QString &internalId, int insertIndex) {
  if (!page) return -1;

  const uint64_t tabId = s_tabIdSequence.fetch_add(1);
  BrowserTabInfo info;
  info.id = tabId;
  info.title = title;
  info.icon = icon.isNull() ? BrowserIcons::appIcon() : icon;
  info.content = page;
  info.isInternal = true;
  info.internalId = internalId;
  info.uuid = services_.tabManager
      ? services_.tabManager->registerInternalTab(page, this, title, internalId, {true, true, false, false})
      : QUuid::createUuid();

  const int index = (insertIndex >= 0 && insertIndex <= tabs_.size())
      ? insertIndex : tabs_.size();

  tabs_.insert(index, info);
  pageStack_->insertWidget(index, page);
  tabStrip_->insertTab(index, tabId, title, info.icon);

  switchTab(index);
  return index;
}

int BrowserWindow::reusableNewTabIndex() const {
  if (suppressNewTabReuse_ || !tabStrip_) return -1;
  const int index = tabStrip_->currentIndex();
  if (index < 0 || index >= tabs_.size()) return -1;
  const BrowserTabInfo &info = tabs_[index];
  if (info.isInternal || info.isPinned || info.isTransferProxy || info.transferPending || info.isLoading)
    return -1;
  QUrl url = info.url;
  bool hasHistory = false;
  if (auto *engineView = info.engineView.data()) {
    if (!engineView->url().isEmpty()) url = engineView->url();
    hasHistory = engineView->canGoBack() || engineView->canGoForward();
  } else {
    return -1;
  }
  return isNewTabUrl(url) && !hasHistory ? index : -1;
}

int BrowserWindow::openInternalTab(QWidget *page, const QString &title, const QIcon &icon,
                                   const QString &internalId) {
  const int newTabIndex = reusableNewTabIndex();
  if (newTabIndex < 0) return addInternalTab(page, title, icon, internalId);

  // Insert right after the New Tab, then close it: the page ends up in its
  // place and stays the current tab (closing selects the tab at its index).
  const uint64_t newTabId = tabs_[newTabIndex].id;
  const std::optional<QUuid> groupId = tabs_[newTabIndex].groupId;
  const int pageIndex = addInternalTab(page, title, icon, internalId, newTabIndex + 1);
  if (pageIndex < 0) return pageIndex;
  const uint64_t pageTabId = tabs_[pageIndex].id;
  if (groupId.has_value() && groupModel_ && groupModel_->hasGroup(*groupId)) {
    tabs_[pageIndex].groupId = *groupId;
    groupModel_->setTabGroup(pageTabId, *groupId);
  }
  const int staleIndex = findIndexByTabId(newTabId);
  if (staleIndex >= 0) closeTabNow(staleIndex, false);
  const int finalIndex = findIndexByTabId(pageTabId);
  if (finalIndex >= 0 && tabStrip_ && tabStrip_->currentIndex() != finalIndex) switchTab(finalIndex);
  return finalIndex;
}

void BrowserWindow::closeTab(int index) {
  requestTabClose(index, false);
}

void BrowserWindow::requestTabClose(int index, bool closeWindowAfter) {
  // A drag's stand-in goes with its drag (or its live tab's arrival).
  if (index >= 0 && index < tabs_.size() && tabs_[index].isTransferProxy) return;
  if (index < 0 || index >= tabs_.size()) return;
  if (activeContentContextMenu_ && index == tabStrip_->currentIndex()) activeContentContextMenu_->close();
  dalinira::engine::EngineView *engineView = tabs_[index].engineView.data();
  if (!engineView) {
    closeTabNow(index, true, closeWindowAfter);
    if (closeWindowAfter) QTimer::singleShot(0, this, &BrowserWindow::close);
    return;
  }
  // A page without unsaved changes allows it at once, inside requestClose();
  // one with unsaved changes answers after the user confirmed.
  const uint64_t tabId = tabs_[index].id;
  engineView->requestClose([window = QPointer<BrowserWindow>(this), tabId, closeWindowAfter](bool allowed) {
    if (!allowed || !window) return;
    const int current = window->findIndexByTabId(tabId);
    if (current >= 0) {
      window->closeTabNow(current, true, closeWindowAfter);
      if (closeWindowAfter) QTimer::singleShot(0, window.data(), &BrowserWindow::close);
    }
  });
}

void BrowserWindow::closeTabNow(int index, bool rememberClosed, bool keepWindowOpen) {
  if (translateBubble_ && translateBubble_->isVisible()) {
    translateBubble_->close();
  }
  dismissSiteControlsBubble();
  if (hoverCard_) hoverCard_->hideCard();
  if (tabStrip_) tabStrip_->cancelHover();
  if (index < 0 || index >= tabs_.size()) return;

  const auto *activePlatform = activeWebAppTab();
  const uint64_t activePlatformId = activePlatform ? activePlatform->id : 0;
  if (activePlatformId == tabs_[index].id && webAppPanel_) webAppPanel_->closePanel();
  BrowserTabInfo info = tabs_.takeAt(index);
  // The page that holds element fullscreen is going away: give the window
  // back (browser F11 fullscreen has no owner and is kept).
  if (pageFullScreenOwner_ && pageFullScreenOwner_ == info.engineView.data())
    setPageFullScreen(false);
  clearTabSessionPermissions(info.id);
  if (info.groupId.has_value() && groupModel_) {
    const QUuid gid = *info.groupId;
    groupModel_->removeTabFromGroup(info.id);
    if (groupModel_->groupTabCount(gid) == 0) {
      groupModel_->removeGroup(gid);
    }
  }
  if (rememberClosed && !webApp_ && !info.isTor && services_.profileService && !info.url.isEmpty() && info.url.isValid()) {
    services_.profileService->rememberClosedTab(info.url, info.title);
  }
  if (services_.tabManager && !info.uuid.isNull()) {
    services_.tabManager->remove(info.uuid);
  }

  const int previousIndex = activePlatformId ? findIndexByTabId(activePlatformId) : -1;
  const int newIndex = !tabs_.isEmpty()
      ? (previousIndex >= 0 ? previousIndex : std::min(index, static_cast<int>(tabs_.size()) - 1))
      : -1;
  if (info.content) {
    if (info.engineView) {
      if (services_.profileService && services_.profileService->siteProtection()) {
        const quint64 siteProtectionTabId = reinterpret_cast<quintptr>(info.engineView.data());
        services_.profileService->siteProtection()->unregisterTab(siteProtectionTabId);
      }
      if (services_.audioEffects) services_.audioEffects->unregisterEngineView(info.engineView.data());
      info.engineView->stop();
      info.engineView->setEngineActive(false);
      info.engineView->disconnect(this);
    }
    if (info.internalId == QLatin1String("song-finder")
        && services_.songRecognition && services_.songRecognition->isListening()) {
      services_.songRecognition->stopListening();
    }
    // Move the shared native surface off the closing active page before Qt
    // hides it, matching switchTab(). Otherwise QStackedWidget::removeWidget()
    // hides the container while it is still parented to the closing tab.
    if (pageStack_->currentWidget() == info.content && newIndex >= 0 && tabs_[newIndex].engineView) {
      tabs_[newIndex].engineView->setEngineActive(true);
    }
    pageStack_->removeWidget(info.content);
    info.content->deleteLater();
  }
  tabStrip_->removeTab(index);

  if (tabs_.isEmpty()) {
    if (!keepWindowOpen) close();
  } else {
    switchTab(newIndex);
  }
}

void BrowserWindow::switchTab(int index) {
  if (isSwitchingTab_) return;
  dismissWebAppPopup();
  if (activeContentContextMenu_) activeContentContextMenu_->close();
  if (translateBubble_ && translateBubble_->isVisible()) {
    translateBubble_->close();
  }
  dismissSiteControlsBubble();
  if (suggestionCompleter_ && suggestionCompleter_->popup()) suggestionCompleter_->popup()->hide();
  if (hoverCard_) hoverCard_->hideCard();
  if (index < 0 || index >= tabs_.size()) return;

  QScopedValueRollback<bool> switchingGuard(isSwitchingTab_, true);

  if (webApp_ && pageStack_->currentWidget() != tabs_[index].content) {
    ++webAppDownloadRequest_;
    if (webAppDownloadsPage_) webAppDownloadsPage_->setSourceUrl({}, false);
  }
  tabStrip_->setCurrentIndex(index);
  auto &info = tabs_[index];
  if (info.webApp) updateWebAppMediaFocus(info);

  // Move the shared native surface off the outgoing page before Qt hides it.
  // Otherwise QStackedWidget can unmap the foreign window with its old parent.
  for (int i = 0; i < tabs_.size(); ++i) {
    if (tabs_[i].engineView) tabs_[i].engineView->setEngineActive(i == index);
  }

  if (info.content) {
    pageStack_->setCurrentWidget(info.content);
    if (info.engineView) {
      info.engineView->setEngineActive(true);
      if (!info.isTor && info.url.isValid() && !info.url.isEmpty() && !isNewTabUrl(info.url) && info.url.scheme() != QLatin1String("dalinira")) {
        lastActiveWebUrl_ = info.url;
      }
      if (services_.songRecognition && webApp_ && isActiveWindow())
        services_.songRecognition->clearWebContextMetadata();
      if (services_.songRecognition && !webApp_ &&
          (!info.isTor && (!torService() ||
           torService()->guardQtService(info.isTor, dalinira::tor::TorQtService::SongRecognition)))) {
        QString cleanTitle = info.title.trimmed();
        if (cleanTitle.endsWith(QStringLiteral(" - YouTube"), Qt::CaseInsensitive)) cleanTitle.chop(10);
        const QStringList parts = cleanTitle.split(QStringLiteral(" - "));
        if (parts.size() >= 2) {
          services_.songRecognition->setWebContextMetadata(parts.mid(1).join(QStringLiteral(" - ")).trimmed(), parts.first().trimmed());
        } else {
          services_.songRecognition->setWebContextMetadata(cleanTitle, QString());
        }
      }
      updateOmniboxForCurrentTab(true);
      updateNavButtons();
      updateReloadStopButton(info.engineView->isLoading());
      setWindowTitle(windowTitleForPage(info.title));
      if (webApp_) applyWebAppTaskbarIdentity();
      updateWebAppTitleBar();
      applyWebAppQuickLauncherBehavior();
      info.engineView->setFocus();
      if (!info.isTor && services_.audioEffects) services_.audioEffects->applyToEngineView(info.engineView.data());
    } else {
      info.content->show();
      info.content->raise();
      info.content->update();
      info.content->setFocus(Qt::OtherFocusReason);
      updateReloadStopButton(false);
      omnibox_->setText(info.isTor ? QString() : QStringLiteral("dalinira://") + info.internalId);
      backBtn_->setEnabled(false);
      forwardBtn_->setEnabled(false);
    }
    updateExtensionAction();
  }

  updateOmniboxLeadingIcon();

  updateGeckoPermissionPrompt();

  updateBookmarkBarVisibility();

  dismissTranslateBubble();
  if (langPasswordInlineKey_) langPasswordInlineKey_->dismiss();
  if (langPasswordPopup_ && langPasswordPopup_->isVisible() &&
      langPasswordPopup_->mode() == LangPasswordPopup::Mode::QuickAutofill) {
    langPasswordPopup_->dismiss();
  }
  updateTranslateActionVisibility();
  if (!info.isTor && info.translator && info.translator->state() == PageTranslator::State::Detected && !info.translationOffered) {
    const QString offerKey = info.url.host().toLower() + QLatin1Char('|') +
        info.translator->sourceLanguage().toLower();
    if (!dismissedTranslationOffers_.contains(offerKey)) {
      info.translationOffered = true;
      dismissedTranslationOffers_.insert(offerKey);
      showTranslatePopup();
    }
  }

  if (services_.tabManager && !info.uuid.isNull()) {
    services_.tabManager->activate(info.uuid);
  }
  if (info.pendingLanguageReload) {
    // After activation has unfrozen the page (see retranslateUi).
    info.pendingLanguageReload = false;
    const QPointer<dalinira::engine::EngineView> engineView = info.engineView;
    QTimer::singleShot(0, this, [engineView] { reloadNewTabDocument(engineView); });
  }
  pageStack_->update();
  if (sidePanel_) sidePanel_->setActiveTab(index);
  updateSidePanelTabs();
  updateTorTabVisuals();
}

void BrowserWindow::moveTab(int fromIndex, int toIndex) {
  if (isMovingTab_) return;
  if (hoverCard_) hoverCard_->hideCard();
  if (fromIndex < 0 || fromIndex >= tabs_.size() ||
      toIndex < 0 || toIndex >= tabs_.size() || fromIndex == toIndex) {
    return;
  }

  isMovingTab_ = true;

  QWidget *movedContent = tabs_[fromIndex].content.data();
  tabs_.move(fromIndex, toIndex);

  // Keep the stack order identical to the tab model. Several internal-page
  // lookup paths intentionally translate a content widget back to a tab index.
  if (movedContent && pageStack_->indexOf(movedContent) >= 0) {
    pageStack_->removeWidget(movedContent);
    pageStack_->insertWidget(toIndex, movedContent);
  }

  if (tabStrip_ && fromIndex < tabStrip_->count() && toIndex < tabStrip_->count()) {
    if (tabStrip_->tabId(toIndex) != tabs_[toIndex].id) {
      tabStrip_->moveTab(fromIndex, toIndex);
    }
  }

  syncTabManagerOrder();

  isMovingTab_ = false;
  switchTab(toIndex);
}

void BrowserWindow::syncTabManagerOrder() {
  if (!services_.tabManager) return;
  QVector<TabManager::TabId> orderedIds;
  orderedIds.reserve(tabs_.size());
  for (const auto &tab : std::as_const(tabs_))
    if (!tab.isTransferProxy) orderedIds.push_back(tab.uuid);
  services_.tabManager->reorder(this, orderedIds);
}

bool BrowserWindow::transferSidePanelTabTo(uint64_t tabId,
                                           BrowserWindow *destination,
                                           int targetIndex) {
  // Vertical (side panel) tabs move like any tab: the Gecko host moves the
  // live page (tab-move-v1) to the destination's display.
  if (!destination || destination == this ||
      destination->services_.profileService != services_.profileService || !canMoveTabToAnotherWindow(tabId)) {
    return false;
  }
  return transferTabTo(tabId, destination, targetIndex);
}

bool BrowserWindow::canMoveTabToAnotherWindow(uint64_t tabId) const {
  const int index = findIndexByTabId(tabId);
  // Tor tabs remain isolated within their originating window/Tor session.
  if (index >= 0 && (tabs_[index].isTor || tabs_[index].webApp)) return false;
  // A drag's stand-in moves only with its drag (dragGeckoTransfer).
  if (index >= 0 && tabs_[index].isTransferProxy) return false;
  if (index < 0 || !tabs_[index].engineView ||
      tabs_[index].engineView->engineType() != dalinira::engine::EngineType::Gecko)
    return true;
  auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(tabs_[index].engineView.data());
  return gecko && gecko->canTransfer();
}

namespace {
// M3-B8 Phase 1e: the Gecko tab a drag gesture carries. The gesture moves a
// stand-in (proxy) through detached and target windows as it moves any tab;
// the live tab stays in its window until the drop, then moves once, confirmed
// by the Gecko host (BrowserWindow::startGeckoTransfer). One drag at a time.
struct GeckoDragTransfer {
  QPointer<BrowserWindow> source;   // the live tab's window
  uint64_t tabId = 0;               // the live tab
  QPointer<BrowserWindow> proxyWindow;
  uint64_t proxyId = 0;             // its stand-in there (0: none, the tab is home)
  bool sourceHidden = false;        // the source was the dragged window (its only tab)
};
std::optional<GeckoDragTransfer> s_geckoDrag;
}  // namespace

bool BrowserWindow::canDragTabToAnotherWindow(uint64_t tabId) const {
  const int index = findIndexByTabId(tabId);
  if (index < 0) return true;
  if (tabs_[index].isTor || tabs_[index].webApp) return false;
  // The stand-in of the drag in progress, before its drop.
  if (tabs_[index].isTransferProxy)
    return s_geckoDrag && s_geckoDrag->proxyId == tabId && s_geckoDrag->proxyWindow == this && !tabs_[index].transferPending;
  // A Gecko tab: carried by a stand-in, moved once on the drop.
  if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(tabs_[index].engineView.data()))
    return gecko->canTransfer() && pendingTransfers_ == 0 && (!s_geckoDrag || s_geckoDrag->tabId == tabId);
  return canMoveTabToAnotherWindow(tabId);
}

bool BrowserWindow::transferTabTo(uint64_t tabId, BrowserWindow *destination, int targetIndex) {
  if (!destination || destination == this || destination->webApp_ ||
      destination->services_.profileService != services_.profileService) return false;
  if (webApp_) {
    const int index = findIndexByTabId(tabId);
    if (index < 0 || tabs_[index].webApp) return false;
  }
  // During a drag gesture a Gecko tab (or its stand-in) never moves at once.
  if (dalinira::desktop_tabs::TabDragController::instance().session().isActive()) {
    int index = findIndexByTabId(tabId);
    // The gesture keeps naming the live tab while detached; in the window
    // holding its stand-in, that is the stand-in (never the current-tab
    // fallback below).
    if (index < 0 && s_geckoDrag && s_geckoDrag->tabId == tabId && s_geckoDrag->proxyWindow == this)
      index = findIndexByTabId(s_geckoDrag->proxyId);
    if (index >= 0 && (tabs_[index].isTransferProxy ||
                       (tabs_[index].engineView &&
                        tabs_[index].engineView->engineType() == dalinira::engine::EngineType::Gecko)))
      return dragGeckoTransfer(index, destination, targetIndex);
  }
  if (!canMoveTabToAnotherWindow(tabId)) return false;

  int sourceIndex = findIndexByTabId(tabId);
  if (sourceIndex < 0) {
    const auto &session = dalinira::desktop_tabs::TabDragController::instance().session();
    if (session.isActive() && session.sourceWindow() == this) {
      sourceIndex = session.sourceTabIndex();
    }
  }
  if (sourceIndex < 0 && tabStrip_) {
    sourceIndex = tabStrip_->currentIndex();
  }
  if (sourceIndex < 0 || sourceIndex >= tabs_.size()) return false;

  // Validate the resolved tab too: a stale drag ID can use the controller or
  // current-index fallback above. A Gecko tab moves only by its own ID, never
  // during a drag gesture (a drag needs the move at once), and only after the
  // host confirmed it.
  if (tabs_[sourceIndex].engineView &&
      tabs_[sourceIndex].engineView->engineType() == dalinira::engine::EngineType::Gecko) {
    if (tabs_[sourceIndex].id != tabId) return false;
    return startGeckoTransfer(sourceIndex, destination, targetIndex);
  }
  return moveTabTo(sourceIndex, destination, targetIndex);
}

bool BrowserWindow::startGeckoTransfer(int sourceIndex, BrowserWindow *destination, int targetIndex, uint64_t proxyId) {
  auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(tabs_[sourceIndex].engineView.data());
  if (!gecko || !gecko->canTransfer()) return false;
  const uint64_t tabId = tabs_[sourceIndex].id;
  // Both windows wait for it: neither closes before the move settled.
  ++pendingTransfers_;
  ++destination->pendingTransfers_;
  const QPointer<BrowserWindow> source(this), target(destination);
  const QPointer<dalinira::engine::GeckoEngineView> view(gecko);
  const auto completed = [source, target, view, tabId, targetIndex, proxyId](bool moved, const QString &code) {
    const auto settle = [source, target] {
      if (source) source->endTabTransfer();
      if (target) target->endTabTransfer();
    };
    const int index = source ? source->findIndexByTabId(tabId) : -1;
    if (moved && source && target && view && index >= 0 && source->tabs_[index].engineView == view) {
      // The drop's stand-in gives its place to the live tab.
      int at = targetIndex;
      if (proxyId) {
        const int proxy = target->findIndexByTabId(proxyId);
        if (proxy >= 0) {
          target->takeTransferProxy(proxy);
          at = proxy;
        }
      }
      source->moveTabTo(index, target, at);
      // An emptied former drag shell would only hide (moveTabTo); with Gecko
      // it would keep its display window open: it closes (guarded) instead.
      if (source->tabs_.isEmpty() && source->isCaptureShell_) source->close();
      settle();
      return;
    }
    if (proxyId && target) target->dropTransferProxy(proxyId);
    // The dragged window of a moving only tab comes back with it.
    if (!moved && source && !source->isVisible() && !source->tabs_.isEmpty()) {
      source->show();
      source->raise();
    }
    if (moved && view && source && index >= 0 && source->tabs_[index].engineView == view) {
      // The destination window went away meanwhile: the page goes back to
      // the window that still shows it (never left in a display nobody shows).
      qWarning() << "Gecko tab moved to a window that is gone; moving it back";
      view->moveToWindow(source, [](bool back, const QString &why) {
        if (!back) qWarning() << "the Gecko tab could not move back:" << why;
      });
    } else if (!moved) {
      qWarning() << "Gecko tab move refused:" << code;
      // A window opened only for this tab (detach) does not stay empty.
      if (target && target->tabs_.isEmpty() && !target->isCaptureShell_) target->close();
    }
    settle();
  };
  const auto uuid = tabs_[sourceIndex].uuid;
  const QPointer<dalinira::TabPerformanceManager> performance = services_.tabManager ? services_.tabManager->performanceManager() : nullptr;
  if (performance && (performance->isTabDiscarded(uuid) || performance->isTabFrozen(uuid) || performance->canWakeNow(uuid))) {
    // The native move preserves a live document. Let the shared memory saver
    // own Wake (including its metadata/statistics), then bind the move to the
    // restored document after loading. Do not send the discarded identity.
    auto *waiting = new QTimer(this);
    waiting->setInterval(50);
    const auto preparing = std::make_shared<bool>(true);
    const auto stopWaiting = [waiting, preparing] {
      if (!*preparing) return false;
      *preparing = false;
      waiting->stop();
      waiting->deleteLater();
      return true;
    };
    const auto fail = [stopWaiting, completed](const QString &code) {
      if (stopWaiting()) completed(false, code);
    };
    connect(this, &QObject::destroyed, waiting, [fail] { fail(QStringLiteral("source-gone")); });
    connect(destination, &QObject::destroyed, waiting, [fail] { fail(QStringLiteral("destination-gone")); });
    connect(performance.data(), &dalinira::TabPerformanceManager::tabLifecycleTransitionFailed, waiting,
            [uuid, fail](auto id, dalinira::TabLifecycleState state) {
      if (id == uuid && state == dalinira::TabLifecycleState::Active) fail(QStringLiteral("restore-refused"));
    });
    const auto started = dalinira::TabPerformanceManager::currentMonotonicMs();
    connect(waiting, &QTimer::timeout, waiting, [source, target, view, performance, uuid, tabId, started, stopWaiting, fail, completed] {
      const int index = source ? source->findIndexByTabId(tabId) : -1;
      if (!source || !target || !view || !performance || index < 0 || source->tabs_[index].engineView != view || source->tabs_[index].uuid != uuid) {
        fail(QStringLiteral("source-gone")); return;
      }
      if (dalinira::TabPerformanceManager::currentMonotonicMs() - started >= 10000) {
        fail(QStringLiteral("restore-timeout")); return;
      }
      if (performance->isTabDiscarded(uuid) || performance->isTabFrozen(uuid) ||
          view->lifecycleState() != dalinira::TabLifecycleState::Active || view->isLoading()) return;
      if (stopWaiting()) view->moveToWindow(target, completed);
    });
    if (performance->canWakeNow(uuid) && !performance->wakeTab(uuid)) {
      fail(QStringLiteral("restore-refused"));
    } else if (*preparing) {
      waiting->start();
    }
  } else {
    gecko->moveToWindow(destination, completed);
  }
  return true;
}

bool BrowserWindow::dragGeckoTransfer(int index, BrowserWindow *destination, int targetIndex) {
  const BrowserTabInfo tab = tabs_[index];
  if (tab.isTransferProxy) {
    // The stand-in moves on with the gesture.
    if (!s_geckoDrag || s_geckoDrag->proxyId != tab.id || s_geckoDrag->proxyWindow != this || tab.transferPending) return false;
    BrowserWindow *source = s_geckoDrag->source;
    if (!source) return false;
    takeTransferProxy(index);
    s_geckoDrag->proxyWindow = nullptr;
    s_geckoDrag->proxyId = 0;
    if (destination == source) {
      // Home again: the live tab never left; it takes the gesture's position.
      const int live = source->findIndexByTabId(s_geckoDrag->tabId);
      if (live < 0) return false;
      const int at = std::clamp(targetIndex, 0, static_cast<int>(source->tabs_.size()) - 1);
      if (at != live) source->moveTab(live, at);
      source->switchTab(source->findIndexByTabId(s_geckoDrag->tabId));
      if (s_geckoDrag->sourceHidden) {
        s_geckoDrag->sourceHidden = false;
        source->show();
      }
      return true;
    }
    s_geckoDrag->proxyWindow = destination;
    s_geckoDrag->proxyId = destination->insertTransferProxy(tab, targetIndex);
    return true;
  }
  // The live tab, in its window: a stand-in goes instead.
  auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(tab.engineView.data());
  if (!gecko || !gecko->canTransfer() || pendingTransfers_ > 0) return false;
  if (s_geckoDrag && (s_geckoDrag->tabId != tab.id || s_geckoDrag->source != this || s_geckoDrag->proxyId)) return false;
  if (!s_geckoDrag) s_geckoDrag = GeckoDragTransfer{this, tab.id, nullptr, 0, false};
  s_geckoDrag->proxyWindow = destination;
  s_geckoDrag->proxyId = destination->insertTransferProxy(tab, targetIndex);
  // The gesture was dragging this window itself (its only tab): it steps
  // aside while the stand-in is elsewhere, and comes back if the tab does.
  const auto &session = dalinira::desktop_tabs::TabDragController::instance().session();
  if (session.isMovingLastTab() && session.currentWindow() == this && isVisible()) {
    s_geckoDrag->sourceHidden = true;
    hide();
  }
  return true;
}

uint64_t BrowserWindow::insertTransferProxy(const BrowserTabInfo &from, int index) {
  BrowserTabInfo proxy;
  proxy.id = s_tabIdSequence.fetch_add(1);
  proxy.title = from.title;
  proxy.url = from.url;
  proxy.icon = from.icon.isNull() ? BrowserIcons::appIcon() : from.icon;
  proxy.isPinned = from.isPinned;
  proxy.isInternal = true;
  proxy.internalId = QStringLiteral("gecko-transfer-proxy");
  proxy.isTransferProxy = true;
  // An empty page area, as a Gecko page before it is shown.
  auto *page = new QWidget(pageStack_);
  page->setAutoFillBackground(true);
  QPalette palette = page->palette();
  palette.setColor(QPalette::Window, QColor(18, 24, 32));
  page->setPalette(palette);
  proxy.content = page;
  const int at = std::clamp(index, 0, static_cast<int>(tabs_.size()));
  tabs_.insert(at, proxy);
  pageStack_->insertWidget(at, page);
  tabStrip_->insertTab(at, proxy.id, proxy.title, proxy.icon, proxy.isPinned);
  updateSidePanelTabs();
  switchTab(at);
  return proxy.id;
}

BrowserTabInfo BrowserWindow::takeTransferProxy(int index) {
  BrowserTabInfo proxy = tabs_.takeAt(index);
  if (proxy.content) {
    pageStack_->removeWidget(proxy.content);
    proxy.content->deleteLater();
  }
  tabStrip_->removeTab(index);
  updateSidePanelTabs();
  if (!tabs_.isEmpty()) switchTab(std::clamp(index, 0, static_cast<int>(tabs_.size()) - 1));
  return proxy;
}

void BrowserWindow::dropTransferProxy(uint64_t proxyId) {
  const int index = findIndexByTabId(proxyId);
  if (index < 0 || !tabs_[index].isTransferProxy) return;
  takeTransferProxy(index);
  if (tabs_.isEmpty()) close();
}

// The gesture ended. Cancelled: it already brought the stand-in home (the
// controller's transfer back); anything left of it goes. Dropped in another
// window: the live tab's one move starts; its stand-in waits there for it.
void BrowserWindow::finishGeckoDrag(bool completed) {
  if (!s_geckoDrag) return;
  const GeckoDragTransfer drag = *s_geckoDrag;
  s_geckoDrag.reset();
  BrowserWindow *source = drag.source;
  BrowserWindow *target = drag.proxyWindow;
  const int proxy = target && drag.proxyId ? target->findIndexByTabId(drag.proxyId) : -1;
  const auto restore = [&] {
    if (proxy >= 0 && target) target->dropTransferProxy(drag.proxyId);
    if (source && drag.sourceHidden) {
      source->show();
      source->raise();
    }
  };
  if (!completed || !source || !target || proxy < 0) {
    restore();
    return;
  }
  const int live = source->findIndexByTabId(drag.tabId);
  target->tabs_[proxy].transferPending = true;
  if (live < 0 || !source->startGeckoTransfer(live, target, proxy, drag.proxyId)) {
    target->tabs_[proxy].transferPending = false;
    restore();
  }
}

void BrowserWindow::installTabDragDelegates() {
  auto &dragController = dalinira::desktop_tabs::TabDragController::instance();

  dragController.setDetachedWindowFactory(
      [](QWidget *originWin, uint64_t tabId) -> QWidget * {
        auto *origin = dynamic_cast<BrowserWindow *>(originWin);
        // No window for a tab that cannot move: the drag stays in the strip.
        if (!origin || !origin->canDragTabToAnotherWindow(tabId)) return nullptr;
        auto *captureShell = new BrowserWindow(origin->services(), /*isCaptureShell=*/true);
        return captureShell;
      });

  dragController.setDetachTransferDelegate(
      [](QWidget *destWin, QWidget *originWin, uint64_t tabId, int targetIndex) -> bool {
        auto *origin = dynamic_cast<BrowserWindow *>(originWin);
        auto *dest   = dynamic_cast<BrowserWindow *>(destWin);
        if (!origin || !dest) return false;
        return origin->transferTabTo(tabId, dest, targetIndex);
      });

  dragController.setTabTransferDelegate(
      [](QWidget *fromWin, QWidget *toWin, uint64_t tabId, int targetIndex) -> bool {
        auto *source = dynamic_cast<BrowserWindow *>(fromWin);
        auto *dest   = dynamic_cast<BrowserWindow *>(toWin);
        if (!source || !dest) return false;
        return source->transferTabTo(tabId, dest, targetIndex);
      });

  dragController.setTabMoveDelegate(
      [](QWidget *win, int fromIndex, int toIndex) {
        auto *bw = dynamic_cast<BrowserWindow *>(win);
        if (!bw) return;
        bw->moveTab(fromIndex, toIndex);
      });

  // A Gecko tab's drag ends with its one live move (or none).
  static bool finishConnected = false;
  if (!finishConnected) {
    finishConnected = true;
    QObject::connect(&dragController, &dalinira::desktop_tabs::TabDragController::dragFinished, qApp,
                     [](dalinira::desktop_tabs::EndDragReason reason) {
      finishGeckoDrag(reason == dalinira::desktop_tabs::EndDragReason::Completed);
    });
  }
}

void BrowserWindow::endTabTransfer() {
  if (pendingTransfers_ > 0) --pendingTransfers_;
  if (!pendingTransfers_ && closeAfterTransfers_) {
    closeAfterTransfers_ = false;
    QTimer::singleShot(0, this, [window = QPointer<BrowserWindow>(this)] { if (window) window->close(); });
  }
}

bool BrowserWindow::moveTabTo(int sourceIndex, BrowserWindow *destination, int targetIndex) {
  if (!destination || sourceIndex < 0 || sourceIndex >= tabs_.size()) return false;
  if (tabs_[sourceIndex].isTor) return false;
  const auto *activePlatform = activeWebAppTab();
  const uint64_t activePlatformId = activePlatform ? activePlatform->id : 0;
  if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(tabs_[sourceIndex].engineView.data())) {
    const uint64_t movingId = tabs_[sourceIndex].id;
    // Disconnect the window-owned policy and UI handlers below. The
    // destination wires them again in this same turn.
    if (auto *controller = gecko->findChild<GeckoNewTabController *>(QString(), Qt::FindDirectChildrenOnly))
      controller->setWindow(destination);
    // The host refuses a move while a permission request waits; nothing of
    // this tab may stay in this window's queue either.
    geckoPermissionQueue_.removeIf([movingId](const GeckoPermissionRequest &r) { return r.tabId == movingId; });
    if (activeGeckoPermission_ && activeGeckoPermission_->tabId == movingId) {
      activeGeckoPermission_.reset();
      disconnect(geckoPermissionChoice_);
      if (permissionBubble_) permissionBubble_->hide();
    }
    // Visit permissions belong to the tab, whichever window shows it.
    for (auto it = tabSessionGrants_.begin(); it != tabSessionGrants_.end();) {
      if (it->tabId == movingId) {
        destination->tabSessionGrants_.insert(*it);
        it = tabSessionGrants_.erase(it);
      } else {
        ++it;
      }
    }
  }

  BrowserTabInfo info = tabs_.takeAt(sourceIndex);
  if (info.groupId.has_value() && groupModel_) {
    const QUuid oldGid = *info.groupId;
    groupModel_->removeTabFromGroup(info.id);
    if (groupModel_->groupTabCount(oldGid) == 0) {
      groupModel_->removeGroup(oldGid);
    }
    info.groupId = std::nullopt; // Single detached tab leaves old group
  }
  if (info.content) {
    info.content->disconnect(this);
    pageStack_->removeWidget(info.content);
  }
  tabStrip_->removeTab(sourceIndex);

  // The destination window owns the tab from now on (sleep policy, active
  // tab, internal-page lookups are per window).
  if (services_.tabManager && !info.uuid.isNull())
    services_.tabManager->transfer(info.uuid, destination, false);
  destination->adoptTab(info, targetIndex);

  if (tabs_.isEmpty()) {
    if (!isCaptureShell_) {
      close();
    } else {
      hide();
    }
  } else {
    const int previousIndex = activePlatformId ? findIndexByTabId(activePlatformId) : -1;
    const int newIdx = previousIndex >= 0 ? previousIndex
        : std::clamp(sourceIndex, 0, static_cast<int>(tabs_.size()) - 1);
    switchTab(newIdx);
  }

  return true;
}

void BrowserWindow::adoptTab(BrowserTabInfo info, int targetIndex) {
  const int idx = (targetIndex >= 0 && targetIndex <= tabs_.size())
      ? targetIndex : tabs_.size();

  if (info.icon.isNull()) {
    info.icon = BrowserIcons::appIcon();
  }

  tabs_.insert(idx, info);
  if (info.content) {
    info.content->setParent(pageStack_);
    pageStack_->insertWidget(idx, info.content);
    if (info.engineView) wireEngineViewSignals(info.engineView.data(), info.id);
  }

  tabStrip_->insertTab(idx, info.id, info.title, info.icon, info.isPinned);
  if (info.isTor) tabStrip_->setTabTor(idx, true);
  syncTabManagerOrder();
  if (info.groupId.has_value() && groupModel_ && groupModel_->hasGroup(*info.groupId)) {
    groupModel_->setTabGroup(info.id, *info.groupId);
  }
  switchTab(idx);
  if (!isVisible()) show();
  raise();
}

int BrowserWindow::indexOfEngineView(const dalinira::engine::EngineView *view) const {
  for (int i = 0; i < tabs_.size(); ++i) {
    if (view && tabs_[i].engineView == view) return i;
  }
  return -1;
}

int BrowserWindow::findIndexByTabId(uint64_t tabId) const {
  for (int i = 0; i < tabs_.size(); ++i) {
    if (tabs_[i].id == tabId) return i;
  }
  return -1;
}

uint64_t BrowserWindow::findTabIdByIndex(int index) const {
  if (index >= 0 && index < tabs_.size()) {
    return tabs_[index].id;
  }
  return 0;
}

dalinira::engine::EngineView *BrowserWindow::currentEngineView() const {
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx >= 0 && idx < tabs_.size() && tabs_[idx].engineView) {
    return tabs_[idx].engineView.data();
  }
  return nullptr;
}

bool BrowserWindow::currentEngineSupports(dalinira::engine::EngineCapability capability) const {
  using dalinira::engine::EngineBackend;
  using dalinira::engine::EngineType;
  if (isActiveTabTor()) {
    return currentEngineView() && (capability == dalinira::engine::EngineCapability::Navigation ||
                                    capability == dalinira::engine::EngineCapability::History ||
                                    capability == dalinira::engine::EngineCapability::Popups);
  }
  const dalinira::engine::EngineView *engineView = currentEngineView();
  // Without a tab, this window's workspace engine.
  const EngineType type = engineView ? engineView->engineType() : currentWorkspaceEngine_;
  EngineBackend *backend = EngineBackend::backendForType(type);
  if (!backend) {
    EngineBackend *selected = EngineBackend::instance();
    if (selected && selected->engineType() == type) backend = selected;
  }
  // No engine backend (a test window without one): nothing is supported.
  return backend && backend->supportsCapability(capability);
}

void BrowserWindow::enableForEngine(QAction *action, dalinira::engine::EngineCapability capability,
                                    bool enabled) const {
  if (!action) return;
  if (currentEngineSupports(capability)) {
    action->setEnabled(enabled);
    return;
  }
  action->setEnabled(false);
  action->setToolTip(I18n::text(QStringLiteral("common.unavailable_engine")));
}

dalinira::engine::EngineCapability BrowserWindow::savePageCapability() const {
  using dalinira::engine::EngineCapability;
  return currentEngineSupports(EngineCapability::PageSave) ? EngineCapability::PageSave : EngineCapability::PrintToPdf;
}

QUrl BrowserWindow::currentTabUrl() const {
  if (auto *ev = currentEngineView()) return ev->url();
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx >= 0 && idx < tabs_.size()) return tabs_[idx].url;
  return QUrl{};
}

QString BrowserWindow::currentTabTitle() const {
  if (auto *ev = currentEngineView()) return ev->title();
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx >= 0 && idx < tabs_.size()) return tabs_[idx].title;
  return QString{};
}

bool BrowserWindow::currentTabAudible() const {
  if (auto *ev = currentEngineView()) return ev->isAudible();
  return false;
}

QUrl BrowserWindow::currentActiveWebUrl() const {
  if (isActiveTabTor()) return {};
  const QUrl tabUrl = currentTabUrl();
  if (webApp_) {
    return activeWebAppTab() && (tabUrl.scheme() == QLatin1String("https") || tabUrl.scheme() == QLatin1String("http"))
        ? tabUrl : QUrl();
  }
  if (!tabUrl.isEmpty() && !isNewTabUrl(tabUrl) && tabUrl.scheme() != QLatin1String("dalinira")) {
    return tabUrl;
  }
  return lastActiveWebUrl_;
}

// A page closed its own window (window.close() in a popup). The engine only
// allows it for windows a script opened. The last tab closes the window.
void BrowserWindow::closeTabForWindowClose(uint64_t tabId) {
  const int idx = findIndexByTabId(tabId);
  if (idx < 0) return;
  if (tabs_.size() > 1) closeTab(idx);
  else close();
}

void BrowserWindow::onEngineFaviconLoaded(const QUrl &pageUrl, const QIcon &icon) {
  if (services_.profileService && !icon.isNull()) {
    cacheNewTabFavicon(services_.profileService, pageUrl, icon);
    syncNewTabViews();
    updateBookmarkIconsForUrl(pageUrl, icon);
    if (langPasswordPopup_ && langPasswordPopup_->isVisible()) {
      const QString origin = CredentialVaultManager::canonicalHttpsOrigin(pageUrl);
      if (!origin.isEmpty()) langPasswordPopup_->updateSiteIcon(origin, icon);
    }
  }
}

void BrowserWindow::syncNewTabViews() {
  if (!services_.profileService) return;
  const auto makeTopSitesScript = [&](const QString &engine) {
    return newTabTopSitesUpdateScript(collectNewTabFrequentSites(services_.profileService, 6, engine),
                                      collectNewTabBookmarks(services_.profileService, 6, engine));
  };
  // An engine view's New Tab shows its own engine's workspace data, by engine
  // key, made when one of its pages needs it.
  QHash<QString, QString> engineViewTopSitesScripts;
  const QString downloadCountScript = newTabDownloadCountScript(totalDownloadCount());
  const bool showDownloads = storedNewTabCardSettings().showDownloads;
  const QString cardSettingsScript = newTabCardSettingsUpdateScript(showDownloads);

  const auto makeAppearanceScript = [&](const QString &engine) {
    QJsonArray customShortcuts;
    for (const auto &value : dalinira::newtab::shortcuts::load()) {
      auto entry = value.toObject();
      requestNewTabShortcutFavicon(services_.profileService, QUrl(entry.value(QStringLiteral("url")).toString()), this, [this] { syncNewTabViews(); });
      entry.insert(QStringLiteral("icon"), newTabFaviconUrl(services_.profileService, QUrl(entry.value(QStringLiteral("url")).toString())));
      customShortcuts.append(entry);
    }
    QJsonObject appearanceConfig{
        {QStringLiteral("topSitesSource"), dalinira::newtab::shortcuts::source()},
        {QStringLiteral("customShortcuts"), customShortcuts},
        {QStringLiteral("visible"), dalinira::ui_profile::getVisualValue(QStringLiteral("browser/showFrequentSites"), true).toBool()},
        {QStringLiteral("panelOpacity"), dalinira::ui_profile::getVisualValue(QStringLiteral("browser/frequentSitesPanelOpacity"), 72).toInt()},
        {QStringLiteral("iconOpacity"), dalinira::ui_profile::getVisualValue(QStringLiteral("browser/frequentSitesIconOpacity"), 82).toInt()},
        {QStringLiteral("hiddenSites"), QJsonArray::fromStringList(services_.profileService->hiddenFrequentSites(engine))},
        {QStringLiteral("showDownloadsCard"), showDownloads},
    };
    if (!dalinira::ui_profile::getVisualValue(QStringLiteral("browser/topSitesSource")).isValid())
      appearanceConfig.remove(QStringLiteral("topSitesSource"));
    // The drawer's own settings (theme, dim, clock, search box), kept by DaliNira.
    const QJsonObject drawer = storedNewTabVisualSettings();
    for (auto it = drawer.begin(); it != drawer.end(); ++it) appearanceConfig.insert(it.key(), it.value());
    if (dalinira::ui_profile::getVisualValue(
            QStringLiteral("browser/backgroundPreferenceSet"), false).toBool()) {
      appearanceConfig.insert(QStringLiteral("backgroundVisible"), dalinira::ui_profile::getVisualValue(
          QStringLiteral("browser/backgroundVisible"), false).toBool());
      appearanceConfig.insert(QStringLiteral("backgroundSource"), dalinira::ui_profile::getVisualValue(
          QStringLiteral("browser/backgroundSource"), QStringLiteral("builtin")).toString());
    }
    const QString appearanceJson = QString::fromUtf8(QJsonDocument(appearanceConfig).toJson(QJsonDocument::Compact));
    return QStringLiteral(
        "window.daliniraFrequentSiteConfig=%1;"
        "if(typeof window.applyFrequentConfig==='function')window.applyFrequentConfig();").arg(appearanceJson);
  };
  QHash<QString, QString> engineViewAppearanceScripts;

  auto *backgroundStore = services_.profileService->newTabBackgroundStore();
  const bool backgroundAvailable = backgroundStore && backgroundStore->hasValidManagedImage();
  const QFileInfo backgroundInfo(backgroundStore ? backgroundStore->managedImagePath() : QString{});
  const quint64 backgroundRevision = backgroundAvailable
      ? static_cast<quint64>(backgroundInfo.lastModified().toMSecsSinceEpoch())
          ^ static_cast<quint64>(backgroundInfo.size())
      : 0;
  const QString backgroundScript = newTabBackgroundStateUpdateScript(backgroundAvailable, backgroundRevision);

  for (const BrowserTabInfo &tab : std::as_const(tabs_)) {
    if (tab.engineView && isNewTabUrl(tab.engineView->url())) {
      if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(tab.engineView)) {
        if (auto *controller = gecko->findChild<GeckoNewTabController *>(QString(), Qt::FindDirectChildrenOnly))
          controller->refreshNow();
        continue;
      }
      const QString engine = dalinira::engine::engineKey(tab.engineView->engineType());
      if (!engineViewTopSitesScripts.contains(engine)) {
        engineViewTopSitesScripts.insert(engine, makeTopSitesScript(engine));
        engineViewAppearanceScripts.insert(engine, makeAppearanceScript(engine));
      }
      tab.engineView->runJavaScript(engineViewTopSitesScripts.value(engine));
      tab.engineView->runJavaScript(downloadCountScript);
      tab.engineView->runJavaScript(cardSettingsScript);
      tab.engineView->runJavaScript(engineViewAppearanceScripts.value(engine));
      tab.engineView->runJavaScript(backgroundScript);
      const bool enabled = services_.profileService->searchSuggestions()->isEnabled() && !isIncognito();
      tab.engineView->runJavaScript(QStringLiteral(
          "if(window.daliniraSuggestionConsent)window.daliniraSuggestionConsent(%1,%2);")
          .arg(enabled ? QStringLiteral("true") : QStringLiteral("false"),
               isIncognito() ? QStringLiteral("false") : QStringLiteral("true")));
    }
  }
  scheduleSidePanelBackdrop();
}

void BrowserWindow::handleFrequentSitesCommand(const QString &op, const QUrl &url, const QString &engine, const QString &name, const QString &original) {
  if (!services_.profileService || isIncognito()) return;
  if (op == QLatin1String("add-shortcut")) {
    if (!dalinira::newtab::shortcuts::add(name, url.toString())) return;
    syncNewTabViews();
  } else if (op == QLatin1String("edit-shortcut")) {
    if (!dalinira::newtab::shortcuts::edit(original, name, url.toString())) return;
    syncNewTabViews();
  } else if (op == QLatin1String("remove-shortcut")) {
    dalinira::newtab::shortcuts::remove(url);
    syncNewTabViews();
  } else if (op == QLatin1String("set-source")) {
    if (!QStringList{QStringLiteral("frequent"), QStringLiteral("bookmarks"), QStringLiteral("custom")}.contains(name)) return;
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/topSitesSource"), name);
    syncNewTabViews();
  } else if (op == QLatin1String("set-visible")) {
    if (name != QLatin1String("1") && name != QLatin1String("0")) return;
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/showFrequentSites"), name == QLatin1String("1"));
    syncNewTabViews();
  } else if (op == QLatin1String("hide")) {
    services_.profileService->hideFrequentSite(url, engine);
    syncNewTabViews();
  } else if (op == QLatin1String("restore")) {
    services_.profileService->restoreHiddenFrequentSites(engine);
    syncNewTabViews();
  } else if (op == QLatin1String("remove-bookmark") || op == QLatin1String("remove-quick-access")) {
    services_.profileService->removeQuickAccess(url, engine);
    syncNewTabViews();
  }
}

void BrowserWindow::handleEngineInternalNavigation(dalinira::engine::EngineView *sourceView,
                                                   const QUrl &url) {
  if (!sourceView || url.scheme() != QLatin1String("dalinira")) return;

  const QString host = url.host().toLower();
  if (host == QLatin1String("audio-effects")) { showAudioEffects(); return; }
  if (host == QLatin1String("eq-presets")) { showEqPresetBrowser(); return; }
  if (host == QLatin1String("downloads")) { showMediaDownloads(); return; }
  if (host == QLatin1String("settings")) { showSettings(); return; }
  if (host == QLatin1String("lang-password") || host == QLatin1String("passwords")) { showPasswords(); return; }
  if (host == QLatin1String("blocker")) { showSettings(SettingsPage::Category::Privacy); return; }

  if (currentEngineView() != sourceView || !isNewTabUrl(sourceView->url())) return;

  const QUrlQuery query(url);
  if (host == QLatin1String("search-engine")) {
    const QString engine = query.queryItemValue(QStringLiteral("engine"));
    if (QStringList{QStringLiteral("Google"), QStringLiteral("DuckDuckGo"),
                    QStringLiteral("Startpage"), QStringLiteral("Mojeek")}.contains(engine))
      setSearchEngine(engine);
    return;
  }
  if (host == QLatin1String("card-settings")) {
    const bool downloads = query.queryItemValue(QStringLiteral("downloads")) == QLatin1String("1");
    storeNewTabCardSettings({downloads});
    syncNewTabViews();
    return;
  }
  if (host == QLatin1String("newtab-settings")) {
    if (storeNewTabVisualSetting(query.queryItemValue(QStringLiteral("key")), query.queryItemValue(QStringLiteral("value"))))
      syncNewTabViews();
    return;
  }
  if (host == QLatin1String("suggest")) {
    handleEngineSuggestCommand(sourceView, url);
    return;
  }
  if (host == QLatin1String("frequent-sites")) {
    const QString op = query.queryItemValue(QStringLiteral("op"));
    const QString targetUrlStr = query.queryItemValue(QStringLiteral("url"), QUrl::FullyDecoded);
    handleFrequentSitesCommand(op, QUrl(targetUrlStr), dalinira::engine::engineKey(sourceView->engineType()),
        query.queryItemValue(QStringLiteral("name"), QUrl::FullyDecoded),
        query.queryItemValue(QStringLiteral("original"), QUrl::FullyDecoded));
    return;
  }
  if (host == QLatin1String("background-preference")) {
    const QString source = query.queryItemValue(QStringLiteral("source"));
    static const QStringList allowedSources{
        QStringLiteral("builtin"), QStringLiteral("custom"), QStringLiteral("solid-indigo"),
        QStringLiteral("solid-magenta"), QStringLiteral("solid-teal"), QStringLiteral("solid-ember"),
        QStringLiteral("gradient-violet"), QStringLiteral("gradient-aurora"),
        QStringLiteral("gradient-ocean"), QStringLiteral("gradient-sunset")};
    if (!allowedSources.contains(source)) return;
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/backgroundSource"), source);
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/backgroundVisible"),
                                         query.queryItemValue(QStringLiteral("visible")) == QLatin1String("1"));
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/backgroundPreferenceSet"), true);
    if (query.hasQueryItem(QStringLiteral("theme")))  // a chosen background shows with Flow
      storeNewTabVisualSetting(QStringLiteral("theme"), query.queryItemValue(QStringLiteral("theme")));
    syncNewTabViews();
    return;
  }
  if (host == QLatin1String("newtab-background")) {
    const QString command = query.queryItemValue(QStringLiteral("op"));
    if (command == QLatin1String("pick") || command == QLatin1String("remove"))
      handleEngineNewTabBackgroundCommand(sourceView, command);
  }
}

void BrowserWindow::handleEngineNewTabBackgroundCommand(dalinira::engine::EngineView *sourceView,
                                                        const QString &command) {
  if (!sourceView || currentEngineView() != sourceView || !isNewTabUrl(sourceView->url()) ||
      isIncognito() || !services_.profileService) return;
  auto *store = services_.profileService->newTabBackgroundStore();
  if (!store) return;

  bool ok = false;
  bool selectCustom = false;
  QString message;
  if (command == QLatin1String("pick")) {
    const QString selectedPath = QFileDialog::getOpenFileName(
        this, I18n::text(QStringLiteral("newtab.choose_background")),
        QStandardPaths::writableLocation(QStandardPaths::PicturesLocation),
        I18n::text(QStringLiteral("newtab.image_filter")));
    if (selectedPath.isEmpty()) {
      sourceView->runJavaScript(QStringLiteral(
          "if(window.daliniraBackgroundCancelled)window.daliniraBackgroundCancelled();"));
      return;
    }
    const auto result = store->importImage(selectedPath);
    ok = result.ok();
    selectCustom = ok;
    message = ok ? I18n::text(QStringLiteral("newtab.background_applied")) : result.message;
  } else if (command == QLatin1String("remove")) {
    ok = store->removeManagedImage();
    message = ok ? I18n::text(QStringLiteral("newtab.background_removed")) : I18n::text(QStringLiteral("newtab.background_remove_failed"));
  } else {
    return;
  }

  const bool available = store->hasValidManagedImage();
  const QFileInfo info(store->managedImagePath());
  const quint64 revision = available
      ? static_cast<quint64>(info.lastModified().toMSecsSinceEpoch()) ^ static_cast<quint64>(info.size())
      : 0;
  const QString resultScript = newTabBackgroundResultScript(ok, message, available, revision, selectCustom);

  if (ok) {
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/backgroundSource"),
                                         selectCustom ? QStringLiteral("custom") : QStringLiteral("builtin"));
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/backgroundVisible"), true);
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/backgroundPreferenceSet"), true);
    if (selectCustom) storeNewTabVisualSetting(QStringLiteral("theme"), QStringLiteral("flow"));  // the image shows with Flow
  }

  for (const BrowserTabInfo &tab : std::as_const(tabs_)) {
    if (!tab.engineView || !isNewTabUrl(tab.engineView->url())) continue;
    // The result changes the background with a new revision, so the page can
    // paint the imported image immediately (no reload, which races the page's
    // own persistence).
    tab.engineView->runJavaScript(resultScript);
  }
}

void BrowserWindow::onOmniboxReturnPressed() {
  if (suggestionActivated_) return;
  const auto index = suggestionCompleter_->popup()->currentIndex();
  if (suggestionCompleter_->popup()->isVisible() && index.isValid()) {
    activateSuggestion(index.data(Qt::UserRole + 1).toUrl(), index.data(Qt::DisplayRole).toString(),
                       index.data(Qt::UserRole + 2).toString());
    return;
  }
  navigateFromUserInput(omnibox_->text());
}

void BrowserWindow::showOmniboxContextMenu(const QPoint &pos) {
  if (!omnibox_ || isActiveTabTor()) return;
  const QPoint globalPos = omnibox_->mapToGlobal(pos);
  // The right-button press has just given the keyboard back from the page to
  // Qt (GeckoPresentationSurface::returnKeyboardToQt, an X11 focus change).
  // Open the menu once that has been handled, so the handover cannot end the
  // popup's grab the moment it opens.
  // As in other browsers, the menu replaces the suggestion list: two popups
  // competing for the pointer left the menu unreachable or closed it at once.
  omniboxMenuOpen_ = true;
  if (suggestionPopup_ && suggestionPopup_->isVisible()) suggestionPopup_->hide();
  QTimer::singleShot(0, this, [this, globalPos] {
    if (!omnibox_ || !omnibox_->isVisible()) {
      omniboxMenuOpen_ = false;
      return;
    }
    if (suggestionPopup_ && suggestionPopup_->isVisible()) suggestionPopup_->hide();
    QLineEdit *edit = omnibox_;
    const bool editable = !edit->isReadOnly() && edit->isEnabled();
    const bool hasSelection = edit->hasSelectedText();
    const QString clipboard = QGuiApplication::clipboard()->text().simplified();

    auto *menu = new QMenu(edit);
    menu->setObjectName(QStringLiteral("omniboxContextMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    const auto addEdit = [menu](const QString &key, QKeySequence::StandardKey shortcut, bool enabled,
                                auto &&slot) {
      QAction *action = menu->addAction(I18n::text(key));
      action->setShortcut(shortcut);
      action->setShortcutContext(Qt::WidgetShortcut);  // a label only: the line edit owns the keys
      action->setEnabled(enabled);
      QObject::connect(action, &QAction::triggered, menu, std::forward<decltype(slot)>(slot));
      return action;
    };
    addEdit(QStringLiteral("omnibox.context.undo"), QKeySequence::Undo, editable && edit->isUndoAvailable(),
            [edit] { edit->undo(); });
    menu->addSeparator();
    addEdit(QStringLiteral("omnibox.context.cut"), QKeySequence::Cut, editable && hasSelection,
            [edit] { edit->cut(); });
    addEdit(QStringLiteral("context.copy"), QKeySequence::Copy, hasSelection, [edit] { edit->copy(); });
    addEdit(QStringLiteral("omnibox.context.paste"), QKeySequence::Paste, editable && !clipboard.isEmpty(),
            [edit] { edit->paste(); });
    if (editable && !clipboard.isEmpty()) {
      const QString engine = currentSearchEngine();
      const auto resolution = dalinira::core::AddressInputResolver::resolve(
          clipboard, engine, QLocale::system(), candidateProvider_.get());
      const bool search = resolution.classification == dalinira::core::AddressInputClassification::Search;
      QString label;
      if (search) {
        QString shown = clipboard;
        if (shown.size() > 40) shown = shown.left(39) + QChar(0x2026);
        label = I18n::text(QStringLiteral("omnibox.context.paste_and_search")).arg(shown);
      } else {
        label = I18n::text(QStringLiteral("omnibox.context.paste_and_go"));
      }
      QAction *pasteGo = menu->addAction(label);
      connect(pasteGo, &QAction::triggered, this, [this, clipboard] {
        if (!omnibox_) return;
        omnibox_->setText(clipboard);
        navigateFromUserInput(clipboard);
      });
    }
    addEdit(QStringLiteral("omnibox.context.delete"), QKeySequence::Delete, editable && hasSelection,
            [edit] { edit->del(); });
    menu->addSeparator();
    addEdit(QStringLiteral("omnibox.context.select_all"), QKeySequence::SelectAll, !edit->text().isEmpty(),
            [edit] { edit->selectAll(); });
    menu->addSeparator();
    QAction *engines = menu->addAction(I18n::text(QStringLiteral("omnibox.context.manage_search_engines")));
    connect(engines, &QAction::triggered, this, [this] { showSettings(SettingsPage::Category::Search); });
    connect(menu, &QMenu::aboutToHide, this, [this] { omniboxMenuOpen_ = false; });
    menu->popup(globalPos);
  });
}

void BrowserWindow::navigateFromUserInput(const QString &rawInput, const QString &searchEngine) {
  const QString input = rawInput.trimmed();
  if (input.isEmpty()) return;
  // The edit is committed: let the resulting navigation update the omnibox.
  if (omnibox_) omnibox_->setModified(false);
  if (isActiveTabTor()) {
    // Tor tabs search DuckDuckGo by default; the normal engine preference is untouched.
    const QString engine = searchEngine.isEmpty() ? QStringLiteral("DuckDuckGo") : searchEngine;
    const auto resolution = dalinira::core::AddressInputResolver::resolve(input, engine, QLocale::system());
    navigateCurrentTab(resolution.url);
    return;
  }

  // Prevent recursion or loop if dalinira://navigate is passed
  if (input.startsWith(QStringLiteral("dalinira://navigate"), Qt::CaseInsensitive)) {
    return;
  }

  // Check for internal dalinira:// schemes
  if (input.startsWith(QStringLiteral("dalinira://"), Qt::CaseInsensitive)) {
    const QUrl internalUrl(input);
    const QString host = internalUrl.host().toLower();
    if (host == QLatin1String("welcome") || host == QLatin1String("onboarding")) { showOnboarding(); return; }
    if (host == QLatin1String("settings")) { showSettings(); return; }
    if (host == QLatin1String("lang-password") || host == QLatin1String("passwords")) { showPasswords(); return; }
    if (host == QLatin1String("audio-effects")) { showAudioEffects(); return; }
    if (host == QLatin1String("eq-presets")) { showEqPresetBrowser(); return; }
    if (host == QLatin1String("blocker")) { showSettings(SettingsPage::Category::Privacy); return; }
    if (host == QLatin1String("downloads")) { showMediaDownloads(); return; }
    if (host == QLatin1String("listen") || host == QLatin1String("pulse")) { showSongFinder(); return; }
    if (host == QLatin1String("listen-settings")) { showSongFinderSettings(); return; }
    if (host == QLatin1String("newtab") || host == QLatin1String("incognito")) {
      const QUrl newTabUrl(isIncognito() ? QStringLiteral("dalinira://incognito/") : QStringLiteral("dalinira://newtab/"));
      const int active = tabStrip_ ? tabStrip_->currentIndex() : -1;
      if (active >= 0 && active < tabs_.size() && tabs_[active].internalId == QLatin1String("local-media-player")) {
        addNewTab(newTabUrl); return;
      }
      addNewTab(newTabUrl);
      return;
    }
  }

  const QString engine = searchEngine.isEmpty() ? currentSearchEngine() : searchEngine;
  auto resolution = dalinira::core::AddressInputResolver::resolve(
      input, engine, QLocale::system(), candidateProvider_.get());
  if (resolution.classification == dalinira::core::AddressInputClassification::Search
      && services_.profileService) {
    const QUrl customUrl = services_.profileService->searchUrlForEngine(
        engine, resolution.searchQuery.isEmpty() ? input : resolution.searchQuery);
    if (customUrl.isValid()) resolution.url = customUrl;
  }
  QUrl url = resolution.url;
  if (!url.isValid() || url.isEmpty()) return;

  const bool adultProtection = services_.profileService
      ? services_.profileService->isAdultContentProtectionEnabled() : true;
  if (adultProtection && dalinira::core::AdultContentProtectionService::instance().isBlocked(url)) {
    url = QUrl(QStringLiteral("dalinira://blocked/adult"));
  }

  if (resolution.classification == dalinira::core::AddressInputClassification::Search &&
      usesPersistentProfile() && !isActiveTabTor()) {
    services_.profileService->recordSearch(resolution.searchQuery.isEmpty() ? input : resolution.searchQuery);
  }

  navigateCurrentTab(url, resolution.classification != dalinira::core::AddressInputClassification::Search);
}

void BrowserWindow::navigateCurrentTab(const QUrl &url, bool typed) {
  if (!url.isValid() || url.isEmpty()) return;
  if (omnibox_) omnibox_->setModified(false);
  const int activeIdx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (activeIdx >= 0 && activeIdx < tabs_.size() && tabs_[activeIdx].isTor) {
    // Fail-closed: navigation from a Tor tab MUST NEVER open a normal Gecko tab
    // or fall back to direct host internet.
    auto *tor = torService();
    if (!tor || !tor->canOpenTorTab()) {
      updateTorTabVisuals();
      return;
    }
    if (auto *view = currentEngineView();
        view && (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"))) {
      view->load(url);
    }
    return;
  }
  if (url.scheme() == QLatin1String("dalinira")) {
    const QString host = url.host().toLower();
    if (host == QLatin1String("lang-password") || host == QLatin1String("passwords")) {
      showPasswords();
      return;
    }
    if (host == QLatin1String("blocker")) {
      showSettings(SettingsPage::Category::Privacy);
      return;
    }
  }
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx >= 0 && idx < tabs_.size() && tabs_[idx].internalId == QLatin1String("local-media-player")) {
    // Navigation out of the native player gets a normal tab and origin.
    const int destination = addNewTab(url);
    if (typed && destination >= 0 && destination < tabs_.size() && !tabs_[destination].isInternal)
      tabs_[destination].expectedTypedUrl = url;
    return;
  }
  const auto markCurrentTab = [&] {
    tabs_[idx].expectedTypedUrl = typed ? url : QUrl{};
    tabs_[idx].url = url;
    updateBookmarkBarVisibility();
  };
  if (auto *ev = currentEngineView()) {
    if (idx >= 0 && idx < tabs_.size() && tabs_[idx].engineView == ev) markCurrentTab();
    if (layoutController_) layoutController_->releaseKeyboardReveal();
    ev->setFocus(Qt::OtherFocusReason);
    ev->load(url);
    return;
  }
  // The current tab is an internal Qt page (Settings, ...) that cannot show web content.
  const int newIdx = addNewTab(url);
  if (newIdx >= 0 && newIdx < tabs_.size() && !tabs_[newIdx].isInternal)
    tabs_[newIdx].expectedTypedUrl = typed ? url : QUrl{};
}

void BrowserWindow::openBookmarkUrl(const QUrl &url, bool newTab) {
  if (!url.isValid() || url.isEmpty()) return;
  if (newTab && isActiveTabTor()) openTorTab(url);
  else if (newTab) addNewTab(url);
  else navigateCurrentTab(url);
}

void BrowserWindow::activateSearchSuggestion(const QString &query) {
  const QString text = query.simplified().left(256);
  if (text.isEmpty()) return;
  const QString engine = currentSearchEngine();
  // A search suggestion is already the final query: build the engine's search
  // URL exactly once. Never re-resolve it as typed input (e.g. "github" must
  // search, not open a well-known site).
  const QUrl url = services_.profileService
      ? services_.profileService->searchUrlForEngine(engine, text)
      : dalinira::core::AddressInputResolver::searchUrlForEngine(engine, text);
  if (!url.isValid()) return;
  if (usesPersistentProfile() && !isActiveTabTor()) services_.profileService->recordSearch(text);
  navigateCurrentTab(url);
}

void BrowserWindow::onBackClicked() {
  // An open web app panel goes back first, then the page's history.
  if (webAppPanelBack()) return;
  if (auto *ev = currentEngineView()) ev->back();
}

void BrowserWindow::onForwardClicked() {
  if (auto *ev = currentEngineView()) ev->forward();
}

void BrowserWindow::onReloadOrStopClicked() {
  if (auto *ev = currentEngineView()) {
    if (ev->isLoading()) {
      ev->stop();
    } else {
      ev->reload();
    }
  }
}

void BrowserWindow::onHomeClicked() {
  const QUrl homeUrl = isIncognito()
      ? QUrl(QStringLiteral("dalinira://incognito/"))
      : dalinira::startup::resolveNewWindowUrl(QSettings(), false);
  const int active = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (active >= 0 && active < tabs_.size() && tabs_[active].isTor) {
    updateTorTabVisuals();
    return;
  }
  if (active >= 0 && active < tabs_.size() && tabs_[active].internalId == QLatin1String("local-media-player")) {
    addNewTab(homeUrl); return;
  }
  if (auto *ev = currentEngineView()) {
    const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
    if (idx >= 0 && idx < tabs_.size() && tabs_[idx].engineView == ev) {
      tabs_[idx].url = homeUrl;
      updateBookmarkBarVisibility();
    }
    if (homeUrl == QUrl(QStringLiteral("about:blank")) &&
        qobject_cast<dalinira::engine::GeckoEngineView *>(ev) != nullptr) {
      addNewTab(homeUrl);
      return;
    }
    ev->load(homeUrl);
    return;
  }
  addNewTab(homeUrl);
}

void BrowserWindow::updateNavButtons() {
  updateWebAppTitleBar();
  if (auto *ev = currentEngineView()) {
    backBtn_->setEnabled(ev->canGoBack());
    forwardBtn_->setEnabled(ev->canGoForward());
    const bool isMedia = MediaDownloadService::isSupportedMediaUrl(ev->url()) &&
                         !isNewTabUrl(ev->url()) &&
                         ev->url().scheme() != QLatin1String("dalinira");
    if (mediaDownload_) {
      mediaDownload_->setEnabled(true);
      mediaDownload_->setProperty("activeMedia", isMedia);
      mediaDownload_->style()->unpolish(mediaDownload_);
      mediaDownload_->style()->polish(mediaDownload_);
      updateDownloadToolbar();
    }
    updateBookmarkButtonState();
    updateExtensionAction();
    return;
  }
  {
    backBtn_->setEnabled(false);
    forwardBtn_->setEnabled(false);
    if (mediaDownload_) {
      mediaDownload_->setEnabled(true);
      mediaDownload_->setProperty("activeMedia", false);
      mediaDownload_->style()->unpolish(mediaDownload_);
      mediaDownload_->style()->polish(mediaDownload_);
      updateDownloadToolbar();
    }
  }
  updateBookmarkButtonState();
  updateExtensionAction();
}

bool BrowserWindow::isCurrentTabLoading() const {
  if (auto *ev = currentEngineView()) return ev->isLoading();
  return false;
}

void BrowserWindow::updateReloadStopButton(bool isLoading) {
  // Load state of the active tab: leaving New Tab collapses an auto-hiding
  // panel as soon as the active URL leaves New Tab.
  updateSidePanelAutoHide();
  if (!reloadBtn_) return;
  if (isLoading) {
    reloadBtn_->setIcon(BrowserIcons::stopIcon());
    reloadBtn_->setToolTip(shortcutTooltip(QStringLiteral("toolbar.stop"), QStringLiteral("navigation.stop")));
  } else {
    reloadBtn_->setIcon(BrowserIcons::reloadIcon());
    reloadBtn_->setToolTip(shortcutTooltip(QStringLiteral("toolbar.reload"), QStringLiteral("navigation.reload")));
  }
}

void BrowserWindow::updateOmniboxForCurrentTab(bool force) {
  if (!force && omnibox_->hasFocus() && omnibox_->isModified()) return;
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx >= 0 && idx < tabs_.size() && tabs_[idx].internalId == QLatin1String("local-media-player")) {
    omnibox_->setText(QStringLiteral("dalinira://local-media-player"));
    return;
  }
  if (auto *ev = currentEngineView()) {
    const QString urlStr = ev->url().toString();
    if (!urlStr.isEmpty() && urlStr != QLatin1String("about:blank") && !isNewTabUrl(ev->url())) {
      omnibox_->setText(urlStr);
    } else {
      omnibox_->clear();
    }
  }
  if (navigationInSidePanel() && !omnibox_->hasFocus()) omnibox_->setCursorPosition(0);
}

// -----------------------------------------------------------------
// Feature Page Navigations
// -----------------------------------------------------------------
void BrowserWindow::updateDownloadToolbar() {
  if (!mediaDownload_ || !downloadUiModel_) return;
  mediaDownload_->setModelState(downloadUiModel_->activeCount(),
                                downloadUiModel_->aggregateProgress(),
                                downloadUiModel_->hasPaused(),
                                downloadUiModel_->hasErrors());
}

bool BrowserWindow::downloadAnimationsEnabled() const {
  const QSettings settings;
  if (settings.value(QStringLiteral("ui/reduceMotion"), false).toBool()) return false;
  return settings.value(QStringLiteral("ui/animationsEnabled"), true).toBool();
}

void BrowserWindow::showDownloadStartedAnimation() {
  if (!mediaDownload_ || !downloadPopup_) return;
  const auto finishAcknowledgement = [this] {
    if (!mediaDownload_ || !downloadPopup_) return;
    const bool wasAlreadyOpen = downloadPopup_->isVisible();
    const QUrl activeUrl = currentActiveWebUrl();
    const bool pageHasMedia = currentTabAudible();
    if (!activeUrl.isEmpty() && MediaPlatformRegistry::shouldAutoAnalyzeMedia(activeUrl, pageHasMedia)) {
      downloadPopup_->setSuggestedMedia(activeUrl, currentTabTitle());
    } else {
      downloadPopup_->setSuggestedMedia(QUrl{}, QString{});
    }
    mediaDownload_->acknowledge(downloadAnimationsEnabled());
    downloadPopup_->showAnchored(mediaDownload_, !wasAlreadyOpen);
  };
  if (!downloadAnimationsEnabled() || !pageStack_) {
    finishAcknowledgement();
    return;
  }

  auto *ghost = new QLabel(this);
  ghost->setAttribute(Qt::WA_TransparentForMouseEvents);
  ghost->setAlignment(Qt::AlignCenter);
  ghost->setPixmap(BrowserIcons::icon(BrowserIcon::Download).pixmap(20, 20));
  ghost->setStyleSheet(QStringLiteral(
      "background:rgba(31,45,58,225);border:1px solid #4fc3f7;border-radius:10px;"));
  ghost->resize(38, 38);
  const QPoint source = pageStack_->mapTo(this, pageStack_->rect().center()) - QPoint(19, 19);
  const QPoint target = mediaDownload_->mapTo(this, mediaDownload_->rect().center()) - QPoint(8, 8);
  ghost->setGeometry(QRect(source, QSize(38, 38)));
  ghost->show();
  ghost->raise();

  auto *opacity = new QGraphicsOpacityEffect(ghost);
  ghost->setGraphicsEffect(opacity);
  auto *group = new QParallelAnimationGroup(ghost);
  auto *geometry = new QPropertyAnimation(ghost, "geometry", group);
  geometry->setDuration(430);
  geometry->setStartValue(ghost->geometry());
  geometry->setEndValue(QRect(target, QSize(16, 16)));
  geometry->setEasingCurve(QEasingCurve::InOutCubic);
  auto *fade = new QPropertyAnimation(opacity, "opacity", group);
  fade->setDuration(430);
  fade->setStartValue(0.92);
  fade->setKeyValueAt(0.68, 0.82);
  fade->setEndValue(0.0);
  connect(group, &QParallelAnimationGroup::finished, this, [ghost, finishAcknowledgement] {
    ghost->deleteLater();
    finishAcknowledgement();
  });
  group->start();
}

void BrowserWindow::showOnboarding() {
  if (services_.tabManager) {
    const auto existingId = services_.tabManager->findInternal(this, QStringLiteral("onboarding"));
    if (!existingId.isNull()) {
      const auto *record = services_.tabManager->record(existingId);
      if (record && record->content) {
        const int idx = pageStack_->indexOf(record->content);
        if (idx >= 0) {
          switchTab(idx);
          return;
        }
      }
    }
  }

  class ProfileDataReceiverAdapter final : public QObject, public dalinira::onboarding::IBrowserDataReceiver {
   public:
    explicit ProfileDataReceiverAdapter(BrowserProfileService *svc, QObject *parent = nullptr)
        : QObject(parent), svc_(svc) {}

    bool addBookmark(const QUrl &url, const QString &title, const QString &folder) override {
      return svc_ ? svc_->addBookmark(url, title, folder) : false;
    }

    void createBookmarkFolder(const QString &folder) override {
      if (svc_) svc_->createBookmarkFolder(folder);
    }

    void recordHistory(const QUrl &url, const QString &title, bool isReload = false) override {
      if (svc_) svc_->recordHistory(url, title, isReload);
    }

   private:
    BrowserProfileService *svc_ = nullptr;
  };

  class ProfileSearchPrivacyAdapter final
      : public QObject,
        public dalinira::onboarding::ISearchPrivacyPreferences {
   public:
    explicit ProfileSearchPrivacyAdapter(BrowserProfileService *service, QObject *parent = nullptr)
        : QObject(parent), service_(service) {}

    QString searchEngine() const override {
      return service_ ? service_->searchEngine() : QStringLiteral("DuckDuckGo");
    }
    void setSearchEngine(const QString &engine) override {
      if (service_) service_->setSearchEngine(engine);
    }
    bool blockerEnabled() const override {
      return service_ && service_->siteProtection()
          ? service_->siteProtection()->settings()->protectionEnabled() : true;
    }
    void setBlockerEnabled(bool enabled) override {
      if (service_ && service_->siteProtection())
        service_->siteProtection()->settings()->setProtectionEnabled(enabled);
    }

   private:
    BrowserProfileService *service_ = nullptr;
  };

  auto *receiver = new ProfileDataReceiverAdapter(services_.profileService, this);
  auto *searchPrivacy = new ProfileSearchPrivacyAdapter(services_.profileService, this);
  auto *defaultBrowser = new dalinira::core::SystemDefaultBrowserIntegration(this);
  auto *onboardingView = new dalinira::onboarding::OnboardingView(
      receiver, searchPrivacy, this, defaultBrowser);
  connect(onboardingView, &dalinira::onboarding::OnboardingView::finished, this, [this] {
    finishOnboarding();
  });
  // The theme picked in the layout step restyles the browser chrome at once,
  // as the same choice in Settings does.
  connect(&dalinira::onboarding::OnboardingManager::instance(),
          &dalinira::onboarding::OnboardingManager::themeSelectionChanged,
          onboardingView, &BrowserWindow::applyAppearanceToAllWindows);

  addInternalTab(onboardingView,
                 I18n::text(QStringLiteral("onboarding.tab_title")),
                 BrowserIcons::appIcon(),
                 QStringLiteral("onboarding"));
}

void BrowserWindow::applyAppearanceToAllWindows(const QString &themeString) {
  const bool wasLight = dalinira::layout::applicationUsesLightTheme();
  const auto theme = dalinira::layout::appearanceThemeFromString(themeString);
  dalinira::layout::applyApplicationTheme(qobject_cast<QApplication *>(qApp), theme);
  dalinira::theme::applyActiveThemeToApplicationPalette(qobject_cast<QApplication *>(qApp));
  const bool isLight = dalinira::layout::applicationUsesLightTheme();
  // Tab strips take their colors from the theme when they paint.
  dalinira::desktop_tabs::TabWindowRegistry::instance().reloadTabAppearances();
  for (QWidget *widget : QApplication::topLevelWidgets()) {
    if (auto *window = qobject_cast<BrowserWindow *>(widget)) {
      window->setupStyle();
      const auto settingsPages = window->findChildren<SettingsPage *>();
      for (SettingsPage *page : settingsPages) {
        page->refreshAppearance();
        page->refreshPreferences();
      }
      const auto langPasswordPages = window->findChildren<LangPasswordPage *>();
      for (LangPasswordPage *page : langPasswordPages) {
        page->refreshAppearance();
      }
      const auto newTabControllers = window->findChildren<GeckoNewTabController *>();
      for (GeckoNewTabController *controller : newTabControllers) {
        if (controller) controller->refreshNow();
      }
      if (wasLight != isLight) {
        for (auto &tab : window->tabs_) {
          if (!isNewTabUrl(tab.url)) continue;
          if (qobject_cast<dalinira::engine::GeckoEngineView *>(tab.engineView)) continue;
          const int index = window->findIndexByTabId(tab.id);
          if (index >= 0 && window->tabStrip_ && index == window->tabStrip_->currentIndex()) {
            reloadNewTabDocument(tab.engineView);
          } else {
            tab.pendingLanguageReload = true;
          }
        }
      }
    }
  }
}

void BrowserWindow::finishOnboarding() {
  int onboardingIndex = -1;
  for (int i = 0; i < tabs_.size(); ++i) {
    if (tabs_[i].isInternal && tabs_[i].internalId == QLatin1String("onboarding")) {
      onboardingIndex = i;
      break;
    }
  }

  const QString preferredLayout = dalinira::onboarding::OnboardingManager::instance().selectedLayout();
  const auto layoutMode = dalinira::layout::layoutModeFromString(preferredLayout, dalinira::layout::BrowserLayoutMode::Classic);
  dalinira::layout::setPersistedLayoutMode(layoutMode);
  applyLayoutMode(layoutMode);

  addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));

  if (onboardingIndex >= 0 && onboardingIndex < tabs_.size()) {
    closeTab(onboardingIndex);
  }
}

void BrowserWindow::applyLayoutMode(dalinira::layout::BrowserLayoutMode mode) {
  // A web app window keeps its own title bar whatever the browser's layout.
  if (webApp_) return;
  if (tabSearchBtn_) tabSearchBtn_->setVisible(mode == dalinira::layout::BrowserLayoutMode::Classic);
  if (!sidePanelController_) return;
  sidePanelController_->applyLayoutMode(mode, dalinira::onboarding::OnboardingManager::animationsEnabled());
  placeNavigationControls(mode != dalinira::layout::BrowserLayoutMode::Classic);
  updateSidePanelTabs();
  updateBookmarkBarVisibility();
  updateBookmarkButtonState();
  for (auto *page : findChildren<SettingsPage *>()) {
    page->syncLayoutSelection();
    page->syncBookmarkBarControls();
  }
}

dalinira::layout::BrowserLayoutMode BrowserWindow::currentLayoutMode() const {
  return layoutController_ ? layoutController_->currentMode() : dalinira::layout::BrowserLayoutMode::Classic;
}

void BrowserWindow::updateSidePanelAutoHide() {
  if (!sidePanelController_) return;
  const int index = tabStrip_ ? tabStrip_->currentIndex() : -1;
  dalinira::layout::BrowserSidePanelController::PageState page;
  if (index >= 0 && index < tabs_.size()) {
    page.tabId = tabs_[index].id;
    page.view = tabs_[index].engineView;
    page.newTab = isCurrentTabNewTab();
    page.loading = isCurrentTabLoading();
  }
  sidePanelController_->setActivePage(page);
}

void BrowserWindow::scheduleSidePanelBackdrop() {
  if (sidePanelController_) sidePanelController_->refreshBackdrop();
}

void BrowserWindow::applySidePanelAutoHideToAllWindows(bool enabled) {
  dalinira::layout::setSidePanelAutoHideEnabled(enabled);
  for (QWidget *widget : QApplication::topLevelWidgets()) {
    auto *window = qobject_cast<BrowserWindow *>(widget);
    if (!window || !window->layoutController_) continue;
    if (window->currentLayoutMode() != dalinira::layout::BrowserLayoutMode::Classic) {
      const auto docked = dalinira::layout::BrowserSidePanelController::preferredDockedMode();
      window->applyLayoutMode(enabled ? dalinira::layout::BrowserLayoutMode::FloatingSidebar : docked);
    }
    for (auto *page : window->findChildren<SettingsPage *>()) page->syncLayoutSelection();
  }
}

// Side-panel layouts keep the navigation controls in the panel's top bar (as
// Zen's sidebar top buttons), so they never show twice; the classic layout
// puts them back in the toolbar. The widgets themselves move: their state
// (enabled, reload/stop, add-site) and connections stay as they are.
void BrowserWindow::placeNavigationControls(bool inSidePanel) {
  if (navigationControls_) navigationControls_->setInSidePanel(inSidePanel, isWebFullScreen_);
}

bool BrowserWindow::navigationInSidePanel() const {
  return navigationControls_ && navigationControls_->inSidePanel();
}

void BrowserWindow::updateSidePanelTabs() {
  if (!sidePanelController_) return;
  const auto shortcuts = refreshSidePanelQuickAccess();
  QVector<dalinira::layout::BrowserSidePanelController::TabState> rows;
  rows.reserve(tabs_.size());
  for (int i = 0; i < tabs_.size(); ++i) {
    const auto &tab = tabs_[i];
    rows.push_back({{tab.id, tab.title, tab.icon, tab.isLoading, isTabSleeping(i)}, tab.engineView, tab.quickAccessUrl});
  }
  sidePanelController_->setTabs(rows, tabStrip_ ? tabStrip_->currentIndex() : -1, shortcuts);
}

void BrowserWindow::showSettings(SettingsPage::Category category) {
  // A web app window: the same Settings page in its panel, over the page.
  if (webApp_) {
    showWebAppPanelPage(QStringLiteral("settings"), {}, false, static_cast<int>(category));
    return;
  }
  if (category == SettingsPage::Category::Bookmarks) { showBookmarksLibrary(); return; }
  if (services_.tabManager) {
    const auto existingId = services_.tabManager->findInternal(this, QStringLiteral("settings"));
    if (!existingId.isNull()) {
      const auto *record = services_.tabManager->record(existingId);
      if (record && record->content) {
        const int idx = pageStack_->indexOf(record->content);
        if (idx >= 0) {
          if (auto *page = qobject_cast<SettingsPage *>(record->content.data())) {
            page->refreshPreferences();
            page->setCategory(category);
          }
          switchTab(idx);
          QTimer::singleShot(0, record->content, [content = record->content] {
            if (content && content->isVisible()) {
              content->window()->activateWindow();
              content->setFocus(Qt::OtherFocusReason);
            }
          });
          return;
        }
      }
    }
  }

  auto *page = createSettingsPage(category);
  openInternalTab(page, I18n::text(QStringLiteral("menu.settings")), BrowserIcons::icon(BrowserIcon::Settings), QStringLiteral("settings"));
  // Menu-triggered creation happens before the popup relinquishes focus.
  QTimer::singleShot(0, page, [page] {
    if (page->isVisible()) {
      page->window()->activateWindow();
      page->setFocus(Qt::OtherFocusReason);
    }
  });
}

// One Settings page (hooks and signals) for a browser tab or a web app
// window's panel.
SettingsPage *BrowserWindow::createSettingsPage(SettingsPage::Category category) {
  SettingsPage::Hooks hooks;
  if (services_.profileService && !isIncognito()) {
    hooks.openWebApp = [this](const QString &id) {
      using dalinira::core::WebAppInstaller;
      const auto app = WebAppInstaller(services_.profileService->profilePath(), {}, {}).find(id);
      return app && openWebAppWindow(services_, *app);
    };
  }
  hooks.searchEngine = [this] { return currentSearchEngine(); };
  hooks.setSearchEngine = [this](const QString &engine) { setSearchEngine(engine); };
  hooks.syncNewTabs = [] {
    // Settings changed the New Tab customisation (background, theme, cards):
    // no outdated New Tab picture is shown while a new New Tab page paints.
    // (syncNewTabViews itself also runs for history/bookmark/favicon updates,
    // which must not drop the picture.)
#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
    dalinira::engine::wayland::GeckoWaylandPageWindow::invalidateNewTabTemplates();
#endif
    dalinira::engine::GeckoEngineView::invalidateNewTabSnapshot();
    for (QWidget *w : QApplication::topLevelWidgets()) {
      if (auto *bw = qobject_cast<BrowserWindow *>(w)) bw->syncNewTabViews();
    }
  };
  hooks.openNewTabCustomizer = [this] {
    for (int i = 0; i < tabs_.size(); ++i) {
      if (isNewTabUrl(tabs_[i].url)) {
        switchTab(i);
        return;
      }
    }
    addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
  };
  hooks.refreshBookmarks = [this] { renderBookmarks(); };
  hooks.refreshBookmarkBarVisibility = &BrowserWindow::applyBookmarkBarModeToAllWindows;
  hooks.refreshTabStyle = [] {
    dalinira::desktop_tabs::TabWindowRegistry::instance().reloadTabAppearances();
  };
  hooks.layoutMode = [this] { return dalinira::layout::layoutModeToString(currentLayoutMode()); };
  hooks.setLayoutMode = [this](const QString &modeStr) {
    applyLayoutMode(dalinira::layout::layoutModeFromString(modeStr));
  };
  hooks.setTheme = &BrowserWindow::applyAppearanceToAllWindows;
  hooks.setSidePanelAutoHide = &BrowserWindow::applySidePanelAutoHideToAllWindows;
  hooks.reopenOnboarding = [this] {
    dalinira::onboarding::OnboardingManager::instance().reopenOnboarding();
    saveSessionNow();
    QSettings settings;
    if (!isMinimized()) {
      saveWindowGeometry(settings);
    }

    // Setup runs as its own application phase. The replacement process waits
    // for this process to release the browser profile and the Gecko host
    // before it creates the standalone onboarding window.
    const QString program = QCoreApplication::applicationFilePath();
    const QStringList arguments{
        QStringLiteral("--onboarding"),
        QStringLiteral("--wait-for-pid"),
        QString::number(QCoreApplication::applicationPid())};
    if (startDetachedBrowserQuietly(program, arguments)) {
      qApp->quit();
      return;
    }

    qWarning() << "Could not restart DaliNira for standalone onboarding";
    QMessageBox::warning(this, I18n::text(QStringLiteral("onboarding.tab_title")),
                         I18n::text(QStringLiteral("onboarding.restart_failed")));
  };
  hooks.performanceManager = [this] { return services_.tabManager ? services_.tabManager->performanceManager() : nullptr; };
  hooks.extensions = [this] {
    QList<SettingsPage::ExtensionEntry> entries;
    auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
        dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
    auto *session = gecko ? gecko->session() : nullptr;
    if (!session) return entries;
    const QJsonArray hostList = session->extensions();
    for (const QJsonValue &val : hostList) {
      if (!val.isObject()) continue;
      const QJsonObject obj = val.toObject();
      SettingsPage::ExtensionEntry entry;
      entry.id = obj.value(QStringLiteral("id")).toString();
      entry.name = obj.value(QStringLiteral("name")).toString();
      entry.summary = obj.value(QStringLiteral("description")).toString();
      if (entry.summary.isEmpty() && entry.id == QLatin1String("uBlock0@raymondhill.net")) {
        entry.summary = I18n::text(QStringLiteral("settings.extensions.ubo_summary"));
      }
      entry.version = obj.value(QStringLiteral("version")).toString();
      for (const QJsonValue &pv : obj.value(QStringLiteral("permissions")).toArray()) {
        if (pv.isString() && !pv.toString().isEmpty()) entry.permissions.append(pv.toString());
      }
      entry.installed = obj.value(QStringLiteral("installed")).toBool(true);
      entry.active = obj.value(QStringLiteral("active")).toBool();
      entry.userDisabled = obj.value(QStringLiteral("userDisabled")).toBool();
      entry.signedVerified = obj.value(QStringLiteral("signedVerified")).toBool();
      entry.signedState = obj.value(QStringLiteral("signedState")).toInt(-1);
      entry.curatedPolicy = obj.value(QStringLiteral("policyAllowed")).toBool();
      entry.hasOptions = obj.value(QStringLiteral("hasOptions")).toBool();
      entry.canToggle = !isIncognito() && obj.value(QStringLiteral("canToggle")).toBool();
      entry.canRemove = !isIncognito() && obj.value(QStringLiteral("canUninstall")).toBool();
      entry.availableUpdateVersion = obj.value(QStringLiteral("updateAvailable")).toString();
      if (entry.availableUpdateVersion.isEmpty() && entry.id == QLatin1String("uBlock0@raymondhill.net")) {
        entry.availableUpdateVersion = lastAvailableUboVersion_;
      }
      entries.append(std::move(entry));
    }
    if (entries.isEmpty() && session->isUBlockOriginInstalled()) {
      SettingsPage::ExtensionEntry ubo;
      ubo.id = QStringLiteral("uBlock0@raymondhill.net");
      ubo.name = QStringLiteral("uBlock Origin");
      ubo.summary = I18n::text(QStringLiteral("settings.extensions.ubo_summary"));
      ubo.version = session->ublockOriginVersion();
      ubo.installed = true;
      ubo.active = session->isUBlockOriginActive();
      ubo.userDisabled = session->isUBlockOriginUserDisabled();
      ubo.signedVerified = true;
      ubo.curatedPolicy = true;
      ubo.canToggle = !isIncognito();
      ubo.canRemove = !isIncognito();
      ubo.availableUpdateVersion = lastAvailableUboVersion_;
      entries.append(std::move(ubo));
    }
    return entries;
  };
  hooks.refreshExtensions = [] {
    auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
        dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
    auto *session = gecko ? gecko->session() : nullptr;
    if (session) session->listExtensions();
  };
  hooks.setExtensionEnabled = [this](const QString &id, bool enabled) {
    if (isIncognito() || id.isEmpty()) return;
    auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
        dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
    auto *session = gecko ? gecko->session() : nullptr;
    if (!session) return;
    auto *request = session->manageExtension(id, enabled ? QStringLiteral("enable") : QStringLiteral("disable"));
    if (!request) return;
    connect(request, &dalinira::engine::GeckoRequest::finished, this, [this](const QString &status) {
      if (status != QLatin1String("completed")) {
        QMessageBox::warning(this, I18n::text(QStringLiteral("settings.category.extensions")),
                             I18n::text(QStringLiteral("extensions.manage_failed")));
      }
      for (auto *settingsPage : findChildren<SettingsPage *>()) settingsPage->refreshPreferences();
    });
  };
  hooks.removeExtension = [this](const QString &id) {
    if (isIncognito() || id.isEmpty()) return;
    auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
        dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
    auto *session = gecko ? gecko->session() : nullptr;
    if (!session) return;
    auto *request = session->manageExtension(id, QStringLiteral("uninstall"));
    if (!request) return;
    connect(request, &dalinira::engine::GeckoRequest::finished, this, [this](const QString &status) {
      if (status != QLatin1String("completed")) {
        QMessageBox::warning(this, I18n::text(QStringLiteral("settings.category.extensions")),
                             I18n::text(QStringLiteral("extensions.manage_failed")));
      }
      for (auto *settingsPage : findChildren<SettingsPage *>()) settingsPage->refreshPreferences();
    });
  };
  hooks.openExtensionOptions = [this](const QString &id) {
    if (id.isEmpty()) return;
    auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
        dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
    auto *session = gecko ? gecko->session() : nullptr;
    if (!session) return;
    auto *request = session->manageExtension(id, QStringLiteral("open_options"));
    if (!request) return;
    connect(request, &dalinira::engine::GeckoRequest::finished, this, [this](const QString &status) {
      if (status != QLatin1String("completed")) {
        QMessageBox::warning(this, I18n::text(QStringLiteral("settings.category.extensions")),
                             I18n::text(QStringLiteral("extensions.manage_failed")));
      }
    });
  };
  hooks.checkExtensionUpdate = [this](const QString &id) {
    if (id.isEmpty()) return;
    auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
        dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
    auto *session = gecko ? gecko->session() : nullptr;
    if (!session) return;
    auto *request = session->manageExtension(id, QStringLiteral("check_update"));
    if (!request) return;
    connect(request, &dalinira::engine::GeckoRequest::finished, this,
            [this](const QString &status, const QJsonObject &result) {
      for (auto *settingsPage : findChildren<SettingsPage *>()) settingsPage->refreshPreferences();
      const QJsonObject data = result.value(QStringLiteral("data")).toObject();
      if (status != QLatin1String("completed") || !data.value(QStringLiteral("error")).toString().isEmpty()) {
        QMessageBox::information(this, I18n::text(QStringLiteral("settings.category.extensions")),
                                 I18n::text(QStringLiteral("settings.extensions.update_check_failed")));
      } else if (data.value(QStringLiteral("availableVersion")).toString().isEmpty()) {
        QMessageBox::information(this, I18n::text(QStringLiteral("settings.category.extensions")),
                                 I18n::text(QStringLiteral("settings.extensions.update_up_to_date")));
      }
    });
  };
  hooks.installExtensionUpdate = [](const QString &id) {
    if (id != QLatin1String("uBlock0@raymondhill.net")) return;
    auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
        dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
    auto *session = gecko ? gecko->session() : nullptr;
    if (session) session->installUBlockOriginUpdate();
  };

  auto *page = new SettingsPage(services_.profileService, std::move(hooks));
  page->setFocusProxy(page->findChild<QLineEdit *>(QStringLiteral("settings-search")));
  page->setCategory(category);
  connect(page, &SettingsPage::navigateRequested, this, [this](const QUrl &url) {
    addNewTab(url);
  });
  connect(page, &SettingsPage::emailRequested, this,
          [](const QUrl &url) { QDesktopServices::openUrl(url); });
  connect(page, &SettingsPage::webAppsChanged, this, [this] { refreshWebAppActionsForProfile(); });
  return page;
}

dalinira::tor::TorBrowserService *BrowserWindow::torService() const {
  return services_.torService ? services_.torService : ownedTorService_;
}

bool BrowserWindow::isActiveTabTor() const {
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  return idx >= 0 && idx < tabs_.size() && tabs_[idx].isTor;
}

void BrowserWindow::updateTorTabVisuals() {
  if (!torBanner_) return;
  const bool activeTor = isActiveTabTor();
  if (omnibox_) omnibox_->setAcceptDrops(!activeTor);
  torBanner_->setVisible(activeTor);
  if (activeTor) torBanner_->refreshState();
}

int BrowserWindow::openTorTab(const QUrl &url) {
  return addTorTab(url, {}, true);
}

dalinira::engine::GeckoBackend *BrowserWindow::ensureTorBackend(QString *error) {
  using namespace dalinira::engine;
  if (torBackend_) return torBackend_;
#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
  auto *tor = torService();
  const QString runtimeRoot = QDir(tor->ephemeralRootDirectory()).filePath(QStringLiteral("identities"));
  const QString displayRoot = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
  GeckoBackend::Config config;
  QStringList problems;
  const auto runtime = GeckoRuntime::validate(config.runtime, &problems);
  if (!runtime.isValid()) {
    *error = problems.join(QStringLiteral("\n"));
    return nullptr;
  }
  config.display = GeckoHostProcess::Display::SoftwareWaylandPrototype;
  config.nativeDisplay = wayland::GeckoWaylandHostConnection::createTorJailedSoftware(displayRoot, runtime.executable);
  config.isolated = true;

  auto backend = std::make_unique<GeckoBackend>(config, this);
  GeckoSession::Config sessionConfig;
  sessionConfig.runtime = config.runtime;
  sessionConfig.runtimeRoot = runtimeRoot;
  sessionConfig.display = config.display;
  sessionConfig.nativeDisplay = config.nativeDisplay;
  sessionConfig.multiWindow = true;
  sessionConfig.standardFontsRoot = config.standardFontsRoot;

  dalinira::tor::TorJailedGeckoHost::SessionOptions options;
  if (tor->offlinePageFixture()) {
    options.profile.httpsOnlyMode = false;
    options.profile.remoteSettingsPolicy = dalinira::tor::TorRemoteSettingsPolicy::LocalDumpOnly;
  }
  if (services_.profileService) options.forbiddenNormalDirectories << services_.profileService->profilePath();
  if (auto *normal = qobject_cast<GeckoBackend *>(EngineBackend::instance()))
    options.forbiddenNormalDirectories << normal->dataDirectory();

  if (!dalinira::tor::TorJailedGeckoHost::startSession(*tor->controller(), *backend->session(),
                                                    sessionConfig, options, error)) {
    return nullptr;
  }
  const QPointer<GeckoBackend> thisBackend(backend.get());
  connect(backend->session(), &GeckoSession::disconnected, this, [this, thisBackend](const QString &reason) {
    if (thisBackend && torBackend_ == thisBackend &&
        thisBackend->session()->state() == GeckoSession::State::Disconnected) {
      stopTorTabSession(reason);
    }
  }, Qt::QueuedConnection);
  torBackend_ = backend.release();
  return torBackend_;
#else
  *error = I18n::text(QStringLiteral("tor.wayland_required"));
  return nullptr;
#endif
}

int BrowserWindow::addTorTab(const QUrl &url, const QString &hostTabId, bool activate) {
  auto *tor = torService();
  if (!tor || !tor->canOpenTorTab() || webApp_) return -1;
  if (!url.isEmpty() && (!url.isValid() ||
      (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https")))) return -1;

  QString error;
  auto *backend = ensureTorBackend(&error);
  auto *page = new TorTabPage(pageStack_);
  page->setObjectName(QStringLiteral("torIsolatedTabSurface"));
  page->setProperty("dalinira-tor-tab", true);
  auto *card = new QLabel(page);
  card->setObjectName(QStringLiteral("torFailClosedCard"));
  card->setTextFormat(Qt::PlainText);
  card->setWordWrap(true);
  card->setAlignment(Qt::AlignCenter);
  card->setMargin(32);
  page->addWidget(card);

  BrowserTabInfo info;
  info.id = s_tabIdSequence.fetch_add(1);
  info.title = I18n::text(QStringLiteral("tor.tab_title"));
  info.icon = BrowserIcons::appIcon();
  info.content = page;
  info.isTor = true;
  dalinira::engine::GeckoEngineView *view = nullptr;
  if (backend) {
    if (!hostTabId.isEmpty()) backend->adoptHostTab(hostTabId);
    view = qobject_cast<dalinira::engine::GeckoEngineView *>(backend->createView(page));
    view->setAcceptDrops(false);
    page->addWidget(view);
    page->setCurrentWidget(view);
    info.engineView = view;
    wireTorViewSignals(view, info.id);
    if (url.isEmpty() && hostTabId.isEmpty()) {
      // Empty Tor tab: local landing page (no network, no normal-profile data).
      // Its input is navigated only by this tab's isolated Tor Gecko view.
      auto *landing = new dalinira::tor::TorNewTabPage(tor, page);
      page->addWidget(landing);
      page->setCurrentWidget(landing);
      const QPointer<dalinira::engine::GeckoEngineView> torView(view);
      const QPointer<QStackedWidget> torPage(page);
      const auto showView = [torView, torPage] {
        if (torView && torPage && torPage->indexOf(torView) >= 0) torPage->setCurrentWidget(torView);
      };
      connect(view, &dalinira::engine::EngineView::urlChanged, landing, [showView](const QUrl &loaded) {
        if (loaded.isValid() && !loaded.isEmpty() && loaded != QUrl(QStringLiteral("about:blank"))) showView();
      });
      connect(view, &dalinira::engine::EngineView::loadStarted, landing, showView);
      connect(landing, &dalinira::tor::TorNewTabPage::searchSubmitted, this,
              [this, torView, showView](const QString &input) {
        auto *service = torService();
        if (!torView || !service || !service->canOpenTorTab()) {
          updateTorTabVisuals();
          return;
        }
        const auto resolution = dalinira::core::AddressInputResolver::resolve(
            input, QStringLiteral("DuckDuckGo"), QLocale::system());
        const QUrl target = resolution.url;
        if (!target.isValid() ||
            (target.scheme() != QLatin1String("http") && target.scheme() != QLatin1String("https"))) {
          return;
        }
        showView();
        torView->load(target);
        torView->setFocus(Qt::OtherFocusReason);
      });
    }
  } else {
    card->setText(I18n::text(QStringLiteral("tor.tab_open_failed")).arg(error));
  }

  const int index = tabs_.size();
  tabs_.append(info);
  pageStack_->addWidget(page);
  tabStrip_->insertTab(index, info.id, info.title, info.icon);
  tabStrip_->setTabTor(index, true);
  if (activate || index == 0) switchTab(index);
  else syncBackgroundTabInsertion();
  if (view && !url.isEmpty()) view->load(url);
  if (auto *landing = page->findChild<dalinira::tor::TorNewTabPage *>(); landing && activate) {
    QTimer::singleShot(0, landing->searchField(), [field = QPointer<QLineEdit>(landing->searchField())] {
      if (field && field->isVisible()) field->setFocus(Qt::OtherFocusReason);
    });
  }
  return index;
}

dalinira::engine::GeckoBackend *BrowserWindow::torGeckoBackend() const {
  return torBackend_;
}

void BrowserWindow::wireTorViewSignals(dalinira::engine::GeckoEngineView *view, uint64_t tabId) {
  using dalinira::engine::EngineView;
  const auto isCurrent = [this, view] { return currentEngineView() == view; };
  connect(view, &EngineView::urlChanged, this, [this, tabId, isCurrent](const QUrl &url) {
    const int index = findIndexByTabId(tabId);
    if (index < 0) return;
    tabs_[index].url = url;
    if (isCurrent()) updateOmniboxForCurrentTab();
  });
  connect(view, &EngineView::titleChanged, this, [this, tabId, isCurrent](const QString &title) {
    const int index = findIndexByTabId(tabId);
    if (index < 0) return;
    tabs_[index].title = title.isEmpty() ? I18n::text(QStringLiteral("tor.tab_title")) : title;
    tabStrip_->setTabTitle(index, tabs_[index].title);
    if (isCurrent()) setWindowTitle(windowTitleForPage(tabs_[index].title));
  });
  connect(view, &EngineView::navigationStateChanged, this, [this, isCurrent] {
    if (isCurrent()) updateNavButtons();
  });
  const auto setLoading = [this, tabId, isCurrent](bool loading) {
    const int index = findIndexByTabId(tabId);
    if (index < 0) return;
    tabs_[index].isLoading = loading;
    tabStrip_->setTabLoading(index, loading);
    if (isCurrent()) {
      updateReloadStopButton(loading);
      if (!loading) progressBar_->hide();
    }
  };
  connect(view, &EngineView::loadStarted, this, [setLoading] { setLoading(true); });
  connect(view, &EngineView::loadFinished, this, [setLoading](bool) { setLoading(false); });
  connect(view, &EngineView::loadProgress, this, [this, isCurrent](int progress) {
    if (!isCurrent()) return;
    progressBar_->setValue(progress);
    progressBar_->setVisible(progress < 100);
  });
  connect(view, &EngineView::newWindowRequested, this, [this](const QUrl &url) {
    if (!url.isEmpty()) openTorTab(url);
  });
  connect(view, &EngineView::windowCloseRequested, this, [this, tabId] {
    closeTabForWindowClose(tabId);
  });
  connect(view, &dalinira::engine::GeckoEngineView::contentTabOpened, this,
          [this](const QString &hostTabId, bool activate, bool) { addTorTab({}, hostTabId, activate); });
  connect(view, &EngineView::linkContextMenuRequested, this,
          [this, view, isCurrent](const QUrl &url, const QString &, const QPoint &globalPos) {
    if (!isCurrent() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) return;
    auto *menu = new QMenu(this);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    connect(view, &EngineView::contextMenuDismissRequested, menu, &QMenu::close);
    connect(view, &QObject::destroyed, menu, &QMenu::close);
    connect(menu->addAction(I18n::text(QStringLiteral("tor.context_open_link"))), &QAction::triggered,
            view, [this, url, isCurrent] { if (isCurrent()) openTorTab(url); });
    activeContentContextMenu_ = menu;
    menu->popup(globalPos);
  });
}

void BrowserWindow::stopTorTabSession(const QString &reason) {
  auto *backend = torBackend_.data();
  torBackend_.clear();
  if (backend) {
    backend->session()->disconnect(this);
    if (backend->session()->state() != dalinira::engine::GeckoSession::State::Stopped)
      backend->session()->forceStopHost(reason);
    backend->deleteLater();
  }
  if (!reason.isEmpty()) {
    for (int i = 0; i < tabs_.size(); ++i) {
      auto &tab = tabs_[i];
      if (!tab.isTor) continue;
      auto *page = qobject_cast<QStackedWidget *>(tab.content.data());
      auto *card = page->findChild<QLabel *>(QStringLiteral("torFailClosedCard"));
      if (tab.engineView) {
        tab.engineView->disconnect(this);
        tab.engineView->setEngineActive(false);
        tab.engineView->deleteLater();
        tab.engineView.clear();
      }
      tab.isLoading = false;
      tabStrip_->setTabLoading(i, false);
      card->setText(I18n::text(QStringLiteral("tor.session_stopped_safely")).arg(reason));
      page->setCurrentWidget(card);
    }
    if (isActiveTabTor()) {
      progressBar_->hide();
      updateNavButtons();
      updateReloadStopButton(false);
    }
  }
  updateTorTabVisuals();
}

bool BrowserWindow::closeTorTabs(bool keepWindowOpen) {
  bool closed = false;
  for (int i = tabs_.size() - 1; i >= 0; --i) {
    if (!tabs_[i].isTor) continue;
    closeTabNow(i, false, keepWindowOpen);
    closed = true;
  }
  return closed;
}

LangPasswordPopup *BrowserWindow::ensureLangPasswordPopup() {
  if (!services_.profileService || !services_.profileService->credentialVault()) return nullptr;
  if (!langPasswordPopup_) {
    langPasswordPopup_ = new LangPasswordPopup(services_.profileService->credentialVault(), this);
    connect(langPasswordPopup_, &LangPasswordPopup::fillRecordRequested,
            this, &BrowserWindow::fillCurrentPageFromVaultRecord);
    connect(langPasswordPopup_, &LangPasswordPopup::unlockAndFillRequested,
            this, &BrowserWindow::fillCurrentPageFromVault);
    connect(langPasswordPopup_, &LangPasswordPopup::openManagerRequested,
            this, &BrowserWindow::showPasswords);
    connect(langPasswordPopup_, &LangPasswordPopup::createVaultRequested,
            this, &BrowserWindow::showPasswords);
    connect(langPasswordPopup_, &LangPasswordPopup::credentialSaved, this,
            [this](const QString &origin, const QIcon &siteIcon) {
      if (!services_.profileService) return;
      const QUrl originUrl(origin);
      if (!siteIcon.isNull()) {
        cacheNewTabFavicon(services_.profileService, originUrl, siteIcon);
      } else if (cachedNewTabFavicon(services_.profileService, originUrl).isNull() &&
                 QGuiApplication::platformName() != QLatin1String("offscreen")) {
        fetchFaviconFromNetwork(originUrl, {});
      }
    });
  }
  return langPasswordPopup_;
}

LangPasswordInlineKey *BrowserWindow::ensureLangPasswordInlineKey() {
  if (!langPasswordInlineKey_) {
    langPasswordInlineKey_ = new LangPasswordInlineKey(this);
    connect(langPasswordInlineKey_, &LangPasswordInlineKey::triggered,
            this, &BrowserWindow::triggerInlineKeyAutofill);
  }
  return langPasswordInlineKey_;
}

bool BrowserWindow::tabHasActiveLoginForm(int tabIndex, const QString &origin) const {
  if (tabIndex < 0 || tabIndex >= tabs_.size() || origin.isEmpty()) return false;
  const auto &tab = tabs_.at(tabIndex);
  if (!tab.engineView || tab.isInternal || tab.isTor || tab.loginFormDocumentId.isEmpty()) return false;
  return tab.loginFormDocumentId == tab.engineView->documentId() &&
         tab.loginFormOrigin.compare(origin, Qt::CaseInsensitive) == 0;
}

void BrowserWindow::triggerInlineKeyAutofill() {
  if (isIncognito() || isActiveTabTor() || !services_.profileService) return;
  auto *vault = services_.profileService->credentialVault();
  if (!vault || !vault->exists()) return;
  const int tabIndex = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (tabIndex < 0 || tabIndex >= tabs_.size()) return;
  const QUrl pageUrl = tabActionUrl(tabIndex);
  const QString origin = CredentialVaultManager::canonicalHttpsOrigin(pageUrl);
  if (origin.isEmpty() || !vault->hasSavedOriginForUi(QUrl(origin))) return;

  // Logins readable right now (unlocked vaults only).
  const QVector<CredentialMetadata> matches = vault->forOrigin(pageUrl);
  if (matches.size() == 1) {
    // Single saved login: fill directly (re-authenticating first when the
    // authorization window has expired), without opening the popup.
    fillCurrentPageFromVaultRecord(matches.first().id);
    return;
  }
  if (matches.size() > 1) {
    if (auto *popup = ensureLangPasswordPopup()) {
      const QUrl originUrl(origin);
      const QIcon siteIcon = resolveSiteIconForOrigin(tabIndex, originUrl);
      popup->showQuickAutofill(passwordsBtn_, pageUrl, siteIcon,
                               tabHasActiveLoginForm(tabIndex, origin), true);
    }
    return;
  }
  // Requirement 7: the login sits in a locked vault (its origin hint matched):
  // unlock and fill directly without opening the popup.
  fillCurrentPageFromVault();
}

QIcon BrowserWindow::resolveSiteIconForOrigin(int tabIndex, const QUrl &originUrl) const {
  if (tabIndex >= 0 && tabIndex < tabs_.size()) {
    const auto &tab = tabs_.at(tabIndex);
    // Only use a real favicon delivered by the page itself, never a placeholder.
    if (tab.pageIconReported && !tab.icon.isNull()) return tab.icon;
    if (tab.engineView && !tab.engineView->icon().isNull()) return tab.engineView->icon();
  }
  const QString host = originUrl.host();
  if (!host.isEmpty()) {
    for (const auto &tab : tabs_) {
      if (!tab.pageIconReported || tab.isInternal || tab.icon.isNull()) continue;
      if (tab.url.host().compare(host, Qt::CaseInsensitive) == 0) return tab.icon;
    }
  }
  if (services_.profileService) {
    const QIcon cached = cachedNewTabFavicon(services_.profileService, originUrl);
    if (!cached.isNull()) return cached;
  }
  return {};
}

void BrowserWindow::toggleLangPasswordPopup() {
  if (auto *tor = torService(); tor && !tor->guardQtService(isActiveTabTor(), dalinira::tor::TorQtService::LangPasswordVault)) {
    return;
  }
  if (langPasswordPopup_ && langPasswordPopup_->isVisible()) {
    langPasswordPopup_->dismiss();
    return;
  }
  if (isIncognito() || !services_.profileService || !services_.profileService->credentialVault()) {
    showPasswords();
    return;
  }
  auto *vault = services_.profileService->credentialVault();
  // If user has no vault yet, open Lang Password setup directly.
  if (!vault->exists()) {
    showPasswords();
    return;
  }
  const int tabIndex = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (tabIndex < 0 || tabIndex >= tabs_.size() || tabs_.at(tabIndex).isInternal || tabs_.at(tabIndex).isTor) {
    showPasswords();
    return;
  }
  const QUrl pageUrl = tabActionUrl(tabIndex);
  const QString origin = CredentialVaultManager::canonicalHttpsOrigin(pageUrl);
  if (origin.isEmpty()) {
    showPasswords();
    return;
  }
  if (langPasswordInlineKey_) langPasswordInlineKey_->dismiss();
  if (auto *popup = ensureLangPasswordPopup()) {
    const QUrl originUrl(origin);
    const QIcon siteIcon = resolveSiteIconForOrigin(tabIndex, originUrl);
    const bool hasSaved = vault->hasSavedOriginForUi(originUrl);
    const bool hasLoginForm = tabHasActiveLoginForm(tabIndex, origin);
    popup->showQuickAutofill(passwordsBtn_, pageUrl, siteIcon, hasLoginForm, hasSaved);
    if (siteIcon.isNull() && QGuiApplication::platformName() != QLatin1String("offscreen")) {
      fetchFaviconFromNetwork(originUrl, [this, origin](const QIcon &fetched) {
        if (!fetched.isNull() && langPasswordPopup_ && langPasswordPopup_->isVisible()) {
          langPasswordPopup_->updateSiteIcon(origin, fetched);
        }
      });
    }
  }
}

void BrowserWindow::showPasswords() {
  if (auto *tor = torService(); tor && !tor->guardQtService(isActiveTabTor(), dalinira::tor::TorQtService::LangPasswordVault)) {
    return;
  }
  showLangPassword(LangPasswordPage::Section::Vault);
}

void BrowserWindow::showLangPassword(LangPasswordPage::Section section) {
  if (auto *tor = torService(); tor && !tor->guardQtService(isActiveTabTor(), dalinira::tor::TorQtService::LangPasswordVault)) {
    return;
  }
  if (services_.tabManager) {
    const auto existingId = services_.tabManager->findInternal(this, QStringLiteral("lang-password"));
    if (!existingId.isNull()) {
      const auto *record = services_.tabManager->record(existingId);
      if (record && record->content) {
        const int idx = pageStack_->indexOf(record->content);
        if (idx >= 0) {
          if (auto *page = qobject_cast<LangPasswordPage *>(record->content.data()))
            page->selectSection(section);
          switchTab(idx);
          return;
        }
      }
    }
  }
  if (!services_.profileService || !services_.profileService->credentialVault()) return;
  auto *page = new LangPasswordPage(services_.profileService);
  page->selectSection(section);
  // Site icons from live open tabs, DaliNira's favicon cache, or direct
  // cookie-free /favicon.ico fetch (always preferring the real site icon).
  page->vaultPage()->setFaviconLookup(
      [this, profile = QPointer<BrowserProfileService>(services_.profileService),
       owner = QPointer<LangPasswordPage>(page)](
          const QUrl &url, PasswordManagerPage::FaviconResultCallback callback) {
        if (!profile) return;
        const QString host = url.host();
        if (!host.isEmpty()) {
          for (const auto &tab : tabs_) {
            if (!tab.pageIconReported || tab.isInternal || tab.icon.isNull()) continue;
            if (tab.url.host().compare(host, Qt::CaseInsensitive) == 0) {
              cacheNewTabFavicon(profile, url, tab.icon);
              callback(tab.icon, url);
              return;
            }
          }
        }
        const QIcon cached = cachedNewTabFavicon(profile, url);
        if (!cached.isNull()) {
          callback(cached, url);
          return;
        }
        if (owner && QGuiApplication::platformName() != QLatin1String("offscreen")) {
          fetchFaviconFromNetwork(url, [owner, url, callback](const QIcon &fetched) {
            if (owner && !fetched.isNull()) callback(fetched, url);
          });
        }
      });
  openInternalTab(page, QStringLiteral("Lang Password"), BrowserIcons::icon(BrowserIcon::LangPassword), QStringLiteral("lang-password"));
}

void BrowserWindow::showAudioEffects() {
  // A web app window: in its panel, over the playing page.
  if (webApp_) { showWebAppPanelPage(QStringLiteral("sound_effects")); return; }
  if (services_.tabManager) {
    const auto existingId = services_.tabManager->findInternal(this, QStringLiteral("audio-effects"));
    if (!existingId.isNull()) {
      const auto *record = services_.tabManager->record(existingId);
      if (record && record->content) {
        const int idx = pageStack_->indexOf(record->content);
        if (idx >= 0) { switchTab(idx); return; }
      }
    }
  }
  auto *page = new AudioEffectsPage(services_.audioEffects);
  connect(page, &AudioEffectsPage::eqPresetBrowserRequested, this, &BrowserWindow::showEqPresetBrowser);
  openInternalTab(page, I18n::text(QStringLiteral("menu.audio_effects")), QIcon(QStringLiteral(":/side-widget-icons/sound-effects.svg")), QStringLiteral("audio-effects"));
}

void BrowserWindow::showEqPresetBrowser() {
  if (webApp_) { showWebAppPanelPage(QStringLiteral("eq_presets")); return; }
  if (services_.tabManager) {
    const auto existingId = services_.tabManager->findInternal(this, QStringLiteral("eq-presets"));
    if (!existingId.isNull()) {
      const auto *record = services_.tabManager->record(existingId);
      if (record && record->content) {
        const int idx = pageStack_->indexOf(record->content);
        if (idx >= 0) { switchTab(idx); return; }
      }
    }
  }
  auto *page = new EqPresetPage(services_.audioEffects);
  openInternalTab(page, I18n::text(QStringLiteral("menu.eq_presets")), QIcon(QStringLiteral(":/side-widget-icons/eq-presets.svg")), QStringLiteral("eq-presets"));
}

void BrowserWindow::showSongFinder() {
  if (auto *tor = torService(); tor && !tor->guardQtService(isActiveTabTor(), dalinira::tor::TorQtService::SongRecognition)) {
    return;
  }
  if (webApp_) { showWebAppPanelPage(QStringLiteral("song_recognition")); return; }
  if (services_.tabManager) {
    const auto existingId = services_.tabManager->findInternal(this, QStringLiteral("song-finder"));
    if (!existingId.isNull()) {
      const auto *record = services_.tabManager->record(existingId);
      if (record && record->content) {
        const int idx = pageStack_->indexOf(record->content);
        if (idx >= 0) { switchTab(idx); return; }
      }
    }
  }
  auto *page = new SongFinderPage(services_.songRecognition);
  connect(page, &SongFinderPage::openPreferencesRequested, this, &BrowserWindow::showSongFinderSettings);
  connect(page, &SongFinderPage::openUrlRequested, this, [this](const QUrl &url) { addNewTab(url); });
  openInternalTab(page, QStringLiteral("DaliNira Pulse"), QIcon(QStringLiteral(":/side-widget-icons/pulse.svg")), QStringLiteral("song-finder"));
}

void BrowserWindow::showSongFinderSettings() {
  if (webApp_) { showWebAppPanelPage(QStringLiteral("song_recognition_settings")); return; }
  if (services_.tabManager) {
    const auto existingId = services_.tabManager->findInternal(this, QStringLiteral("song-finder-settings"));
    if (!existingId.isNull()) {
      const auto *record = services_.tabManager->record(existingId);
      if (record && record->content) {
        const int idx = pageStack_->indexOf(record->content);
        if (idx >= 0) { switchTab(idx); return; }
      }
    }
  }
  auto *page = new SongFinderSettingsPage(services_.songFinderSettings);
  connect(page, &SongFinderSettingsPage::closeTabRequested, this, [this] { showSongFinder(); });
  openInternalTab(page, I18n::text(QStringLiteral("pulse.settings_tab_title")), BrowserIcons::icon(BrowserIcon::Settings), QStringLiteral("song-finder-settings"));
}

void BrowserWindow::showMediaDownloads(const QUrl &sourceUrl, bool analyzeImmediately) {
  if (auto *tor = torService(); tor && !tor->guardQtService(isActiveTabTor(), dalinira::tor::TorQtService::MediaDownloadService)) {
    return;
  }
  if (!services_.mediaDownload) return;

  QUrl targetUrl = sourceUrl;
  bool shouldAnalyze = analyzeImmediately;

  if (targetUrl.isEmpty()) {
    const QUrl activeUrl = currentActiveWebUrl();
    const bool pageHasMedia = currentTabAudible();
    if (!activeUrl.isEmpty() && MediaPlatformRegistry::shouldAutoAnalyzeMedia(activeUrl, pageHasMedia)
        && !MediaPlatformRegistry::isGenericPlatformFeedUrl(activeUrl)) {
      targetUrl = activeUrl;
      shouldAnalyze = true;
    }
  } else {
    shouldAnalyze = analyzeImmediately || (MediaPlatformRegistry::shouldAutoAnalyzeMedia(targetUrl, false)
                                           && !MediaPlatformRegistry::isGenericPlatformFeedUrl(targetUrl));
    if (!shouldAnalyze && !MediaPlatformRegistry::shouldAutoAnalyzeMedia(targetUrl, false)) {
      targetUrl.clear();
    }
  }

  if (webApp_) {
    // The app's page keeps playing under the panel. Its permalink (a feed
    // or shelf page names the playing video only in the page) when known.
    const QUrl activeUrl = currentActiveWebUrl();
    const quint64 request = ++webAppDownloadRequest_;
    if (sourceUrl.isEmpty() && targetUrl == activeUrl && !activeUrl.isEmpty()) {
      QPointer<BrowserWindow> guard(this);
      const QPointer<dalinira::engine::EngineView> source(currentEngineView());
      resolveActiveMediaPageUrl(activeUrl, [guard, source, activeUrl, request, shouldAnalyze](const QUrl &resolved) {
        if (!guard || !source || guard->webAppDownloadRequest_ != request ||
            guard->currentEngineView() != source || source->url() != activeUrl || guard->isFullScreen()) return;
        const bool generic = MediaPlatformRegistry::isGenericPlatformFeedUrl(resolved);
        guard->showWebAppPanelPage(QStringLiteral("downloads"), generic ? QUrl() : resolved, shouldAnalyze && !generic);
      });
      return;
    }
    showWebAppPanelPage(QStringLiteral("downloads"), targetUrl, shouldAnalyze);
    return;
  }

  if (services_.tabManager) {
    const auto existingId = services_.tabManager->findInternal(this, QStringLiteral("downloads"));
    if (!existingId.isNull()) {
      const auto *record = services_.tabManager->record(existingId);
      if (record && record->content) {
        const int idx = pageStack_->indexOf(record->content);
        if (idx >= 0) {
          if (auto *page = qobject_cast<MediaDownloadPage *>(record->content.data())) {
            if (!targetUrl.isEmpty()) {
              page->setSourceUrl(targetUrl, shouldAnalyze);
            }
          }
          switchTab(idx);
          return;
        }
      }
    }
  }
  auto *page = new MediaDownloadPage(services_.mediaDownload, services_.profileService);
  connect(page, &MediaDownloadPage::internalMediaOpenRequested,
          this, &BrowserWindow::openLocalMedia);
  if (!targetUrl.isEmpty()) {
    page->setSourceUrl(targetUrl, shouldAnalyze);
  }
  openInternalTab(page, I18n::text(QStringLiteral("newtab.downloads")), BrowserIcons::icon(BrowserIcon::Download), QStringLiteral("downloads"));
}

void BrowserWindow::resolveActiveMediaPageUrl(
    const QUrl &fallbackUrl, std::function<void(const QUrl &)> callback) {
  if (!callback) return;
  QPointer<BrowserWindow> guard(this);
  if (auto *sourceEngineView = currentEngineView()) {
    if (fallbackUrl.isEmpty() || sourceEngineView->url() != fallbackUrl) {
      callback(fallbackUrl);
      return;
    }
    QPointer<dalinira::engine::EngineView> guardedEngineView(sourceEngineView);
    sourceEngineView->runJavaScript(
        MediaPageUrlResolver::extractionScript(),
        [guard, guardedEngineView, fallbackUrl, callback = std::move(callback)](const QVariant &result) {
          if (!guard) return;
          const QUrl resolved = MediaPageUrlResolver::validatedResult(result, fallbackUrl);
          QUrl logUrl(resolved);
          logUrl.setQuery(QString{});
          logUrl.setFragment(QString{});
          qInfo().noquote() << "[MediaDownload] Çözülen aktif medya URL'si:"
                            << logUrl.toString(QUrl::FullyEncoded);
          Q_UNUSED(guardedEngineView);
          callback(resolved);
        });
    return;
  }
  callback(fallbackUrl);
}

void BrowserWindow::openLocalMedia(const LocalMediaOpenRequest &request) {
  if (!LocalMediaRouting::isSafeDownloadedFile(request.path, request.allowedRoot)
      || request.playerKind == LocalMediaPlayerKind::External) {
    return;
  }
  const QString canonicalPath = QFileInfo(request.path).canonicalFilePath();
  const QString id = QStringLiteral("local-media-player");
  const bool audio = request.playerKind == LocalMediaPlayerKind::Audio;
  const QString title = request.title.trimmed().isEmpty()
      ? QFileInfo(canonicalPath).completeBaseName() : request.title;
  const QIcon icon = BrowserIcons::icon(audio ? BrowserIcon::Music : BrowserIcon::Video);

  auto *delivery = new LocalMediaDelivery(this);
  if (!delivery->open(request, true)) {
    delete delivery;
    QMessageBox::warning(this, title, I18n::text(QStringLiteral("media_player.unsupported_codec")));
    return;
  }
  const QUrl playerUrl = delivery->playerUrl();
  const int index = addNewTab(playerUrl, -1, false, title.left(80));
  if (index < 0 || index >= tabs_.size()) { delete delivery; return; }
  auto &tab = tabs_[index];
  QObject *content = tab.engineView.data();
  if (!content) { delete delivery; return; }
  delivery->setParent(content);  // the capability is revoked when its tab closes
  const QPointer<QWidget> playerWidget(qobject_cast<QWidget *>(content));
  const QPointer<QObject> playerContent(content);
  delivery->audioEffectsRequested = [playerWidget] {
    if (auto *owner = playerWidget ? qobject_cast<BrowserWindow *>(playerWidget->window()) : nullptr)
      owner->showAudioEffects();
  };
  delivery->fullscreenRequested = [playerWidget](int mode) {
    if (!playerWidget) return false;
    auto *owner = qobject_cast<BrowserWindow *>(playerWidget->window());
    if (!owner) return false;
    const bool selected = owner->currentEngineView() == playerWidget.data();
    if (mode == 1 && selected) owner->setPageFullScreen(true, playerWidget);
    if (mode == 0 && owner->pageFullScreenOwner_ == playerWidget) owner->setPageFullScreen(false);
    return selected && owner->isFullScreen() && owner->pageFullScreenOwner_ == playerWidget;
  };
  delivery->audioReady = [playerContent, playerWidget] {
    if (!playerContent) return false;
    auto *owner = playerWidget ? qobject_cast<BrowserWindow *>(playerWidget->window()) : nullptr;
    if (!owner) return false;
    auto *audioEffects = owner->services_.audioEffects;
    if (!audioEffects || !audioEffects->enabled()) return true;
    if (playerContent->property("dalinira-audio-graph-active").toBool()) return true;
    // Gecko's load-finished progress can precede its final document-state
    // snapshot. Retry from this bounded readiness request once it settles;
    // waiting for audibility here would deadlock a deliberately gated player.
    if (auto *view = qobject_cast<dalinira::engine::EngineView *>(playerContent.data()))
      audioEffects->applyToEngineView(view);
    return playerContent->property("dalinira-audio-graph-active").toBool();
  };
  tab.isInternal = true;
  tab.internalId = id;
  tab.title = title.left(80);
  tab.icon = icon;
  tabStrip_->setTabIcon(index, icon);
  tabStrip_->setTabTitle(index, tab.title);
  content->setProperty("dalinira-trusted-local-media", true);
  if (services_.audioEffects) {
    if (tab.engineView) {
      services_.audioEffects->registerEngineView(tab.engineView, playerUrl);
      services_.audioEffects->applyToEngineView(tab.engineView);
    }
  }
  if (services_.tabManager) {
    services_.tabManager->updateTitle(tab.uuid, tab.title);
    services_.tabManager->updateIcon(tab.uuid, icon);
  }
  updateOmniboxForCurrentTab();
}

PageTranslator *BrowserWindow::getOrCreatePageTranslator(int tabIndex) {
  if (tabIndex < 0 || tabIndex >= tabs_.size()) return nullptr;
  auto &info = tabs_[tabIndex];
  if (info.isInternal || !info.engineView) return nullptr;
  if (!services_.profileService || !services_.profileService->translateService()) return nullptr;

  if (!info.translator) {
    info.translator = new PageTranslator(info.engineView.data(), services_.profileService->translateService(), info.engineView.data());

    connect(info.translator, &PageTranslator::languageDetected, this, [this, tabId = info.id](const QString &sourceLang, const QString &targetLang) {
      Q_UNUSED(targetLang);
      const int idx = findIndexByTabId(tabId);
      if (idx < 0) return;

      const QString offerKey = tabs_[idx].url.host().toLower() + QLatin1Char('|') + sourceLang.toLower();
      if (idx == tabStrip_->currentIndex()) {
        updateTranslateActionVisibility();
        if (!tabs_[idx].translationOffered && !dismissedTranslationOffers_.contains(offerKey)) {
          tabs_[idx].translationOffered = true;
          dismissedTranslationOffers_.insert(offerKey);
          showTranslatePopup();
        }
      }
    });

    connect(info.translator, &PageTranslator::stateChanged, this, [this, tabId = info.id](PageTranslator::State) {
      const int idx = findIndexByTabId(tabId);
      if (idx < 0) return;
      if (idx == tabStrip_->currentIndex()) {
        updateTranslateActionVisibility();
      }
    });
  }

  return info.translator.data();
}

void BrowserWindow::dismissTranslateBubble() {
  if (translateBubble_ && translateBubble_->isVisible()) {
    translateBubble_->hide();
  }
}

bool BrowserWindow::isInsideTranslateBubble(QWidget *target, const QPoint &globalPos) const {
  if (!translateBubble_ || !translateBubble_->isVisible()) return false;
  if (target) {
    if (target == translateBubble_ || translateBubble_->isAncestorOf(target)) return true;
    for (QMenu *menu : translateBubble_->findChildren<QMenu *>()) {
      if (menu && (target == menu || menu->isAncestorOf(target))) return true;
    }
  }
  const QRect bubbleRect(translateBubble_->mapToGlobal(QPoint(0, 0)), translateBubble_->size());
  if (bubbleRect.contains(globalPos)) return true;
  for (QMenu *menu : translateBubble_->findChildren<QMenu *>()) {
    if (menu && menu->isVisible()) {
      const QRect menuRect(menu->mapToGlobal(QPoint(0, 0)), menu->size());
      if (menuRect.contains(globalPos)) return true;
    }
  }
  return false;
}

void BrowserWindow::updateTranslateActionVisibility() {
  updateInstallAppAction();
  if (!translateAction_) return;
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx < 0 || idx >= tabs_.size()) {
    translateAction_->setVisible(false);
    return;
  }
  const auto &info = tabs_[idx];
  const QUrl url = info.engineView && info.engineView->url().isValid() && !info.engineView->url().isEmpty()
      ? info.engineView->url() : info.url;
  const QString scheme = url.scheme().toLower();
  const bool isWebPage = !info.isInternal && !isNewTabUrl(url)
      && (scheme == QLatin1String("http") || scheme == QLatin1String("https"));
  const bool translateEnabled = !services_.profileService || !services_.profileService->translateService()
      || services_.profileService->translateService()->isEnabled();
  const bool supported = currentEngineSupports(dalinira::engine::EngineCapability::Translation);
  translateAction_->setVisible(isWebPage && translateEnabled && supported);
}

void BrowserWindow::updateInstallAppAction() {
  if (!installAppAction_) return;
  auto *view = currentEngineView();
  if (!view || isActiveTabTor() || !services_.profileService || isIncognito() || webApp_ ||
      tabs_[tabStrip_->currentIndex()].isLoading) {
    installAppAction_->setVisible(false);
    return;
  }
  using dalinira::core::WebAppInstaller;
  const WebAppInstaller installer(services_.profileService->profilePath(), {}, {});
  const auto manifest = view->webApp();
  const auto app = installer.appForPage(view->url(), manifest);
  const bool show = app || WebAppInstaller::canInstallForPage(view->url(), manifest);
  installAppAction_->setVisible(show);
  if (!show) return;
  const auto theme = dalinira::theme::resolveActiveTheme(dalinira::layout::applicationUsesLightTheme());
  installAppAction_->setIcon(BrowserIcons::tintedIcon(app ? BrowserIcon::WebAppOpen : BrowserIcon::WebAppInstall,
                                                    theme.text, theme.text, theme.mutedText));
  const QString label = I18n::text(app ? QStringLiteral("webapp.open_action") : QStringLiteral("webapp.install_action"));
  installAppAction_->setText(label);
  installAppAction_->setToolTip(label);
}

void BrowserWindow::refreshWebAppActionsForProfile(QDialog *keep) {
  for (auto *widget : QApplication::topLevelWidgets()) {
    auto *window = qobject_cast<BrowserWindow *>(widget);
    if (!window || window->services_.profileService != services_.profileService) continue;
    const bool wasVisible = window->installAppAction_ && window->installAppAction_->isVisible();
    const QString oldLabel = window->installAppAction_ ? window->installAppAction_->text() : QString();
    window->updateInstallAppAction();
    if (window->webAppPopup_ && window->webAppPopup_ != keep &&
        (!keep || wasVisible != window->installAppAction_->isVisible() || oldLabel != window->installAppAction_->text()))
      window->dismissWebAppPopup();
  }
  if (services_.profileService)
    emit dalinira::webapp::WebAppQuickLauncherSettings::instance().installedAppsChanged(
        services_.profileService->profilePath());
}

QWidget *BrowserWindow::webAppActionAnchor() const {
  for (auto *button : omnibox_->findChildren<QToolButton *>())
    if (button->defaultAction() == installAppAction_ && button->isVisible()) return button;
  return omnibox_;
}

void BrowserWindow::dismissWebAppPopup() {
  const auto popup = webAppPopup_;
  webAppPopup_.clear();
  if (popup) popup->close();
}

void BrowserWindow::repositionWebAppPopup() {
  if (!webAppPopup_) return;
  QWidget *anchor = webAppActionAnchor();
  const QRect rect(anchor->mapToGlobal(QPoint()), anchor->size());
  const auto *screen = QGuiApplication::screenAt(rect.center());
  const QRect area = (screen ? screen : anchor->screen())->availableGeometry();
  auto *popup = webAppPopup_.data();
  popup->setFixedWidth(qMin(360, area.width()));
  popup->adjustSize();
  constexpr int gap = 5;
  const int below = rect.bottom() + 1 + gap;
  const int top = below + popup->height() <= area.bottom() + 1 ? below : rect.top() - gap - popup->height();
  const int left = popup->isRightToLeft() ? rect.left() : rect.right() + 1 - popup->width();
  popup->move(qBound(area.left(), left, qMax(area.left(), area.right() + 1 - popup->width())),
              qBound(area.top(), top, qMax(area.top(), area.bottom() + 1 - popup->height())));
}

void BrowserWindow::refreshWebAppPopupTheme() {
  if (!webAppPopup_) return;
  const auto theme = dalinira::theme::resolveActiveTheme(dalinira::layout::applicationUsesLightTheme());
  const auto color = [](const QColor &value) { return value.name(QColor::HexRgb); };
  webAppPopup_->setStyleSheet(QStringLiteral(
      "QFrame#webAppCard { background:%1; border:1px solid %2; border-radius:10px; }"
      "QLabel { color:%3; background:transparent; }"
      "QLabel#webAppHost, QLabel#webAppHint { color:%4; }"
      "QPushButton { padding:5px 10px; border:1px solid %2; border-radius:6px; color:%3; background:%1; }"
      "QPushButton:hover { background:%5; }"
      "QPushButton:pressed { background:%2; }"
      "QPushButton#webAppConfirm { background:%6; color:%7; border-color:%6; }"
      "QPushButton#webAppConfirm:hover { background:%8; }"
      "QPushButton#webAppConfirm:pressed { background:%9; }"
      "QPushButton:focus, QPushButton#webAppConfirm:focus { border-color:%9; }"
      "QPushButton:disabled, QPushButton#webAppConfirm:disabled { background:%1; color:%4; border-color:%2; }"
      "QProgressBar { background:%5; border:1px solid %2; border-radius:4px; min-height:8px; max-height:8px; }"
      "QProgressBar::chunk { background:%6; border-radius:3px; }"
      "QLabel#webAppSuccessGlyph { color:%7; background:%6; border-radius:10px; font-weight:bold; }")
      .arg(color(theme.cardBg), color(theme.border), color(theme.text), color(theme.mutedText),
           color(theme.accentSoftBg), color(theme.accent), color(theme.accentFg),
           color(theme.accentHover), color(theme.accentFocus)));
  if (auto *glyph = webAppPopup_->findChild<QLabel *>(QStringLiteral("webAppGlyph")))
    glyph->setPixmap(installAppAction_->icon().pixmap(20, 20));
}

void BrowserWindow::showWebAppPopup() {
  if (auto *tor = torService(); tor && !tor->guardQtService(isActiveTabTor(), dalinira::tor::TorQtService::WebAppInstaller)) {
    return;
  }
  if (webAppPopup_ && webAppPopup_->isVisible()) {
    dismissWebAppPopup();
    return;
  }
  auto *view = currentEngineView();
  if (!installAppAction_->isVisible() || !view || !services_.profileService || isIncognito() || webApp_) return;
  using dalinira::core::WebAppInstaller;
  using dalinira::i18n::bindText;
  const WebAppInstaller installer(services_.profileService->profilePath(),
                                 WebAppInstaller::defaultApplicationsDirectory(), WebAppInstaller::defaultExecutable());
  const QUrl url = view->url();
  const auto manifest = view->webApp();
  const auto app = installer.appForPage(url, manifest);
  if (!app && !WebAppInstaller::canInstallForPage(url, manifest)) return;

  auto *popup = new QDialog(this, Qt::Popup | Qt::FramelessWindowHint);
  webAppPopup_ = popup;
  popup->setObjectName(QStringLiteral("webAppPopup"));
  popup->setAttribute(Qt::WA_DeleteOnClose);
  popup->setAttribute(Qt::WA_TranslucentBackground);
  const QString titleKey = app ? QStringLiteral("webapp.open_title") : QStringLiteral("webapp.install_title");
  auto *outer = new QVBoxLayout(popup);
  outer->setContentsMargins(0, 0, 0, 0);
  auto *card = new QFrame(popup);
  card->setObjectName(QStringLiteral("webAppCard"));
  outer->addWidget(card);
  auto *layout = new QVBoxLayout(card);
  layout->setContentsMargins(16, 14, 16, 14);
  layout->setSpacing(10);
  const auto label = [card](const QString &value, const QString &id, bool bold = false) {
    auto *text = new QLabel(card);
    text->setObjectName(id);
    text->setTextFormat(Qt::PlainText);
    text->setText(value);
    text->setWordWrap(true);
    text->setAlignment(Qt::AlignLeading | Qt::AlignVCenter);
    QFont font = text->font();
    font.setBold(bold);
    text->setFont(font);
    return text;
  };
  auto *header = new QHBoxLayout;
  auto *glyph = new QLabel(card);
  glyph->setObjectName(QStringLiteral("webAppGlyph"));
  auto *successGlyph = new QLabel(QStringLiteral("✓"), card);
  successGlyph->setObjectName(QStringLiteral("webAppSuccessGlyph"));
  successGlyph->setFixedSize(20, 20);
  successGlyph->setAlignment(Qt::AlignCenter);
  successGlyph->hide();
  header->addWidget(glyph);
  header->addWidget(successGlyph);
  auto *heading = label({}, QStringLiteral("webAppTitle"), true);
  header->addWidget(heading, 1);
  layout->addLayout(header);
  auto *hint = label({}, QStringLiteral("webAppHint"));
  bindText(hint, QStringLiteral("webapp.install_description"));
  layout->addWidget(hint);
  hint->setVisible(!app);

  const int index = tabStrip_->currentIndex();
  const QIcon favicon = index >= 0 && index < tabs_.size() ? tabs_[index].icon : QIcon();
  const QImage savedIcon = app ? installer.installedIcon(*app) : QImage();
  const QIcon preview = savedIcon.isNull()
      ? (favicon.isNull() ? BrowserIcons::icon(BrowserIcon::Window) : favicon)
      : QIcon(QPixmap::fromImage(savedIcon));
  const QString name = app ? app->name : manifest.name;
  auto *appRow = new QHBoxLayout;
  auto *icon = new QLabel(card);
  icon->setPixmap(preview.pixmap(QSize(32, 32), popup->devicePixelRatioF()));
  appRow->addWidget(icon);
  auto *appText = new QVBoxLayout;
  appText->setSpacing(3);
  auto *appName = label(name, QStringLiteral("webAppName"), true);
  auto *host = label((app ? app->startUrl : manifest.startUrl).host(), QStringLiteral("webAppHost"));
  appName->setProperty(dalinira::i18n::kSkipRetranslationProperty, true);
  host->setProperty(dalinira::i18n::kSkipRetranslationProperty, true);
  host->setLayoutDirection(Qt::LeftToRight);
  appText->addWidget(appName);
  appText->addWidget(host);
  host->setVisible(!app);
  appRow->addLayout(appText, 1);
  layout->addLayout(appRow);
  auto *feedback = label({}, QStringLiteral("webAppFeedback"));
  feedback->setProperty(dalinira::i18n::kSkipRetranslationProperty, true);
  feedback->hide();
  layout->addWidget(feedback);
  auto *progress = new QProgressBar(card);
  progress->setObjectName(QStringLiteral("webAppInstallProgress"));
  progress->setRange(0, 0);
  progress->setTextVisible(false);
  dalinira::i18n::bindAccessibleName(progress, QStringLiteral("webapp.installing"));
  layout->addWidget(progress);
  progress->hide();

  auto *buttons = new QHBoxLayout;
  layout->addLayout(buttons);
  const auto button = [&](const QString &key, const QString &id) {
    auto *widget = new QPushButton(card);
    bindText(widget, key);
    widget->setObjectName(id);
    widget->setAutoDefault(false);
    buttons->addWidget(widget);
    return widget;
  };
  QPushButton *learn = nullptr;
  if (!app) {
    learn = button(QStringLiteral("webapp.learn_more"), QStringLiteral("webAppLearnMore"));
    dalinira::i18n::bindToolTip(learn, QStringLiteral("webapp.manage.description"));
    connect(learn, &QPushButton::clicked, this, [this] {
      dismissWebAppPopup();
      showSettings(SettingsPage::Category::WebApps);
    });
  }
  buttons->addStretch();
  QPushButton *cancel = nullptr;
  if (!app) {
    cancel = button(QStringLiteral("common.cancel"), QStringLiteral("webAppCancel"));
    connect(cancel, &QPushButton::clicked, popup, &QDialog::reject);
  }
  auto *confirm = button(app ? QStringLiteral("webapp.manage.open") : QStringLiteral("webapp.install"),
                         QStringLiteral("webAppConfirm"));
  const auto translateFeedback = [feedback, name] {
    const QString key = feedback->property("webAppMessageKey").toString();
    QString message = I18n::text(key);
    if (message.contains(QStringLiteral("%1"))) {
      const QString displayName = LanguageManager::instance().activeLanguage().isRtl()
          ? QChar(0x2068) + name + QChar(0x2069) : name;
      message = message.arg(displayName);
    }
    feedback->setText(message);
  };
  const auto report = [this, feedback, translateFeedback](const QString &key) {
    feedback->setProperty("webAppMessageKey", key);
    translateFeedback();
    feedback->show();
    repositionWebAppPopup();
  };
  const QPointer<BrowserWindow> self(this);
  const QPointer<QDialog> panel(popup);
  const QPointer<dalinira::engine::EngineView> source(view);
  const QString document = view->documentId();
  const uint64_t tabId = tabs_[index].id;
  const auto current = [self, panel, source, url, manifest, document] {
    return self && panel && panel->isVisible() && self->webAppPopup_ == panel &&
        source && self->currentEngineView() == source && source->url() == url &&
        source->documentId() == document && source->webApp() == manifest;
  };
  const auto titleForPanel = [popup, heading](const QString &key) {
    bindText(heading, key);
    popup->setWindowTitle(dalinira::i18n::bindComposed(popup, "window_title", key));
    dalinira::i18n::bindAccessibleName(popup, key);
  };
  const auto retranslatePanel = [this, popup, host, translateFeedback] {
    const bool rtl = LanguageManager::instance().activeLanguage().isRtl();
    popup->setLayoutDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
    host->setAlignment((rtl ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
    dalinira::i18n::retranslateWidgetTree(popup);
    translateFeedback();
    repositionWebAppPopup();
  };
  titleForPanel(titleKey);
  connect(&LanguageManager::instance(), &LanguageManager::languageChanged, popup, retranslatePanel);
  auto installedApp = std::make_shared<std::optional<dalinira::core::InstalledWebApp>>();
  connect(confirm, &QPushButton::clicked, popup, [=, this] {
    if (!current() || !confirm->isEnabled()) return;
    if (*installedApp) {
      const auto record = installer.find((*installedApp)->id);
      if (record) reopenTabInWebApp(*record, tabId, url);
      else {
        dismissWebAppPopup();
        updateInstallAppAction();
      }
      return;
    }
    if (app) {
      const auto installed = installer.appForPage(url, manifest);
      if (!installed || installed->id != app->id) {
        report(QStringLiteral("webapp.manage.open_failed"));
        return;
      }
      // Same as "Open" right after installing: the page moves into the app
      // window and this tab closes (a New Tab replaces a last tab). Outside
      // the app's scope the app opens at its start URL and the tab stays.
      if (WebAppInstaller::navigationAction(*installed, url, QStringLiteral("document"), QStringLiteral("GET"),
                                            true) == WebAppInstaller::NavigationAction::Allow) {
        reopenTabInWebApp(*installed, tabId, url);
        return;
      }
      if (openWebAppWindow(services_, *installed))
        dismissWebAppPopup();
      else
        report(QStringLiteral("webapp.manage.open_failed"));
      return;
    }
    confirm->setEnabled(false);
    bindText(confirm, QStringLiteral("webapp.install"));
    learn->hide();
    hint->hide();
    titleForPanel(QStringLiteral("webapp.installing"));
    progress->show();
    report(QStringLiteral("webapp.preparing_icon"));
    source->requestWebAppIcon([=](const QImage &fetched) {
      if (!current()) return;
      QImage image = fetched;
      if (image.isNull() && !favicon.isNull()) image = favicon.pixmap(128, 128).toImage();
      bindText(cancel, QStringLiteral("common.close"));
      report(QStringLiteral("webapp.saving_installation"));
      using Result = std::pair<std::optional<dalinira::core::InstalledWebApp>, QImage>;
      const QPointer<BrowserProfileService> profile(self->services_.profileService);
      auto *job = new QFutureWatcher<Result>(qApp);
      connect(job, &QFutureWatcher<Result>::finished, qApp, [=] {
        const auto [record, verifiedIcon] = job->result();
        job->deleteLater();
        if (record && self) self->refreshWebAppActionsForProfile(self->webAppPopup_);
        if (record && !self && profile) {
          for (auto *widget : QApplication::topLevelWidgets()) {
            auto *window = qobject_cast<BrowserWindow *>(widget);
            if (window && window->services_.profileService == profile) {
              window->refreshWebAppActionsForProfile();
              break;
            }
          }
        }
        if (!current()) return;
        progress->hide();
        if (!record) {
          learn->show();
          hint->show();
          titleForPanel(titleKey);
          bindText(cancel, QStringLiteral("common.cancel"));
          bindText(confirm, QStringLiteral("common.retry"));
          confirm->setEnabled(true);
          report(QStringLiteral("webapp.install_failed"));
          return;
        }
        *installedApp = record;
        titleForPanel(QStringLiteral("webapp.install_success"));
        glyph->hide();
        successGlyph->show();
        appName->setText(record->name);
        host->setText(record->startUrl.host());
        icon->setPixmap(QIcon(QPixmap::fromImage(verifiedIcon)).pixmap(QSize(32, 32), panel->devicePixelRatioF()));
        feedback->hide();
        bindText(cancel, QStringLiteral("common.close"));
        cancel->setFocus(Qt::PopupFocusReason);
        bindText(confirm, QStringLiteral("webapp.open_tab_in_app"));
        confirm->setEnabled(WebAppInstaller::navigationAction(*record, url, QStringLiteral("document"),
                                                               QStringLiteral("GET"), true) ==
                            WebAppInstaller::NavigationAction::Allow);
        if (!confirm->isEnabled()) report(QStringLiteral("webapp.tab_out_of_scope"));
        self->repositionWebAppPopup();
      });
      // After the validated icon arrives, the local write completes even if
      // the initiating popup closes. Worker code owns no browser/UI objects.
      job->setFuture(QtConcurrent::run([installer, url, manifest, image] {
        QString error;
        const auto record = installer.installForPage(url, manifest, image, &error);
        if (!record) qWarning().noquote() << "Web app install failed:" << error;
        return Result{record, record ? installer.installedIcon(*record) : QImage()};
      }));
    });
  });
  refreshWebAppPopupTheme();
  retranslatePanel();
  popup->show();
  (cancel ? cancel : confirm)->setFocus(Qt::PopupFocusReason);
}

void BrowserWindow::reopenTabInWebApp(const dalinira::core::InstalledWebApp &app, uint64_t tabId, const QUrl &url) {
  using dalinira::core::WebAppInstaller;
  using dalinira::engine::GeckoEngineView;
  const int index = findIndexByTabId(tabId);
  auto *source = index < 0 ? nullptr : qobject_cast<GeckoEngineView *>(tabs_[index].engineView.data());
  if (!source || source != currentEngineView() || source->url() != url || source->documentId().isEmpty() ||
      WebAppInstaller::navigationAction(app, url, QStringLiteral("document"), QStringLiteral("GET"), true) !=
          WebAppInstaller::NavigationAction::Allow) return;

  const auto notify = [owner = QPointer<BrowserWindow>(this)](const QString &key) {
    if (!owner || !owner->isVisible()) return;
    auto *anchor = owner->webAppActionAnchor();
    QToolTip::showText(anchor->mapToGlobal(anchor->rect().bottomLeft()), I18n::text(key), anchor);
  };
  const QString document = source->documentId();
  dismissWebAppPopup();
  bool created = false;
  QPointer<BrowserWindow> target = openWebAppWindow(services_, app, url, &created);
  auto *destination = target ? qobject_cast<GeckoEngineView *>(target->currentEngineView()) : nullptr;
  if (!destination) {
    notify(QStringLiteral("webapp.reopen_failed"));
    return;
  }
  if (!created) {
    // Preserve the existing window's document and any unsaved work.
    notify(QStringLiteral("webapp.existing_window"));
    return;
  }
  const QPointer<GeckoEngineView> opened(destination);
  const auto settle = [owner = QPointer<BrowserWindow>(this), target, tabId, url, document, notify, opened,
                       original = QPointer<GeckoEngineView>(source)](bool loaded) {
    if (!owner || !owner->isVisible()) return;
    if (!loaded || !target || !target->isVisible() || !opened || target->currentEngineView() != opened ||
        opened->url() != url || opened->documentId().isEmpty() || opened->isCrashed()) {
      notify(QStringLiteral("webapp.reopen_failed"));
      return;
    }
    if (!original || original != owner->currentEngineView() || original->url() != url ||
        original->documentId() != document || original->isLoading()) return;
    original->requestCloseForDocument(document, [owner, tabId, original, notify](bool allowed) {
      if (!owner) return;
      if (!allowed) {
        notify(QStringLiteral("webapp.source_kept"));
        return;
      }
      int at = owner->findIndexByTabId(tabId);
      if (at < 0 || owner->tabs_[at].engineView != original) return;
      if (owner->tabs_.size() == 1 && owner->addNewTab(QUrl(QStringLiteral("dalinira://newtab/"))) < 0)
        return;
      const uint64_t selected = owner->findTabIdByIndex(owner->tabStrip_->currentIndex());
      at = owner->findIndexByTabId(tabId);
      if (at >= 0) owner->closeTabNow(at, false);
      const int selectedIndex = owner->findIndexByTabId(selected);
      if (selectedIndex >= 0 && selectedIndex != owner->tabStrip_->currentIndex()) owner->switchTab(selectedIndex);
    });
  };
  auto *verification = new QTimer(this);
  verification->setInterval(50);
  const auto finish = [verification, settle](bool success) {
    if (!verification->isActive()) return;
    verification->stop();
    verification->deleteLater();
    settle(success);
  };
  auto loadResult = std::make_shared<std::optional<bool>>();
  connect(destination, &dalinira::engine::EngineView::loadFinished, verification,
          [loadResult](bool ok) { *loadResult = ok; });
  connect(destination, &QObject::destroyed, verification, [finish] { finish(false); });
  connect(verification, &QTimer::timeout, this,
          [opened, target, url, loadResult, finish, deadline = QDeadlineTimer(15000)] {
    if (deadline.hasExpired() || !opened || !target || !target->isVisible()) {
      finish(false);
      return;
    }
    auto *backend = qobject_cast<dalinira::engine::GeckoBackend *>(
        dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
    if (!backend || !backend->session()->hostIsRunning()) {
      finish(false);
      return;
    }
    if (!loadResult->has_value()) return;
    const auto *hostView = backend->session()->view(opened->hostTabId());
    if (!hostView || hostView->isLoading() || hostView->documentId().isEmpty()) return;
    // Gecko's progress event can precede its periodic document snapshot.
    // Confirm the loaded document itself (certificate/error pages may keep the
    // requested address in the normal location field).
    const auto state = hostView->snapshot();
    const auto progress = state.value(QStringLiteral("progress")).toObject();
    if (!progress.isEmpty() && progress.value(QStringLiteral("phase")) != QLatin1String("stop")) return;
    const QUrl loaded(state.value(QStringLiteral("documentURI")).toString(), QUrl::StrictMode);
    if (loaded.isEmpty() || loaded == QUrl(QStringLiteral("about:blank"))) return;
    if (loaded != url || !loadResult->value() ||
        (!progress.isEmpty() && !progress.value(QStringLiteral("ok")).toBool())) {
      finish(false);
      return;
    }
    if (QGuiApplication::platformName() == QLatin1String("offscreen")) {
      // The isolated in-process window fixture has no native page surface.
      finish(true);
      return;
    }
    auto *surface = backend->surfaceFor(opened);
    if (surface->isPageShown(opened)) finish(true);
    else if (surface->presentationFailed()) finish(false);
  });
  verification->start();
}

void BrowserWindow::showTranslatePopup() {
  if (auto *tor = torService(); tor && !tor->guardQtService(isActiveTabTor(), dalinira::tor::TorQtService::TranslationService)) {
    return;
  }
  auto *engineView = currentEngineView();
  QUrl targetUrl = engineView ? engineView->url() : QUrl{};
  const int currentTabIndex = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if ((targetUrl.isEmpty() || !targetUrl.isValid())
      && currentTabIndex >= 0 && currentTabIndex < tabs_.size()) {
    targetUrl = tabs_[currentTabIndex].url;
  }
  if (!engineView || currentTabIndex < 0 || currentTabIndex >= tabs_.size()) return;
  if (tabs_[currentTabIndex].isInternal || isNewTabUrl(targetUrl)) return;
  const QString scheme = targetUrl.scheme().toLower();
  if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) return;
  // No bubble whose Translate button could not work on this engine.
  if (!currentEngineSupports(dalinira::engine::EngineCapability::Translation)) return;

  if (!translateBubble_) {
    translateBubble_ = new TranslateBubblePopup(this);
    connect(translateBubble_, &TranslateBubblePopup::openSettingsRequested, this, [this] {
      showSettings(SettingsPage::Category::Languages);
    });
  }

  auto *translator = getOrCreatePageTranslator(currentTabIndex);
  if (!translator) return;

  pageTranslator_ = translator;
  translateBubble_->setTranslator(translator);

  if (translator->sourceLanguage().isEmpty() && translator->state() == PageTranslator::State::Idle) {
    translator->detectLanguage();
  }

  translateBubble_->showAtAnchor(translateBubbleAnchorPos());
}

QPoint BrowserWindow::translateBubbleAnchorPos() const {
  QWidget *anchor = (omnibox_ && omnibox_->isVisible() && translateAction_ && translateAction_->isVisible())
      ? static_cast<QWidget *>(omnibox_) : static_cast<QWidget *>(mainMenuBtn_);
  const int popupWidth = translateBubble_ && translateBubble_->width() > 0 ? translateBubble_->width() : 290;
  return anchor
      ? anchor->mapToGlobal(QPoint(anchor->width() - popupWidth, anchor->height() + 4))
      : QCursor::pos();
}

// The bubble is an override-redirect overlay, so the window manager does not
// move it with the window; follow the anchor ourselves.
void BrowserWindow::repositionTranslateBubble() {
  if (!translateBubble_ || !translateBubble_->isVisible()) return;
  if (isMinimized() || !isVisible()) {
    dismissTranslateBubble();
    return;
  }
  translateBubble_->showAtAnchor(translateBubbleAnchorPos());
}

void BrowserWindow::showZoomPopup() {
  if (auto *ev = currentEngineView()) {
    setCurrentZoom(ev->zoomFactor() == 1.0 ? 1.25 : 1.0);
  }
}

void BrowserWindow::changeCurrentZoom(qreal delta) {
  if (auto *ev = currentEngineView()) {
    setCurrentZoom(ev->zoomFactor() + delta);
  }
}

void BrowserWindow::setCurrentZoom(qreal factor) {
  const qreal clamped = std::clamp(factor, 0.25, 5.0);
  if (auto *ev = currentEngineView()) {
    ev->setZoomFactor(clamped);
    if (clamped != 1.0) zoomButton_->show();
    else zoomButton_->hide();
  }
}

void BrowserWindow::saveSessionNow() {
  if (services_.sessionStore && services_.tabManager) {
    services_.sessionStore->save(*services_.tabManager, this, currentEngineScope());
  }
}

QString BrowserWindow::currentEngineScope() const {
  return dalinira::engine::engineKey(currentWorkspaceEngine_);
}

void BrowserWindow::restoreSession(const QVector<SavedTab> &savedTabs) {
  uint64_t activeTabId = 0;
  QList<uint64_t> sleepingTabIds;
  // TabLayoutModel reserves the first N slots for pinned-tab geometry. Restore
  // pinned tabs first (stable within each class), and insert each item with its
  // final presentation state so a normal tab is never placed in a pinned slot.
  for (const bool restorePinned : {true, false}) {
    for (const auto &tab : savedTabs) {
      if (tab.pinned != restorePinned) continue;
      const int idx = addNewTab(tab.url, -1, tab.pinned, tab.title);
      if (idx >= 0 && idx < tabs_.size()) tabs_[idx].quickAccessUrl = tab.quickAccessUrl;
      if (idx >= 0 && idx < tabs_.size() && tab.active) activeTabId = tabs_[idx].id;
      if (idx >= 0 && idx < tabs_.size() && tab.sleeping && !tab.active) sleepingTabIds.append(tabs_[idx].id);
      if (idx >= 0 && idx < tabs_.size() && tab.groupId.has_value() && !tab.groupId->isNull()) {
        tabs_[idx].groupId = *tab.groupId;
        if (groupModel_) {
          if (!groupModel_->hasGroup(*tab.groupId)) {
            groupModel_->addOrUpdateGroup({*tab.groupId, tab.groupName, tab.groupColor, tab.groupCollapsed});
          }
          groupModel_->setTabGroup(tabs_[idx].id, *tab.groupId);
        }
      }
    }
  }
  if (tabs_.isEmpty()) {
    ensureInitialTab();
  }
  if (tabStrip_) {
    tabStrip_->update();
  }
  const int activeIndex = findIndexByTabId(activeTabId);
  if (activeIndex >= 0) {
    switchTab(activeIndex);
  } else if (!tabs_.isEmpty()) {
    switchTab(0);
  }
  updateBookmarkBarVisibility();
  resleepRestoredTabs(sleepingTabIds);
}

void BrowserWindow::resleepRestoredTabs(const QList<uint64_t> &tabIds) {
  // Tabs that were fully sleeping when the workspace was saved go back to
  // sleep through the shared Memory Saver path once their first load settles
  // (a loading page cannot sleep). sleepTab keeps its own protections: the
  // tab on screen, unsaved input, downloads, dialogs, etc. stay awake.
  auto *perf = services_.tabManager ? services_.tabManager->performanceManager() : nullptr;
  if (!perf) return;
  for (const uint64_t tabId : tabIds) {
    const int idx = findIndexByTabId(tabId);
    if (idx < 0) continue;
    const QUuid uuid = tabs_[idx].uuid;
    const TabManager::TabRecord *record = services_.tabManager->record(uuid);
    if (!record || !record->lifecycle) continue;
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(record->lifecycle, &dalinira::TabLifecycleAdapter::loadFinished, this,
                          [this, uuid, connection](bool) {
      disconnect(*connection);
      QTimer::singleShot(0, this, [this, uuid] {
        auto *manager = services_.tabManager ? services_.tabManager->performanceManager() : nullptr;
        if (manager && manager->sleepTab(uuid)) syncTabSleepingIndicator(uuid);
      });
    });
  }
}

void BrowserWindow::ensureInitialTab() {
  if (tabs_.isEmpty()) {
    addNewTab(dalinira::startup::resolveNewWindowUrl(QSettings(), isIncognito()));
  }
}

void BrowserWindow::openStartupUrl(const QUrl &url) {
  addNewTab(url);
}

// -----------------------------------------------------------------
// Window events, Edge Resizing & Window Caption Controls
// -----------------------------------------------------------------
void BrowserWindow::closeEvent(QCloseEvent *event) {
  dismissTranslateBubble();
  dismissWebAppPopup();
  // A Gecko tab moving out of or into this window settles first; the window
  // then closes as asked (its own guarded close still applies).
  if (pendingTransfers_ > 0) {
    event->ignore();
    closeAfterTransfers_ = true;
    return;
  }
  if (auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
          dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko))) {
    // The last window showing Gecko shuts the host down; any other closes its
    // own display window. Both are guarded: unsaved pages need the user's
    // confirmation, and a refusal keeps the window.
    using Closure = dalinira::engine::GeckoBackend::WindowClosure;
    Closure closure = gecko->closureFor(this);
    if (webApp_ && closure == Closure::Shutdown && !gecko->session()->supportsMultiWindow() &&
        findBrowserWindow(services_.profileService)) {
      // A legacy shared display belongs to the normal browser as well.
      // Close the app's views using beforeunload, without shutting down the
      // normal browser's shared display.
      if (!tabs_.isEmpty()) {
        event->ignore();
        requestTabClose(0, true);
        return;
      }
      closure = Closure::None;
    }
    if (closure != Closure::None) {
      event->ignore();
      const auto closeIfAllowed = [window = QPointer<BrowserWindow>(this)](bool allowed) {
        if (allowed && window) window->close();
      };
      if (closure == Closure::Shutdown) gecko->requestShutdown(this, closeIfAllowed);
      else gecko->requestWindowClose(this, closeIfAllowed);
      return;
    }
    gecko->releaseHostWindow(this);
  }
  if (hoverCard_) hoverCard_->hideCard();
  if (services_.songRecognition && services_.songRecognition->isListening()) {
    const bool ownsOpenPulsePage = std::any_of(tabs_.cbegin(), tabs_.cend(), [](const BrowserTabInfo &tab) {
      return tab.isInternal && tab.internalId == QLatin1String("song-finder");
    });
    if (ownsOpenPulsePage) services_.songRecognition->stopListening();
  }
  saveSessionNow();
  if (!isCaptureShell_ && !isMinimized()) {
    QSettings settings;
    // A web app window keeps its own size; the browser window's stays.
    if (webApp_) settings.setValue(webAppGeometryKey(), saveGeometry());
    else saveWindowGeometry(settings);
  }
  dalinira::desktop_tabs::TabWindowRegistry::instance().unregisterWindow(this);
  QMainWindow::closeEvent(event);
  if (event->isAccepted() && services_.profileService) {
    auto *blocker = services_.profileService->siteProtection();
    for (const auto &tab : std::as_const(tabs_)) {
      if (tab.engineView) blocker->unregisterTab(reinterpret_cast<quintptr>(tab.engineView.data()));
    }
  }
  if (event->isAccepted() &&
      dalinira::desktop_tabs::TabWindowRegistry::instance().registeredWindows().isEmpty()) {
    // Foreign QWindows (the embedded Gecko surface) may remain in Qt's
    // top-level window list until their owner is deleted. Do not let them keep
    // the application event loop alive after the final browser window closes.
    QTimer::singleShot(0, qApp, &QCoreApplication::quit);
  }
}

void BrowserWindow::keyPressEvent(QKeyEvent *event) {
  if (event->key() == Qt::Key_Escape && isWebFullScreen_) {
    if (auto *engineView = currentEngineView()) engineView->exitFullScreen();
    setPageFullScreen(false);
    event->accept();
    return;
  }
  if (event->key() == Qt::Key_Escape && progressBar_ && progressBar_->isVisible()) {
    if (auto *engineView = currentEngineView()) engineView->stop();
    event->accept();
    return;
  }
  QMainWindow::keyPressEvent(event);
}

void BrowserWindow::onMinimizeClicked() {
  showMinimized();
}

void BrowserWindow::onMaximizeRestoreClicked() {
  if (isMaximized()) {
    showNormal();
  } else {
    showMaximized();
  }
}

void BrowserWindow::onCloseWindowClicked() {
  close();
}

void BrowserWindow::changeEvent(QEvent *event) {
  if (event->type() == QEvent::WindowStateChange) {
    updateWindowCornerMask(this);
    if (maxBtn_) {
      using dalinira::window_chrome::CaptionButton;
      const bool maximized = isMaximized();
      maxBtn_->setKind(maximized ? CaptionButton::Kind::Restore : CaptionButton::Kind::Maximize);
      const QString label = maximized ? I18n::text(QStringLiteral("common.restore"))
                                      : I18n::text(QStringLiteral("toolbar.maximize"));
      maxBtn_->setAccessibleName(label);
      maxBtn_->setToolTip(label);
    }
    if (isMaximized() || isFullScreen()) {
      if (hasOverrideCursor_) {
        QGuiApplication::restoreOverrideCursor();
        hasOverrideCursor_ = false;
      }
      if (resizing_) {
        resizing_ = false;
        resizeEdges_ = {};
        releaseMouse();
      }
    }
    if (hoverCard_) hoverCard_->hideCard();
    dismissSiteControlsBubble();
    if (isMinimized()) dismissTranslateBubble();
    if (webAppQuickLauncher_) applyWebAppQuickLauncherBehavior();
  } else if (event->type() == QEvent::ActivationChange && !isActiveWindow()) {
    if (hasOverrideCursor_) {
      QGuiApplication::restoreOverrideCursor();
      hasOverrideCursor_ = false;
    }
    if (resizing_) {
      resizing_ = false;
      resizeEdges_ = {};
      releaseMouse();
    }
    if (manualMoving_) {
      manualMoving_ = false;
      releaseMouse();
    }
    if (hoverCard_) hoverCard_->hideCard();
    dismissSiteControlsBubble();
  }
  QMainWindow::changeEvent(event);
}

void BrowserWindow::hideEvent(QHideEvent *event) {
  dismissTranslateBubble();
  QMainWindow::hideEvent(event);
}

void BrowserWindow::showEvent(QShowEvent *event) {
  if (webApp_ && !event->spontaneous()) {
    winId();
    applyWebAppTaskbarIdentity();
  }
  QMainWindow::showEvent(event);
  updateBookmarkBarVisibility();
}

bool BrowserWindow::event(QEvent *event) {
  if (event->type() == QEvent::WinIdChange && webApp_ && internalWinId()) applyWebAppTaskbarIdentity();
  return QMainWindow::event(event);
}

void BrowserWindow::applyWebAppTaskbarIdentity() {
  const auto *tab = activeWebAppTab();
  const auto &app = tab ? *tab->webApp : *webApp_;
  const QIcon &icon = tab ? tab->webAppIcon : webAppLaunchIcon_;
  const QString id = dalinira::core::WebAppInstaller::desktopId(app.id);
  if (id.isEmpty()) return;
  if (windowTitle() != app.name) setWindowTitle(app.name);
  if (!icon.isNull() && windowIcon().cacheKey() != icon.cacheKey()) setWindowIcon(icon);
  if (!internalWinId()) return;
#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
  if (QGuiApplication::platformName() == QLatin1String("wayland")) {
    dalinira::engine::wayland::setTopLevelAppId(windowHandle(), id);
    return;
  }
#endif
  dalinira::engine::setTopLevelWindowClass(this, id.toLatin1());
}

void BrowserWindow::resizeEvent(QResizeEvent *event) {
  if (hoverCard_) hoverCard_->hideCard();
  QMainWindow::resizeEvent(event);
  if (webAppPopup_) QTimer::singleShot(0, this, [this] { repositionWebAppPopup(); });
  updateWindowCornerMask(this);
  updatePermissionBubblePosition();
  updateSiteControlsBubblePosition();
  repositionTranslateBubble();
  updateFindBarPosition();
  if (downloadPopup_ && downloadPopup_->isVisible()) downloadPopup_->reposition(mediaDownload_);
  if (!isMaximized() && !isFullScreen() && !(windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen))) {
    lastNormalSize_ = size();
    lastNormalGeometry_ = geometry();
    setProperty("daliniraRestoredSize", lastNormalSize_);
  } else if (isMaximized()) {
    const QRect norm = normalGeometry();
    if (norm.isValid() && norm.width() >= 600 && norm.height() >= 400) {
      lastNormalSize_ = norm.size();
      lastNormalGeometry_ = norm;
      setProperty("daliniraRestoredSize", lastNormalSize_);
    }
  }
}

void BrowserWindow::moveEvent(QMoveEvent *event) {
  if (hoverCard_) hoverCard_->hideCard();
  QMainWindow::moveEvent(event);
  repositionWebAppPopup();
  updatePermissionBubblePosition();
  updateSiteControlsBubblePosition();
  repositionTranslateBubble();
  if (downloadPopup_ && downloadPopup_->isVisible()) downloadPopup_->reposition(mediaDownload_);
  if (!isMaximized() && !isFullScreen() && !(windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen))) {
    lastNormalGeometry_ = geometry();
    lastNormalSize_ = size();
    setProperty("daliniraRestoredSize", lastNormalSize_);
  }
}

QSize BrowserWindow::restoredSize() const {
  if (lastNormalSize_.isValid() && lastNormalSize_.width() >= 600 && lastNormalSize_.height() >= 400) {
    return lastNormalSize_;
  }
  const QRect norm = normalGeometry();
  if (norm.isValid() && norm.width() >= 600 && norm.height() >= 400) {
    return norm.size();
  }
  return QSize(1200, 800);
}

QRect BrowserWindow::restoredGeometry() const {
  if (lastNormalGeometry_.isValid() && lastNormalGeometry_.width() >= 600 && lastNormalGeometry_.height() >= 400) {
    return lastNormalGeometry_;
  }
  const QRect norm = normalGeometry();
  if (norm.isValid() && norm.width() >= 600 && norm.height() >= 400) {
    return norm;
  }
  return QRect(100, 100, 1200, 800);
}

Qt::Edges BrowserWindow::calculateEdges(const QPoint &pos) const {
  return windowResizeEdges(size(), pos, windowState());
}

void BrowserWindow::updateCursorShape(const QPoint &pos) {
  if (isMaximized() || isFullScreen() ||
      property("daliniraDragCaptureShell").toBool() ||
      dalinira::desktop_tabs::TabDragController::instance().isActive()) {
    if (hasOverrideCursor_) {
      QGuiApplication::restoreOverrideCursor();
      hasOverrideCursor_ = false;
    }
    unsetCursor();
    return;
  }
  const Qt::Edges edges = calculateEdges(pos);
  if (edges != 0) {
    Qt::CursorShape shape = Qt::ArrowCursor;
    if ((edges & Qt::LeftEdge && edges & Qt::TopEdge) ||
        (edges & Qt::RightEdge && edges & Qt::BottomEdge)) {
      shape = Qt::SizeFDiagCursor;
    } else if ((edges & Qt::RightEdge && edges & Qt::TopEdge) ||
               (edges & Qt::LeftEdge && edges & Qt::BottomEdge)) {
      shape = Qt::SizeBDiagCursor;
    } else if (edges & (Qt::LeftEdge | Qt::RightEdge)) {
      shape = Qt::SizeHorCursor;
    } else if (edges & (Qt::TopEdge | Qt::BottomEdge)) {
      shape = Qt::SizeVerCursor;
    }
    if (!hasOverrideCursor_) {
      QGuiApplication::setOverrideCursor(shape);
      hasOverrideCursor_ = true;
      currentOverrideShape_ = shape;
    } else if (currentOverrideShape_ != shape) {
      QGuiApplication::changeOverrideCursor(shape);
      currentOverrideShape_ = shape;
    }
  } else {
    if (hasOverrideCursor_) {
      QGuiApplication::restoreOverrideCursor();
      hasOverrideCursor_ = false;
    }
    unsetCursor();
  }
}

void BrowserWindow::handleManualResize(const QPoint &globalPos) {
  if (!resizing_ || resizeEdges_ == 0) return;
  const QPoint diff = globalPos - resizeStartPos_;
  QRect newGeo = resizeStartGeometry_;
  const QSize minSz = minimumSizeHint().expandedTo(minimumSize());
  const int minW = std::max(640, minSz.width());
  const int minH = std::max(420, minSz.height());

  if (resizeEdges_ & Qt::LeftEdge) {
    const int newWidth = std::max(minW, resizeStartGeometry_.width() - diff.x());
    newGeo.setLeft(resizeStartGeometry_.right() - newWidth + 1);
  }
  if (resizeEdges_ & Qt::RightEdge) {
    const int newWidth = std::max(minW, resizeStartGeometry_.width() + diff.x());
    newGeo.setWidth(newWidth);
  }
  if (resizeEdges_ & Qt::TopEdge) {
    const int newHeight = std::max(minH, resizeStartGeometry_.height() - diff.y());
    newGeo.setTop(resizeStartGeometry_.bottom() - newHeight + 1);
  }
  if (resizeEdges_ & Qt::BottomEdge) {
    const int newHeight = std::max(minH, resizeStartGeometry_.height() + diff.y());
    newGeo.setHeight(newHeight);
  }

  // Through the X server first (top level before the embedded page); see
  // x11_top_level_geometry.h. Elsewhere this is setGeometry().
  dalinira::engine::setTopLevelGeometry(this, newGeo);
}

void BrowserWindow::mouseDoubleClickEvent(QMouseEvent *event) {
  // Empty space in the header row maximizes or restores, as in the tab strip's
  // own empty area (both layout modes).
  if (event->button() == Qt::LeftButton && !isFullScreen() &&
      event->position().toPoint().y() <= titleDragZoneHeight()) {
    titleMovePending_ = false;
    onMaximizeRestoreClicked();
    event->accept();
    return;
  }
  QMainWindow::mouseDoubleClickEvent(event);
}

int BrowserWindow::titleDragZoneHeight() const {
  return topBar_ ? topBar_->height() : dalinira::ui::BrowserChromeMetrics::topBarHeight;
}

void BrowserWindow::mousePressEvent(QMouseEvent *event) {
  if (event->button() == Qt::LeftButton) {
    const QPoint pos = event->position().toPoint();
    const Qt::Edges edges = calculateEdges(pos);
    if (edges != 0) {
      bool started = false;
      if (windowHandle()) {
        started = windowHandle()->startSystemResize(edges);
      }
      if (!started) {
        resizing_ = true;
        resizeEdges_ = edges;
        resizeStartPos_ = event->globalPosition().toPoint();
        resizeStartGeometry_ = geometry();
        grabMouse();
      }
      event->accept();
      return;
    }
    // Empty space in the title area (controls take their own presses). A
    // click is not a drag: the move starts once the pointer really moves.
    if (pos.y() <= titleDragZoneHeight() && !isFullScreen()) {
      titleMovePending_ = true;
      titleMovePressPos_ = event->globalPosition().toPoint();
      event->accept();
      return;
    }
  }
  QMainWindow::mousePressEvent(event);
}

void BrowserWindow::mouseMoveEvent(QMouseEvent *event) {
  if (titleMovePending_) {
    const QPoint globalPos = event->globalPosition().toPoint();
    if (!(event->buttons() & Qt::LeftButton)) {
      titleMovePending_ = false;
    } else if ((globalPos - titleMovePressPos_).manhattanLength() >= QApplication::startDragDistance()) {
      titleMovePending_ = false;
      // The window manager moves the window (X11 _NET_WM_MOVERESIZE, Wayland
      // xdg_toplevel.move): KWin and others then snap, tile, maximize at the
      // top edge and restore a dragged maximized window, as for any window.
      if (windowHandle() && windowHandle()->startSystemMove()) {
        event->accept();
        return;
      }
      // Fallback for a window manager without a native move.
      if (!isMaximized()) {
        manualMoving_ = true;
        manualMoveOffset_ = titleMovePressPos_ - this->pos();
        grabMouse();
      }
    }
    event->accept();
    return;
  }
  if (manualMoving_) {
    if (event->buttons() & Qt::LeftButton) {
      move(event->globalPosition().toPoint() - manualMoveOffset_);
      event->accept();
      return;
    }
    manualMoving_ = false;
    releaseMouse();
  }
  if (resizing_) {
    handleManualResize(event->globalPosition().toPoint());
    event->accept();
    return;
  }
  if (!property("daliniraDragCaptureShell").toBool() &&
      !dalinira::desktop_tabs::TabDragController::instance().isActive()) {
    updateCursorShape(event->position().toPoint());
  } else {
    if (hasOverrideCursor_) {
      QGuiApplication::restoreOverrideCursor();
      hasOverrideCursor_ = false;
    }
    unsetCursor();
  }
  QMainWindow::mouseMoveEvent(event);
}

void BrowserWindow::mouseReleaseEvent(QMouseEvent *event) {
  titleMovePending_ = false;
  if (manualMoving_) {
    manualMoving_ = false;
    releaseMouse();
    event->accept();
    return;
  }
  if (resizing_) {
    resizing_ = false;
    resizeEdges_ = {};
    releaseMouse();
    event->accept();
    return;
  }
  if (hasOverrideCursor_) {
    QGuiApplication::restoreOverrideCursor();
    hasOverrideCursor_ = false;
  }
  unsetCursor();
  QMainWindow::mouseReleaseEvent(event);
}

QIcon BrowserWindow::tabIconForRecord(const BrowserTabInfo &info) const {
  if (info.isInternal && !info.icon.isNull()) {
    return info.icon;
  }
  const bool isNewTab = isNewTabUrl(info.url) || info.url.isEmpty();
  if (isNewTab) {
    return BrowserIcons::appIcon();
  }
  if (!info.icon.isNull()) {
    return info.icon;
  }
  return BrowserIcons::appIcon();
}

QUrl BrowserWindow::tabActionUrl(int index) const {
  if (index < 0 || index >= tabs_.size()) return {};
  if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(tabs_[index].engineView.data()))
    return gecko->documentUrl();
  return tabs_[index].url;
}

void BrowserWindow::updateBookmarkButtonState() {
  if (!bookmarkBtn_) return;
  bookmarkBtn_->setEnabled(!isActiveTabTor());
  if (isActiveTabTor()) return;
  QUrl url = (tabStrip_->currentIndex() >= 0 && tabStrip_->currentIndex() < tabs_.size() ? tabs_[tabStrip_->currentIndex()].url : QUrl{});
  // A pending address-bar intent is not the live Gecko document. A refused
  // or delayed navigation must not bookmark that uncommitted target.
  if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(currentEngineView())) url = gecko->documentUrl();
  const bool bookmarked = services_.profileService && !isNewTabUrl(url) && services_.profileService->isBookmarked(url);
  // The toolbar follows the application theme (BookmarkVisuals::icon is the
  // fixed dark-popup palette, washed out on the light toolbar).
  bookmarkBtn_->setIcon(BrowserIcons::icon(bookmarked ? BrowserIcon::BookmarkEdit : BrowserIcon::BookmarkAdd));
  bookmarkBtn_->setToolTip(bookmarked
      ? I18n::text(QStringLiteral("library.edit_bookmark"))
      : I18n::text(QStringLiteral("toolbar.bookmark_add")));
}

// uBlock Origin update notices from the Gecko host. A new version is never
// installed silently (an AMO update once left every page load hanging): the
// active window offers it once per version under the uBlock Origin button,
// and "Later" is remembered for that version.
void BrowserWindow::connectExtensionUpdateNotices() {
  auto *backend = qobject_cast<dalinira::engine::GeckoBackend *>(
      dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
  auto *session = backend ? backend->session() : nullptr;
  if (!session) return;
  const QPointer<dalinira::engine::GeckoSession> guarded(session);
  connect(session, &dalinira::engine::GeckoSession::ublockOriginActiveChanged, this, [this](bool) {
    for (auto *page : findChildren<SettingsPage *>()) page->refreshPreferences();
  });
  connect(session, &dalinira::engine::GeckoSession::extensionsChanged, this, [this](const QJsonArray &) {
    for (auto *page : findChildren<SettingsPage *>()) page->refreshPreferences();
  });
  connect(session, &dalinira::engine::GeckoSession::eventReceived, this, [this](const QJsonObject &event) {
    if (event.value(QStringLiteral("type")).toString() == QLatin1String("focus")
        && event.value(QStringLiteral("active")).toBool()) {
      dismissTranslateBubble();
      dismissSiteControlsBubble();
    }
  });
  connect(session, &dalinira::engine::GeckoSession::ublockOriginUpdate, this,
          [this, guarded](const QString &state, const QString &current, const QString &available, const QString &error) {
    if (state == QLatin1String("available")) {
      lastAvailableUboVersion_ = available;
    } else if (state == QLatin1String("installed")) {
      lastAvailableUboVersion_.clear();
    }
    for (auto *page : findChildren<SettingsPage *>()) page->refreshPreferences();
    // One window answers: the active one, else the first visible browser window.
    QWidget *active = QApplication::activeWindow();
    if (qobject_cast<BrowserWindow *>(active) ? active != this : !isVisible()) return;
    if (!qobject_cast<BrowserWindow *>(active)) {
      for (QWidget *widget : QApplication::topLevelWidgets())
        if (qobject_cast<BrowserWindow *>(widget) && widget->isVisible()) {
          if (widget != this) return;
          break;
        }
    }
    QWidget *anchor = extensionActionButton_ && extensionActionButton_->isVisible()
                          ? static_cast<QWidget *>(extensionActionButton_) : mainMenuBtn_;
    const QString name = QStringLiteral("uBlock Origin");
    const QPoint below = anchor ? anchor->mapToGlobal(QPoint(0, anchor->height())) : QCursor::pos();
    if (state == QLatin1String("available")) {
      static QString shownFor;
      const QString dismissedKey = QStringLiteral("extensions/uBlockOrigin/updateLater");
      if (available.isEmpty() || shownFor == available || QSettings().value(dismissedKey).toString() == available) return;
      shownFor = available;
      auto *menu = new QMenu(this);
      menu->setAttribute(Qt::WA_DeleteOnClose);
      QAction *title = menu->addAction(I18n::text(QStringLiteral("extensions.update.available"))
                                           .arg(name, available, current));
      title->setEnabled(false);
      menu->addSeparator();
      connect(menu->addAction(I18n::text(QStringLiteral("extensions.update.install_now"))), &QAction::triggered, this,
              [guarded] { if (guarded) guarded->installUBlockOriginUpdate(); });
      connect(menu->addAction(I18n::text(QStringLiteral("extensions.update.later"))), &QAction::triggered, this,
              [dismissedKey, available] { QSettings().setValue(dismissedKey, available); });
      menu->popup(below);
    } else if (state == QLatin1String("installed")) {
      QToolTip::showText(below, I18n::text(QStringLiteral("extensions.update.installed")).arg(name, current), anchor);
    } else if (state == QLatin1String("failed")) {
      QToolTip::showText(below, I18n::text(QStringLiteral("extensions.update.failed")).arg(name, error), anchor);
    }
  });
}

void BrowserWindow::updateExtensionAction() {
  if (!extensionActionButton_) return;
  if (isActiveTabTor()) {
    extensionActionButton_->hide();
    return;
  }
  auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(currentEngineView());
  QJsonObject action;
  if (gecko) {
    action = gecko->extensionAction();
    // A Gecko page that reported the action decides: visible is remembered,
    // an explicit hidden action (uBO disabled or removed) forgets it. An
    // empty action (page not reported yet) keeps the remembered one.
    if (action.value(QStringLiteral("visible")).toBool()) lastExtensionAction_ = action;
    else if (!action.isEmpty()) lastExtensionAction_ = {};
  } else if (!lastExtensionAction_.isEmpty()) {
    // DaliNira's own page (Lang Password, settings, ...): keep the button
    // where it was, like Firefox does, without the page's badge. The popup
    // belongs to a web page, so it is not offered here.
    action = lastExtensionAction_;
    action.remove(QStringLiteral("badge"));
    action.insert(QStringLiteral("enabled"), false);
  }
  const bool visible = action.value(QStringLiteral("visible")).toBool();
  extensionActionButton_->setVisible(visible);
  if (!visible) return;

  const QString title = action.value(QStringLiteral("title")).toString();
  const QString badge = action.value(QStringLiteral("badge")).toString();
  extensionActionButton_->setToolTip(QStringLiteral("<qt>") + title.toHtmlEscaped() + QStringLiteral("</qt>"));
  extensionActionButton_->setAccessibleName(title);
  extensionActionButton_->setEnabled(action.value(QStringLiteral("enabled")).toBool());
  QByteArray png = QByteArray::fromBase64(action.value(QStringLiteral("icon")).toString().toLatin1());
  QBuffer buffer(&png);
  buffer.open(QIODevice::ReadOnly);
  QImageReader reader(&buffer, "png");
  const QSize size = reader.size();
  const QImage icon = size.isValid() && size.width() <= 128 && size.height() <= 128 ? reader.read() : QImage{};
  // The first icon is the extension's tab icon; later per-site variants
  // (uBO's grey "off" icon) only change the toolbar button.
  if (!icon.isNull() && extensionTabIcon_.isNull()) {
    extensionTabIcon_ = QIcon(QPixmap::fromImage(icon));
    // Extension pages already open (a restored dashboard) get the icon now.
    for (int i = 0; i < tabs_.size(); ++i)
      if (tabs_[i].url.scheme() == QLatin1String("moz-extension"))
        applyTabFavicon(i, tabs_[i].engineView.data(), QIcon(), false);
  }
  const QSize iconSize = extensionActionButton_->iconSize();
  QPixmap pixmap(iconSize);
  pixmap.fill(Qt::transparent);
  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setRenderHint(QPainter::SmoothPixmapTransform);
  if (!icon.isNull()) {
    painter.drawImage(pixmap.rect(), icon);
  } else {
    painter.setPen(extensionActionButton_->palette().color(QPalette::ButtonText));
    painter.drawText(pixmap.rect(), Qt::AlignCenter, QStringLiteral("uBO"));
  }
  if (!badge.isEmpty()) {
    const auto color = [&](const char *name) {
      const auto values = action.value(QString::fromLatin1(name)).toArray();
      return QColor(values.at(0).toInt(), values.at(1).toInt(), values.at(2).toInt(), values.at(3).toInt());
    };
    auto font = painter.font();
    font.setPixelSize(8);
    painter.setFont(font);
    const int width = qMin(iconSize.width(), painter.fontMetrics().horizontalAdvance(badge) + 4);
    const QRect badgeRect(iconSize.width() - width, iconSize.height() - 10, width, 10);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color("background"));
    painter.drawRoundedRect(badgeRect, 2, 2);
    painter.setPen(color("foreground"));
    painter.drawText(badgeRect, Qt::AlignCenter, badge);
  }
  painter.end();
  extensionActionButton_->setIcon(QIcon(pixmap));
}

void BrowserWindow::toggleCurrentBookmark() {
  if (isActiveTabTor() || !services_.profileService) return;
  QUrl url = (tabStrip_->currentIndex() >= 0 && tabStrip_->currentIndex() < tabs_.size() ? tabs_[tabStrip_->currentIndex()].url : QUrl{});
  // A pending address-bar intent is not the live Gecko document. A refused
  // or delayed navigation must not bookmark that uncommitted target.
  if (auto *gecko = qobject_cast<dalinira::engine::GeckoEngineView *>(currentEngineView())) url = gecko->documentUrl();
  if (!url.isValid() || isNewTabUrl(url)) return;

  const int curIdx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  QIcon currentIcon;
  if (curIdx >= 0 && curIdx < tabs_.size() && !tabs_[curIdx].icon.isNull()) {
    currentIcon = tabs_[curIdx].icon;
  } else if (currentEngineView() && !currentEngineView()->icon().isNull()) {
    currentIcon = currentEngineView()->icon();
  }
  if (!currentIcon.isNull()) {
    cacheNewTabFavicon(services_.profileService, url, currentIcon);
  }

  editBookmark(url, curIdx >= 0 && curIdx < tabs_.size() ? tabs_[curIdx].title : url.host());
}

void BrowserWindow::showBookmarksLibrary() {
  if (!services_.profileService) return;
  if (!bookmarksLibrary_) {
    bookmarksLibrary_ = new BookmarksLibrary(services_.profileService, this, services_.mediaDownload);
    connect(bookmarksLibrary_, &BookmarksLibrary::faviconRequested, this, [this](const QUrl &url) {
      QPointer<BookmarksLibrary> library = bookmarksLibrary_;
      requestBookmarkFavicon(url, [library, url](const QIcon &icon) { if (library && !icon.isNull()) library->updateFavicon(url, icon); });
    });
    connect(bookmarksLibrary_, &BookmarksLibrary::openUrlRequested, this, [this](const QUrl &url) { openBookmarkUrl(url, true); });
  }
  bookmarksLibrary_->show(); bookmarksLibrary_->raise(); bookmarksLibrary_->activateWindow();
}

void BrowserWindow::editBookmark(const QUrl &url, const QString &title) {
  if (services_.profileService) openBookmarkEditor(services_.profileService, url, title, QStringLiteral("toolbar"), this);
}

// The sidebar lists the saved bookmarks itself (Toolbar, Menu, Other with their
// folders); it does not depend on the bookmarks bar being visible.
void BrowserWindow::refreshSidePanelBookmarks() {
  if (!sidePanel_ || !services_.profileService) return;
  using dalinira::layout::SidePanelBookmarkNode;
  const auto folders = services_.profileService->bookmarkFolders();
  const auto items = services_.profileService->bookmarkItems();
  std::function<SidePanelBookmarkNode(const QString &)> build = [&](const QString &folder) {
    SidePanelBookmarkNode node;
    node.folder = folder;
    node.title = folder.contains('/') ? folder.section('/', -1) : BrowserProfileService::bookmarkFolderLabel(folder);
    node.icon = BookmarkVisuals::folderIcon(folder.section('/', 0, 0));
    if (folder.contains('/')) node.icon = BookmarkVisuals::icon(BrowserIcon::Folder);
    for (const auto &path : folders)
      if (path.startsWith(folder + '/') && path.count('/') == folder.count('/') + 1) node.children.push_back(build(path));
    for (const auto &item : items) {
      if (item.folder != folder) continue;
      SidePanelBookmarkNode page;
      page.title = item.title.isEmpty() ? item.url.toDisplayString() : item.title;
      page.url = item.url;
      page.icon = BookmarkVisuals::favicon(services_.profileService, item.url);
      node.children.push_back(page);
      QPointer<dalinira::layout::BrowserSidePanel> guard(sidePanel_);
      requestBookmarkFavicon(item.url, [guard, url = item.url](const QIcon &icon) {
        if (guard && !icon.isNull()) guard->setBookmarkIcon(url, icon);
      });
    }
    return node;
  };
  QVector<SidePanelBookmarkNode> roots;
  for (const auto &root : BrowserProfileService::bookmarkRoots()) {
    auto node = build(root);
    // Keep empty Menu/Other out of the way; the Toolbar root is always shown once any bookmark exists.
    if (!node.children.isEmpty()) roots.push_back(node);
  }
  sidePanel_->setBookmarks(roots);
}

void BrowserWindow::renderBookmarks() {
  using Metrics = dalinira::ui::BrowserChromeMetrics;
  if (!bookmarkBar_ || !services_.profileService) return;
  updateSidePanelTabs();
  refreshSidePanelBookmarks();
  updateBookmarkButtonState();
  if (bookmarkReorder_) bookmarkReorder_->clearItems();
  // QToolBar::clear() only detaches the widget actions: every previous button
  // would stay alive, hidden and parentless, until the window closes. Delete
  // them, deferred: a rebuild can run from a click handler of one of them
  // (the shortcut remove button).
  const QList<QAction *> previousActions = bookmarkBar_->actions();
  bookmarkBar_->clear();
  for (QAction *action : previousActions)
    if (action->parent() == bookmarkBar_) action->deleteLater();

  // 1. Far-left Tab Group button ("Yeni sekme grubu oluştur")
  appsBtn_ = new QToolButton(bookmarkBar_);
  appsBtn_->setObjectName(QStringLiteral("appsButton"));
  appsBtn_->setIcon(BrowserIcons::icon(BrowserIcon::Grid));
  appsBtn_->setToolTip(I18n::text(QStringLiteral("toolbar.new_tab_group")));
  appsBtn_->setFixedSize(28, Metrics::bookmarkButtonHeight);
  appsBtn_->setIconSize(QSize(Metrics::bookmarkIconSize,
                              Metrics::bookmarkIconSize));
  appsBtn_->setAutoRaise(true);
  const bool showTabGroups = QSettings().value(QStringLiteral("browser/showTabGroupsOnBookmarkBar"), true).toBool();
  appsBtn_->setVisible(showTabGroups);
  appsBtn_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(appsBtn_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
    showBookmarkContextMenu(QUrl(), QString(), appsBtn_->mapToGlobal(pos));
  });
  connect(appsBtn_, &QToolButton::clicked, this, &BrowserWindow::toggleTabGroupLauncher);
  bookmarkBar_->addWidget(appsBtn_);

  const auto folders = services_.profileService->bookmarkFolders();
  for (const auto &folder : folders) {
    if (!folder.startsWith(QStringLiteral("toolbar/")) || folder.count('/') != 1) continue;
    auto *button = new QToolButton(bookmarkBar_);
    button->setObjectName(QStringLiteral("bookmarkFolderButton"));
    button->setText(folder.section('/', -1));
    button->setIcon(BookmarkVisuals::icon(BrowserIcon::Folder));
    button->setProperty("bookmarkFolder", folder);
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setPopupMode(QToolButton::InstantPopup);
    auto *menu = new QMenu(button);
    populateBookmarkFolderMenu(menu, folder);
    button->setMenu(menu);
    bookmarkBar_->addWidget(button);
  }
  for (const auto &bookmark : services_.profileService->bookmarkItems()) {
    if (bookmark.folder != QLatin1String("toolbar")) continue;
    auto *button = new QToolButton(bookmarkBar_);
    button->setObjectName(QStringLiteral("bookmarkItemButton"));
    button->setText(bookmark.title);
    button->setToolTip(bookmark.url.toDisplayString());
    button->setIcon(BookmarkVisuals::favicon(services_.profileService, bookmark.url));
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    button->setProperty("dalinira-bookmark-url", bookmark.url);
    button->installEventFilter(this);
    button->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(button, &QWidget::customContextMenuRequested, this, [this, button, bookmark](const QPoint &pos) {
      showBookmarkContextMenu(bookmark.url, bookmark.title, button->mapToGlobal(pos));
    });
    connect(button, &QToolButton::clicked, this, [this, url = bookmark.url] {
      openBookmarkUrl(url, QGuiApplication::keyboardModifiers() & (Qt::ControlModifier | Qt::MetaModifier));
    });
    bookmarkBar_->addWidget(button);
    if (bookmarkReorder_) bookmarkReorder_->addItem(button, button, bookmark.url);
    QPointer<QToolButton> guard(button);
    requestBookmarkFavicon(bookmark.url, [guard](const QIcon &icon) { if (guard && !icon.isNull()) guard->setIcon(icon); });
  }
}

void BrowserWindow::populateBookmarkFolderMenu(QMenu *menu, const QString &folder) {
  BookmarkVisuals::menu(menu);
  if (!services_.profileService) return;
  const auto folders = services_.profileService->bookmarkFolders();
  for (const auto &path : folders) {
    if (!path.startsWith(folder + '/') || path.count('/') != folder.count('/') + 1) continue;
    auto *child = menu->addMenu(BookmarkVisuals::icon(BrowserIcon::Folder), path.section('/', -1));
    child->setProperty("bookmarkFolder", path);
    populateBookmarkFolderMenu(child, path);
  }
  for (const auto &item : services_.profileService->bookmarkItems()) {
    if (item.folder != folder) continue;
    auto *action = menu->addAction(BookmarkVisuals::favicon(services_.profileService, item.url), item.title);
    action->setProperty("dalinira-bookmark-url", item.url);
    action->setToolTip(item.url.toDisplayString());
    connect(action, &QAction::triggered, this, [this, url = item.url] {
      openBookmarkUrl(url, QGuiApplication::keyboardModifiers() & (Qt::ControlModifier | Qt::MetaModifier));
    });
    QPointer<QAction> guard(action);
    requestBookmarkFavicon(item.url, [guard](const QIcon &icon) { if (guard && !icon.isNull()) guard->setIcon(icon); });
  }
  menu->addSeparator();
  const auto descendants = services_.profileService->bookmarkItems();
  const bool hasPages = std::any_of(descendants.begin(), descendants.end(), [&](const auto &item) { return item.folder == folder || item.folder.startsWith(folder + '/'); });
  if (hasPages) connect(menu->addAction(BookmarkVisuals::icon(BrowserIcon::NewTab), I18n::text(QStringLiteral("bookmark.open_all_new_tabs"))), &QAction::triggered, this, [this, folder] {
    for (const auto &item : services_.profileService->bookmarkItems())
      if (item.folder == folder || item.folder.startsWith(folder + '/')) addNewTab(item.url);
  });
  connect(menu->addAction(BookmarkVisuals::icon(BrowserIcon::BookmarkAdd), I18n::text(QStringLiteral("library.new_bookmark"))), &QAction::triggered, this, [this, folder] {
    openBookmarkEditor(services_.profileService, {}, {}, folder, this);
  });
  connect(menu->addAction(BookmarkVisuals::icon(BrowserIcon::BookmarksLibrary), I18n::text(QStringLiteral("library.title"))), &QAction::triggered, this, [this, folder] {
    showBookmarksLibrary(); bookmarksLibrary_->selectSection(QStringLiteral("folder:") + folder);
  });

}

void BrowserWindow::populateBookmarkLocationsMenu(QMenu *menu) {
  BookmarkVisuals::menu(menu);
  for (const auto &root : BrowserProfileService::bookmarkRoots()) {
    auto *child = menu->addMenu(BookmarkVisuals::folderIcon(root), BrowserProfileService::bookmarkFolderLabel(root));
    child->setProperty("bookmarkFolder", root);
    populateBookmarkFolderMenu(child, root);
  }
  menu->addSeparator();
  auto *recent = menu->addMenu(BookmarkVisuals::icon(BrowserIcon::Clock), I18n::text(QStringLiteral("library.recent")));
  auto items = services_.profileService ? services_.profileService->bookmarkItems() : QList<BrowserProfileService::BookmarkItem>{};
  std::stable_sort(items.begin(), items.end(), [](const auto &a, const auto &b) { return a.dateAdded > b.dateAdded; });
  for (int i = 0; i < qMin(10, int(items.size())); ++i) {
    const auto item = items[i];
    auto *action = recent->addAction(BookmarkVisuals::favicon(services_.profileService, item.url), item.title);
    action->setProperty("dalinira-bookmark-url", item.url);
    connect(action, &QAction::triggered, this, [this, url = item.url] { openBookmarkUrl(url, false); });
  }
  connect(recent->addAction(BookmarkVisuals::icon(BrowserIcon::BookmarksLibrary), I18n::text(QStringLiteral("library.title"))), &QAction::triggered, this, [this] {
    showBookmarksLibrary(); if (bookmarksLibrary_) bookmarksLibrary_->selectSection(QStringLiteral("recent"));
  });
  auto *library = menu->addAction(BookmarkVisuals::icon(BrowserIcon::BookmarksLibrary), I18n::text(QStringLiteral("menu.bookmarks_manager")));
  addShortcutHint(library, QStringLiteral("bookmarks.manager"));
  connect(library, &QAction::triggered, this, &BrowserWindow::showBookmarksLibrary);
}

QIcon BrowserWindow::bookmarkFavicon(const QUrl &url) const {
  if (services_.profileService) {
    const QIcon cached = cachedNewTabFavicon(services_.profileService, url);
    if (!cached.isNull()) return cached;
  }
  for (const auto &tab : tabs_) {
    // Borrow only a favicon the tab's own page delivered. Any other tab icon
    // is a placeholder (the DaliNira icon a tab opens with, the generic site
    // tile, an internal page's icon) and must never become a site's favicon.
    if (!tab.pageIconReported || tab.isInternal) continue;
    if (!tab.icon.isNull() && !tab.url.isEmpty()) {
      if (tab.url.host().compare(url.host(), Qt::CaseInsensitive) == 0 ||
          dalinira::core::frequent_sites::frequentSiteKey(tab.url) == dalinira::core::frequent_sites::frequentSiteKey(url)) {
        if (services_.profileService) {
          cacheNewTabFavicon(services_.profileService, url, tab.icon);
        }
        return tab.icon;
      }
    }
  }
  return platformIconForBookmark(url, services_.profileService);
}

void BrowserWindow::updateBookmarkIconsForUrl(const QUrl &url, const QIcon &icon) {
  if (bookmarksLibrary_) bookmarksLibrary_->updateFavicon(url, icon);
  if (sidePanel_) sidePanel_->setBookmarkIcon(url, icon);
  if (!bookmarkBar_ || icon.isNull() || !url.isValid()) return;
  const QString targetHost = url.host().toLower();
  QString cleanTarget = targetHost;
  if (cleanTarget.startsWith(QLatin1String("www."))) cleanTarget = cleanTarget.mid(4);

  const auto buttons = bookmarkBar_->findChildren<QToolButton*>();
  for (QToolButton *btn : buttons) {
    const QVariant var = btn->property("dalinira-bookmark-url");
    if (!var.isValid()) continue;
    const QUrl bmUrl = var.toUrl();
    const QString bmHost = bmUrl.host().toLower();
    QString cleanBm = bmHost;
    if (cleanBm.startsWith(QLatin1String("www."))) cleanBm = cleanBm.mid(4);
    if (cleanTarget == cleanBm || targetHost == bmHost) {
      btn->setIcon(icon);
    }
  }

  const auto actions = bookmarkBar_->findChildren<QAction*>();
  for (QAction *act : actions) {
    const QVariant var = act->property("dalinira-bookmark-url");
    if (!var.isValid()) continue;
    const QUrl bmUrl = var.toUrl();
    const QString bmHost = bmUrl.host().toLower();
    QString cleanBm = bmHost;
    if (cleanBm.startsWith(QLatin1String("www."))) cleanBm = cleanBm.mid(4);
    if (cleanTarget == cleanBm || targetHost == bmHost) {
      act->setIcon(icon);
    }
  }
}

void BrowserWindow::requestBookmarkFavicon(const QUrl &url, std::function<void(const QIcon &)> callback) {
  if (!url.isValid() || isNewTabUrl(url)) return;

  if (services_.profileService) {
    const QIcon cached = cachedNewTabFavicon(services_.profileService, url);
    if (!cached.isNull()) {
      if (callback) callback(cached);
      return;
    }
  }

  for (const auto &tab : tabs_) {
    if (!tab.icon.isNull() && !tab.url.isEmpty() &&
        (tab.url.host().compare(url.host(), Qt::CaseInsensitive) == 0 ||
         dalinira::core::frequent_sites::frequentSiteKey(tab.url) == dalinira::core::frequent_sites::frequentSiteKey(url))) {
      if (services_.profileService) {
        cacheNewTabFavicon(services_.profileService, url, tab.icon);
      }
      if (callback) callback(tab.icon);
      return;
    }
  }

  fetchFaviconFromNetwork(url, callback);
}

void BrowserWindow::fetchFaviconFromNetwork(const QUrl &url, std::function<void(const QIcon &)> callback) {
  if (!url.isValid() || (url.scheme() != QLatin1String("http") && url.scheme() != QLatin1String("https"))) return;
  const QString host = url.host().toLower();
  if (host.isEmpty()) return;

  auto attempts = property("dalinira-bookmark-favicon-attempts").toMap();
  const qint64 now = QDateTime::currentMSecsSinceEpoch();
  if (attempts.contains(host) && now - attempts.value(host).toLongLong() < 60000) return;
  attempts.insert(host, now);
  setProperty("dalinira-bookmark-favicon-attempts", attempts);

  QUrl target;
  target.setScheme(url.scheme().isEmpty() ? QStringLiteral("https") : url.scheme());
  target.setHost(host);
  target.setPort(url.port());
  target.setPath(QStringLiteral("/favicon.ico"));

  auto *network = new QNetworkAccessManager(this);
  dalinira::network::applyProxyPolicy(network);
  QNetworkRequest request(target);
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
  request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
  request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
  request.setTransferTimeout(5000);

  auto *reply = network->get(request);
  constexpr qint64 maxBytes = 2 * 1024 * 1024;
  connect(reply, &QNetworkReply::readyRead, reply, [reply] {
    if (reply->bytesAvailable() > maxBytes) reply->abort();
  });
  connect(reply, &QNetworkReply::finished, this, [this, reply, network, url, callback = std::move(callback)] {
    if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() <= maxBytes) {
      const QByteArray bytes = reply->readAll();
      QImage image;
      if (!image.loadFromData(bytes)) {
        QBuffer buffer;
        QByteArray copy = bytes;
        buffer.setData(copy);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        image = reader.read();
      }
      if (!image.isNull() && image.width() <= 1024 && image.height() <= 1024) {
        const QIcon icon(QPixmap::fromImage(image));
        if (services_.profileService) {
          cacheNewTabFavicon(services_.profileService, url, icon);
        }
        if (callback) callback(icon);
        updateBookmarkIconsForUrl(url, icon);
      }
    }
    reply->deleteLater();
    network->deleteLater();
  });
}

bool BrowserWindow::isCurrentTabNewTab() const {
  if (tabs_.isEmpty()) return false;
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx < 0 || idx >= tabs_.size()) return false;
  const auto &info = tabs_[idx];
  if (info.isInternal) return false;

  // If the target or pending tab URL is set and is NOT a new tab URL, it cannot be a new tab.
  if (!info.url.isEmpty() && !isNewTabUrl(info.url)) {
    return false;
  }

  return isNewTabUrl(info.url);
}

void BrowserWindow::updateBookmarkBarVisibility() {
  // Called whenever the active tab may have become (or left) the New Tab page.
  updateSidePanelAutoHide();
  applyBookmarkBarPresentation();
}

void BrowserWindow::applyBookmarkBarPresentation() {
  if (!bookmarkBarController_) return;
  // Classic defaults to New Tab only; side layouts default to hidden.
  // An explicit preference takes precedence in every layout. New Tab only
  // is shown ONLY while the active tab is the
  // DaliNira New Tab page, hidden on every website, search results page,
  // internal non-New-Tab page and local page. Fullscreen never shows it.
  // A web app window never shows the bookmarks bar.
  const auto mode = webApp_ ? dalinira::layout::BookmarkBarMode::Never
                            : dalinira::layout::currentBookmarkBarMode(currentLayoutMode());
  bookmarkBarController_->update(mode, isCurrentTabNewTab(), isWebFullScreen_);
}

void BrowserWindow::applyBookmarkBarModeToAllWindows() {
  const auto options = dalinira::layout::currentFloatingBookmarkBarOptions();
  for (QWidget *widget : QApplication::topLevelWidgets()) {
    auto *window = qobject_cast<BrowserWindow *>(widget);
    if (!window) continue;
    if (window->bookmarkBarController_) window->bookmarkBarController_->setFloatingOptions(options);
    window->applyBookmarkBarPresentation();
    // Open Settings pages show the same choice (the bookmarks shortcut too).
    const auto settingsPages = window->findChildren<SettingsPage *>();
    for (SettingsPage *page : settingsPages) page->syncBookmarkBarControls();
  }
}

bool BrowserWindow::focusBookmarkBar() {
  return bookmarkBarController_ && bookmarkBarController_->focusFromKeyboard();
}

void BrowserWindow::toggleBookmarkBar() {
  using dalinira::layout::BookmarkBarMode;
  // Hide, then bring back the mode it was hidden from (New Tab only after a
  // restart): one preference, no second stored value.
  static BookmarkBarMode lastShownMode = BookmarkBarMode::NewTabOnly;
  const BookmarkBarMode current = dalinira::layout::currentBookmarkBarMode(currentLayoutMode());
  if (current != BookmarkBarMode::Never) lastShownMode = current;
  dalinira::layout::setPersistedBookmarkBarMode(current == BookmarkBarMode::Never ? lastShownMode : BookmarkBarMode::Never);
  applyBookmarkBarModeToAllWindows();
}


// Menus extracted to browser_window_menus.cpp


QString BrowserWindow::currentSearchEngine() const {
  if (services_.profileService) {
    return services_.profileService->searchEngine();
  }
  return QSettings().value(QStringLiteral("browser/searchEngine"), QStringLiteral("DuckDuckGo")).toString();
}

void BrowserWindow::setSearchEngine(const QString &engine) {
  if (services_.profileService) {
    services_.profileService->setSearchEngine(engine);
    updateSearchEngineIcon();
  } else {
    QSettings().setValue(QStringLiteral("browser/searchEngine"), engine);
    updateSearchEngineIcon();
  }
}

void BrowserWindow::updateSearchEngineIcon() {
  const QString engine = currentSearchEngine();
  if (omnibox_) omnibox_->setPlaceholderText(searchEnginePlaceholder(engine));
  updateOmniboxLeadingIcon();
}

namespace {
// The address bar's site button describes web pages and local files.
bool showsSiteControls(const BrowserTabInfo &tab) {
  const QString scheme = tab.url.scheme();
  return !tab.isInternal && !isNewTabUrl(tab.url) && !tab.url.isEmpty() &&
         (scheme == QLatin1String("http") || scheme == QLatin1String("https") || scheme == QLatin1String("file"));
}

SiteControlsBubble::SiteDataSupport siteDataSupportFor(const BrowserTabInfo &tab, bool incognito) {
  using Support = SiteControlsBubble::SiteDataSupport;
  if (tab.url.scheme() != QLatin1String("http") && tab.url.scheme() != QLatin1String("https")) return Support::Unavailable;
  // The Gecko host clears a site's cookies and stored data (clear_site_data,
  // the "Forget on close" path) in the normal profile only.
  if (!tab.engineView || incognito) return Support::Unavailable;
  auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
      dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
  return gecko && gecko->session() && gecko->session()->supportsPrivacyControls() ? Support::ClearOnly
                                                                                   : Support::Unavailable;
}
}  // namespace

QIcon BrowserWindow::searchEngineIconFor(const QString &engineName) {
  if (services_.profileService) {
    for (const auto &custom : services_.profileService->customSearchEngines()) {
      if (custom.name == engineName) {
        const QUrl origin = searchEngineOriginUrl(custom.urlTemplate);
        if (origin.isValid()) {
          const QIcon cached = cachedNewTabFavicon(services_.profileService, origin);
          if (!cached.isNull()) return cached;
          const QIcon preset = platformPresetFavicon(origin);
          if (!preset.isNull()) return preset;
          if (QGuiApplication::platformName() != QLatin1String("offscreen")) {
            requestSearchEngineFavicon(services_.profileService, origin, this, [this] {
              updateSearchEngineIcon();
            });
          }
        }
        return BrowserIcons::icon(BrowserIcon::Search);
      }
    }
  }
  return BrowserIcons::searchEngineIcon(engineName);
}

void BrowserWindow::updateOmniboxLeadingIcon() {
  if (!searchEngineAction_ || !omnibox_) return;
  const auto searchIcon = [this](const QString &engineName) { return searchEngineIconFor(engineName); };
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx < 0 || idx >= tabs_.size()) {
    const QString engineName = currentSearchEngine();
    searchEngineAction_->setIcon(searchIcon(engineName));
    searchEngineAction_->setToolTip(I18n::text(QStringLiteral("toolbar.search_engine")).arg(engineName));
    return;
  }

  const auto &tab = tabs_.at(idx);
  if (!showsSiteControls(tab)) {
    const QString engineName = currentSearchEngine();
    searchEngineAction_->setIcon(searchIcon(engineName));
    searchEngineAction_->setToolTip(I18n::text(QStringLiteral("toolbar.search_engine")).arg(engineName));
    return;
  }

  const QString host = tab.url.host().isEmpty() ? tab.url.toString() : tab.url.host();

  if (tab.activeCamera && tab.activeMicrophone) {
    searchEngineAction_->setIcon(BrowserIcons::combinedMediaCaptureIcon());
    searchEngineAction_->setToolTip(I18n::text(QStringLiteral("toolbar.camera_mic_in_use")).arg(host));
  } else if (tab.activeCamera) {
    searchEngineAction_->setIcon(BrowserIcons::icon(BrowserIcon::Camera));
    searchEngineAction_->setToolTip(I18n::text(QStringLiteral("toolbar.camera_in_use")).arg(host));
  } else if (tab.activeMicrophone) {
    searchEngineAction_->setIcon(BrowserIcons::icon(BrowserIcon::Microphone));
    searchEngineAction_->setToolTip(I18n::text(QStringLiteral("toolbar.mic_in_use")).arg(host));
  } else if (tab.url.scheme() == QLatin1String("http")) {
    searchEngineAction_->setIcon(BrowserIcons::icon(BrowserIcon::InsecureContent));
    searchEngineAction_->setToolTip(I18n::text(QStringLiteral("toolbar.insecure_connection")).arg(host));
  } else {
    searchEngineAction_->setIcon(BrowserIcons::icon(BrowserIcon::Tune));
    searchEngineAction_->setToolTip(I18n::text(QStringLiteral("toolbar.site_info")).arg(host));
  }
}

void BrowserWindow::toggleSiteControlsBubble() {
  if (isActiveTabTor()) return;
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx < 0 || idx >= tabs_.size()) return;
  const auto &tab = tabs_.at(idx);
  if (!showsSiteControls(tab)) {
    showSettings(SettingsPage::Category::Search);
    return;
  }

  if (siteControlsBubble_ && siteControlsBubble_->isVisible()) {
    dismissSiteControlsBubble();
    return;
  }

  if (!siteControlsBubble_) {
    siteControlsBubble_ = new SiteControlsBubble(this);
    siteControlsBubble_->setProfileService(services_.profileService);
    connect(siteControlsBubble_, &SiteControlsBubble::permissionsResetRequested, this,
            &BrowserWindow::clearAllTabSessionPermissionsForOrigin);
    connect(siteControlsBubble_, &SiteControlsBubble::permissionRuleChanged, this,
            [this](const QString &key, const QString &origin, int choice) {
      if (choice != 0) {
        const int cIdx = tabStrip_ ? tabStrip_->currentIndex() : -1;
        if (cIdx != -1) {
          tabSessionGrants_.remove(TabSessionPermissionKey{tabs_[cIdx].id, origin, key});
        }
      }
    });
    connect(siteControlsBubble_, &SiteControlsBubble::siteDataClearRequested, this, [this](const QString &host) {
      // Offered (ClearOnly) for a Gecko page of a normal window only.
      const int cIdx = tabStrip_ ? tabStrip_->currentIndex() : -1;
      if (cIdx < 0 || cIdx >= tabs_.size() || !showsSiteControls(tabs_[cIdx]) ||
          siteDataSupportFor(tabs_[cIdx], isIncognito()) != SiteControlsBubble::SiteDataSupport::ClearOnly ||
          tabs_[cIdx].url.host().toLower() != host)
        return;
      if (auto *backend = dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko))
        backend->clearSiteData(host);
    });
  }

  const QString canon = BrowserProfileService::canonicalOrigin(tab.url);
  const uint64_t currentId = tab.id;
  siteControlsBubble_->setPermissionsSupported(currentEngineSupports(dalinira::engine::EngineCapability::Permissions) &&
      (tab.url.scheme() == QLatin1String("http") || tab.url.scheme() == QLatin1String("https")));
  siteControlsBubble_->setSiteDataSupport(siteDataSupportFor(tab, isIncognito()));
  siteControlsBubble_->updateForTab(
      tab.id, tab.url, tab.url.scheme() == QLatin1String("https"),
      tab.activeCamera, tab.activeMicrophone,
      [this, currentId, canon](const QString &permKey) {
        return hasTabSessionPermission(currentId, canon, permKey);
      });

  siteControlsBubble_->show();
  updateSiteControlsBubblePosition();
  // A Gecko page is a native window: a plain child widget would be painted
  // under it.
  keepOverlayAboveNativePage(siteControlsBubble_);
  siteControlsBubble_->setFocus();
}

void BrowserWindow::refreshSiteControlsBubble() {
  if (!siteControlsBubble_ || !siteControlsBubble_->isVisible()) return;
  const int idx = tabStrip_ ? tabStrip_->currentIndex() : -1;
  if (idx < 0 || idx >= tabs_.size() || !showsSiteControls(tabs_[idx])) {
    dismissSiteControlsBubble();
    return;
  }
  const auto &t = tabs_[idx];
  siteControlsBubble_->setPermissionsSupported(currentEngineSupports(dalinira::engine::EngineCapability::Permissions) &&
      (t.url.scheme() == QLatin1String("http") || t.url.scheme() == QLatin1String("https")));
  siteControlsBubble_->setSiteDataSupport(siteDataSupportFor(t, isIncognito()));
  // The same page: keep the subpage the user is on.
  if (siteControlsBubble_->currentUrl() == t.url && siteControlsBubble_->hasActiveCam() == t.activeCamera &&
      siteControlsBubble_->hasActiveMic() == t.activeMicrophone)
    return;
  const QString canon = BrowserProfileService::canonicalOrigin(t.url);
  siteControlsBubble_->updateForTab(
      t.id, t.url, t.url.scheme() == QLatin1String("https"),
      t.activeCamera, t.activeMicrophone,
      [this, id = t.id, canon](const QString &k) {
        return hasTabSessionPermission(id, canon, k);
      });
  updateSiteControlsBubblePosition();
}

void BrowserWindow::dismissSiteControlsBubble() {
  if (siteControlsBubble_ && siteControlsBubble_->isVisible()) {
    siteControlsBubble_->hide();
  }
}

bool BrowserWindow::isInsideSiteControls(QWidget *target, const QPoint &globalPos) const {
  if (!siteControlsBubble_ || !siteControlsBubble_->isVisible()) return false;

  if (target) {
    if (target == siteControlsBubble_ || siteControlsBubble_->isAncestorOf(target)) {
      return true;
    }
    const auto combos = siteControlsBubble_->findChildren<QComboBox *>();
    for (auto *combo : combos) {
      if (!combo) continue;
      QWidget *v = combo->view();
      if (v && (target == v || v->isAncestorOf(target))) {
        return true;
      }
      QWidget *w = v ? v->window() : nullptr;
      if (w && (target == w || w->isAncestorOf(target))) {
        return true;
      }
    }
  }

  const QRect bubbleGlobalRect(siteControlsBubble_->mapToGlobal(QPoint(0, 0)), siteControlsBubble_->size());
  if (bubbleGlobalRect.contains(globalPos)) {
    return true;
  }

  const auto combos = siteControlsBubble_->findChildren<QComboBox *>();
  for (auto *combo : combos) {
    if (!combo) continue;
    QWidget *v = combo->view();
    if (v && v->isVisible()) {
      const QRect vRect(v->mapToGlobal(QPoint(0, 0)), v->size());
      if (vRect.contains(globalPos)) {
        return true;
      }
      QWidget *w = v->window();
      if (w && w->isVisible()) {
        const QRect wRect(w->mapToGlobal(QPoint(0, 0)), w->size());
        if (wRect.contains(globalPos)) {
          return true;
        }
      }
    }
  }

  return false;
}

bool BrowserWindow::eventFilter(QObject *watched, QEvent *event) {
  if (watched == omnibox_ && isActiveTabTor() &&
      (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress)) {
    auto *key = static_cast<QKeyEvent *>(event);
    if (key->matches(QKeySequence::Copy) || key->matches(QKeySequence::Cut) || key->matches(QKeySequence::Paste)) {
      event->accept();
      return true;
    }
  }
  if (progressBar_ && bodyContainer_ && centralWidget() && (watched == bodyContainer_ || watched == centralWidget()) &&
      (event->type() == QEvent::Move || event->type() == QEvent::Resize || event->type() == QEvent::Show)) {
    // The load line sits on the last rows of the chrome directly above the
    // page area; with no chrome above (full screen) it is parked off-screen.
    const int line = dalinira::ui::BrowserChromeMetrics::progressLineHeight;
    const int y = bodyContainer_->y() >= line ? bodyContainer_->y() - line : -line;
    progressBar_->setGeometry(0, y, centralWidget()->width(), line);
    progressBar_->raise();
  }
  if (watched == activeContentContextMenu_ && event->type() == QEvent::MouseButtonPress && event->spontaneous()) {
    auto *mouse = static_cast<QMouseEvent *>(event);
    if (mouse->button() == Qt::RightButton && !activeContentContextMenu_->rect().contains(mouse->position().toPoint())) {
      if (auto *source = qobject_cast<dalinira::engine::GeckoEngineView *>(currentEngineView())) {
        source->requestContextMenu(source->mapFromGlobal(mouse->globalPosition().toPoint()),
                                   mouse->modifiers().testFlag(Qt::ShiftModifier));
      }
    }
  }
  // The address field joins its suggestion list while the list is shown.
  // Before the re-entrancy guard below: the list is often hidden from inside
  // this filter, and a skipped Hide left the field's bottom edge open.
  if (omnibox_ && watched == suggestionPopup_ &&
      (event->type() == QEvent::Show || event->type() == QEvent::Hide)) {
    const bool open = event->type() == QEvent::Show;
    if (omnibox_->property("suggestionsOpen").toBool() != open) {
      omnibox_->setProperty("suggestionsOpen", open);
      omnibox_->style()->unpolish(omnibox_);
      omnibox_->style()->polish(omnibox_);
    }
  }
  static thread_local bool inEventFilter = false;
  if (inEventFilter) return false;
  struct FilterGuard {
    bool &flag;
    FilterGuard(bool &f) : flag(f) { flag = true; }
    ~FilterGuard() { flag = false; }
  } filterGuard(inEventFilter);

  if (navigationInSidePanel() && event->type() == QEvent::Show) {
    auto *popup = qobject_cast<QWidget *>(watched);
    // Toolbar panels used to open to the left of buttons near the right
    // window edge. Their same widgets must also fit beside a left sidebar.
    if (popup && popup->windowType() == Qt::Popup &&
        (popup->parentWidget() == this || isAncestorOf(popup)) && popup->screen()) {
      const QRect available = popup->screen()->availableGeometry();
      const QPoint position(std::clamp(popup->x(), available.left(), std::max(available.left(), available.right() - popup->width() + 1)),
                            std::clamp(popup->y(), available.top(), std::max(available.top(), available.bottom() - popup->height() + 1)));
      popup->move(position);
    }
  }

  if (watched == findButton_ && (event->type() == QEvent::Move || event->type() == QEvent::Resize ||
                                 event->type() == QEvent::Show || event->type() == QEvent::Hide)) {
    if (findBar_ && findBar_->isVisible()) updateFindBarPosition();
  }

  if (event->type() == QEvent::MouseButtonRelease &&
      static_cast<QMouseEvent *>(event)->button() == Qt::MiddleButton) {
    const QUrl bookmarkUrl = watched->property("dalinira-bookmark-url").toUrl();
    if (bookmarkUrl.isValid()) {
      openBookmarkUrl(bookmarkUrl, true);
      return true;
    }
  }

  // A focused empty address bar lists suggestions, except when the focus came
  // from a right-click (its menu opens instead) or returned from a popup such
  // as that menu.
  if (watched == omnibox_ && event->type() == QEvent::FocusIn && omnibox_->text().trimmed().isEmpty() &&
      !omniboxMenuOpen_ && !(QGuiApplication::mouseButtons() & Qt::RightButton) &&
      static_cast<QFocusEvent *>(event)->reason() != Qt::PopupFocusReason) {
    QTimer::singleShot(0, this, [this] {
      if (omnibox_ && omnibox_->hasFocus() && omnibox_->text().trimmed().isEmpty() && !omniboxMenuOpen_) {
        updateOmniboxSuggestions(QString{});
      }
    });
  }

  if (watched == omnibox_ && event->type() == QEvent::FocusOut) {
    QTimer::singleShot(150, this, [this] {
      if (!omnibox_) return;
      if (suggestionPopup_ && suggestionPopup_->isVisible()) {
        if (!omnibox_->hasFocus() && !suggestionPopup_->hasFocus()) {
          suggestionPopup_->hide();
        }
      }
    });
  }

  if (event->type() == QEvent::KeyPress) {
    auto *keyEvent = static_cast<QKeyEvent *>(event);
    if (keyEvent->key() == Qt::Key_Escape) {
      if (translateBubble_ && translateBubble_->isVisible()) {
        dismissTranslateBubble();
        return true;
      }
      if (suggestionPopup_ && suggestionPopup_->isVisible()) {
        suggestionPopup_->hide();
        return true;
      }
    }
  }

  if (suggestionPopup_ && suggestionPopup_->isVisible()) {
    if (event->type() == QEvent::MouseButtonPress) {
      auto *mouseEvent = static_cast<QMouseEvent *>(event);
      const QPoint globalPos = mouseEvent->globalPosition().toPoint();
      auto *widget = qobject_cast<QWidget *>(watched);

      bool isOmniOrPopup = false;
      if (widget == omnibox_ || widget == suggestionPopup_ || suggestionPopup_->isAncestorOf(widget)) {
        isOmniOrPopup = true;
      } else {
        if (omnibox_) {
          const QRect omniRect(omnibox_->mapToGlobal(QPoint(0, 0)), omnibox_->size());
          if (omniRect.contains(globalPos)) isOmniOrPopup = true;
        }
        if (suggestionPopup_) {
          const QRect popupRect(suggestionPopup_->mapToGlobal(QPoint(0, 0)), suggestionPopup_->size());
          if (popupRect.contains(globalPos)) isOmniOrPopup = true;
        }
      }

      if (!isOmniOrPopup) {
        suggestionPopup_->hide();
      }
    } else if (event->type() == QEvent::WindowDeactivate) {
      suggestionPopup_->hide();
    }
  }

  if (siteControlsBubble_ && siteControlsBubble_->isVisible()) {
    if (event->type() == QEvent::MouseButtonPress) {
      auto *mouseEvent = static_cast<QMouseEvent *>(event);
      const QPoint globalPos = mouseEvent->globalPosition().toPoint();
      auto *widget = qobject_cast<QWidget *>(watched);

      // If the click is on the omnibox leading action (toggle button), let toggleSiteControlsBubble handle it
      if (searchEngineAction_ && omnibox_) {
        const QPoint omniGlobal = omnibox_->mapToGlobal(QPoint(0, 0));
        const QRect leadingActionRect(omniGlobal.x(), omniGlobal.y(), 42, omnibox_->height());
        if (leadingActionRect.contains(globalPos)) {
          return false;
        }
      }

      if (!isInsideSiteControls(widget, globalPos)) {
        dismissSiteControlsBubble();
        // Do not consume the event; allow it to reach the target widget (e.g. tabs, page, toolbar)
        return false;
      }
    } else if (event->type() == QEvent::WindowDeactivate) {
      if (watched == this) {
        dismissSiteControlsBubble();
      }
    }
  }

  if (translateBubble_ && translateBubble_->isVisible()) {
    if (event->type() == QEvent::MouseButtonPress) {
      auto *mouseEvent = static_cast<QMouseEvent *>(event);
      const QPoint globalPos = mouseEvent->globalPosition().toPoint();
      auto *widget = qobject_cast<QWidget *>(watched);

      // Let clicks on the trailing translate icon in the omnibox toggle cleanly.
      if (translateAction_ && translateAction_->isVisible() && omnibox_) {
        const QPoint omniGlobal = omnibox_->mapToGlobal(QPoint(0, 0));
        const QRect trailingActionRect(omniGlobal.x() + omnibox_->width() - 36, omniGlobal.y(), 36, omnibox_->height());
        if (trailingActionRect.contains(globalPos)) {
          return false;
        }
      }

      if (!isInsideTranslateBubble(widget, globalPos)) {
        dismissTranslateBubble();
        return false;
      }
    } else if (event->type() == QEvent::WindowDeactivate) {
      if (watched == this) {
        // Opening one of the bubble's own menus deactivates the window too.
        bool menuOpen = QApplication::activePopupWidget() != nullptr;
        for (QMenu *menu : translateBubble_->findChildren<QMenu *>()) {
          if (menu && menu->isVisible()) { menuOpen = true; break; }
        }
        if (!menuOpen) dismissTranslateBubble();
      }
    }
  }


  if (watched == this && event->type() == QEvent::WindowDeactivate) {
    if (hasOverrideCursor_) {
      QGuiApplication::restoreOverrideCursor();
      hasOverrideCursor_ = false;
    }
    if (resizing_) {
      resizing_ = false;
      resizeEdges_ = {};
      releaseMouse();
    }
  }

  if (!property("daliniraDragCaptureShell").toBool() &&
      !dalinira::desktop_tabs::TabDragController::instance().isActive() &&
      !isMaximized() && !isFullScreen() && !(windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen))) {
    auto *widget = qobject_cast<QWidget *>(watched);
    if (widget && (widget == this || this->isAncestorOf(widget)) && (!widget->isWindow() || widget == this)) {
      if (event->type() == QEvent::MouseMove) {
        auto *mouseEvent = static_cast<QMouseEvent *>(event);
        const QPoint globalPos = mouseEvent->globalPosition().toPoint();
        if (resizing_) {
          handleManualResize(globalPos);
          return true;
        }
        const QPoint localPos = mapFromGlobal(globalPos);
        if (rect().contains(localPos)) {
          updateCursorShape(localPos);
        } else if (hasOverrideCursor_) {
          QGuiApplication::restoreOverrideCursor();
          hasOverrideCursor_ = false;
        }
      } else if (event->type() == QEvent::MouseButtonPress) {
        auto *mouseEvent = static_cast<QMouseEvent *>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
          const QPoint globalPos = mouseEvent->globalPosition().toPoint();
          const QPoint localPos = mapFromGlobal(globalPos);
          if (rect().contains(localPos)) {
            const Qt::Edges edges = calculateEdges(localPos);
            if (edges != 0) {
              bool started = false;
              if (windowHandle()) {
                started = windowHandle()->startSystemResize(edges);
              }
              if (!started) {
                resizing_ = true;
                resizeEdges_ = edges;
                resizeStartPos_ = globalPos;
                resizeStartGeometry_ = geometry();
                grabMouse();
              }
              return true;
            }
          }
        }
      } else if (event->type() == QEvent::MouseButtonRelease) {
        if (resizing_) {
          resizing_ = false;
          resizeEdges_ = {};
          releaseMouse();
          if (hasOverrideCursor_) {
            QGuiApplication::restoreOverrideCursor();
            hasOverrideCursor_ = false;
          }
          return true;
        }
      } else if (event->type() == QEvent::Leave) {
        if (watched == this && hasOverrideCursor_ && !resizing_) {
          QGuiApplication::restoreOverrideCursor();
          hasOverrideCursor_ = false;
        }
      }
    }
  }

  return QMainWindow::eventFilter(watched, event);
}

// ============================================================================
// INVARIANT (Credential Save Bubble Lifetime & Isolation):
// - Once a valid credential save decision is pending, post-login navigation or
//   redirects MUST NOT dismiss the bubble before explicit user resolution
//   (Save / Not Now / close button).
// - Switching tabs hides and re-shows the bubble appropriately based on the active view.
// - Verified origin remains bound to the candidate throughout decision lifetime.
// - Tab destruction safely cleans pending decision without leaks.
// ============================================================================
void BrowserWindow::updateSiteControlsBubblePosition() {
  if (!siteControlsBubble_ || !omnibox_) return;
  QPoint omniLocal = omnibox_->mapTo(this, QPoint(4, omnibox_->height() + 4));
  if (omniLocal.x() + siteControlsBubble_->width() > width() - 10) {
    omniLocal.setX(std::max(10, width() - 10 - siteControlsBubble_->width()));
  }
  if (omniLocal.x() < 10) omniLocal.setX(10);
  siteControlsBubble_->move(omniLocal);
  if (siteControlsBubble_->isVisible()) keepOverlayAboveNativePage(siteControlsBubble_);
  else siteControlsBubble_->raise();
}

void BrowserWindow::toggleTabSearchPopup() {
  if (tabSearchPopup_ && tabSearchPopup_->isVisible()) {
    tabSearchPopup_->close();
    return;
  }
  if (!tabSearchPopup_) {
    tabSearchPopup_ = new dalinira::desktop_tabs::TabSearchPopup(this);
    refreshShortcutHints();
  }
  tabSearchPopup_->showBelow(tabSearchBtn_);
}

void BrowserWindow::toggleTabGroupLauncher() {
  if (tabGroupLauncherPopup_ && tabGroupLauncherPopup_->isVisible()) {
    tabGroupLauncherPopup_->close();
    return;
  }
  if (!tabGroupLauncherPopup_) {
    tabGroupLauncherPopup_ = new dalinira::desktop_tabs::TabGroupLauncherPopup(this);
    connect(tabGroupLauncherPopup_, &dalinira::desktop_tabs::TabGroupLauncherPopup::createGroupRequested,
            this, &BrowserWindow::createNewTabGroupWithNewTab);
  }
  tabGroupLauncherPopup_->showBelow(appsBtn_);
}

void BrowserWindow::createNewTabGroupWithNewTab() {
  if (!groupModel_) return;

  // 1. Create a brand new normal DaliNira tab at the end of tabs using existing creation path
  const int newIdx = addNewTab(QUrl(QStringLiteral("dalinira://newtab/")), -1);
  if (newIdx < 0 || newIdx >= tabs_.size()) return;

  // 2. Generate a new stable Group UID
  const QColor defaultColor = dalinira::desktop_tabs::tabGroupColorPalette().value(0, QColor("#757b82"));
  const QUuid groupId = groupModel_->createGroup(QString(), defaultColor);

  // 3. Associate NEW Tab UID -> Group UID
  auto &newTab = tabs_[newIdx];
  newTab.groupId = groupId;
  groupModel_->setTabGroup(newTab.id, groupId);

  // 4. Update tab strip rendering
  tabStrip_->update();

  // 5. Open TabGroupPopup anchored below the group chip / new tab header
  // Anchored below the chip / tab, clamped into the visible tab area.
  QPoint targetPos = tabStrip_->groupAnchorGlobalPoint(groupId);
  if (targetPos.isNull()) targetPos = tabStrip_->tabAnchorGlobalPoint(newIdx);

  showTabGroupPopup(groupId, targetPos);
}

void BrowserWindow::createGroupFromExistingTab(uint64_t tabId) {
  if (!groupModel_ || tabId == 0) return;
  const int idx = findIndexByTabId(tabId);
  if (idx < 0 || idx >= tabs_.size()) return;

  auto &tab = tabs_[idx];
  QUuid groupId;
  if (tab.groupId.has_value() && groupModel_->hasGroup(*tab.groupId)) {
    groupId = *tab.groupId;
  } else {
    const QColor defaultColor = dalinira::desktop_tabs::tabGroupColorPalette().value(0, QColor("#757b82"));
    groupId = groupModel_->createGroup(QString(), defaultColor);
    tab.groupId = groupId;
    groupModel_->setTabGroup(tab.id, groupId);
    tabStrip_->update();
  }

  QPoint targetPos = tabStrip_->groupAnchorGlobalPoint(groupId);
  if (targetPos.isNull()) targetPos = tabStrip_->tabAnchorGlobalPoint(idx);

  showTabGroupPopup(groupId, targetPos);
}

void BrowserWindow::showTabGroupPopup(const QUuid &groupId, const QPoint &globalPos) {
  if (!groupModel_ || groupId.isNull()) return;
  if (!tabGroupPopup_) {
    tabGroupPopup_ = new dalinira::desktop_tabs::TabGroupPopup(groupModel_, this);
    connect(tabGroupPopup_, &dalinira::desktop_tabs::TabGroupPopup::newTabInGroupRequested,
            this, &BrowserWindow::addTabToGroup);
    connect(tabGroupPopup_, &dalinira::desktop_tabs::TabGroupPopup::moveGroupToNewWindowRequested,
            this, &BrowserWindow::moveGroupToNewWindow);
    connect(tabGroupPopup_, &dalinira::desktop_tabs::TabGroupPopup::closeGroupRequested,
            this, &BrowserWindow::closeTabGroup);
    connect(tabGroupPopup_, &dalinira::desktop_tabs::TabGroupPopup::ungroupRequested,
            this, &BrowserWindow::ungroupTabs);
    connect(tabGroupPopup_, &dalinira::desktop_tabs::TabGroupPopup::deleteGroupRequested,
            this, &BrowserWindow::deleteTabGroup);
  }

  QPoint targetPos = globalPos;
  if (targetPos.isNull()) {
    targetPos = tabStrip_->groupAnchorGlobalPoint(groupId);
    if (targetPos.isNull()) {
      const int idx = tabStrip_->currentIndex();
      targetPos = tabStrip_->tabAnchorGlobalPoint(idx >= 0 ? idx : 0);
    }
  }

  tabGroupPopup_->showForGroup(groupId, targetPos);
}

void BrowserWindow::addTabToGroup(const QUuid &groupId) {
  if (!groupModel_ || groupId.isNull()) return;

  int lastGroupIdx = -1;
  for (int i = 0; i < tabs_.size(); ++i) {
    if (tabs_[i].groupId == groupId) {
      lastGroupIdx = i;
    }
  }

  const int insertIdx = (lastGroupIdx >= 0) ? lastGroupIdx + 1 : tabs_.size();
  const int newIdx = addNewTab(QUrl(QStringLiteral("dalinira://newtab/")), insertIdx);
  if (newIdx >= 0 && newIdx < tabs_.size()) {
    tabs_[newIdx].groupId = groupId;
    groupModel_->setTabGroup(tabs_[newIdx].id, groupId);
    tabStrip_->update();
  }
}

void BrowserWindow::moveGroupToNewWindow(const QUuid &groupId) {
  if (!groupModel_ || groupId.isNull()) return;
  const auto optGroup = groupModel_->group(groupId);
  if (!optGroup.has_value()) return;

  const QList<uint64_t> memberTabIds = groupModel_->tabsInGroup(groupId);
  if (memberTabIds.isEmpty()) return;

  const dalinira::desktop_tabs::TabGroup groupToMove = *optGroup;

  auto *newWindow = createWindow(services_, this);
  newWindow->groupModel()->addOrUpdateGroup(groupToMove);

  for (uint64_t tid : memberTabIds) {
    const int idx = findIndexByTabId(tid);
    if (idx < 0 || idx >= tabs_.size()) continue;

    BrowserTabInfo info = tabs_.takeAt(idx);
    if (info.content) {
      info.content->disconnect(this);
      pageStack_->removeWidget(info.content);
    }
    tabStrip_->removeTab(idx);
    groupModel_->removeTabFromGroup(info.id);

    info.groupId = groupId;
    newWindow->adoptTab(info, -1);
    newWindow->groupModel()->setTabGroup(info.id, groupId);
  }

  groupModel_->removeGroup(groupId);

  if (tabs_.isEmpty()) {
    if (!isCaptureShell_) {
      close();
    } else {
      hide();
    }
  } else {
    const int current = std::clamp(tabStrip_->currentIndex(), 0, static_cast<int>(tabs_.size()) - 1);
    switchTab(current);
  }

  newWindow->show();
  newWindow->raise();
}

void BrowserWindow::closeTabGroup(const QUuid &groupId) {
  if (!groupModel_ || groupId.isNull()) return;
  const QList<uint64_t> memberTabIds = groupModel_->tabsInGroup(groupId);
  for (uint64_t tid : memberTabIds) {
    const int idx = findIndexByTabId(tid);
    if (idx >= 0) {
      closeTab(idx);
    }
  }
  groupModel_->removeGroup(groupId);
  tabStrip_->update();
}

void BrowserWindow::ungroupTabs(const QUuid &groupId) {
  if (!groupModel_ || groupId.isNull()) return;
  for (auto &tab : tabs_) {
    if (tab.groupId == groupId) {
      tab.groupId = std::nullopt;
    }
  }
  groupModel_->removeGroup(groupId);
  tabStrip_->update();
}

void BrowserWindow::deleteTabGroup(const QUuid &groupId) {
  closeTabGroup(groupId);
}

std::optional<dalinira::desktop_tabs::TabGroup> BrowserWindow::groupForTab(uint64_t tabId) const {
  if (!groupModel_) return std::nullopt;
  const auto optGid = groupModel_->groupIdForTab(tabId);
  if (!optGid.has_value() || optGid->isNull()) return std::nullopt;
  return groupModel_->group(*optGid);
}

void BrowserWindow::onTabHovered(int index, const QPoint &globalPos, const QRect &globalTabRect) {
  Q_UNUSED(globalPos);
  if (index < 0 || index >= tabs_.size()) {
    if (hoverCard_) hoverCard_->hideCard();
    return;
  }
  if (dalinira::desktop_tabs::TabDragController::instance().isActive()) {
    if (hoverCard_) hoverCard_->hideCard();
    return;
  }

  const auto &info = tabs_[index];
  if (!hoverCard_) {
    hoverCard_ = new TabHoverCard(this);
  }

  // One card for both engines: it renders the shared resource model.
  const QUuid tabUuid = info.uuid;
  hoverCard_->showForTab(info.title, info.url, tabIconForRecord(info), globalTabRect,
                         [this, tabUuid] {
                           return services_.tabManager ? services_.tabManager->resourceSnapshot(tabUuid)
                                                       : dalinira::TabResourceSnapshot{};
                         },
                         info.isInternal);
}

void BrowserWindow::onTabHoverLeave() {
  if (hoverCard_) {
    hoverCard_->hideCard();
  }
}

void BrowserWindow::onThrobberTick() {
  if (!tabStrip_) return;
  auto &throbber = TabThrobber::instance();
  const int activeIndex = tabStrip_->currentIndex();
  const qreal dpr = devicePixelRatioF();
  const QPalette pal = palette();

  for (int i = 0; i < tabs_.size(); ++i) {
    const QObject *viewObj = tabs_[i].engineView.data();
    if (!viewObj) continue;

    if (throbber.isThrobberVisible(viewObj)) {
      const bool isActive = (i == activeIndex);
      const QIcon throbberIcon = TabThrobber::renderThrobberIcon(throbber.frameStep(), pal, isActive, dpr, 16);
      tabStrip_->setTabIcon(i, throbberIcon);
      if (sidePanel_) sidePanel_->setTabIcon(i, throbberIcon);
    } else {
      tabStrip_->setTabIcon(i, tabs_[i].icon);
      if (sidePanel_) sidePanel_->setTabIcon(i, tabs_[i].icon);
    }
  }
}

QJsonArray BrowserWindow::searchRows(const QString &query, const QStringList &remote) const {
  QJsonArray rows;
  if (query.size() > 256) return rows;
  const QString cleanQuery = query.trimmed();
  QSet<QString> seen;
  auto append = [&](const QString &text, const QUrl &url, const QString &type) {
    if (rows.size() >= 12 || !url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() ||
        (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http"))) return;
    const QString key = url.toString(QUrl::FullyEncoded);
    if (seen.contains(key)) {
      // Preserve the history identity when it duplicates the typed action.
      for (int i = 0; i < rows.size(); ++i) {
        auto existing = rows[i].toObject();
        const bool savedSearch = type == QLatin1String("search-history") && existing.value("type") == QLatin1String("search");
        const bool visitedSite = (type == QLatin1String("history") || type == QLatin1String("frequent")) &&
                                 existing.value("type") == QLatin1String("site");
        if (existing.value("url") == key && (savedSearch || visitedSite)) {
          existing.insert("type", type);
          existing.insert("removable", true);
          rows[i] = existing;
          break;
        }
      }
      return;
    }
    seen.insert(key);
    QJsonObject row{{"text",text.left(256)},{"url",key},{"type",type},
                    {"removable", usesPersistentProfile() && (type == QLatin1String("history") ||
                        type == QLatin1String("frequent") || type == QLatin1String("search-history"))}};
    if (type != QLatin1String("remote") && type != QLatin1String("search") &&
        type != QLatin1String("search-history"))
      row.insert(QStringLiteral("icon"), newTabFaviconUrl(services_.profileService, url));
    rows.append(row);
  };
  const auto search = [&](const QString &text, const QString &type) {
    const QUrl url = services_.profileService
        ? services_.profileService->searchUrlForEngine(currentSearchEngine(), text)
        : dalinira::core::AddressInputResolver::searchUrlForEngine(currentSearchEngine(), text);
    append(text, url, type);
  };
  if (!cleanQuery.isEmpty()) {
    const auto resolution = dalinira::core::AddressInputResolver::resolve(
        cleanQuery, currentSearchEngine(), QLocale::system(), candidateProvider_.get());
    if (resolution.classification != dalinira::core::AddressInputClassification::Search &&
        resolution.url.isValid() && (resolution.url.scheme() == QLatin1String("https") || resolution.url.scheme() == QLatin1String("http"))) {
      append(cleanQuery, resolution.url, QStringLiteral("site"));
    }
  }
  if (!cleanQuery.isEmpty()) search(cleanQuery, QStringLiteral("search"));
  // Local data is available only to its owning regular profile.
  if (usesPersistentProfile()) {
    for (const QString &savedQuery : services_.profileService->recentSearches(cleanQuery, 8)) {
      search(savedQuery, QStringLiteral("search-history"));
    }
    for (const auto &tab : tabs_) {
      if (!cleanQuery.isEmpty() && (tab.title.contains(cleanQuery, Qt::CaseInsensitive) || tab.url.host().contains(cleanQuery, Qt::CaseInsensitive)))
        append(tab.title.isEmpty() ? tab.url.host() : tab.title, tab.url, QStringLiteral("tab"));
      if (rows.size() >= 3) break;
    }
    for (const auto &url : services_.profileService->bookmarks()) {
      if (!cleanQuery.isEmpty() && url.host().contains(cleanQuery, Qt::CaseInsensitive)) append(url.host(), url, QStringLiteral("bookmark"));
      if (rows.size() >= 4) break;
    }
    for (const auto &site : services_.profileService->frequentSites(30)) {
      if (!cleanQuery.isEmpty() && (site.title.contains(cleanQuery, Qt::CaseInsensitive) || site.url.host().contains(cleanQuery, Qt::CaseInsensitive)))
        append(site.title.isEmpty() ? site.url.host() : site.title, site.url, QStringLiteral("frequent"));
      if (rows.size() >= 5) break;
    }
    for (const auto &entry : services_.profileService->recentHistory()) {
      if (!cleanQuery.isEmpty() && (entry.title.contains(cleanQuery, Qt::CaseInsensitive) || entry.url.host().contains(cleanQuery, Qt::CaseInsensitive)))
        append(entry.title.isEmpty() ? entry.url.host() : entry.title, entry.url, QStringLiteral("history"));
      if (rows.size() >= 6) break;
    }
  }
  if (!cleanQuery.isEmpty()) for (const auto &text : remote) search(text, QStringLiteral("remote"));
  return rows;
}

void BrowserWindow::applyTabFavicon(int idx, const QObject *throbberKey, const QIcon &pageIcon, bool engineReported) {
  if (idx < 0 || idx >= tabs_.size()) return;
  BrowserTabInfo &tab = tabs_[idx];
  const QString scheme = tab.url.scheme().toLower();
  const bool internalPage = tab.isInternal || tab.url.isEmpty() || isNewTabUrl(tab.url) ||
                            scheme == QLatin1String("dalinira") || scheme == QLatin1String("about");
  const QString host = tab.url.host().toLower();
  // `pageIconReported` says that `tab.icon` is the current page's own favicon.
  // Every branch below that sets another icon (or the engine's "no favicon"
  // answer) clears it; the branch that keeps the tab's icon unchanged keeps it.
  const bool keepsPageIcon = !internalPage && scheme != QLatin1String("moz-extension") && pageIcon.isNull() &&
                             scheme != QLatin1String("file") && tab.internalId != QLatin1String("local-media-player") &&
                             !engineReported && !tab.icon.isNull() && tab.faviconHost == host;
  if (!keepsPageIcon) tab.pageIconReported = false;
  if (tab.internalId == QLatin1String("local-media-player")) {
    if (tab.icon.isNull()) {
      const LocalMediaPlayerKind kind = LocalMediaRouting::classify(tab.url.toLocalFile(), QString{});
      tab.icon = BrowserIcons::icon(kind == LocalMediaPlayerKind::Audio ? BrowserIcon::Music : BrowserIcon::Video);
    }
    tab.faviconHost.clear();
  } else if (internalPage) {
    if (tab.internalId == QLatin1String("lang-password")) tab.icon = BrowserIcons::icon(BrowserIcon::LangPassword);
    else if (!tab.isInternal) tab.icon = isIncognito() ? BrowserIcons::incognitoIcon() : BrowserIcons::appIcon();
    tab.faviconHost.clear();
  } else if (scheme == QLatin1String("moz-extension")) {
    // The only allowed extension is uBlock Origin (DaliNiraExtensionPolicy):
    // its pages (dashboard, logger) show its icon, never DaliNira's. The host
    // reports favicons for web documents only.
    if (!extensionTabIcon_.isNull()) tab.icon = extensionTabIcon_;
    else if (tab.icon.isNull()) tab.icon = platformIconForBookmark(tab.url);
    tab.faviconHost.clear();
  } else if (!pageIcon.isNull()) {
    tab.icon = pageIcon;
    tab.faviconHost = host;
    tab.pageIconReported = true;
    cacheNewTabFavicon(services_.profileService, tab.url, pageIcon);
    TabThrobber::instance().cacheFavicon(throbberKey, pageIcon);
    updateBookmarkIconsForUrl(tab.url, pageIcon);
    if (langPasswordPopup_ && langPasswordPopup_->isVisible()) {
      const QString origin = CredentialVaultManager::canonicalHttpsOrigin(tab.url);
      if (!origin.isEmpty()) langPasswordPopup_->updateSiteIcon(origin, pageIcon);
    }
  } else if (scheme == QLatin1String("file")) {
    const LocalMediaPlayerKind kind = LocalMediaRouting::classify(tab.url.toLocalFile(), QString{});
    if (kind == LocalMediaPlayerKind::Audio) {
      tab.icon = BrowserIcons::icon(BrowserIcon::Music);
    } else if (kind == LocalMediaPlayerKind::Video) {
      tab.icon = BrowserIcons::icon(BrowserIcon::Video);
    } else {
      tab.icon = platformIconForBookmark(tab.url, services_.profileService);
    }
    tab.faviconHost.clear();
  } else if (engineReported || tab.icon.isNull() || tab.faviconHost != host) {
    if (engineReported) TabThrobber::instance().cacheFavicon(throbberKey, QIcon());
    // Keep a real favicon across reloads of the same site; never show the
    // previous site's favicon or the DaliNira icon for a web page. When the
    // engine reports that this page has no favicon, show the generic site
    // icon rather than another page's icon cached for the same origin.
    tab.icon = engineReported ? platformIconForBookmark(tab.url) : bookmarkFavicon(tab.url);
    // Remember the engine's "no favicon" answer so the load-finished refresh
    // for the same host keeps the generic icon instead of the cached one.
    tab.faviconHost = engineReported ? host : QString();
  }
  if (tabStrip_ && !TabThrobber::instance().isLoading(throbberKey)) tabStrip_->setTabIcon(idx, tab.icon);
  if (services_.tabManager && !tab.uuid.isNull()) services_.tabManager->updateIcon(tab.uuid, tab.icon);
  updateSidePanelTabs();
}

void BrowserWindow::activateSuggestion(const QUrl &url, const QString &text, const QString &type) {
  if (suggestionActivated_ || !url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() ||
      (url.scheme() != QLatin1String("https") && url.scheme() != QLatin1String("http"))) return;
  suggestionActivated_ = true;
  QTimer::singleShot(0, this, [this] { suggestionActivated_ = false; });
  suggestionCompleter_->popup()->hide();
  if (type == QLatin1String("search") || type == QLatin1String("remote") ||
      type == QLatin1String("search-history")) {
    activateSearchSuggestion(text);
    return;
  }
  // Site/tab/bookmark/history rows already carry their destination URL.
  navigateCurrentTab(url, type == QLatin1String("site"));
}

void BrowserWindow::updateOmniboxSuggestions(const QString &query) {
  if ((torService() && !torService()->guardQtService(isActiveTabTor(), dalinira::tor::TorQtService::SearchSuggestions)) ||
      !services_.profileService || !services_.profileService->searchSuggestions() ||
      !services_.profileService->searchSuggestions()->isEnabled()) {
    if (suggestionModel_) suggestionModel_->clear();
    if (suggestionCompleter_ && suggestionCompleter_->popup()) suggestionCompleter_->popup()->hide();
    return;
  }
  const QPointer<BrowserWindow> guard(this);
  const QString engine = currentSearchEngine();
  auto render = [guard, query, engine](const QStringList &remote) {
    if (!guard || !guard->omnibox_->hasFocus() || guard->omnibox_->text() != query || guard->currentSearchEngine() != engine) return;
    guard->suggestionModel_->clear();
    for (const auto &value : guard->searchRows(query, remote)) {
      const auto row = value.toObject();
      const QString type = row.value("type").toString();
      const bool history = SuggestionRemoveDelegate::usesHistoryIcon(type);
      const QIcon icon = history ? BrowserIcons::icon(BrowserIcon::History)
          : (type == QLatin1String("search") || type == QLatin1String("remote"))
              ? guard->searchEngineIconFor(engine)
              : BrowserIcons::icon(type == QLatin1String("bookmark") ? BrowserIcon::Bookmark : BrowserIcon::Window);
      auto *item = new QStandardItem(icon, row.value("text").toString());
      item->setData(QUrl(row.value("url").toString()), Qt::UserRole + 1);
      item->setData(row.value("type").toString(), Qt::UserRole + 2);
      item->setData(row.value("removable").toBool(), SuggestionRemoveDelegate::RemovableRole);
      guard->suggestionModel_->appendRow(item);
      if (!history && type != QLatin1String("remote") && type != QLatin1String("search")) {
        const QString key = row.value("url").toString();
        if (const auto *cached = guard->suggestionIconCache_.object(key)) {
          if (!cached->isNull()) item->setIcon(*cached);
        } else if (guard->services_.profileService) {
          // DaliNira's own favicon cache (New Tab, bookmarks, visited tabs).
          const QIcon icon = cachedNewTabFavicon(guard->services_.profileService, QUrl(key));
          guard->suggestionIconCache_.insert(key, new QIcon(icon));
          if (!icon.isNull()) item->setIcon(icon);
        }
      }
    }
    if (guard->suggestionModel_->rowCount())
      guard->suggestionCompleter_->complete(QRect(0, 0, guard->omnibox_->width(), guard->omnibox_->height()));
    else guard->suggestionCompleter_->popup()->hide();
  };
  render({});
  if (services_.profileService) services_.profileService->searchSuggestions()->request(
      this, query, engine, !usesPersistentProfile(), render);
}

void BrowserWindow::requestEngineNewTabSuggestions(dalinira::engine::EngineView *view,
                                                   const QString &query, int requestId) {
  if (!view || !services_.profileService || currentEngineView() != view || !isNewTabUrl(view->url())) return;
  const QPointer<dalinira::engine::EngineView> target(view);
  const QPointer<BrowserWindow> guard(this);
  NewTabSuggestionTarget suggestionTarget;
  suggestionTarget.owner = view;
  suggestionTarget.privateMode = isIncognito() || services_.profileService->isPrivate();
  suggestionTarget.isCurrent = [guard, target] {
    return guard && target && guard->currentEngineView() == target && isNewTabUrl(target->url());
  };
  suggestionTarget.runScript = [target](const QString &script) {
    if (target) target->runJavaScript(script);
  };
  deliverNewTabSuggestions(suggestionTarget, query, requestId);
}

void BrowserWindow::requestEngineNewTabSuggestions(dalinira::engine::EngineView *view, const QString &query,
                                                   int requestId, NewTabSuggestionDelivery deliver) {
  if (!view || !deliver || !services_.profileService || currentEngineView() != view || !isNewTabUrl(view->url())) return;
  const QPointer<dalinira::engine::EngineView> target(view);
  const QPointer<BrowserWindow> guard(this);
  NewTabSuggestionTarget suggestionTarget;
  suggestionTarget.owner = view;
  suggestionTarget.privateMode = isIncognito() || services_.profileService->isPrivate();
  suggestionTarget.isCurrent = [guard, target] {
    return guard && target && guard->currentEngineView() == target && isNewTabUrl(target->url());
  };
  suggestionTarget.deliver = std::move(deliver);
  deliverNewTabSuggestions(suggestionTarget, query, requestId);
}

void BrowserWindow::deliverNewTabSuggestions(const NewTabSuggestionTarget &target,
                                             const QString &query, int requestId) {
  if ((torService() && !torService()->guardQtService(isActiveTabTor(), dalinira::tor::TorQtService::SearchSuggestions)) ||
      !target.owner || !services_.profileService || !services_.profileService->searchSuggestions() ||
      !services_.profileService->searchSuggestions()->isEnabled() ||
      query.trimmed().isEmpty()) return;
  const QPointer<QObject> owner(target.owner);
  const QPointer<BrowserWindow> guard(this);
  const QString engine = currentSearchEngine();
  owner->setProperty("dalinira-suggest-id", requestId);
  auto render = [guard,owner,target,engine,query,requestId](const QStringList &remote) {
    if (!guard || !owner || !target.isCurrent() || owner->property("dalinira-suggest-id").toInt()!=requestId ||
        guard->currentSearchEngine()!=engine) return;
    const QJsonArray rows = guard->searchRows(query, remote);
    bool hasSuggestions = false;
    for (const auto &val : rows) {
      const auto obj = val.toObject();
      const QString type = obj.value(QStringLiteral("type")).toString();
      if (type != QLatin1String("search") || obj.value(QStringLiteral("text")).toString().trimmed() != query.trimmed()) {
        hasSuggestions = true;
        break;
      }
    }
    if (target.deliver) {
      target.deliver(requestId, query, hasSuggestions ? rows : QJsonArray{});
      return;
    }
    const QString json = QString::fromUtf8(QJsonDocument(QJsonArray{requestId,query,hasSuggestions ? rows : QJsonArray{}}).toJson(QJsonDocument::Compact));
    target.runScript(QStringLiteral("if(window.daliniraShowSuggestions)window.daliniraShowSuggestions(...%1);").arg(json));
  };
  const QJsonArray localRows = searchRows(query, {});
  bool hasLocal = false;
  for (const auto &val : localRows) {
    if (val.toObject().value(QStringLiteral("type")).toString() != QLatin1String("search")) {
      hasLocal = true;
      break;
    }
  }
  if (hasLocal) {
    render({});
  }
  services_.profileService->searchSuggestions()->request(owner, query, engine, target.privateMode, render);
}

void BrowserWindow::handleEngineSuggestCommand(dalinira::engine::EngineView *sourceView, const QUrl &url) {
  auto *service = services_.profileService;
  if (!service) return;
  const auto command = NewTabSuggestCommand::parse(url);
  const bool privateWindow = isIncognito() || service->isPrivate();
  using Op = NewTabSuggestCommand::Op;
  if (command.op == Op::Consent && !privateWindow) {
    service->setSearchSuggestionsEnabled(command.enabled);
  } else if (command.op == Op::Query) {
    requestEngineNewTabSuggestions(sourceView, command.text, command.id);
  } else if (command.op == Op::Activate) {
    const QPointer<BrowserWindow> guard(this);
    const QPointer<dalinira::engine::EngineView> view(sourceView);
    const QString text = command.text;
    QMetaObject::invokeMethod(this, [guard, view, text] {
      if (guard && view && guard->currentEngineView() == view && isNewTabUrl(view->url()))
        guard->activateSearchSuggestion(text);
    }, Qt::QueuedConnection);
  } else if ((command.op == Op::DeleteHistory || command.op == Op::DeleteSuggestion) && !privateWindow) {
    if (service->removeSuggestion(command.op == Op::DeleteHistory ? QStringLiteral("search-history") : command.type,
                                  command.text, command.url))
      requestEngineNewTabSuggestions(sourceView, command.input, command.id);
  }
}

void BrowserWindow::keepOverlayAboveNativePage(QWidget *overlay) {
  if (!overlay) return;
  const bool nativePage = (pageStack_ && pageStack_->internalWinId()) ||
                          currentWorkspaceEngine_ == dalinira::engine::EngineType::Gecko;
  if (nativePage) {
    overlay->setProperty("daliniraNativeOverlay", true);
    if (!overlay->internalWinId()) overlay->winId();
  }
  overlay->raise();
}

void BrowserWindow::updatePermissionBubblePosition() {
  if (!permissionBubble_ || !permissionBubble_->isVisible() || !omnibox_) return;
  QPoint omniLocal = omnibox_->mapTo(this, QPoint(12, omnibox_->height() + 4));
  if (navigationInSidePanel())
    omniLocal.setX(std::clamp(omniLocal.x(), 10, std::max(10, width() - permissionBubble_->width() - 10)));
  permissionBubble_->move(omniLocal);
  permissionBubble_->raise();
}

bool BrowserWindow::hasTabSessionPermission(uint64_t tabId, const QString &canonicalOrigin, const QString &permissionKey) const {
  return tabSessionGrants_.contains(TabSessionPermissionKey{tabId, canonicalOrigin, permissionKey});
}

// A visit grant ("allow this visit") lives in tabSessionGrants_ only: the
// Gecko host asks DaliNira for every request (handleGeckoPermissionRequest),
// so removing a grant is all that revokes it.
void BrowserWindow::clearTabSessionPermissions(uint64_t tabId) {
  for (auto it = tabSessionGrants_.begin(); it != tabSessionGrants_.end();) {
    if (it->tabId == tabId) it = tabSessionGrants_.erase(it);
    else ++it;
  }
}

void BrowserWindow::clearTabSessionPermissionsForOrigin(uint64_t tabId, const QString &canonicalOrigin) {
  // The tab left `canonicalOrigin`: its grants for other origins end.
  for (auto it = tabSessionGrants_.begin(); it != tabSessionGrants_.end();) {
    if (it->tabId == tabId && it->canonicalOrigin != canonicalOrigin) it = tabSessionGrants_.erase(it);
    else ++it;
  }
}

void BrowserWindow::grantTabSessionPermission(uint64_t tabId, const QString &canonicalOrigin, const QString &permissionKey) {
  tabSessionGrants_.insert(TabSessionPermissionKey{tabId, canonicalOrigin, permissionKey});
}

void BrowserWindow::clearAllTabSessionPermissionsForOrigin(const QString &canonicalOrigin) {
  for (auto it = tabSessionGrants_.begin(); it != tabSessionGrants_.end();) {
    if (it->canonicalOrigin == canonicalOrigin) {
      it = tabSessionGrants_.erase(it);
    } else {
      ++it;
    }
  }
  if (services_.profileService) {
    emit services_.profileService->permissionsPolicyChanged();
  }
}
void BrowserWindow::setTabActiveMediaForTesting(int tabIndex, bool camera, bool mic) {
  if (tabIndex >= 0 && tabIndex < tabs_.size()) {
    tabs_[tabIndex].activeCamera = camera;
    tabs_[tabIndex].activeMicrophone = mic;
    updateOmniboxLeadingIcon();
    if (siteControlsBubble_ && siteControlsBubble_->isVisible()) {
      const auto &t = tabs_[tabIndex];
      const QString cOrig = BrowserProfileService::canonicalOrigin(t.url);
      const uint64_t tId = t.id;
      siteControlsBubble_->updateForTab(
          t.id, t.url, t.url.scheme() == QLatin1String("https"),
          t.activeCamera, t.activeMicrophone,
          [this, tId, cOrig](const QString &permKey) {
            return hasTabSessionPermission(tId, cOrig, permKey);
          });
    }
  }
}

void BrowserWindow::handleGeckoPermissionRequest(uint64_t tabId, dalinira::engine::GeckoEngineView *view,
                                                 const QString &permissionId, const QString &kind, const QUrl &origin) {
  using Type = SitePermission::PermissionType;
  const Type type = kind == QLatin1String("geolocation") ? Type::Geolocation
                    : kind == QLatin1String("notifications") ? Type::Notifications : Type::Unsupported;
  const int index = findIndexByTabId(tabId);
  if (!view) return;
  if (type == Type::Unsupported || index < 0 || tabs_[index].engineView != view ||
      !BrowserProfileService::isPermissibleWebOrigin(origin)) {
    view->answerPermission(permissionId, false);
    return;
  }
  const QString canon = BrowserProfileService::canonicalOrigin(origin);
  const QString key = BrowserProfileService::permissionKeyFromType(type);
  // This tab's session grant, then the profile's rules.
  if (hasTabSessionPermission(tabId, canon, key)) {
    view->answerPermission(permissionId, true);
    return;
  }
  if (services_.profileService) {
    const auto policy = services_.profileService->evaluatePermissionPolicy(origin, type);
    if (policy != BrowserProfileService::OriginPolicyResult::Prompt) {
      view->answerPermission(permissionId, policy == BrowserProfileService::OriginPolicyResult::Allow, true);
      return;
    }
  }
  geckoPermissionQueue_.append({tabId, view, permissionId, type, origin, canon});
  updateGeckoPermissionPrompt();
}

void BrowserWindow::cancelGeckoPermissionRequest(const QString &permissionId) {
  if (activeGeckoPermission_ && activeGeckoPermission_->permissionId == permissionId) {
    activeGeckoPermission_.reset();
    disconnect(geckoPermissionChoice_);
    if (permissionBubble_) permissionBubble_->hide();
  }
  geckoPermissionQueue_.removeIf([&](const GeckoPermissionRequest &r) { return r.permissionId == permissionId; });
  updateGeckoPermissionPrompt();
}

void BrowserWindow::updateGeckoPermissionPrompt() {
  // Every queue change comes through here: keep the sleep protection current.
  const auto protectPending = qScopeGuard([this] { updatePermissionProtection(); });
  const int current = tabStrip_ ? tabStrip_->currentIndex() : -1;
  const uint64_t currentTabId = current >= 0 && current < tabs_.size() ? tabs_[current].id : 0;
  if (activeGeckoPermission_) {
    if (!permissionBubble_) return;
    if (activeGeckoPermission_->tabId == currentTabId) {
      permissionBubble_->show();
      updatePermissionBubblePosition();
      keepOverlayAboveNativePage(permissionBubble_);
    } else {
      permissionBubble_->hide();
    }
    return;
  }
  // Requests of a closed tab or a disposed view need no answer here: the
  // view denies its open requests when it goes away.
  geckoPermissionQueue_.removeIf([this](const GeckoPermissionRequest &r) {
    const int index = findIndexByTabId(r.tabId);
    return !r.view || index < 0 || tabs_[index].engineView != r.view;
  });
  const auto next = std::find_if(geckoPermissionQueue_.begin(), geckoPermissionQueue_.end(),
                                 [&](const GeckoPermissionRequest &r) { return r.tabId == currentTabId; });
  if (next == geckoPermissionQueue_.end()) return;  // shown once its tab is selected
  activeGeckoPermission_ = *next;
  geckoPermissionQueue_.erase(next);
  if (!permissionBubble_) permissionBubble_ = new SitePermissionPromptBubble(this);
  disconnect(geckoPermissionChoice_);
  geckoPermissionChoice_ = connect(permissionBubble_, &SitePermissionPromptBubble::choiceMade, this,
                                   &BrowserWindow::resolveGeckoPermissionRequest);
  permissionBubble_->setupPrompt(activeGeckoPermission_->origin, activeGeckoPermission_->type);
  permissionBubble_->show();
  updatePermissionBubblePosition();
  keepOverlayAboveNativePage(permissionBubble_);
}

void BrowserWindow::resolveGeckoPermissionRequest(SitePermissionChoice choice) {
  if (!activeGeckoPermission_) return;
  const GeckoPermissionRequest request = *activeGeckoPermission_;
  activeGeckoPermission_.reset();
  disconnect(geckoPermissionChoice_);
  if (permissionBubble_) permissionBubble_->hide();
  // A stale UI choice must not persist a profile rule or a visit grant for
  // a replacement document, even before the host's cancellation arrives.
  if (!request.view || !request.view->hasCurrentPermission(request.permissionId)) {
    updateGeckoPermissionPrompt();
    return;
  }
  const QString key = BrowserProfileService::permissionKeyFromType(request.type);
  const bool grant = choice == SitePermissionChoice::AllowThisVisit || choice == SitePermissionChoice::AlwaysAllow;
  const bool remember = choice == SitePermissionChoice::AlwaysAllow || choice == SitePermissionChoice::Block;
  if (choice == SitePermissionChoice::AllowThisVisit) {
    tabSessionGrants_.insert(TabSessionPermissionKey{request.tabId, request.canonicalOrigin, key});
  } else if ((choice == SitePermissionChoice::AlwaysAllow || choice == SitePermissionChoice::Block) &&
             services_.profileService && !key.isEmpty()) {
    services_.profileService->addSitePermissionRule(key, request.canonicalOrigin, grant);
  }
  // The same question of the same tab and origin, asked again meanwhile,
  // gets the same answer. The host grants only to the asking document.
  const auto same = [&](const GeckoPermissionRequest &r) {
    return r.tabId == request.tabId && r.canonicalOrigin == request.canonicalOrigin && r.type == request.type;
  };
  if (request.view) request.view->answerPermission(request.permissionId, grant, remember);
  for (const GeckoPermissionRequest &r : std::as_const(geckoPermissionQueue_)) {
    if (same(r) && r.view) r.view->answerPermission(r.permissionId, grant, remember);
  }
  geckoPermissionQueue_.removeIf(same);
  if (siteControlsBubble_ && siteControlsBubble_->isVisible()) siteControlsBubble_->refreshPermissions();
  updateGeckoPermissionPrompt();
}

BrowserWindow *BrowserWindow::createWindow(const BrowserServices &services,
                                           const BrowserWindow *origin) {
  auto *window = new BrowserWindow(services);
  window->setAttribute(Qt::WA_DeleteOnClose);
  window->placeRelativeTo(origin);
  return window;
}

void BrowserWindow::placeRelativeTo(const BrowserWindow *origin) {
  if (!origin) return;
  const bool originMaximized = origin->windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen);
  const QRect base = originMaximized ? origin->restoredGeometry() : origin->geometry();
  const QRect target = windowGeometryFittingAreas(
      QRect(base.topLeft() + QPoint(kCascadeOffset, kCascadeOffset), base.size()),
      allAvailableAreas(), minimumSize());
  setGeometry(target);
  lastNormalSize_ = target.size();
  lastNormalGeometry_ = target;
  setProperty("daliniraRestoredSize", lastNormalSize_);
  if (origin->windowState() & Qt::WindowMaximized) setWindowState(windowState() | Qt::WindowMaximized);
}

void BrowserWindow::restoreSavedWindowGeometry(QSettings &settings, const QString &key) {
  const QByteArray saved = settings.value(key.isEmpty() ? kMainWindowGeometryKey : key).toByteArray();
  if (saved.isEmpty() || !restoreGeometry(saved)) return;
  const Qt::WindowStates state = windowState();
  const bool special = state & (Qt::WindowMaximized | Qt::WindowFullScreen);
  const QRect normal = special ? normalGeometry() : geometry();
  if (!normal.isValid()) return;
  const QRect target = windowGeometryFittingAreas(normal, allAvailableAreas(), minimumSize());
  if (target != normal) {
    setWindowState(state & ~(Qt::WindowMaximized | Qt::WindowFullScreen));
    setGeometry(target);
    setWindowState(state);
  }
  lastNormalSize_ = target.size();
  lastNormalGeometry_ = target;
  setProperty("daliniraRestoredSize", lastNormalSize_);
}

void BrowserWindow::saveWindowGeometry(QSettings &settings) const {
  if (isMinimized()) return;
  settings.setValue(kMainWindowGeometryKey, saveGeometry());
  settings.sync();
}

BrowserWindow *BrowserWindow::openNewWindow(const QUrl &url) {
  // The experimental Gecko engine shows several windows only with a host of
  // multi-window-v1; otherwise a new tab instead.
  if (currentWorkspaceEngine_ == dalinira::engine::EngineType::Gecko) {
    auto *gecko = qobject_cast<dalinira::engine::GeckoBackend *>(
        dalinira::engine::EngineBackend::backendForType(dalinira::engine::EngineType::Gecko));
    const bool multiWindow = gecko && gecko->session()->supportsMultiWindow();
    if (!multiWindow) {
      addNewTab(url);
      return this;
    }
  }
  auto *window = createWindow(services_, this);
  if (url.isValid() && !url.isEmpty()) {
    window->addNewTab(url);
  } else {
    window->ensureInitialTab();
  }
  window->show();
  return window;
}

BrowserWindow *BrowserWindow::openIncognitoWindow(const QUrl &url) {
  // The host must negotiate real private browsing before a private window
  // can be created. Its ephemeral views enforce that capability again.
  auto *backend = dalinira::engine::EngineBackend::backendForType(currentWorkspaceEngine_);
  if (!backend || !backend->supportsCapability(dalinira::engine::EngineCapability::PrivateProfile)) {
    QMessageBox::information(this, I18n::text(QStringLiteral("window.incognito_title")),
                             I18n::text(QStringLiteral("common.unavailable_engine")));
    return nullptr;
  }
  auto incognitoServices = services_;
  const auto directory = std::make_shared<QTemporaryDir>();
  if (!directory->isValid()) return nullptr;
  auto privateOwner = std::shared_ptr<BrowserProfileService>(
      new BrowserProfileService(directory->path(), services_.policy, nullptr, true),
      [directory](BrowserProfileService *service) { delete service; });
  auto *privateService = privateOwner.get();
  if (services_.profileService) {
    privateService->setAdultContentProtectionEnabled(services_.profileService->isAdultContentProtectionEnabled());
    privateService->setDownloadSettingsSource(services_.profileService);
  }
  incognitoServices.privateProfileOwner = privateOwner;
  incognitoServices.profileService = privateService;
  incognitoServices.sessionStore = nullptr;
  incognitoServices.audioEffects = new WebAudioEffectsController(privateService, false);
  incognitoServices.songFinderSettings = new SongFinderSettings(privateService, false);
  incognitoServices.songRecognition = new SongRecognitionService(
      incognitoServices.songFinderSettings, privateService, false);
  const QString privateMediaHistory = QDir(directory->path()).filePath(
      QStringLiteral("media-download-history.json"));
  const QString downloadDirectory = services_.mediaDownload
      ? services_.mediaDownload->defaultDownloadDirectory()
      : QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
  incognitoServices.mediaDownload = new MediaDownloadService(
      downloadDirectory, privateService, {}, {}, privateMediaHistory);
  auto *window = new BrowserWindow(incognitoServices);
  window->placeRelativeTo(this);

  window->setAttribute(Qt::WA_DeleteOnClose);
  window->setWindowTitle(I18n::text(QStringLiteral("window.incognito_title")));
  if (url.isValid() && !url.isEmpty()) {
    window->addNewTab(url);
  } else {
    window->ensureInitialTab();
  }
  window->show();
  return window;
}

// --- Installed web app windows (web-app-v1) ---------------------------------

BrowserWindow::BrowserWindowOpener BrowserWindow::s_browserWindowOpener;

namespace {

// The app title bar's page title, shortened with "…" to the room it has.
class ElidedTitleLabel : public QLabel {
 public:
  using QLabel::QLabel;
  void setFullText(const QString &text) {
    if (text == fullText_) return;
    fullText_ = text;
    setToolTip(text);
    refresh();
  }

 protected:
  void resizeEvent(QResizeEvent *event) override {
    QLabel::resizeEvent(event);
    refresh();
  }

 private:
  void refresh() { setText(fontMetrics().elidedText(fullText_, Qt::ElideRight, qMax(0, width()))); }
  QString fullText_;
};

void bringToFront(QWidget *window) {
  if (!window) return;
  if (window->isMinimized()) window->showNormal();
  window->raise();
  window->activateWindow();
}

}  // namespace

void BrowserWindow::setBrowserWindowOpener(BrowserWindowOpener opener) {
  s_browserWindowOpener = std::move(opener);
}

BrowserWindow *BrowserWindow::findBrowserWindow(const BrowserProfileService *profile) {
  const auto usable = [profile](BrowserWindow *window) {
    return window && window->isVisible() && !window->isWebAppWindow() && !window->isIncognito() &&
           !window->isCaptureShell_ && !window->property("daliniraTabClosing").toBool() &&
           (!profile || window->services_.profileService == profile);
  };
  if (auto *active = qobject_cast<BrowserWindow *>(QApplication::activeWindow()); usable(active)) return active;
  for (QWidget *widget : QApplication::topLevelWidgets()) {
    if (auto *window = qobject_cast<BrowserWindow *>(widget); usable(window)) return window;
  }
  return nullptr;
}

void BrowserWindow::openInBrowserWindow(const QUrl &url) {
  const QUrl target = url.isEmpty() ? QUrl(QStringLiteral("dalinira://newtab/")) : url;
  BrowserWindow *window = findBrowserWindow(services_.profileService);
  if (window) {
    window->addNewTab(target);
  } else if (s_browserWindowOpener) {
    window = s_browserWindowOpener({target});
  } else {
    BrowserServices browserServices = services_;
    window = createWindow(browserServices, nullptr);
    window->addNewTab(target);
    window->show();
  }
  bringToFront(window);
}

void BrowserWindow::moveTabToBrowserWindow(uint64_t tabId) {
  const int index = findIndexByTabId(tabId);
  if (index < 0 || tabs_[index].webApp) return;
  BrowserWindow *window = findBrowserWindow(services_.profileService);
  if (!window && s_browserWindowOpener) window = s_browserWindowOpener({});
  if (!window) return;
  if (!transferTabTo(tabId, window, -1)) {
    qWarning() << "web app window: a page-opened tab could not move to a browser window";
    return;
  }
  bringToFront(window);
}

BrowserWindow *BrowserWindow::openWebAppWindow(const BrowserServices &services,
                                               const dalinira::core::InstalledWebApp &app,
                                               const QUrl &page, bool *created) {
  if (created) *created = false;
  // An installed app runs in the normal profile only.
  if (services.privateProfileOwner || (services.profileService && services.profileService->isPrivate())) return nullptr;
  using Installer = dalinira::core::WebAppInstaller;
  if (!page.isEmpty() && Installer::navigationAction(app, page, QStringLiteral("document"), QStringLiteral("GET"), true) !=
      Installer::NavigationAction::Allow) return nullptr;
  for (QWidget *widget : QApplication::topLevelWidgets()) {
    auto *window = qobject_cast<BrowserWindow *>(widget);
    if (window && window->services_.profileService == services.profileService &&
        window->webApp_ && window->webApp_->id == app.id && window->isVisible() &&
        !window->property("daliniraTabClosing").toBool()) {
      const auto *active = window->activeWebAppTab();
      if (!active || active->webApp->id != app.id) window->activateWebAppPlatform(app);
      bringToFront(window);
      return window;
    }
  }
  BrowserServices appServices = services;
  appServices.sessionStore = nullptr;  // never part of the browser's saved session
  auto *window = new BrowserWindow(appServices);
  window->setAttribute(Qt::WA_DeleteOnClose);
  window->enterWebAppMode(app);
  if (!window->activateWebAppPlatform(app, page)) {
    window->close();
    return nullptr;
  }
  window->show();
  bringToFront(window);
  if (created) *created = true;
  return window;
}

QString BrowserWindow::webAppGeometryKey() const {
  return webApp_ ? QStringLiteral("webApps/%1/windowGeometry").arg(webApp_->id) : QString();
}

QString BrowserWindow::windowTitleForPage(const QString &pageTitle) const {
  if (!webApp_) return pageTitle + QStringLiteral(" — DaliNira Browser");
  const auto *tab = activeWebAppTab();
  return tab ? tab->webApp->name : webApp_->name;
}

void BrowserWindow::enterWebAppMode(const dalinira::core::InstalledWebApp &app) {
  if (webApp_) return;
  webApp_ = app;
  setProperty(dalinira::i18n::kSkipRetranslationProperty, true);
  setProperty("daliniraWebAppWindow", true);
  // The classic arrangement for this window only (the browser's layout
  // choice stays as it is): no side panel, the caption buttons in the top bar.
  if (layoutController_) layoutController_->setLayoutMode(dalinira::layout::BrowserLayoutMode::Classic, false);
  placeNavigationControls(false);
  if (sidePanel_) sidePanel_->hide();
  // No tabs, address bar or bookmarks bar. Zero-sized as well as hidden:
  // fullscreen and layout code show these rows again.
  for (QWidget *widget : {static_cast<QWidget *>(tabSearchBtn_), static_cast<QWidget *>(tabStrip_)}) {
    if (!widget) continue;
    widget->hide();
    widget->setFixedWidth(0);
  }
  if (navBar_) {
    navBar_->hide();
    navBar_->setFixedHeight(0);
    navBar_->setEnabled(false);
  }
  applyBookmarkBarPresentation();
  setupWebAppTitleBar();
  restrictBrowserActionsForWebApp();
  setupWebAppQuickLauncher();

  // The app's name and icon for the window (and its taskbar entry).
  const dalinira::core::WebAppInstaller installer(
      services_.profileService ? services_.profileService->profilePath()
                               : QStandardPaths::writableLocation(QStandardPaths::AppDataLocation), {}, {});
  const QImage storedIcon = installer.installedIcon(app);
  webAppLaunchIcon_ = storedIcon.isNull() ? BrowserIcons::appIcon() : QIcon(QPixmap::fromImage(storedIcon));
  applyWebAppTaskbarIdentity();
  QSettings settings;
  restoreSavedWindowGeometry(settings, webAppGeometryKey());
  updateWebAppTitleBar();
}

void BrowserWindow::setupWebAppTitleBar() {
  auto *topLayout = topBar_ ? qobject_cast<QHBoxLayout *>(topBar_->layout()) : nullptr;
  if (!topLayout || webAppTitleBox_) return;
  using Metrics = dalinira::ui::BrowserChromeMetrics;
  webAppTitleBox_ = new QWidget(topBar_);
  webAppTitleBox_->setObjectName(QStringLiteral("webAppTitleBox"));
  auto *layout = new QHBoxLayout(webAppTitleBox_);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(Metrics::spacingSmall);

  const auto titleButton = [this](const QString &name) {
    auto *button = new QToolButton(webAppTitleBox_);
    button->setObjectName(name);
    button->setAutoRaise(true);
    button->setFixedSize(Metrics::tabSearchButtonSize, Metrics::tabSearchButtonSize);
    button->setIconSize(QSize(Metrics::navigationIconSize, Metrics::navigationIconSize));
    return button;
  };
  webAppBackBtn_ = titleButton(QStringLiteral("webAppBack"));
  webAppBackBtn_->setIcon(BrowserIcons::backIcon());
  webAppBackBtn_->setEnabled(false);
  connect(webAppBackBtn_, &QToolButton::clicked, this, &BrowserWindow::onBackClicked);
  webAppReloadBtn_ = titleButton(QStringLiteral("webAppReload"));
  webAppReloadBtn_->setIcon(BrowserIcons::reloadIcon());
  connect(webAppReloadBtn_, &QToolButton::clicked, this, [this] {
    if (auto *view = currentEngineView()) view->reload();
  });

  // Icon, title and (outside the app's scope) the page's site: presses pass
  // through to the window, which moves it or maximizes on a double click.
  webAppIconLabel_ = new QLabel(webAppTitleBox_);
  webAppIconLabel_->setObjectName(QStringLiteral("webAppIcon"));
  webAppIconLabel_->setFixedSize(16, 16);
  webAppIconLabel_->setAttribute(Qt::WA_TransparentForMouseEvents);
  webAppTitleLabel_ = new ElidedTitleLabel(webAppTitleBox_);
  webAppTitleLabel_->setObjectName(QStringLiteral("webAppTitle"));
  webAppTitleLabel_->setProperty(dalinira::i18n::kSkipRetranslationProperty, true);
  webAppTitleLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  webAppTitleLabel_->setAttribute(Qt::WA_TransparentForMouseEvents);
  webAppOriginLabel_ = new QLabel(webAppTitleBox_);
  webAppOriginLabel_->setProperty(dalinira::i18n::kSkipRetranslationProperty, true);
  webAppOriginLabel_->setObjectName(QStringLiteral("webAppOrigin"));
  webAppOriginLabel_->setAttribute(Qt::WA_TransparentForMouseEvents);
  webAppOriginLabel_->setEnabled(false);  // the dimmed text of secondary information
  webAppOriginLabel_->hide();

  webAppMenuBtn_ = titleButton(QStringLiteral("webAppMenu"));
  webAppMenuBtn_->setText(QString::fromUtf8("⋮"));
  connect(webAppMenuBtn_, &QToolButton::clicked, this, &BrowserWindow::showWebAppMenu);

  layout->addWidget(webAppBackBtn_, 0, Qt::AlignVCenter);
  layout->addWidget(webAppReloadBtn_, 0, Qt::AlignVCenter);
  layout->addSpacing(Metrics::spacingSmall);
  layout->addWidget(webAppIconLabel_, 0, Qt::AlignVCenter);
  layout->addWidget(webAppTitleLabel_, 1, Qt::AlignVCenter);
  layout->addWidget(webAppOriginLabel_, 0, Qt::AlignVCenter);
  layout->addWidget(webAppMenuBtn_, 0, Qt::AlignVCenter);
  // In the tab strip's place, before the caption buttons.
  topLayout->insertWidget(topLayout->indexOf(tabStrip_) + 1, webAppTitleBox_, 1);
}

void BrowserWindow::restrictBrowserActionsForWebApp() {
  // The app's own page: navigation, find, zoom, print, fullscreen, close.
  static const QStringList kLocal = {
      QStringLiteral("navigation.back"), QStringLiteral("navigation.forward"),
      QStringLiteral("navigation.reload"), QStringLiteral("navigation.stop"),
      QStringLiteral("tabs.close"), QStringLiteral("window.close"), QStringLiteral("window.fullscreen"),
      QStringLiteral("page.save"), QStringLiteral("page.print"),
      QStringLiteral("find.open"), QStringLiteral("find.next"), QStringLiteral("find.previous"),
      QStringLiteral("zoom.in"), QStringLiteral("zoom.out"), QStringLiteral("zoom.reset"),
      // Sound effects: the app window's own panel, over its playing page.
      QStringLiteral("dalinira.audio_effects"),
      // Settings: the same page in the app window's panel.
      QStringLiteral("settings.open")};
  // The browser's own pages and new tabs: in a normal browser window.
  static const QHash<QString, QString> kInBrowser = {
      {QStringLiteral("tabs.new"), QStringLiteral("tabs.new")},
      {QStringLiteral("window.new"), QStringLiteral("tabs.new")},
      {QStringLiteral("history.open"), QStringLiteral("history.open")},
      {QStringLiteral("downloads.open"), QStringLiteral("downloads.open")},
      {QStringLiteral("bookmarks.manager"), QStringLiteral("bookmarks.manager")},
      {QStringLiteral("dalinira.passwords"), QStringLiteral("dalinira.passwords")}};
  const auto browserWindow = [this]() -> BrowserWindow * {
    BrowserWindow *window = findBrowserWindow(services_.profileService);
    if (!window && s_browserWindowOpener) window = s_browserWindowOpener({});
    return window;
  };
  for (auto it = browserActions_.begin(); it != browserActions_.end();) {
    const QString id = it.key();
    if (kLocal.contains(id)) {
      ++it;
    } else if (kInBrowser.contains(id)) {
      it.value() = [browserWindow, action = kInBrowser.value(id)] {
        if (BrowserWindow *window = browserWindow()) {
          window->triggerBrowserAction(action);
          bringToFront(window);
        }
      };
      ++it;
    } else if (id == QLatin1String("window.new_incognito")) {
      it.value() = [browserWindow] {
        if (BrowserWindow *window = browserWindow()) window->openIncognitoWindow();
      };
      ++it;
    } else if (id == QLatin1String("navigation.home")) {
      it.value() = [this] {
        if (const auto *tab = activeWebAppTab(); tab && tab->engineView)
          tab->engineView->load(tab->webApp->startUrl);
      };
      ++it;
    } else {
      // Tabs, the address bar, bookmarks and the side panel: none here.
      it = browserActions_.erase(it);
    }
  }
}

void BrowserWindow::updateWebAppTitleBar() {
  if (!webApp_ || !webAppTitleBox_) return;
  auto *view = currentEngineView();
  const int index = tabStrip_ ? tabStrip_->currentIndex() : -1;
  const auto *tab = activeWebAppTab();
  const QString pageTitle = index >= 0 && index < tabs_.size() ? tabs_[index].title.trimmed() : QString();
  static_cast<ElidedTitleLabel *>(webAppTitleLabel_)->setFullText(
      pageTitle.isEmpty() ? (tab ? tab->webApp->name : webApp_->name) : pageTitle);
  webAppIconLabel_->setPixmap((tab ? tab->webAppIcon : windowIcon()).pixmap(QSize(16, 16), devicePixelRatioF()));
  // A page outside the app (a sign-in page, a followed link) shows its site.
  const QUrl url = view ? view->url() : QUrl();
  const bool outside = url.isValid() && !url.host().isEmpty() &&
                       !dalinira::core::WebAppInstaller::isInScope(tab ? *tab->webApp : *webApp_, url);
  const QString site = url.scheme() == QLatin1String("https")
      ? url.host()
      : url.toDisplayString(QUrl::RemoveUserInfo | QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment);
  webAppOriginLabel_->setText(outside ? site : QString());
  webAppOriginLabel_->setVisible(outside);
  const bool panelOpen = webAppPanel_ && webAppPanel_->isOpen();
  webAppBackBtn_->setEnabled(panelOpen || (view && view->canGoBack()));
  webAppReloadBtn_->setEnabled(view != nullptr);
  webAppBackBtn_->setToolTip(shortcutTooltip(QStringLiteral("toolbar.back"), QStringLiteral("navigation.back")));
  webAppReloadBtn_->setToolTip(shortcutTooltip(QStringLiteral("toolbar.reload"), QStringLiteral("navigation.reload")));
  webAppMenuBtn_->setToolTip(I18n::text(QStringLiteral("webapp.window.menu")));
  webAppMenuBtn_->setAccessibleName(I18n::text(QStringLiteral("webapp.window.menu")));
}

void BrowserWindow::showWebAppMenu() {
  if (!webApp_ || !webAppMenuBtn_) return;
  QPointer<dalinira::engine::EngineView> view = currentEngineView();
  const QUrl pageUrl = view ? view->url() : QUrl();
  const bool hasPage = pageUrl.isValid() && !pageUrl.isEmpty();

  QMenu menu(this);
  menu.setObjectName(QStringLiteral("webAppMenu"));
  QAction *back = menu.addAction(I18n::text(QStringLiteral("toolbar.back")));
  back->setEnabled(view && view->canGoBack());
  addShortcutHint(back, QStringLiteral("navigation.back"));
  QAction *forward = menu.addAction(I18n::text(QStringLiteral("toolbar.forward")));
  forward->setEnabled(view && view->canGoForward());
  addShortcutHint(forward, QStringLiteral("navigation.forward"));
  QAction *reload = menu.addAction(I18n::text(QStringLiteral("toolbar.reload")));
  reload->setEnabled(view != nullptr);
  addShortcutHint(reload, QStringLiteral("navigation.reload"));
  menu.addSeparator();
  QAction *copyAddress = menu.addAction(I18n::text(QStringLiteral("webapp.window.copy_address")));
  copyAddress->setEnabled(hasPage);
  QAction *openInBrowser = menu.addAction(I18n::text(QStringLiteral("webapp.window.open_in_browser")));
  openInBrowser->setEnabled(hasPage);
  QAction *startingApp = nullptr;
  if (const auto *tab = activeWebAppTab(); tab && tab->webApp->id != webApp_->id && services_.profileService) {
    const dalinira::core::WebAppInstaller installer(services_.profileService->profilePath(), {}, {});
    if (const auto app = installer.find(webApp_->id)) {
      menu.addSeparator();
      startingApp = menu.addAction(webAppLaunchIcon_, app->name);
    }
  }

  const QAction *chosen = menu.exec(webAppMenuBtn_->mapToGlobal(QPoint(0, webAppMenuBtn_->height())));
  if (!chosen) return;
  if (chosen == startingApp) {
    const dalinira::core::WebAppInstaller installer(services_.profileService->profilePath(), {}, {});
    if (const auto app = installer.find(webApp_->id)) activateWebAppPlatform(*app);
  } else if (chosen == back) {
    onBackClicked();
  } else if (chosen == forward) {
    onForwardClicked();
  } else if (chosen == reload) {
    if (view) view->reload();
  } else if (chosen == copyAddress) {
    QGuiApplication::clipboard()->setText(pageUrl.toString(QUrl::FullyEncoded));
  } else if (chosen == openInBrowser) {
    // The page continues in a browser tab; the app window closes (guarded:
    // a page with unsaved input still asks first).
    openInBrowserWindow(pageUrl);
    close();
  }
}

void BrowserWindow::toggleTabPin(int index) {
  if (index < 0 || index >= tabs_.size()) return;
  const bool willBePinned = !tabs_[index].isPinned;
  tabs_[index].isPinned = willBePinned;
  tabStrip_->setTabPinned(index, willBePinned);
  // Pinned tabs never sleep automatically (they can still be slept manually).
  if (services_.tabManager && services_.tabManager->performanceManager())
    services_.tabManager->performanceManager()->setTabPinned(tabs_[index].uuid, willBePinned);

  if (willBePinned) {
    int targetSlot = 0;
    for (int i = 0; i < tabs_.size(); ++i) {
      if (i != index && tabs_[i].isPinned) {
        targetSlot++;
      }
    }
    if (index != targetSlot) {
      tabStrip_->moveTab(index, targetSlot);
      switchTab(targetSlot);
    }
  } else {
    int firstUnpinnedSlot = 0;
    for (int i = 0; i < tabs_.size(); ++i) {
      if (i != index && tabs_[i].isPinned) {
        firstUnpinnedSlot++;
      }
    }
    if (index != firstUnpinnedSlot) {
      tabStrip_->moveTab(index, firstUnpinnedSlot);
      switchTab(firstUnpinnedSlot);
    }
  }
}

void BrowserWindow::closeOtherTabs(int index) {
  if (index < 0 || index >= tabs_.size()) return;
  const uint64_t keepId = tabs_[index].id;
  for (int i = tabs_.size() - 1; i >= 0; --i) {
    if (tabs_[i].id != keepId && !tabs_[i].isPinned) {
      closeTab(i);
    }
  }
}

void BrowserWindow::closeTabsToRight(int index) {
  if (index < 0 || index >= tabs_.size()) return;
  for (int i = tabs_.size() - 1; i > index; --i) {
    if (!tabs_[i].isPinned) {
      closeTab(i);
    }
  }
}


// Context menus extracted to browser_window_menus.cpp


void BrowserWindow::restoreLastClosedTab() {
  if (isIncognito() || !services_.profileService) return;
  const auto closed = services_.profileService->takeMostRecentClosedTab();
  if (!closed.has_value()) return;
  addNewTab(closed->url);
}


// Page actions (FindBar, Print, PDF, Capture, Reader Mode, Fullscreen) extracted to browser_window_page_actions.cpp

// -----------------------------------------------------------------
// Tab sleeping (shared memory saver, both engines)
// -----------------------------------------------------------------
int BrowserWindow::totalDownloadCount() const {
  const int unified = downloadUiModel_ ? static_cast<int>(downloadUiModel_->items().size()) : 0;
  const int profileCount = services_.profileService ? services_.profileService->recentDownloadCount() : 0;
  return qMax(unified, profileCount);
}

int BrowserWindow::sleepingTabCount() const {
  if (!services_.tabManager) return 0;
  auto *perf = services_.tabManager->performanceManager();
  if (!perf) return 0;
  int count = 0;
  for (int i = 0; i < tabs_.size(); ++i) {
    if (!perf->hasMetadata(tabs_[i].uuid)) continue;
    const auto state = perf->metadata(tabs_[i].uuid).lifecycleState;
    if (state == dalinira::TabLifecycleState::Discarded || state == dalinira::TabLifecycleState::Frozen) {
      ++count;
    }
  }
  return count;
}

bool BrowserWindow::isTabSleeping(int index) const {
  if (index < 0 || index >= tabs_.size() || !services_.tabManager) return false;
  auto *perf = services_.tabManager->performanceManager();
  return perf && perf->hasMetadata(tabs_[index].uuid) &&
         perf->metadata(tabs_[index].uuid).lifecycleState == dalinira::TabLifecycleState::Discarded;
}

bool BrowserWindow::wakeTabAt(int index) {
  if (index < 0 || index >= tabs_.size() || !services_.tabManager) return false;
  auto *perf = services_.tabManager->performanceManager();
  return perf && perf->wakeTab(tabs_[index].uuid);
}

dalinira::TabResourceSnapshot BrowserWindow::tabResourceSnapshot(int index) const {
  if (index < 0 || index >= tabs_.size() || !services_.tabManager) return {};
  return services_.tabManager->resourceSnapshot(tabs_[index].uuid);
}

bool BrowserWindow::sleepTabAt(int index) {
  if (index < 0 || index >= tabs_.size() || !services_.tabManager) return false;
  auto *perf = services_.tabManager->performanceManager();
  return perf && perf->sleepTab(tabs_[index].uuid);
}

int BrowserWindow::sleepOtherTabs(int index) {
  if (index < 0 || index >= tabs_.size() || !services_.tabManager) return 0;
  auto *perf = services_.tabManager->performanceManager();
  return perf ? perf->sleepOtherTabs(this, tabs_[index].uuid) : 0;
}

void BrowserWindow::setNeverSleepSite(int index, bool neverSleep) {
  if (index < 0 || index >= tabs_.size() || !services_.tabManager) return;
  auto *perf = services_.tabManager->performanceManager();
  const QString site = dalinira::TabPerformanceManager::normalizeSitePattern(tabs_[index].url.host());
  if (!perf || site.isEmpty()) return;
  QStringList list = perf->siteAllowlist();
  if (neverSleep && !list.contains(site)) list.append(site);
  if (!neverSleep) list.removeAll(site);
  perf->setSiteAllowlist(list);
}

void BrowserWindow::showSleepingTabsManager() {
  showSettings(SettingsPage::Category::Performance);
}

void BrowserWindow::updatePermissionProtection() {
  if (!services_.tabManager || !services_.tabManager->performanceManager()) return;
  auto *perf = services_.tabManager->performanceManager();
  for (const BrowserTabInfo &tab : std::as_const(tabs_)) {
    // A tab whose page waits for a permission answer does not sleep.
    bool pending = activeGeckoPermission_ && activeGeckoPermission_->tabId == tab.id;
    for (const GeckoPermissionRequest &request : std::as_const(geckoPermissionQueue_))
      pending = pending || request.tabId == tab.id;
    if (!tab.uuid.isNull()) perf->setPermissionPromptActive(tab.uuid, pending);
  }
}

void BrowserWindow::syncTabSleepingIndicator(const QUuid &uuid) {
  bool matched = false;
  for (int i = 0; i < tabs_.size(); ++i) {
    if (tabs_[i].uuid == uuid) {
      if (tabStrip_) tabStrip_->setTabSleeping(i, isTabSleeping(i));
      if (layoutController_ && layoutController_->currentMode() != dalinira::layout::BrowserLayoutMode::Classic)
        updateSidePanelTabs();
      matched = true;
      break;
    }
  }
  if (matched) {
    for (QWidget *w : QApplication::topLevelWidgets()) {
      if (auto *bw = qobject_cast<BrowserWindow *>(w)) bw->syncNewTabViews();
    }
  }
}
