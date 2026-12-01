// Window frame and geometry persistence, engine-free (offscreen QPA, recording
// backend). Cases a-g run independently so one failure never hides another.
#include <QAbstractButton>
#include <QApplication>
#include <QCursor>
#include <QGuiApplication>
#include <QScreen>
#include <QSettings>
#include <QTemporaryDir>
#include <functional>
#include <iostream>
#include "browser_window.h"
#include "recording_engine_backend.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_manager.h"
#include "i18n/i18n.h"
#include "session/session_store.h"
#include "window/caption_button.h"

using dalinira::i18n::I18n;
static int g_failures = 0;
#define EXPECT(c) do { if (!(c)) { std::cerr << "  FAIL line " << __LINE__ << ": " << #c << '\n'; ok = false; } } while (false)

static void settle() { for (int i = 0; i < 5; i++) QApplication::processEvents(); }
static const QString kKey = QStringLiteral("browser/mainWindowGeometry");

static QRect screenAvailable() {
  QScreen *screen = QGuiApplication::screenAt(QCursor::pos());
  if (!screen) screen = QGuiApplication::primaryScreen();
  return screen->availableGeometry();
}

// The documented rule for a window with nothing to restore.
static QSize expectedDefaultSize() {
  const QRect a = screenAvailable();
  const int w = qBound(qMin(640, a.width()), a.width() * 2 / 3, qMin(1350, a.width()));
  const int h = qBound(qMin(420, a.height()), a.height() * 4 / 5, qMin(900, a.height()));
  return QSize(w, h);
}

// The restore path main.cpp uses.
static void restoreInto(BrowserWindow &window) {
  QSettings settings;
  window.restoreSavedWindowGeometry(settings);
}

static BrowserWindow *secondaryFrom(BrowserWindow &origin, const BrowserServices &services) {
  return BrowserWindow::createWindow(services, &origin);
}

struct Env {
  QTemporaryDir dir;
  BrowserProfileService *profile = nullptr;
  TabManager tabs;
  BrowserServices services;
  Env() { profile = new BrowserProfileService(dir.path(), nullptr);
          services.profileService = profile; services.tabManager = &tabs; }
  ~Env() { delete profile; }
};

static bool caseA(Env &env) {
  bool ok = true;
  QSettings().clear();
  BrowserWindow window(env.services);
  window.ensureInitialTab(); window.show(); settle();
  EXPECT(!window.isMaximized());
  EXPECT(!window.isFullScreen());
  EXPECT(window.size() == expectedDefaultSize());
  EXPECT(screenAvailable().contains(window.geometry()));
  window.close();
  return ok;
}

static bool caseB(Env &env) {
  bool ok = true;
  QPoint savedPos;
  QSettings().clear();
  {
    BrowserWindow window(env.services);
    window.ensureInitialTab(); window.show(); settle();
    window.setGeometry(QRect(QPoint(37, 53), QSize(700, 500))); settle();
    savedPos = window.pos();
    window.close(); settle();
  }
  BrowserWindow again(env.services);
  restoreInto(again);
  again.ensureInitialTab(); again.show(); settle();
  EXPECT(again.size() == QSize(700, 500));
  EXPECT(again.pos() == savedPos);
  EXPECT(again.pos() == QPoint(37, 53));
  EXPECT(!again.isMaximized());
  again.close();
  return ok;
}

static bool caseC(Env &env) {
  bool ok = true;
  QSettings().clear();
  {
    BrowserWindow window(env.services);
    window.ensureInitialTab(); window.show(); settle();
    window.resize(700, 500); settle();
    window.showMaximized(); settle();
    EXPECT(window.isMaximized());
    window.close(); settle();
  }
  BrowserWindow again(env.services);
  restoreInto(again);
  again.ensureInitialTab(); again.show(); settle();
  EXPECT(again.isMaximized());
  const QSize maximizedSize = again.size();
  again.showNormal(); settle();
  EXPECT(!again.isMaximized());
  EXPECT(again.size() == QSize(700, 500));
  EXPECT(again.size() != expectedDefaultSize());
  EXPECT(again.size() != maximizedSize);
  again.close();
  return ok;
}

static bool caseD(Env &env) {
  bool ok = true;
  QSettings().clear();
  {
    // A blob from a larger, differently arranged screen.
    BrowserWindow big(env.services);
    big.setGeometry(-300, -200, 5000, 4000);
    QSettings().setValue(kKey, big.saveGeometry());
  }
  BrowserWindow window(env.services);
  restoreInto(window);
  window.ensureInitialTab(); window.show(); settle();
  EXPECT(!window.isMaximized());
  const QRect avail = screenAvailable();
  std::cout << "  d: restored " << window.geometry().x() << ',' << window.geometry().y() << ' '
            << window.width() << 'x' << window.height() << " avail " << avail.width() << 'x' << avail.height() << '\n';
  EXPECT(avail.contains(window.geometry()));
  window.close();
  return ok;
}

