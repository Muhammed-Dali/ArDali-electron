// GUI tier, contained (gecko_bookmark_bar_contained.py: Landlock denies every
// TCP/UDP socket, private storage): the bookmarks bar visibility modes with the
// experimental Gecko engine in DaliNira's BrowserWindow, on the real X11
// display, with the real Gecko host on the development runtime. Local file
// pages only; no input is sent to the desktop (keys go to the host's page
// through its test-only "test_key").
//
// Checks: New Tab only (the default) shows the bar on Gecko's New Tab and
// hides it on a Gecko page; always show docks it on the page; the floating
// bar reveals from the navigation bar's edge as a native window stacked
// above the Gecko window (X11 order), without resizing the page; it hides
// again; Alt+Shift+B typed into the focused Gecko page (Gecko's shortcut
// path) reveals the bar and moves the keyboard to it, Escape gives the
// keyboard back to the page; always hide; the bookmarks are untouched.
//
// Not covered, by design of the integration: pointer moves over a Gecko page
// never reach DaliNira (another process's X11 window, no forwarding), so the
// page's own top edge cannot reveal the bar there.
//
// Skipped (77) without a usable runtime or off xcb.

#include <QApplication>
#include <QCursor>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPointer>
#include <QScreen>
#include <QSettings>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QToolBar>
#include <QWindow>

#include <cstdlib>
#include <functional>
#include <iostream>
#include <sys/stat.h>
#include <xcb/xcb.h>

#include "browser_window.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_performance_manager.h"
#include "engine/engine_backend.h"
#include "engine/engine_storage_manager.h"
#include "engine/gecko/gecko_backend.h"
#include "engine/gecko/gecko_engine_view.h"
#include "engine/gecko/gecko_presentation_surface.h"
#include "engine/gecko/gecko_runtime.h"
#include "engine/gecko/gecko_session.h"
#include "engine/gecko/gecko_shortcut_router.h"
#include "engine/gecko/gecko_x11_embedder.h"
#include "layout/bookmark_bar_controller.h"
#include "session/session_store.h"

#define CHECK(condition)                                                                    \
  do {                                                                                      \
    if (!(condition)) {                                                                     \
      std::cout << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #condition << std::endl; \
      std::_Exit(1);                                                                        \
    }                                                                                       \
  } while (false)

