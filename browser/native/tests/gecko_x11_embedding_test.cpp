// GUI tier (scripts/safe-gui-test.sh only): the experimental Gecko engine on
// the real X11 display (XWayland on Wayland sessions), with the real Gecko
// host on the development runtime, in DaliNira's BrowserWindow. Local pages
// only, from a server in this process; no input is injected anywhere; every
// file goes to a temporary directory.
//
// Checks: the host's window is embedded inside the browser window (X11 tree,
// X server owner, not managed by the window manager, size of the page area),
// follows the selected tab, is unmapped while a DaliNira page (Settings) is
// selected, cross-site pages run in separate sandboxed content processes, no
// host process opens an NVIDIA device, closing the window first shuts the
// host down (guarded, M3-B4.1), and nothing is left afterwards.
//
// Keyboard focus (X11 input focus, read back from the X server): the page has
// it while its view has Qt's focus, the address bar (Ctrl+L) takes it back,
// a tab switch keeps it with the page, Settings takes it from the page, the
// window stays active while the page holds it, browser shortcuts typed into
// the focused page (Ctrl+Tab, Ctrl+L, Ctrl+T, Ctrl+W) run the window's
// actions and other keys (Escape) stay the page's.
//
// Overlays (M3-B6): DaliNira's find bar and permission prompt stay stacked
// above the Gecko window (X11 order), also after a tab switch.
// Keys are typed into the host's page only, through Gecko's own input path
// (the host's test-only "test_key"); nothing is sent to the desktop.
//
// --multi-window (M3-B8 Phase 1b, multi-window-v1): a second browser window
// gets its own host display window, embedded inside that window only (X11
// tree; never viewable outside DaliNira); tab switches in one window leave
// the other's page shown; the X input focus follows the active window's page
// and never sits in the other window's page; a shortcut typed into one
// window's page runs that window's action only; a live tab moves between the
// windows and into a new one (Phase 1d), embedded only in its new window;
// closing the second window
// (guarded) destroys its
// display window and leaves the first one embedded; the last window shuts
// the host down, with no process left.
//
// Skipped (77) without a usable runtime or off xcb.

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QLoggingCategory>
#include <QMutex>
#include <QPointer>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUrlQuery>

#include <cstdlib>
#include <cstring>
#include <functional>
#include <xcb/xcb.h>
#include <iostream>
#include <sys/stat.h>

#include "browser_window.h"
#include "core/site_permission_prompt_bubble.h"
#include "desktop_tabs/find_bar_widget.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_drag_controller.h"
#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "desktop_tabs/tab_performance_manager.h"
#include "engine/engine_backend.h"
#include "engine/engine_storage_manager.h"
#include "engine/gecko/gecko_backend.h"
#include "engine/gecko/gecko_engine_view.h"
#include "engine/gecko/gecko_presentation_surface.h"
#include "engine/gecko/gecko_session.h"
#include "engine/gecko/gecko_shortcut_router.h"
#include "engine/gecko/gecko_x11_embedder.h"
#include "session/session_store.h"

// Diagnostics only: a mode may record its state when a check fails.
static std::function<void()> failureDiagnostics;

#define CHECK(condition)                                                                    \
  do {                                                                                      \
    if (!(condition)) {                                                                     \
      std::cout << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #condition << std::endl; \
      if (failureDiagnostics) failureDiagnostics();                                         \
      std::_Exit(1);                                                                        \
    }                                                                                       \
  } while (false)