static bool caseE(Env &env) {
  bool ok = true;
  QSettings().clear();
  const QRect avail = screenAvailable();
  const QSize normal(700, 500);
  BrowserWindow origin(env.services);
  origin.ensureInitialTab(); origin.show(); settle();
  origin.setGeometry(QRect(QPoint(20, 20), normal)); settle();
  BrowserWindow *second = secondaryFrom(origin, env.services);
  second->show(); settle();
  EXPECT(!second->isMaximized());
  EXPECT(second->size() == normal);
  EXPECT(second->pos() == QPoint(44, 44));
  second->close(); settle();

  // Cascade is clamped to the screen.
  origin.setGeometry(QRect(avail.right() - normal.width() - 4, avail.bottom() - normal.height() - 4,
                           normal.width(), normal.height())); settle();
  second = secondaryFrom(origin, env.services);
  second->show(); settle();
  EXPECT(second->size() == normal);
  EXPECT(avail.contains(second->geometry()));
  second->close(); settle();

  // Maximized origin: the new window is maximized with the origin's normal size.
  origin.setGeometry(QRect(QPoint(20, 20), normal)); settle();
  origin.showMaximized(); settle();
  second = secondaryFrom(origin, env.services);
  EXPECT(second->isMaximized());
  second->show(); settle();
  EXPECT(second->isMaximized());
  second->showNormal(); settle();
  EXPECT(second->size() == normal);
  second->close(); settle();
  origin.close();
  return ok;
}

static bool caseF(Env &env) {
  bool ok = true;
  BrowserWindow window(env.services);
  window.ensureInitialTab(); window.resize(900, 600); window.show(); settle();
  auto *topBar = window.findChild<QWidget *>(QStringLiteral("topBar"));
  auto *minB = window.findChild<QAbstractButton *>(QStringLiteral("captionMinimize"));
  auto *maxB = window.findChild<QAbstractButton *>(QStringLiteral("captionMaximize"));
  auto *closeB = window.findChild<QAbstractButton *>(QStringLiteral("captionClose"));
  EXPECT(topBar && minB && maxB && closeB);
  if (!(topBar && minB && maxB && closeB)) { window.close(); return false; }
  const auto left = [&](QWidget *w) { return w->mapTo(&window, QPoint(0, 0)).x(); };
  const auto top = [&](QWidget *w) { return w->mapTo(&window, QPoint(0, 0)).y(); };
  const auto check = [&] {
    EXPECT(left(minB) < left(maxB) && left(maxB) < left(closeB));
    for (QWidget *b : {static_cast<QWidget *>(minB), static_cast<QWidget *>(maxB), static_cast<QWidget *>(closeB)}) {
      EXPECT(b->height() == topBar->height());
      EXPECT(b->width() == 44);  // caption cell: BrowserChromeMetrics::captionCellWidth
      EXPECT(top(b) == 0);
      EXPECT(b->focusPolicy() == Qt::NoFocus);
    }
    EXPECT(left(closeB) + closeB->width() == window.width());
    EXPECT(left(maxB) + maxB->width() == left(closeB));
    EXPECT(left(minB) + minB->width() == left(maxB));
  };
  check();
  const QString maximizeName = I18n::text(QStringLiteral("toolbar.maximize"));
  const QString restoreName = I18n::text(QStringLiteral("common.restore"));
  EXPECT(maxB->accessibleName() == maximizeName);
  maxB->click(); settle();
  EXPECT(window.windowState() & Qt::WindowMaximized);
  EXPECT(maxB->accessibleName() == restoreName);
  check();  // corner hit target while maximized
  maxB->click(); settle();
  EXPECT(!(window.windowState() & Qt::WindowMaximized));
  EXPECT(maxB->accessibleName() == maximizeName);
  window.close();
  return ok;
}

