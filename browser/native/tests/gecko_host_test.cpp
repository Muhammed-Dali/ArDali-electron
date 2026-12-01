// The real DaliNira Gecko Host (browser/resources/gecko-host on the
// configured development Gecko runtime), run headless: no display connection
// and no GPU access (MOZ_HEADLESS, MOZ_AVOID_OPENGL_ALTOGETHER). Local pages
// only, from a server in this process.
//
// Checks: startup and authentication, cross-site documents in separate
// sandboxed content processes (Fission, seccomp, no_new_privs), no GPU device
// opened by any host process, history, beforeunload guards, a content
// process crash and explicit recovery, guarded shutdown, no process left, and
// no file of the Gecko runtime changed.
//
// Runs only with DALINIRA_GECKO_HOST_TESTS=1 and a usable runtime; otherwise
// it reports why and exits 77 (skipped).

#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QHostAddress>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUrlQuery>

#include <csignal>
#include <functional>
#include <iostream>
#include <sys/stat.h>

#include "engine/gecko/gecko_runtime.h"
#include "engine/gecko/gecko_session.h"
#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
#include <QMouseEvent>
#include <QRegularExpression>
#include <QWidget>
#include "engine/gecko/wayland/gecko_wayland_host_connection.h"
#include "engine/gecko/wayland/gecko_wayland_page_window.h"
#include "engine/gecko/wayland/gecko_wayland_presentation_adapter.h"
#endif

#define CHECK(condition)                                                                    \
  do {                                                                                      \
    if (!(condition)) {                                                                     \
      std::cout << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #condition << std::endl; \
      std::_Exit(1);                                                                        \
    }                                                                                       \
  } while (false)

namespace {

using namespace dalinira::engine;
using View = GeckoSessionView;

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

QJsonObject result(GeckoRequest *request, const QString &status = QStringLiteral("completed")) {
  CHECK(request && waitUntil([&] { return request->isFinished(); }));
  if (request->status() != status)
    std::cout << request->status().toStdString() << " "
              << QJsonDocument(request->result()).toJson(QJsonDocument::Compact).toStdString() << std::endl;
  CHECK(request->status() == status);
  return request->result();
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

// Devices of a GPU any of the processes has open.
QStringList gpuDevices(const QList<qint64> &pids) {
  QStringList devices;
  for (const qint64 pid : pids) {
    QDirIterator fds(QStringLiteral("/proc/%1/fd").arg(pid), QDir::System | QDir::NoDotAndDotDot);
    while (fds.hasNext()) {
      const QString target = QFile::symLinkTarget(fds.next());
      if (target.startsWith(QLatin1String("/dev/nvidia")) || target.startsWith(QLatin1String("/dev/dri/")))
        devices.append(QStringLiteral("%1:%2").arg(pid).arg(target));
    }
  }
  return devices;
}

// Path, size, mtime and ctime of every entry of the runtime.
QStringList metadata(const QString &directory) {
  QStringList entries;
  QDirIterator it(directory, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                  QDirIterator::Subdirectories);
  while (it.hasNext()) {
    const QString path = it.next();
    struct stat st {};
    if (::lstat(QFile::encodeName(path).constData(), &st) != 0) continue;
    entries.append(QStringLiteral("%1 %2 %3.%4 %5.%6")
                       .arg(path)
                       .arg(st.st_size)
                       .arg(st.st_mtim.tv_sec)
                       .arg(st.st_mtim.tv_nsec)
                       .arg(st.st_ctim.tv_sec)
                       .arg(st.st_ctim.tv_nsec));
  }
  entries.sort();
  return entries;
}

// Local test pages: /page?name=N, /dirty?name=N with a beforeunload handler,
// and /keys: a focused text field; the title lists the keys the page received
// and the field's text ("keys:a,b,C-c|ab").
class PageServer : public QTcpServer {
 public:
  PageServer() {
    connect(this, &QTcpServer::newConnection, this, [this] {
      while (QTcpSocket *socket = nextPendingConnection()) {
        connect(socket, &QTcpSocket::readyRead, socket, [socket] {
          const QByteArray request = socket->readAll();
          const QUrl url(QString::fromLatin1(request.split(' ').value(1)));
          const QString name = QUrlQuery(url).queryItemValue(QStringLiteral("name")).toHtmlEscaped();
          const bool dirty = url.path() == QLatin1String("/dirty");
          // /slow: never finishes loading (the socket stays open).
          if (url.path() == QLatin1String("/slow")) {
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n\r\n<!doctype html><title>slow</title>");
            socket->flush();
            return;
          }
          // /live: one live document: a token of its own, the keys it got and
          // whether the site's cookie existed when it loaded
          // ("live:NAME:TOKEN:KEYS:cCOOKIE"). /geo asks for the location.
          if (url.path() == QLatin1String("/live") || url.path() == QLatin1String("/geo")) {
            const QByteArray page = url.path() == QLatin1String("/geo")
                ? QByteArray("<!doctype html><title>geo:</title><script>navigator.geolocation.getCurrentPosition("
                             "()=>document.title='geo:ok',e=>document.title='geo:'+e.code,{timeout:60000})</script>")
                : "<!doctype html><meta charset=utf-8><title>live</title><script>"
                  "const had=document.cookie.includes('dng=1');document.cookie='dng=1; path=/';"
                  "const tok=Math.random().toString(36).slice(2,8);let n=0;"
                  "const show=()=>document.title='live:" + name.toUtf8() + ":'+tok+':'+n+':c'+(had?1:0);"
                  "addEventListener('keydown',e=>{if(!['Control','Shift','Alt'].includes(e.key)){n++;show()}},true);show()</script>";
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: " +
                          QByteArray::number(page.size()) + "\r\n\r\n" + page);
            socket->disconnectFromHost();
            return;
          }
          const QByteArray body = url.path() == QLatin1String("/keys") ? QByteArray(
              "<!doctype html><meta charset=utf-8><title>keys:|</title><input id=f>"
              "<script>const seen=[];const show=()=>{document.title='keys:'+seen.join(',')+'|'+f.value};"
              "addEventListener('keydown',e=>{if(['Control','Shift','Alt'].includes(e.key))return;"
              "seen.push((e.ctrlKey?'C-':'')+(e.altKey?'A-':'')+e.key);show()},true);"
              "f.addEventListener('input',show);f.focus()</script>") : QStringLiteral("<!doctype html><meta charset=utf-8><title>%1</title><h1>%1</h1>%2")
                                      .arg(name, dirty ? QStringLiteral("<input id=f><script>"
                                                                        "addEventListener('beforeunload',e=>{e.preventDefault();e.returnValue=''});"
                                                                        "addEventListener('keydown',()=>{document.title+=':activated'},{once:true});"
                                                                        "f.focus()</script>")
                                                       : QString())
                                      .toUtf8();
          socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\nContent-Length: " +
                        QByteArray::number(body.size()) + "\r\n\r\n" + body);
          socket->disconnectFromHost();
        });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        sockets.append(socket);
      }
    });
    CHECK(listen(QHostAddress::LocalHost));
  }
  QList<QPointer<QTcpSocket>> sockets;
  QUrl url(const QString &host, const QString &path, const QString &name) const {
    return QUrl(QStringLiteral("http://%1:%2%3?name=%4").arg(host).arg(serverPort()).arg(path, name));
  }
};

void loaded(View *view, const QString &name) {
  CHECK(waitUntil([&] { return view->title() == name && !view->isLoading() && view->contentProcessId() > 0; }));
}