namespace {

using namespace dalinira::engine;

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

// The host's own exit after a guarded shutdown, observed from before the
// shutdown starts: clean only with a normal exit and code 0 (a host that
// crashes while exiting still leaves no process, M3-B8 v12).
struct HostExitWatch {
  explicit HostExitWatch(GeckoSession *session)
      : connection(QObject::connect(session, &GeckoSession::hostExited, session,
                                    [this](int exitCode, QProcess::ExitStatus exitStatus) {
                                      ++exits;
                                      code = exitCode;
                                      status = exitStatus;
                                    })) {}
  ~HostExitWatch() { QObject::disconnect(connection); }
  HostExitWatch(const HostExitWatch &) = delete;
  HostExitWatch &operator=(const HostExitWatch &) = delete;
  bool clean() {
    waitUntil([&] { return exits > 0; }, 5000);
    const bool ok = exits == 1 && status == QProcess::NormalExit && code == 0;
    if (!ok)
      std::cout << "host exit after the guarded shutdown: exits " << exits << ", code " << code << ", "
                << (status == QProcess::NormalExit ? "normal" : "crashed") << std::endl;
    return ok;
  }
  QMetaObject::Connection connection;
  int exits = 0;
  int code = -1;
  QProcess::ExitStatus status = QProcess::CrashExit;
};

// M3-B8 (the v10 focus race): timestamped records of window activation and
// Qt's focus, next to the surfaces' own attach and keyboard hand-off records
// (dalinira.gecko.surface/x11 debug). No check depends on them.
class FocusRecorder : public QObject {
 public:
  static QString stamp() {
    const QDateTime now = QDateTime::currentDateTime();
    return now.toString(Qt::ISODateWithMs) + QStringLiteral(" ") + QString::number(now.toMSecsSinceEpoch());
  }
  static QString describe(const QWidget *widget) {
    if (!widget) return QStringLiteral("none");
    return QStringLiteral("%1 '%2' in 0x%3")
        .arg(QString::fromLatin1(widget->metaObject()->className()), widget->objectName())
        .arg(widget->window()->internalWinId(), 0, 16);
  }
  static void record(const QString &what) {
    std::cout << "[focus-diag " << stamp().toStdString() << "] " << what.toStdString() << std::endl;
  }
  bool eventFilter(QObject *watched, QEvent *event) override {
    if ((event->type() == QEvent::WindowActivate || event->type() == QEvent::WindowDeactivate) && watched->isWidgetType() &&
        static_cast<QWidget *>(watched)->isWindow())
      record(QStringLiteral("%1 0x%2")
                 .arg(event->type() == QEvent::WindowActivate ? QStringLiteral("window activated") : QStringLiteral("window deactivated"))
                 .arg(static_cast<QWidget *>(watched)->internalWinId(), 0, 16));
    return false;
  }
};

// Qt's log records in the test's own output, in order with its records (Qt
// sends them to journald instead when stderr is not a terminal: X11 v11).
void logToTestOutput(QtMsgType type, const QMessageLogContext &context, const QString &message) {
  static QMutex mutex;
  QMutexLocker lock(&mutex);
  std::cout << qFormatLogMessage(type, context, message).toStdString() << std::endl;
}

bool alive(qint64 pid) {
  QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
  if (!stat.open(QIODevice::ReadOnly)) return false;
  const QByteArray text = stat.readAll();
  return text.mid(text.lastIndexOf(')') + 2, 1) != "Z";
}

QString statusField(qint64 pid, const char *field) {
  QFile status(QStringLiteral("/proc/%1/status").arg(pid));
  if (!status.open(QIODevice::ReadOnly)) return {};
  for (const QByteArray &line : status.readAll().split('\n')) {
    if (line.startsWith(QByteArray(field) + ':')) return QString::fromLatin1(line.mid(qstrlen(field) + 1)).trimmed();
  }
  return {};
}

QStringList nvidiaDevices(const QList<qint64> &pids) {
  QStringList devices;
  for (const qint64 pid : pids) {
    QDirIterator fds(QStringLiteral("/proc/%1/fd").arg(pid), QDir::System | QDir::NoDotAndDotDot);
    while (fds.hasNext()) {
      const QString target = QFile::symLinkTarget(fds.next());
      if (target.startsWith(QLatin1String("/dev/nvidia"))) devices.append(QStringLiteral("%1:%2").arg(pid).arg(target));
    }
  }
  return devices;
}

class PageServer : public QTcpServer {
 public:
  PageServer() {
    connect(this, &QTcpServer::newConnection, this, [this] {
      while (QTcpSocket *socket = nextPendingConnection()) {
        connect(socket, &QTcpSocket::readyRead, socket, [socket] {
          const QUrl url(QString::fromLatin1(socket->readAll().split(' ').value(1)));
          const QString name = QUrlQuery(url).queryItemValue(QStringLiteral("name")).toHtmlEscaped();
          // /keys: a focused text field; the title lists the keys the page
          // received and the field's text ("keys:a,C-c,b|ab").
          // /geo: asks for the location; the title shows the answer ("geo:1": denied).
          if (url.path() == QLatin1String("/geo")) {
            const QByteArray geo = "<!doctype html><title>geo:</title><script>navigator.geolocation.getCurrentPosition("
                                   "()=>document.title='geo:ok',e=>document.title='geo:'+e.code,{timeout:3000})</script>";
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: " +
                          QByteArray::number(geo.size()) + "\r\n\r\n" + geo);
            socket->disconnectFromHost();
            return;
          }
          const QByteArray body = url.path() == QLatin1String("/keys") ? QByteArray(
              "<!doctype html><meta charset=utf-8><title>keys:|</title><input id=f>"
              "<script>const seen=[];const show=()=>{document.title='keys:'+seen.join(',')+'|'+f.value};"
              "addEventListener('keydown',e=>{if(['Control','Shift','Alt'].includes(e.key))return;"
              "seen.push((e.ctrlKey?'C-':'')+(e.altKey?'A-':'')+e.key);show()},true);"
              "f.addEventListener('input',show);f.focus()</script>") : QStringLiteral("<!doctype html><meta charset=utf-8><title>%1</title>"
                                                 "<body style='background:#2b6;font:40px sans-serif'><h1>%1</h1>")
                                      .arg(name).toUtf8();
          socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: " +
                        QByteArray::number(body.size()) + "\r\n\r\n" + body);
          socket->disconnectFromHost();
        });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
      }
    });
    CHECK(listen(QHostAddress::LocalHost));
  }
  QUrl url(const QString &host, const QString &name) const {
    return QUrl(QStringLiteral("http://%1:%2/page?name=%3").arg(host).arg(serverPort()).arg(name));
  }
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
  // Short: the IPC socket under it must fit GeckoIpcServer::kMaxSocketPath.
  QTemporaryDir root(QDir::tempPath() + QStringLiteral("/gx-XXXXXX"));
  CHECK(root.isValid());
  const QString base = QFileInfo(root.path()).canonicalFilePath();
  QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, base + QStringLiteral("/settings"));
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, base + QStringLiteral("/settings"));
  app.setOrganizationName(QStringLiteral("DaliNiraTest"));
  app.setApplicationName(QStringLiteral("GeckoX11EmbeddingTest"));
  const QString dataDir = base + QStringLiteral("/data");
  CHECK(QDir().mkpath(dataDir));
  CHECK(QDir().mkpath(base + QStringLiteral("/ipc")) && ::chmod(QFile::encodeName(base + QStringLiteral("/ipc")).constData(), 0700) == 0);
  PageServer pages;
  std::cout << "=== GECKO X11 EMBEDDING (real host, real display) ===" << std::endl;

  BrowserProfileService profileService(dataDir, nullptr, &app);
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
  window->show();

  window->addNewTab(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("Alpha")));
  GeckoEngineView *alpha = geckoView(window, 0);
  CHECK(alpha && waitUntil([&] { return alpha->title() == QStringLiteral("Alpha") && alpha->contentProcessId() > 0; }));
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(alpha); }));
  QJsonObject where = gecko->surface()->inspect();
  std::cout << QJsonDocument(where).toJson(QJsonDocument::Compact).toStdString() << std::endl;
  CHECK(where.value("insideQtTopLevel").toBool() && where.value("viewable").toBool() &&
        !where.value("managedByWindowManager").toBool());
  const QJsonObject geometry = where.value("geometry").toObject();
  CHECK(geometry.value("width").toInt() == alpha->width() && geometry.value("height").toInt() == alpha->height());
  std::cout << "PASS the host window is embedded in the browser window" << std::endl;

  // The host's windows on the real X server: how many the host process owns,
  // how many of them are viewable outside DaliNira's top-level windows, and
  // how many bear the controller's title and each display title.
  auto *x11app = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
  CHECK(x11app && x11app->connection());
  xcb_connection_t *c = x11app->connection();
  struct HostTree {
    int hostWindows = 0, viewableOutside = 0, controllerTitled = 0;
    QList<int> titled;  // per display title asked for
  };
  const auto atom = [c](const char *name) {
    xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(c, xcb_intern_atom(c, 1, std::strlen(name), name), nullptr);
    const xcb_atom_t value = reply ? reply->atom : XCB_ATOM_NONE;
    std::free(reply);
    return value;
  };
  const xcb_atom_t pidAtom = atom("_NET_WM_PID"), netNameAtom = atom("_NET_WM_NAME");
  const auto property = [c](xcb_window_t w, xcb_atom_t name) {
    QByteArray value;
    if (name == XCB_ATOM_NONE) return value;
    xcb_get_property_reply_t *reply =
        xcb_get_property_reply(c, xcb_get_property(c, 0, w, name, XCB_GET_PROPERTY_TYPE_ANY, 0, 1024), nullptr);
    if (reply) value = QByteArray(static_cast<const char *>(xcb_get_property_value(reply)), xcb_get_property_value_length(reply));
    std::free(reply);
    return value;
  };
  const auto scanHost = [&](const QList<QWidget *> &tops, const QList<QByteArray> &displayTitles) {
    const quint32 hostPid = static_cast<quint32>(session->hostPid());
    QList<xcb_window_t> qtTops;
    for (QWidget *top : tops) qtTops.append(static_cast<xcb_window_t>(top->winId()));
    HostTree found;
    found.titled = QList<int>(displayTitles.size(), 0);
    std::function<void(xcb_window_t, bool)> walk = [&](xcb_window_t w, bool insideQt) {
      const QByteArray name = property(w, netNameAtom) + '\n' + property(w, XCB_ATOM_WM_NAME);
      if (name.contains("DaliNira Gecko Host controller")) ++found.controllerTitled;
      for (int i = 0; i < displayTitles.size(); ++i)
        if (property(w, netNameAtom) == displayTitles[i] || property(w, XCB_ATOM_WM_NAME) == displayTitles[i]) ++found.titled[i];
      const QByteArray pid = property(w, pidAtom);
      if (pid.size() == 4 && *reinterpret_cast<const quint32 *>(pid.constData()) == hostPid) {
        ++found.hostWindows;
        xcb_get_window_attributes_reply_t *attributes =
            xcb_get_window_attributes_reply(c, xcb_get_window_attributes(c, w), nullptr);
        if (attributes && attributes->map_state == XCB_MAP_STATE_VIEWABLE && !insideQt) ++found.viewableOutside;
        std::free(attributes);
      }
      xcb_query_tree_reply_t *tree = xcb_query_tree_reply(c, xcb_query_tree(c, w), nullptr);
      if (!tree) return;
      const xcb_window_t *children = xcb_query_tree_children(tree);
      for (int i = 0; i < xcb_query_tree_children_length(tree); ++i) walk(children[i], insideQt || qtTops.contains(w));
      std::free(tree);
    };
    walk(xcb_setup_roots_iterator(xcb_get_setup(c)).data->root, false);
    return found;
  };
  // M3-B8 Phase 1a: the session controller is a windowless chrome document.
  // On the real X server: no window bears the controller's title, exactly one
  // bears the session's display tag, and every viewable window of the host
  // process lies inside DaliNira's window (the embedded display).
  {
    const HostTree found = scanHost({window}, {"DNG-HOST " + session->windowTag().toLatin1()});
    std::cout << "host X windows " << found.hostWindows << ", viewable outside DaliNira " << found.viewableOutside
              << ", titled controller " << found.controllerTitled << ", titled display " << found.titled[0] << std::endl;
    CHECK(found.hostWindows >= 1 && found.viewableOutside == 0 && found.controllerTitled == 0 && found.titled[0] == 1);
    // The host's own report: the controller is no top-level window.
    QJsonObject architecture;
    CHECK(waitUntil([&] {
      QFile log(storage.engineDir(EngineType::Gecko) + QStringLiteral("/host-output.log"));
      if (!log.open(QIODevice::ReadOnly)) return false;
      for (const QByteArray &line : log.readAll().split('\n'))
        if (line.startsWith("DNG-EVENT ") && line.contains("\"ev\":\"session-controller\""))
          architecture = QJsonDocument::fromJson(line.mid(10)).object();
      return !architecture.isEmpty();
    }));
    const QString display = QStringLiteral("chrome://dng/content/display.xhtml");
    CHECK(architecture.value("controller").toString() == QStringLiteral("chrome://dng/content/host.xhtml") &&
          architecture.value("topLevelWindows").toArray() == QJsonArray{display} &&
          architecture.value("displays").toArray() == QJsonArray{display});
    std::cout << "PASS windowless session controller: no controller X window; the display window is the only host window shown, inside DaliNira" << std::endl;
  }
  if (app.arguments().contains(QStringLiteral("--multi-window"))) {
    // M3-B8 Phase 1b: a second browser window and its own display window.
    CHECK(session->supportsMultiWindow());
    QLoggingCategory::setFilterRules(QStringLiteral("dalinira.gecko.surface.debug=true\ndalinira.gecko.x11.debug=true"));
    qSetMessagePattern(QStringLiteral("[%{time yyyy-MM-ddThh:mm:ss.zzz}] %{category}: %{message}"));
    qInstallMessageHandler(logToTestOutput);
    FocusRecorder focusRecorder;
    app.installEventFilter(&focusRecorder);
    QObject::connect(&app, &QApplication::focusChanged, &focusRecorder, [](QWidget *was, QWidget *now) {
      FocusRecorder::record(QStringLiteral("Qt focus: %1 -> %2").arg(FocusRecorder::describe(was), FocusRecorder::describe(now)));
    });
    const QString topOf = QStringLiteral("0x%1 (Qt top-level)");
    const auto embeddedIn = [&](GeckoPresentationSurface *surface, GeckoEngineView *view, BrowserWindow *top) {
      const QJsonObject state = surface->inspect();
      const QJsonArray chain = state.value("parentChain").toArray();
      return surface->isPresenting(view) && state.value("insideQtTopLevel").toBool() && state.value("viewable").toBool() &&
             !state.value("managedByWindowManager").toBool() && !chain.isEmpty() &&
             chain.first().toString() == topOf.arg(top->winId(), 0, 16) &&
             state.value("geometry").toObject().value("width").toInt() == view->width() &&
             state.value("geometry").toObject().value("height").toInt() == view->height();
    };
    FocusRecorder::record(QStringLiteral("opening the second window"));
    BrowserWindow *second = window->openNewWindow(pages.url(QStringLiteral("localhost"), QStringLiteral("Second")));
    CHECK(second && second != window);
    FocusRecorder::record(QStringLiteral("second window 0x%1").arg(second->internalWinId(), 0, 16));
    second->resize(900, 640);
    GeckoEngineView *other = geckoView(second, 0);
    CHECK(other && waitUntil([&] { return other->title() == QStringLiteral("Second") && other->contentProcessId() > 0; }));
    const QString secondId = gecko->hostWindowFor(second);
    GeckoPresentationSurface *secondSurface = gecko->surfaceFor(other);
    CHECK(secondSurface != gecko->surface() && secondSurface->hostWindowId() == secondId &&
          session->view(other->hostTabId())->windowId() == secondId);
    // State of both windows: activation, Qt focus, presentation, X focus.
    const QPointer<BrowserWindow> firstTop(window), secondTop(second);
    const QPointer<GeckoEngineView> alphaView(alpha), secondView(other);
    const QPointer<GeckoPresentationSurface> secondPresentation(secondSurface);
    const auto focusState = [&, firstTop, secondTop, alphaView, secondView, secondPresentation](const QString &step) {
      const auto yes = [](bool value) { return value ? QStringLiteral("yes") : QStringLiteral("no"); };
      if (!firstTop || !secondTop || !alphaView || !secondView || !secondPresentation) {
        FocusRecorder::record(step + QStringLiteral(": (a recorded window or view is gone)"));
        return;
      }
      const QJsonObject x = secondPresentation->inspect();
      FocusRecorder::record(
          QStringLiteral("%1: active window %2; Qt focus %3; first active %4, Alpha focus %5 presented %6; "
                         "second active %7, its view focus %8 presented %9 viewable %10; X input focus %11, on the first page %12, "
                         "on the second page %13; keyboard recovery first %14, second %15")
              .arg(step, FocusRecorder::describe(QApplication::activeWindow()), FocusRecorder::describe(QApplication::focusWidget()),
                   yes(firstTop->isActiveWindow()), yes(alphaView->hasFocus()), yes(gecko->surface()->isPresenting(alphaView)),
                   yes(secondTop->isActiveWindow()), yes(secondView->hasFocus()), yes(secondPresentation->isPresenting(secondView)))
              .arg(yes(x.value("viewable").toBool()), x.value("inputFocus").toString(),
                   yes(gecko->surface()->inspect().value("inputFocusOnEmbedded").toBool()), yes(x.value("inputFocusOnEmbedded").toBool()))
              .arg(QString::fromUtf8(QJsonDocument(gecko->surface()->inspect().value("keyboardRecovery").toObject())
                                         .toJson(QJsonDocument::Compact)),
                   QString::fromUtf8(QJsonDocument(x.value("keyboardRecovery").toObject()).toJson(QJsonDocument::Compact))));
    };
    failureDiagnostics = [&] { focusState(QStringLiteral("at the failed check")); };
    CHECK(waitUntil([&] { return embeddedIn(secondSurface, other, second); }));
    focusState(QStringLiteral("second window embedded"));
    CHECK(waitUntil([&] { return embeddedIn(gecko->surface(), alpha, window); }));
    const QString firstX = gecko->surface()->inspect().value("window").toString();
    const QString secondX = secondSurface->inspect().value("window").toString();
    std::cout << QJsonDocument(secondSurface->inspect()).toJson(QJsonDocument::Compact).toStdString() << std::endl;
    CHECK(!firstX.isEmpty() && !secondX.isEmpty() && firstX != secondX);
    const QList<QByteArray> titles{"DNG-HOST " + session->windowTag().toLatin1(), "DNG-HOST " + session->windowTag(secondId).toLatin1()};
    HostTree found = scanHost({window, second}, titles);
    std::cout << "two windows: host X windows " << found.hostWindows << ", viewable outside DaliNira " << found.viewableOutside
              << ", titled controller " << found.controllerTitled << ", titled displays " << found.titled[0] << "/"
              << found.titled[1] << std::endl;
    CHECK(found.viewableOutside == 0 && found.controllerTitled == 0 && found.titled == (QList<int>{1, 1}));
    std::cout << "PASS a second window shows its own display window, embedded inside it only" << std::endl;

    // A tab switch in the first window leaves the second window's page shown.
    window->addNewTab(pages.url(QStringLiteral("localhost"), QStringLiteral("Beta")));
    GeckoEngineView *beta = geckoView(window, 1);
    CHECK(beta && waitUntil([&] { return beta->title() == QStringLiteral("Beta") && embeddedIn(gecko->surface(), beta, window); }));
    CHECK(embeddedIn(secondSurface, other, second) && session->activeTabId(secondId) == other->hostTabId());
    window->switchTab(window->indexOfEngineView(alpha));
    CHECK(waitUntil([&] { return embeddedIn(gecko->surface(), alpha, window); }) && embeddedIn(secondSurface, other, second));
    std::cout << "PASS tab switches in one window leave the other window's page shown" << std::endl;

    // Keyboard focus across the two windows (X server input focus, read
    // back): the page of the active window's focused view has it, never the
    // other window's page; each window stays active while its page holds it
    // (past Qt's 100 ms deactivation delay, M3-B5).
    const auto dwell = [] {
      QElapsedTimer timer;
      timer.start();
      waitUntil([&] { return timer.elapsed() >= 400; });
    };
    const auto keyboardIn = [&](GeckoPresentationSurface *surface) { return surface->inspect().value("inputFocusOnEmbedded").toBool(); };
    const auto focusWindow = [&](BrowserWindow *top, GeckoEngineView *view, GeckoPresentationSurface *surface,
                                 GeckoPresentationSurface *otherSurface) {
      const QString which = QStringLiteral("0x%1").arg(top->internalWinId(), 0, 16);
      focusState(QStringLiteral("activating ") + which);
      top->activateWindow();
      if (!waitUntil([&] { return top->isActiveWindow(); }, 5000)) {
        std::cout << "a test window did not become the active window (window manager focus policy)" << std::endl;
        CHECK(top->isActiveWindow());
      }
      focusState(QStringLiteral("active, focusing its view, ") + which);
      view->setFocus();
      CHECK(waitUntil([&] { return keyboardIn(surface) && !keyboardIn(otherSurface); }, 5000));
      focusState(QStringLiteral("its page has the keyboard, ") + which);
      dwell();
      CHECK(keyboardIn(surface) && !keyboardIn(otherSurface) && top->isActiveWindow() && view->hasFocus());
    };
    focusWindow(second, other, secondSurface, gecko->surface());
    focusWindow(window, alpha, gecko->surface(), secondSurface);
    focusWindow(second, other, secondSurface, gecko->surface());
    std::cout << "PASS the keyboard follows the active window's page; the other window's page never has it" << std::endl;

    // A browser shortcut typed into one window's page runs that window's
    // action only: Ctrl+T opens a tab there, Ctrl+W closes it there.
    CHECK(waitUntil([&] { return !gecko->shortcutRouter()->hostShortcuts().isEmpty(); }));
    const auto typeInto = [&](const QString &tabId, const QString &key, const QString &code) {
      GeckoRequest *request = session->submit(QStringLiteral("test_key"), {{"tabId", tabId}, {"key", key}, {"code", code},
                                                                         {"modifiers", QJsonArray{QStringLiteral("Control")}}});
      CHECK(waitUntil([&] { return request->isFinished(); }) && request->status() == QStringLiteral("completed"));
    };
    const auto settle = [] {
      for (int i = 0; i < 40; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    };
    for (BrowserWindow *top : {second, window}) {
      BrowserWindow *bystander = top == second ? window : second;
      const QString hostWindow = top == second ? secondId : session->primaryWindowId();
      const int tabs = top->tabCount(), others = bystander->tabCount();
      typeInto(session->activeTabId(hostWindow), QStringLiteral("t"), QStringLiteral("KeyT"));
      CHECK(waitUntil([&] { return top->tabCount() == tabs + 1; }));
      settle();
      CHECK(top->tabCount() == tabs + 1 && bystander->tabCount() == others);
      auto *opened = qobject_cast<GeckoEngineView *>(top->currentEngineView());
      CHECK(opened && waitUntil([&] { return !opened->hostTabId().isEmpty() && session->activeTabId(hostWindow) == opened->hostTabId(); }));
      CHECK(session->view(opened->hostTabId())->windowId() == hostWindow);
      typeInto(opened->hostTabId(), QStringLiteral("w"), QStringLiteral("KeyW"));
      CHECK(waitUntil([&] { return top->tabCount() == tabs; }));
      settle();
      CHECK(top->tabCount() == tabs && bystander->tabCount() == others);
    }
    window->switchTab(window->indexOfEngineView(alpha));
    CHECK(waitUntil([&] { return embeddedIn(gecko->surface(), alpha, window); }) && embeddedIn(secondSurface, other, second));
    std::cout << "PASS shortcuts typed into a window's page run that window's actions only" << std::endl;

    // M3-B8 Phase 1d: live tab transfer on the real display. The same view
    // moves only after the host confirmed it, and is then embedded in its new
    // window only (X11 tree; nothing viewable outside DaliNira).
    CHECK(session->supportsTabMove());
    const auto settledIn = [&](GeckoEngineView *view, BrowserWindow *top) {
      return top->indexOfEngineView(view) >= 0 && session->view(view->hostTabId()) &&
             session->view(view->hostTabId())->windowId() == gecko->hostWindowFor(top) && !top->hasPendingTabTransfer();
    };
    const auto shownIn = [&](GeckoEngineView *view, BrowserWindow *top) {
      top->switchTab(top->indexOfEngineView(view));
      return waitUntil([&] { return embeddedIn(gecko->surfaceFor(view), view, top); });
    };
    const QString betaDocument = session->view(beta->hostTabId())->documentId();
    const qint64 betaPid = beta->contentProcessId();
    CHECK(window->transferTabTo(window->tabInfo(window->indexOfEngineView(beta)).id, second, 1));
    CHECK(waitUntil([&] { return settledIn(beta, second); }, 20000) && shownIn(beta, second));
    CHECK(session->view(beta->hostTabId())->documentId() == betaDocument && beta->contentProcessId() == betaPid);
    CHECK(waitUntil([&] { return embeddedIn(gecko->surface(), alpha, window); }));
    found = scanHost({window, second}, titles);
    CHECK(found.viewableOutside == 0 && found.controllerTitled == 0 && found.titled == (QList<int>{1, 1}));
    CHECK(second->transferTabTo(second->tabInfo(second->indexOfEngineView(beta)).id, window, 1));
    CHECK(waitUntil([&] { return settledIn(beta, window); }, 20000) && shownIn(beta, window));
    CHECK(session->view(beta->hostTabId())->documentId() == betaDocument && shownIn(other, second));
    // Detach to a new window, and back; the new window then closes.
    BrowserWindow *third = BrowserWindow::createWindow(services);
    QPointer<BrowserWindow> detached(third);  // it closes itself once empty
    third->resize(800, 600);
    third->show();
    CHECK(window->transferTabTo(window->tabInfo(window->indexOfEngineView(beta)).id, third, 0));
    CHECK(waitUntil([&] { return settledIn(beta, third); }, 20000) && shownIn(beta, third));
    const QString thirdId = gecko->hostWindowFor(third);
    found = scanHost({window, second, third}, {titles[0], titles[1], "DNG-HOST " + session->windowTag(thirdId).toLatin1()});
    CHECK(found.viewableOutside == 0 && found.controllerTitled == 0 && found.titled == (QList<int>{1, 1, 1}));
    CHECK(third->transferTabTo(third->tabInfo(third->indexOfEngineView(beta)).id, window, 1));
    CHECK(waitUntil([&] { return settledIn(beta, window); }, 20000));
    if (detached && detached->tabCount() > 0) detached->close();
    CHECK(waitUntil([&] { return !detached; }, 15000) && !session->isWindowOpen(thirdId));
    window->switchTab(window->indexOfEngineView(alpha));
    CHECK(waitUntil([&] { return embeddedIn(gecko->surface(), alpha, window); }) && embeddedIn(secondSurface, other, second));
    found = scanHost({window, second}, titles);
    CHECK(found.viewableOutside == 0 && found.titled == (QList<int>{1, 1}));
    std::cout << "PASS live tab transfer: the same page moves between windows and into a new one, embedded only in its window" << std::endl;

    // M3-B8 Phase 1e: the same moves by DaliNira's tab drag gesture on the
    // real display. Mouse events go to DaliNira's own tab strip (as the X
    // server would deliver them), never to the desktop: the strip, the drag
    // controller and its real X pointer grab do the rest. The gesture carries
    // a stand-in; the page moves once, on the drop.
    {
      using dalinira::desktop_tabs::TabDragController;
      BrowserWindow::installTabDragDelegates();
      TabDragController &drag = TabDragController::instance();
      const auto pump = [] { for (int i = 0; i < 10; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 10); };
      const auto mouse = [&](QEvent::Type type, QWidget *target, const QPoint &global, Qt::MouseButtons buttons) {
        QWidget *receiver = QWidget::mouseGrabber() ? QWidget::mouseGrabber() : target;
        QMouseEvent event(type, receiver->mapFromGlobal(global), global, Qt::LeftButton, buttons, Qt::NoModifier);
        QApplication::sendEvent(receiver, &event);
        pump();
      };
      const auto tabCenter = [](BrowserWindow *top, int index) {
        auto *strip = top->tabStrip();
        return strip->mapToGlobal(strip->tabRect(index).center());
      };
      const auto below = [](BrowserWindow *top, const QPoint &from) {
        auto *strip = top->tabStrip();
        return strip->mapToGlobal(QPoint(strip->mapFromGlobal(from).x(),
                                         strip->height() + strip->layoutModel().metrics().verticalDetachThreshold + 60));
      };
      const auto stripAt = [](BrowserWindow *top, int x) {
        auto *strip = top->tabStrip();
        return strip->mapToGlobal(QPoint(x, strip->height() / 2));
      };
      // Press, a few steps past the thresholds, then the given path.
      const auto gesture = [&](BrowserWindow *top, int index, const QList<QPoint> &path, bool cancel = false) {
        const QPoint start = tabCenter(top, index);
        mouse(QEvent::MouseButtonPress, top->tabStrip(), start, Qt::LeftButton);
        for (int step = 1; step <= 4; ++step) mouse(QEvent::MouseMove, top->tabStrip(), start + QPoint(8 * step, 1), Qt::LeftButton);
        CHECK(drag.isActive());
        QPoint last = start + QPoint(32, 4);
        for (const QPoint &point : path) {
          for (int step = 1; step <= 6; ++step)
            mouse(QEvent::MouseMove, top->tabStrip(), last + (point - last) * step / 6, Qt::LeftButton);
          last = point;
        }
        if (cancel) {
          QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
          QApplication::sendEvent(QWidget::mouseGrabber() ? QWidget::mouseGrabber() : top, &escape);
        } else {
          mouse(QEvent::MouseButtonRelease, top->tabStrip(), path.last(), Qt::NoButton);
        }
        pump();
        CHECK(!drag.isActive() && !QWidget::mouseGrabber());
      };
      const QString document = session->view(beta->hostTabId())->documentId();
      const qint64 pid = beta->contentProcessId();
      // Detach by drag.
      const QPoint out = below(window, tabCenter(window, window->indexOfEngineView(beta))) + QPoint(160, 120);
      gesture(window, window->indexOfEngineView(beta), {below(window, tabCenter(window, window->indexOfEngineView(beta))), out});
      BrowserWindow *dragged = nullptr;
      CHECK(waitUntil([&] {
        dragged = qobject_cast<BrowserWindow *>(beta->window());
        return dragged && dragged != window && dragged != second && settledIn(beta, dragged);
      }, 20000));
      CHECK(shownIn(beta, dragged) && session->view(beta->hostTabId())->documentId() == document && beta->contentProcessId() == pid);
      const QString draggedId = gecko->hostWindowFor(dragged);
      found = scanHost({window, second, dragged}, {titles[0], titles[1], "DNG-HOST " + session->windowTag(draggedId).toLatin1()});
      CHECK(found.viewableOutside == 0 && found.controllerTitled == 0 && found.titled == (QList<int>{1, 1, 1}));
      // The keyboard follows the dropped page's window.
      focusWindow(dragged, beta, gecko->surfaceFor(beta), gecko->surface());
      // Cancel (Escape): nothing moves.
      gesture(dragged, 0, {below(dragged, tabCenter(dragged, 0)) + QPoint(80, 60)}, true);
      CHECK(waitUntil([&] { return settledIn(beta, dragged) && dragged->isVisible(); }, 10000));
      // Reattach by drag: the page's only tab drags its window onto the first window's strip.
      gesture(dragged, 0, {below(dragged, tabCenter(dragged, 0)), stripAt(window, 60), stripAt(window, 50)});
      CHECK(waitUntil([&] { return settledIn(beta, window); }, 20000) && shownIn(beta, window));
      CHECK(waitUntil([&] { return !session->isWindowOpen(draggedId); }, 15000));
      CHECK(session->view(beta->hostTabId())->documentId() == document && beta->contentProcessId() == pid);
      // The drop at the strip's left edge (x = 50) made Beta the first tab
      // (the v9 run assumed Alpha stayed first). Tabs are selected by their
      // view from here on, never by a fixed index.
      CHECK(window->indexOfEngineView(beta) == 0 && window->indexOfEngineView(alpha) == 1);
      window->switchTab(window->indexOfEngineView(alpha));
      CHECK(waitUntil([&] { return embeddedIn(gecko->surface(), alpha, window); }) && embeddedIn(secondSurface, other, second));
      found = scanHost({window, second}, titles);
      CHECK(found.viewableOutside == 0 && found.titled == (QList<int>{1, 1}));
      std::cout << "PASS tab drag gestures: detach, cancel and reattach move the same page once, on the drop; no grab left" << std::endl;
    }

    QList<qint64> processes{session->hostPid()};
    for (const auto &process : session->hostProcesses()) processes.append(process.pid);
    const QStringList devices = nvidiaDevices(processes);
    if (!devices.isEmpty()) std::cout << "NVIDIA devices open: " << devices.join(QLatin1Char(' ')).toStdString() << std::endl;
    CHECK(devices.isEmpty());

    // Closing the second window (guarded; no unsaved page): its display
    // window goes away, never shown outside DaliNira; the first stays.
    const xcb_window_t secondWindow = static_cast<xcb_window_t>(secondX.toUInt(nullptr, 16));
    QPointer<BrowserWindow> closing(second);
    failureDiagnostics = nullptr;
    second->close();
    CHECK(waitUntil([&] { return !closing; }, 15000));
    CHECK(!session->isWindowOpen(secondId) && session->windowIds() == QStringList{session->primaryWindowId()});
    CHECK(waitUntil([&] {
      xcb_get_window_attributes_reply_t *attributes =
          xcb_get_window_attributes_reply(c, xcb_get_window_attributes(c, secondWindow), nullptr);
      const bool gone = !attributes;
      std::free(attributes);
      return gone;
    }, 10000));
    found = scanHost({window}, titles);
    std::cout << "after close: host X windows " << found.hostWindows << ", viewable outside DaliNira " << found.viewableOutside
              << ", titled displays " << found.titled[0] << "/" << found.titled[1] << std::endl;
    CHECK(found.viewableOutside == 0 && found.controllerTitled == 0 && found.titled == (QList<int>{1, 0}));
    CHECK(embeddedIn(gecko->surface(), alpha, window));
    std::cout << "PASS closing the second window destroys its display window; the first stays embedded" << std::endl;

    // The last window: guarded shutdown, then the window closes; no process left.
    QList<qint64> tree{session->hostPid()};
    for (const auto &process : session->hostProcesses()) tree.append(process.pid);
    HostExitWatch hostExit(session);
    window->close();
    CHECK(waitUntil([&] { return !window->isVisible(); }, 15000));
    CHECK(waitUntil([&] { return !session->hostIsRunning(); }, 15000));
    for (const qint64 pid : tree) CHECK(waitUntil([&] { return !alive(pid); }, 15000));
    delete window;
    EngineBackend::shutdown();
    std::cout << "PASS the last window shuts the host down; no process left" << std::endl;
    CHECK(hostExit.clean());
    std::cout << "PASS the host process exits cleanly after the guarded shutdown (code 0, no signal)" << std::endl;
    std::cout << "=== ALL GECKO X11 MULTI-WINDOW TESTS PASSED ===" << std::endl;
    return 0;
  }

  window->addNewTab(pages.url(QStringLiteral("localhost"), QStringLiteral("Beta")));
  GeckoEngineView *beta = geckoView(window, 1);
  CHECK(beta && waitUntil([&] { return beta->title() == QStringLiteral("Beta") && beta->contentProcessId() > 0; }));
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(beta) && session->activeTabId() == beta->hostTabId(); }));
  CHECK(!gecko->surface()->isPresenting(alpha) && gecko->surface()->inspect().value("insideQtTopLevel").toBool());
  CHECK(alpha->contentProcessId() != beta->contentProcessId());
  for (const qint64 pid : {alpha->contentProcessId(), beta->contentProcessId()}) {
    CHECK(statusField(pid, "Seccomp") == QStringLiteral("2") && statusField(pid, "NoNewPrivs") == QStringLiteral("1"));
  }
  window->switchTab(0);
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(alpha) && session->activeTabId() == alpha->hostTabId(); }));
  std::cout << "PASS the surface follows the selected tab; sandboxed cross-site processes" << std::endl;

  // A DaliNira page: the Gecko window is not shown over it.
  window->showSettings();
  CHECK(waitUntil([&] { return !gecko->surface()->inspect().value("viewable").toBool(); }));
  window->switchTab(0);
  CHECK(waitUntil([&] { return gecko->surface()->inspect().value("viewable").toBool(); }));
  std::cout << "PASS hidden under DaliNira pages" << std::endl;

  // Keyboard focus. The window must be the active one for Qt to give focus.
  window->activateWindow();
  if (!waitUntil([&] { return window->isActiveWindow(); }, 5000)) {
    std::cout << "the test window did not become the active window (window manager focus policy)" << std::endl;
    CHECK(window->isActiveWindow());
  }
  const auto pageHasKeyboard = [&] { return gecko->surface()->inspect().value("inputFocusOnEmbedded").toBool(); };
  const QString topLevel = QStringLiteral("0x%1").arg(window->winId(), 0, 16);
  const auto qtHasKeyboard = [&] { return gecko->surface()->inspect().value("inputFocus").toString() == topLevel; };
  // Past Qt's 100 ms focus-in delay: the page holding the X11 keyboard must
  // not deactivate the window, or Qt's setFocus() moves no keyboard (M3-B5).
  const auto dwell = [] {
    QElapsedTimer elapsed;
    elapsed.start();
    waitUntil([&] { return elapsed.elapsed() >= 400; });
  };
  alpha->setFocus();
  CHECK(waitUntil(pageHasKeyboard, 5000));
  dwell();
  CHECK(pageHasKeyboard() && window->isActiveWindow() && alpha->hasFocus());
  CHECK(window->triggerBrowserAction(QStringLiteral("navigation.focus_address")));
  CHECK(waitUntil(qtHasKeyboard, 5000));
  alpha->setFocus();
  CHECK(waitUntil(pageHasKeyboard, 5000));
  std::cout << "PASS the page and the address bar take the keyboard in turn" << std::endl;

  const auto type = [&](const QString &key, const QString &code, const QStringList &modifiers) {
    GeckoRequest *request = session->submit(QStringLiteral("test_key"),
                                            {{QStringLiteral("tabId"), session->activeTabId()}, {QStringLiteral("key"), key},
                                             {QStringLiteral("code"), code},
                                             {QStringLiteral("modifiers"), QJsonArray::fromStringList(modifiers)}});
    CHECK(waitUntil([&] { return request->isFinished(); }) && request->status() == QStringLiteral("completed"));
  };
  CHECK(waitUntil([&] { return !gecko->shortcutRouter()->hostShortcuts().isEmpty(); }));
  // Ctrl+Tab from the focused page: the next tab, and the page keeps the keyboard.
  type(QStringLiteral("Tab"), QStringLiteral("Tab"), {QStringLiteral("Control")});
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(beta) && session->activeTabId() == beta->hostTabId(); }));
  CHECK(waitUntil(pageHasKeyboard, 5000));
  dwell();
  CHECK(pageHasKeyboard() && window->isActiveWindow());
  // Ctrl+L from the page: the address bar.
  type(QStringLiteral("l"), QStringLiteral("KeyL"), {QStringLiteral("Control")});
  auto *omnibox = window->findChild<QLineEdit *>(QStringLiteral("omnibox"));
  CHECK(omnibox && waitUntil([&] { return omnibox->hasFocus() && qtHasKeyboard(); }, 5000));
  // Settings takes the keyboard from the page; back on the page, it returns.
  beta->setFocus();
  CHECK(waitUntil(pageHasKeyboard, 5000));
  window->showSettings();
  CHECK(waitUntil([&] { return !pageHasKeyboard(); }, 5000));
  window->switchTab(1);
  CHECK(waitUntil(pageHasKeyboard, 5000));
  // Ctrl+T from the page: one new tab.
  const int tabs = window->tabCount();
  type(QStringLiteral("t"), QStringLiteral("KeyT"), {QStringLiteral("Control")});
  CHECK(waitUntil([&] { return window->tabCount() == tabs + 1; }));
  QThread::msleep(300);
  QCoreApplication::processEvents();
  CHECK(window->tabCount() == tabs + 1);
  auto *opened = qobject_cast<GeckoEngineView *>(window->currentEngineView());
  CHECK(opened && opened != alpha && opened != beta);
  // Ctrl+W from the new tab's page closes it, and only it. On failure the
  // phases, the host's shortcut reports and its close_tab replies are printed.
  QElapsedTimer phase;
  phase.start();
  QStringList trace;
  auto traceShortcuts = QObject::connect(session, &GeckoSession::shortcutPressed, &app,
                                         [&](const QString &tabId, const QString &name, bool) {
    trace << QStringLiteral("%1ms shortcut %2 from %3 (active %4)").arg(phase.elapsed()).arg(name, tabId, session->activeTabId());
  });
  auto traceCloses = QObject::connect(session, &GeckoSession::requestFinished, &app,
                                      [&](const QString &, const QString &status, const QJsonObject &reply) {
    if (reply.value(QStringLiteral("command")) == QLatin1String("close_tab"))
      trace << QStringLiteral("%1ms close_tab %2 %3").arg(phase.elapsed()).arg(status, QString::fromUtf8(QJsonDocument(reply).toJson(QJsonDocument::Compact)));
  });
  CHECK(waitUntil([&] { return !opened->hostTabId().isEmpty() && session->activeTabId() == opened->hostTabId(); }));
  trace << QStringLiteral("%1ms new tab active, document %2, internal page '%3'")
               .arg(phase.elapsed())
               .arg(session->view(opened->hostTabId())->documentId(),
                    session->view(opened->hostTabId())->snapshot().value(QStringLiteral("internalPage")).toString());
  type(QStringLiteral("w"), QStringLiteral("KeyW"), {QStringLiteral("Control")});
  trace << QStringLiteral("%1ms Ctrl+W delivered to the page").arg(phase.elapsed());
  if (!waitUntil([&] { return window->tabCount() == tabs; })) {
    for (const QString &line : trace) std::cout << line.toStdString() << std::endl;
    CHECK(window->tabCount() == tabs);
  }
  QObject::disconnect(traceShortcuts);
  QObject::disconnect(traceCloses);
  QThread::msleep(300);
  QCoreApplication::processEvents();
  CHECK(window->tabCount() == tabs && geckoView(window, 0) == alpha && geckoView(window, 1) == beta);
  window->switchTab(0);
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(alpha); }));
  std::cout << "PASS shortcuts from the focused page; Settings and tab switches move the keyboard" << std::endl;

  // Normal page keys while the page holds the X11 focus: text and Ctrl+C
  // reach the page; a bound shortcut (Ctrl+T) does not.
  alpha->load(QUrl(QStringLiteral("http://127.0.0.1:%1/keys").arg(pages.serverPort())));
  CHECK(waitUntil([&] { return alpha->title() == QStringLiteral("keys:|") && !alpha->isLoading(); }));
  alpha->setFocus();
  CHECK(waitUntil(pageHasKeyboard, 5000));
  type(QStringLiteral("a"), QStringLiteral("KeyA"), {});
  type(QStringLiteral("c"), QStringLiteral("KeyC"), {QStringLiteral("Control")});
  type(QStringLiteral("b"), QStringLiteral("KeyB"), {});
  CHECK(waitUntil([&] { return alpha->title() == QStringLiteral("keys:a,C-c,b|ab"); }));
  CHECK(pageHasKeyboard() && window->tabCount() == tabs);
  // Escape is the page's: no browser action, the page keeps the keyboard.
  type(QStringLiteral("Escape"), QStringLiteral("Escape"), {});
  CHECK(waitUntil([&] { return alpha->title() == QStringLiteral("keys:a,C-c,b,Escape|ab"); }));
  CHECK(pageHasKeyboard() && window->tabCount() == tabs && window->isActiveWindow());
  std::cout << "PASS typing, Ctrl+C and Escape reach the focused page" << std::endl;

  // M3-B6: DaliNira's find bar and permission prompt over the page are native
  // windows stacked above the Gecko window (X11 children of the browser
  // window, bottom to top), also after a tab switch presents the page again.
  auto *x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
  CHECK(x11 && x11->connection());
  const auto stackIndex = [&](xcb_window_t child) {
    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(
        x11->connection(), xcb_query_tree(x11->connection(), static_cast<xcb_window_t>(window->winId())), nullptr);
    int index = -1;
    if (tree) {
      const xcb_window_t *children = xcb_query_tree_children(tree);
      for (int i = 0; i < xcb_query_tree_children_length(tree); ++i)
        if (children[i] == child) index = i;
      std::free(tree);
    }
    return index;
  };
  const auto geckoWindow = [&] {
    return static_cast<xcb_window_t>(gecko->surface()->inspect().value("window").toString().toUInt(nullptr, 16));
  };
  const auto above = [&](QWidget *overlay) {
    const int page = stackIndex(geckoWindow()), mine = stackIndex(static_cast<xcb_window_t>(overlay->winId()));
    if (page < 0 || mine <= page) std::cout << "stacking: page " << page << ", overlay " << mine << std::endl;
    return page >= 0 && mine > page;
  };
  CHECK(window->triggerBrowserAction(QStringLiteral("find.open")));
  auto *findBar = window->findChild<dalinira::desktop_tabs::FindBarWidget *>();
  CHECK(findBar && findBar->isVisible() && waitUntil([&] { return above(findBar); }, 5000));
  window->switchTab(1);
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(beta); }));
  window->switchTab(0);
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(alpha); }) && waitUntil([&] { return above(findBar); }, 5000));
  // Bounded rapid tab changes plus a delayed native raise: do not weaken
  // the original Alpha -> Beta -> Alpha assertion above.
  for (int i = 0; i < 4; ++i) {
    window->switchTab(1);
    window->switchTab(0);
  }
  CHECK(waitUntil([&] { return alpha->isHostSelectionConfirmed() && gecko->surface()->isPresenting(alpha); }));
  CHECK(!gecko->surface()->present(beta));  // a stale inactive callback
  const uint32_t raiseMode = XCB_STACK_MODE_ABOVE;
  auto *raiseError = xcb_request_check(x11->connection(), xcb_configure_window_checked(
      x11->connection(), geckoWindow(), XCB_CONFIG_WINDOW_STACK_MODE, &raiseMode));
  CHECK(!raiseError);
  std::free(raiseError);
  xcb_flush(x11->connection());
  CHECK(waitUntil([&] { return above(findBar); }, 5000));
  CHECK(gecko->surface()->isPresenting(alpha));
  window->hideFindBar();
  CHECK(!findBar->isVisible());
  alpha->load(QUrl(QStringLiteral("http://127.0.0.1:%1/geo").arg(pages.serverPort())));
  auto *prompt = [&]() -> SitePermissionPromptBubble * {
    SitePermissionPromptBubble *found = nullptr;
    waitUntil([&] { found = window->findChild<SitePermissionPromptBubble *>(); return found && found->isVisible(); }, 15000);
    return found;
  }();
  CHECK(prompt && prompt->isVisible() && waitUntil([&] { return above(prompt); }, 5000));
  window->switchTab(1);
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(beta) && !prompt->isVisible(); }));
  window->switchTab(0);
  CHECK(waitUntil([&] { return gecko->surface()->isPresenting(alpha) && prompt->isVisible() && above(prompt); }, 5000));
  // Both existing overlays may be visible. Native correction must preserve
  // their Qt order while keeping the page below both; hiding one leaves
  // the other above the page.
  CHECK(window->triggerBrowserAction(QStringLiteral("find.open")));
  CHECK(findBar->isVisible() && prompt->isVisible() &&
        waitUntil([&] { return above(findBar) && above(prompt); }, 5000));
  window->hideFindBar();
  CHECK(!findBar->isVisible() && prompt->isVisible() && above(prompt));
  emit prompt->choiceMade(SitePermissionChoice::Dismissed);
  CHECK(waitUntil([&] { return alpha->title() == QStringLiteral("geo:1"); }, 10000) && !prompt->isVisible());
  std::cout << "PASS find bar and permission prompt stack above the Gecko page; a dismissed location request is denied" << std::endl;

  QList<qint64> tree{session->hostPid()};
  for (const auto &process : session->hostProcesses()) tree.append(process.pid);
  const QStringList nvidia = nvidiaDevices(tree);
  if (!nvidia.isEmpty()) std::cout << "NVIDIA devices open: " << nvidia.join(QLatin1Char(' ')).toStdString() << std::endl;
  CHECK(nvidia.isEmpty());

  // Closing the window (M3-B4.1): the host shuts down first, guarded (no
  // page here has unsaved changes), and only then does the window close.
  for (const auto &process : session->hostProcesses()) tree.append(process.pid);
  HostExitWatch hostExit(session);
  window->close();
  CHECK(window->isVisible());
  CHECK(waitUntil([&] { return !window->isVisible(); }, 15000));
  // Closed once the host acknowledged the guarded shutdown (Stopping); the
  // host then quits on its own, with every content process.
  CHECK(session->state() == GeckoSession::State::Stopping || !session->hostIsRunning());
  CHECK(waitUntil([&] { return !session->hostIsRunning(); }, 15000));
  for (const qint64 pid : tree) CHECK(waitUntil([&] { return !alive(pid); }, 15000));
  delete window;
  EngineBackend::shutdown();
  std::cout << "PASS window close shuts the host down first, then closes: no process left" << std::endl;
  CHECK(hostExit.clean());
  std::cout << "PASS the host process exits cleanly after the guarded shutdown (code 0, no signal)" << std::endl;
  std::cout << "=== ALL GECKO X11 EMBEDDING TESTS PASSED ===" << std::endl;
  return 0;
}