static bool casePure() {
  bool ok = true;
  const QSize min(640, 420);
  const QRect one(0, 0, 800, 800);
  const QList<QRect> single{one};
  const QList<QRect> two{QRect(0, 0, 800, 800), QRect(800, 0, 800, 800)};
  const auto fit = [&](const QRect &g, const QList<QRect> &a) { return windowGeometryFittingAreas(g, a, min); };

  EXPECT(fit(QRect(37, 53, 700, 500), single) == QRect(37, 53, 700, 500));
  EXPECT(fit(QRect(500, 100, 600, 500), two) == QRect(500, 100, 600, 500));  // spans both
  EXPECT(fit(QRect(-100, 100, 700, 500), two) != QRect(-100, 100, 700, 500));
  // Entirely off every area: moved in, size kept.
  EXPECT(fit(QRect(3000, 2000, 700, 500), single) == QRect(100, 300, 700, 500));
  EXPECT(fit(QRect(-2000, 50, 700, 500), two) == QRect(0, 50, 700, 500));
  // Largest intersection decides the screen.
  EXPECT(fit(QRect(1500, 100, 700, 500), two) == QRect(900, 100, 700, 500));
  // Oversized: shrunk only in the exceeding dimension.
  EXPECT(fit(QRect(0, 0, 1200, 500), single) == QRect(0, 0, 800, 500));
  EXPECT(fit(QRect(10, 10, 700, 1200), single) == QRect(10, 0, 700, 800));
  // Title strip off screen: moved so it is visible.
  EXPECT(fit(QRect(100, -100, 700, 500), single) == QRect(100, 0, 700, 500));
  EXPECT(fit(QRect(100, 790, 600, 500), single).y() <= 800 - 500);
  // Strip only a sliver on the area (less than 120 wide): moved.
  EXPECT(fit(QRect(-580, 100, 700, 500), single) == QRect(0, 100, 700, 500));
  // Fully inside the union, its title strip straddling two stacked areas
  // (20px on each): unchanged, never moved or shrunk.
  const QList<QRect> stacked{QRect(0, 0, 800, 400), QRect(0, 400, 800, 400)};
  EXPECT(fit(QRect(100, 380, 600, 400), stacked) == QRect(100, 380, 600, 400));
  // Inside an L-shaped union (screens of different size and offset): unchanged.
  const QList<QRect> lShaped{QRect(0, 0, 800, 600), QRect(800, 200, 600, 600)};
  EXPECT(fit(QRect(600, 250, 400, 300), lShaped) == QRect(600, 250, 400, 300));
  EXPECT(fit(QRect(820, 700, 500, 100), lShaped) == QRect(820, 700, 500, 100));
  // The fallback area is empty: the input, never an empty rect.
  EXPECT(fit(QRect(10, 10, 700, 500), QList<QRect>{QRect()}) == QRect(10, 10, 700, 500));
  EXPECT(fit(QRect(10, 10, 700, 500), QList<QRect>{QRect(0, 0, 0, 0)}) == QRect(10, 10, 700, 500));
  return ok;
}

static bool caseG() {
  bool ok = true;
  const QSize s(800, 600);
  const Qt::WindowStates normal = Qt::WindowNoState;
  EXPECT(windowResizeEdges(s, QPoint(400, 300), normal) == Qt::Edges());
  EXPECT(windowResizeEdges(s, QPoint(0, 300), normal) == Qt::Edges(Qt::LeftEdge));
  EXPECT(windowResizeEdges(s, QPoint(6, 300), normal) == Qt::Edges(Qt::LeftEdge));
  EXPECT(windowResizeEdges(s, QPoint(7, 300), normal) == Qt::Edges());
  EXPECT(windowResizeEdges(s, QPoint(799, 300), normal) == Qt::Edges(Qt::RightEdge));
  EXPECT(windowResizeEdges(s, QPoint(794, 300), normal) == Qt::Edges(Qt::RightEdge));
  EXPECT(windowResizeEdges(s, QPoint(793, 300), normal) == Qt::Edges());
  EXPECT(windowResizeEdges(s, QPoint(400, 0), normal) == Qt::Edges(Qt::TopEdge));
  EXPECT(windowResizeEdges(s, QPoint(400, 599), normal) == Qt::Edges(Qt::BottomEdge));
  EXPECT(windowResizeEdges(s, QPoint(0, 0), normal) == Qt::Edges(Qt::LeftEdge | Qt::TopEdge));
  EXPECT(windowResizeEdges(s, QPoint(799, 0), normal) == Qt::Edges(Qt::RightEdge | Qt::TopEdge));
  EXPECT(windowResizeEdges(s, QPoint(0, 599), normal) == Qt::Edges(Qt::LeftEdge | Qt::BottomEdge));
  EXPECT(windowResizeEdges(s, QPoint(799, 599), normal) == Qt::Edges(Qt::RightEdge | Qt::BottomEdge));
  EXPECT(windowResizeEdges(s, QPoint(0, 0), Qt::WindowMaximized) == Qt::Edges());
  EXPECT(windowResizeEdges(s, QPoint(799, 599), Qt::WindowFullScreen) == Qt::Edges());
  return ok;
}

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  app.setOrganizationName("DaliNiraTest"); app.setApplicationName("WindowFrameGeometry");
  app.setQuitOnLastWindowClosed(false);
  dalinira::test::ScopedRecordingBackend backend;
  Env env;
  std::cout << "screen available "
            << screenAvailable().width() << 'x' << screenAvailable().height() << '\n';
  struct Case { const char *name; std::function<bool()> run; };
  const Case cases[] = {
    {"a first run defaults", [&] { return caseA(env); }},
    {"b normal size persists", [&] { return caseB(env); }},
    {"c maximized persists, normal size kept", [&] { return caseC(env); }},
    {"d oversized saved geometry clamped", [&] { return caseD(env); }},
    {"e secondary window inherits size, cascades", [&] { return caseE(env); }},
    {"f caption buttons", [&] { return caseF(env); }},
    {"g resize edges", [&] { return caseG(); }},
    {"h pure geometry fitting", [&] { return casePure(); }},
  };
  for (const Case &c : cases) {
    const bool passed = c.run();
    std::cout << (passed ? "PASS " : "FAIL ") << c.name << '\n';
    if (!passed) ++g_failures;
  }
  QSettings().clear();
  if (g_failures) { std::cout << g_failures << " case(s) failed\n"; return 1; }
  std::cout << "PASS window frame and geometry (8 cases)\n";
  return 0;
}