namespace {

using namespace dalinira::engine;
using dalinira::layout::BookmarkBarMode;
using dalinira::layout::BookmarkBarPresentation;

bool waitUntil(const std::function<bool()> &condition, int timeoutMs = 30000) {
  QElapsedTimer timer;
  timer.start();
  while (!condition()) {
    if (timer.elapsed() > timeoutMs) return false;
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(5);
  }
  return true;
}

void settle(int ms) { waitUntil([] { return false; }, ms); }

// Local pages as files: the containment allows no socket at all.
class Pages {
 public:
  explicit Pages(const QString &dir) : dir_(dir) {}
  QUrl url(const QString &name) const {
    const QString path = dir_ + QLatin1Char('/') + name + QStringLiteral(".html");
    QFile file(path);
    CHECK(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write("<!doctype html><title>" + name.toUtf8() + "</title><p>" + name.toUtf8() + "</p>");
    return QUrl::fromLocalFile(path);
  }

 private:
  QString dir_;
};

GeckoEngineView *geckoView(BrowserWindow *window, int index) {
  return qobject_cast<GeckoEngineView *>(window->tabInfo(index).engineView.data());
}

}  // namespace

int main(int argc, char *argv[]) {
  EngineBackend::setSelectedEngineType(EngineType::Gecko);
  QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
  QApplication app(argc, argv);
  {
    GeckoX11Embedder probe;
    QString why;
    if (!probe.isUsable(&why)) {
      std::cout << "SKIP: " << why.toStdString() << std::endl;
      return 77;
    }
  }
  QStringList problems;
  if (!GeckoRuntime::validate(GeckoRuntime::developmentPaths(), &problems).isValid()) {
    std::cout << "SKIP (BLOCKED): Gecko runtime not usable: " << problems.join(QStringLiteral("; ")).toStdString() << std::endl;
    return 77;
  }
  QTemporaryDir root(QDir::tempPath() + QStringLiteral("/gb-XXXXXX"));
  CHECK(root.isValid());
  const QString base = QFileInfo(root.path()).canonicalFilePath();
  QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, base + QStringLiteral("/settings"));
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, base + QStringLiteral("/settings"));
  app.setOrganizationName(QStringLiteral("DaliNiraTest"));
  app.setApplicationName(QStringLiteral("GeckoBookmarkBarTest"));
  const QString dataDir = base + QStringLiteral("/data");
  CHECK(QDir().mkpath(dataDir));
  CHECK(QDir().mkpath(base + QStringLiteral("/ipc")) &&
        ::chmod(QFile::encodeName(base + QStringLiteral("/ipc")).constData(), 0700) == 0);
  CHECK(QDir().mkpath(base + QStringLiteral("/pages")));
  Pages pages(base + QStringLiteral("/pages"));
  std::cout << "=== GECKO BOOKMARKS BAR (real host, real display, no network) ===" << std::endl;
  // The floating bar is revealed without a pointer read: no real input.
  dalinira::layout::FloatingBookmarkBarOptions options;
  options.revealDelayMs = 0;
  dalinira::layout::setPersistedFloatingBookmarkBarOptions(options);

  BrowserProfileService profileService(dataDir, nullptr, &app);
  profileService.addBookmark(pages.url(QStringLiteral("Saved")), QStringLiteral("Saved"));
  const auto bookmarksBefore = profileService.bookmarkItems().size();
  EngineStorageManager storage(dataDir);
  GeckoBackend::Config config;
  config.ipcRoot = base + QStringLiteral("/ipc");
  config.testInput = true;
  auto ownedBackend = std::make_unique<GeckoBackend>(config, &app);
  GeckoBackend *gecko = ownedBackend.get();
  gecko->setDiscardConfirmation([](QWidget *, const QString &) { return true; });
  CHECK(gecko->initialize(storage));
  EngineBackend::registerBackend(EngineType::Gecko, std::move(ownedBackend));
  GeckoSession *session = gecko->session();
  CHECK(waitUntil([&] { return session->state() == GeckoSession::State::Ready; }, 60000));

  TabManager tabManager(&app);
  tabManager.performanceManager()->setPolicyMode(dalinira::PerformancePolicyMode::Off);
  SessionStore sessionStore(dataDir, QStringLiteral("gecko"));
  BrowserServices services;
  services.profileService = &profileService;
  services.tabManager = &tabManager;
  services.sessionStore = &sessionStore;
  auto *window = new BrowserWindow(services);
  window->resize(1100, 720);
  // Clear of the user's resting pointer: crossing events at the real pointer
  // would otherwise decide whether a revealed bar stays.
  if (QScreen *screen = QGuiApplication::primaryScreen()) {
    const QRect available = screen->availableGeometry();
    const QPoint pointer = QCursor::pos();
    for (const QPoint &corner : {available.topLeft(), available.topRight() - QPoint(1099, 0),
                                 available.bottomLeft() - QPoint(0, 719), available.bottomRight() - QPoint(1099, 719)}) {
      if (!QRect(corner, QSize(1100, 720)).adjusted(-40, -40, 40, 40).contains(pointer)) {
        window->move(corner);
        break;
      }
    }
  }
  window->show();
  window->ensureInitialTab();
  CHECK(waitUntil([&] { return window->windowHandle() && window->windowHandle()->isExposed(); }, 10000));
  window->activateWindow();
  waitUntil([&] { return window->isActiveWindow(); }, 3000);

  auto *controller = window->bookmarkBarController();
  QToolBar *bar = window->bookmarkBar();
  auto *body = window->findChild<QWidget *>(QStringLiteral("bodyContainer"));
  auto *stack = window->findChild<QStackedWidget *>(QStringLiteral("pageStack"));
  auto *navBar = window->findChild<QWidget *>(QStringLiteral("navBar"));
  CHECK(controller && bar && body && stack && navBar);
  const auto state = [&] { return dalinira::layout::bookmarkBarPresentationName(controller->presentation()); };
  const auto setMode = [&](BookmarkBarMode mode) {
    dalinira::layout::setPersistedBookmarkBarMode(mode);
    BrowserWindow::applyBookmarkBarModeToAllWindows();
    settle(200);
  };
  const auto navMove = [&](int y) {
    const QPoint local(navBar->width() / 2, y);
    QMouseEvent move(QEvent::MouseMove, QPointF(local), QPointF(navBar->mapToGlobal(local)), Qt::NoButton,
                     Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(navBar, &move);
  };

  // New Tab only (no stored preference): docked on Gecko's New Tab.
  CHECK(waitUntil([&] { return window->isCurrentTabNewTab(); }, 30000));
  settle(500);
  std::cout << "New Tab engine view: " << (geckoView(window, 0) ? "gecko" : "other") << std::endl;
  CHECK(dalinira::layout::currentBookmarkBarMode() == BookmarkBarMode::NewTabOnly);
  CHECK(state() == QLatin1String("docked") && !bar->isHidden());
  std::cout << "PASS default New Tab only: the bar is docked on Gecko's New Tab" << std::endl;

  // As the embedding test opens pages: a new tab with the local page.
  const int alphaIndex = window->addNewTab(pages.url(QStringLiteral("Alpha")));
  GeckoEngineView *alpha = geckoView(window, alphaIndex);
  CHECK(alpha);
  // A Gecko page that is not the New Tab is what matters here; the host
  // reports no title for this file page, so its address and load state count.
  const QUrl alphaUrl = pages.url(QStringLiteral("Alpha"));
  CHECK(waitUntil([&] { return alpha->url() == alphaUrl && !alpha->isLoading() && alpha->contentProcessId() > 0; }, 20000));
  std::cout << "page: " << alpha->url().toString().toStdString() << " title '" << alpha->title().toStdString() << "'"
            << std::endl;
  std::cout << "page: " << alpha->url().toString().left(60).toStdString() << std::endl;
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(alpha); }));
  settle(300);
  CHECK(!window->isCurrentTabNewTab() && state() == QLatin1String("hidden") && bar->isHidden());
  std::cout << "PASS default New Tab only: hidden on a Gecko page" << std::endl;

  setMode(BookmarkBarMode::AlwaysShow);
  CHECK(state() == QLatin1String("docked") && !bar->isHidden());
  std::cout << "PASS always show: docked on a Gecko page" << std::endl;

  // Floating: out of the layout; the Gecko page gets the full body.
  setMode(BookmarkBarMode::AutoHideFloating);
  settle(400);
  QWidget *surface = controller->surface();
  CHECK(state() == QLatin1String("floating-collapsed") && !surface->isVisible() && surface->parentWidget() == window &&
        bar->parentWidget() == surface);
  CHECK(stack->geometry() == body->rect());
  const QJsonObject pageBefore = gecko->surface()->inspect().value("geometry").toObject();
  const QRect stackBefore = stack->geometry();
  navMove(navBar->height() - 2);
  settle(400);
  CHECK(state() == QLatin1String("floating-revealed") && surface->isVisible() && bar->isVisible());
  CHECK(surface->geometry() == controller->floatingRect(true));
  // A Gecko page is a native (foreign) window: the bar is native too, with
  // its rounded shape, and stacked above the page in X11 order.
  std::cout << "native: body " << (body->internalWinId() ? 1 : 0) << " stack " << (stack->internalWinId() ? 1 : 0)
            << " view " << (alpha->internalWinId() ? 1 : 0) << " bar " << (bar->internalWinId() ? 1 : 0)
            << " mask " << (!bar->mask().isEmpty() ? 1 : 0) << " effect " << (bar->graphicsEffect() ? 1 : 0)
            << " surface " << gecko->surface()->inspect().value("window").toString().toStdString()
            << " parentOfSurface " << gecko->surface()->inspect().value("parent").toString().toStdString() << std::endl;
  // A Gecko page is a foreign native window: the bar is a native child of
  // the browser window, with its rounded shape, stacked above the page's
  // window in X11 order (as the find bar and permission prompt are).
  CHECK(surface->parentWidget() == window && surface->internalWinId() && !surface->mask().isEmpty() && !bar->graphicsEffect());
  auto *x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
  CHECK(x11 && x11->connection());
  // The bar's index among the window's X children, and the index of the
  // child holding the Gecko window (it, or the native container around it).
  const auto childIndexes = [&](xcb_window_t target, xcb_window_t inner) {
    std::pair<int, int> found{-1, -1};
    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(
        x11->connection(), xcb_query_tree(x11->connection(), static_cast<xcb_window_t>(window->winId())), nullptr);
    if (!tree) return found;
    const xcb_window_t *children = xcb_query_tree_children(tree);
    const int count = xcb_query_tree_children_length(tree);
    for (int i = 0; i < count; ++i) {
      if (children[i] == target) found.first = i;
      // Walk up from the Gecko window to the window's direct child.
      xcb_window_t walk = inner;
      for (int depth = 0; depth < 16 && walk; ++depth) {
        if (walk == children[i]) {
          found.second = i;
          break;
        }
        xcb_query_tree_reply_t *up = xcb_query_tree_reply(x11->connection(), xcb_query_tree(x11->connection(), walk), nullptr);
        if (!up) break;
        walk = up->parent == up->root ? 0 : up->parent;
        std::free(up);
      }
    }
    std::free(tree);
    return found;
  };
  const xcb_window_t geckoWindow =
      static_cast<xcb_window_t>(gecko->surface()->inspect().value("window").toString().toUInt(nullptr, 16));
  const auto [barAt, pageAt] = childIndexes(static_cast<xcb_window_t>(surface->winId()), geckoWindow);
  std::cout << "X11 order in the window (bottom to top): Gecko page " << pageAt << ", bookmarks bar " << barAt << std::endl;
  CHECK(pageAt >= 0 && barAt > pageAt);
  const QJsonObject pageAfter = gecko->surface()->inspect().value("geometry").toObject();
  CHECK(stack->geometry() == stackBefore && pageAfter == pageBefore);
  CHECK(gecko->surface()->inspect().value("viewable").toBool());
  std::cout << "PASS floating: revealed from the navigation bar's edge, native, above the Gecko window, page not resized" << std::endl;

  // Away (a Qt move on the navigation bar, outside the band): hidden again.
  navMove(4);
  settle(controller->floatingOptions().hideDelayMs + dalinira::layout::BookmarkBarController::kSlideMs + 400);
  CHECK(state() == QLatin1String("floating-collapsed") && !surface->isVisible());
  std::cout << "PASS floating: hides after the delay" << std::endl;

  // Alt+Shift+B typed into the focused Gecko page: Gecko's shortcut path.
  const QString topLevel = QStringLiteral("0x%1").arg(window->winId(), 0, 16);
  const auto pageHasKeyboard = [&] { return gecko->surface()->inspect().value("inputFocusOnEmbedded").toBool(); };
  const auto qtHasKeyboard = [&] { return gecko->surface()->inspect().value("inputFocus").toString() == topLevel; };
  CHECK(waitUntil([&] { return !gecko->shortcutRouter()->hostShortcuts().isEmpty(); }));
  alpha->setFocus();
  CHECK(waitUntil(pageHasKeyboard, 5000));
  settle(300);
  GeckoRequest *request = session->submit(QStringLiteral("test_key"),
                                          {{QStringLiteral("tabId"), session->activeTabId()}, {QStringLiteral("key"), QStringLiteral("B")},
                                           {QStringLiteral("code"), QStringLiteral("KeyB")},
                                           {QStringLiteral("modifiers"), QJsonArray{QStringLiteral("Alt"), QStringLiteral("Shift")}}});
  CHECK(waitUntil([&] { return request->isFinished(); }) && request->status() == QStringLiteral("completed"));
  const auto focusInBar = [&] {
    QWidget *focus = QApplication::focusWidget();
    return focus && bar->isAncestorOf(focus);
  };
  CHECK(waitUntil([&] { return state() == QLatin1String("floating-revealed") && focusInBar(); }, 5000));
  CHECK(waitUntil(qtHasKeyboard, 5000));
  std::cout << "PASS Alt+Shift+B from the focused Gecko page: bar revealed, keyboard on its first button" << std::endl;
  // Escape: the keyboard goes back to the page.
  QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(QApplication::focusWidget(), &escape);
  CHECK(waitUntil([&] { return QApplication::focusWidget() == alpha; }, 5000));
  CHECK(waitUntil(pageHasKeyboard, 5000));
  CHECK(!controller->keyboardSessionActive());
  std::cout << "PASS Escape gives the keyboard back to the Gecko page" << std::endl;
  settle(controller->floatingOptions().hideDelayMs + 600);
  std::cout << "after Escape: " << state().toStdString() << std::endl;

  // Always hide; New Tab only again; the bookmarks never changed.
  setMode(BookmarkBarMode::Never);
  CHECK(state() == QLatin1String("hidden") && bar->isHidden());
  setMode(BookmarkBarMode::NewTabOnly);
  CHECK(state() == QLatin1String("hidden") && bar->isHidden());
  CHECK(profileService.bookmarkItems().size() == bookmarksBefore);
  std::cout << "PASS always hide; back to New Tab only; bookmarks untouched" << std::endl;

  window->close();
  CHECK(waitUntil([&] { return !window->isVisible(); }, 15000));
  CHECK(waitUntil([&] { return !session->hostIsRunning(); }, 15000));
  delete window;
  EngineBackend::shutdown();
  std::cout << "=== ALL GECKO BOOKMARKS BAR TESTS PASSED ===" << std::endl;
  return 0;
}