// M3-B8 Phase 1c: move_tab (tab-move-v1) on the real host. A move keeps the
// live document, its browsing context and group, content process, session
// history, zoom, cookies, permanent key and sandbox; the tab's listeners follow
// it and nothing is left behind. Unsafe moves are refused and change nothing;
// a failed swap leaves the tab where it was; racing commands stay consistent.
int runTabMove(GeckoSession &session, PageServer &pages, const QString &hostLog) {
  CHECK(session.supportsMultiWindow() && session.supportsTabMove());
  const QString w1 = session.primaryWindowId();
  const auto facts = [&] { return result(session.submit(QStringLiteral("test_windows"))).value("data").toObject(); };
  const auto display = [&](const QJsonObject &all, const QString &windowId) {
    for (const QJsonValue &value : all.value("displays").toArray())
      if (value.toObject().value("windowId").toString() == windowId) return value.toObject();
    return QJsonObject{};
  };
  const auto detail = [&](const QString &tabId, QString *windowId = nullptr) {
    for (const QJsonValue &value : facts().value("displays").toArray())
      for (const QJsonValue &tab : value.toObject().value("details").toArray())
        if (tab.toObject().value("tabId").toString() == tabId) {
          if (windowId) *windowId = value.toObject().value("windowId").toString();
          return tab.toObject();
        }
    return QJsonObject{};
  };
  const auto refused = [&](GeckoRequest *request) {
    const QString code = result(request, QStringLiteral("rejected")).value("code").toString();
    std::cout << "refused: " << code.toStdString() << " at " << QDateTime::currentMSecsSinceEpoch() << std::endl;
    return code;
  };
  const auto hostOwned = [&](qint64 pid) {
    if (pid <= 0 || !alive(pid)) return false;
    for (const auto &process : session.hostProcesses()) if (process.pid == pid) return true;
    return false;
  };
  const auto key = [&](View *view, const QString &text) {
    result(session.submit(QStringLiteral("test_key"), {{"tabId", view->tabId()}, {"key", text}, {"code", "Key" + text.toUpper()},
                                                      {"modifiers", QJsonArray{}}}));
  };
  const auto live = [](View *view) { return view->title().split(QLatin1Char(':')); };  // live:NAME:TOKEN:KEYS:cCOOKIE
  QList<QJsonObject> events;
  QObject::connect(&session, &GeckoSession::eventReceived, [&](const QJsonObject &event) { events.append(event); });
  const auto count = [&](const QString &type, const QString &tabId, int from = 0) {
    int n = 0;
    for (int i = from; i < events.size(); ++i)
      if (events[i].value("type").toString() == type && events[i].value("tabId").toString() == tabId) ++n;
    return n;
  };

  // Window 1: tab A (live document with history, zoom, a cookie, typed keys)
  // and tab B on another site. Window 2: its own first tab F.
  View *a = session.view(session.activeTabId());
  result(a->load(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/live"), QStringLiteral("one"))));
  CHECK(waitUntil([&] { return a->title().startsWith(QLatin1String("live:one:")) && !a->isLoading(); }));
  result(a->load(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/live"), QStringLiteral("two"))));
  CHECK(waitUntil([&] { return a->title().startsWith(QLatin1String("live:two:")) && a->canGoBack() && !a->isLoading(); }));
  CHECK(live(a).value(4) == QStringLiteral("c1"));
  CHECK(qAbs(result(a->setZoom(1.5)).value("zoom").toDouble() - 1.5) < 0.01);
  key(a, QStringLiteral("x"));
  CHECK(waitUntil([&] { return live(a).value(3) == QStringLiteral("1"); }));
  const QString token = live(a).value(2);
  View *b = session.view(result(session.createView(pages.url(QStringLiteral("localhost"), QStringLiteral("/page"), QStringLiteral("Beta")), false))
                             .value("tabId").toString());
  loaded(b, QStringLiteral("Beta"));
  QString w2;
  result(session.createWindow(&w2));
  CHECK(session.isWindowOpen(w2));
  const QString f = session.activeTabId(w2);
  CHECK(!f.isEmpty() && session.view(f)->windowId() == w2);
  QString where;
  const QJsonObject before = detail(a->tabId(), &where);
  CHECK(where == w1 && before.value("progressListeners").toInt() == 1 && before.value("active").toBool());
  CHECK(before.value("pid").toInteger() == a->contentProcessId() && qAbs(before.value("zoom").toDouble() - 1.5) < 0.01);
  CHECK(before.value("historyCount").toInt() == 2 && before.value("historyIndex").toInt() == 1);
  std::cout << "PASS fixture: a live tab with history, zoom, a cookie and typed keys; a second window" << std::endl;

  // The move: the same live document, now in window 2.
  const int mark = events.size();
  const QJsonObject ack = result(a->moveToWindow(w2));
  CHECK(ack.value("windowId").toString() == w2 && ack.value("documentId").toString() == before.value("documentId").toString());
  CHECK(a->windowId() == w2 && session.activeTabId(w2) == a->tabId() && session.activeTabId(w1) == b->tabId());
  CHECK(count(QStringLiteral("tab-moved"), a->tabId(), mark) == 1);
  const QJsonObject after = detail(a->tabId(), &where);
  CHECK(where == w2 && after.value("embedderInDisplay").toBool() && after.value("active").toBool());
  for (const char *field : {"browsingContextId", "groupId", "documentId", "pid", "remoteType", "historyIndex", "historyCount",
                            "userContextId", "permanentKey"})
    CHECK(after.value(QLatin1String(field)) == before.value(QLatin1String(field)));
  CHECK(qAbs(after.value("zoom").toDouble() - 1.5) < 0.01 && after.value("progressListeners").toInt() == 1);
  CHECK(hostOwned(a->contentProcessId()) && statusField(a->contentProcessId(), "Seccomp") == QStringLiteral("2") &&
        statusField(a->contentProcessId(), "NoNewPrivs") == QStringLiteral("1"));
  QJsonObject all = facts();
  CHECK(display(all, w1).value("tabs").toArray() == QJsonArray{b->tabId()} && display(all, w1).value("browsers").toInt() == 1);
  if (display(all, w2).value("browsers").toInt() != 2) std::cout << QJsonDocument(display(all, w2)).toJson(QJsonDocument::Compact).constData() << std::endl;
  // Tabs are listed in the order the host created them.
  CHECK(display(all, w2).value("tabs").toArray() == (QJsonArray{a->tabId(), f}) && display(all, w2).value("browsers").toInt() == 2);
  // Still the same live document: its token, and keys typed in its new window reach it.
  CHECK(live(a).value(2) == token && live(a).value(3) == QStringLiteral("1"));
  key(a, QStringLiteral("y"));
  CHECK(waitUntil([&] { return live(a).value(3) == QStringLiteral("2") && live(a).value(2) == token; }));
  std::cout << "PASS move: the same live document, browsing context, group, process (sandboxed), history, zoom and permanent key; nothing left behind" << std::endl;

  // Its listeners followed it: one load, one stop report, for this tab only;
  // history goes back and forth; the cookie is still the tab's.
  int at = events.size();
  result(a->back());
  CHECK(waitUntil([&] { return a->title().startsWith(QLatin1String("live:one:")) && !a->isLoading(); }));
  CHECK(waitUntil([&] { return count(QStringLiteral("progress"), a->tabId(), at) > 0; }));
  result(a->forward());
  CHECK(waitUntil([&] { return a->title().startsWith(QLatin1String("live:two:")) && !a->isLoading(); }));
  at = events.size();
  result(a->reload());
  CHECK(waitUntil([&] { return a->title().startsWith(QLatin1String("live:two:")) && live(a).value(2) != token && !a->isLoading(); }));
  CHECK(live(a).value(4) == QStringLiteral("c1"));
  CHECK(waitUntil([&] {
    int stops = 0;
    for (int i = at; i < events.size(); ++i)
      if (events[i].value("type") == QLatin1String("progress") && events[i].value("tabId") == a->tabId() &&
          events[i].value("phase") == QLatin1String("stop")) ++stops;
    return stops == 1;
  }));
  for (int i = 0; i < 40; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
  int stops = 0;
  for (int i = at; i < events.size(); ++i)
    if (events[i].value("type") == QLatin1String("progress") && events[i].value("tabId") == a->tabId() &&
        events[i].value("phase") == QLatin1String("stop")) ++stops;
  CHECK(stops == 1 && count(QStringLiteral("progress"), b->tabId(), at) == 0 && detail(a->tabId()).value("progressListeners").toInt() == 1);
  std::cout << "PASS listeners follow the tab once: progress, history, reload and cookies in its new window" << std::endl;

  // DaliNira has observed the tab's current document (moves are bound to it).
  const auto settled = [&](View *view) {
    QString host;
    const bool same = waitUntil([&] {
      host = detail(view->tabId()).value("documentId").toString();
      return !view->documentId().isEmpty() && view->documentId() == host;
    });
    if (!same) std::cout << "native " << view->documentId().toStdString() << " host " << host.toStdString() << std::endl;
    CHECK(same);
  };

  // Refused moves change nothing.
  settled(a);
  const QJsonObject stable = facts();
  const QString unknown = QStringLiteral("win-") + QString(32, QLatin1Char('e'));
  CHECK(refused(a->moveToWindow(w2)) == QStringLiteral("same-window"));
  CHECK(refused(a->moveToWindow(unknown)) == QStringLiteral("unknown-window"));
  CHECK(refused(a->moveToWindow(QStringLiteral("win-XYZ"))) == QStringLiteral("invalid-argument"));
  CHECK(refused(session.submit(QStringLiteral("move_tab"), {{"tabId", a->tabId()}, {"windowId", w1}, {"documentId", "1"},
                                                           {"activate", true}})) == QStringLiteral("stale-document"));
  CHECK(refused(session.submit(QStringLiteral("move_tab"), {{"tabId", a->tabId()}, {"windowId", w1}, {"documentId", a->documentId()},
                                                           {"activate", "yes"}})) == QStringLiteral("invalid-argument"));
  CHECK(refused(session.submit(QStringLiteral("move_tab"), {{"tabId", a->tabId()}, {"windowId", w1}, {"documentId", a->documentId()},
                                                           {"activate", true}, {"url", "https://example.com/"}})) ==
        // The host refuses an unknown field before it binds the tab, so its
        // error names no tab, and the session refuses that reply as well.
        QStringLiteral("invalid-reply"));
  CHECK(refused(session.submit(QStringLiteral("move_tab"), {{"tabId", QStringLiteral("tab-") + QString(32, QLatin1Char('f'))},
                                                           {"windowId", w1}, {"documentId", "1"}, {"activate", true}})) ==
        QStringLiteral("invalid-reply"));  // likewise: an unknown tab is named in no reply
  // A tab still loading.
  b->load(pages.url(QStringLiteral("localhost"), QStringLiteral("/slow"), QString()));
  CHECK(waitUntil([&] { return b->isLoading(); }));
  CHECK(refused(b->moveToWindow(w2)) == QStringLiteral("tab-busy"));
  result(b->stop());
  CHECK(waitUntil([&] { return !b->isLoading(); }));
  // A permission request waiting for DaliNira.
  QString permission;
  QObject::connect(b, &View::permissionRequested, [&](const QString &id, const QString &, const QUrl &, const QString &) { permission = id; });
  result(b->load(pages.url(QStringLiteral("localhost"), QStringLiteral("/geo"), QString())));
  CHECK(waitUntil([&] { return !permission.isEmpty(); }));
  CHECK(refused(b->moveToWindow(w2)) == QStringLiteral("permission-pending"));
  result(b->answerPermission(permission, false));
  CHECK(waitUntil([&] { return b->title() == QStringLiteral("geo:1"); }));
  // A crashed tab.
  const qint64 victim = b->contentProcessId();
  CHECK(::kill(static_cast<pid_t>(victim), SIGKILL) == 0);
  CHECK(waitUntil([&] { return b->lifecycleState() == View::State::Crashed; }));
  CHECK(refused(b->moveToWindow(w2)) == QStringLiteral("recovery-required"));
  CHECK(count(QStringLiteral("content-crashed"), a->tabId()) == 0);
  result(b->recoverDocument());
  CHECK(waitUntil([&] { return b->lifecycleState() != View::State::Crashed && b->contentProcessId() > 0 && !b->isLoading(); }));
  settled(b);
  // A closed window.
  QString w3;
  result(session.createWindow(&w3));
  result(session.closeWindow(w3));
  CHECK(refused(a->moveToWindow(w3)) == QStringLiteral("unknown-window"));
  CHECK(display(facts(), w2) == display(stable, w2) && a->windowId() == w2);
  std::cout << "PASS refused: same, unknown, closed or malformed window, stale document, extra field, loading, permission prompt, crashed" << std::endl;

  // A failed swap (fault injection, tests only) leaves the tab where it was,
  // unchanged, with its listeners and nothing left behind; a failure after
  // the swap completes the move consistently.
  settled(a);
  settled(b);
  for (const char *fault : {"placeholder", "before-swap", "skip-swap"}) {
    const QJsonObject kept = detail(a->tabId());
    const int moves = count(QStringLiteral("tab-moved"), a->tabId());
    result(session.submit(QStringLiteral("test_move_fault"), {{"tabId", a->tabId()}, {"fault", QLatin1String(fault)}}));
    CHECK(refused(a->moveToWindow(w1)) == QStringLiteral("move-failed"));
    QString in;
    CHECK(detail(a->tabId(), &in) == kept && in == w2 && a->windowId() == w2 && count(QStringLiteral("tab-moved"), a->tabId()) == moves);
    CHECK(display(facts(), w1).value("browsers").toInt() == 1 && display(facts(), w2).value("browsers").toInt() == 2);
    const int mark2 = events.size();
    const QString previous = live(a).value(2);
    key(a, QStringLiteral("z"));
    result(a->reload());
    CHECK(waitUntil([&] { return a->title().startsWith(QLatin1String("live:two:")) && live(a).value(2) != previous &&
                                 !a->isLoading() && count(QStringLiteral("progress"), a->tabId(), mark2) > 0; }));
    settled(a);
    std::cout << "PASS a move failing at '" << fault << "' leaves the tab in its window, intact and listening" << std::endl;
  }
  {
    const QJsonObject moving = detail(a->tabId());
    result(session.submit(QStringLiteral("test_move_fault"), {{"tabId", a->tabId()}, {"fault", "after-swap"}}));
    result(a->moveToWindow(w1, false));
    QString in;
    const QJsonObject done = detail(a->tabId(), &in);
    CHECK(in == w1 && a->windowId() == w1 && done.value("browsingContextId") == moving.value("browsingContextId") &&
          done.value("documentId") == moving.value("documentId") && done.value("progressListeners").toInt() == 1);
    // Not selected: window 1 keeps B; window 2 selects its remaining tab.
    CHECK(session.activeTabId(w1) == b->tabId() && !done.value("active").toBool() && session.activeTabId(w2) == f);
    CHECK(display(facts(), w1).value("browsers").toInt() == 2 && display(facts(), w2).value("browsers").toInt() == 1);
    std::cout << "PASS a failure after the swap completes the move consistently (unselected in its new window)" << std::endl;
  }

  // Races: commands sent back to back, before any reply.
  {
    GeckoRequest *first = a->moveToWindow(w2);
    GeckoRequest *second = a->moveToWindow(w2);
    result(first);
    CHECK(refused(second) == QStringLiteral("same-window") && a->windowId() == w2);
    // A close of the source window bound to documents from before the move.
    const QJsonObject staleSource = session.documentSnapshot(w2);
    GeckoRequest *move = a->moveToWindow(w1);
    GeckoRequest *close = session.closeWindow(w2, true, staleSource);
    result(move);
    CHECK(refused(close) == QStringLiteral("stale-document") && session.isWindowOpen(w2) && a->windowId() == w1);
    // A move into a window that is closing.
    QString w4;
    result(session.createWindow(&w4));
    GeckoRequest *closing = session.closeWindow(w4);
    GeckoRequest *into = a->moveToWindow(w4);
    result(closing);
    CHECK(refused(into) == QStringLiteral("unknown-window") && a->windowId() == w1 && !session.isWindowOpen(w4));
    // A move and a close of the same tab: the close follows the tab.
    View *c = session.view(result(session.createView(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/page"), QStringLiteral("Gamma")), false))
                               .value("tabId").toString());
    loaded(c, QStringLiteral("Gamma"));
    settled(c);
    GeckoRequest *cMove = c->moveToWindow(w2);
    GeckoRequest *cClose = c->close();
    result(cMove);
    result(cClose);
    CHECK(waitUntil([&] { return !session.view(c->tabId()) || c->lifecycleState() == View::State::Closed; }));
    CHECK(display(facts(), w2).value("browsers").toInt() == 1);
    std::cout << "PASS races: a second move, a stale window close, a move into a closing window, move then close" << std::endl;
  }

  // Guarded close follows the moved tab: an unsaved page with user activation
  // moved into window 2 makes closing window 2 need confirmation, bound to that document.
  View *d = session.view(result(session.createView(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/dirty"), QStringLiteral("Dirty")), true))
                             .value("tabId").toString());
  loaded(d, QStringLiteral("Dirty"));
  CHECK(waitUntil([&] { return d->hasBeforeUnload(); }));
  key(d, QStringLiteral("x"));
  CHECK(waitUntil([&] { return d->title() == QStringLiteral("Dirty:activated"); }));
  result(a->setEngineActive(true));
  settled(d);
  result(d->moveToWindow(w2, false));
  CHECK(d->windowId() == w2);
  const QJsonObject w2Documents = session.documentSnapshot(w2);
  CHECK(w2Documents.contains(d->tabId()) && w2Documents.value(d->tabId()).toString() == d->documentId());
  const QJsonObject reply = result(session.closeWindow(w2), QStringLiteral("rejected"));
  CHECK(reply.value("code").toString() == QStringLiteral("beforeunload-confirmation-required") &&
        reply.value("documents").toObject() == w2Documents && session.isWindowOpen(w2));
  CHECK(result(d->close(), QStringLiteral("rejected")).value("code").toString() == QStringLiteral("beforeunload-confirmation-required"));
  std::cout << "PASS guarded close applies to a moved unsaved page in its new window" << std::endl;

  // The last tab of a window moves out: the window keeps an empty tab of its own.
  result(session.view(f)->moveToWindow(w1, false));
  result(d->close(true, d->documentId()));
  CHECK(waitUntil([&] { return !session.view(d->tabId()); }));
  CHECK(waitUntil([&] { return !session.activeTabId(w2).isEmpty() && session.view(session.activeTabId(w2)) &&
                               session.view(session.activeTabId(w2))->windowId() == w2; }));
  CHECK(display(facts(), w2).value("tabs").toArray().size() == 1 && display(facts(), w2).value("browsers").toInt() == 1);
  std::cout << "PASS a window whose last tab moved out keeps an empty tab of its own" << std::endl;

  // The moved tab's crash listener moved with it, once: its crash is
  // reported once, for it alone, and it recovers in its new window.
  {
    const int mark3 = events.size();
    const qint64 moved = a->contentProcessId();
    CHECK(moved > 0 && moved != b->contentProcessId());
    CHECK(::kill(static_cast<pid_t>(moved), SIGKILL) == 0);
    CHECK(waitUntil([&] { return a->lifecycleState() == View::State::Crashed; }));
    for (int i = 0; i < 40; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    CHECK(count(QStringLiteral("content-crashed"), a->tabId(), mark3) == 1 && count(QStringLiteral("content-crashed"), b->tabId(), mark3) == 0);
    result(a->recoverDocument());
    CHECK(waitUntil([&] { return a->lifecycleState() != View::State::Crashed && a->contentProcessId() > 0 && !a->isLoading(); }));
    CHECK(a->windowId() == w1 && detail(a->tabId()).value("embedderInDisplay").toBool());
    settled(a);  // the recovered document, observed (shutdown is bound to it)
    std::cout << "PASS the moved tab's crash is reported once, for it alone; it recovers in its new window" << std::endl;
  }

  // Guarded shutdown; no process left.
  QList<qint64> tree{session.hostPid()};
  for (const auto &process : session.hostProcesses()) tree.append(process.pid);
  CHECK(gpuDevices(tree).isEmpty());
  result(session.shutdown());
  const QJsonObject cleanup = session.stopHost(10000);
  CHECK(cleanup.value("leftoversKilled").toArray().isEmpty());
  for (const qint64 pid : tree) CHECK(waitUntil([&] { return !alive(pid); }, 15000));
  for (const auto &socket : pages.sockets) if (socket) socket->abort();
  std::cout << "PASS guarded shutdown; no host process left" << std::endl;
  return 0;
}

void checkUboFiltering(GeckoSession &session, const QString &logPath, bool blocked,
                       bool control = false, bool blockContent = false) {
  auto *view = session.view(session.activeTabId());
  CHECK(view);
  const QString host = control ? QStringLiteral("lang-password-ubo-control.invalid")
                               : QStringLiteral("lang-password-ubo.invalid");
  const QString fixture = control ? QStringLiteral("seed-blocking-control") : QStringLiteral("seed-blocking-fixture");
  const auto requests = QObject::connect(view, &View::networkRequested, view, [view, host](const QJsonObject &request) {
    const QUrl target(request.value("url").toString());
    view->answerNetwork(request.value("networkId").toString(),
                        target.host() == host ? QStringLiteral("allow") : QStringLiteral("block"));
  });
  const QString expected = QStringLiteral("ubo-fixture:%1:%2").arg(!blockContent).arg(!blocked);
  QElapsedTimer deadline;
  deadline.start();
  bool passed = false;
  do {
    const auto seeded = result(session.submit(QStringLiteral("test_ubo_ui"), {{"operation", fixture}}));
    const QUrl url(seeded.value("data").toObject().value("url").toString());
    CHECK(url.host() == host);
    const QString before = view->documentId();
    result(view->load(url));
    CHECK(waitUntil([&] {
      return view->documentId() != before && !view->isLoading() &&
             view->title().startsWith(QLatin1String("ubo-fixture:"));
    }, 10000));
    passed = view->title() == expected;
    std::cout << "INFO cached filtering fixture title=" << view->title().toStdString()
              << " badge=" << view->extensionAction().value("badge").toString().toStdString() << std::endl;
  } while (!passed && deadline.elapsed() < 15000);
  if (!passed) {
    QFile log(logPath);
    if (log.open(QIODevice::ReadOnly)) std::cout << log.readAll().toStdString() << std::endl;
  }
  CHECK(passed);
  if (blocked) {
    const QString count = blockContent ? QStringLiteral("2") : QStringLiteral("1");
    CHECK(waitUntil([&] { return view->extensionAction().value("badge").toString() == count; },
                    10000));
  }
  QObject::disconnect(requests);
}

}  // namespace

int runUboPreinstall(const GeckoRuntimePaths &paths, const QString &base, const QStringList &runtimeBefore,
                     const QString &greDirectory, const QString &replacementXpi, const QString &unsignedXpi) {
  const QString profileDir = base + QStringLiteral("/ubo-profile");
  CHECK(QDir().mkpath(profileDir));
  CHECK(::chmod(QFile::encodeName(profileDir).constData(), 0700) == 0);

  const auto startSession = [&](GeckoSession &session, const QString &logName, const QString &testXpi = {}) {
    GeckoSession::Config cfg;
    cfg.runtime = paths;
    cfg.runtimeRoot = base + QStringLiteral("/runtime");
    cfg.ipcRoot = base + QStringLiteral("/ipc");
    cfg.display = GeckoHostProcess::Display::Headless;
    cfg.profileDirectory = profileDir;
    cfg.networkFilter = true;
    cfg.testInput = true;
    cfg.testExtensionXpi = testXpi;
    cfg.logFile = base + QLatin1Char('/') + logName;
    QString error;
    if (!session.start(cfg, &error)) std::cout << error.toStdString() << std::endl;
    CHECK(session.hostPid() > 0);
    CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }, 60000));
    CHECK(session.protocol() == 3 && !session.views().isEmpty());
    CHECK(waitUntil([&] { return !session.views().first()->documentId().isEmpty(); }, 15000));
  };
  const auto inspect = [](GeckoSession &session, const QString &operation, int timeoutMs = 15000) {
    return result(session.submit(QStringLiteral("test_ubo_ui"), {{QStringLiteral("operation"), operation}}, timeoutMs))
        .value(QStringLiteral("data")).toObject();
  };
  const auto applyPrivacy = [](GeckoSession &session, const QJsonArray &cookieDefaults = {}) {
    CHECK(session.supportsPrivacySiteOverrides() && session.supportsCookieNotices());
    const auto response = result(session.submit(QStringLiteral("set_privacy_policy"), {
        {"fingerprinting", true}, {"exemptSites", QJsonArray{}}, {"strictSites", QJsonArray{}},
        {"cookieBlockSites", QJsonArray{}}, {"cookieAllowSites", QJsonArray{}},
        {"scriptBlockSites", QJsonArray{}}, {"scriptAllowSites", QJsonArray{}},
        {"cookieDefaultSites", cookieDefaults}, {"hideCookieNotices", true}}));
    CHECK(response.value(QStringLiteral("data")).toObject().value(QStringLiteral("fingerprinting")).toBool());
  };
  const auto checkCookieDefaults = [&](GeckoSession &session) {
    auto *view = session.view(session.activeTabId());
    CHECK(view);
    const QString host = QStringLiteral("lang-password-cookie.invalid");
    applyPrivacy(session, {host});
    const auto network = QObject::connect(view, &View::networkRequested, view, [view, host](const QJsonObject &request) {
      const QUrl url(request.value("url").toString());
      view->answerNetwork(request.value("networkId").toString(),
                          url.host() == host ? QStringLiteral("allow") : QStringLiteral("block"));
    });
    const auto probe = [&](const QString &policy, const QString &expected) {
      result(session.submit(QStringLiteral("set_cookie_policy"), {{"policy", policy}}));
      const QUrl url(inspect(session, QStringLiteral("seed-cookie-fixture")).value("url").toString());
      CHECK(url.host() == host);
      const QString before = view->documentId();
      result(view->load(url));
      CHECK(waitUntil([&] {
        return view->documentId() != before && !view->isLoading() &&
               view->title().startsWith(QLatin1String("cookie-fixture:"));
      }, 10000));
      CHECK(view->title() == expected);
    };
    probe(QStringLiteral("block_all"), QStringLiteral("cookie-fixture:0"));
    probe(QStringLiteral("allow_all"), QStringLiteral("cookie-fixture:1"));
    probe(QStringLiteral("block_all"), QStringLiteral("cookie-fixture:0"));
    result(session.submit(QStringLiteral("set_cookie_policy"), {{"policy", "third_party"}}));
    QObject::disconnect(network);
    applyPrivacy(session);
    std::cout << "PASS site default followed browser cookie policy in Gecko document access" << std::endl;
  };
  const auto checkFiltering = [&](GeckoSession &session, bool blocked, const QString &logName,
                                  bool control = false, bool blockContent = false) {
    checkUboFiltering(session, base + QLatin1Char('/') + logName, blocked, control, blockContent);
  };
  const auto openPopup = [&](GeckoSession &session, View *view, bool off) {
    result(session.submit(QStringLiteral("extension_action_click"), {{"tabId", view->tabId()}}));
    CHECK(waitUntil([&] {
      const QJsonObject popup = inspect(session, QStringLiteral("state"));
      const QUrl uri(popup.value("uri").toString());
      return popup.value("panel").toString() == QLatin1String("open") &&
             popup.value("tab").toString() == view->tabId() &&
             uri.scheme() == QLatin1String("moz-extension") && uri.path() == QLatin1String("/popup-fenix.html");
    }, 10000));
    CHECK(waitUntil([&] {
      const auto state = inspect(session, QStringLiteral("power-state"));
      return state.value("ready").toBool() && state.value("off").toBool() == off;
    }, 10000));
  };
  const auto dismissPopup = [&](GeckoSession &session, View *view) {
    result(session.submit(QStringLiteral("extension_action_dismiss"), {{"tabId", view->tabId()}}));
    CHECK(waitUntil([&] {
      return inspect(session, QStringLiteral("state")).value("panel").toString() == QLatin1String("closed");
    }, 5000));
  };
  const auto stopSession = [](GeckoSession &session) {
    QList<qint64> tree{session.hostPid()};
    for (const auto &process : session.hostProcesses()) tree.append(process.pid);
    result(session.shutdown(true, session.documentSnapshot()));
    const QJsonObject cleanup = session.stopHost(10000);
    CHECK(cleanup.value(QStringLiteral("leftoversKilled")).toArray().isEmpty());
    for (const qint64 pid : tree) CHECK(waitUntil([&] { return !alive(pid); }, 15000));
  };

  // 1. Fresh profile: bundled Mozilla-signed uBlock Origin is preinstalled,
  //    active, allowed in private browsing, and emits toolbar icon state.
  QString bundledVersion;
  {
    GeckoSession session;
    startSession(session, QStringLiteral("ubo-preinstall-1.log"));
    CHECK(waitUntil([&] { return session.isUBlockOriginActive(); }, 45000));
    applyPrivacy(session);
    const QJsonObject addon = inspect(session, QStringLiteral("addon"));
    std::cout << "INFO fresh-profile addon " << QJsonDocument(addon).toJson(QJsonDocument::Compact).toStdString() << std::endl;
    CHECK(addon.value("installed").toBool());
    CHECK(addon.value("id").toString() == QLatin1String("uBlock0@raymondhill.net"));
    CHECK(!addon.value("version").toString().isEmpty());
    bundledVersion = addon.value("version").toString();
    CHECK(addon.value("signedState").toInt() == 2);
    CHECK(addon.value("active").toBool());
    CHECK(addon.value("updateEnabled").toBool() && addon.value("autoUpdateDefault").toBool());
    CHECK(addon.value("shouldAutoUpdate").toBool());
    CHECK(session.isUBlockOriginInstalled() && !session.isUBlockOriginUserDisabled());
    CHECK(addon.value("canUpgrade").toBool());
    CHECK(addon.value("privateBrowsingAllowed").toBool());
    CHECK(addon.value("preinstalledPref").toString() == addon.value("version").toString());
    CHECK(session.ublockOriginVersion() == addon.value("version").toString());
    CHECK(waitUntil([&] {
      auto *view = session.views().isEmpty() ? nullptr : session.views().first();
      return view && view->extensionAction().value("visible").toBool() &&
             !view->extensionAction().value("icon").toString().isEmpty();
    }, 15000));
    std::cout << "PASS fresh profile: Mozilla-signed uBlock Origin preinstalled, active, toolbar icon delivered" << std::endl;
    checkCookieDefaults(session);
    checkFiltering(session, true, QStringLiteral("ubo-preinstall-1.log"));
    std::cout << "PASS cached ad request blocked, content loaded, toolbar count is 1" << std::endl;
    auto *filterView = session.views().first();
    openPopup(session, filterView, false);
    std::cout << "PASS original popup loaded for the active fixture site" << std::endl;
    CHECK(inspect(session, QStringLiteral("click-power")).value("off").toBool());
    dismissPopup(session, filterView);
    checkFiltering(session, false, QStringLiteral("ubo-preinstall-1.log"));
    checkFiltering(session, true, QStringLiteral("ubo-preinstall-1.log"), true);
    checkFiltering(session, false, QStringLiteral("ubo-preinstall-1.log"));
    openPopup(session, filterView, true);
    const auto reenabled = inspect(session, QStringLiteral("click-power"));
    CHECK(reenabled.value("ready").toBool() && !reenabled.value("off").toBool());
    dismissPopup(session, filterView);
    checkFiltering(session, true, QStringLiteral("ubo-preinstall-1.log"));
    std::cout << "PASS original popup power button disabled and restored filtering for only the selected site" << std::endl;
    openPopup(session, filterView, false);
    inspect(session, QStringLiteral("dashboard"));
    View *dashboard = nullptr;
    CHECK(waitUntil([&] {
      for (auto *view : session.views()) {
        if (view->url().scheme() == QLatin1String("moz-extension") &&
            view->url().path() == QLatin1String("/dashboard.html") &&
            !view->isLoading() && !view->documentId().isEmpty() && session.activeTabId() == view->tabId()) {
          dashboard = view;
          return true;
        }
      }
      return false;
    }, 15000));
    std::cout << "PASS original uBlock Origin dashboard loaded in a Gecko tab" << std::endl;
    const auto waitForList = [&] {
      CHECK(waitUntil([&] {
        const auto state = inspect(session, QStringLiteral("list-state"));
        return state.value("listed").toBool() && state.value("cached").toBool() && !state.value("busy").toBool();
      }, 15000));
      CHECK(inspect(session, QStringLiteral("fixture-list-requests")).value("count").toInt() > 0);
    };
    CHECK(waitUntil([&] {
      return inspect(session, QStringLiteral("list-state")).value("ready").toBool();
    }, 15000));
    inspect(session, QStringLiteral("fixture-list-v1"));
    inspect(session, QStringLiteral("import-list"));
    waitForList();
    result(filterView->setEngineActive(true));
    checkFiltering(session, true, QStringLiteral("ubo-preinstall-1.log"));
    result(dashboard->setEngineActive(true));
    inspect(session, QStringLiteral("fixture-list-v2"));
    inspect(session, QStringLiteral("update-list"));
    waitForList();
    result(filterView->setEngineActive(true));
    checkFiltering(session, true, QStringLiteral("ubo-preinstall-1.log"), false, true);
    std::cout << "PASS original dashboard refreshed the synthetic filter list and enforced its new rule" << std::endl;
    stopSession(session);
  }

  const auto startStagedUpdate = [&](GeckoSession &session, const QString &logName, const QString &xpi) {
    QFile marker(profileDir + QStringLiteral("/dng-test-stage-signed-update"));
    CHECK(marker.open(QIODevice::WriteOnly | QIODevice::NewOnly));
    marker.close();
    startSession(session, logName, xpi);
    CHECK(waitUntil([&] {
      return session.isUBlockOriginActive() && session.ublockOriginVersion() == bundledVersion;
    }, 45000));
    CHECK(marker.remove());
  };
  if (!unsignedXpi.isEmpty()) {
    GeckoSession session;
    startStagedUpdate(session, QStringLiteral("ubo-unsigned-rejected.log"), unsignedXpi);
    const auto candidate = inspect(session, QStringLiteral("stage-signed-update"));
    CHECK(candidate.value("signatureRequired").toBool());
    CHECK(candidate.value("version").toString().isEmpty());
    const auto addon = inspect(session, QStringLiteral("addon"));
    CHECK(addon.value("version").toString() == bundledVersion && addon.value("signedState").toInt() == 2 &&
          addon.value("active").toBool() && addon.value("approvedVersion").toString().isEmpty());
    std::cout << "PASS Gecko rejected unsigned replacement with the uBlock Origin ID" << std::endl;
    stopSession(session);
  }

  if (!replacementXpi.isEmpty()) {
    QString replacementVersion;
    {
      GeckoSession session;
      startStagedUpdate(session, QStringLiteral("ubo-signed-replacement.log"), replacementXpi);
      replacementVersion = inspect(session, QStringLiteral("stage-signed-update")).value("version").toString();
      CHECK(!replacementVersion.isEmpty() && replacementVersion != bundledVersion);
      result(session.submit(QStringLiteral("extension_update_install"), {{"id", "uBlock0@raymondhill.net"}}));
      CHECK(waitUntil([&] {
        return session.isUBlockOriginActive() && session.ublockOriginVersion() == replacementVersion &&
               inspect(session, QStringLiteral("addon")).value("approvedVersion").toString() == replacementVersion;
      }, 45000));
      const auto addon = inspect(session, QStringLiteral("addon"));
      CHECK(addon.value("id").toString() == QLatin1String("uBlock0@raymondhill.net"));
      CHECK(addon.value("signedState").toInt() == 2 && addon.value("active").toBool());
      CHECK(addon.value("preinstalledPref").toString() == bundledVersion);
      std::cout << "PASS production install command accepted the signed local update" << std::endl;
      checkFiltering(session, true, QStringLiteral("ubo-signed-replacement.log"), true);
      stopSession(session);
    }
    {
      GeckoSession session;
      startSession(session, QStringLiteral("ubo-signed-restart.log"));
      CHECK(waitUntil([&] {
        return session.isUBlockOriginActive() && session.ublockOriginVersion() == replacementVersion;
      }, 45000));
      const auto addon = inspect(session, QStringLiteral("addon"));
      CHECK(addon.value("signedState").toInt() == 2 &&
            addon.value("approvedVersion").toString() == replacementVersion);
      checkFiltering(session, true, QStringLiteral("ubo-signed-restart.log"), true);
      std::cout << "PASS user-approved signed update survived restart and filtered the fixture" << std::endl;
      inspect(session, QStringLiteral("enable-bundled-rollback"));
      stopSession(session);
    }
    {
      GeckoSession session;
      startSession(session, QStringLiteral("ubo-signed-rollback.log"));
      CHECK(waitUntil([&] {
        return session.isUBlockOriginActive() && session.ublockOriginVersion() == bundledVersion;
      }, 45000));
      const auto addon = inspect(session, QStringLiteral("addon"));
      CHECK(addon.value("version").toString() == bundledVersion);
      CHECK(!addon.value("updateEnabled").toBool());
      CHECK(addon.value("signedState").toInt() == 2 && addon.value("active").toBool());
      CHECK(addon.value("preinstalledPref").toString() == bundledVersion);
      applyPrivacy(session);
      std::cout << "PASS signed offline replacement and rollback: " << bundledVersion.toStdString()
                << " -> " << replacementVersion.toStdString() << " -> " << bundledVersion.toStdString() << std::endl;
      stopSession(session);
    }
  }

  // 2. Existing profile: already installed uBO is preserved without re-installing;
  //    disabling it updates extension-state to false.
  {
    GeckoSession session;
    startSession(session, QStringLiteral("ubo-preinstall-2.log"));
    CHECK(waitUntil([&] { return session.isUBlockOriginActive(); }, 30000));
    QFile log(base + QStringLiteral("/ubo-preinstall-2.log"));
    CHECK(log.open(QIODevice::ReadOnly));
    CHECK(!log.readAll().contains("DNG-EXTENSIONS preinstalled:"));
    result(session.manageUBlockOrigin(QStringLiteral("disable")));
    CHECK(waitUntil([&] {
      return session.isUBlockOriginInstalled() && session.isUBlockOriginUserDisabled() &&
             !session.isUBlockOriginActive();
    }, 10000));
    std::cout << "PASS existing profile: preserved without reinstall; disabling updates extension-state" << std::endl;
    stopSession(session);
  }

  // 3. Existing profile with user-disabled uBO: stays disabled across restart;
  //    uninstalling it keeps the preinstalled marker.
  {
    GeckoSession session;
    startSession(session, QStringLiteral("ubo-preinstall-3.log"));
    CHECK(waitUntil([&] {
      return session.isUBlockOriginInstalled() && session.isUBlockOriginUserDisabled();
    }, 15000));
    const QJsonObject addon = inspect(session, QStringLiteral("addon"));
    CHECK(addon.value("installed").toBool());
    CHECK(!addon.value("active").toBool());
    CHECK(!session.isUBlockOriginActive());
    applyPrivacy(session);
    result(session.manageUBlockOrigin(QStringLiteral("enable")));
    CHECK(waitUntil([&] {
      return session.isUBlockOriginActive() && !session.isUBlockOriginUserDisabled();
    }, 10000));
    result(session.manageUBlockOrigin(QStringLiteral("uninstall")));
    const QJsonObject uninstalled = inspect(session, QStringLiteral("addon"));
    CHECK(!uninstalled.value("installed").toBool());
    CHECK(!session.isUBlockOriginInstalled() && !session.isUBlockOriginActive());
    CHECK(!uninstalled.value("preinstalledPref").toString().isEmpty());
    std::cout << "PASS user-disabled state preserved across restart, then re-enabled and removed" << std::endl;
    stopSession(session);
  }

  // 4. Existing profile after user uninstall: not force-reinstalled.
  {
    GeckoSession session;
    startSession(session, QStringLiteral("ubo-preinstall-4.log"));
    QFile log(base + QStringLiteral("/ubo-preinstall-4.log"));
    CHECK(waitUntil([&] {
      if (!log.open(QIODevice::ReadOnly)) return false;
      const QByteArray text = log.readAll();
      log.close();
      return text.contains("DNG-EXTENSIONS preinstall skipped: previously installed and removed by user");
    }, 20000));
    const QJsonObject addon = inspect(session, QStringLiteral("addon"));
    CHECK(!addon.value("installed").toBool());
    CHECK(!session.isUBlockOriginActive());
    checkFiltering(session, false, QStringLiteral("ubo-preinstall-4.log"));
    std::cout << "PASS after removal, both fixture requests loaded" << std::endl;
    std::cout << "PASS existing profile: user uninstall respected (not force-reinstalled)" << std::endl;
    stopSession(session);
  }

  CHECK(metadata(greDirectory) == runtimeBefore);
  std::cout << "PASS the Gecko runtime is unchanged" << std::endl;
  std::cout << "=== ALL UBO PREINSTALL TESTS PASSED ===" << std::endl;
  return 0;
}

int runUboLiveUpdate(const GeckoRuntimePaths &paths, const QString &base, const QString &olderXpi,
                     const QStringList &runtimeBefore, const QString &greDirectory, bool preflightOnly) {
  const QString profileDir = base + QStringLiteral("/ubo-update-profile");
  CHECK(QDir().mkpath(profileDir));
  CHECK(::chmod(QFile::encodeName(profileDir).constData(), 0700) == 0);
  const QString canonicalOlder = QFileInfo(olderXpi).canonicalFilePath();
  CHECK(!canonicalOlder.isEmpty());
  QFile marker(profileDir + QStringLiteral("/dng-test-background-update"));
  CHECK(marker.open(QIODevice::WriteOnly | QIODevice::NewOnly));
  marker.close();

  const auto startSession = [&](GeckoSession &session, const QString &logName, const QString &testXpi) {
    GeckoSession::Config cfg;
    cfg.runtime = paths;
    cfg.runtimeRoot = base + QStringLiteral("/runtime");
    cfg.ipcRoot = base + QStringLiteral("/ipc");
    cfg.display = GeckoHostProcess::Display::Headless;
    cfg.profileDirectory = profileDir;
    cfg.networkFilter = true;
    cfg.testInput = true;
    cfg.testExtensionXpi = testXpi;
    cfg.logFile = base + QLatin1Char('/') + logName;
    QString error;
    if (!session.start(cfg, &error)) std::cout << error.toStdString() << std::endl;
    CHECK(session.hostPid() > 0);
    CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }, 60000));
    CHECK(waitUntil([&] { return !session.views().isEmpty() && !session.views().first()->documentId().isEmpty(); }, 15000));
  };
  const auto inspect = [](GeckoSession &session, const QString &operation, int timeoutMs = 60000) {
    auto *req = session.submit(QStringLiteral("test_ubo_ui"), {{QStringLiteral("operation"), operation}}, timeoutMs);
    CHECK(req && waitUntil([&] { return req->isFinished(); }, timeoutMs + 5000));
    CHECK(req->status() == QLatin1String("completed"));
    return req->result().value(QStringLiteral("data")).toObject();
  };
  const auto stopSession = [](GeckoSession &session) {
    QList<qint64> tree{session.hostPid()};
    for (const auto &process : session.hostProcesses()) tree.append(process.pid);
    result(session.shutdown(true, session.documentSnapshot()));
    const QJsonObject cleanup = session.stopHost(10000);
    CHECK(cleanup.value(QStringLiteral("leftoversKilled")).toArray().isEmpty());
    for (const qint64 pid : tree) CHECK(waitUntil([&] { return !alive(pid); }, 15000));
  };

  QString olderVersion;
  QString updatedVersion;
  {
    GeckoSession session;
    startSession(session, QStringLiteral("ubo-update-1.log"), canonicalOlder);
    CHECK(waitUntil([&] { return session.isUBlockOriginActive(); }, 45000));
    const QJsonObject addon = inspect(session, QStringLiteral("addon"));
    olderVersion = addon.value("version").toString();
    std::cout << "INFO seeded older signed uBO " << QJsonDocument(addon).toJson(QJsonDocument::Compact).toStdString() << std::endl;
    CHECK(addon.value("signedState").toInt() == 2 && addon.value("active").toBool());
    CHECK(addon.value("updateEnabled").toBool() && addon.value("shouldAutoUpdate").toBool());
    stopSession(session);
  }

  // Normal profile restart (no testExtensionXpi). The packaged extension
  // defaults must leave the existing installation eligible for updates.
  {
    GeckoSession session;
    startSession(session, QStringLiteral("ubo-update-2.log"), {});
    CHECK(waitUntil([&] { return session.isUBlockOriginActive(); }, 45000));
    const QJsonObject before = inspect(session, QStringLiteral("addon"));
    CHECK(before.value("version").toString() == olderVersion);
    CHECK(before.value("updateEnabled").toBool() && before.value("shouldAutoUpdate").toBool());
    checkUboFiltering(session, base + QStringLiteral("/ubo-update-2.log"), true, true);
    if (preflightOnly) {
      stopSession(session);
      CHECK(metadata(greDirectory) == runtimeBefore);
      std::cout << "PASS auto-update preflight: eligible signed version retained and filtered after restart" << std::endl;
      return 0;
    }
    const QJsonObject update = inspect(session, QStringLiteral("check-update"), 90000);
    std::cout << "INFO backgroundUpdateCheck " << QJsonDocument(update).toJson(QJsonDocument::Compact).toStdString() << std::endl;
    CHECK(update.value("beforeVersion").toString() == olderVersion);
    CHECK(update.value("updateObserved").toBool());
    CHECK(update.value("installError").toInt() == 0);
    CHECK(update.value("signedState").toInt() == 2);
    CHECK(update.value("active").toBool());
    if (update.value("upgraded").toBool()) {
      updatedVersion = update.value("afterVersion").toString();
      std::cout << "PASS auto-update activated while running: " << olderVersion.toStdString()
                << " -> " << updatedVersion.toStdString() << " (Mozilla-signed)" << std::endl;
    } else {
      // uBlock Origin can ask Gecko to keep the current version until restart.
      // Require a signed staged candidate and verify its activation below.
      const QJsonObject postponed = update.value("postponed").toObject();
      updatedVersion = postponed.value("version").toString();
      CHECK(postponed.value("signedState").toInt() == 2);
      CHECK(update.value("afterVersion").toString() == olderVersion);
      std::cout << "INFO auto-update staged for restart: " << updatedVersion.toStdString()
                << " (Mozilla-signed)" << std::endl;
    }
    CHECK(!updatedVersion.isEmpty() && updatedVersion != olderVersion);
    const QString runningVersion = update.value("afterVersion").toString();
    CHECK(waitUntil([&] {
      return session.isUBlockOriginActive() && session.ublockOriginVersion() == runningVersion;
    }, 15000));
    checkUboFiltering(session, base + QStringLiteral("/ubo-update-2.log"), true, true);
    stopSession(session);
  }
  {
    GeckoSession session;
    startSession(session, QStringLiteral("ubo-update-3.log"), {});
    CHECK(waitUntil([&] {
      return session.isUBlockOriginActive() && session.ublockOriginVersion() == updatedVersion;
    }, 45000));
    CHECK(inspect(session, QStringLiteral("addon")).value("signedState").toInt() == 2);
    checkUboFiltering(session, base + QStringLiteral("/ubo-update-3.log"), true, true);
    std::cout << "PASS auto-updated add-on remained signed, active and filtering after restart" << std::endl;
    stopSession(session);
  }

  CHECK(metadata(greDirectory) == runtimeBefore);
  std::cout << "=== UBO LIVE AUTO-UPDATE TEST PASSED ===" << std::endl;
  return 0;
}

#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
int runUboWaylandPopup(const GeckoRuntimePaths &paths, const QString &base,
                       const QStringList &runtimeBefore, const QString &greDirectory) {
  using namespace dalinira::engine::wayland;
  const QString wlRoot = base + QStringLiteral("/wl");
  CHECK(QDir().mkpath(wlRoot));
  CHECK(::chmod(QFile::encodeName(wlRoot).constData(), 0700) == 0);

  auto transport = std::make_shared<GeckoWaylandHostConnection>(
      wlRoot, GeckoWaylandHostConnection::Mode::OffscreenSyntheticFixture);
  PageServer pages;
  GeckoSession session;
  GeckoSession::Config cfg;
  cfg.runtime = paths;
  cfg.runtimeRoot = base + QStringLiteral("/runtime");
  cfg.ipcRoot = base + QStringLiteral("/ipc");
  cfg.display = GeckoHostProcess::Display::SoftwareWaylandPrototype;
  cfg.nativeDisplay = transport;
  cfg.multiWindow = true;
  cfg.testInput = true;
  cfg.logFile = base + QStringLiteral("/ubo-wayland-popup.log");
  QString error;
  if (!session.start(cfg, &error)) std::cout << "start error: " << error.toStdString() << std::endl;
  CHECK(session.hostPid() > 0);
  CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }, 60000));
  CHECK(waitUntil([&] { return session.isUBlockOriginActive(); }, 45000));

  QWidget owner;
  owner.resize(1100, 680);
  owner.show();
  owner.activateWindow();
  auto *adapter = transport->createPresentation(&session, &owner);
  const QString windowId = session.primaryWindowId();
  const QString title = QStringLiteral("DNG-HOST ") + session.windowTag(windowId);
  QWidget *container = adapter->attach(session.hostPid(), title, &owner, &error);
  if (!container) std::cout << "attach error: " << error.toStdString() << std::endl;
  CHECK(container);
  container->resize(1100, 680);
  container->show();
  adapter->synchronizePresentation(container);
  auto *page = transport->compositor()->page(session.generation(), windowId, &error);
  CHECK(page);

  result(session.submit(QStringLiteral("present_window"),
                        {{QStringLiteral("windowId"), windowId},
                         {QStringLiteral("width"), 1100},
                         {QStringLiteral("height"), 680}}));
  CHECK(waitUntil([&] { return adapter->hasSurface() && page->isPresentable(); }, 15000));

  View *view = session.view(session.activeTabId(windowId));
  CHECK(view);
  result(view->load(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/page"), QStringLiteral("WaylandUbo"))));
  loaded(view, QStringLiteral("WaylandUbo"));
  CHECK(waitUntil([&] {
    return view->extensionAction().value("visible").toBool() &&
           !view->extensionAction().value("icon").toString().isEmpty();
  }, 15000));

  owner.activateWindow();
  waitUntil([&] { return owner.isActiveWindow(); }, 3000);
  const bool focused = adapter->focusEmbedded();
  std::cout << "INFO before-click focused=" << focused
            << " page=" << QJsonDocument(page->inspect()).toJson(QJsonDocument::Compact).toStdString() << std::endl;

  result(session.submit(QStringLiteral("extension_action_click"), {{QStringLiteral("tabId"), view->tabId()}}));

  QJsonObject popup;
  const auto inspectState = [&] {
    auto *req = session.submit(QStringLiteral("test_ubo_ui"), {{QStringLiteral("operation"), QStringLiteral("state")}});
    if (!waitUntil([&] { return req->isFinished(); }, 3000) || req->status() != QLatin1String("completed"))
      return QJsonObject{};
    return req->result().value(QStringLiteral("data")).toObject();
  };
  const bool opened = waitUntil([&] {
    popup = inspectState();
    const QUrl uri(popup.value("uri").toString());
    return popup.value("panel") == QLatin1String("open") &&
           popup.value("tab").toString() == view->tabId() &&
           uri.scheme() == QLatin1String("moz-extension") &&
           uri.path() == QLatin1String("/popup-fenix.html");
  }, 8000);
  std::cout << "INFO after-click opened=" << opened
            << " popup=" << QJsonDocument(popup).toJson(QJsonDocument::Compact).toStdString() << std::endl;
  std::cout << "INFO compositor=" << QJsonDocument(transport->compositor()->counters()).toJson(QJsonDocument::Compact).toStdString() << std::endl;
  std::cout << "INFO page=" << QJsonDocument(page->inspect()).toJson(QJsonDocument::Compact).toStdString() << std::endl;

  if (!opened) {
    QFile log(cfg.logFile);
    if (log.open(QIODevice::ReadOnly)) {
      std::cout << "--- host log ---\n" << log.readAll().toStdString() << "--- end host log ---" << std::endl;
    }
  }
  CHECK(opened);
  CHECK(page->inspect().value("popupsOpen").toInt() >= 1 || page->inspect().value("surfaces").toInt() >= 2);
  std::cout << "PASS Wayland extension popup opened and loaded /popup-fenix.html" << std::endl;

  // Verify clicking inside the popup (including on its child MozContainer
  // wl_subsurface) does not falsely dismiss the popup, while clicking outside
  // dismisses it via xdg_popup grab semantics.
  const auto sendClick = [&](const QPointF &pos) {
    QMouseEvent press(QEvent::MouseButtonPress, pos, pos, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, pos, pos, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(page, &press);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QCoreApplication::sendEvent(page, &release);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  };
  const QString geomStr = page->inspect().value("topPopupGeometry").toString();
  const QRegularExpression geomRe(QStringLiteral(R"(^(-?\d+),(-?\d+)\s+(\d+)x(\d+)$)"));
  const QRegularExpressionMatch geomMatch = geomRe.match(geomStr);
  CHECK(geomMatch.hasMatch());
  const QRect popupRect(geomMatch.captured(1).toInt(), geomMatch.captured(2).toInt(),
                        geomMatch.captured(3).toInt(), geomMatch.captured(4).toInt());
  CHECK(popupRect.width() > 20 && popupRect.height() > 20);

  // Pick a neutral bottom-right padding point inside the popup so we test
  // subsurface click retention without toggling the uBO power button.
  const QPointF insidePoint(popupRect.left() + 8.0, popupRect.bottom() - 8.0);
  sendClick(insidePoint);
  waitUntil([&] { return page->inspect().value("popupsDismissedByClick").toInt() > 0; }, 500);
  const QJsonObject afterInside = page->inspect();
  CHECK(afterInside.value("popupsDismissedByClick").toInt() == 0);
  CHECK(afterInside.value("popupsOpen").toInt() >= 1);
  CHECK(inspectState().value("panel") == QLatin1String("open"));
  std::cout << "PASS Wayland click inside popup subsurface kept popup open" << std::endl;

  // Pick a point clearly outside the popup geometry.
  const QPointF outsidePoint(popupRect.left() > 40 ? 20.0 : popupRect.right() + 20.0, 20.0);
  sendClick(outsidePoint);
  CHECK(waitUntil([&] {
    return page->inspect().value("popupsDismissedByClick").toInt() == 1 &&
           inspectState().value("panel") == QLatin1String("closed");
  }, 5000));
  std::cout << "PASS Wayland click outside popup dismissed popup cleanly" << std::endl;

  // Re-open the popup to verify repeated open works cleanly after dismissal.
  result(session.submit(QStringLiteral("extension_action_click"), {{QStringLiteral("tabId"), view->tabId()}}));
  CHECK(waitUntil([&] {
    const QJsonObject st = inspectState();
    const QUrl uri(st.value("uri").toString());
    return st.value("panel") == QLatin1String("open") &&
           uri.scheme() == QLatin1String("moz-extension") &&
           uri.path() == QLatin1String("/popup-fenix.html");
  }, 8000));
  std::cout << "PASS Wayland extension popup re-opened cleanly" << std::endl;

  // Clicking dashboard closes popup and opens dashboard tab.
  result(session.submit(QStringLiteral("test_ubo_ui"), {{QStringLiteral("operation"), QStringLiteral("dashboard")}}));
  CHECK(waitUntil([&] {
    const QJsonObject st = inspectState();
    return st.value("panel") == QLatin1String("closed") && st.value("pid").toInt() == 0;
  }, 8000));
  std::cout << "PASS Wayland extension popup closed and dashboard opened" << std::endl;

  adapter->forget();
  QList<qint64> tree{session.hostPid()};
  for (const auto &process : session.hostProcesses()) tree.append(process.pid);
  result(session.shutdown(true, session.documentSnapshot()));
  const QJsonObject cleanup = session.stopHost(10000);
  CHECK(cleanup.value(QStringLiteral("leftoversKilled")).toArray().isEmpty());
  for (const qint64 pid : tree) CHECK(waitUntil([&] { return !alive(pid); }, 15000));
  transport->stop();
  CHECK(metadata(greDirectory) == runtimeBefore);
  std::cout << "=== UBO WAYLAND POPUP TEST PASSED ===" << std::endl;
  return 0;
}
#endif

int main(int argc, char *argv[]) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QApplication app(argc, argv);
  if (qEnvironmentVariable("DALINIRA_GECKO_HOST_TESTS") != QLatin1String("1")) {
    std::cout << "SKIP: set DALINIRA_GECKO_HOST_TESTS=1 to run the real Gecko host" << std::endl;
    return 77;
  }
  const GeckoRuntimePaths paths = GeckoRuntime::developmentPaths();
  QStringList problems;
  const GeckoValidatedRuntime runtime = GeckoRuntime::validate(paths, &problems);
  if (!runtime.isValid()) {
    std::cout << "BLOCKED: the Gecko runtime '" << paths.greDirectory.toStdString() << "' is not usable:\n  "
              << problems.join(QStringLiteral("\n  ")).toStdString() << std::endl;
    return 77;
  }
  QTemporaryDir root(QDir::tempPath() + QStringLiteral("/gc-XXXXXX"));
  CHECK(root.isValid());
  const QString base = QFileInfo(root.path()).canonicalFilePath();
  for (const char *dir : {"/runtime", "/ipc"}) {
    CHECK(QDir().mkpath(base + QString::fromLatin1(dir)));
    CHECK(::chmod(QFile::encodeName(base + QString::fromLatin1(dir)).constData(), 0700) == 0);
  }
  const QStringList runtimeBefore = metadata(runtime.greDirectory);
  const int preinstallIdx = app.arguments().indexOf(QStringLiteral("--ubo-preinstall"));
  if (preinstallIdx >= 0) {
    const QString suppliedXpi = app.arguments().value(preinstallIdx + 1);
    const QString replacementXpi = suppliedXpi.isEmpty() ? QString() : QFileInfo(suppliedXpi).canonicalFilePath();
    CHECK(suppliedXpi.isEmpty() || !replacementXpi.isEmpty());
    const QString suppliedUnsigned = app.arguments().value(preinstallIdx + 2);
    const QString unsignedXpi = suppliedUnsigned.isEmpty() ? QString() : QFileInfo(suppliedUnsigned).canonicalFilePath();
    CHECK(suppliedUnsigned.isEmpty() || !unsignedXpi.isEmpty());
    return runUboPreinstall(paths, base, runtimeBefore, runtime.greDirectory, replacementXpi, unsignedXpi);
  }
#ifdef DALINIRA_NATIVE_WAYLAND_PREVIEW
  if (app.arguments().contains(QStringLiteral("--ubo-wayland-popup")))
    return runUboWaylandPopup(paths, base, runtimeBefore, runtime.greDirectory);
#endif
  const int liveIdx = app.arguments().indexOf(QStringLiteral("--ubo-live-update"));
  if (liveIdx >= 0 && liveIdx + 1 < app.arguments().size())
    return runUboLiveUpdate(paths, base, app.arguments().at(liveIdx + 1), runtimeBefore, runtime.greDirectory, false);
  const int preflightUpdateIdx = app.arguments().indexOf(QStringLiteral("--ubo-update-preflight"));
  if (preflightUpdateIdx >= 0 && preflightUpdateIdx + 1 < app.arguments().size())
    return runUboLiveUpdate(paths, base, app.arguments().at(preflightUpdateIdx + 1), runtimeBefore, runtime.greDirectory, true);
  PageServer pages;
  std::cout << "=== GECKO HOST (headless) on Gecko " << runtime.milestone.toStdString() << " ===" << std::endl;

  GeckoSession session;
  GeckoSession::Config config;
  config.runtime = paths;
  config.runtimeRoot = base + QStringLiteral("/runtime");
  config.ipcRoot = base + QStringLiteral("/ipc");
  config.display = GeckoHostProcess::Display::Headless;
  config.testInput = true;
  config.logFile = base + QStringLiteral("/host-output.log");
  // --tab-move: several windows and move_tab (M3-B8 Phase 1c).
  const bool tabMove = app.arguments().contains(QStringLiteral("--tab-move"));
  config.multiWindow = tabMove;
  config.tabMove = tabMove;
  QString error;
  if (!session.start(config, &error)) std::cout << error.toStdString() << std::endl;
  CHECK(session.hostPid() > 0);
  CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }, 60000));
  CHECK(session.protocol() == 3 && session.views().size() == 1);
  std::cout << "PASS startup and authentication" << std::endl;
  // M3-B8 Phase 1a: a never-displayed session controller; the browsers and
  // the only top-level window are the uniform display window.
  QJsonObject architecture;
  CHECK(waitUntil([&] {
    QFile log(config.logFile);
    if (!log.open(QIODevice::ReadOnly)) return false;
    for (const QByteArray &line : log.readAll().split('\n'))
      if (line.startsWith("DNG-EVENT ") && line.contains("\"ev\":\"session-controller\""))
        architecture = QJsonDocument::fromJson(line.mid(10)).object();
    return !architecture.isEmpty();
  }));
  const QString display = QStringLiteral("chrome://dng/content/display.xhtml");
  CHECK(architecture.value("controller").toString() == QStringLiteral("chrome://dng/content/host.xhtml"));
  CHECK(architecture.value("topLevelWindows").toArray() == QJsonArray{display});
  CHECK(architecture.value("displays").toArray() == QJsonArray{display});
  CHECK(architecture.value("firstBrowserDocument").toString() == display);
  std::cout << "PASS windowless session controller; browsers in the one display window" << std::endl;
  if (tabMove) {
    const int status = runTabMove(session, pages, config.logFile);
    CHECK(metadata(runtime.greDirectory) == runtimeBefore);
    std::cout << "PASS the Gecko runtime is unchanged (" << runtimeBefore.size() << " entries)" << std::endl;
    std::cout << "=== ALL GECKO TAB MOVE TESTS PASSED ===" << std::endl;
    return status;
  }

  View *alpha = session.view(session.activeTabId());
  result(alpha->load(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/page"), QStringLiteral("Alpha"))));
  loaded(alpha, QStringLiteral("Alpha"));
  View *beta = session.view(result(session.createView(pages.url(QStringLiteral("localhost"), QStringLiteral("/page"),
                                                                QStringLiteral("Beta")), false))
                                .value("tabId").toString());
  CHECK(beta);
  loaded(beta, QStringLiteral("Beta"));
  CHECK(alpha->contentProcessId() != beta->contentProcessId());
  for (const qint64 pid : {alpha->contentProcessId(), beta->contentProcessId()}) {
    CHECK(statusField(pid, "Seccomp") == QStringLiteral("2") && statusField(pid, "NoNewPrivs") == QStringLiteral("1"));
  }
  std::cout << "PASS cross-site documents in separate sandboxed content processes" << std::endl;

  result(beta->load(pages.url(QStringLiteral("localhost"), QStringLiteral("/page"), QStringLiteral("Second"))));
  loaded(beta, QStringLiteral("Second"));
  result(beta->back());
  loaded(beta, QStringLiteral("Beta"));
  CHECK(waitUntil([&] { return beta->canGoForward(); }));
  std::cout << "PASS history" << std::endl;

  // Keyboard: typed through Gecko's own input path into the focused page.
  // The keys of the shortcut set never reach the page and are reported;
  // every other key (text, Ctrl+C) is the page's.
  QStringList pressed;
  QObject::connect(&session, &GeckoSession::shortcutPressed, [&](const QString &tab, const QString &name, bool) {
    pressed << (tab == alpha->tabId() ? name : QStringLiteral("other tab"));
  });
  result(session.setShortcuts({QStringLiteral("Ctrl+T"), QStringLiteral("Ctrl+Shift+Tab"), QStringLiteral("Alt+ArrowLeft"),
                               QStringLiteral("F5"), QStringLiteral("Ctrl++"), QStringLiteral("Ctrl+L")}));
  result(alpha->load(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/keys"), QString())));
  loaded(alpha, QStringLiteral("keys:|"));
  const auto type = [&](const QString &key, const QString &code, const QStringList &modifiers) {
    result(session.submit(QStringLiteral("test_key"), {{QStringLiteral("tabId"), alpha->tabId()}, {QStringLiteral("key"), key},
                                                     {QStringLiteral("code"), code},
                                                     {QStringLiteral("modifiers"), QJsonArray::fromStringList(modifiers)}}));
  };
  const QStringList ctrl{QStringLiteral("Control")};
  type(QStringLiteral("a"), QStringLiteral("KeyA"), {});
  type(QStringLiteral("t"), QStringLiteral("KeyT"), ctrl);
  type(QStringLiteral("Tab"), QStringLiteral("Tab"), {QStringLiteral("Control"), QStringLiteral("Shift")});
  type(QStringLiteral("ArrowLeft"), QStringLiteral("ArrowLeft"), {QStringLiteral("Alt")});
  type(QStringLiteral("F5"), QStringLiteral("F5"), {});
  type(QStringLiteral("+"), QStringLiteral("Equal"), {QStringLiteral("Control"), QStringLiteral("Shift")});
  // Another layout: Cyrillic "е" on the T key is Ctrl+T as well.
  type(QString(QChar(0x0435)), QStringLiteral("KeyT"), ctrl);
  type(QStringLiteral("c"), QStringLiteral("KeyC"), ctrl);
  type(QStringLiteral("b"), QStringLiteral("KeyB"), {});
  CHECK(waitUntil([&] { return alpha->title() == QStringLiteral("keys:a,C-c,b|ab"); }));
  if (pressed != QStringList({"Ctrl+T", "Ctrl+Shift+Tab", "Alt+ArrowLeft", "F5", "Ctrl++", "Ctrl+T"}))
    std::cout << "pressed: " << pressed.join(QLatin1Char(' ')).toStdString() << std::endl;
  CHECK(pressed == QStringList({"Ctrl+T", "Ctrl+Shift+Tab", "Alt+ArrowLeft", "F5", "Ctrl++", "Ctrl+T"}));
  // Without a set, every key is the page's.
  result(session.setShortcuts({}));
  type(QStringLiteral("t"), QStringLiteral("KeyT"), ctrl);
  CHECK(waitUntil([&] { return alpha->title() == QStringLiteral("keys:a,C-c,b,C-t|ab"); }));
  CHECK(pressed.size() == 6);
  std::cout << "PASS browser shortcuts kept from the page and reported; typing and Ctrl+C reach the page" << std::endl;

  // Unactivated beforeunload listener must not falsely trap tab close (Gecko sticky activation).
  {
    View *unactivated = session.view(
        result(session.createView(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/dirty"), QStringLiteral("Unactivated")), false))
            .value("tabId").toString());
    CHECK(unactivated);
    loaded(unactivated, QStringLiteral("Unactivated"));
    CHECK(waitUntil([&] { return unactivated->hasBeforeUnload(); }));
    result(unactivated->close());
    CHECK(waitUntil([&] { return !session.view(unactivated->tabId()) || unactivated->lifecycleState() == View::State::Closed; }));
  }
  result(alpha->load(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/dirty"), QStringLiteral("Dirty"))));
  loaded(alpha, QStringLiteral("Dirty"));
  CHECK(waitUntil([&] { return alpha->hasBeforeUnload(); }));
  type(QStringLiteral("x"), QStringLiteral("KeyX"), {});
  CHECK(waitUntil([&] { return alpha->title() == QStringLiteral("Dirty:activated"); }));
  const QString dirty = alpha->documentId();
  CHECK(result(alpha->close(), "rejected").value("code").toString() == QStringLiteral("beforeunload-confirmation-required"));
  CHECK(result(alpha->load(pages.url(QStringLiteral("127.0.0.1"), QStringLiteral("/page"), QStringLiteral("X"))), "rejected")
            .value("code").toString() == QStringLiteral("beforeunload-navigation-blocked"));
  CHECK(alpha->documentId() == dirty);
  std::cout << "PASS beforeunload guards" << std::endl;

  const qint64 victim = beta->contentProcessId();
  const QString crashedDocument = beta->documentId();
  CHECK(::kill(static_cast<pid_t>(victim), SIGKILL) == 0);
  CHECK(waitUntil([&] { return beta->lifecycleState() == View::State::Crashed; }));
  CHECK(result(beta->reload(), "rejected").value("code").toString() == QStringLiteral("recovery-required"));
  result(beta->recoverDocument());
  CHECK(waitUntil([&] { return beta->lifecycleState() != View::State::Crashed && beta->contentProcessId() > 0 &&
                               beta->contentProcessId() != victim; }));
  // The recovered document, as the host reports it (shutdown confirmations
  // are bound to the documents last observed).
  loaded(beta, QStringLiteral("Beta"));
  CHECK(waitUntil([&] { return !beta->documentId().isEmpty() && beta->documentId() != crashedDocument; }));
  std::cout << "PASS content crash and explicit recovery" << std::endl;

  QList<qint64> tree{session.hostPid()};
  for (const auto &process : session.hostProcesses()) tree.append(process.pid);
  const QStringList devices = gpuDevices(tree);
  if (!devices.isEmpty()) std::cout << "GPU devices open: " << devices.join(QLatin1Char(' ')).toStdString() << std::endl;
  CHECK(devices.isEmpty());
  std::cout << "PASS no GPU device opened by " << tree.size() << " host processes" << std::endl;

  CHECK(result(session.shutdown(), "rejected").value("code").toString() == QStringLiteral("beforeunload-confirmation-required"));
  result(session.shutdown(true, session.documentSnapshot()));
  const QJsonObject cleanup = session.stopHost(10000);
  CHECK(cleanup.value("leftoversKilled").toArray().isEmpty());
  for (const auto &process : session.hostProcesses()) tree.append(process.pid);
  for (const qint64 pid : tree) CHECK(waitUntil([&] { return !alive(pid); }, 15000));
  std::cout << "PASS guarded shutdown; no host process left" << std::endl;

  CHECK(metadata(runtime.greDirectory) == runtimeBefore);
  std::cout << "PASS the Gecko runtime is unchanged (" << runtimeBefore.size() << " entries)" << std::endl;
  std::cout << "=== ALL GECKO HOST TESTS PASSED ===" << std::endl;
  return 0;
}
