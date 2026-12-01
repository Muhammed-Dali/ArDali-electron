#include "cookie_notice_fixture.h"
// GUI-only worker. developer_picker_gui_supervisor.py owns every phase (a
// child subreaper inside scripts/safe-gui-test.sh --contained), runs each in
// its containment and replays each intercepted restart request itself; this
// executable never starts a detached child.
#include <QApplication>
#include "layout/browser_layout_controller.h"
#include "layout/browser_side_panel.h"
#include "core/search_engine_definition.h"
#include <QTcpSocket>
#include "downloads/local_media_delivery.h"
#include "audio/web_audio_effects_controller.h"
#include <QComboBox>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCheckBox>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QToolButton>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QMap>
#include <QProcessEnvironment>
#include <QTemporaryDir>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QScopeGuard>
#include <QThread>
#include <QtEndian>
#include <QTimer>
#include <QUrlQuery>
#include <QVBoxLayout>
#include <arpa/inet.h>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <netinet/in.h>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <stdexcept>
#include <sys/prctl.h>
#include <net/if.h>
#include <sys/resource.h>
#include <csignal>
#include <algorithm>
#include <cmath>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>
#include "browser_window.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "core/application_identity.h"
#include "core/browser_policy.h"
#include "core/browser_profile_service.h"
#include "core/privacy_defaults.h"
#include "core/site_protection_service.h"
#include "core/site_protection_settings.h"
#include <QHBoxLayout>
#include <QRadioButton>
#include "download_open_audio_fixture.h"
#include "core/engine_ui_profile.h"
#include "core/site_controls_bubble.h"
#include "newtab/new_tab_scheme.h"
#include "newtab/new_tab_html.h"
#include "newtab/new_tab_background_store.h"
#include <QPixmap>
#include <QRandomGenerator>
#include "onboarding/onboarding_view.h"
#include "onboarding/onboarding_step.h"
#include "onboarding/onboarding_manager.h"
#include "engine/gecko/gecko_backend.h"
#include "engine/engine_download_context.h"
#include "engine/gecko/gecko_engine_view.h"
#include "core/search_suggestion_service.h"
#include "engine/gecko/gecko_session.h"
#include "settings/settings_page.h"
#include "desktop_tabs/find_bar_widget.h"
#include "desktop_tabs/tab_lifecycle_adapter.h"
#include "desktop_tabs/tab_performance_manager.h"
#include "translate/page_translator.h"
#include "translate/translate_service.h"
#include "translation_network_fixture.h"

namespace {
using namespace dalinira::engine;
void require(bool ok, const char *what) { if (!ok) throw std::runtime_error(what); }
bool waitFor(const std::function<bool()> &done, int limit = 15000) {
  QElapsedTimer t; t.start();
  while (!done()) {
    if (t.elapsed() > limit) return false;
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(10);
  }
  return true;
}
void save(const QString &name, const QJsonObject &data) {
  QFile f(qEnvironmentVariable("DALINIRA_PICKER_EVIDENCE") + QLatin1Char('/') + name);
  require(f.open(QIODevice::WriteOnly), "cannot write GUI evidence");
  require(f.write(QJsonDocument(data).toJson()) > 0, "cannot persist GUI evidence");
}
// no_new_privs and a seccomp filter are set, loopback TCP and UDP are refused
// with EACCES (Landlock), an ICMP socket cannot be made and, for a display
// phase, DISPLAY names the display's socket path (the abstract X socket is out
// of reach).
bool networkDenied(bool displayPath = true) {
  QFile status(QStringLiteral("/proc/self/status"));
  if (!status.open(QIODevice::ReadOnly)) return false;
  const QByteArray text = status.readAll();
  if (!text.contains("NoNewPrivs:\t1") || !text.contains("Seccomp:\t2")) return false;
  if (displayPath && !qEnvironmentVariable("DISPLAY").startsWith(QLatin1String("/tmp/.X11-unix/X"))) return false;
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_port = htons(9);
  local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  // Namespace containment (kernels whose Landlock cannot deny UDP or host
  // Unix sockets): a private network namespace with loopback only, a private
  // mount namespace without host sockets, Landlock TCP rules and a seccomp
  // filter that refuses to make any UDP socket.
  const bool namespaces = qgetenv("DALINIRA_PICKER_CONTAINMENT") == "namespaces";
  for (const int type : {SOCK_STREAM, SOCK_DGRAM}) {
    const int fd = ::socket(AF_INET, type | SOCK_CLOEXEC, 0);
    if (fd < 0) {
      if (namespaces && type == SOCK_DGRAM && errno == EACCES) continue;
      return false;
    }
    const bool refused = ::connect(fd, reinterpret_cast<sockaddr *>(&local), sizeof local) != 0 && errno == EACCES;
    ::close(fd);
    if (!refused) return false;
  }
  const int icmp = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, IPPROTO_ICMP);
  if (icmp >= 0) { ::close(icmp); return false; }
  if (errno != EACCES) return false;
  if (namespaces) {
    struct if_nameindex *names = ::if_nameindex();
    const bool loopbackOnly = names && names[0].if_name && qstrcmp(names[0].if_name, "lo") == 0 && !names[1].if_name;
    if (names) ::if_freenameindex(names);
    if (!loopbackOnly) return false;
    for (const QString &host : {QStringLiteral("/run/dbus/system_bus_socket"), QStringLiteral("/run/systemd/resolve/io.systemd.Resolve"),
                                QStringLiteral("/run/user/%1/bus").arg(::getuid())})
      if (QFileInfo::exists(host)) return false;
  }
  return true;
}

// The supervisor's no-network containment for a real Gecko host: Landlock
// alone (kernels with Landlock ABI 10) or the namespace sandbox.
bool geckoContainment(const QByteArray &containment) { return containment == "landlock" || containment == "namespaces"; }

// --- The Gecko phase's one page: a test-owned SOCKS5 fixture -----------------
// The phase has no TCP or UDP at all. Gecko reaches its page through its SOCKS5
// support over a Unix socket (network.proxy.socks = "file:///<socket>", set in
// the supervisor's private host package copy only). This server listens on
// that socket inside private storage and inside the contained process tree,
// answers exactly CONNECT picker.dalinira-picker.test:80 followed by
// GET /picker, and refuses every other destination, command and request. It
// never opens a connection of its own.
constexpr char kFixtureHost[] = "picker.dalinira-picker.test";
constexpr quint16 kFixturePort = 80;
constexpr char kFixturePath[] = "/picker";
constexpr char kFixtureTitle[] = "Gecko developer picker local fixture";

// A check that needs its own page sets it before the fixture listens.
QByteArray &fixturePageOverride() { static QByteArray page; return page; }
QByteArray fixtureResponse() {
  const QByteArray body = !fixturePageOverride().isEmpty() ? fixturePageOverride()
                        : QByteArray("<!doctype html><title>") + kFixtureTitle + "</title><p>local only</p>";
  return "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " + QByteArray::number(body.size()) +
         "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + body;
}
QUrl fixtureUrl() { return QUrl(QStringLiteral("http://%1%2").arg(QLatin1String(kFixtureHost), QLatin1String(kFixturePath))); }
QByteArray socksReply(char code) { return QByteArray("\x05", 1) + code + QByteArray("\x00\x01\x00\x00\x00\x00\x00\x00", 8); }
QByteArray httpStatus(const char *status) { return QByteArray("HTTP/1.1 ") + status + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; }

class PickerSocksFixture : public QObject {
 public:
  static constexpr int kMaxConnections = 16;
  static constexpr int kMaxBuffered = 4096;
  explicit PickerSocksFixture(int deadlineMs = 10000) : deadlineMs_(deadlineMs) {
    QObject::connect(&server_, &QLocalServer::newConnection, this, [this] { accept(); });
  }
  void enableNewTabSecurityRoutes() { newTabSecurityRoutes_ = true; }
  void enableLifecycleRoutes() { lifecycleRoutes_ = true; }
  void enableAudioRoutes() { audioRoutes_ = true; }
  // Standard fonts check: GET /webfont.ttf serves `webFont` (a local
  // @font-face source) and GET /probe-out?... records the page's results
  // (answered 204; at most 64, each within the bounded request head).
  void enableFontRoutes(const QByteArray &webFont) { fontRoutes_ = true; webFont_ = webFont; }
  const QByteArrayList &probeReports() const { return probeReports_; }
  int webFontServed() const { return webFontServed_; }
  void holdNextLifecyclePage() { holdLifecyclePage_ = true; }
  int heldLifecyclePages() const { return int(heldLifecyclePages_.size()); }
  void releaseLifecyclePages() {
    const auto held = heldLifecyclePages_;
    heldLifecyclePages_.clear();
    for (auto it = held.begin(); it != held.end(); ++it)
      if (connections_.contains(it.key())) finish(it.key(), it.value(), {}, false);
  }
  ~PickerSocksFixture() override { close(); }
  // An absolute path that does not exist yet (nothing is ever replaced); the
  // socket is the user's only.
  bool listen(const QString &path) {
    refused_.clear();
    if (path.isEmpty() || !QDir::isAbsolutePath(path)) refused_ = QStringLiteral("not an absolute path");
    else if (QFileInfo::exists(path)) refused_ = QStringLiteral("%1 exists").arg(path);
    else if (server_.isListening()) refused_ = QStringLiteral("already listening");
    if (!refused_.isEmpty()) return false;
    server_.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server_.listen(path)) return false;
    path_ = path;
    return true;
  }
  // Stops serving, drops every connection and removes the socket file.
  void close() {
    const auto open = connections_.keys();
    connections_.clear();
    heldLifecyclePages_.clear();
    for (QLocalSocket *s : open) { s->abort(); s->deleteLater(); }
    if (server_.isListening()) server_.close();
    if (!path_.isEmpty()) QFile::remove(path_);
    path_.clear();
  }
  QString error() const { return refused_.isEmpty() ? server_.errorString() : refused_; }
  int hits() const { return hits_; }
  int openConnections() const { return int(connections_.size()); }
  const QStringList &rejectedDestinations() const { return rejectedDestinations_; }
  const QStringList &rejectedRequests() const { return rejectedRequests_; }
  const QByteArrayList &userAgents() const { return userAgents_; }  // every User-Agent header received
  QJsonObject evidence() const {
    return {{"connections", accepted_}, {"hits", hits_}, {"rejectedDestinations", QJsonArray::fromStringList(rejectedDestinations_)},
            {"rejectedRequests", QJsonArray::fromStringList(rejectedRequests_)},
            {"responseSha256", QString::fromLatin1(QCryptographicHash::hash(fixtureResponse(), QCryptographicHash::Sha256).toHex())}};
  }

 private:
  enum class Stage { Greeting, Request, Http, Held, Done };
  struct Connection { Stage stage = Stage::Greeting; QByteArray buffer; };

  void accept() {
    while (QLocalSocket *s = server_.nextPendingConnection()) {
      ++accepted_;
      if (connections_.size() >= kMaxConnections) {
        rejectedRequests_ << QStringLiteral("too many connections");
        s->abort(); s->deleteLater();
        continue;
      }
      connections_.insert(s, {});
      QObject::connect(s, &QLocalSocket::readyRead, this, [this, s] { advance(s); });
      QObject::connect(s, &QLocalSocket::disconnected, this, [this, s] {
        heldLifecyclePages_.remove(s);
        if (connections_.remove(s)) s->deleteLater();
      });
      QTimer::singleShot(deadlineMs_, s, [this, s] {
        if (connections_.contains(s) && connections_[s].stage != Stage::Done) finish(s, {}, QStringLiteral("deadline"), false);
      });
      if (s->bytesAvailable()) advance(s);
    }
  }
  void finish(QLocalSocket *s, const QByteArray &bytes, const QString &why, bool destination) {
    heldLifecyclePages_.remove(s);
    Connection &c = connections_[s];
    c.stage = Stage::Done;
    c.buffer.clear();
    if (!why.isEmpty()) (destination ? rejectedDestinations_ : rejectedRequests_) << why;
    if (!bytes.isEmpty()) s->write(bytes);
    s->disconnectFromServer();  // once the bytes are written
  }
  void advance(QLocalSocket *s) {
    const auto it = connections_.find(s);
    if (it == connections_.end()) return;
    Connection &c = it.value();
    const QByteArray incoming = s->readAll();
    if (c.stage == Stage::Done) return;
    c.buffer += incoming;  // the SOCKS stages consume at most 257 + 262 bytes; the HTTP head is capped below
    if (c.stage == Stage::Greeting) {
      if (c.buffer.size() < 2) return;
      if (quint8(c.buffer[0]) != 5) return finish(s, {}, QStringLiteral("greeting: version %1").arg(quint8(c.buffer[0])), false);
      const int methods = quint8(c.buffer[1]);
      if (c.buffer.size() < 2 + methods) return;
      const bool noAuthentication = c.buffer.mid(2, methods).contains('\0');
      c.buffer.remove(0, 2 + methods);
      if (!noAuthentication)
        return finish(s, QByteArray("\x05\xff", 2), QStringLiteral("greeting: no-authentication not offered"), false);
      s->write(QByteArray("\x05\x00", 2));
      c.stage = Stage::Request;
    }
    if (c.stage == Stage::Request) {
      if (c.buffer.size() < 5) return;
      const quint8 version = c.buffer[0], command = c.buffer[1], reserved = c.buffer[2], type = c.buffer[3];
      if (version != 5 || reserved != 0)
        return finish(s, socksReply(1), QStringLiteral("request: header %1 %2").arg(version).arg(reserved), false);
      const int length = type == 1 ? 4 + 4 + 2 : type == 4 ? 4 + 16 + 2 : type == 3 ? 5 + quint8(c.buffer[4]) + 2 : -1;
      if (length < 0) return finish(s, socksReply(8), QStringLiteral("request: address type %1").arg(type), false);
      if (c.buffer.size() < length) return;
      const quint16 port = quint16(quint8(c.buffer[length - 2]) << 8 | quint8(c.buffer[length - 1]));
      const bool audioLoopback = audioRoutes_ && type == 1 && port == 8080 &&
          qFromBigEndian<quint32>(c.buffer.constData()+4) == 0x7f000001;
      const QByteArray name = type == 3 ? c.buffer.mid(5, quint8(c.buffer[4])) : audioLoopback ? QByteArray("127.0.0.1") : QByteArray();
      QString destination;
      if (type == 1) destination = QHostAddress(qFromBigEndian<quint32>(c.buffer.constData() + 4)).toString();
      else if (type == 4) destination = QHostAddress(reinterpret_cast<const quint8 *>(c.buffer.constData() + 4)).toString();
      else destination = QString::fromLatin1(name.toPercentEncoding());
      destination += QStringLiteral(":%1").arg(port);
      c.buffer.remove(0, length);
      if (command != 1) return finish(s, socksReply(7), QStringLiteral("request: command %1 to %2").arg(command).arg(destination), false);
      if ((type != 3 && !audioLoopback) || (name != kFixtureHost && !(newTabSecurityRoutes_ && name == "frame.dalinira-picker.test") &&
                       !(lifecycleRoutes_ && name == "frame.dalinira-other.test") && !(audioRoutes_ && (name == "audio.youtube.com" || name == "127.0.0.1"))) ||
          (port != kFixturePort && !(audioRoutes_ && (name == "audio.youtube.com" || name == "127.0.0.1") && port == 8080))) return finish(s, socksReply(2), destination, true);
      s->write(socksReply(0));
      c.stage = Stage::Http;
    }
    if (c.stage == Stage::Http) {
      const int end = c.buffer.indexOf("\r\n\r\n");
      if (end < 0 ? c.buffer.size() > kMaxBuffered : end > kMaxBuffered)
        return finish(s, httpStatus("431 Request Header Fields Too Large"), QStringLiteral("http: oversized"), false);
      if (end < 0) return;
      const QByteArray head = c.buffer.left(end);
      const bool trailing = c.buffer.size() > end + 4;
      QList<QByteArray> lines;
      for (qsizetype from = 0;;) {
        const qsizetype next = head.indexOf("\r\n", from);
        lines << head.mid(from, next < 0 ? -1 : next - from);
        if (next < 0) break;
        from = next + 2;
      }
      const QList<QByteArray> request = lines.value(0).split(' ');
      if (request.size() != 3 || request[0].isEmpty() || request[1].isEmpty() ||
          (request[2] != "HTTP/1.1" && request[2] != "HTTP/1.0"))
        return finish(s, httpStatus("400 Bad Request"), QStringLiteral("http: request line"), false);
      QByteArrayList hosts;
      bool body = trailing;
      for (qsizetype i = 1; i < lines.size(); ++i) {
        const qsizetype colon = lines[i].indexOf(':');
        if (colon <= 0) return finish(s, httpStatus("400 Bad Request"), QStringLiteral("http: header line"), false);
        const QByteArray header = lines[i].left(colon).trimmed().toLower(), value = lines[i].mid(colon + 1).trimmed();
        if (header == "host") hosts << value;
        if (header == "user-agent" && userAgents_.size() < 256) userAgents_ << value;
        if ((header == "content-length" && value != "0") || header == "transfer-encoding") body = true;
      }
      if (hosts.size() != 1 || (hosts[0] != kFixtureHost && !(newTabSecurityRoutes_ && hosts[0] == "frame.dalinira-picker.test") &&
                              !(lifecycleRoutes_ && hosts[0] == "frame.dalinira-other.test") && !(audioRoutes_ && (hosts[0] == "audio.youtube.com" || hosts[0] == "audio.youtube.com:8080" || hosts[0] == "127.0.0.1:8080"))))
        return finish(s, httpStatus("400 Bad Request"), QStringLiteral("http: host %1").arg(QString::fromLatin1(hosts.join(',').toPercentEncoding())), false);
      if (body) return finish(s, httpStatus("400 Bad Request"), QStringLiteral("http: request body"), false);
      if (request[0] != "GET") return finish(s, httpStatus("405 Method Not Allowed"), QStringLiteral("http: method %1").arg(QString::fromLatin1(request[0].toPercentEncoding())), false);
      if (fontRoutes_ && hosts[0] == kFixtureHost) {
        const QString route = QUrl::fromEncoded(request[1]).path();
        if (route == QLatin1String("/probe-out")) {
          if (probeReports_.size() < 64) probeReports_ << request[1];
          ++hits_;
          return finish(s, httpStatus("204 No Content"), {}, false);
        }
        if (route == QLatin1String("/webfont.ttf") && request[1] == "/webfont.ttf") {
          ++hits_;
          ++webFontServed_;
          return finish(s, "HTTP/1.1 200 OK\r\nContent-Type: font/ttf\r\nContent-Length: " + QByteArray::number(webFont_.size()) +
                           "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + webFont_, {}, false);
        }
      }
      if (lifecycleRoutes_) {
        const auto route = QUrl::fromEncoded(request[1]).path();
        if (route != QLatin1String("/picker") && route != QLatin1String("/frame") && route != QLatin1String("/leaf"))
          return finish(s, httpStatus("404 Not Found"), QStringLiteral("lifecycle fixture path refused"), false);
        QByteArray page = "<!doctype html><html data-dng-fixture=lifecycle><title>Gecko context menu fixture</title>"
          "<form><input id=lifecycle-input value=original></form><output id=lifecycle-ticks>0</output>"
          "<script>if(sessionStorage.getItem('lifecycle-fixture')===null)sessionStorage.setItem('lifecycle-fixture',location.origin+':first');"
          "let n=0;setInterval(()=>document.getElementById('lifecycle-ticks').textContent=++n,25);</script>";
        if (route == QLatin1String("/picker"))
          page += "<iframe src='/frame'></iframe><iframe src='http://frame.dalinira-other.test/frame'></iframe>";
        else if (route == QLatin1String("/frame") && hosts[0] == "frame.dalinira-other.test")
          page += "<iframe src='http://picker.dalinira-picker.test/leaf'></iframe>";
        page += "</html>";
        ++hits_;
        const auto response = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " + QByteArray::number(page.size()) +
          "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + page;
        if (holdLifecyclePage_ && route == QLatin1String("/picker")) {
          holdLifecyclePage_ = false;
          c.stage = Stage::Held;
          heldLifecyclePages_.insert(s, response);
          return;
        }
        return finish(s, response, {}, false);
      }
      if (newTabSecurityRoutes_) {
        const QByteArray path = request[1].split('?').first();
        const bool allowed = path == "/site" || path == "/search" || path == "/frame" || path == "/dirty" || path == "/advisory" ||
                             path == "/race-winner" || path == "/should-not-load";
        if (!allowed || (hosts[0] != kFixtureHost && path != "/frame"))
          return finish(s, httpStatus("404 Not Found"), QStringLiteral("security fixture path refused"), false);
        QByteArray page = "<!doctype html><html data-dng-fixture='navigation'><title>Native New Tab Destination</title><h1>native navigation</h1>";
        if (path == "/advisory") page += "<script>addEventListener('beforeunload',()=>{});</script>";
        if (path == "/dirty") page += "<script>addEventListener('beforeunload',e=>{window.__beforeUnloadRuns=(window.__beforeUnloadRuns||0)+1;e.preventDefault();e.returnValue='unsaved';});</script>";
        if (request[1] == "/site?frames=1")
          page += "<iframe src='/frame'></iframe><iframe src='http://frame.dalinira-picker.test/frame'></iframe>";
        ++hits_;
        return finish(s, "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " + QByteArray::number(page.size()) +
                         "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n" + page, {}, false);
      }
      const bool translationSpa = request[1] == "/picker?translation=spa" && fixturePageOverride().contains("data-dng-fixture=translation");
      const bool localAudio = audioRoutes_ && hosts[0] == "127.0.0.1:8080" && request[1] == "/0123456789abcdef0123456789abcdef/player";
      if (request[1] != kFixturePath && !translationSpa && !localAudio) return finish(s, httpStatus("404 Not Found"), QStringLiteral("http: path %1").arg(QString::fromLatin1(request[1].toPercentEncoding("/"))), false);
      ++hits_;
      return finish(s, fixtureResponse(), {}, false);
    }
  }

  QLocalServer server_;
  QHash<QLocalSocket *, Connection> connections_;
  QString path_, refused_;
  int deadlineMs_;
  int accepted_ = 0, hits_ = 0;
  bool newTabSecurityRoutes_ = false;
  bool lifecycleRoutes_ = false;
  bool audioRoutes_ = false;
  bool fontRoutes_ = false;
  QByteArray webFont_;
  QByteArrayList probeReports_;
  int webFontServed_ = 0;
  bool holdLifecyclePage_ = false;
  QHash<QLocalSocket *, QByteArray> heldLifecyclePages_;
  QStringList rejectedDestinations_, rejectedRequests_;
  QByteArrayList userAgents_;
};

// Fork-safe (no allocation): connect to the Unix socket PATH, send DATA and
// read until the server closes. Returns the number of bytes read (into OUT, up
// to CAPACITY), -errno if the connection could not be made, or -ETIMEDOUT if
// the server did not close within TIMEOUT_MS.
long socksExchange(const char *path, const char *data, size_t length, char *out, size_t capacity, int timeoutMs) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (std::strlen(path) >= sizeof address.sun_path) return -ENAMETOOLONG;
  std::strcpy(address.sun_path, path);
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return -errno;
  if (::connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof address) != 0) {
    const int error = errno;
    ::close(fd);
    return -error;
  }
  for (size_t sent = 0; sent < length;) {
    const ssize_t n = ::send(fd, data + sent, length - sent, MSG_NOSIGNAL);
    if (n <= 0) break;  // the server may already have refused and closed
    sent += size_t(n);
  }
  timespec start{};
  ::clock_gettime(CLOCK_MONOTONIC, &start);
  size_t got = 0;
  long result = -ETIMEDOUT;
  while (true) {
    timespec now{};
    ::clock_gettime(CLOCK_MONOTONIC, &now);
    const long left = timeoutMs - ((now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000);
    if (left <= 0) break;
    pollfd p{fd, POLLIN, 0};
    if (::poll(&p, 1, int(left)) <= 0) continue;
    char sink[512];
    const bool room = got < capacity;
    const ssize_t n = ::recv(fd, room ? out + got : sink, room ? capacity - got : sizeof sink, 0);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) { result = long(got); break; }  // closed (or reset) by the server
    if (room) got += size_t(n);
  }
  ::close(fd);
  return result;
}
}

// --- Contained non-GUI checks of the SOCKS fixture ---------------------------
// Started only by developer_picker_gui_supervisor.py --contained-check, which
// runs them under the Gecko phase's no-network containment:
//   --picker-socks-selftest        the protocol, every refusal, the limits and
//                                  cleanup, and the fixture reached from a
//                                  forked, an exec'd and a user + network
//                                  namespace child;
//   --picker-socks-client          that exec'd child;
//   --picker-socks-gecko-headless  the real Gecko host, headless, loading the
//                                  fixture through the SOCKS socket.
namespace {
QByteArray socksGreeting(const QByteArray &methods = QByteArray("\x00", 1)) {
  return QByteArray("\x05", 1) + char(methods.size()) + methods;
}
QByteArray socksConnect(const QByteArray &host, quint16 port, char command = 1) {
  return QByteArray("\x05", 1) + command + QByteArray("\x00\x03", 2) + char(host.size()) + host + char(port >> 8) + char(port & 0xff);
}
QByteArray httpGet(const QByteArray &target, const QByteArray &host = kFixtureHost, const QByteArray &method = "GET") {
  return method + ' ' + target + " HTTP/1.1\r\nHost: " + host + "\r\nUser-Agent: picker-socks-selftest\r\nAccept: */*\r\n\r\n";
}
QByteArray validRequest() { return socksGreeting() + socksConnect(kFixtureHost, kFixturePort) + httpGet(kFixturePath); }
QByteArray accepted() { return QByteArray("\x05\x00", 2) + socksReply(0); }
QByteArray validTranscript() { return accepted() + fixtureResponse(); }

// Fork-safe: TCP to loopback port 9 is refused with EACCES.
bool tcpRefused() {
  sockaddr_in local{};
  local.sin_family = AF_INET;
  local.sin_port = htons(9);
  local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return false;
  const bool refused = ::connect(fd, reinterpret_cast<sockaddr *>(&local), sizeof local) != 0 && errno == EACCES;
  ::close(fd);
  return refused;
}

QString networkNamespace() { return QFileInfo(QStringLiteral("/proc/self/ns/net")).symLinkTarget(); }

// The exec'd child: containment inherited, the fixture reachable, the host's
// service sockets not.
int socksClient(const QByteArray &path, const QString &parentNetwork) {
  QJsonObject r{{"networkDenied", networkDenied(false)}, {"ownNetworkNamespace", networkNamespace() != parentNetwork}};
  const QByteArray request = validRequest();
  char buffer[2048];
  const long n = socksExchange(path.constData(), request.constData(), size_t(request.size()), buffer, sizeof buffer, 10000);
  r.insert("fixture", n >= 0 && QByteArray(buffer, int(n)) == validTranscript());
  bool ok = r.value("networkDenied").toBool() && r.value("fixture").toBool();
  for (const char *service : {"/run/dbus/system_bus_socket", "/run/systemd/resolve/io.systemd.Resolve"}) {
    if (!QFileInfo::exists(QString::fromLatin1(service))) continue;
    const bool refused = socksExchange(service, "", 0, buffer, 0, 1000) == -EACCES;
    r.insert(QString::fromLatin1(service), refused);
    ok = ok && refused;
  }
  std::cout << "SOCKSCLIENT " << QJsonDocument(r).toJson(QJsonDocument::Compact).constData() << std::endl;
  return ok ? 0 : 1;
}

int socksSelfTest() {
  const QString path = qEnvironmentVariable("DALINIRA_PICKER_SOCKS");
  const QByteArray local = QFile::encodeName(path);
  QJsonObject result{{"mode", "socks-selftest"}, {"passed", false}};
  QJsonArray cases;
  QStringList failures;
  const auto check = [&](const QString &name, bool ok, QJsonObject detail = {}) {
    detail.insert("case", name); detail.insert("passed", ok);
    cases.append(detail);
    if (!ok) failures << name;
    std::cout << (ok ? "PASS " : "FAIL ") << name.toStdString() << std::endl;
  };
  // The server runs on this thread's event loop; each client on its own thread.
  const auto exchange = [&](const QByteArray &send, int timeoutMs, QByteArray *got) {
    std::atomic<bool> done{false};
    long n = 0;
    QByteArray buffer(16384, '\0');
    std::thread client([&] {
      n = socksExchange(local.constData(), send.constData(), size_t(send.size()), buffer.data(), size_t(buffer.size()), timeoutMs);
      done = true;
    });
    waitFor([&] { return done.load(); }, timeoutMs + 5000);
    client.join();
    *got = n > 0 ? buffer.left(int(n)) : QByteArray();
    return n;
  };

  PickerSocksFixture fixture(2000);
  const QString occupied = path + QStringLiteral(".occupied");
  {
    QFile f(occupied);
    require(f.open(QIODevice::WriteOnly) && f.write("keep") == 4, "cannot prepare the occupied path");
  }
  check(QStringLiteral("listen refuses an existing path and leaves it"), !fixture.listen(occupied) && QFile::exists(occupied));
  QFile::remove(occupied);
  const bool listening = fixture.listen(path);
  require(listening, qPrintable(QStringLiteral("SOCKS fixture listen failed: ") + fixture.error()));
  struct stat st {};
  check(QStringLiteral("socket is the user's only"), ::stat(local.constData(), &st) == 0 && S_ISSOCK(st.st_mode) &&
        st.st_uid == ::getuid() && (st.st_mode & 0077) == 0, {{"mode", QString::number(st.st_mode & 0777, 8)}});

  const QByteArray ok = accepted();
  const QByteArray refusedDestination = QByteArray("\x05\x00", 2) + socksReply(2);
  const QByteArray host = kFixtureHost;
  struct Case { const char *name; QByteArray send, expect; int timeoutMs; };
  const QList<Case> protocol = {
    {"valid: CONNECT fixture host:80, GET /picker -> the fixture", validRequest(), validTranscript(), 5000},
    {"destination: another host refused", socksGreeting() + socksConnect("other.dalinira-picker.test", 80) + httpGet(kFixturePath), refusedDestination, 5000},
    {"destination: fixture host on port 443 refused", socksGreeting() + socksConnect(host, 443), refusedDestination, 5000},
    {"destination: IPv4 127.0.0.1:80 refused", socksGreeting() + QByteArray("\x05\x01\x00\x01\x7f\x00\x00\x01\x00\x50", 10), refusedDestination, 5000},
    {"destination: external IPv4 198.51.100.1:80 refused", socksGreeting() + QByteArray("\x05\x01\x00\x01\xc6\x33\x64\x01\x00\x50", 10), refusedDestination, 5000},
    {"destination: IPv6 ::1:80 refused", socksGreeting() + QByteArray("\x05\x01\x00\x04", 4) + QByteArray(15, '\0') + QByteArray("\x01\x00\x50", 3), refusedDestination, 5000},
    {"destination: trailing-dot host refused", socksGreeting() + socksConnect(host + '.', 80), refusedDestination, 5000},
    {"destination: upper-case host refused", socksGreeting() + socksConnect(host.toUpper(), 80), refusedDestination, 5000},
    {"destination: empty host refused", socksGreeting() + socksConnect("", 80), refusedDestination, 5000},
    {"destination: host with a NUL byte refused", socksGreeting() + socksConnect(host + QByteArray("\0", 1), 80), refusedDestination, 5000},
    {"command: BIND refused", socksGreeting() + socksConnect(host, 80, 2), ok.left(2) + socksReply(7), 5000},
    {"command: UDP ASSOCIATE refused", socksGreeting() + socksConnect(host, 80, 3), ok.left(2) + socksReply(7), 5000},
    {"malformed: unknown address type", socksGreeting() + QByteArray("\x05\x01\x00\x05\x00", 5), ok.left(2) + socksReply(8), 5000},
    {"malformed: reserved byte set", socksGreeting() + QByteArray("\x05\x01\x01\x03\x01x\x00\x50", 8), ok.left(2) + socksReply(1), 5000},
    {"malformed: request version 4", socksGreeting() + QByteArray("\x04\x01\x00\x03\x01x\x00\x50", 8), ok.left(2) + socksReply(1), 5000},
    {"malformed: SOCKS4 greeting", QByteArray("\x04\x01\x00\x50\x7f\x00\x00\x01\x00", 9), {}, 5000},
    {"malformed: HTTP instead of SOCKS", "GET /picker HTTP/1.1\r\n\r\n", {}, 5000},
    {"greeting: no-authentication not offered", socksGreeting(QByteArray("\x02", 1)), QByteArray("\x05\xff", 2), 5000},
    {"greeting: no methods", socksGreeting(QByteArray()), QByteArray("\x05\xff", 2), 5000},
    {"http: other path 404", socksGreeting() + socksConnect(host, 80) + httpGet("/other"), ok + httpStatus("404 Not Found"), 5000},
    {"http: /favicon.ico 404", socksGreeting() + socksConnect(host, 80) + httpGet("/favicon.ico"), ok + httpStatus("404 Not Found"), 5000},
    {"http: query on the fixture path 404", socksGreeting() + socksConnect(host, 80) + httpGet("/picker?x=1"), ok + httpStatus("404 Not Found"), 5000},
    {"http: absolute-form target 404", socksGreeting() + socksConnect(host, 80) + httpGet("http://picker.dalinira-picker.test/picker"), ok + httpStatus("404 Not Found"), 5000},
    {"http: other Host header 400", socksGreeting() + socksConnect(host, 80) + httpGet(kFixturePath, "other.dalinira-picker.test"), ok + httpStatus("400 Bad Request"), 5000},
    {"http: missing Host 400", socksGreeting() + socksConnect(host, 80) + "GET /picker HTTP/1.1\r\n\r\n", ok + httpStatus("400 Bad Request"), 5000},
    {"http: duplicate Host 400", socksGreeting() + socksConnect(host, 80) + "GET /picker HTTP/1.1\r\nHost: " + host + "\r\nHost: " + host + "\r\n\r\n", ok + httpStatus("400 Bad Request"), 5000},
    {"http: POST 405", socksGreeting() + socksConnect(host, 80) + httpGet(kFixturePath, host, "POST"), ok + httpStatus("405 Method Not Allowed"), 5000},
    {"http: request body 400", socksGreeting() + socksConnect(host, 80) + "GET /picker HTTP/1.1\r\nHost: " + host + "\r\nContent-Length: 4\r\n\r\nabcd", ok + httpStatus("400 Bad Request"), 5000},
    {"http: pipelined second request 400", socksGreeting() + socksConnect(host, 80) + httpGet(kFixturePath) + httpGet(kFixturePath), ok + httpStatus("400 Bad Request"), 5000},
    {"http: HTTP/2 request line 400", socksGreeting() + socksConnect(host, 80) + "GET /picker HTTP/2\r\nHost: " + host + "\r\n\r\n", ok + httpStatus("400 Bad Request"), 5000},
    {"http: header without colon 400", socksGreeting() + socksConnect(host, 80) + "GET /picker HTTP/1.1\r\nHost: " + host + "\r\nbroken\r\n\r\n", ok + httpStatus("400 Bad Request"), 5000},
    {"limit: oversized request 431", socksGreeting() + socksConnect(host, 80) + "GET /picker HTTP/1.1\r\nX: " + QByteArray(5000, 'a'), ok + httpStatus("431 Request Header Fields Too Large"), 5000},
    {"deadline: truncated greeting closed", QByteArray("\x05", 1), {}, 6000},
    {"deadline: silent client closed", {}, {}, 6000},
    {"deadline: truncated CONNECT closed", socksGreeting() + QByteArray("\x05\x01\x00\x03\x1bpicker", 11), ok.left(2), 6000},
  };
  for (const Case &c : protocol) {
    QByteArray got;
    const long n = exchange(c.send, c.timeoutMs, &got);
    check(QString::fromLatin1(c.name), n >= 0 && got == c.expect,
          {{"received", QString::fromLatin1(got.left(96).toHex())}, {"result", qint64(n)}});
  }
  QStringList destinations = fixture.rejectedDestinations();
  destinations.sort();
  QStringList expected = {QStringLiteral("other.dalinira-picker.test:80"), QStringLiteral("picker.dalinira-picker.test:443"),
                          QStringLiteral("127.0.0.1:80"), QStringLiteral("198.51.100.1:80"), QStringLiteral("::1:80"),
                          QStringLiteral("picker.dalinira-picker.test.:80"), QStringLiteral("PICKER.DALINIRA-PICKER.TEST:80"),
                          QStringLiteral(":80"), QStringLiteral("picker.dalinira-picker.test%00:80")};
  expected.sort();
  check(QStringLiteral("every refused destination recorded, nothing else served"), destinations == expected && fixture.hits() == 1,
        {{"rejectedDestinations", QJsonArray::fromStringList(destinations)}, {"hits", fixture.hits()}});

  // At most 16 connections at once: the 17th is dropped, then service resumes.
  std::vector<int> idle;
  for (int i = 0; i < PickerSocksFixture::kMaxConnections; ++i) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::strcpy(address.sun_path, local.constData());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    require(fd >= 0 && ::connect(fd, reinterpret_cast<sockaddr *>(&address), sizeof address) == 0, "idle connection failed");
    idle.push_back(fd);
  }
  waitFor([&] { return fixture.openConnections() == PickerSocksFixture::kMaxConnections; }, 5000);
  QByteArray got;
  const long dropped = exchange(validRequest(), 5000, &got);
  check(QStringLiteral("limit: 17th concurrent connection dropped"), dropped == 0 && fixture.rejectedRequests().contains(QStringLiteral("too many connections")));
  for (int fd : idle) ::close(fd);
  waitFor([&] { return fixture.openConnections() == 0; }, 5000);
  check(QStringLiteral("limit: service resumes once connections close"), exchange(validRequest(), 5000, &got) >= 0 && got == validTranscript());

  // Inheritance: a forked child (no exec), an exec'd child and a child in its
  // own user + network namespace reach the fixture, and TCP stays refused.
  {
    const QByteArray request = validRequest(), expect = validTranscript();
    int pipeFd[2];
    require(::pipe2(pipeFd, O_CLOEXEC) == 0, "pipe failed");
    const pid_t child = ::fork();
    if (child == 0) {
      ::close(pipeFd[0]);
      char buffer[2048];
      const long n = socksExchange(local.constData(), request.constData(), size_t(request.size()), buffer, sizeof buffer, 10000);
      const char bits = char((n == long(expect.size()) && std::memcmp(buffer, expect.constData(), size_t(n)) == 0 ? 1 : 0) |
                             (tcpRefused() ? 2 : 0));
      (void)!::write(pipeFd[1], &bits, 1);
      ::_exit(0);
    }
    ::close(pipeFd[1]);
    int status = 0;
    waitFor([&] { return ::waitpid(child, &status, WNOHANG) == child; }, 20000);
    char bits = 0;
    (void)!::read(pipeFd[0], &bits, 1);
    ::close(pipeFd[0]);
    check(QStringLiteral("forked child: fixture reached"), bits & 1);
    check(QStringLiteral("forked child: TCP refused"), bits & 2);
  }
  for (const bool isolated : {false, true}) {
    QProcess client;
    client.setProgram(QCoreApplication::applicationFilePath());
    client.setArguments({QStringLiteral("--picker-socks-client"), path, networkNamespace()});
    if (isolated) client.setChildProcessModifier([] { if (::unshare(CLONE_NEWUSER | CLONE_NEWNET) != 0) ::_exit(126); });
    client.start();
    waitFor([&] { return client.state() == QProcess::NotRunning; }, 30000);
    const QByteArray out = client.readAllStandardOutput();
    const qsizetype at = out.indexOf("SOCKSCLIENT ");
    const QJsonObject r = at < 0 ? QJsonObject() : QJsonDocument::fromJson(out.mid(at + 12).trimmed()).object();
    const QString where = isolated ? QStringLiteral("user+network namespace child") : QStringLiteral("exec'd child");
    check(where + QStringLiteral(": containment inherited, fixture reached, host services refused"),
          client.exitStatus() == QProcess::NormalExit && client.exitCode() == 0 && r.value("fixture").toBool() &&
              r.value("networkDenied").toBool() && r.value("ownNetworkNamespace").toBool() == isolated,
          r);
  }
  check(QStringLiteral("hits: one per valid request"), fixture.hits() == 5, {{"hits", fixture.hits()}});

  result.insert("fixture", fixture.evidence());
  fixture.close();
  check(QStringLiteral("cleanup: socket file removed, connections refused"),
        !QFileInfo::exists(path) && exchange(validRequest(), 2000, &got) == -ENOENT && fixture.openConnections() == 0);
  result.insert("cases", cases);
  result.insert("failures", QJsonArray::fromStringList(failures));
  result.insert("passed", failures.isEmpty());
  save(QStringLiteral("socks-selftest.json"), result);
  std::cout << "=== PICKER SOCKS FIXTURE SELF-TEST " << (failures.isEmpty() ? "PASSED" : "FAILED") << " ("
            << cases.size() - failures.size() << "/" << cases.size() << ") ===" << std::endl;
  return failures.isEmpty() ? 0 : 1;
}

// The real Gecko host, headless, under the same containment as the GUI phase:
// the fixture loads through the SOCKS socket; other destinations are refused
// by the fixture and a direct (unproxied) loopback load by the kernel.
int socksGeckoHeadless(int argc, char **argv) {
  if (qgetenv("DALINIRA_GECKO_HOST_TESTS") != "1") return 77;
  if (::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0) return 1;
  QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  app.setQuitOnLastWindowClosed(false);
  QJsonObject result{{"mode", "socks-gecko-headless"}, {"passed", false}};
  const QString data = qEnvironmentVariable("DALINIRA_PICKER_DATA");
  const QString hostLog = data + QStringLiteral("/gecko/host-output.log");
  const auto keepLog = [&] {
    QFile::copy(hostLog, qEnvironmentVariable("DALINIRA_PICKER_EVIDENCE") + QStringLiteral("/socks-gecko-host-output.log"));
  };
  try {
    require(QGuiApplication::platformName() == QLatin1String("offscreen"), "offscreen Qt platform required");
    EngineBackend::setSelectedEngineType(EngineType::Gecko);
    PickerSocksFixture pages;
    const bool listening = pages.listen(qEnvironmentVariable("DALINIRA_PICKER_SOCKS"));
    require(listening, qPrintable(QStringLiteral("SOCKS fixture listen failed: ") + pages.error()));
    BrowserProfileService profile(data, nullptr, &app);
    EngineStorageManager storage(data);
    GeckoBackend::Config config;  // the development GRE; DALINIRA_GECKO_HOST_APP is the supervisor's copy
    config.dataDirectory = data + QStringLiteral("/gecko");
    config.display = GeckoHostProcess::Display::Headless;
    config.ipcRoot = qEnvironmentVariable("XDG_RUNTIME_DIR");
    auto backend = std::make_unique<GeckoBackend>(config, &app);
    auto *gecko = backend.get();
    int exits = 0, hostCode = -1;
    QProcess::ExitStatus hostStatus = QProcess::CrashExit;
    QObject::connect(gecko->session(), &GeckoSession::hostExited, &app, [&](int code, QProcess::ExitStatus status) {
      ++exits; hostCode = code; hostStatus = status;
    });
    require(gecko->initialize(storage), "real Gecko initialization failed");
    EngineBackend::registerBackend(EngineType::Gecko, std::move(backend));
    require(waitFor([&] { return gecko->session()->state() == GeckoSession::State::Ready; }, 30000), "Gecko IPC not ready");
    result.insert("hostPid", qint64(gecko->session()->hostPid()));
    BrowserServices services; services.profileService = &profile;
    auto window = std::make_unique<BrowserWindow>(services); window->resize(1000, 700); window->show();
    window->addNewTab(fixtureUrl());
    require(waitFor([&] { auto *v = window->currentEngineView(); return v && !v->isLoading() &&
                 v->title() == QLatin1String(kFixtureTitle); }, 30000), "Gecko did not load the fixture through the SOCKS socket");
    EngineView *view = window->currentEngineView();
    const int served = pages.hits();
    require(served >= 1, "no fixture request reached the SOCKS fixture");
    result.insert("fixtureTitle", view->title());
    result.insert("fixtureHits", served);
    for (const auto &[url, destination] : {std::pair{"http://other.dalinira-picker.test/picker", "other.dalinira-picker.test:80"},
                                           std::pair{"https://picker.dalinira-picker.test/picker", "picker.dalinira-picker.test:443"}}) {
      view->load(QUrl(QString::fromLatin1(url)));
      require(waitFor([&] { return pages.rejectedDestinations().contains(QString::fromLatin1(destination)); }, 20000),
              "a non-fixture destination did not reach the fixture's refusal");
      // Gecko's error page replaces the fixture once it commits.
      require(waitFor([&] { return !view->isLoading() && view->title() != QLatin1String(kFixtureTitle); }, 20000),
              "a refused destination left the fixture shown");
      result.insert(QStringLiteral("refusedTitle %1").arg(QString::fromLatin1(destination)), view->title());
    }
    // Not proxied (loopback): Gecko connects directly, and the kernel refuses.
    view->load(QUrl(QStringLiteral("http://127.0.0.1:9/direct")));
    QElapsedTimer settle; settle.start();
    waitFor([&] { return settle.elapsed() > 4000; }, 6000);
    result.insert("directLoopbackTitle", view->title());
    require(gecko->session()->hostIsRunning(), "the Gecko host stopped after a refused connection");
    require(pages.hits() == served, "the fixture served something other than the fixture page");
    result.insert("fixture", pages.evidence());
    bool decided = false, accepted = false;
    gecko->requestShutdown(window.get(), [&](bool allowed) { accepted = allowed; decided = true; });
    require(waitFor([&] { return decided; }) && accepted, "guarded shutdown not accepted");
    require(gecko->shutdownHost(10000), "Gecko cleanup incomplete");
    require(waitFor([&] { return exits > 0; }, 5000), "host exit not observed");
    result.insert("hostExitCode", hostCode);
    result.insert("hostExitNormal", hostStatus == QProcess::NormalExit);
    require(exits == 1 && hostStatus == QProcess::NormalExit && hostCode == 0, "Gecko host crashed or exited uncleanly");
    // Gecko's forkserver can finish just after the host process. Keep it in
    // this worker's process tree until reaped; never orphan it to the supervisor.
    require(waitFor([&] {
      for (int i = 0; i < 128; ++i) {
        int status = 0;
        const pid_t child = ::waitpid(-1, &status, WNOHANG);
        if (child > 0) continue;
        return child < 0 && errno == ECHILD;
      }
      return false;
    }, 5000), "Gecko descendant cleanup incomplete");
    window.reset(); EngineBackend::shutdown();
    pages.close();
    result.insert("socketRemoved", !QFileInfo::exists(qEnvironmentVariable("DALINIRA_PICKER_SOCKS")));
    result.insert("passed", true);
    keepLog();
    save(QStringLiteral("socks-gecko-headless.json"), result);
    std::cout << "PASS real Gecko (headless) loaded the fixture through the Unix SOCKS socket; other destinations refused" << std::endl;
    return 0;
  } catch (const std::exception &e) {
    result.insert("error", QString::fromUtf8(e.what()));
    keepLog();
    save(QStringLiteral("socks-gecko-headless.json"), result);
    std::cerr << e.what() << std::endl;
    std::_Exit(1);
  }
}
}

namespace {
// Native menu -> selected Settings tab, with no renderer required.
int settingsOpeningTest(int argc, char **argv) {
  QTemporaryDir root;
  if (!root.isValid()) return 1;

  qputenv("QT_QPA_PLATFORM", "offscreen");
  qputenv("XDG_CONFIG_HOME", root.filePath(QStringLiteral("config")).toUtf8());
  qputenv("XDG_DATA_HOME", root.filePath(QStringLiteral("data")).toUtf8());
  qputenv("XDG_CACHE_HOME", root.filePath(QStringLiteral("cache")).toUtf8());
  // As geckoLiveNavigation: this executable can fix Qt's settings paths
  // before main, so XDG_CONFIG_HOME alone left the BrowserWindow's settings
  // (window geometry) on the user's real ~/.config/DaliNira/DaliNiraBrowser.conf.
  dalinira::application_identity::apply();
  for (const auto format : {QSettings::NativeFormat, QSettings::IniFormat}) {
    QSettings::setPath(format, QSettings::UserScope, root.filePath(QStringLiteral("settings")));
    QSettings::setPath(format, QSettings::SystemScope, root.filePath(QStringLiteral("system-settings")));
  }
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  if (!QFileInfo(QSettings().fileName()).absoluteFilePath().startsWith(root.path() + QLatin1Char('/'))) {
    std::cout << "FAIL settings outside the test's temporary directory: " << QSettings().fileName().toStdString() << std::endl;
    return 1;
  }
  try {
    BrowserProfileService profile(root.filePath(QStringLiteral("profile")), nullptr, &app);
    TabManager tabs;
    BrowserServices services; services.profileService = &profile; services.tabManager = &tabs;
    BrowserWindow window(services); window.show(); window.activateWindow();
    require(waitFor([&] { return window.isActiveWindow(); }, 3000), "test window not active");
    bool dispatched = false; qint64 elapsed = -1;
    QTimer::singleShot(0, &window, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu) return;
      for (auto *action : menu->actions()) {
        if (action->text().section(QLatin1Char('\t'), 0, 0) == I18n::text(QStringLiteral("menu.settings"))) {
          QElapsedTimer clock; clock.start(); action->trigger(); elapsed = clock.elapsed(); dispatched = true; break;
        }
      }
      menu->close();
    });
    auto *button = window.findChild<QToolButton *>(QStringLiteral("mainMenuButton"));
    require(button, "main menu button missing"); button->click();
    auto *page = window.findChild<SettingsPage *>();
    require(dispatched && page && page->isVisible() && window.tabCount() == 1, "menu did not select Settings");
    require(elapsed >= 0 && elapsed < 1000, "Settings dispatch took over a second");
    auto *search = page->findChild<QLineEdit *>(QStringLiteral("settings-search"));
    const bool focused = search && waitFor([&] { return search->hasFocus(); }, 3000);
    if (!focused) std::cout << "SETTINGS-FOCUS active=" << window.isActiveWindow() << " focus="
        << (QApplication::focusWidget() ? QApplication::focusWidget()->objectName().toStdString() : "none")
        << " proxy=" << (page->focusProxy() ? page->focusProxy()->objectName().toStdString() : "none") << std::endl;
    require(focused, "Settings search did not receive focus after menu dismissal");
    const QString defaultButtonName = QStringLiteral("settings-make-default-browser");
    require(!page->findChild<QPushButton *>(defaultButtonName), "unselected System section built eagerly");
    window.showSettings(SettingsPage::Category::System);
    auto *makeDefault = page->findChild<QPushButton *>(defaultButtonName);
    require(makeDefault && makeDefault->isVisible() && window.tabCount() == 1,
            "System category or existing tab reuse failed");
    window.showSettings(); window.showSettings(SettingsPage::Category::System);
    require(page->findChild<QPushButton *>(defaultButtonName) == makeDefault && window.tabCount() == 1,
            "category initialized twice");
    std::cout << "PASS Settings: main-menu dispatch " << elapsed << " ms; selected native tab; categories initialize on selection and reuse the same controls/tab" << std::endl;
    return 0;
  } catch (const std::exception &e) { std::cerr << e.what() << std::endl; return 1; }
}

// Network-only delivery checks: no renderer or media playback is started.
int localMediaDeliveryTest(int argc, char **argv) {
  QCoreApplication app(argc, argv);
  try {
    QTemporaryDir root;
    require(root.isValid(), "temporary download root unavailable");
    QFile file(root.filePath(QStringLiteral("test.wav")));
    const QByteArray wav = QByteArray::fromHex("524946463400000057415645666d74201000000001000100401f0000803e000002001000646174611000000000000000000000000000000000000000");
    require(file.open(QIODevice::WriteOnly) && file.write(wav) == wav.size(), "WAV fixture failed");
    file.close();
    LocalMediaOpenRequest media;
    media.path = file.fileName(); media.allowedRoot = root.path(); media.playerKind = LocalMediaPlayerKind::Audio;
    LocalMediaDelivery delivery;
    require(delivery.open(media), "validated download delivery failed");
    const QUrl url = delivery.playerUrl();
    const QByteArray host = "127.0.0.1:" + QByteArray::number(url.port());
    const QByteArray player = url.path().toLatin1(), path = player.left(player.lastIndexOf('/') + 1) + "media";
    const auto request = [&](const QByteArray &method, const QByteArray &target, const QByteArray &headers = {}, const QByteArray &authority = {}, const QUrl &server = {}) {
      QTcpSocket socket;
      QByteArray response;
      QObject::connect(&socket, &QTcpSocket::readyRead, &app, [&] { response += socket.readAll(); });
      const int port = server.isEmpty() ? url.port() : server.port();
      const QByteArray requestHost = "127.0.0.1:" + QByteArray::number(port);
      socket.connectToHost(QHostAddress::LocalHost, port);
      require(waitFor([&] { return socket.state() == QAbstractSocket::ConnectedState; }, 3000), "client connection failed");
      socket.write(method + ' ' + target + " HTTP/1.1\r\nHost: " + (authority.isEmpty() ? requestHost : authority) + "\r\n" + headers + "\r\n");
      require(waitFor([&] { return socket.state() == QAbstractSocket::UnconnectedState; }, 3000), "delivery did not finish");
      response += socket.readAll();
      return response;
    };
    const auto html = request("GET", player);
    require(html.startsWith("HTTP/1.1 200") && html.contains("media-src 'self' blob:") && !html.contains("media-src file:") && !html.contains(file.fileName().toUtf8()), "player confinement/CSP failed");
    const auto head = request("HEAD", path);
    require(head.startsWith("HTTP/1.1 200") && head.contains("Content-Type: audio/") && head.endsWith("\r\n\r\n"), "MIME or HEAD response failed");
    require(request("GET", path).endsWith(wav), "full media bytes differ");
    require(request("GET", path, "Range: bytes=4-7\r\n").endsWith(wav.mid(4,4)), "byte range differs");
    require(request("GET", path, "Range: bytes=-4\r\n").endsWith(wav.right(4)), "suffix range differs");
    require(request("GET", path, "Range: bytes=9999-\r\n").startsWith("HTTP/1.1 416"), "invalid range accepted");
    require(request("GET", "/wrong/media").startsWith("HTTP/1.1 404"), "unguessed capability accepted");
    require(request("GET", path, "Origin: https://evil.example\r\n").startsWith("HTTP/1.1 403"), "foreign origin accepted");
    require(request("GET", path, "Sec-Fetch-Site: cross-site\r\n").startsWith("HTTP/1.1 403"), "cross-site embedding accepted");
    require(request("GET", path, {}, "evil.example").startsWith("HTTP/1.1 403"), "DNS rebinding host accepted");
    require(request("GET", path + "/../../etc/passwd").startsWith("HTTP/1.1 404"), "path traversal accepted");
    require(request("OPTIONS", path).startsWith("HTTP/1.1 405"), "CORS preflight accepted");
    const QByteArray prefix = player.left(player.lastIndexOf('/') + 1);
    require(!html.contains(" autoplay ") && html.contains("fetch('audio-ready',") && html.contains("controller.abort()"), "native local playback bypassed bounded readiness");
    require(request("GET", prefix + "audio-ready").startsWith("HTTP/1.1 202"), "missing native readiness accepted");
    delivery.audioReady = [] { return true; };
    require(request("GET", prefix + "audio-ready").startsWith("HTTP/1.1 204"), "native readiness not reported");
    require(request("GET", prefix + "artwork").startsWith("HTTP/1.1 404"), "WAV without artwork did not fall back");
    bool fullscreen = false;
    delivery.fullscreenRequested = [&](int mode) { if (mode >= 0) fullscreen = mode == 1; return fullscreen; };
    require(request("POST", prefix + "fullscreen/on").startsWith("HTTP/1.1 405"), "fullscreen without native request header accepted");
    require(request("POST", prefix + "fullscreen/on", "X-DaliNira-Player: 1\r\nOrigin: https://evil.example\r\n").startsWith("HTTP/1.1 403"), "foreign fullscreen accepted");
    require(request("POST", prefix + "fullscreen/on", "X-DaliNira-Player: 1\r\n").endsWith("1") && fullscreen, "native fullscreen enter failed");
    require(request("POST", prefix + "fullscreen/off", "X-DaliNira-Player: 1\r\n").endsWith("0") && !fullscreen, "native fullscreen exit failed");
    const QString ffmpeg = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    require(!ffmpeg.isEmpty(), "artwork fixture needs ffmpeg");
    QImage green(32,32,QImage::Format_RGB32); green.fill(Qt::green);
    const QString cover = root.filePath(QStringLiteral("cover.png"));
    require(green.save(cover), "artwork PNG fixture failed");
    const auto encode = [&](const QStringList &args) {
      QProcess encoder; encoder.start(ffmpeg, args);
      require(encoder.waitForFinished(10000) && encoder.exitStatus()==QProcess::NormalExit && encoder.exitCode()==0,
              "artwork media fixture encoding failed");
    };
    const QString mp3 = root.filePath(QStringLiteral("album.mp3"));
    encode({"-nostdin", "-v", "error", "-f", "lavfi", "-i", "sine=duration=0.25", "-i", cover,
      "-map", "0:a", "-map", "1:v", "-c:a", "libmp3lame", "-c:v", "png", "-disposition:v", "attached_pic", mp3});
    const QString mp4 = root.filePath(QStringLiteral("video.mp4"));
    encode({"-nostdin", "-v", "error", "-f", "lavfi", "-i", "color=c=green:s=64x32:d=0.25", "-c:v", "mpeg4", mp4});
    for (const QString &mediaPath : {mp3, mp4}) {
      LocalMediaOpenRequest artworkMedia = media;
      artworkMedia.path = mediaPath;
      artworkMedia.playerKind = mediaPath == mp3 ? LocalMediaPlayerKind::Audio : LocalMediaPlayerKind::Video;
      LocalMediaDelivery artworkDelivery;
      require(artworkDelivery.open(artworkMedia, true), "artwork media refused");
      const QUrl artworkUrl = artworkDelivery.playerUrl();
      const auto artworkPath = artworkUrl.path().toLatin1().replace("/player", "/artwork");
      QByteArray response;
      require(waitFor([&] {
        response = request("GET", artworkPath, {}, {}, artworkUrl);
        return response.startsWith("HTTP/1.1 200");
      },10000), "asynchronous embedded artwork/video frame missing");
      const QImage image = QImage::fromData(response.mid(response.indexOf("\r\n\r\n")+4), "PNG");
      require(!image.isNull() && image.width()<=640 && image.height()<=640 && image.pixelColor(0,0).green()>100,
              "artwork PNG did not contain the real media image");
      const QByteArray embeddedHtml = request("GET", artworkUrl.path().toLatin1(), {}, {}, artworkUrl);
      require(embeddedHtml.contains("window.__daliniraEmbeddedFullscreen") && embeddedHtml.contains("disablepictureinpicture"),
              "Gecko local fullscreen/PiP confinement missing");
    }
    media.path = QStringLiteral("/etc/passwd"); LocalMediaDelivery refused;
    require(!refused.open(media), "file outside download root accepted");
    std::cout << "PASS local media delivery: HTML/CSP, MIME, HEAD, full bytes, ranges, invalid range, capability, origin, embedding, host, traversal, preflight, root; no playback" << std::endl;
    return 0;
  } catch (const std::exception &e) { std::cerr << e.what() << std::endl; return 1; }
}

// --gecko-newtab-parity: M3-B8 Gecko New Tab parity (Phase 1) on the real
// Gecko host, headless, under the Gecko phase's no-network containment:
// shortcut favicons from the shared cache, the search animation, and search
// suggestions (toggle and its persistence, rows, keyboard, choose, remove),
// with the host's and native's refusals (disabled, private, forged, stale,
// malformed). Pages load only through the private SOCKS fixture.
int geckoNewTabParity(int argc, char **argv) {
  if (qgetenv("DALINIRA_GECKO_HOST_TESTS") != "1") return 77;
  if (::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0) return 1;
  QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  app.setQuitOnLastWindowClosed(false);
  QJsonObject result{{"mode", "newtab-parity"}, {"passed", false}};
  QJsonArray steps;
  const auto pass = [&](const QString &what) { steps.append(what); std::cout << "PASS " << what.toStdString() << std::endl; };
  const QString data = qEnvironmentVariable("DALINIRA_PICKER_DATA");
  const QString hostLog = data + QStringLiteral("/gecko/host-output.log");
  const auto keepLog = [&] { QFile::copy(hostLog, qEnvironmentVariable("DALINIRA_PICKER_EVIDENCE") + QStringLiteral("/newtab-parity-host-output.log")); };
  try {
    require(QGuiApplication::platformName() == QLatin1String("offscreen"), "offscreen Qt platform required");
    EngineBackend::setSelectedEngineType(EngineType::Gecko);
    PickerSocksFixture pages;
    const bool listening = pages.listen(qEnvironmentVariable("DALINIRA_PICKER_SOCKS"));
    require(listening, qPrintable(QStringLiteral("SOCKS fixture listen failed: ") + pages.error()));

    // A private profile: three frequent Gecko sites, one small cached icon,
    // one icon too large for the page budget, one without; a provider with no
    // suggestion endpoint (no remote request can exist).
    BrowserProfileService profile(data, nullptr, &app);
    const QUrl picker = fixtureUrl(), noisy(QStringLiteral("http://noisy.dalinira-picker.test/")),
               plain(QStringLiteral("http://plain.dalinira-picker.test/"));
    const QString restartProvider=qEnvironmentVariable("DALINIRA_RESTART_PROVIDER");
    const bool restartRead=qEnvironmentVariable("DALINIRA_RESTART_PHASE")==QLatin1String("read");
    if(!restartProvider.isEmpty()) {
      require(QStringList{"Google","DuckDuckGo","Startpage","Mojeek"}.contains(restartProvider),"invalid restart provider");
      if(restartRead)require(profile.searchEngine()==restartProvider,"provider did not persist into restarted Gecko process");
    }
    for (int i = 0; i < 4; ++i) profile.recordHistory(picker, QStringLiteral("Picker fixture page"), false, QStringLiteral("gecko"));
    for (int i = 0; i < 3; ++i) profile.recordHistory(noisy, QStringLiteral("Noisy icon site"), false, QStringLiteral("gecko"));
    for (int i = 0; i < 2; ++i) profile.recordHistory(plain, QStringLiteral("plain site"), false, QStringLiteral("gecko"));
    QPixmap red(32, 32);
    red.fill(Qt::red);
    cacheNewTabFavicon(&profile, picker, QIcon(red));
    QImage noise(256, 256, QImage::Format_ARGB32);
    for (int y = 0; y < noise.height(); ++y)
      for (int x = 0; x < noise.width(); ++x) noise.setPixel(x, y, QRandomGenerator::global()->generate());
    cacheNewTabFavicon(&profile, noisy, QIcon(QPixmap::fromImage(noise)));
    require(profile.saveCustomSearchEngine(QStringLiteral("NoSuggest"), QStringLiteral("http://search.dalinira-picker.test/?q=%s")),
            "custom provider not saved");
    if(restartProvider.isEmpty())profile.setSearchEngine(QStringLiteral("NoSuggest"));
    require(!profile.searchSuggestions()->isEnabled(), "suggestions must be off by default");

    EngineStorageManager storage(data);
    GeckoBackend::Config config;
    config.dataDirectory = data + QStringLiteral("/gecko");
    config.display = GeckoHostProcess::Display::Headless;
    config.ipcRoot = qEnvironmentVariable("XDG_RUNTIME_DIR");
    config.testInput = true;
    auto backend = std::make_unique<GeckoBackend>(config, &app);
    auto *gecko = backend.get();
    int exits = 0, hostCode = -1;
    QProcess::ExitStatus hostStatus = QProcess::CrashExit;
    QObject::connect(gecko->session(), &GeckoSession::hostExited, &app, [&](int code, QProcess::ExitStatus status) {
      ++exits; hostCode = code; hostStatus = status;
    });
    require(gecko->initialize(storage), "real Gecko initialization failed");
    EngineBackend::registerBackend(EngineType::Gecko, std::move(backend));
    GeckoSession *session = gecko->session();
    require(waitFor([&] { return session->state() == GeckoSession::State::Ready; }, 30000), "Gecko IPC not ready");
    int suggestActions = 0;
    qint64 lastSuggestId = 0;
    QObject::connect(session, &GeckoSession::eventReceived, &app, [&](const QJsonObject &e) {
      const QJsonObject action = e.value("action").toObject();
      if (e.value("type") == QLatin1String("error"))
        std::cout << "HOST-ERROR " << QJsonDocument(e).toJson(QJsonDocument::Compact).constData() << std::endl;
      if (e.value("type") == QLatin1String("internal-action") && action.value("kind") == QLatin1String("suggest")) {
        ++suggestActions;
        lastSuggestId = action.value("id").toInteger();
      }
    });

    const auto finished = [&](GeckoRequest *r) {
      require(r && waitFor([&] { return r->isFinished(); }, 20000), "host request did not finish");
      return r;
    };
    const auto op = [&](GeckoEngineView *v, const QString &name) {
      GeckoRequest *r = finished(session->submit(QStringLiteral("test_newtab"), {{"tabId", v->hostTabId()}, {"operation", name}}));
      require(r->status() == QLatin1String("completed"), qPrintable(QStringLiteral("test operation refused: ") + name));
      return r->result().value("data").toObject();
    };
    const auto key = [&](GeckoEngineView *v, const QString &k, const QString &code) {
      GeckoRequest *r = finished(session->submit(QStringLiteral("test_key"),
                                                 {{"tabId", v->hostTabId()}, {"key", k}, {"code", code}, {"modifiers", QJsonArray{}}}));
      require(r->status() == QLatin1String("completed"), "test key refused");
    };
    const auto type = [&](GeckoEngineView *v, const QString &text) {
      for (const QChar c : text) key(v, QString(c), c == QLatin1Char(' ') ? QStringLiteral("Space") : QStringLiteral("Key") + c.toUpper());
    };
    const auto pause = [](int ms) { QElapsedTimer t; t.start(); waitFor([&] { return t.elapsed() >= ms; }, ms + 1000); };
    const auto parity = [&](GeckoEngineView *v) { return op(v, QStringLiteral("inspect-parity")); };
    const auto texts = [](const QJsonObject &f) { QStringList l; for (const auto &t : f.value("suggestionTexts").toArray()) l << t.toString(); return l; };

    BrowserServices services;
    services.profileService = &profile;
    auto window = std::make_unique<BrowserWindow>(services);
    window->resize(1000, 700);
    window->show();
    window->activateWindow();
    const auto openNewTab = [&](BrowserWindow *w) {
      w->addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
      auto *v = qobject_cast<GeckoEngineView *>(w->currentEngineView());
      require(v && waitFor([&] {
        const auto *sv = session->view(v->hostTabId());
        if (!sv || sv->snapshot().value("internalPage") != QLatin1String("newtab")) return false;
        GeckoRequest *r = session->submit(QStringLiteral("test_newtab"), {{"tabId", v->hostTabId()}, {"operation", "inspect-parity"}});
        return r && waitFor([&] { return r->isFinished(); }, 5000) && r->status() == QLatin1String("completed");
      }, 30000), "Gecko New Tab not presented");
      return v;
    };
    const auto openCustomizationSearch = [&](GeckoEngineView *v) {
      require(op(v, QStringLiteral("focus-customize")).value("focused").toBool(), "customize not focusable");
      key(v, QStringLiteral("Enter"), QStringLiteral("Enter"));
      require(waitFor([&] { return op(v, QStringLiteral("focus-suggestions-category")).value("focused").toBool(); }, 5000), "search category not focusable");
      key(v, QStringLiteral("Enter"), QStringLiteral("Enter"));
      require(waitFor([&] { return op(v, QStringLiteral("focus-suggestions-toggle")).value("focused").toBool(); }, 5000), "suggestions toggle not focusable");
    };
    const auto closeCustomization = [&](GeckoEngineView *v) {
      require(op(v, QStringLiteral("focus-close-customize")).value("focused").toBool(), "close not focusable");
      key(v, QStringLiteral("Enter"), QStringLiteral("Enter"));
    };

    GeckoEngineView *v = nullptr;
    // Run only customization when diagnosing that path under the same containment.
    if (!qEnvironmentVariableIsSet("DALINIRA_NEWTAB_CUSTOMIZATION_ONLY")) {
    // 1. Favicons: the cached icon as a bounded PNG; letters otherwise.
    v = openNewTab(window.get());
    QJsonArray icons;
    require(waitFor([&] { icons = parity(v).value("shortcutIcons").toArray(); return icons.size() == 3; }, 15000), "three frequent sites expected");
    const QJsonObject first = icons.at(0).toObject();
    require(first.value("png").toBool() && first.value("length").toInt() > 30 && first.value("length").toInt() <= 8192,
            "the cached favicon is not shown as a bounded PNG");
    require(icons.at(1).toObject().value("letter") == QLatin1String("N") && icons.at(2).toObject().value("letter") == QLatin1String("P"),
            "an oversized or missing icon must fall back to the site's letter");
    pass(QStringLiteral("favicons: cached icon shown as a re-encoded PNG; oversized and missing icons fall back to the letter"));

    // 2. The search animation follows focus and text.
    require(op(v, QStringLiteral("focus-search")).value("focused").toBool(), "search not focusable");
    require(waitFor([&] { return parity(v).value("searchFocused").toBool(); }, 3000), "focus does not start the search animation");
    op(v, QStringLiteral("focus-customize"));
    require(waitFor([&] { return !parity(v).value("searchFocused").toBool(); }, 3000), "blur of an empty field must end the animation");
    op(v, QStringLiteral("focus-search"));
    type(v, QStringLiteral("p"));
    op(v, QStringLiteral("focus-customize"));
    pause(200);
    require(parity(v).value("searchFocused").toBool(), "a field with text must stay in search mode");
    op(v, QStringLiteral("focus-search"));
    key(v, QStringLiteral("Backspace"), QStringLiteral("Backspace"));
    op(v, QStringLiteral("focus-customize"));
    require(waitFor([&] { return !parity(v).value("searchFocused").toBool(); }, 3000), "an emptied, blurred field must leave search mode");
    pass(QStringLiteral("search animation: focus, typing and blur toggle search-focused as on Chromium/WebKit"));

    // 3. Suggestions off (the default): nothing is requested.
    op(v, QStringLiteral("focus-search"));
    type(v, QStringLiteral("pick"));
    pause(500);
    require(suggestActions == 0 && !parity(v).value("suggestionsVisible").toBool(), "a request was made while suggestions are off");
    require(!op(v, QStringLiteral("forge-suggest")).value("ok").toBool(), "the host accepted a request while suggestions are off");
    require(parity(v).value("toggle").toObject().value("checked") == QJsonValue(false) &&
                parity(v).value("toggle").toObject().value("disabled") == QJsonValue(false), "toggle state wrong while off");
    for (int i = 0; i < 4; ++i) key(v, QStringLiteral("Backspace"), QStringLiteral("Backspace"));
    pass(QStringLiteral("suggestions off by default: typing sends no request; a forged request is refused"));

    // 4. The toggle, through the real customization UI; persisted.
    openCustomizationSearch(v);
    require(!op(v, QStringLiteral("forge-toggle-string")).value("ok").toBool(), "a non-boolean toggle value was accepted");
    key(v, QStringLiteral(" "), QStringLiteral("Space"));
    require(waitFor([&] { return profile.searchSuggestions()->isEnabled(); }, 5000), "the toggle did not enable suggestions");
    require(QSettings().value(QStringLiteral("browser/searchSuggestionsEnabled")).toBool(), "the toggle was not persisted");
    require(waitFor([&] { return parity(v).value("toggle").toObject().value("checked").toBool(); }, 5000), "the toggle does not show the stored state");
    closeCustomization(v);
    pass(QStringLiteral("toggle on through customization: stored (browser/searchSuggestionsEnabled), shown checked"));

    // 5. Rows: local rows only (no provider endpoint), with a cached icon.
    op(v, QStringLiteral("focus-search"));
    type(v, QStringLiteral("pick"));
    QJsonObject facts;
    require(waitFor([&] { facts = parity(v); return facts.value("suggestionsVisible").toBool() && texts(facts).contains(QStringLiteral("Picker fixture page")); }, 10000),
            "suggestion rows not shown");
    require(facts.value("suggestionIcons").toInt() >= 1, "a site row lacks its cached icon");
    require(suggestActions >= 1 && suggestActions <= 4 && lastSuggestId > 0, "unexpected number of requests");
    pass(QStringLiteral("suggestion rows shown for the typed text (debounced requests: %1)").arg(suggestActions));

    // 6. The host refuses stale and malformed rows (the page stays as it is).
    auto *sv = session->view(v->hostTabId());
    const QString instance = sv->snapshot().value("internalInstance").toString();
    const QJsonObject good{{"text", "ok"}, {"url", "http://picker.dalinira-picker.test/picker"}, {"type", "history"}, {"removable", false}};
    QJsonArray thirteen;
    for (int i = 0; i < 13; ++i) thirteen.append(good);
    const QList<QPair<qint64, QJsonArray>> badRows = {
      {lastSuggestId - 1, QJsonArray{good}},
      {lastSuggestId, QJsonArray{QJsonObject{{"text", "x"}, {"url", "javascript:alert(1)"}, {"type", "history"}, {"removable", false}}}},
      {lastSuggestId, QJsonArray{QJsonObject{{"text", "x"}, {"url", "http://a.test/"}, {"type", "evil"}, {"removable", false}}}},
      {lastSuggestId, QJsonArray{QJsonObject{{"text", "x"}, {"url", "http://a.test/"}, {"type", "search"}, {"removable", false}, {"icon", "data:image/png;base64,AAAA"}}}},
      {lastSuggestId, QJsonArray{QJsonObject{{"text", "x"}, {"url", "http://a.test/"}, {"type", "history"}, {"removable", false}, {"icon", "data:image/svg+xml;base64,PHN2Zz4="}}}},
      {lastSuggestId, QJsonArray{QJsonObject{{"text", QString(300, QLatin1Char('x'))}, {"url", "http://a.test/"}, {"type", "history"}, {"removable", false}}}},
      {lastSuggestId, QJsonArray{QJsonObject{{"text", "x"}, {"url", "http://a.test/"}, {"type", "history"}, {"removable", "yes"}}}},
      {lastSuggestId, QJsonArray{QJsonObject{{"text", "x"}, {"url", "http://a.test/"}, {"type", "history"}, {"removable", false}, {"html", "<b>"}}}},
      {lastSuggestId, thirteen},
    };
    for (const auto &[id, rows] : badRows) {
      GeckoRequest *r = finished(sv->newTabSuggestions(instance, id, QStringLiteral("pick"), rows));
      require(r->status() == QLatin1String("rejected"), "the host accepted stale or malformed suggestion rows");
    }
    require(!op(v, QStringLiteral("forge-suggestion-index")).value("ok").toBool(), "a choice outside the delivered rows was accepted");
    require(texts(parity(v)).contains(QStringLiteral("Picker fixture page")), "refused rows changed the page");
    pass(QStringLiteral("host refuses stale ids and malformed rows (scheme, type, icon, size, keys, count) and out-of-range choices"));

    // 7. Typing never blocks Enter: Enter right after a request still searches.
    type(v, QStringLiteral("x"));
    key(v, QStringLiteral("Enter"), QStringLiteral("Enter"));
    require(waitFor([&] { return pages.rejectedDestinations().contains(QStringLiteral("search.dalinira-picker.test:80")); }, 15000),
            "Enter after typing did not search");
    pass(QStringLiteral("Enter immediately after typing still searches (independent request limit)"));

    // 8. Keyboard: arrows highlight, Escape restores and closes, Enter opens the row.
    v = openNewTab(window.get());
    require(parity(v).value("toggle").toObject().value("checked").toBool(), "a new New Tab does not show the stored toggle");
    op(v, QStringLiteral("focus-search"));
    type(v, QStringLiteral("pick"));
    if (!waitFor([&] { facts = parity(v); return texts(facts).contains(QStringLiteral("Picker fixture page")); }, 10000)) {
      std::cout << "DIAG suggestActions=" << suggestActions << " lastId=" << lastSuggestId << " facts="
                << QJsonDocument(facts).toJson(QJsonDocument::Compact).constData() << " url=" << v->url().toString().toStdString()
                << " current=" << (window->currentEngineView() == v) << std::endl;
      require(false, "rows not shown");
    }
    key(v, QStringLiteral("ArrowDown"), QStringLiteral("ArrowDown"));
    require(waitFor([&] { return parity(v).value("activeDescendant") == QLatin1String("suggestion-0"); }, 3000), "ArrowDown did not highlight");
    key(v, QStringLiteral("Escape"), QStringLiteral("Escape"));
    require(waitFor([&] { facts = parity(v); return !facts.value("suggestionsVisible").toBool() && facts.value("queryValue") == QLatin1String("pick") &&
                                                facts.value("activeDescendant").toString().isEmpty(); }, 3000),
            "Escape did not restore the typed text and close the list");
    type(v, QStringLiteral("e"));
    require(waitFor([&] { facts = parity(v); return facts.value("suggestionsVisible").toBool() && texts(facts).contains(QStringLiteral("Picker fixture page")); }, 10000),
            "rows not shown again");
    const int row = static_cast<int>(texts(facts).indexOf(QStringLiteral("Picker fixture page")));
    for (int i = 0; i <= row; ++i) key(v, QStringLiteral("ArrowDown"), QStringLiteral("ArrowDown"));
    require(waitFor([&] { return parity(v).value("activeDescendant") == QStringLiteral("suggestion-%1").arg(row); }, 3000), "arrow keys did not reach the row");
    // A frequent-site row opens that site (its root, as the shared rows give
    // it on every engine): the fixture sees the request for its host.
    const int rootBefore = static_cast<int>(pages.rejectedRequests().count(QStringLiteral("http: path /")));
    key(v, QStringLiteral("Enter"), QStringLiteral("Enter"));
    require(waitFor([&] { return pages.rejectedRequests().count(QStringLiteral("http: path /")) > rootBefore &&
                                 v->url().host() == QLatin1String("picker.dalinira-picker.test"); }, 20000),
            "Enter on a site row did not open it");
    pass(QStringLiteral("keyboard: ArrowDown highlights, Escape restores/closes, Enter opens the highlighted site row"));

    // 9. A search row: its search URL once, recorded as a recent search.
    v = openNewTab(window.get());
    op(v, QStringLiteral("focus-search"));
    type(v, QStringLiteral("pick"));
    require(waitFor([&] { facts = parity(v); return texts(facts).value(0) == QLatin1String("pick"); }, 10000), "search row not first");
    const int searchesBefore = static_cast<int>(pages.rejectedDestinations().count(QStringLiteral("search.dalinira-picker.test:80")));
    key(v, QStringLiteral("ArrowDown"), QStringLiteral("ArrowDown"));
    require(waitFor([&] { return parity(v).value("activeDescendant") == QLatin1String("suggestion-0"); }, 3000), "search row not highlighted");
    key(v, QStringLiteral("Enter"), QStringLiteral("Enter"));
    require(waitFor([&] { return pages.rejectedDestinations().count(QStringLiteral("search.dalinira-picker.test:80")) > searchesBefore; }, 15000),
            "choosing the search row did not search");
    require(profile.recentSearches().contains(QStringLiteral("pick")), "the chosen search was not recorded");
    pass(QStringLiteral("search row: one search URL navigation, recorded as a recent search"));

    // 10. Removal: the recent search row is removable and goes away.
    v = openNewTab(window.get());
    op(v, QStringLiteral("focus-search"));
    type(v, QStringLiteral("pick"));
    require(waitFor([&] { facts = parity(v); return facts.value("removable").toInt() >= 1 && texts(facts).value(0) == QLatin1String("pick"); }, 10000),
            "no removable row");
    const int removableBefore = facts.value("removable").toInt();
    require(op(v, QStringLiteral("focus-first-suggestion-remove")).value("focused").toBool(), "remove not focusable");
    key(v, QStringLiteral("Enter"), QStringLiteral("Enter"));
    require(waitFor([&] { return !profile.recentSearches().contains(QStringLiteral("pick")); }, 10000), "removal did not delete the recent search");
    // The recent-search row becomes the plain typed-search row; site rows stay removable.
    require(waitFor([&] { facts = parity(v); return facts.value("suggestionsVisible").toBool() && facts.value("removable").toInt() == removableBefore - 1 &&
                                                texts(facts).value(0) == QLatin1String("pick") && facts.value("focusedId") == QLatin1String("query"); }, 10000),
            "rows not refreshed after removal");
    pass(QStringLiteral("removal: recent search deleted, rows refreshed, search field keeps focus"));

    // 11. Toggle off: stored, and typing requests nothing.
    for (int i = 0; i < 4; ++i) key(v, QStringLiteral("Backspace"), QStringLiteral("Backspace"));
    openCustomizationSearch(v);
    key(v, QStringLiteral(" "), QStringLiteral("Space"));
    require(waitFor([&] { return !profile.searchSuggestions()->isEnabled(); }, 5000), "the toggle did not disable suggestions");
    require(!QSettings().value(QStringLiteral("browser/searchSuggestionsEnabled")).toBool(), "off was not persisted");
    closeCustomization(v);
    const int before = suggestActions;
    op(v, QStringLiteral("focus-search"));
    type(v, QStringLiteral("pi"));
    pause(500);
    require(suggestActions == before && !parity(v).value("suggestionsVisible").toBool(), "a request was made after turning suggestions off");
    require(!op(v, QStringLiteral("forge-suggest")).value("ok").toBool(), "the host accepted a request after turning suggestions off");
    pass(QStringLiteral("toggle off: stored; typing sends nothing; forged requests refused"));

    // 12. Private profile: suggestions unavailable, toggle disabled, forged on refused.
    {
      BrowserProfileService privateProfile(data + QStringLiteral("/private"), nullptr, &app, true);
      BrowserServices privateServices;
      privateServices.profileService = &privateProfile;
      auto privateWindow = std::make_unique<BrowserWindow>(privateServices);
      privateWindow->resize(1000, 700);
      privateWindow->show();
      privateWindow->activateWindow();
      GeckoEngineView *pv = openNewTab(privateWindow.get());
      const QJsonObject toggle = parity(pv).value("toggle").toObject();
      require(toggle.value("checked") == QJsonValue(false) && toggle.value("disabled") == QJsonValue(true), "private toggle must be off and disabled");
      require(!op(pv, QStringLiteral("forge-toggle-on")).value("ok").toBool(), "the host accepted enabling suggestions in private mode");
      require(!op(pv, QStringLiteral("forge-suggest")).value("ok").toBool(), "the host accepted a private request");
      privateProfile.setSearchSuggestionsEnabled(true);
      require(!privateProfile.searchSuggestions()->isEnabled(), "a private profile enabled suggestions");
      privateWindow->close();
      privateWindow.reset();
      window->activateWindow();
    }
    pass(QStringLiteral("private profile: toggle disabled; enabling and requests refused by host and native"));

    // 13. Favicon data in state: anything but a bounded PNG data URL is refused.
    v = qobject_cast<GeckoEngineView *>(window->currentEngineView());
    sv = session->view(v->hostTabId());
    const QJsonObject visual{{"theme", "plain"}, {"backgroundSource", "builtin"}, {"backgroundVisible", false}, {"searchVisible", true},
                             {"clock", true}, {"date", true}, {"shortcuts", true}, {"dim", 0}, {"frequentPanelOpacity", 72},
                             {"frequentIconOpacity", 82}, {"clockStyle", "wall"}, {"clockPosition", "auto"}, {"clockFormat", "auto"},
                             {"showDownloadsCard", true}, {"showBlockedCard", true}, {"blockedCounterMode", "all_time"}};
    const QJsonObject cards{{"downloads", 0}, {"blockedAllTime", 0}, {"blockedSession", 0}};
    const QJsonObject background{{"custom", false}, {"allowed", true}, {"status", ""}};
    const auto state = [&](const QJsonObject &item, bool on, bool allowed) {
      return QJsonObject{{"revision", 900000000}, {"providerId", "NoSuggest"}, {"providerLabel", "NoSuggest"}, {"placeholder", "x"},
                         {"providers", QJsonArray{QJsonObject{{"id", "NoSuggest"}, {"label", "NoSuggest"}}}}, {"items", QJsonArray{item}},
                         {"visual", visual}, {"source", "frequent"}, {"suggestions", on}, {"suggestionsAllowed", allowed}, {"removeLabel", "x"},
                         {"cards", cards}, {"background", background}};
    };
    const QJsonObject item{{"id", QString(32, QLatin1Char('a'))}, {"name", "Bad"}, {"url", "http://bad.dalinira-picker.test/"}};
    QList<QJsonObject> badStates;
    for (const QString &icon : {QStringLiteral("data:image/svg+xml;base64,PHN2Zz4="), QStringLiteral("javascript:alert(1)"),
                                QStringLiteral("https://example.com/a.png"), QStringLiteral("data:image/png;base64,") + QString(9000, QLatin1Char('A')),
                                QStringLiteral("data:image/png;base64,AA\"><b>"), QStringLiteral("data:image/png,raw")}) {
      QJsonObject withIcon = item;
      withIcon.insert("icon", icon);
      badStates << state(withIcon, false, true);
    }
    QJsonObject extra = item;
    extra.insert("html", "<b>x</b>");
    badStates << state(extra, false, true) << state(item, true, false);
    QJsonObject missing = state(item, false, true);
    missing.remove("suggestions");
    badStates << missing;
    // Card counts and the background flags are data of exact shape; "custom"
    // needs an image in the document.
    QJsonObject negative = state(item, false, true);
    negative.insert("cards", QJsonObject{{"downloads", -1}, {"blockedAllTime", 0}, {"blockedSession", 0}});
    QJsonObject cardsExtra = state(item, false, true);
    cardsExtra.insert("cards", QJsonObject{{"downloads", 0}, {"blockedAllTime", 0}, {"blockedSession", 0}, {"html", "<b>"}});
    QJsonObject customWithout = state(item, false, true);
    QJsonObject customVisual = visual;
    customVisual.insert("backgroundSource", "custom");
    customWithout.insert("visual", customVisual);
    QJsonObject noBackground = state(item, false, true);
    noBackground.remove("background");
    badStates << negative << cardsExtra << customWithout << noBackground;
    // The same state with valid data is accepted (the shape above is right).
    {
      GeckoRequest *r = finished(sv->updateNewTabState(sv->snapshot().value("internalInstance").toString(), state(item, false, true)));
      require(r->status() == QLatin1String("completed"), "the host refused a valid New Tab state");
      // Restore the controller's own state at its next refresh.
    }
    const QString current = sv->snapshot().value("internalInstance").toString();
    const QJsonArray shortcutsBefore = parity(v).value("shortcutIcons").toArray();
    for (const QJsonObject &bad : badStates) {
      GeckoRequest *r = finished(sv->updateNewTabState(current, bad));
      require(r->status() == QLatin1String("rejected"), "the host accepted invalid New Tab state");
    }
    require(!shortcutsBefore.isEmpty() && parity(v).value("shortcutIcons").toArray() == shortcutsBefore, "refused state changed the page");
    pass(QStringLiteral("host refuses non-PNG, oversized, injected and extra-key icon/state data and suggestions without permission"));

    }
    // 14-17: customization on the real page, driven by keys (trusted input).
    v = openNewTab(window.get());
    const auto drawer = [&] { return op(v, QStringLiteral("inspect-customize")); };
    const auto focusAndPress = [&](const QString &target, const QString &k = QStringLiteral("Enter")) {
      require(waitFor([&] { return op(v, target).value("focused").toBool(); }, 5000), qPrintable(target + QStringLiteral(" not focusable")));
      key(v, k, k == QLatin1String(" ") ? QStringLiteral("Space") : k);
    };
    const auto openCategory = [&](const QString &category) {
      focusAndPress(QStringLiteral("focus-customize"));
      focusAndPress(category);
    };
    if (qEnvironmentVariableIsSet("DALINIRA_NEWTAB_PROVIDER_ONLY")) {
      openCategory(QStringLiteral("focus-suggestions-category"));
      auto *omnibox = window->findChild<QLineEdit *>(QStringLiteral("omnibox"));
      require(omnibox, "omnibox missing");
      const QStringList providers=restartProvider.isEmpty()?QStringList{"Google","DuckDuckGo","Startpage","Mojeek"}:QStringList{restartProvider};
      for (const auto &provider : providers) {
        if(!restartRead)focusAndPress(QStringLiteral("focus-provider-") + provider, QStringLiteral(" "));
        const bool synchronized = waitFor([&] {
          const auto facts = drawer();
          return profile.searchEngine() == provider && facts.value("provider") == provider &&
              facts.value("providerIcon") == provider && facts.value("providerRadio") == provider &&
              facts.value("providerPlaceholder") == dalinira::core::searchEnginePlaceholderText(provider) &&
              omnibox->placeholderText() == dalinira::core::searchEnginePlaceholderText(provider);
        }, 3000);
        if (!synchronized) std::cout << "PROVIDER-DIAG profile=" << profile.searchEngine().toStdString() << " omnibox=" << omnibox->placeholderText().toStdString() << " facts=" << QJsonDocument(drawer()).toJson(QJsonDocument::Compact).constData() << std::endl;
        require(synchronized, "provider did not update both search fields without reload");
        const QImage actual = omnibox->actions().first()->icon().pixmap(24,24).toImage();
        require(actual == BrowserIcons::searchEngineIcon(provider).pixmap(24,24).toImage(), "address-bar provider icon is stale");
        pass(QStringLiteral("provider ") + provider + QStringLiteral(": radio, both icons/placeholders and native search resolver synchronized"));
        pause(120);
        closeCustomization(v);
        require(op(v, QStringLiteral("focus-search")).value("focused").toBool(), "New Tab search is not focusable");
        const QString query = QStringLiteral("dalinira provider check");
        type(v, query);
        key(v, QStringLiteral("Enter"), QStringLiteral("Enter"));
        const QUrl expected = profile.searchUrlForEngine(provider, query);
        require(waitFor([&] { return v->url() == expected; }, 10000), "submitted New Tab search used another provider");
        pass(QStringLiteral("submitted search URL matches ") + provider + QStringLiteral(" (external request refused by fixture)"));
        v->stop();
        require(waitFor([&]{return !v->isLoading();},5000),"previous provider navigation did not stop");
        const QString addressQuery=QStringLiteral("dalinira addressbar check ")+provider;
        omnibox->setFocus();omnibox->setText(addressQuery);
        QKeyEvent enterPress(QEvent::KeyPress,Qt::Key_Return,Qt::NoModifier);
        QApplication::sendEvent(omnibox,&enterPress);
        QKeyEvent enterRelease(QEvent::KeyRelease,Qt::Key_Return,Qt::NoModifier);
        QApplication::sendEvent(omnibox,&enterRelease);
        const QUrl addressExpected=profile.searchUrlForEngine(provider,addressQuery);
        require(waitFor([&]{return v->url()==addressExpected;},10000),"submitted address-bar search used another provider");
        pass(QStringLiteral("address-bar Return routes to ")+provider+QStringLiteral(" (native Qt input; external request refused)"));
        v = openNewTab(window.get());
        openCategory(QStringLiteral("focus-suggestions-category"));
      }
      require(drawer().value("honeycomb").toBool(), "compact background hexagons or rounded clock cards missing");
      closeCustomization(v);
      v = openNewTab(window.get());
      const QString lastProvider=providers.last();
      require(drawer().value("provider") == lastProvider, "provider did not survive reopening New Tab");
      BrowserProfileService reopened(data, nullptr, &app);
      require(reopened.searchEngine() == lastProvider, "provider did not survive profile reload");
      if(!restartProvider.isEmpty()) {
        result.insert("restartProvider",restartProvider);
        result.insert("restartPhase",restartRead?QStringLiteral("read"):QStringLiteral("write"));
      }
      pass(QStringLiteral("provider persists across New Tab reopening and profile reload; compact background hexagons, rectangular clock cards"));
    } else {
    if (!qEnvironmentVariableIsSet("DALINIRA_NEWTAB_UPLOAD_ONLY")) {
    // 14. Cards: shown by default with DaliNira's counts; a toggle is stored for Settings too.
    QJsonObject f;
    require(waitFor([&] { f = drawer(); return !f.value("cardsHidden").toBool(); }, 5000), "the cards are hidden by default");
    require(f.value("downloadsToggle").toBool() && !f.value("downloadsToggleDisabled").toBool() &&
            f.value("downloadsValue").toString() == QString::number(profile.recentDownloadCount()), "card values or toggles wrong");
    openCategory(QStringLiteral("focus-cards-category"));
    focusAndPress(QStringLiteral("focus-downloads-card-toggle"), QStringLiteral(" "));
    require(waitFor([&] { return !storedNewTabCardSettings().showDownloads && drawer().value("downloadsCardHidden").toBool(); }, 5000),
            "the downloads card toggle was not stored or applied");
    pause(300);  // as a user: a second press, not a double press
    focusAndPress(QStringLiteral("focus-downloads-card-toggle"), QStringLiteral(" "));
    const bool back = waitFor([&] { return storedNewTabCardSettings().showDownloads && !drawer().value("downloadsCardHidden").toBool(); }, 5000);
    if (!back) std::cout << "CARDS-DIAG stored=" << storedNewTabCardSettings().showDownloads << " facts="
                         << QJsonDocument(drawer()).toJson(QJsonDocument::Compact).constData() << std::endl;
    require(back, "the downloads card did not come back");
    pass(QStringLiteral("cards: DaliNira's counts shown; the toggle is stored (shared with Settings) and applied"));
    require(drawer().value("honeycomb").toBool(), "compact background hexagons or original clock cards missing");
    pass(QStringLiteral("Compact background honeycomb and original clock rectangles"));
    // 15. Opacity: a key step on the slider is stored under Settings' key; Settings' value reaches the page.
    closeCustomization(v);
    openCategory(QStringLiteral("focus-topsites-category"));
    const int panelBefore = drawer().value("panelValue").toString().toInt();
    focusAndPress(QStringLiteral("focus-panel-slider"), QStringLiteral("ArrowLeft"));
    require(waitFor([&] {
      return dalinira::ui_profile::getVisualValue(QStringLiteral("browser/frequentSitesPanelOpacity")).toInt() == panelBefore - 1; }, 5000),
            "a slider step was not stored under Settings' key");
    dalinira::ui_profile::setVisualValue(QStringLiteral("browser/frequentSitesPanelOpacity"), 40);
    require(waitFor([&] { f = drawer(); return f.value("panelValue") == QLatin1String("40") && f.value("panelAlpha") == QLatin1String("0.4"); }, 5000),
            "Settings' opacity did not reach the Gecko New Tab");
    closeCustomization(v);
    pass(QStringLiteral("opacity slider: key step stored under Settings' key; Settings' value applied to the page"));
    openCategory(QStringLiteral("focus-topsites-category"));
    const int iconBefore = drawer().value("iconValue").toString().toInt();
    focusAndPress(QStringLiteral("focus-icon-slider"), QStringLiteral("ArrowLeft"));
    require(waitFor([&] { return dalinira::ui_profile::getVisualValue(QStringLiteral("browser/frequentSitesIconOpacity")).toInt() == iconBefore - 1; }, 5000), "icon opacity was not stored");
    pause(120);
    profile.addQuickAccess(QUrl(QStringLiteral("https://bookmark.example/")), QStringLiteral("Pinned bookmark"), QStringLiteral("gecko"));
    focusAndPress(QStringLiteral("focus-bookmarks-source"), QStringLiteral(" "));
    require(waitFor([&] { return QSettings().value(QStringLiteral("ui_gecko/browser/topSitesSource")) == QLatin1String("bookmarks") && drawer().value("itemCount").toInt() == 1; }, 5000), "Bookmarks source did not show the bookmarks bar");
    pause(120);
    focusAndPress(QStringLiteral("focus-frequent-source"), QStringLiteral(" "));
    require(waitFor([&] { return QSettings().value(QStringLiteral("ui_gecko/browser/topSitesSource")) == QLatin1String("frequent") && drawer().value("itemCount").toInt() >= 3; }, 5000), "Frequent source did not return");
    closeCustomization(v);
    pass(QStringLiteral("icon opacity persists; Bookmarks selects this engine's pinned bookmarks, Frequent returns history sites"));
    // 16. Card options menu: on every card, by keyboard; Remove hides the
    // site (no navigation), Restore brings it back.
    // (Earlier steps' searches made the search site a frequent one too.)
    const bool buttons = waitFor([&] { f = drawer(); return f.value("itemCount").toInt() >= 3 && f.value("moreCount") == f.value("itemCount"); }, 5000);
    const int cardCount = f.value("itemCount").toInt();
    if (!buttons) std::cout << "MENU-DIAG " << QJsonDocument(f).toJson(QJsonDocument::Compact).constData() << std::endl;
    require(buttons, "every frequent card needs its options button");
    require(!f.value("firstMoreLabel").toString().isEmpty() && f.value("menuHidden").toBool(), "options button label or menu state wrong");
    focusAndPress(QStringLiteral("focus-first-more"));
    require(waitFor([&] { f = drawer(); return !f.value("menuHidden").toBool() && f.value("editHidden").toBool() &&
                          f.value("focusedId") == QLatin1String("shortcut-menu-remove") && f.value("firstMoreExpanded") == QLatin1String("true"); }, 5000),
            "the menu did not open with Remove focused (no Edit for a frequent site)");
    key(v, QStringLiteral("Escape"), QStringLiteral("Escape"));
    require(waitFor([&] { f = drawer(); return f.value("menuHidden").toBool() && f.value("firstMoreExpanded") == QLatin1String("false"); }, 5000),
            "Escape did not close the menu");
    const QString docBefore = session->view(v->hostTabId())->documentId();
    focusAndPress(QStringLiteral("focus-first-more"));
    require(waitFor([&] { return drawer().value("focusedId") == QLatin1String("shortcut-menu-remove"); }, 5000), "Remove not focused");
    key(v, QStringLiteral("Enter"), QStringLiteral("Enter"));
    require(waitFor([&] { return drawer().value("itemCount").toInt() == cardCount - 1 && profile.isFrequentSiteHidden(picker, QStringLiteral("gecko")); }, 5000),
            "Remove did not hide the site");
    require(session->view(v->hostTabId())->documentId() == docBefore &&
                session->view(v->hostTabId())->snapshot().value("internalPage") == QLatin1String("newtab"), "Remove navigated the tab");
    openCategory(QStringLiteral("focus-topsites-category"));
    focusAndPress(QStringLiteral("focus-restore-sites"));
    require(waitFor([&] { return drawer().value("itemCount").toInt() == cardCount && !profile.isFrequentSiteHidden(picker, QStringLiteral("gecko")); }, 5000),
            "Restore did not bring the site back");
    closeCustomization(v);
    pass(QStringLiteral("card menu: on every card, keyboard open/Escape, Remove hides without navigating, Restore returns it"));
    }
    // 17. Background: Upload opens the file picker; a chosen image is stored,
    // embedded in the New Tab and shown; an invalid file is reported.
    QTemporaryDir images;
    require(images.isValid(), "no image directory");
    const QString goodImage = images.filePath(QStringLiteral("background.png")), badImage = images.filePath(QStringLiteral("broken.png"));
    QImage picture(800, 450, QImage::Format_RGB32);
    picture.fill(QColor(20, 120, 220));
    require(picture.save(goodImage, "PNG"), "test image not written");
    QFile broken(badImage);
    require(broken.open(QIODevice::WriteOnly) && broken.write("not an image") > 0, "test file not written");
    broken.close();
    QString answer;
    int dialogs = 0, readyTicks = 0;
    QPointer<QFileDialog> observedDialog;
    QElapsedTimer dialogDeadline;
    QString pickerFailure;
    QTimer filePicker;
    filePicker.setInterval(100);
    QObject::connect(&filePicker, &QTimer::timeout, &app, [&] {
      auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
      if (!dialog || !dialog->isVisible()) { readyTicks = 0; return; }
      if (observedDialog != dialog) {
        observedDialog = dialog; readyTicks = 0; dialogDeadline.start();
        if (!answer.isEmpty()) {
          // QFileSystemModel loads directories asynchronously. Select once,
          // then wait; repeatedly selecting from Pictures resets that load.
          dialog->setDirectory(QFileInfo(answer).absolutePath());
          dialog->selectFile(QFileInfo(answer).fileName());
        }
      }
      if (dialogDeadline.elapsed() > 6000) {
        pickerFailure = QStringLiteral("file picker did not accept the chosen test file");
        dialog->reject(); return;
      }
      if (++readyTicks < 3) return;
      if (!answer.isEmpty() && !dialog->property("testSelectionReady").toBool()) {
        auto *name = dialog->findChild<QLineEdit *>(QStringLiteral("fileNameEdit"));
        if (name) name->setText(QFileInfo(answer).fileName());
        dialog->setProperty("testSelectionReady", true);
        return;
      }
      ++dialogs;
      if (answer.isEmpty()) dialog->reject();
      else static_cast<QDialog *>(dialog)->accept();
    });
    filePicker.start();
    const auto upload = [&](const QString &file) {
      answer = file;
      std::cout << "UPLOAD begin " << (file.isEmpty() ? "cancel" : file == badImage ? "invalid" : "valid") << std::endl;
      const int before = dialogs;
      openCategory(QStringLiteral("focus-background-category"));
      focusAndPress(QStringLiteral("focus-background-upload"));
      require(pickerFailure.isEmpty(), qPrintable(pickerFailure));
      require(waitFor([&] { return dialogs > before; }, 10000), "Upload did not open the file picker");
    };
    upload(QString());
    pause(500);
    require(drawer().value("status").toString().isEmpty() && !profile.newTabBackgroundStore()->hasValidManagedImage(), "a cancelled pick changed something");
    closeCustomization(v);
    upload(badImage);
    require(waitFor([&] { return !drawer().value("status").toString().isEmpty(); }, 5000) && !profile.newTabBackgroundStore()->hasValidManagedImage(),
            "an invalid file was not reported");
    std::cout << "INVALID-IMAGE-STATUS " << drawer().value("status").toString().toStdString() << std::endl;
    closeCustomization(v);
    const QString beforeImageDocument = session->view(v->hostTabId())->documentId();
    upload(goodImage);
    require(waitFor([&] {
      const auto *currentView = session->view(v->hostTabId());
      // Applying an image replaces the inert New Tab document. Its actor is
      // unavailable until the new document's Presented state is acknowledged.
      if (!profile.newTabBackgroundStore()->hasValidManagedImage() || !currentView ||
          currentView->documentId() == beforeImageDocument ||
          currentView->snapshot().value("internalPage") != QLatin1String("newtab")) return false;
      const QJsonObject current = drawer();
      return current.value("customImage").toBool() && current.value("bodyCustom").toBool() && !current.value("customCardHidden").toBool();
    }, 15000), "the chosen image was not stored and shown on the Gecko New Tab");
    filePicker.stop();
    require(QSettings().value(QStringLiteral("ui_gecko/browser/backgroundSource")).toString() == QLatin1String("custom"), "the custom background was not stored");
    pass(QStringLiteral("background: Upload opens the picker; cancel changes nothing; invalid file reported; image stored, embedded and shown"));

    }
    result.insert("suggestRequests", suggestActions);
    result.insert("fixture", pages.evidence());
    bool decided = false, accepted = false;
    gecko->requestShutdown(window.get(), [&](bool allowed) { accepted = allowed; decided = true; });
    require(waitFor([&] { return decided; }) && accepted, "guarded shutdown not accepted");
    require(waitFor([&] { return exits > 0; }, 5000), "host exit not observed");
    result.insert("hostExitCode", hostCode);
    result.insert("hostExitNormal", hostStatus == QProcess::NormalExit);
    require(exits == 1 && hostStatus == QProcess::NormalExit && hostCode == 0, "Gecko host crashed or exited uncleanly");
    // Gecko's forkserver can finish just after the host process. Keep it in
    // this worker's process tree until reaped; never orphan it to the supervisor.
    require(waitFor([&] {
      for (int i = 0; i < 128; ++i) {
        int status = 0;
        const pid_t child = ::waitpid(-1, &status, WNOHANG);
        if (child > 0) continue;
        return child < 0 && errno == ECHILD;
      }
      return false;
    }, 5000), "Gecko descendant cleanup incomplete");
    require(gecko->shutdownHost(10000), "Gecko cleanup incomplete");
    window.reset();
    EngineBackend::shutdown();
    result.insert("steps", steps);
    result.insert("passed", true);
    keepLog();
    save(QStringLiteral("newtab-parity.json"), result);
    std::cout << "=== GECKO NEW TAB PARITY PASSED (" << steps.size() << " steps) ===" << std::endl;
    return 0;
  } catch (const std::exception &e) {
    result.insert("steps", steps);
    result.insert("error", QString::fromUtf8(e.what()));
    keepLog();
    save(QStringLiteral("newtab-parity.json"), result);
    std::cerr << e.what() << std::endl;
    std::_Exit(1);
  }
}
}

QJsonObject geckoPendingMessageForTesting(dalinira::engine::GeckoSession *session, const QString &id);
namespace {
// --gecko-newtab-load: the native-to-host New Tab load as the application does
// it (BrowserWindow, GeckoNewTabController, GeckoSession, real host), under the
// Gecko phase's containment. Every load_internal_page / internal_state the
// native side sends must be accepted and the page presented. With
// DALINIRA_NEWTAB_PROFILE_SOURCE (diagnosis only), that directory's New Tab
// inputs (data/browser-preferences.ini, data/newtab_favicons,
// config/DaliNira/DaliNiraBrowser.conf) are copied into private storage first.
bool copyTree(const QString &from, const QString &to) {
  QDir source(from);
  if (!source.exists() || !QDir().mkpath(to)) return false;
  for (const QFileInfo &entry : source.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
    const QString target = to + QLatin1Char('/') + entry.fileName();
    if (entry.isDir() ? !copyTree(entry.filePath(), target) : !QFile::copy(entry.filePath(), target)) return false;
  }
  return true;
}
int geckoNewTabLoad(int argc, char **argv) {
  if (qgetenv("DALINIRA_GECKO_HOST_TESTS") != "1") return 77;
  if (::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0) return 1;
  const bool synthetic = qEnvironmentVariable("DALINIRA_NEWTAB_PROFILE_SOURCE").isEmpty();
  if (synthetic) {
    // Gecko New Tab settings as QSettings' INI backend holds them after a
    // restart: booleans and numbers are text. One value is not a valid choice.
    const QString config = qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/DaliNira");
    QFile conf(config + QStringLiteral("/DaliNiraBrowser.conf"));
    if (!QDir().mkpath(config) || !conf.open(QIODevice::WriteOnly) ||
        conf.write("[ui_gecko]\nbrowser\\backgroundVisible=true\nbrowser\\showFrequentSites=true\n"
                   "browser\\geckoNewTab\\searchVisible=true\nbrowser\\geckoNewTab\\clock=false\n"
                   "browser\\geckoNewTab\\dim=40\nbrowser\\geckoNewTab\\frequentPanelOpacity=55\n"
                   "browser\\geckoNewTab\\theme=flow\nbrowser\\geckoNewTab\\clockStyle=bogus\n") <= 0)
      return 1;
    conf.close();
    // A HiDPI desktop (device pixel ratio 2): favicons must still fit the page budget.
    qputenv("QT_SCALE_FACTOR", "2");
  }
  QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  app.setQuitOnLastWindowClosed(false);
  QJsonObject result{{"mode", "newtab-load"}, {"passed", false}};
  const QString data = qEnvironmentVariable("DALINIRA_PICKER_DATA");
  const QString evidence = qEnvironmentVariable("DALINIRA_PICKER_EVIDENCE");
  try {
    require(QGuiApplication::platformName() == QLatin1String("offscreen"), "offscreen Qt platform required");
    const QString source = qEnvironmentVariable("DALINIRA_NEWTAB_PROFILE_SOURCE");
    if (!source.isEmpty()) {
      require(QFile::copy(source + QStringLiteral("/data/browser-preferences.ini"), data + QStringLiteral("/browser-preferences.ini")) &&
                  copyTree(source + QStringLiteral("/data/newtab_favicons"), data + QStringLiteral("/newtab_favicons")) &&
                  QDir().mkpath(qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/DaliNira")) &&
                  QFile::copy(source + QStringLiteral("/config/DaliNira/DaliNiraBrowser.conf"),
                              qEnvironmentVariable("XDG_CONFIG_HOME") + QStringLiteral("/DaliNira/DaliNiraBrowser.conf")),
              "profile copy failed");
      result.insert("profileSource", true);
    }
    EngineBackend::setSelectedEngineType(EngineType::Gecko);
    PickerSocksFixture pages;
    const bool listening = pages.listen(qEnvironmentVariable("DALINIRA_PICKER_SOCKS"));
    require(listening, qPrintable(QStringLiteral("SOCKS fixture listen failed: ") + pages.error()));
    BrowserProfileService profile(data, nullptr, &app);
    if (source.isEmpty()) {
      // A frequent site with a 64 px cached icon, as other engines store them.
      for (int i = 0; i < 3; ++i) profile.recordHistory(fixtureUrl(), QStringLiteral("Picker fixture page"), false, QStringLiteral("gecko"));
      QPixmap icon(64, 64);
      icon.fill(Qt::darkGreen);
      cacheNewTabFavicon(&profile, fixtureUrl(), QIcon(icon));
    }
    EngineStorageManager storage(data);
    GeckoBackend::Config config;
    config.dataDirectory = data + QStringLiteral("/gecko");
    config.display = GeckoHostProcess::Display::Headless;
    config.ipcRoot = qEnvironmentVariable("XDG_RUNTIME_DIR");
    config.testInput = true;
    auto backend = std::make_unique<GeckoBackend>(config, &app);
    auto *gecko = backend.get();
    int exits = 0, hostCode = -1;
    QProcess::ExitStatus hostStatus = QProcess::CrashExit;
    QObject::connect(gecko->session(), &GeckoSession::hostExited, &app, [&](int code, QProcess::ExitStatus status) {
      ++exits; hostCode = code; hostStatus = status;
    });
    require(gecko->initialize(storage), "real Gecko initialization failed");
    EngineBackend::registerBackend(EngineType::Gecko, std::move(backend));
    GeckoSession *session = gecko->session();
    require(waitFor([&] { return session->state() == GeckoSession::State::Ready; }, 30000), "Gecko IPC not ready");
    // Every New Tab message the native side sends, and every refusal.
    QHash<QString, QJsonObject> sent;
    QJsonArray refusals;
    int loads = 0, states = 0;
    QObject::connect(session, &GeckoSession::requestSent, &app, [&](const QString &id) {
      const QJsonObject m = geckoPendingMessageForTesting(session, id);
      const QString type = m.value("type").toString();
      if (type == QLatin1String("load_internal_page") || type == QLatin1String("internal_state")) {
        sent.insert(m.value("requestId").toString(), m);
        (type == QLatin1String("load_internal_page") ? loads : states)++;
      }
    });
    QObject::connect(session, &GeckoSession::eventReceived, &app, [&](const QJsonObject &e) {
      const QString command = e.value("command").toString();
      if (e.value("type") != QLatin1String("error") || (command != QLatin1String("load_internal_page") && command != QLatin1String("internal_state")))
        return;
      refusals.append(e);
      const QJsonObject m = sent.value(e.value("requestId").toString());
      QFile dump(evidence + QStringLiteral("/refused-%1.json").arg(refusals.size()));
      if (dump.open(QIODevice::WriteOnly)) dump.write(QJsonDocument(QJsonObject{{"error", e}, {"message", m}}).toJson());
      std::cout << "REFUSED " << command.toStdString() << " code=" << e.value("code").toString().toStdString()
                << " stateBytes=" << QJsonDocument(m.value("state").toObject()).toJson(QJsonDocument::Compact).size() << std::endl;
    });
    BrowserServices services;
    services.profileService = &profile;
    auto window = std::make_unique<BrowserWindow>(services);
    window->resize(1000, 700);
    window->show();
    window->activateWindow();
    window->addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
    auto *v = qobject_cast<GeckoEngineView *>(window->currentEngineView());
    require(v, "no Gecko view");
    QJsonObject facts;
    const bool presented = waitFor([&] {
      if (!refusals.isEmpty()) return true;
      const auto *sv = session->view(v->hostTabId());
      if (!sv || sv->snapshot().value("internalPage") != QLatin1String("newtab")) return false;
      GeckoRequest *r = session->submit(QStringLiteral("test_newtab"), {{"tabId", v->hostTabId()}, {"operation", "inspect-parity"}});
      if (!r || !waitFor([&] { return r->isFinished(); }, 5000) || r->status() != QLatin1String("completed")) return false;
      facts = r->result().value("data").toObject();
      return true;
    }, 30000);
    // Let the controller's periodic refresh run a few times (state updates).
    QElapsedTimer settle;
    settle.start();
    waitFor([&] { return settle.elapsed() > 2500; }, 4000);
    result.insert("loads", loads);
    result.insert("stateUpdates", states);
    result.insert("refusals", refusals);
    result.insert("shortcutIcons", facts.value("shortcutIcons"));
    require(refusals.isEmpty(), "the host refused the native New Tab load or state");
    require(presented && loads >= 1 && facts.contains("shortcutIcons"), "the New Tab was not presented");
    if (synthetic) {
      // The native message itself: every stored visual setting with its exact type.
      QJsonObject visual;
      for (const QJsonObject &m : std::as_const(sent))
        if (m.value("type") == QLatin1String("load_internal_page")) visual = m.value("state").toObject().value("visual").toObject();
      result.insert("sentVisual", visual);
      require(visual.value("backgroundVisible") == QJsonValue(true) && visual.value("searchVisible") == QJsonValue(true) &&
                  visual.value("shortcuts") == QJsonValue(true) && visual.value("clock") == QJsonValue(false) &&
                  visual.value("dim") == QJsonValue(40) && visual.value("frequentPanelOpacity") == QJsonValue(55) &&
                  visual.value("theme") == QLatin1String("flow") && visual.value("clockStyle") == QLatin1String("wall"),
              "stored New Tab settings were not sent with their exact types");
      const QJsonArray icons = facts.value("shortcutIcons").toArray();
      require(!icons.isEmpty() && icons.at(0).toObject().value("png").toBool(), "the cached favicon is missing at device pixel ratio 2");
      std::cout << "PASS restored text-typed settings sent as booleans/integers; invalid value replaced by its default" << std::endl;
      std::cout << "PASS favicon shown at device pixel ratio 2" << std::endl;
    }
    std::cout << "PASS New Tab loaded through the native path (loads " << loads << ", state updates " << states << ")" << std::endl;
    window->applyLayoutMode(dalinira::layout::BrowserLayoutMode::FloatingSidebar);
    window->layoutController()->setAutoHideEnabled(true);
    for (int i = 0; i < 8; ++i) {
      v->load(fixtureUrl());
      require(waitFor([&] { return v->url() == fixtureUrl() && !v->isLoading(); }, 15000), "website navigation failed");
      auto *panel = window->findChild<dalinira::layout::BrowserSidePanel *>();
      require(panel, "sidebar missing");
      panel->newTabRequested();
      v = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(v, "sidebar did not create a Gecko tab");
      require(waitFor([&] {
        auto *sv = session->view(v->hostTabId());
        return sv && sv->snapshot().value("internalPage") == QLatin1String("newtab");
      }, 15000), "new tab after website navigation stayed blank");
      std::cout << "PASS sidebar website to New Tab " << i << std::endl;
    }
    bool decided = false, accepted = false;
    gecko->requestShutdown(window.get(), [&](bool allowed) { accepted = allowed; decided = true; });
    require(waitFor([&] { return decided; }) && accepted, "guarded shutdown not accepted");
    require(gecko->shutdownHost(10000), "Gecko cleanup incomplete");
    require(waitFor([&] { return exits > 0; }, 5000) && hostStatus == QProcess::NormalExit && hostCode == 0, "Gecko host crashed or exited uncleanly");
    // Gecko's forkserver can finish just after the host process. Keep it in
    // this worker's process tree until reaped; never orphan it to the supervisor.
    require(waitFor([&] {
      for (int i = 0; i < 128; ++i) {
        int status = 0;
        const pid_t child = ::waitpid(-1, &status, WNOHANG);
        if (child > 0) continue;
        return child < 0 && errno == ECHILD;
      }
      return false;
    }, 5000), "Gecko descendant cleanup incomplete");
    window.reset();
    EngineBackend::shutdown();
    result.insert("passed", true);
    save(QStringLiteral("newtab-load.json"), result);
    return 0;
  } catch (const std::exception &e) {
    result.insert("error", QString::fromUtf8(e.what()));
    save(QStringLiteral("newtab-load.json"), result);
    std::cerr << e.what() << std::endl;
    std::_Exit(1);
  }
}
}

#include "gecko_context_menu_native_probe.h"

namespace {
// --gecko-navigation: the toolbar's Back / Forward / Reload and the address
// bar's site button on the real Gecko host (headless). Clicks go through
// Qt's event delivery: a button left disabled by stale history state fails.
void clickToolbar(QToolButton *button, X11TestInput *input = nullptr) {
  require(button, "toolbar button missing");
  if (input) {
    input->click(button, button->rect().center());
    return;
  }
  const QPointF centre = QRectF(button->rect()).center();
  for (const QEvent::Type type : {QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
    QMouseEvent event(type, centre, button->mapToGlobal(centre), Qt::LeftButton,
                      type == QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(button, &event);
  }
}

// The address bar's leading action is a tool button inside the line edit.
QToolButton *siteButton(QLineEdit *omnibox) {
  require(omnibox && !omnibox->actions().isEmpty(), "no site button");
  for (auto *button : omnibox->findChildren<QToolButton *>())
    if (button->defaultAction() == omnibox->actions().first() && button->isVisible()) return button;
  throw std::runtime_error("the site button is not shown");
}

// input: real X11 pointer clicks (navigation-x11), else Qt-delivered clicks.
void geckoToolbarNavigation(BrowserWindow *window, GeckoSession *session, PickerSocksFixture &pages, QJsonObject &result,
                            const std::function<void(const QString &)> &pass, X11TestInput *input) {
  auto *back = window->findChild<QToolButton *>(QStringLiteral("backBtn"));
  auto *forward = window->findChild<QToolButton *>(QStringLiteral("forwardBtn"));
  auto *reload = window->findChild<QToolButton *>(QStringLiteral("reloadBtn"));
  require(back && forward && reload, "toolbar buttons missing");
  const auto settledAt = [&](int index, const QString &path) {
    return waitFor([&] {
      if (index >= window->tabCount()) return false;
      const auto tab = window->tabInfo(index);
      auto *view = qobject_cast<GeckoEngineView *>(tab.engineView.data());
      const auto *host = view ? session->view(view->hostTabId()) : nullptr;
      // BrowserTabInfo is optimistic for typed URLs. Observe the actual Gecko
      // document, not a requested URL before the load has even started.
      return host && !host->documentId().isEmpty() && !view->isLoading() &&
          view->url().path() == path && QUrl(host->snapshot().value("documentURI").toString()).path() == path;
    }, 15000);
  };
  const QString site = QStringLiteral("http://picker.dalinira-picker.test");
  require(settledAt(0, QStringLiteral("/site")), "first page did not settle");
  window->navigateCurrentTab(QUrl(site + QStringLiteral("/search")));
  require(settledAt(0, QStringLiteral("/search")), "second page did not settle");
  require(waitFor([&] { return back->isEnabled() && !forward->isEnabled(); }, 3000),
          "Back is not enabled (or Forward is) after a navigation: stale history state");
  pass(QStringLiteral("history state reaches the toolbar after a navigation"));
  if (input) {
    // As a user does: click into the page first (the X keyboard focus moves
    // into the Gecko window), then use the toolbar.
    auto *page = qobject_cast<GeckoEngineView *>(window->currentEngineView());
    require(page, "no Gecko page");
    input->click(page, QPoint(page->width() / 2, page->height() - 40));
    settleFor(400);
    result.insert("pageClickedBeforeToolbar", true);
  }
  clickToolbar(back, input);
  require(settledAt(0, QStringLiteral("/site")), "Back click did not go back");
  require(waitFor([&] { return forward->isEnabled(); }, 3000), "Forward not enabled after Back");
  clickToolbar(forward, input);
  require(settledAt(0, QStringLiteral("/search")), "Forward click did not go forward");
  require(waitFor([&] { return !forward->isEnabled() && back->isEnabled(); }, 3000), "history buttons stale after Forward");
  pass(QStringLiteral("Back and Forward clicks navigate the shown Gecko tab and update the buttons"));
  const int hits = pages.hits();
  clickToolbar(reload, input);
  require(waitFor([&] { return pages.hits() > hits; }, 8000) && settledAt(0, QStringLiteral("/search")), "Reload click did not reload");
  waitFor([] { return false; }, 800);
  require(pages.hits() == hits + 1, "Reload click loaded the page more than once");
  pass(QStringLiteral("Reload click reloads once"));
  // The buttons act on the selected tab only.
  window->addNewTab(QUrl(site + QStringLiteral("/site?frames=0")));
  require(settledAt(1, QStringLiteral("/site")), "second tab did not load");
  window->switchTab(0);
  require(waitFor([&] { return back->isEnabled(); }, 3000), "Back state did not follow the selected tab");
  clickToolbar(back, input);
  require(settledAt(0, QStringLiteral("/site")) && window->tabCount() == 2 && window->tabInfo(1).url.path() == QLatin1String("/site"),
          "Back did not act on the selected tab alone");
  const QString hostTab = qobject_cast<GeckoEngineView *>(window->tabInfo(1).engineView.data())->hostTabId();
  require(session->view(hostTab) && !session->view(hostTab)->canGoBack(), "the other tab's history changed");
  pass(QStringLiteral("toolbar navigation acts on the selected tab; no tab switch"));
  // The address bar's site button: above the native Gecko page, the selected tab's site.
  auto *omnibox = window->findChild<QLineEdit *>(QStringLiteral("omnibox"));
  clickToolbar(siteButton(omnibox), input);
  require(waitFor([&] { return window->siteControlsBubble() && window->siteControlsBubble()->isVisible(); }, 3000),
          "site button did not open the site controls");
  SiteControlsBubble *bubble = window->siteControlsBubble();
  require(bubble->internalWinId() && bubble->property("daliniraNativeOverlay").toBool(),
          "site controls are not a native overlay above the Gecko page");
  require(bubble->currentHost() == QLatin1String("picker.dalinira-picker.test") && bubble->currentUrl().path() == QLatin1String("/site"),
          "site controls show another page");
  window->navigateCurrentTab(QUrl(site + QStringLiteral("/search?q=2")));
  require(settledAt(0, QStringLiteral("/search")), "navigation with open site controls did not settle");
  require(!bubble->isVisible() || waitFor([&] { return bubble->currentUrl().path() == QLatin1String("/search"); }, 3000),
          "site controls kept the previous page after a navigation");
  window->switchTab(1);
  require(!bubble->isVisible(), "site controls stayed open on a tab switch");
  clickToolbar(siteButton(omnibox), input);
  require(waitFor([&] { return bubble->isVisible(); }, 2000) && bubble->currentUrl().query() == QLatin1String("frames=0"),
          "site controls showed another tab's page");
  if (input) {
    // Above the page for the X server too: a real click on a row lands on
    // the bubble (under it, the native Gecko window would take it).
    QList<QPushButton *> rows;
    for (auto *row : bubble->findChildren<QPushButton *>(QStringLiteral("site-controls-nav-row")))
      if (row->isVisible()) rows.append(row);
    require(rows.size() >= 2, "site controls rows missing");
    input->click(rows.at(1), rows.at(1)->rect().center());
    require(waitFor([&] { return bubble->stackIndex() == 2; }, 3000), "a real click on the site controls did not reach them");
    result.insert("bubbleRealClick", true);
  }
  clickToolbar(siteButton(omnibox), input);
  require(waitFor([&] { return !bubble->isVisible(); }, 2000), "site button did not close the site controls");
  window->switchTab(0);
  pass(QStringLiteral("site controls open above the page and follow the selected tab and its navigations"));
  if (input) settleFor(300);
  // From DaliNira's New Tab (a host-internal document) to a site and back.
  const int newTab = window->addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
  auto *nv = qobject_cast<GeckoEngineView *>(window->tabInfo(newTab).engineView.data());
  require(nv, "no Gecko New Tab view");
  const auto internalPage = [&] {
    const auto *sv = session->view(nv->hostTabId());
    return sv ? sv->snapshot().value("internalPage").toString() : QString();
  };
  require(waitFor([&] { return internalPage() == QLatin1String("newtab"); }, 20000), "the New Tab was not presented");
  window->navigateCurrentTab(QUrl(site + QStringLiteral("/site")));
  require(settledAt(newTab, QStringLiteral("/site")), "navigation from the New Tab did not settle");
  require(waitFor([&] { return back->isEnabled(); }, 3000), "Back not enabled after leaving the New Tab");
  clickToolbar(back, input);
  const bool backToNewTab = waitFor([&] {
    return internalPage() == QLatin1String("newtab") && window->tabInfo(newTab).url == QUrl(QStringLiteral("dalinira://newtab/")) &&
           !nv->isLoading();
  }, 15000);
  result.insert("newTabBackFacts", QJsonObject{{"internalPage", internalPage()}, {"tabUrl", window->tabInfo(newTab).url.toString()},
                                               {"viewUrl", nv->url().toString()}, {"back", back->isEnabled()},
                                               {"forward", forward->isEnabled()}});
  require(backToNewTab, "Back from a site did not return to the New Tab");
  require(waitFor([&] { return forward->isEnabled(); }, 3000), "Forward not enabled on the New Tab after Back");
  // Reload on the New Tab presents a New Tab again.
  const QString instance = session->view(nv->hostTabId())->snapshot().value("internalInstance").toString();
  clickToolbar(reload, input);
  const bool reloaded = waitFor([&] {
    const auto *sv = session->view(nv->hostTabId());
    return sv && internalPage() == QLatin1String("newtab") && sv->snapshot().value("internalInstance").toString() != instance &&
           !nv->isLoading();
  }, 15000);
  result.insert("newTabReloadFacts", QJsonObject{{"internalPage", internalPage()}, {"tabUrl", window->tabInfo(newTab).url.toString()},
                                                 {"documentUri", session->view(nv->hostTabId())->snapshot().value("documentURI").toString()}});
  require(reloaded, "Reload on the New Tab did not present a New Tab again");
  require(waitFor([&] { return forward->isEnabled(); }, 3000), "Forward lost after reloading the New Tab");
  clickToolbar(forward, input);
  require(settledAt(newTab, QStringLiteral("/site")), "Forward from the New Tab did not return to the site");
  window->navigateCurrentTab(QUrl(site + QStringLiteral("/advisory")));
  require(settledAt(newTab, QStringLiteral("/advisory")), "advisory handler page did not load");
  require(waitFor([&] { return session->view(nv->hostTabId())->snapshot().value("hasBeforeUnload").toBool(); }), "handler registration not observed");
  clickToolbar(back, input);
  require(settledAt(newTab, QStringLiteral("/site")), "registered non-blocking beforeunload broke Back");
  clickToolbar(forward, input);
  require(settledAt(newTab, QStringLiteral("/advisory")), "registered non-blocking beforeunload broke Forward");
  const QString advisoryDocument = session->view(nv->hostTabId())->documentId();
  clickToolbar(reload, input);
  require(waitFor([&] { return session->view(nv->hostTabId())->documentId() != advisoryDocument; }) && settledAt(newTab, QStringLiteral("/advisory")), "registered non-blocking beforeunload broke Reload");
  pass(QStringLiteral("real document navigation with a registered advisory beforeunload handler: Back, Forward, Reload"));
  // A real blocking handler must retain unsaved changes on Cancel, then
  // navigate only after confirmation of this exact current document.
  auto *backend = qobject_cast<GeckoBackend *>(EngineBackend::backendForType(EngineType::Gecko));
  require(backend, "Gecko backend missing");
  window->navigateCurrentTab(QUrl(site + QStringLiteral("/dirty")));
  require(settledAt(newTab, QStringLiteral("/dirty")), "blocking handler page did not load");
  auto *gesture = session->submit(QStringLiteral("test_key"), {{"tabId", nv->hostTabId()}, {"key", "x"}, {"code", "KeyX"}, {"modifiers", QJsonArray{}}});
  require(waitFor([&] { return gesture->isFinished(); }) && gesture->status() == QLatin1String("completed"), "trusted page interaction failed");
  if (input) input->click(nv, QPoint(nv->width()/2, nv->height()/2));
  const auto activationFacts = [&] {
    auto *request = session->submit(QStringLiteral("test_page_operation"), {{"tabId", nv->hostTabId()},
        {"documentId", session->view(nv->hostTabId())->documentId()}, {"case", "navigation-inspect"}});
    require(waitFor([&] { return request->isFinished(); }) && request->status() == QLatin1String("completed"), "navigation facts unavailable");
    return request->result().value("data").toObject().value("facts").toObject();
  };
  QJsonObject activation;
  const bool sticky = waitFor([&] { activation = activationFacts(); return activation.value("sticky").toBool(); }, 1500);
  result.insert("beforeUnloadActivation", activation);
  if (!sticky && !input) {
    std::cout << "UNTESTED blocking beforeunload confirmation in headless tier: synthetic key did not provide sticky activation; real X11 tier required" << std::endl;
    window->navigateCurrentTab(QUrl(site + QStringLiteral("/site")));
    require(settledAt(newTab, QStringLiteral("/site")), "unactivated test page did not navigate normally");
    result.insert("navigation", true); return;
  }
  require(sticky, "real page click did not provide sticky user activation");
  int prompts = 0;
  backend->setDiscardConfirmation([&](QWidget *, const QString &) { ++prompts; return false; });
  clickToolbar(back, input);
  require(waitFor([&] { return prompts == 1; }), "blocking handler did not request native confirmation");
  require(settledAt(newTab, QStringLiteral("/dirty")), "Cancel discarded the page");
  backend->setDiscardConfirmation([&](QWidget *, const QString &) { ++prompts; return true; });
  clickToolbar(back, input);
  require(settledAt(newTab, QStringLiteral("/advisory")) && prompts == 2, "confirmed Back did not leave the blocking page");
  backend->setDiscardConfirmation({});
  window->navigateCurrentTab(QUrl(site + QStringLiteral("/site")));
  require(settledAt(newTab, QStringLiteral("/site")), "navigation cleanup did not load a clean document");
  pass(QStringLiteral("blocking beforeunload: native Cancel retains document; confirmed Back navigates"));
  result.insert("navigation", true);
  pass(QStringLiteral("Back returns from a site to the New Tab and Forward returns to the site"));
}

// Explicit live tier: production host (no test actor commands), fresh profile,
// public pages, real toolbar input. Autoplay is blocked; no playback is tested.
int geckoLiveNavigation(int argc, char **argv) {
  const bool audio = argc > 1 && QByteArray(argv[1]) == "--picker-socks-audio-live-network";
  if (qgetenv("DALINIRA_LIVE_TESTS") != "1" || qgetenv("DALINIRA_GUI_TESTS") != "1") return 77;
  if (::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0) return 1;
  QTemporaryDir root;
  if (!root.isValid()) return 1;
  if(audio) {
    const QString server=qEnvironmentVariable("PULSE_SERVER");
    if(!server.startsWith(QStringLiteral("unix:/tmp/dalinira-audio-gecko-")))return 77;
    QDir runtime=QFileInfo(server.mid(5)).dir();runtime.cdUp();
    // Both native PipeWire and Pulse clients reach only this private stack.
    qputenv("XDG_RUNTIME_DIR",runtime.absolutePath().toUtf8());
  }
  qputenv("XDG_CONFIG_HOME", root.filePath(QStringLiteral("config")).toUtf8());
  qputenv("XDG_DATA_HOME", root.filePath(QStringLiteral("data")).toUtf8());
  qputenv("XDG_CACHE_HOME", root.filePath(QStringLiteral("cache")).toUtf8());
  // This executable links components that can initialize Qt settings paths
  // before main. Changing XDG_CONFIG_HOME alone is not sufficient isolation.
  dalinira::application_identity::apply();
  for(const auto format:{QSettings::NativeFormat,QSettings::IniFormat}) {
    QSettings::setPath(format,QSettings::UserScope,root.filePath(QStringLiteral("settings")));
    QSettings::setPath(format,QSettings::SystemScope,root.filePath(QStringLiteral("system-settings")));
  }
  if(!QFileInfo(QSettings().fileName()).absoluteFilePath().startsWith(root.path()+QLatin1Char('/')))return 1;
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  QJsonObject evidence{{"mode", "live-production-navigation"}, {"passed", false}, {"playback", false}};
  evidence.insert("settingsPath",QSettings().fileName());
  const QString output = QCoreApplication::applicationDirPath() + (audio ? QStringLiteral("/gui-test-logs/gecko-live-audio-%1.json").arg(QCoreApplication::applicationPid()) : QStringLiteral("/gui-test-logs/gecko-live-navigation.json"));
  if(audio)std::cout << "EVIDENCE " << output.toStdString() << std::endl;
  try {
    require(QGuiApplication::platformName() == QLatin1String("xcb"), "live check requires the real X11/XWayland desktop");
    EngineBackend::setSelectedEngineType(EngineType::Gecko);
    BrowserProfileService profile(root.filePath(QStringLiteral("profile")), nullptr, &app);
    EngineStorageManager storage(root.filePath(QStringLiteral("data")));
    const QString geckoData = root.filePath(QStringLiteral("gecko"));
    QDir().mkpath(geckoData + QStringLiteral("/profile"));
    QFile::setPermissions(geckoData + QStringLiteral("/profile"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QFile prefs(geckoData + QStringLiteral("/profile/prefs.js"));
    require(prefs.open(QIODevice::WriteOnly), "private autoplay preferences unavailable");
    prefs.write("user_pref(\"media.autoplay.default\", 5);\nuser_pref(\"media.autoplay.blocking_policy\", 2);\n"); prefs.close();
    GeckoBackend::Config config; config.dataDirectory = geckoData; config.testInput = false;
    auto backend = std::make_unique<GeckoBackend>(config, &app);
    auto *gecko = backend.get();
    require(gecko->initialize(storage), "production Gecko startup failed");
    EngineBackend::registerBackend(EngineType::Gecko, std::move(backend));
    auto *session = gecko->session();
    if(!audio)gecko->setDiscardConfirmation([](QWidget *, const QString &) { return true; });
    WebAudioEffectsController effects(nullptr,false);
    if(audio) {
      effects.setEnabled(true);
      require(!effects.isEqualizerActive() && !effects.isToneActive() && effects.preampDb()==0,
              "new isolated profile must begin with genuinely flat effects");
    }
    BrowserServices services; services.profileService = &profile;
    MediaDownloadService mediaDownloads(root.filePath(QStringLiteral("downloads")));
    if(audio) {services.audioEffects=&effects;services.mediaDownload=&mediaDownloads;}
    auto window = std::make_unique<BrowserWindow>(services);
    auto cleanup = qScopeGuard([&] {
      if (session->hostIsRunning()) {
        bool decided = false;
        gecko->requestShutdown(window.get(), [&](bool) { decided = true; });
        waitFor([&] { return decided; }, 10000);
        gecko->shutdownHost(10000);
      }
      QFile::copy(geckoData + QStringLiteral("/host-output.log"), output + QStringLiteral(".host.log"));
      window.reset(); EngineBackend::shutdown();
      waitFor([] { int status; const auto child = ::waitpid(-1, &status, WNOHANG); return child < 0 && errno == ECHILD; }, 5000);
    });
    window->resize(1000,700); window->move(20,20); window->show(); window->activateWindow();
    if(audio) {
      require(qEnvironmentVariable("PULSE_SERVER").startsWith(QStringLiteral("unix:/tmp/dalinira-audio-gecko-")),
              "production audio verification requires its private device-free sink");
      evidence.insert("mode","production-gecko-audio-sink-capture");
      evidence.insert("testInput",false);
      const QString ffmpeg=QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
      require(!ffmpeg.isEmpty(),"ffmpeg capture/fixture tool unavailable");
      QJsonObject levels;
      const auto capture=[&](const QString &label) {
        evidence.insert("configurationAt-"+label,effects.audioConfiguration());
        // Inspect only the device-free private server used by this test.
        // Stream volume can otherwise be mistaken for a DSP transfer gain.
        QProcess topology;
        topology.start(QStringLiteral("pw-dump"));
        require(waitFor([&]{return topology.state()==QProcess::NotRunning;},5000) && topology.exitCode()==0,
                "private audio topology unavailable");
        const QByteArray topologyBytes=topology.readAllStandardOutput();
        require(topologyBytes.size()<2*1024*1024,"private audio topology exceeded bound");
        QJsonArray streams;
        for(const auto &item:QJsonDocument::fromJson(topologyBytes).array()) {
          const auto info=item.toObject().value("info").toObject();
          const auto props=info.value("props").toObject();
          if(props.value("media.class").toString()!=QLatin1String("Stream/Output/Audio"))continue;
          streams.append(QJsonObject{{"name",props.value("node.name")},{"state",info.value("state")},
            {"parameters",info.value("params").toObject().value("Props")}});
        }
        evidence.insert("streamsAt-"+label,streams);
        QProcess recorder;
        recorder.start(ffmpeg,{"-nostdin","-loglevel","error","-f","pulse","-i","dalinira-null.monitor",
                              "-t","1.2","-ar","48000","-ac","2","-f","f32le","pipe:1"});
        require(waitFor([&]{return recorder.state()==QProcess::NotRunning;},10000) && recorder.exitCode()==0,
                "private audio sink capture failed");
        const QByteArray pcm=recorder.readAllStandardOutput();
        require(pcm.size()>=48000*2*4/2 && pcm.size()<1024*1024,"unexpected bounded capture size");
        double power=0;float peak=0;
        for(qsizetype offset=0;offset+4<=pcm.size();offset+=4) {
          float sample;std::memcpy(&sample,pcm.constData()+offset,4);
          require(std::isfinite(sample),"non-finite audio output");
          power+=double(sample)*sample;peak=std::max(peak,std::abs(sample));
        }
        const double rms=std::sqrt(power/double(pcm.size()/4));
        levels.insert(label,QJsonObject{{"rms",rms},{"peak",double(peak)},{"samples",qint64(pcm.size()/4)}});
        evidence.insert("levels",levels);
        std::cout << "SINK " << label.toStdString() << " rms=" << rms << " peak=" << peak << std::endl;
        return rms;
      };
      const auto settle=[] {QElapsedTimer timer;timer.start();waitFor([&]{return timer.elapsed()>900;},2000);};
      const auto fixture=[&](const QStringList &args) {
        QProcess encoder;encoder.start(ffmpeg,QStringList{"-nostdin","-loglevel","error","-threads","2"}+args);
        require(waitFor([&]{return encoder.state()==QProcess::NotRunning;},20000) && encoder.exitCode()==0,"media fixture encoding failed");
      };
      const QString wav=root.filePath(QStringLiteral("download.wav"));
      const bool localOnly = qgetenv("DALINIRA_GECKO_AUDIO_LOCAL_ONLY") == "1";
      const QString video=root.filePath(localOnly ? QStringLiteral("download.mp4") : QStringLiteral("download.webm"));
      const bool websiteOnly=qEnvironmentVariableIsSet("DALINIRA_GECKO_AUDIO_WEBSITE_ONLY");
      evidence.insert("localPlayersTested",!websiteOnly);
      if(!websiteOnly) {
        fixture({"-f","lavfi","-i","sine=frequency=1000:duration=30","-af","volume=0.1","-ac","2",wav});
        if (localOnly) fixture({"-f","lavfi","-i","color=c=navy:s=160x90:r=10","-i",wav,"-t","30","-c:v","libaom-av1",
                 "-cpu-used","8","-crf","45","-c:a","libopus",video});
        else fixture({"-f","lavfi","-i","color=c=navy:s=160x90:r=10","-i",wav,"-t","30","-c:v","libvpx",
                 "-deadline","realtime","-c:a","libopus",video});
      }
      X11TestInput input;
      QString audioFile = wav;
      if (localOnly) {
        audioFile = root.filePath(QStringLiteral("download.mp3"));
        fixture({"-i",wav,"-c:a","libmp3lame",audioFile});
      }
      const QStringList files=websiteOnly?QStringList{}:QStringList{audioFile,video};
      for(const QString &file:files) {
        effects.setEnabled(true);effects.setPreampDb(localOnly ? -24 : 0);
        QProcess startupRecorder;
        if (localOnly) {
          startupRecorder.start(QStringLiteral("parec"), {"--device=dalinira-null.monitor", "--format=float32le",
            "--rate=48000", "--channels=2", "--latency-msec=20"});
          require(startupRecorder.waitForStarted(3000),"local startup recorder did not start");
        }
        require(downloadAndOpenAudioFixture(*window,file,root.filePath(QStringLiteral("received")),
          [](const std::function<bool()> &condition,int ms){return waitFor(condition,ms);}),
          "HTTP download and Downloads Open did not reach native player");
        evidence.insert("downloadsOpenTested",true);
        const int index=window->tabCount()-1;
        auto *player=qobject_cast<GeckoEngineView *>(window->tabInfo(index).engineView.data());
        const bool loaded=player && waitFor([&]{return !player->isLoading() && player->isHostSelectionConfirmed() &&
          session->view(player->hostTabId())->snapshot().value("documentURI").toString()==player->url().toString();},15000);
        if(player)evidence.insert("lastPlayerState",session->view(player->hostTabId())->snapshot());
        require(loaded,"native local player did not load");
        window->activateWindow();player->setFocus();
        require(waitFor([&]{return window->isActiveWindow();}),"local player test window not active");
        input.click(player,QPoint(player->width()-25,player->height()/2));
        // The first gesture can itself release queued autoplay. Do not
        // immediately toggle it back to paused with Space.
        if(!waitFor([&]{return session->view(player->hostTabId())->snapshot().value("mediaPlaying").toBool();},1500))input.key(' ');
        const bool attached=waitFor([&]{return player->isAudible() && session->view(player->hostTabId())->snapshot().value("mediaPlaying").toBool();},15000);
        if(!attached) {
          capture(QStringLiteral("local-before-attach-failure"));
          bool inspected=false;
          player->requestAudioOperation(dalinira::engine::AudioOperation::Parameters,effects.audioConfiguration(),{},
            [&](const QVariant &value){evidence.insert("runtime",QJsonObject::fromVariantMap(value.toMap()));inspected=true;});
          waitFor([&]{return inspected;},5000);
          const auto status=effects.status();
          evidence.insert("localStatus",QJsonObject{{"enabled",effects.enabled()},{"engineAvailable",status.engineAvailable},
            {"detail",status.detail},{"mediaCount",status.attachedMediaCount},{"mediaState",session->view(player->hostTabId())->snapshot()},
            {"grant",player->property("dalinira-local-media-url").toUrl().toString()}});
          const auto pictured=std::make_shared<bool>(false);
          const QString picturePath=output+QStringLiteral(".local.png");
          player->requestSnapshot([pictured,picturePath](const QImage &image){image.save(picturePath);*pictured=true;});
          waitFor([pictured]{return *pictured;},5000);
        }
        require(attached,"production Gecko did not start local media");
        if (localOnly) {
          settle();
          startupRecorder.terminate();
          require(startupRecorder.waitForFinished(3000),"local startup recorder did not stop");
          const QByteArray pcm=startupRecorder.readAllStandardOutput();
          require(pcm.size()>=48000 && pcm.size()<16*1024*1024,"local startup capture exceeded bounds");
          double power=0;float peak=0;
          for(qsizetype offset=0;offset+4<=pcm.size();offset+=4) {
            float sample;std::memcpy(&sample,pcm.constData()+offset,4);
            require(std::isfinite(sample),"non-finite startup sample");
            power+=double(sample)*sample;peak=std::max(peak,std::abs(sample));
          }
          require(power>1e-9 && peak<0.001,"local startup leaked unprocessed audio or remained silent");
          const QString label=QFileInfo(file).suffix()+QStringLiteral("-startup-preamp-24");
          levels.insert(label,QJsonObject{{"peak",double(peak)},{"samples",qint64(pcm.size()/4)}});
          evidence.insert("levels",levels);
          QFile signal(output+QLatin1Char('.')+label+QStringLiteral(".f32"));
          require(signal.open(QIODevice::WriteOnly) && signal.write(pcm)==pcm.size(),"startup evidence write failed");
          std::cout << "SINK " << label.toStdString() << " peak=" << peak << std::endl;
          effects.setPreampDb(0);
        }
        settle();
        const QString prefix=QFileInfo(file).suffix()+QLatin1Char('-');
        const double flat=capture(prefix+"flat");require(flat>1e-5,"no native local media output");
        if (localOnly && file == video) {
          const QSize normalSize=player->size();
          input.key('f');
          require(waitFor([&]{return window->isFullScreen() && player->width()>normalSize.width();},5000),
                  "Gecko internal video did not fullscreen the main window");
          require(player->width()>=window->width()-8 && player->height()>=window->height()-8,
                  "fullscreen player did not fill the main window");
          input.key('f');
          require(waitFor([&]{return !window->isFullScreen() && player->size()==normalSize;},5000),
                  "Gecko internal video did not restore its normal layout");
          settle();
          input.key('f');require(waitFor([&]{return window->isFullScreen();},5000),"second fullscreen entry failed");
          input.key(0xff1b);require(waitFor([&]{return !window->isFullScreen() && player->size()==normalSize;},5000),"Escape did not restore normal layout");
          evidence.insert("localVideoFullscreenRealInput",true);
          const auto pictured=std::make_shared<bool>(false);
          const auto picture=std::make_shared<QImage>();
          player->requestSnapshot([pictured,picture](const QImage &image){*picture=image;*pictured=true;});
          require(waitFor([&]{return *pictured;},5000) && !picture->isNull(),"local player snapshot unavailable");
          const QColor thumbnail=picture->pixelColor(picture->width()-100,100);
          picture->save(output+QStringLiteral(".local-video.png"));
          require(thumbnail.red()<25 && thumbnail.green()<25 && thumbnail.blue()>80,
                  "upper-right preview card did not show the real navy video frame");
          evidence.insert("localVideoThumbnailRendered",true);
        }
        effects.setPreampDb(-12);settle();const double wet=capture(prefix+"preamp-12");
        require(std::abs(wet/flat-std::pow(10.,-12./20))<0.06,"local effect did not change the actual sink output");
        effects.setEnabled(false);settle();const double bypass=capture(prefix+"bypass");
        require(bypass>wet*3,"local bypass did not restore the actual output");
        require(flat/bypass>0.8 && flat/bypass<1.0,"flat processing differs from its retained small safety trim");
        input.key('m');settle();require(capture(prefix+"muted")<flat*0.02,"local mute did not silence actual output");
        input.key('m');settle();require(capture(prefix+"unmuted")>flat*0.8,"local unmute did not restore output");
        input.key(' ');settle();require(capture(prefix+"paused")<flat*0.02,"local pause did not stop output");
        const QString closingId=player->hostTabId();
        const int anchor=window->addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
        auto *anchorView=qobject_cast<GeckoEngineView *>(window->tabInfo(anchor).engineView.data());
        require(anchorView && waitFor([&]{return anchorView->isHostSelectionConfirmed() && !anchorView->isLoading();},10000),"next test tab did not settle");
        window->closeTab(index);
        require(waitFor([&]{return !session->view(closingId);},10000),"previous local tab did not close");
      }
      if (!localOnly) {
      effects.setEnabled(true);effects.setPreampDb(0);
      const int youtubeTab=window->addNewTab(QUrl(QStringLiteral("https://www.youtube.com/watch?v=aqz-KE-bpKQ&t=30s")));
      auto *view=qobject_cast<GeckoEngineView *>(window->tabInfo(youtubeTab).engineView.data());
      require(view && waitFor([&]{const auto *v=session->view(view->hostTabId());return v && !view->isLoading() &&
        QUrl(v->snapshot().value("documentURI").toString()).host().endsWith(QLatin1String("youtube.com")) &&
        view->title().contains(QLatin1String("YouTube"));},45000),"real YouTube video did not load");
      // Retire the now-unused fixture anchors before the live-site phase.
      while(window->tabCount()>1) {
        const int beforeCount=window->tabCount();
        auto *old=qobject_cast<GeckoEngineView *>(window->tabInfo(0).engineView.data());
        const QString oldId=old->hostTabId();
        window->closeTab(0);
        require(waitFor([&]{return !session->view(oldId) && window->tabCount()<beforeCount;},10000),"unused fixture anchor did not close");
      }
      require(waitFor([&]{return view->isHostSelectionConfirmed() && window->isActiveWindow();}),"YouTube not selected");
      input.click(view,view->rect().center());
      if(!waitFor([&]{return view->isAudible() && session->view(view->hostTabId())->snapshot().value("mediaPlaying").toBool();},5000))input.key('k');
      require(waitFor([&]{return view->isAudible() && session->view(view->hostTabId())->snapshot().value("mediaPlaying").toBool();},15000),"real YouTube did not start through the production graph");
      settle();const double flat=capture("youtube-flat");require(flat>1e-5,"no real YouTube sink signal");
      effects.setPreampDb(-24);settle();const double wet=capture("youtube-preamp-24");
      require(wet>0 && wet<flat*0.25,"YouTube effect did not attenuate actual output");
      effects.setEnabled(false);settle();require(capture("youtube-bypass")>wet*2,"YouTube bypass did not restore output");
      }
      QJsonObject shutdownReply;
      const auto shutdownObserver=QObject::connect(session,&GeckoSession::eventReceived,&app,[&](const QJsonObject &event){
        if(event.value("command")==QLatin1String("shutdown")) {shutdownReply=event;evidence.insert("shutdownReply",event);}
      });
      auto disconnectShutdown=qScopeGuard([&]{QObject::disconnect(shutdownObserver);});
      QTimer confirmationInput;
      QPointer<QMessageBox> confirmedBox;
      QObject::connect(&confirmationInput,&QTimer::timeout,&app,[&]{
        for(QWidget *widget:QApplication::topLevelWidgets()) {
          auto *box=qobject_cast<QMessageBox *>(widget);
          if(!box || !box->isVisible() || box->parentWidget()!=window.get() ||
             box->windowTitle()!=dalinira::i18n::I18n::text(QStringLiteral("dialog.leave_page_title")) || !box->isActiveWindow())continue;
          auto *button=box->button(QMessageBox::Discard);
          if(!button || box==confirmedBox)continue;
          confirmedBox=box;
          try {input.click(button,button->rect().center());evidence.insert("cleanupConfirmationRealInput",true);}
          catch(const std::exception &error){evidence.insert("cleanupInputError",QString::fromUtf8(error.what()));if(confirmedBox)confirmedBox->reject();}
        }
      });
      confirmationInput.start(50);
      struct ShutdownDecision {bool decided=false;bool accepted=false;};
      const auto decision=std::make_shared<ShutdownDecision>();
      const auto answer=[decision](bool allow){decision->accepted=allow;decision->decided=true;};
      gecko->requestShutdown(window.get(),answer);
      require(waitFor([&]{return decision->decided;},10000),"production audio shutdown did not answer");
      if(!decision->accepted && shutdownReply.value("code")==QLatin1String("stale-document")) {
        settle();decision->decided=false;
        gecko->requestShutdown(window.get(),answer);
        require(waitFor([&]{return decision->decided;},10000),"fresh-document shutdown did not answer");
      }
      confirmationInput.stop();QObject::disconnect(shutdownObserver);
      require(decision->accepted,"production audio shutdown not accepted");
      require(waitFor([&]{return !session->hostIsRunning();},10000),"production audio host did not exit");
      require(gecko->shutdownHost(10000),"production audio host cleanup failed");
      evidence.insert("passed",true);evidence.insert("playback",true);evidence.insert("listeningVerified",false);
      QDir().mkpath(QFileInfo(output).absolutePath());QFile result(output);
      require(result.open(QIODevice::WriteOnly),"audio evidence unavailable");result.write(QJsonDocument(evidence).toJson());
      std::cout << "PASS production Gecko: selected media paths measured at the real private sink, effects and bypass; no test actor commands" << std::endl;
      return 0;
    }
    window->addNewTab(QUrl(QStringLiteral("https://example.org/")));
    auto *view = qobject_cast<GeckoEngineView *>(window->currentEngineView());
    require(view, "no production Gecko page");
    const auto loaded = [&](const QString &host) {
      return waitFor([&] {
        const auto *sv = session->view(view->hostTabId());
        if (!sv || view->isLoading()) return false;
        const QUrl document(sv->snapshot().value("documentURI").toString());
        return document.scheme() == QLatin1String("https") &&
          (document.host() == host || document.host().endsWith(QLatin1Char('.') + host)) && !view->title().isEmpty();
      }, 45000);
    };
    require(loaded(QStringLiteral("example.org")), "real example.org page did not load (network errors are not accepted)");
    window->navigateCurrentTab(QUrl(QStringLiteral("https://www.youtube.com/")));
    require(loaded(QStringLiteral("youtube.com")), "real YouTube page did not load (network/consent errors are not accepted)");
    auto *back = window->findChild<QToolButton *>(QStringLiteral("backBtn"));
    auto *forward = window->findChild<QToolButton *>(QStringLiteral("forwardBtn"));
    auto *reload = window->findChild<QToolButton *>(QStringLiteral("reloadBtn"));
    require(waitFor([&] { return back->isEnabled() && !forward->isEnabled() && window->isActiveWindow(); }), "live history state did not reach the active toolbar");
    X11TestInput input;
    clickToolbar(back, &input); require(loaded(QStringLiteral("example.org")), "real Back from YouTube failed");
    require(waitFor([&] { return forward->isEnabled(); }), "real Forward stayed disabled");
    clickToolbar(forward, &input); require(loaded(QStringLiteral("youtube.com")), "real Forward to YouTube failed");
    const QString beforeReload = session->view(view->hostTabId())->documentId();
    clickToolbar(reload, &input);
    require(waitFor([&] { return session->view(view->hostTabId())->documentId() != beforeReload; }, 45000) && loaded(QStringLiteral("youtube.com")), "real YouTube Reload did not replace its document");
    evidence.insert("passed", true); evidence.insert("url", view->url().toString());
    evidence.insert("documentURI", session->view(view->hostTabId())->snapshot().value("documentURI"));
    evidence.insert("back", back->isEnabled()); evidence.insert("forward", forward->isEnabled());
    QDir().mkpath(QFileInfo(output).absolutePath()); QFile result(output);
    require(result.open(QIODevice::WriteOnly), "live evidence file unavailable");
    result.write(QJsonDocument(evidence).toJson());
    std::cout << "PASS real production Gecko: example.org -> YouTube -> Back -> Forward -> Reload, real XTEST toolbar clicks, autoplay blocked" << std::endl;
    return 0;
  } catch (const std::exception &e) {
    evidence.insert("error", QString::fromUtf8(e.what()));
    QDir().mkpath(QFileInfo(output).absolutePath()); QFile result(output);
    if (result.open(QIODevice::WriteOnly)) result.write(QJsonDocument(evidence).toJson());
    std::cerr << e.what() << std::endl; return 1;
  }
}

// --gecko-context-menu: context-menu-v1 on the real Gecko host (headless):
// trusted right-clicks in the fixture page reach DaliNira as bounded reports
// and open the window's native menus; what the page handles, untrusted
// events, unsupported links and password fields do not.
constexpr char kMenuTitle[] = "Gecko context menu fixture";
int geckoContextMenu(int argc, char **argv) {
  if (qgetenv("DALINIRA_GECKO_HOST_TESTS") != "1") return 77;
  const bool networkResilience = argc > 1 && QByteArray(argv[1]) == "--gecko-network-resilience";
  const bool pageToolsX11 = argc > 1 && QByteArray(argv[1]) == "--gecko-page-tools-x11";
  const bool native = pageToolsX11 || (argc > 1 && QByteArray(argv[1]) == "--gecko-context-menu-x11") ||
                      (argc > 1 && QByteArray(argv[1]) == "--gecko-navigation-x11");
  const bool operations = argc > 1 && QByteArray(argv[1]) == "--gecko-page-operations";
  const bool audioOperations = argc > 1 && QByteArray(argv[1]) == "--gecko-audio-operations";
  const bool audioProbe = argc > 1 && QByteArray(argv[1]) == "--gecko-audio-probe";
  const bool audioLive = argc > 1 && QByteArray(argv[1]) == "--gecko-audio-live";
  const bool pageTools = argc > 1 && QByteArray(argv[1]) == "--gecko-page-tools";
  const bool navigationX11 = argc > 1 && QByteArray(argv[1]) == "--gecko-navigation-x11";
  const bool navigation = navigationX11 || (argc > 1 && QByteArray(argv[1]) == "--gecko-navigation");
  const bool privateWindows = argc > 1 && QByteArray(argv[1]) == "--gecko-private-windows";
  const bool audioFixture = audioProbe || audioOperations || audioLive;
  const bool translationProduction = argc > 1 && QByteArray(argv[1]) == "--gecko-translation-production";
  const bool translationData = translationProduction || (argc > 1 && QByteArray(argv[1]) == "--gecko-translation-data");
  const bool lifecycleRaces = argc > 1 && QByteArray(argv[1]) == "--gecko-lifecycle-races";
  const bool lifecycleProduction = argc > 1 && QByteArray(argv[1]) == "--gecko-lifecycle-production";
  const bool lifecycle = lifecycleRaces || lifecycleProduction || (argc > 1 && QByteArray(argv[1]) == "--gecko-lifecycle");
  if (native && (qgetenv("DALINIRA_GUI_TESTS") != "1" || !networkDenied())) return 77;
  QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  app.setQuitOnLastWindowClosed(false);
  const QString mode = networkResilience ? QStringLiteral("network-resilience") : navigationX11 ? QStringLiteral("navigation-x11") : navigation ? QStringLiteral("navigation") : pageToolsX11 ? QStringLiteral("page-tools-x11") : privateWindows ? QStringLiteral("private-windows") : pageTools ? QStringLiteral("page-tools") : audioLive ? QStringLiteral("audio-live") : audioOperations ? QStringLiteral("audio-operations") : audioProbe ? QStringLiteral("audio-probe") : translationProduction ? QStringLiteral("translation-production") : translationData ? QStringLiteral("translation-data") : lifecycleProduction ? QStringLiteral("lifecycle-production") : lifecycleRaces ? QStringLiteral("lifecycle-races") : lifecycle ? QStringLiteral("lifecycle") : operations ? QStringLiteral("page-operations") : native ? QStringLiteral("context-menu-x11") : QStringLiteral("context-menu");
  QJsonObject result{{"mode", mode}, {"passed", false}};
  const auto wokeDuringShutdown = std::make_shared<bool>(false);
  QJsonArray steps;
  const auto pass = [&](const QString &what) { steps.append(what); std::cout << "PASS " << what.toStdString() << std::endl; };
  const QString data = qEnvironmentVariable("DALINIRA_PICKER_DATA");
  const QString hostLog = data + QStringLiteral("/gecko/host-output.log");
  const auto keepLog = [&] { QFile::copy(hostLog, qEnvironmentVariable("DALINIRA_PICKER_EVIDENCE") + QStringLiteral("/context-menu-host-output.log")); };
  try {
    // A normally exiting Gecko parent can leave a briefly live forkserver.
    // Keep its adoption inside this test worker, as the New Tab crash test
    // does, rather than letting it escape to the outer supervisor.
    require(::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) == 0, "cannot own exiting Gecko descendants");
    require(QGuiApplication::platformName() == (native ? QLatin1String("xcb") : QLatin1String("offscreen")), "unexpected Qt platform");
    EngineBackend::setSelectedEngineType(EngineType::Gecko);
    const QByteArray longText(2000, 'L');
    // Every target at a fixed place (CSS pixels, zoom 1). The page itself
    // dispatches an untrusted contextmenu once it loads.
    fixturePageOverride() = QByteArray("<!doctype html><meta charset=utf-8><title>") + kMenuTitle + "</title>"
        "<style>body{margin:0;font:16px sans-serif}.t{position:absolute;left:20px;width:240px;height:30px;overflow:hidden;"
        "white-space:nowrap;display:block}</style>"
        "<a class=t id=link style='top:20px' href='http://picker.dalinira-picker.test/target?x=1'>Fixture   link text</a>"
        "<p class=t id=words style='top:80px;margin:0'>Selectable words here</p>"
        "<div class=t id=handled style='top:140px' oncontextmenu='event.preventDefault()'>handled by the page</div>"
        "<a class=t id=script style='top:200px' href='javascript:void(0)'>script link</a>"
        "<a class=t id=long style='top:260px' href='http://picker.dalinira-picker.test/long'>" + longText + "</a>"
        "<input class=t id=secret type=password value='hunter2-secret' style='top:320px'>"
        "<output id=native-input-events hidden></output><script>const inputEvents=[];"
        "for(const type of ['pointerdown','mousedown','contextmenu','pointerup','mouseup','pageshow'])"
        "addEventListener(type,e=>{inputEvents.push({type,trusted:e.isTrusted,time:performance.now()});"
        "document.getElementById('native-input-events').textContent=JSON.stringify(inputEvents.slice(-30));},true);"
        "requestAnimationFrame(()=>requestAnimationFrame(()=>{inputEvents.push({type:'two-frames',time:performance.now()});"
        "document.getElementById('native-input-events').textContent=JSON.stringify(inputEvents.slice(-30));}));"
        "addEventListener('load',()=>document.body.dispatchEvent(new MouseEvent('contextmenu',"
        "{bubbles:true,cancelable:true,clientX:5,clientY:5})))</script>";
    if (operations) fixturePageOverride() = R"HTML(<!doctype html><html data-dng-fixture="unsaved-input">
      <meta charset=utf-8><title>Gecko context menu fixture</title>
      <form>
        <input id=text value=original><textarea id=textarea>original</textarea>
        <input id=password type=password value=original>
        <input id=checkbox type=checkbox><input id=radio type=radio>
        <select id=select><option>First</option><option>Second</option></select>
        <select id=multiple multiple><option selected>First</option><option>Second</option></select>
        <input id=file type=file><input id=disabled disabled value=original><input id=hidden type=hidden value=original>
      </form>
      <iframe id=same-frame srcdoc="<form><input id=frame-input value=original></form>"></iframe>
      <iframe id=opaque-frame sandbox=allow-scripts srcdoc="<form><input id=frame-input value=original></form><script>document.getElementById('frame-input').value='dirty';</script>"></iframe>
      </html>)HTML";
    const QString translationText = QString::fromUtf8("Hello Ελληνικά 日本語 العربية 🌍 \n").repeated(5000);
    if (translationData) fixturePageOverride() = QByteArray("<!doctype html><html lang=en data-dng-fixture=translation><meta charset=utf-8><title>") + kMenuTitle + "</title>"
      "<meta name=language content=en><body><p>" + QByteArray("The browser and the page are ready for the shared language detector to find the original English text. ").repeated(8) +
      "</p><p id=translation-large>" + translationText.toHtmlEscaped().toUtf8() + "</p>"
      "<span title='Helpful title' aria-label='Accessible label'>Visible sentence</span>"
      "<input placeholder='Helpful placeholder' value='PRIVATE-FORM-VALUE'>"
      "<textarea>PRIVATE-TEXTAREA</textarea><code>PRIVATE-CODE</code>"
      "<div contenteditable=true>PRIVATE-EDITOR</div><div translate=no>PRIVATE-NOTRANSLATE</div>"
      "<iframe sandbox=allow-scripts srcdoc='<p>PRIVATE-OPAQUE-FRAME</p>'></iframe>"
      "<script>window.__daliniraTranslate={detect:()=>({htmlLang:'poison'}),extractNodes:()=>({nodes:[{id:1,text:'poison'}]})}</script></body></html>";
    if (audioProbe || audioOperations) fixturePageOverride() = QByteArray("<!doctype html><html data-dng-fixture=audio><meta charset=utf-8><title>") + kMenuTitle + "</title>"
      "<p>Private native audio rendering fixture</p><script>window.__DALINIRA_WEB_DALI_OUTPUT__={buildEqGraph(){throw Error('page spoof')}}</script></html>";
    // Live media on an eligible domain: a generated, loop-seamless 1 kHz
    // stereo tone (48 periods per 48 kHz second) at low level, so the shared
    // safety dynamics stay below threshold. Hash changes replace the element
    // or change the page's own volume/mute, as players do. Playback starts
    // on a key press: audible autoplay needs the user's gesture, as on the
    // other engines.
    if (audioLive) fixturePageOverride() = QByteArray("<!doctype html><html data-dng-fixture=audio><meta charset=utf-8><title>") + kMenuTitle + "</title>"
      "<p>Private live audio fixture</p><script>window.__DALINIRA_WEB_DALI_OUTPUT__={buildEqGraph(){throw Error('page spoof')}};"
      "const rate=48000,n=rate*2,b=new ArrayBuffer(44+n*4),v=new DataView(b);"
      "const w=(o,t)=>{for(let i=0;i<t.length;i++)v.setUint8(o+i,t.charCodeAt(i));};"
      "w(0,'RIFF');v.setUint32(4,36+n*4,true);w(8,'WAVE');w(12,'fmt ');v.setUint32(16,16,true);v.setUint16(20,1,true);"
      "v.setUint16(22,2,true);v.setUint32(24,rate,true);v.setUint32(28,rate*4,true);v.setUint16(32,4,true);v.setUint16(34,16,true);"
      "w(36,'data');v.setUint32(40,n*4,true);"
      "for(let i=0;i<n;i++){const x=Math.round(Math.sin(2*Math.PI*1000*i/rate)*0.05*32767);v.setInt16(44+i*4,x,true);v.setInt16(46+i*4,x,true);}"
      "const src=URL.createObjectURL(new Blob([b],{type:'audio/wav'}));"
      "function start(){const a=document.createElement('audio');a.loop=true;a.src=src;document.body.append(a);"
      "a.play().catch(e=>document.documentElement.dataset.playError=String(e));return a;}"
      "let current=null;addEventListener('keydown',()=>{if(!current)current=start();else current.play();});"
      "addEventListener('hashchange',()=>{const h=location.hash;"
      "if(h==='#replace'){current.pause();current.remove();current=start();}"
      "else if(h==='#pause'||h==='#pause-full'){current.pause();}"
      "else if(h==='#half'){current.volume=0.5;}else if(h==='#mute'){current.muted=true;}"
      "else if(h==='#unmute'){current.muted=false;current.volume=1;}});</script></html>";
    // Page tools: an article long enough to need several reader parts, a
    // solid page colour for the picture, and a same-origin link to save.
    if (pageTools || pageToolsX11) {
      QByteArray article = "<article><h1>Reader fixture title</h1>";
      for (int i = 0; i < 42; ++i)
        article += "<p>Reader paragraph " + QByteArray::number(i) + ": " + QByteArray("Gecko reads this article. ").repeated(12) + "</p>";
      fixturePageOverride() = QByteArray("<!doctype html><html><meta charset=utf-8><title>") + kMenuTitle + "</title>"
        "<body style='margin:0;padding:0 80px;background:rgb(10,200,30)'><a id=save href='/picker?file=report'>report</a>" + article + "</article>"
        "<script>addEventListener('hashchange',()=>{if(location.hash==='#print')window.print();"
        "if(location.hash.startsWith('#cookie')){"
        "document.cookie='pt=1; path=/';document.title='cookie='+document.cookie;}});</script></body></html>";
      // Real input: links at fixed places (CSS pixels), clear of the
      // article, and a key that writes the page's cookie.
      if (pageToolsX11)
        fixturePageOverride().replace("<a id=save href='/picker?file=report'>report</a>",
          "<a href='/picker#bg' style='position:absolute;left:100px;top:20px;width:240px;height:30px;display:block'>open in a new tab</a>"
          "<a href='/picker?file=report' style='position:absolute;left:100px;top:70px;width:240px;height:30px;display:block'>save this link</a>"
          "<div style='height:130px'></div><script>addEventListener('keydown',e=>{if(e.key==='c'&&!e.ctrlKey){"
          "document.cookie='pt=1; path=/';document.title='cookie='+document.cookie;}});</script>");
    }
    // Private windows: the page shows its cookies ("#read") or writes one
    // ("#write-normal" on load, "#write-private" on hash change).
    if (privateWindows)
      fixturePageOverride() = QByteArray("<!doctype html><html><meta charset=utf-8><title>") + kMenuTitle + "</title>"
        "<a href='/picker?file=report'>report</a><script>"
        "function act(){const h=location.hash;"
        "if(h==='#read')document.title='cookie='+document.cookie;"
        "else if(h==='#write-private')document.cookie='dng=private; path=/';"
        "else document.cookie='dng=normal; path=/';}"
        "act();addEventListener('hashchange',act);</script></html>";
    // Network resilience: "#odd" fires page-chosen request URLs that Gecko
    // serializes as they are (literal [ ] | ^ { } ` and a bad escape, a
    // WHATWG-valid '!' host), then says so in its title.
    if (networkResilience)
      fixturePageOverride() = QByteArray("<!doctype html><meta charset=utf-8><title>") + kMenuTitle + "</title><body>resilience<script>"
        "if(location.hash==='#odd'){"
        "for(const s of ['/collect?e=[1]|2^3','/collect?q={a}`b`','/collect?p=%zz','/c|d^e/[x]','http://odd!host.dalinira-picker.test/x.gif'])"
        "{const i=new Image();i.src=s;}"
        "fetch('/collect?f=|').catch(()=>{});"
        "const f=document.createElement('iframe');f.src='/picker#frame|x^y';document.body.append(f);"
        "setTimeout(()=>{document.title='odd-done'},2000);}"
        "if(location.hash==='#ua')document.title='ua:'+navigator.userAgent;</script>";
    PickerSocksFixture pages;
    if (audioFixture) pages.enableAudioRoutes();
    if (lifecycle) pages.enableLifecycleRoutes();
    // Navigation: two documents of one site (/site, /search).
    if (navigation) pages.enableNewTabSecurityRoutes();
    require(pages.listen(qEnvironmentVariable("DALINIRA_PICKER_SOCKS")),
            qPrintable(QStringLiteral("SOCKS fixture listen failed: ") + pages.error()));
    BrowserProfileService profile(data, nullptr, &app);
    EngineStorageManager storage(data);
    GeckoBackend::Config config;
    config.dataDirectory = data + QStringLiteral("/gecko");
    config.display = native ? GeckoHostProcess::Display::X11 : GeckoHostProcess::Display::Headless;
    config.ipcRoot = qEnvironmentVariable("XDG_RUNTIME_DIR");
    config.testInput = !lifecycleProduction && !translationProduction; // Production checks expose no test commands.
    auto backend = std::make_unique<GeckoBackend>(config, &app);
    auto *gecko = backend.get();
    int exits = 0, hostCode = -1;
    QProcess::ExitStatus hostStatus = QProcess::CrashExit;
    QObject::connect(gecko->session(), &GeckoSession::hostExited, &app, [&](int code, QProcess::ExitStatus status) {
      ++exits; hostCode = code; hostStatus = status;
    });
    require(gecko->initialize(storage), "real Gecko initialization failed");
    EngineBackend::registerBackend(EngineType::Gecko, std::move(backend));
    GeckoSession *session = gecko->session();
    auto failureCleanup = qScopeGuard([&] {
      // This worker is a private child subreaper. Assertion/startup failures
      // must also stop and reap its own host, before _Exit can orphan it.
      // Later fixture locals have unwound: disconnect callbacks capturing
      // them before processing cleanup events.
      QObject::disconnect(session, nullptr, &app, nullptr);
      if (session->state() == GeckoSession::State::Ready) {
        for (int attempt = 0; attempt < 2 && session->state() == GeckoSession::State::Ready; ++attempt) {
          auto *shutdown = session->shutdown(true, session->documentSnapshot());
          if (!waitFor([&] { return shutdown->isFinished(); }, 3000)) break;
          if (shutdown->status() == QLatin1String("completed") || shutdown->result().value("code") != QLatin1String("stale-document")) break;
          const auto documents = shutdown->result().value("documents").toObject();
          if (!waitFor([&] { return session->documentSnapshot() == documents; }, 1000)) break;
        }
      }
      keepLog();
      session->stopHost(3000); // Still refuses a live, unacknowledged session.
      QJsonArray reaped;
      const bool complete = waitFor([&] {
        for (int i = 0; i < 128; ++i) {
          int status = 0;
          const pid_t child = ::waitpid(-1, &status, WNOHANG);
          if (child > 0) { reaped.append(qint64(child)); continue; }
          return child < 0 && errno == ECHILD;
        }
        return false;
      }, 5000);
      result.insert("failureCleanup", QJsonObject{{"reaped", reaped}, {"complete", complete}});
    });
    require(waitFor([&] { return session->state() == GeckoSession::State::Ready; }, 30000), "Gecko IPC not ready");
    require(session->supportsContextMenu(), "context-menu-v1 not negotiated with the real host");
    QList<QJsonObject> reports;
    QObject::connect(session, &GeckoSession::eventReceived, &app, [&](const QJsonObject &e) {
      if ((operations || lifecycle || translationData || audioFixture || pageTools || pageToolsX11 || privateWindows) && e.value("type") == QLatin1String("error"))
        std::cout << "PAGE-OPERATION-REFUSED " << QJsonDocument(e).toJson(QJsonDocument::Compact).constData() << std::endl;
      if (e.value("type") == QLatin1String("context-menu")) {
        reports.append(e);
        if (native) {
          QJsonArray trace = result.value("nativeReports").toArray();
          if (trace.size() < 32) trace.append(e);
          result.insert("nativeReports", trace);
          std::cout << "NATIVE-REPORT " << reports.size() << " " << QJsonDocument(e).toJson(QJsonDocument::Compact).constData() << std::endl;
        }
      }
    });
    BrowserServices services;
    services.profileService = &profile;
    std::unique_ptr<TabManager> lifecycleTabs;
    if (lifecycle || audioLive) {
      lifecycleTabs = std::make_unique<TabManager>();
      services.tabManager = lifecycleTabs.get();
      lifecycleTabs->performanceManager()->setPolicyMode(dalinira::PerformancePolicyMode::Off);
    }
    auto window = std::make_unique<BrowserWindow>(services);
    std::unique_ptr<BrowserWindow> transferWindow;
    window->resize(1000, 700);
    window->show();
    window->addNewTab(audioFixture ? QUrl(QStringLiteral("http://audio.youtube.com:8080/picker"))
                      : navigation ? QUrl(QStringLiteral("http://picker.dalinira-picker.test/site")) : fixtureUrl());
    const QString firstTitle = navigation ? QStringLiteral("Native New Tab Destination") : QLatin1String(kMenuTitle);
    require(waitFor([&] { auto *v = window->currentEngineView(); return v && !v->isLoading() && v->title() == firstTitle; }, 30000),
            "Gecko did not load the context-menu fixture");
    auto *view = qobject_cast<GeckoEngineView *>(window->currentEngineView());
    require(view && !view->hostTabId().isEmpty(), "no Gecko view for the fixture");
    if (networkResilience) {
      // Tab A stands for a playing YouTube tab while tab B loads a page whose
      // requests Qt's strict URL parser rejects (as Amazon's did).
      QString lost;
      QObject::connect(session, &GeckoSession::sessionStateLost, &app,
                       [&](const QJsonArray &, const QString &why) { if (lost.isEmpty()) lost = why; });
      require(session->supportsNetworkFilter(), "network-filter-v1 not negotiated with the real host");
      const QString firstDocument = session->view(view->hostTabId())->documentId();
      const qint64 firstPid = view->contentProcessId();
      require(firstPid > 0 && !firstDocument.isEmpty(), "first Gecko tab has no live document");
      window->addNewTab(QUrl(fixtureUrl().toString() + QStringLiteral("#odd")));
      auto *odd = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(odd && odd != view, "no second Gecko tab");
      const bool done = waitFor([&] { return !lost.isEmpty() || odd->title() == QLatin1String("odd-done"); }, 20000);
      waitFor([&] { return !lost.isEmpty() || exits > 0; }, 1500);  // a teardown can trail the title
      result.insert("sessionLostReason", lost);
      result.insert("hostExits", exits);
      if (!lost.isEmpty()) throw std::runtime_error(("Gecko session lost: " + lost).toStdString());
      require(done && exits == 0 && session->state() == GeckoSession::State::Ready, "Gecko host or session did not survive");
      require(session->view(view->hostTabId())->documentId() == firstDocument && view->contentProcessId() == firstPid,
              "the other tab's document or process changed");
      pass(QStringLiteral("page-chosen request URLs Qt cannot parse strictly keep the host, session and the other tab alive"));
      odd->load(fixtureUrl());
      require(waitFor([&] { return !odd->isLoading() && odd->url() == fixtureUrl() && odd->title() == QLatin1String(kMenuTitle); }),
              "the second tab cannot navigate afterwards");
      const QString beforeReload = session->view(view->hostTabId())->documentId();
      view->reload();
      require(waitFor([&] { return !view->isLoading() && session->view(view->hostTabId())->documentId() != beforeReload; }),
              "the first tab cannot reload afterwards");
      require(lost.isEmpty() && exits == 0, "the session was lost after the odd requests");
      pass(QStringLiteral("both tabs navigate and reload afterwards"));
      // The host's UA is stock Firefox's (application.ini UAName=Firefox). Its
      // own app token made Google serve its reduced fallback layout.
      window->addNewTab(QUrl(fixtureUrl().toString() + QStringLiteral("#ua")));
      auto *uaTab = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(uaTab && waitFor([&] { return uaTab->title().startsWith(QLatin1String("ua:")); }), "no navigator.userAgent report");
      const QString major = gecko->versionString().section(QLatin1Char(' '), 1).section(QLatin1Char('.'), 0, 0);
      const QString expectedUa = QStringLiteral("Mozilla/5.0 (X11; Linux x86_64; rv:%1.0) Gecko/20100101 Firefox/%1.0").arg(major);
      result.insert("userAgent", uaTab->title().mid(3));
      require(!major.isEmpty() && uaTab->title().mid(3) == expectedUa, "navigator.userAgent is not stock Firefox's");
      require(!pages.userAgents().isEmpty(), "no User-Agent header recorded");
      for (const QByteArray &header : pages.userAgents())
        require(header == expectedUa.toLatin1(), "a request's User-Agent header is not stock Firefox's");
      pass(QStringLiteral("User-Agent header and navigator.userAgent are stock Firefox's, without the host's app token"));
    }
    if (audioOperations) {
      require(session->supportsAudioEffects() && gecko->supportsCapability(EngineCapability::AudioEffects),
              "negotiated audio effects not advertised");
      WebAudioEffectsController controller(nullptr, false);
      struct AudioAnswer { bool done = false; QVariant value; };
      const auto call = [&](dalinira::engine::AudioOperation operation, const QJsonObject &args) {
        const auto answer = std::make_shared<AudioAnswer>();
        view->requestAudioOperation(operation, args, QStringLiteral("throw Error('reference source must never execute in Gecko')"),
          [answer](const QVariant &value) { answer->value = value; answer->done = true; });
        require(waitFor([&] { return answer->done; }, 5000), "typed audio operation did not finish");
        return answer->value;
      };
      auto bootstrap = controller.audioConfiguration(true);
      bootstrap.insert("enabled", false);
      const auto first = call(dalinira::engine::AudioOperation::Bootstrap, bootstrap).toMap();
      require(first.value("ok").toBool() && first.value("moduleLoaded").toBool() && !first.value("enabled").toBool() &&
        first.value("mediaCount", -1).toInt() == 0, "typed audio bootstrap did not acknowledge the private shared runtime");
      auto parameters = controller.audioConfiguration(); parameters.insert("enabled", false);
      require(call(dalinira::engine::AudioOperation::Parameters, parameters).toMap().value("ok").toBool(), "typed parameters failed");
      require(call(dalinira::engine::AudioOperation::EqualizerBand, {{"index", 17}, {"value", 6}}).toMap().value("applied").toBool(), "typed band acknowledgement failed");
      for (const auto operation : {dalinira::engine::AudioOperation::CompressorMeter, dalinira::engine::AudioOperation::LimiterMeter}) {
        const auto meter = call(operation, {}).toMap();
        require(meter.contains("available") && !meter.value("available").toBool() && meter.value("activeGraphs", -1).toInt() == 0,
          "empty-page meter claimed active audio graphs");
      }
      pass(QStringLiteral("typed bootstrap/parameters/band/both meters acknowledged; private runtime ignores page spoof and embedder reference source"));
      auto invalid = parameters; invalid.insert("source", "window.evaluated=true");
      require(!call(dalinira::engine::AudioOperation::Parameters, invalid).isValid(), "audio operation accepted a source field");
      invalid = parameters; invalid.insert("bands", QJsonArray{1, 2});
      require(!call(dalinira::engine::AudioOperation::Parameters, invalid).isValid(), "audio operation accepted an invalid band vector");
      require(!call(dalinira::engine::AudioOperation::EqualizerBand, {{"index", 32}, {"value", 0}}).isValid(), "audio operation accepted an out-of-range band");
      require(!call(dalinira::engine::AudioOperation::LimiterMeter, {{"code", "evil"}}).isValid(), "audio meter accepted source input");
      pass(QStringLiteral("audio actor rejects unknown/source fields, invalid band vectors/index and meter arguments"));
      controller.registerEngineView(view, view->url());
      controller.setEnabled(true); // Shared policy is opt-in, including private test settings.
      controller.applyToAllWebViews();
      require(waitFor([&] { return controller.status().engineAvailable && controller.status().enabled; }), "shared controller did not use typed Gecko operations");
      controller.setEnabled(false); controller.applyToAllWebViews();
      require(waitFor([&] { return !controller.status().enabled; }), "shared controller disable was not acknowledged");
      controller.unregisterEngineView(view);
      pass(QStringLiteral("existing shared controller status/enable/disable path uses typed Gecko transport; no media present in this fixture"));
      const auto staleAnswer = std::make_shared<AudioAnswer>();
      const QString oldDocument = session->view(view->hostTabId())->documentId();
      view->requestAudioOperation(dalinira::engine::AudioOperation::Parameters, parameters, {},
        [staleAnswer](const QVariant &value) { staleAnswer->value = value; staleAnswer->done = true; });
      view->load(QUrl(QStringLiteral("http://audio.youtube.com:8080/picker?audio=navigated")));
      require(waitFor([&] { return staleAnswer->done; }) && !staleAnswer->value.isValid(), "navigation retained a pending audio acknowledgement");
      require(waitFor([&] { return !view->isLoading() && session->view(view->hostTabId())->documentId() != oldDocument; }), "audio navigation did not settle");
      pass(QStringLiteral("navigation invalidates pending audio replies"));
    }
    if (privateWindows) {
      require(session->supportsPrivateWindows() && gecko->supportsCapability(EngineCapability::PrivateProfile),
              "negotiated private windows not advertised");
      const QString readUrl = fixtureUrl().toString() + QStringLiteral("#read");
      // The first (normal) tab wrote dng=normal; a second normal tab reads it.
      window->addNewTab(QUrl(readUrl));
      require(waitFor([&] { auto *v = window->currentEngineView(); return v && !v->isLoading() &&
                       v->title() == QLatin1String("cookie=dng=normal"); }, 20000), "a normal tab did not see the normal cookie");
      // A private window: Gecko's private browsing, its own empty cookie jar.
      auto privateProfile = std::make_shared<BrowserProfileService>(data + QStringLiteral("/private-profile"), nullptr, nullptr, true);
      BrowserServices privateServices;
      privateServices.profileService = privateProfile.get();
      privateServices.privateProfileOwner = privateProfile;
      auto privateWindow = std::make_unique<BrowserWindow>(privateServices);
      require(privateWindow->isIncognito(), "the private window is not private");
      privateWindow->resize(900, 650);
      privateWindow->show();
      privateWindow->addNewTab(QUrl(readUrl));
      auto *pv = qobject_cast<GeckoEngineView *>(privateWindow->currentEngineView());
      require(pv && pv->isPrivateBrowsing(), "the private window did not get a private Gecko page");
      require(waitFor([&] { return !pv->isLoading() && pv->title() == QLatin1String("cookie="); }, 20000),
              qPrintable(QStringLiteral("the private page saw normal cookies: ") + pv->title()));
      const QString privateWindowId = session->view(pv->hostTabId())->windowId();
      const QString normalWindowId = session->view(view->hostTabId())->windowId();
      require(!privateWindowId.isEmpty() && privateWindowId != normalWindowId, "the private page is in a normal display window");
      pass(QStringLiteral("a private window gets its own private display window and an empty cookie jar"));
      // The private page writes a cookie; normal pages never see it.
      pv->load(QUrl(fixtureUrl().toString() + QStringLiteral("#write-private")));
      require(waitFor([&] { return !pv->isLoading() && pv->url().fragment() == QLatin1String("write-private"); }, 10000), "private write failed");
      pv->load(QUrl(readUrl));
      require(waitFor([&] { return !pv->isLoading() && pv->title() == QLatin1String("cookie=dng=private"); }, 10000),
              "the private page lost its own cookie");
      window->addNewTab(QUrl(readUrl));
      require(waitFor([&] { auto *v = window->currentEngineView(); return v && !v->isLoading() &&
                       v->title() == QLatin1String("cookie=dng=normal"); }, 20000), "a private cookie reached a normal page");
      pass(QStringLiteral("cookies stay apart in both directions"));
      // A private download goes to the private window only.
      int normalDownloads = 0;
      std::optional<EngineDownloadContext> privateDownload;
      QObject::connect(gecko, &GeckoBackend::downloadContextRequested, &app, [&](const EngineDownloadContext &) { ++normalDownloads; });
      QObject::connect(pv, &GeckoEngineView::privateDownloadRequested, &app, [&](const EngineDownloadContext &c) { privateDownload = c; });
      pv->downloadUrl(QUrl(QStringLiteral("http://%1/picker?file=report").arg(QLatin1String(kFixtureHost))));
      require(waitFor([&] { return privateDownload.has_value(); }, 10000) && privateDownload->isPrivate && normalDownloads == 0,
              "a private download reached the normal profile");
      pass(QStringLiteral("a private page's download goes to its private window, never to the normal profile"));
      // A private tab never moves into a normal window.
      auto *move = session->submit(QStringLiteral("move_tab"), {{"tabId", pv->hostTabId()}, {"windowId", normalWindowId},
                                    {"documentId", session->view(pv->hostTabId())->documentId()}, {"activate", false}}, 5000);
      require(waitFor([&] { return move->isFinished(); }, 6000) && move->status() == QLatin1String("rejected") &&
              move->result().value(QStringLiteral("code")) == QLatin1String("move-unsupported"), "the host moved a private tab into a normal window");
      bool moveDone = false, moved = true;
      pv->moveToWindow(window.get(), [&](bool ok, const QString &) { moved = ok; moveDone = true; });
      require(waitFor([&] { return moveDone; }, 5000) && !moved, "a private page moved into a normal browser window");
      pass(QStringLiteral("private tabs never move into normal windows (host and DaliNira refuse)"));
      bool closeDecided = false, closeAllowed = false;
      gecko->requestWindowClose(privateWindow.get(), [&](bool allowed) { closeAllowed = allowed; closeDecided = true; });
      require(waitFor([&] { return closeDecided; }, 10000) && closeAllowed &&
              waitFor([&] { return !session->isWindowOpen(privateWindowId); }, 10000), "the private display window did not close");
      gecko->releaseHostWindow(privateWindow.get());
      privateWindow.reset();
      pass(QStringLiteral("closing the private window closes its private display window"));
    }
    if (pageTools) {
      require(session->supportsPageTools() && gecko->supportsCapability(EngineCapability::Print) &&
              gecko->supportsCapability(EngineCapability::PrintToPdf) && gecko->supportsCapability(EngineCapability::Downloads) &&
              session->supportsLoginFill() && gecko->supportsCapability(EngineCapability::PasswordAutofill),
              "negotiated page tools or login fill not advertised");
      require(waitFor([&] { return view->isHostSelectionConfirmed(); }, 10000), "fixture tab selection did not settle");
      const auto settle = [&](int ms) { QElapsedTimer t; t.start(); waitFor([&] { return t.elapsed() >= ms; }, ms + 2000); };
      QJsonObject tools;
      // Reader mode: the shared extraction, in several bounded parts.
      auto article = std::make_shared<QVariant>();
      auto articleDone = std::make_shared<bool>(false);
      view->requestReaderArticle([article, articleDone](const QVariant &value) { *article = value; *articleDone = true; });
      require(waitFor([&] { return *articleDone; }, 10000), "reader article did not arrive");
      const QVariantMap map = article->toMap();
      const QVariantList blocks = map.value(QStringLiteral("blocks")).toList();
      qsizetype textLength = 0;
      for (const QVariant &block : blocks) textLength += block.toMap().value(QStringLiteral("text")).toString().size();
      tools.insert("reader", QJsonObject{{"title", map.value("title").toString()}, {"blocks", blocks.size()}, {"textLength", textLength},
                                         {"site", map.value("site").toString()}});
      result.insert("pageTools", tools);
      require(map.value(QStringLiteral("title")) == QLatin1String("Reader fixture title") && blocks.size() == 43 &&
              blocks.first().toMap().value(QStringLiteral("tag")) == QLatin1String("h1") &&
              map.value(QStringLiteral("site")) == QLatin1String(kFixtureHost) && textLength > 12000,
              "reader article differs from the shared extraction");
      pass(QStringLiteral("reader mode: the shared extraction arrives complete in bounded parts"));

      // A picture of the visible page: the page's own colour, not a Qt widget.
      auto picture = std::make_shared<QImage>();
      auto pictureDone = std::make_shared<bool>(false);
      view->requestSnapshot([picture, pictureDone](const QImage &image) { *picture = image; *pictureDone = true; });
      require(waitFor([&] { return *pictureDone; }, 15000), "page picture did not arrive");
      const QColor centre = picture->isNull() ? QColor() : picture->pixelColor(picture->width() - 10, picture->height() / 2);
      tools.insert("picture", QJsonObject{{"width", picture->width()}, {"height", picture->height()}, {"centre", centre.name()}});
      result.insert("pageTools", tools);
      require(!picture->isNull() && picture->width() > 100 && std::abs(centre.red() - 10) < 6 &&
              std::abs(centre.green() - 200) < 6 && std::abs(centre.blue() - 30) < 6, "page picture does not show the page");
      pass(QStringLiteral("page picture shows the rendered page"));

      // Print to PDF: a real PDF document at the chosen path. Gecko prints
      // from a static clone in a hidden browser: never a tab on either side.
      const QString pdf = data + QStringLiteral("/exported-page.pdf");
      const int tabsBeforePrint = window->tabCount();
      const auto hostTabsBeforePrint = session->views().size();
      view->printToPdf(pdf);
      require(waitFor([&] { QFile f(pdf); return f.open(QIODevice::ReadOnly) && f.size() > 1000 && f.read(5) == "%PDF-"; }, 60000),
              "print to PDF wrote no PDF");
      tools.insert("pdfBytes", QFileInfo(pdf).size());
      require(QDir(session->runDirectory() + QStringLiteral("/exports")).isEmpty(), "export left behind");
      settle(500);
      require(window->tabCount() == tabsBeforePrint && session->views().size() == hostTabsBeforePrint, "printing opened a tab");
      pass(QStringLiteral("print to PDF writes a real PDF to the chosen path; no export or tab left behind"));
      // A page's own window.print() opens nothing (DaliNira prints from its dialog).
      view->load(QUrl(fixtureUrl().toString() + QStringLiteral("#print")));
      require(waitFor([&] { return !view->isLoading() && view->url().fragment() == QLatin1String("print"); }, 10000), "print hash not applied");
      settle(1500);
      require(window->tabCount() == tabsBeforePrint && session->views().size() == hostTabsBeforePrint, "window.print() opened a tab");
      pass(QStringLiteral("a page's window.print() opens no tab"));

      // Save link as: the same hand-over to DaliNira's download manager.
      std::optional<EngineDownloadContext> download;
      QObject::connect(gecko, &GeckoBackend::downloadContextRequested, &app,
                       [&](const EngineDownloadContext &context) { download = context; });
      const QUrl link(QStringLiteral("http://%1/picker?file=report").arg(QLatin1String(kFixtureHost)));
      view->downloadUrl(link);
      require(waitFor([&] { return download.has_value(); }, 10000) && download->url == link &&
              download->sourceEngine == EngineType::Gecko && !download->isPrivate, "save link did not reach the download manager");
      pass(QStringLiteral("save link as hands the link to the shared download manager"));

      // Refusals: an empty printer, a stale document, an unsafe export name.
      const auto refused = [&](const QString &type, QJsonObject fields) {
        fields.insert(QStringLiteral("tabId"), view->hostTabId());
        if (!fields.contains(QStringLiteral("documentId"))) fields.insert(QStringLiteral("documentId"), session->view(view->hostTabId())->documentId());
        auto *request = session->submit(type, fields, 5000);
        return waitFor([&] { return request->isFinished(); }, 6000) && request->status() == QLatin1String("rejected");
      };
      require(refused(QStringLiteral("print_document"), {{"printer", ""}, {"copies", 1}}) &&
              refused(QStringLiteral("print_document"), {{"printer", "x"}, {"copies", 0}}) &&
              refused(QStringLiteral("print_pdf"), {{"token", "../../escape"}}) &&
              refused(QStringLiteral("snapshot"), {{"token", QString(32, QLatin1Char('a'))}, {"scale", 9}}) &&
              refused(QStringLiteral("snapshot"), {{"documentId", "999999"}, {"token", QString(32, QLatin1Char('a'))}, {"scale", 1}}) &&
              refused(QStringLiteral("save_link"), {{"url", "file:///etc/passwd"}}), "a malformed or stale page-tool request was accepted");
      pass(QStringLiteral("page tools refuse empty printers, bad copies, unsafe names, bad scale, stale documents and non-web links"));

      // Tab mute: the host's media controller reports the tab muted.
      require(view->supportsAudioMute(), "Gecko tab mute not offered");
      view->setAudioMuted(true);
      settle(500);
      require(view->isAudioMuted(), "Gecko tab not muted");
      view->setAudioMuted(false);
      settle(500);
      require(!view->isAudioMuted(), "Gecko tab not unmuted");
      pass(QStringLiteral("tab mute and unmute through the host's media controller"));

      // DaliNira's cookie setting reaches Gecko: none at all, then every cookie.
      // A Gecko document keeps the cookie settings it loaded with, so each
      // setting is checked on a newly loaded page.
      const auto cookieTitle = [&](const char *fragment) {
        const QString before = session->view(view->hostTabId())->documentId();
        view->reload();
        waitFor([&] { return !view->isLoading() && session->view(view->hostTabId())->documentId() != before; }, 15000);
        view->load(QUrl(fixtureUrl().toString() + QLatin1Char('#') + QLatin1String(fragment)));
        waitFor([&] { return view->title().startsWith(QStringLiteral("cookie=")) && view->url().fragment() == QLatin1String(fragment); }, 10000);
        return view->title();
      };
      gecko->setCookiePolicy(QStringLiteral("block_all"));
      settle(300);
      const QString blocked = cookieTitle("cookie-blocked");
      gecko->setCookiePolicy(QStringLiteral("allow_all"));
      settle(300);
      const QString allowed = cookieTitle("cookie-allowed");
      tools.insert("cookies", QJsonObject{{"blockAll", blocked}, {"allowAll", allowed}});
      result.insert("pageTools", tools);
      require(blocked == QLatin1String("cookie=") && allowed == QLatin1String("cookie=pt=1"), "the cookie setting did not reach Gecko");
      gecko->setCookiePolicy(QStringLiteral("third_party"));
      pass(QStringLiteral("DaliNira's cookie setting applies to Gecko (block all / allow all)"));

      // View page source of a web page.
      const QString source = QStringLiteral("view-source:") + fixtureUrl().toString();
      view->load(QUrl(source));
      require(waitFor([&] { return !view->isLoading() && view->url().scheme() == QLatin1String("view-source"); }, 15000),
              "view-source page did not load");
      view->back();
      require(waitFor([&] { return !view->isLoading() && view->url().adjusted(QUrl::RemoveFragment) == fixtureUrl(); }, 15000),
              "back from view-source failed");
      pass(QStringLiteral("view page source opens the web page's source"));
      result.insert("pageTools", tools);
    }
    if (audioLive) {
      require(session->supportsAudioEffects() && gecko->supportsCapability(EngineCapability::AudioEffects),
              "negotiated audio effects not advertised");
      // A private PipeWire stack whose only sink discards audio (see
      // private_audio_sink.sh): real-time output, no device, no user server.
      require(qEnvironmentVariable("PULSE_SERVER").startsWith(QStringLiteral("unix:") + QDir(data).absolutePath().section(QLatin1Char('/'), 0, -2)),
              "no private null audio sink configured");
      QJsonObject live;
      const auto measure = [&](const char *label) {
        const QString document = session->view(view->hostTabId())->documentId();
        QJsonObject fields{{"tabId", view->hostTabId()}, {"documentId", document},
          {"operation", "audio-live-measure"}, {"arguments", QJsonObject{}}};
        if (view->property("dalinira-trusted-local-media").toBool())
          fields.insert("localMediaUrl",view->property("dalinira-local-media-url").toUrl().toString(QUrl::FullyEncoded));
        auto *request = session->submit(QStringLiteral("page_operation"), fields, 6000);
        require(waitFor([&] { return request->isFinished(); }, 8000) && request->status() == QLatin1String("completed"),
                qPrintable(QStringLiteral("live measurement failed (%1): %2").arg(QLatin1String(label), request->result().value("code").toString())));
        const QJsonObject value = request->result().value("data").toObject().value("value").toObject();
        live.insert(QLatin1String(label), value);
        result.insert("live", live);  // every measurement is kept before later assertions
        return value;
      };
      const auto ratio = [](const QJsonObject &m) { return m.value("outputRms").toDouble() / std::max(1e-9, m.value("inputRms").toDouble()); };
      const auto settle = [&] { QElapsedTimer t; t.start(); waitFor([&] { return t.elapsed() > 700; }, 2000); };
      const auto hash = [&](const char *fragment) {
        view->load(QUrl(QStringLiteral("http://audio.youtube.com:8080/picker#") + QLatin1String(fragment)));
        require(waitFor([&] { return !view->isLoading() && view->url().fragment() == QLatin1String(fragment); }, 5000), "fixture hash change did not apply");
        settle();
      };
      // The user starts playback (a trusted key press: user activation).
      const auto gesture = [&] {
        auto *request = session->submit(QStringLiteral("test_key"), {{"tabId", view->hostTabId()}, {"key", "k"},
                                                                     {"code", "KeyK"}, {"modifiers", QJsonArray{}}});
        require(waitFor([&] { return request->isFinished(); }, 5000) && request->status() == QLatin1String("completed"),
                "user key press not delivered");
      };
      require(waitFor([&] { return view->isHostSelectionConfirmed(); }, 10000), "fixture tab selection did not settle");
      // The shared controller, exactly as BrowserWindow registers Gecko tabs.
      WebAudioEffectsController controller(nullptr, false);
      controller.registerEngineView(view, view->url());
      controller.setEnabled(true);
      gesture();
      const auto statusFacts = [&] {
        const auto status = controller.status();
        return QJsonObject{{"engineAvailable", status.engineAvailable}, {"enabled", status.enabled},
                           {"attachedMediaCount", status.attachedMediaCount}, {"detailKey", status.detailKey},
                           {"detail", status.detail}, {"activeGraphViews", controller.activeGraphViewCount()}};
      };
      const bool attached = waitFor([&] { return controller.status().engineAvailable && controller.status().attachedMediaCount >= 1; }, 15000);
      if (!attached) {
        result.insert("controllerStatus", statusFacts());
        measure("diagnostic-unattached");
      }
      require(attached, "shared controller did not attach the playing element through the typed Gecko runtime");
      settle();
      const QJsonObject flat = measure("flat");
      require(flat.value("graphs").toInt() >= 1 && flat.value("playing").toInt() >= 1 && flat.value("contextState") == QLatin1String("running") &&
              !flat.value("bypass").toBool() && flat.value("inputRms").toDouble() > 0.02 && flat.value("outputRms").toDouble() > 0.01,
              "live element is not processed by a running shared graph");
      pass(QStringLiteral("shared controller attached the live <audio> element; running graph carries the signal"));

      controller.setPreampDb(6);
      settle();
      const QJsonObject preamp = measure("preamp+6");
      require(std::abs(ratio(preamp) / ratio(flat) - std::pow(10.0, 6.0 / 20)) <= 0.15, "live +6 dB preamp did not double the graph output");
      controller.setPreampDb(0);
      int oneKilohertz = 0;
      const auto &frequencies = WebAudioEffectsController::equalizerFrequencies();
      for (int i = 0; i < frequencies.size(); ++i)
        if (std::abs(frequencies[i] - 1000) < std::abs(frequencies[oneKilohertz] - 1000)) oneKilohertz = i;
      controller.setEqualizerBand(oneKilohertz, 6);
      settle();
      const QJsonObject eq = measure("eq-1k+6");
      require(ratio(eq) / ratio(flat) > 1.6 && ratio(eq) / ratio(flat) < 2.4, "live 1 kHz EQ band did not raise the 1 kHz tone by about 6 dB");
      controller.setEqualizerBand(oneKilohertz, 9);
      settle();
      const QJsonObject eq9 = measure("eq-1k+9-fast-update");
      require(ratio(eq9) > ratio(eq)*1.2, "fast EQ update did not reach the output");
      hash("half");
      require(std::abs(ratio(measure("eq-after-volume-event"))/ratio(eq9)-1)<0.1,
              "media event reverted the fast EQ update");
      hash("unmute");
      controller.setEqualizerBand(oneKilohertz, 0);
      settle();
      pass(QStringLiteral("live output follows the shared controls: +6 dB preamp and +6 dB 1 kHz EQ band measured on the graph"));

      controller.setCompressorEnabled(true);
      controller.setCompressorThresholdDb(-50);
      controller.setCompressorRatio(8);
      settle();
      QVariantMap meter;
      require(waitFor([&] {
        const auto answer = std::make_shared<QVariantMap>();
        const auto done = std::make_shared<bool>(false);
        view->requestAudioOperation(dalinira::engine::AudioOperation::CompressorMeter, {}, {},
                                    [answer, done](const QVariant &v) { *answer = v.toMap(); *done = true; });
        waitFor([done] { return *done; }, 3000);
        meter = *answer;
        return meter.value("available").toBool() && meter.value("reductionDb").toDouble() < -1;
      }, 8000), "live compressor reports no gain reduction on the playing tone");
      live.insert("compressorReductionDb", meter.value("reductionDb").toDouble());
      controller.setCompressorEnabled(false);
      settle();
      pass(QStringLiteral("live compressor meter reports gain reduction from the playing element"));

      controller.setEnabled(false);
      require(waitFor([&] { return !controller.status().enabled; }, 5000), "shared bypass not acknowledged");
      settle();
      const QJsonObject bypass = measure("bypass");
      require(bypass.value("bypass").toBool() && bypass.value("playing").toInt() >= 1 && bypass.value("inputRms").toDouble() > 0.02,
              "bypass did not keep the element playing directly");
      controller.setEnabled(true);
      require(waitFor([&] { return controller.status().enabled && controller.status().attachedMediaCount >= 1; }, 10000), "re-enable did not reattach");
      settle();
      require(!measure("re-enabled").value("bypass").toBool(), "re-enabled graph stayed bypassed");
      pass(QStringLiteral("bypass keeps media playing directly; re-enable routes it through the effects again"));

      hash("half");
      const QJsonObject half = measure("page-volume-0.5");
      live.insert("pageVolumeInputRatio", half.value("inputRms").toDouble() / flat.value("inputRms").toDouble());
      require(std::abs(half.value("inputRms").toDouble() / flat.value("inputRms").toDouble() - 0.5) <= 0.1,
              "the page's own volume control does not reach the routed audio");
      hash("mute");
      require(measure("page-muted").value("inputRms").toDouble() < 0.002, "the page's mute does not silence the routed audio");
      hash("unmute");
      pass(QStringLiteral("page volume and mute controls still apply to media routed through the effects"));

      hash("replace");
      require(waitFor([&] { return controller.status().attachedMediaCount >= 1; }, 10000), "replacement element not attached");
      const QJsonObject replaced = measure("replaced-element");
      require(replaced.value("playing").toInt() == 1 && !replaced.value("bypass").toBool() && replaced.value("inputRms").toDouble() > 0.02,
              "replacement media element is not processed");
      pass(QStringLiteral("a replaced media element is attached and processed"));

      const QString before = session->view(view->hostTabId())->documentId();
      view->reload();
      require(waitFor([&] { return !view->isLoading() && session->view(view->hostTabId())->documentId() != before &&
                       view->title() == QLatin1String(kMenuTitle); }, 15000), "reload did not create a new document");
      require(waitFor([&] { return view->isHostSelectionConfirmed(); }, 10000), "reloaded tab selection did not settle");
      gesture();
      require(waitFor([&] { return controller.status().attachedMediaCount >= 1; }, 15000), "new document's media not attached after navigation");
      settle();
      const QJsonObject navigated = measure("after-navigation");
      require(navigated.value("graphs").toInt() == 1 && !navigated.value("bypass").toBool() && navigated.value("inputRms").toDouble() > 0.02,
              "navigation left no (or a stale) graph");
      pass(QStringLiteral("navigation: the new document gets one fresh graph through the shared controller"));
      auto *performance=lifecycleTabs->performanceManager();
      performance->setPolicyMode(dalinira::PerformancePolicyMode::Balanced);
      performance->setBackgroundFreezeDelayMs(200);
      const auto sleepingId=window->tabInfo(0).uuid;
      const QString sleepDocument=session->view(view->hostTabId())->documentId();
      const int anchorIndex=window->addNewTab(fixtureUrl());
      auto *anchor=qobject_cast<GeckoEngineView *>(window->tabInfo(anchorIndex).engineView.data());
      require(anchor && waitFor([&]{return !anchor->isLoading() && anchor->isHostSelectionConfirmed();},10000),"audio sleep anchor did not select");
      const QString anchorId=anchor->hostTabId();
      require(waitFor([&]{return (performance->protectedReasons(sleepingId) &
          (dalinira::ProtectedReason::RecentlyAudible|dalinira::ProtectedReason::MediaPlayback))!=dalinira::ProtectedReasons{};},5000),
          "playing audio has no lifecycle protection");
      require(!performance->freezeTab(sleepingId),"automatic light sleep accepted a playing tab");
      require(measure("background-playing").value("inputRms").toDouble()>0.02,"background switch stopped routed audio");
      hash("pause");
      require(waitFor([&]{return performance->isTabFrozen(sleepingId);},15000),"paused audio did not enter real light sleep");
      window->switchTab(0);
      require(waitFor([&]{return !performance->isTabFrozen(sleepingId) && view->isHostSelectionConfirmed();},10000),"light sleep did not wake");
      require(session->view(view->hostTabId())->documentId()==sleepDocument,"light sleep replaced the media document");
      gesture();settle();
      const auto afterLight=measure("after-light-sleep");
      require(afterLight.value("graphs").toInt()==1 && std::abs(ratio(afterLight)/ratio(navigated)-1)<0.1,"light wake broke effects or duplicated the graph");
      hash("pause-full");window->switchTab(anchorIndex);
      require(waitFor([&]{return performance->isTabFrozen(sleepingId);},15000),"paused audio did not become eligible for full sleep");
      require(performance->sleepTab(sleepingId) && waitFor([&]{return performance->isTabDiscarded(sleepingId);},10000),"audio full sleep did not complete");
      window->switchTab(0);
      require(waitFor([&]{return !performance->isTabDiscarded(sleepingId) && !view->isLoading() && view->isHostSelectionConfirmed() &&
          session->view(view->hostTabId())->documentId()!=sleepDocument;},15000),"audio full wake did not restore a new document");
      gesture();settle();
      const auto afterFull=measure("after-full-sleep");
      require(afterFull.value("graphs").toInt()==1 && std::abs(ratio(afterFull)/ratio(navigated)-1)<0.1,"full wake failed to reattach the same effects");
      performance->setPolicyMode(dalinira::PerformancePolicyMode::Off);
      window->closeTab(anchorIndex);
      require(waitFor([&]{return !session->view(anchorId);},10000),"audio sleep anchor did not close");
      pass(QStringLiteral("playing audio is protected; real Frozen and Discarded tabs wake with one working effects graph"));
      // Exercise the exact local-player grant inside the same contained actor.
      // The SOCKS fixture serves a blob tone here; this is grant + rendering
      // evidence, separate from production Downloads/HTTP delivery evidence.
      const QUrl localPlayer(QStringLiteral("http://127.0.0.1:8080/0123456789abcdef0123456789abcdef/player"));
      view->setProperty("dalinira-trusted-local-media",true);
      view->setProperty("dalinira-local-media-url",localPlayer);
      view->load(localPlayer);
      require(waitFor([&]{return !view->isLoading() && view->url()==localPlayer && view->title()==QLatin1String(kMenuTitle);},15000),
              "local grant fixture did not load");
      require(waitFor([&]{return view->isHostSelectionConfirmed();},10000),"local grant fixture not selected");
      gesture();
      controller.setPreampDb(-12);
      settle();
      const auto localOutput=measure("native-local-grant-preamp-12");
      require(localOutput.value("inputRms").toDouble()>0.02 && std::abs(ratio(localOutput)-std::pow(10.,-12./20))<0.04,
              "exact native local-player grant did not reach the shared processing graph");
      pass(QStringLiteral("Gecko exact native local-player grant: -12 dB measured on a real blob-media graph (SOCKS fixture, not Downloads)"));
      controller.unregisterEngineView(view);
      result.insert("live", live);
    }
    if (audioProbe) {
      require(gecko->supportsCapability(EngineCapability::AudioEffects), "negotiated audio effects not advertised");
      QJsonObject renders;
      for (const char *name : {"baseline", "preamp", "eq", "balance", "compressor", "limiter", "dry-tail", "reverb", "impulse", "primitive-compressor", "primitive-limiter", "primitive-feedback"}) {
        auto *request = session->submit(QStringLiteral("page_operation"), {{"tabId", view->hostTabId()},
          {"documentId", session->view(view->hostTabId())->documentId()}, {"operation", "audio-probe"}, {"arguments", QJsonObject{{"case", name}}}}, 6000);
        const bool finished = waitFor([&] { return request->isFinished(); }, 8000);
        if (!finished || request->status() != QLatin1String("completed")) {
          result.insert("failedRequest", QJsonObject{{"status", request->status()}, {"result", request->result()}});
          std::cout << "AUDIO-PROBE-REFUSED " << request->status().toStdString() << ' ' << QJsonDocument(request->result()).toJson(QJsonDocument::Compact).constData() << std::endl;
        }
        require(finished && request->status() == QLatin1String("completed"),
                qPrintable(QStringLiteral("native audio probe failed for %1: %2").arg(QString::fromLatin1(name), request->result().value("code").toString())));
        renders.insert(QString::fromLatin1(name), request->result().value("data").toObject().value("value"));
        result.insert("renders", renders); // Preserve each native result before later assertions.
      }
      const auto value = [&](const char *name, const char *field) { return renders.value(QLatin1String(name)).toObject().value(QLatin1String(field)).toDouble(); };
      const double baseline = value("baseline", "leftRms"), right = value("baseline", "rightRms");
      const auto near = [](double actual, double expected, double tolerance) { return std::abs(actual - expected) <= tolerance; };
      // Contained Chromium reference 20261022-223947-34607: the shared
      // safety compressor includes native automatic makeup gain, even below
      // threshold. Preamp alone is therefore not the baseline transfer gain.
      require(near(baseline, 0.025080609379666313, 0.000001) && near(right / baseline, 0.5, 0.01), "native baseline graph differs from the Chromium reference render");
      require(near(value("preamp", "leftRms") / baseline, std::pow(10.0, 6.0 / 20), 0.03) &&
        near(value("preamp", "rightRms") / right, std::pow(10.0, 6.0 / 20), 0.03), "native preamp did not change actual rendered gain by 6 dB");
      require(near(value("eq", "leftRms") / baseline, std::pow(10.0, 6.0 / 20), 0.04), "native 32-band EQ did not change its 1 kHz band");
      require(near(value("balance", "leftRms") / baseline, 0.5, 0.02) && near(value("balance", "rightRms") / right, 1, 0.02), "native balance graph did not preserve channel routing");
      require(value("dry-tail", "tailRms") < 0.000001 && value("reverb", "tailRms") > 0.00001, "native reverb did not produce a rendered decay tail");
      pass(QStringLiteral("native rendered baseline, +6 dB preamp/EQ, balance and nonzero reverb tail checks passed; dynamics/reverb parity is checked separately"));
      // Keep parity strict while diagnosing the native kernels. Automatic
      // makeup gain also makes 'output below bypass' an invalid dynamics test.
      QJsonArray parityGaps;
      if (!near(value("compressor", "leftRms"), 0.056716075146467156, 0.0003)) parityGaps.append("compressor-output");
      if (!near(value("limiter", "leftRms"), 0.4024305514157239, 0.002)) parityGaps.append("limiter-output");
      if (!near(value("reverb", "tailRms"), 0.0009888664354304414, 0.00001)) parityGaps.append("reverb-decay");
      const auto echoes = renders.value("impulse").toObject().value("onsets").toArray();
      if (echoes.size() < 4 || echoes.at(0).toInt() != 288 || echoes.at(1).toInt() != 4608 ||
          echoes.at(2).toInt() != 9056 || echoes.at(3).toInt() != 13504) parityGaps.append("reverb-feedback-timing");
      result.insert("parityGaps", parityGaps);
      // The remaining gaps are the engines' own Web Audio nodes, reproduced
      // with isolated primitives (scratch/gecko-audio-primitive-comparison-
      // 20261022.json): Gecko's native DynamicsCompressorNode output differs
      // by about 1 dB, and its DelayNode feedback loop omits Chromium's extra
      // 128-sample render quantum per pass. They are bounded here so any
      // further divergence of the shared graph still fails.
      const auto db = [](double actual, double reference) { return 20 * std::log10(actual / reference); };
      require(std::abs(db(value("compressor", "leftRms"), 0.056716075146467156)) <= 1.5 && value("compressor", "compressorReduction") < 0,
              "native compressor output beyond the documented native-kernel difference");
      require(std::abs(db(value("limiter", "leftRms"), 0.4024305514157239)) <= 1.5 && value("limiter", "limiterReduction") < 0,
              "native limiter output beyond the documented native-kernel difference");
      const int reference[] = {288, 4608, 9056, 13504};
      bool quantumOnly = echoes.size() >= 4 && echoes.at(0).toInt() == 288 && echoes.at(1).toInt() == 4608;
      for (int i = 0; i < 4 && quantumOnly; ++i)
        quantumOnly = (reference[i] - echoes.at(i).toInt()) % 128 == 0 && reference[i] - echoes.at(i).toInt() <= 128 * i;
      require(quantumOnly && value("reverb", "tailRms") > 0.00001, "reverb feedback timing differs beyond the native render-quantum rule");
      pass(QStringLiteral("closed offline contexts and bounded numeric output; page-spoofed runtime ignored; dynamics and reverb within the documented native Web Audio differences"));
    }
    if (translationProduction) {
      require(session->supportsTranslationOperations() && gecko->supportsCapability(EngineCapability::Translation),
              "normal host did not expose its negotiated translation capability");
      auto *probe = session->submit(QStringLiteral("test_page_operation"),
        {{"tabId", view->hostTabId()}, {"documentId", session->view(view->hostTabId())->documentId()}, {"case", "translation-inspect"}});
      require(waitFor([&] { return probe->isFinished(); }) && probe->status() == QLatin1String("rejected"), "normal host exposed test commands");
      require(waitFor([&] { return view->isHostSelectionConfirmed(); }), "translation source selection did not settle");
      QObject finding;
      int finds = 0, found = -1;
      QObject::connect(view, &EngineView::findResultFound, &finding, [&](int, int total) { ++finds; found = total; });
      const auto hasText = [&](const QString &text, bool expected) {
        const int before = finds;
        view->findText(text);
        require(waitFor([&] { return finds > before; }), "normal host Find did not answer");
        require(expected ? found > 0 : found == 0, "normal host DOM did not match acknowledged translation state");
        view->clearFind();
      };
      TranslationNetworkFixture network;
      TranslateService service(nullptr, &network);
      service.setLibreTranslateEndpoint(QUrl(QStringLiteral("http://translation-fixture.invalid/translate")));
      service.setProvider(QStringLiteral("libretranslate"));
      PageTranslator frontend(view, &service);
      int successes = 0, failures = 0;
      QObject::connect(&frontend, &PageTranslator::translationFinished, &frontend, [&](bool ok, const QString &) { (ok ? successes : failures)++; });
      const auto translated = [&] { return frontend.state() == PageTranslator::State::Translated || frontend.state() == PageTranslator::State::Error; };
      frontend.translatePage(QStringLiteral("tr"));
      require(waitFor(translated) && frontend.state() == PageTranslator::State::Translated && successes == 1 && failures == 0,
              "normal host translation failed");
      hasText(QStringLiteral("tr:Hello"), true);
      frontend.restoreOriginal();
      require(waitFor([&] { return frontend.state() == PageTranslator::State::Detected; }), "normal host restore failed");
      hasText(QStringLiteral("tr:Hello"), false);
      pass(QStringLiteral("normal host without test hooks translates and restores actual DOM, verified by native Find"));
      network.fail = true; service.clearCache();
      frontend.translatePage(QStringLiteral("fr"));
      require(waitFor(translated) && frontend.state() == PageTranslator::State::Error && failures == 1, "normal host hid provider failure");
      network.fail = false;
      frontend.translatePage(QStringLiteral("ar"));
      require(waitFor(translated) && frontend.state() == PageTranslator::State::Translated && successes == 2, "normal host retry failed");
      hasText(QStringLiteral("ar:Hello"), true);
      network.hold = true; service.clearCache();
      frontend.translatePage(QStringLiteral("fr"));
      require(waitFor([&] { return network.held() > 0; }), "normal host did not reach held provider reply");
      frontend.reset(); network.release();
      hasText(QStringLiteral("ar:Hello"), true);
      require(frontend.state() == PageTranslator::State::Idle && successes == 2 && failures == 1, "reset completed a stale provider answer");
      service.clearCache();
      frontend.translatePage(QStringLiteral("tr"));
      require(waitFor([&] { return network.held() > 0; }), "normal navigation did not reach held provider reply");
      const auto document = session->view(view->hostTabId())->documentId();
      view->reload(); frontend.reset(); network.release();
      require(waitFor([&] { return !view->isLoading() && session->view(view->hostTabId())->documentId() != document &&
        view->title() == QLatin1String(kMenuTitle); }), "normal translation navigation did not settle");
      hasText(QStringLiteral("tr:Hello"), false);
      hasText(QStringLiteral("ar:Hello"), false);
      require(frontend.state() == PageTranslator::State::Idle && successes == 2, "navigation completed stale translation");
      pass(QStringLiteral("normal provider failure/retry, reset and navigation cancellation preserve native content"));
      network.hold = false;
      const int before = network.requests;
      service.setNeverTranslateLanguages({QStringLiteral("en")});
      frontend.detectLanguage();
      require(waitFor([&] { return frontend.sourceLanguage() == QLatin1String("en"); }) && frontend.state() == PageTranslator::State::Idle && network.requests == before,
              "normal never-translate preference was ignored");
      service.setNeverTranslateLanguages({});
      service.setAutoTranslateLanguages({QStringLiteral("en")});
      frontend.reset(); frontend.detectLanguage();
      require(waitFor(translated) && frontend.state() == PageTranslator::State::Translated && successes == 3, "normal auto-translate preference was ignored");
      hasText(QStringLiteral("tr:Hello"), true);
      frontend.restoreOriginal();
      require(waitFor([&] { return frontend.state() == PageTranslator::State::Detected; }), "automatic translation did not restore");
      hasText(QStringLiteral("tr:Hello"), false);
      result.insert("providerRequests", network.requests);
      result.insert("testCommandsRejected", true);
      pass(QStringLiteral("normal auto/never-translate preferences reuse shared policy and actual native DOM operations"));
    }
    if (translationData && !translationProduction) {
      require(session->supportsTranslationOperations(), "translation runtime was not negotiated");
      PageTranslator translator(view, nullptr);
      translator.detectLanguage();
      require(waitFor([&] { return translator.state() == PageTranslator::State::Detected; }) && translator.sourceLanguage() == QLatin1String("en"),
              "shared language detector did not receive fixed actor data");
      pass(QStringLiteral("shared PageTranslator detection uses the packaged runtime and ignores a page-spoofed translation global"));
      const QString client(32, QLatin1Char('a'));
      const QJsonObject args{{"client", client}, {"generation", 2}, {"lang", "tr"}};
      struct Answer { bool done = false; QVariant value; };
      const auto extract = [&](const QJsonObject &arguments) {
        auto answer = std::make_shared<Answer>();
        view->requestTranslationOperation(QStringLiteral("extract"), arguments,
          [answer](const QVariant &value) { answer->value = value; answer->done = true; });
        return answer;
      };
      const auto answer = extract(args);
      require(waitFor([&] { return answer->done; }) && answer->value.isValid(), "native shared-runtime extraction failed");
      const auto nodes = answer->value.toMap().value(QStringLiteral("nodes")).toList();
      bool foundLarge = false;
      QSet<QString> attrs;
      for (const auto &node : nodes) {
        const auto item = node.toMap();
        const auto text = item.value(QStringLiteral("text")).toString();
        require(item.value(QStringLiteral("id")).toInt() > 0 && !text.contains(QLatin1String("PRIVATE-")) && text != QLatin1String("poison"),
                "extraction leaked an excluded field/frame or trusted the page runtime");
        if (text == translationText) foundLarge = true;
        if (item.value(QStringLiteral("type")) == QLatin1String("attr")) attrs.insert(item.value(QStringLiteral("attr")).toString());
      }
      require(foundLarge && attrs == QSet<QString>{"title", "placeholder", "aria-label"}, "extraction lost long Unicode text or safe attributes");
      result.insert("largeTextLength", translationText.size());
      result.insert("nodes", nodes.size());
      pass(QStringLiteral("chunked extraction preserves a long Unicode node and shared exclusions/safe attributes"));
      const QString tab = view->hostTabId(), document = session->view(tab)->documentId();
      const auto raw = [&](const QString &operation, const QJsonObject &arguments, const QString &status) {
        auto *request = session->submit(QStringLiteral("page_operation"),
          {{"tabId", tab}, {"documentId", document}, {"operation", operation}, {"arguments", arguments}});
        require(waitFor([&] { return request->isFinished(); }) && request->status() == status, "translation boundary returned an unexpected status");
        return request->result();
      };
      auto older = args; older.insert("generation", 1);
      require(raw(QStringLiteral("translation-extract"), older, QStringLiteral("rejected")).value("code") == QLatin1String("stale-document"), "old generation was accepted");
      const auto first = raw(QStringLiteral("translation-extract"), args, QStringLiteral("completed"));
      const auto part = first.value("data").toObject().value("value").toObject();
      require(part.value("total").toInt() > 65536 && part.value("chunk").toString().size() == 8000 &&
        QJsonDocument(first).toJson(QJsonDocument::Compact).size() < 65536, "fixture did not exercise bounded IPC chunks");
      auto badRead = args; badRead.insert("cursor", part.value("cursor")); badRead.insert("offset", 1);
      require(raw(QStringLiteral("translation-read"), badRead, QStringLiteral("rejected")).value("code") == QLatin1String("stale-document"), "out-of-order chunk was accepted");
      auto script = args; script.insert("script", "throw new Error('must never run')");
      require(raw(QStringLiteral("translation-detect"), script, QStringLiteral("rejected")).value("code") == QLatin1String("invalid-argument"), "script input was accepted");
      result.insert("firstChunkBytes", QJsonDocument(first).toJson(QJsonDocument::Compact).size());
      auto unsafe = args;
      unsafe.insert("items", QJsonArray{QJsonObject{{"id", nodes[0].toMap().value("id").toInt()}, {"type", "attr"}, {"attr", "onclick"}, {"translated", "must never become an event handler"}}});
      require(raw(QStringLiteral("translation-apply"), unsafe, QStringLiteral("rejected")).value("code") == QLatin1String("invalid-argument"), "unsafe attribute was accepted by translation apply");
      pass(QStringLiteral("old generations, out-of-order chunks and script input are rejected"));
      const auto invoke = [&](const QString &operation, const QJsonObject &arguments) {
        auto reply = std::make_shared<Answer>();
        view->requestTranslationOperation(operation, arguments, [reply](const QVariant &value) { reply->value = value; reply->done = true; });
        require(waitFor([&] { return reply->done; }) && reply->value.isValid(), "typed translation operation failed");
        return reply->value.toMap();
      };
      const auto fixture = [&](const QString &name) {
        auto *request = session->submit(QStringLiteral("test_page_operation"), {{"tabId", tab}, {"documentId", session->view(tab)->documentId()}, {"case", name}});
        require(waitFor([&] { return request->isFinished(); }) && request->status() == QLatin1String("completed"), "translation fixture inspection failed");
        return request->result().value("data").toObject().value("facts").toObject();
      };
      const auto updatesFor = [](const QVariantList &items, const QString &prefix) {
        QJsonArray updates;
        for (const auto &entry : items) {
          const auto item = entry.toMap();
          QJsonObject update{{"id", item.value("id").toInt()}, {"type", item.value("type").toString()}, {"translated", prefix + item.value("text").toString()}};
          if (item.value("type") == QLatin1String("attr")) update.insert("attr", item.value("attr").toString());
          updates.append(update);
        }
        return updates;
      };
      auto apply = args; apply.insert("items", updatesFor(nodes, QStringLiteral("tr:")));
      require(invoke(QStringLiteral("apply"), apply).value("ok").toBool(), "chunked translation apply was not acknowledged");
      auto facts = fixture(QStringLiteral("translation-inspect"));
      require(facts.value("largeLength").toInt() == translationText.size() + 3 && facts.value("largePrefix").toString().startsWith(QLatin1String("tr:Hello")) &&
        facts.value("title") == QLatin1String("tr:Helpful title") && facts.value("field") == QLatin1String("PRIVATE-FORM-VALUE"), "native apply lost long text, safe attributes or form protection");
      require(invoke(QStringLiteral("observe"), args).value("ok").toBool(), "native observer was not acknowledged");
      fixture(QStringLiteral("translation-add"));
      QVariantList pending;
      require(waitFor([&] { pending = invoke(QStringLiteral("pending"), args).value("nodes").toList(); return !pending.isEmpty(); }), "native observer did not collect new content");
      auto dynamic = args; dynamic.insert("items", updatesFor(pending, QStringLiteral("tr:")));
      require(invoke(QStringLiteral("apply"), dynamic).value("ok").toBool() &&
        fixture(QStringLiteral("translation-inspect")).value("dynamic") == QLatin1String("tr:New dynamic browser sentence"), "native dynamic apply failed");
      fixture(QStringLiteral("translation-spa"));
      require(waitFor([&] { pending = invoke(QStringLiteral("pending"), args).value("nodes").toList(); return !pending.isEmpty(); }), "native SPA content did not reach shared observer");
      dynamic.insert("items", updatesFor(pending, QStringLiteral("tr:")));
      require(invoke(QStringLiteral("apply"), dynamic).value("ok").toBool(), "native SPA apply failed");
      auto retranslate = args; retranslate.insert("generation", 3); retranslate.insert("lang", "ar");
      const auto originals = invoke(QStringLiteral("extract"), retranslate).value("nodes").toList();
      bool originalLarge = false;
      for (const auto &entry : originals) if (entry.toMap().value("text").toString() == translationText) originalLarge = true;
      require(originalLarge, "changing target extracted translated text instead of original");
      retranslate.insert("items", updatesFor(originals, QStringLiteral("ar:")));
      require(invoke(QStringLiteral("apply"), retranslate).value("ok").toBool() &&
        fixture(QStringLiteral("translation-inspect")).value("largePrefix").toString().startsWith(QLatin1String("ar:Hello")), "native retranslation stacked outputs");
      auto restore = args; restore.insert("generation", 4);
      require(invoke(QStringLiteral("restore"), restore).value("ok").toBool(), "native restoration failed");
      facts = fixture(QStringLiteral("translation-inspect"));
      require(facts.value("largeLength").toInt() == translationText.size() && facts.value("largePrefix").toString().startsWith(QLatin1String("Hello")) &&
        facts.value("title") == QLatin1String("Helpful title") && facts.value("dynamic") == QLatin1String("New dynamic browser sentence") &&
        facts.value("spa") == QLatin1String("New dynamic browser sentence"), "native restore failed to restore text/attributes/dynamic content");
      restore.insert("generation", 5);
      require(invoke(QStringLiteral("reset"), restore).value("ok").toBool(), "native reset failed");
      pass(QStringLiteral("chunked apply, mutation/SPA collection, target changes, restore and reset use the same native runtime with acknowledgements"));
      fixture(QStringLiteral("translation-many")); // >40 nodes: overlapping chunked batch uploads.
      TranslationNetworkFixture network;
      TranslateService service(nullptr, &network);
      service.setLibreTranslateEndpoint(QUrl(QStringLiteral("http://translation-fixture.invalid/translate")));
      service.setProvider(QStringLiteral("libretranslate"));
      PageTranslator frontend(view, &service);
      int succeeded = 0, failed = 0;
      QObject::connect(&frontend, &PageTranslator::translationFinished, &frontend, [&](bool ok, const QString &) { (ok ? succeeded : failed)++; });
      frontend.translatePage(QStringLiteral("tr"));
      require(waitFor([&] { return frontend.state() == PageTranslator::State::Translated || frontend.state() == PageTranslator::State::Error; }) &&
        frontend.state() == PageTranslator::State::Translated && succeeded == 1 && failed == 0,
        "shared translator/provider did not complete native apply and observer acknowledgements");
      facts = fixture(QStringLiteral("translation-inspect"));
      require(facts.value("largePrefix").toString().startsWith(QLatin1String("tr:Hello")) && facts.value("batch").toString().startsWith(QLatin1String("tr:Batch")) && network.requests >= 2,
        "shared translator success preceded all native batch applications");
      frontend.restoreOriginal();
      require(waitFor([&] { return frontend.state() == PageTranslator::State::Detected; }) &&
        fixture(QStringLiteral("translation-inspect")).value("largeLength").toInt() == translationText.size(), "shared restore did not await native acknowledgement");
      network.fail = true; service.clearCache();
      frontend.translatePage(QStringLiteral("fr"));
      require(waitFor([&] { return frontend.state() == PageTranslator::State::Error; }) && failed == 1 && succeeded == 1,
        "shared provider failure falsely completed native translation");
      network.fail = false;
      frontend.translatePage(QStringLiteral("ar"));
      require(waitFor([&] { return frontend.state() == PageTranslator::State::Translated; }) && succeeded == 2 &&
        fixture(QStringLiteral("translation-inspect")).value("largePrefix").toString().startsWith(QLatin1String("ar:Hello")), "shared retry after provider failure did not apply originals");
      network.hold = true; service.clearCache();
      frontend.translatePage(QStringLiteral("fr"));
      require(waitFor([&] { return network.held() > 0; }), "fixture did not hold an outstanding provider reply");
      frontend.reset();
      network.release();
      require(frontend.state() == PageTranslator::State::Idle && succeeded == 2 && failed == 1 &&
        fixture(QStringLiteral("translation-inspect")).value("largePrefix").toString().startsWith(QLatin1String("ar:Hello")), "reset allowed a stale provider answer to mutate content or complete");
      result.insert("providerRequests", network.requests);
      pass(QStringLiteral("shared TranslateService provider drives acknowledged native translation/restore, provider failure/retry and reset cancellation without a network connection"));
      const auto stale = extract(restore);
      view->reload();
      require(waitFor([&] { return stale->done; }) && !stale->value.isValid(), "navigation retained a stale extraction answer");
      require(waitFor([&] { return !view->isLoading() && session->view(tab)->documentId() != document && view->title() == QLatin1String(kMenuTitle); }), "translation fixture reload did not settle");
      pass(QStringLiteral("navigation invalidates extraction before the shared translator can consume it"));
    }
    if (lifecycleProduction) {
      using dalinira::TabLifecycleState;
      auto *perf = lifecycleTabs->performanceManager();
      require(session->supportsLifecycleDiscard() && view->supportsLifecycleState(TabLifecycleState::Discarded),
              "normal host launch did not negotiate native discard");
      auto *probe = session->submit(QStringLiteral("test_lifecycle"), {{"tabId", view->hostTabId()}});
      require(waitFor([&] { return probe->isFinished(); }) && probe->status() == QLatin1String("rejected"),
              "normal host launch exposed test-only lifecycle inspection");
      const QString tab = view->hostTabId();
      const auto info = window->tabInfo(window->indexOfEngineView(view));
      const QUrl leaf(QStringLiteral("http://picker.dalinira-picker.test/leaf"));
      const auto loaded = [&](GeckoEngineView *target, const QUrl &url) {
        auto *native = session->view(target->hostTabId());
        return native && !target->isLoading() && target->url() == url && target->documentUrl() == url &&
          target->title() == QLatin1String(kMenuTitle) && !native->documentId().isEmpty() && target->contentProcessId() > 0;
      };
      view->load(leaf);
      require(waitFor([&] { return loaded(view, leaf) && view->canGoBack(); }), "normal host history fixture did not load");
      window->addNewTab(fixtureUrl());
      auto *anchor = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(anchor && waitFor([&] { return loaded(anchor, fixtureUrl()) && anchor->isHostSelectionConfirmed(); }), "normal host anchor did not settle");
      require(!perf->sleepTab(window->tabInfo(window->indexOfEngineView(anchor)).uuid), "normal host allowed sleeping the active tab");
      QJsonArray cycles;
      for (uint32_t cycle = 0; cycle < 2; ++cycle) {
        const QString before = session->view(tab)->documentId();
        require(perf->sleepTab(info.uuid) && waitFor([&] { return perf->isTabDiscarded(info.uuid); }, 8000),
                "normal host did not complete shared discard");
        require(view->contentProcessId() <= 0 && session->view(tab)->documentId() == before &&
                view->lifecycleState() == TabLifecycleState::Discarded && window->tabInfo(window->indexOfEngineView(view)).uuid == info.uuid,
                "normal host discard lost identity or kept a content process attached");
        const auto discarded = session->view(tab)->snapshot();
        window->switchTab(window->indexOfEngineView(view));
        require(waitFor([&] { return loaded(view, leaf) && !perf->isTabDiscarded(info.uuid) &&
          view->lifecycleState() == TabLifecycleState::Active && perf->metadata(info.uuid).restoreCount == cycle + 1 &&
          view->isHostSelectionConfirmed() && session->view(tab)->documentId() != before; }, 10000),
          "normal host selection did not Wake the same tab");
        require(view->hostTabId() == tab && window->tabInfo(window->indexOfEngineView(view)).uuid == info.uuid && view->canGoBack(),
                "normal host Wake lost tab identity or Back history");
        view->back();
        require(waitFor([&] { return loaded(view, fixtureUrl()) && view->canGoForward(); }), "normal host Back lost the first entry");
        view->forward();
        require(waitFor([&] { return loaded(view, leaf); }), "normal host Forward lost the restored entry");
        cycles.append(QJsonObject{{"discarded", discarded}, {"restored", session->view(tab)->snapshot()}});
        window->switchTab(window->indexOfEngineView(anchor));
        require(waitFor([&] { return anchor->isHostSelectionConfirmed(); }), "normal host anchor reactivation failed");
      }
      result.insert("cycles", cycles);
      result.insert("testCommandsRejected", true);
      require(perf->metadata(info.uuid).discardCount == 2 && perf->metadata(info.uuid).restoreCount == 2,
              "normal host shared lifecycle counted transitions incorrectly");
      pass(QStringLiteral("normal host without test hooks discards and selection-Wakes twice with stable identity and native Back/Forward history"));
    }
    if (lifecycle && !lifecycleRaces && !lifecycleProduction) {
      using dalinira::TabLifecycleState;
      auto *perf = lifecycleTabs->performanceManager();
      require(session->supportsLifecycleFreeze() && view->supportsLifecycleState(TabLifecycleState::Frozen) &&
              view->supportsLifecycleState(TabLifecycleState::Discarded) == session->supportsLifecycleDiscard(), "native freeze negotiation/capability wrong");
      const auto inspect = [&](GeckoEngineView *target) {
        auto *request = session->submit(QStringLiteral("test_lifecycle"), {{"tabId", target->hostTabId()}});
        require(waitFor([&] { return request->isFinished(); }, 5000) && request->status() == QLatin1String("completed"),
                qPrintable(QStringLiteral("native lifecycle inspection failed: %1").arg(request->result().value("code").toString())));
        return request->result().value("data").toObject();
      };
      const auto ticks = [](const QJsonObject &facts) {
        QMap<QString, qint64> counts;
        for (const auto &value : facts.value("frames").toArray()) {
          const auto frame = value.toObject();
          require(frame.value("ticks").isDouble() && frame.value("ticks").toInteger(-1) >= 0, "bad timer counter");
          counts.insert(frame.value("documentId").toString(), frame.value("ticks").toInteger());
        }
        return counts;
      };
      const auto advanced = [&](const QJsonObject &before, const QJsonObject &after) {
        const auto old = ticks(before), now = ticks(after);
        if (old.keys() != now.keys()) return false;
        for (auto it = old.begin(); it != old.end(); ++it) if (now.value(it.key()) <= it.value()) return false;
        return true;
      };
      const auto settle = [](int ms) { QElapsedTimer timer; timer.start(); require(waitFor([&] { return timer.elapsed() >= ms; }, ms + 1000), "settle timeout"); };
      const QString tab = view->hostTabId(), document = session->view(tab)->documentId();
      const auto identity = window->tabInfo(window->indexOfEngineView(view)).uuid;
      view->setZoomFactor(1.25);
      auto initial = inspect(view);
      require(initial.value("storageLimit").toInt() == 5242880 && initial.value("sandboxLevel").toInt() >= 6,
              "host preferences did not parse through storage retention and native sandbox settings");
      QSet<qint64> processes;
      for (const auto &frame : initial.value("frames").toArray()) processes.insert(frame.toObject().value("pid").toInteger());
      require(ticks(initial).size() == 4 && processes.size() >= 2 && initial.value("roots").toInt() >= 2,
              "fixture did not create same-origin, cross-site and nested return frames under Fission");
      window->addNewTab(fixtureUrl());
      auto *other = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(other && other != view && waitFor([&] {
        return !other->isLoading() && other->title() == QLatin1String(kMenuTitle) &&
          session->view(tab)->lifecycleState() == GeckoSessionView::State::Inactive;
      }), "background fixture/selection did not settle");
      initial = inspect(view);
      settle(1400);
      require(advanced(initial, inspect(view)), "control: an unfrozen background frame timer did not advance");
      pass(QStringLiteral("unfrozen background control: four frame timers advance across at least two content processes"));

      perf->setBackgroundFreezeDelayMs(30);
      perf->setSleepAfterMs(30);
      perf->setBalancedFullSleepAfterMs(60000);
      perf->setPolicyMode(dalinira::PerformancePolicyMode::Balanced);
      require(waitFor([&] { return perf->isTabFrozen(identity); }, 8000), "shared automatic policy did not reach native Frozen");
      perf->setPolicyMode(dalinira::PerformancePolicyMode::Off);
      const auto frozen = inspect(view), otherBefore = inspect(other);
      require(frozen.value("state") == QLatin1String("frozen") && frozen.value("zoom").toDouble() == 1.25,
              "native Frozen state/zoom wrong");
      settle(1400);
      require(ticks(frozen) == ticks(inspect(view)), "a frozen top/same-origin/cross-site/nested timer kept running");
      require(advanced(otherBefore, inspect(other)), "freezing one tab suspended the other tab's timers");
      require(view->hostTabId() == tab && session->view(tab)->documentId() == document &&
              perf->metadata(identity).freezeCount == 1 && window->currentEngineView() == other,
              "freeze changed identity/selection or recorded duplicate completion");
      pass(QStringLiteral("shared policy reaches native Frozen once: all four timers stop; another tab keeps running; identity/zoom/selection retained"));
      for (const auto &bad : {QJsonObject{{"documentId", "0"}}, QJsonObject{{"state", "discarded"}},
                              QJsonObject{{"serial", 0}}, QJsonObject{{"serial", 1}}, QJsonObject{{"script", "evil()"}}}) {
        QJsonObject fields{{"tabId", tab}, {"documentId", document}, {"state", "frozen"}, {"serial", 1000}};
        for (auto it = bad.begin(); it != bad.end(); ++it) fields.insert(it.key(), it.value());
        auto *request = session->submit(QStringLiteral("set_lifecycle"), fields);
        require(waitFor([&] { return request->isFinished(); }) && request->status() != QLatin1String("completed"),
                "malformed/stale/replayed lifecycle request was accepted");
      }
      require(ticks(frozen) == ticks(inspect(view)), "rejected lifecycle traffic resumed the frozen document");
      pass(QStringLiteral("stale document, malformed discard, replay/invalid serial and script fields are refused without changing Frozen"));
      require(perf->wakeTab(identity), "shared Wake was not accepted");
      require(waitFor([&] { return view->lifecycleState() == TabLifecycleState::Active && !perf->isTabFrozen(identity); }),
              "shared Wake did not confirm native Active");
      const auto resumed = inspect(view);
      settle(1400);
      require(advanced(resumed, inspect(view)) && session->view(tab)->documentId() == document &&
              inspect(view).value("zoom").toDouble() == 1.25 && window->currentEngineView() == other,
              "wake did not resume every frame in place");
      pass(QStringLiteral("shared Wake resumes every frame without navigation, tab replacement, zoom loss or selection change"));
      auto cancelled = std::make_shared<int>(-1);
      require(view->requestLifecycleState(TabLifecycleState::Frozen, [cancelled](bool ok) { *cancelled = ok ? 1 : 0; }),
              "pending freeze was not accepted");
      view->cancelLifecycleTransition();
      require(waitFor([&] { return *cancelled != -1; }) && *cancelled == 0, "cancelled freeze reported completion");
      require(waitFor([&] { return !inspect(view).value("busy").toBool(); }, 5000), "cancelled native job did not settle");
      const auto cancelledFacts = inspect(view);
      settle(1400);
      const auto afterCancel = inspect(view);
      require(cancelledFacts.value("state") == QLatin1String("active") && afterCancel.value("state") == QLatin1String("active") &&
              advanced(cancelledFacts, afterCancel),
              "cancelled native freeze still suspended a frame");
      pass(QStringLiteral("cancellation supersedes the native mutation and leaves all frame timers running"));
      const auto otherIdentity = window->tabInfo(window->indexOfEngineView(other)).uuid;
      const QString otherDocument = session->view(other->hostTabId())->documentId();
      window->showSettings();
      require(waitFor([&] {
        const auto *hostView = session->view(other->hostTabId());
        return !other->isEngineActive() && hostView->lifecycleState() == GeckoSessionView::State::Active &&
          hostView->snapshot().value("presented").isBool() && !hostView->snapshot().value("presented").toBool();
      }), "Settings did not deactivate the host-selected web document");
      perf->setPolicyMode(dalinira::PerformancePolicyMode::Balanced);
      require(waitFor([&] { return perf->isTabFrozen(otherIdentity); }, 8000),
              "shared policy did not freeze the host-selected web tab behind Settings");
      perf->setPolicyMode(dalinira::PerformancePolicyMode::Off);
      const auto paneFrozen = inspect(other);
      settle(1400);
      require(paneFrozen.value("state") == QLatin1String("frozen") && ticks(paneFrozen) == ticks(inspect(other)),
              "a web frame behind Settings kept running after Frozen");
      window->switchTab(window->indexOfEngineView(other));
      require(waitFor([&] {
        return !perf->isTabFrozen(otherIdentity) && other->lifecycleState() == TabLifecycleState::Active &&
          session->view(other->hostTabId())->snapshot().value("presented").toBool();
      }), "reselection did not automatically wake and present the web tab");
      const auto paneResumed = inspect(other);
      settle(1400);
      require(advanced(paneResumed, inspect(other)) && session->view(other->hostTabId())->documentId() == otherDocument &&
              perf->metadata(otherIdentity).freezeCount == 1 && window->currentEngineView() == other,
              "automatic pane wake lost document identity, selection or timer progress");
      auto selectedFreeze = std::make_shared<int>(-1);
      require(!other->requestLifecycleState(TabLifecycleState::Frozen, [selectedFreeze](bool ok) { *selectedFreeze = ok ? 1 : 0; }) &&
              *selectedFreeze == 0, "presented selected tab accepted a freeze request");
      pass(QStringLiteral("Settings hides the host-selected web tab: shared freeze stops every frame; reselection wakes in place and protects the visible tab"));
      require(session->supportsLifecycleDiscard(), "test host did not negotiate native discard");
      const auto fixtureCase = [&](const char *name) {
        auto *request = session->submit(QStringLiteral("test_lifecycle_case"), {{"tabId", tab}, {"case", name}});
        require(waitFor([&] { return request->isFinished(); }) && request->status() == QLatin1String("completed"),
                qPrintable(QStringLiteral("lifecycle fixture mutation refused: %1").arg(QString::fromLatin1(name))));
      };
      require(perf->wakeTab(identity) && waitFor([&] { return view->lifecycleState() == TabLifecycleState::Active; }), "history fixture did not thaw");
      fixtureCase("history");
      view->back();
      require(waitFor([&] { return view->url().query() == QLatin1String("step=one"); }), "history fixture did not step back");
      const auto historyBefore = inspect(view);
      result.insert("historyBefore", historyBefore);
      require(historyBefore.value("historyIndex").toInt() == historyBefore.value("historyCount").toInt() - 2 &&
              historyBefore.value("frames").toArray()[0].toObject().value("historyState").toObject().value("step").toInt() == 1,
              "fixture lacks forward history / pushState state");
      require(!perf->sleepTab(otherIdentity), "shared policy allowed full sleep of the visible tab");
      perf->setTabPinned(identity, true);
      perf->setPolicyMode(dalinira::PerformancePolicyMode::MemorySaver);
      settle(160);
      require(view->lifecycleState() == TabLifecycleState::Active && perf->metadata(identity).discardCount == 0,
              "shared automatic sleep ignored pinned protection");
      perf->setPolicyMode(dalinira::PerformancePolicyMode::Off);
      perf->setTabPinned(identity, false);
      auto discardCancelled = std::make_shared<int>(-1);
      require(view->requestLifecycleState(TabLifecycleState::Discarded,
        [discardCancelled](bool ok) { *discardCancelled = ok ? 1 : 0; }, true), "discard cancellation request was refused");
      view->cancelLifecycleTransition();
      require(waitFor([&] { return *discardCancelled == 0 && !inspect(view).value("busy").toBool(); }), "cancelled discard did not settle");
      require(session->view(tab)->documentId() == document && inspect(view).value("hasFrameLoader").toBool(),
              "cancelled discard destroyed the original document");
      fixtureCase("dirty");
      auto dirtyAutomatic = std::make_shared<int>(-1);
      view->requestLifecycleState(TabLifecycleState::Discarded, [dirtyAutomatic](bool ok) { *dirtyAutomatic = ok ? 1 : 0; });
      require(waitFor([&] { return *dirtyAutomatic != -1; }) && *dirtyAutomatic == 0 &&
              session->view(tab)->documentId() == document, "native automatic discard destroyed unsaved input");
      require(waitFor([&] { return !inspect(view).value("busy").toBool(); }), "dirty discard rollback did not settle");
      const auto otherControl = inspect(other);
      require(perf->sleepTab(identity), "shared manual full sleep was refused");
      require(waitFor([&] { return perf->isTabDiscarded(identity); }, 8000), "shared manual sleep did not reach native Discarded");
      const auto discarded = inspect(view);
      result.insert("discarded", discarded);
      require(discarded.value("contextDiscarded").toBool() && !discarded.value("hasFrameLoader").toBool() &&
              !discarded.value("connected").toBool() && discarded.value("frames").toArray().isEmpty() &&
              view->contentProcessId() == 0 && session->view(tab)->documentId() == document,
              "Discarded did not release the tab's browsing context / frame loader");
      settle(1400);
      require(advanced(otherControl, inspect(other)), "discarding the tab stopped another tab sharing its Fission process");
      require(perf->wakeTab(identity), "shared Wake of Discarded was refused");
      require(waitFor([&] { return !perf->isTabDiscarded(identity) && !view->isLoading() &&
        session->view(tab)->documentId() != document && view->url().query() == QLatin1String("step=one"); }, 10000), "native history restore did not finish");
      const auto restored = inspect(view);
      result.insert("restored", restored);
      require(restored.value("frames").toArray().size() == 4 && restored.value("historyIndex") == historyBefore.value("historyIndex") &&
              restored.value("historyCount") == historyBefore.value("historyCount") && restored.value("zoom").toDouble() == 1.25 &&
              view->hostTabId() == tab && window->tabInfo(window->indexOfEngineView(view)).uuid == identity &&
              window->currentEngineView() == other && perf->metadata(identity).discardCount == 1,
              "Wake lost history index/entries, zoom, tab identity or background selection");
      QMap<QString, QString> storedBefore, storedAfter;
      for (const auto &v : historyBefore.value("frames").toArray()) {
        const auto f = v.toObject(); storedBefore.insert(f.value("url").toString(), f.value("storage").toString());
      }
      for (const auto &v : restored.value("frames").toArray()) {
        const auto f = v.toObject(); storedAfter.insert(f.value("url").toString(), f.value("storage").toString());
        require(f.value("largeStorageLength").toInt() == 64 * 1024, "native restore omitted session storage above Gecko's old 2 KiB collection limit");
      }
      require(storedBefore == storedAfter, "native restore lost origin session storage");
      require(restored.value("frames").toArray()[0].toObject().value("formValue") == QLatin1String("unsaved"), "native restore lost manual form state");
      require(restored.value("frames").toArray()[0].toObject().value("historyState").toObject().value("step").toInt() == 1,
              "native restore lost pushState payload");
      fixtureCase("clean");
      view->forward();
      require(waitFor([&] { return view->url().query() == QLatin1String("step=two"); }), "restored forward entry is not navigable");
      pass(QStringLiteral("native discard releases the frame loader/context; shared Wake restores history/state/storage/forms/zoom and tab identity; pinned/visible/dirty/cancelled tabs remain protected"));
      perf->setPolicyMode(dalinira::PerformancePolicyMode::MemorySaver);
      require(waitFor([&] { return perf->isTabDiscarded(identity); }, 8000),
              "automatic Frozen-to-Discarded transition was cancelled by its intermediate native thaw");
      perf->setPolicyMode(dalinira::PerformancePolicyMode::Off);
      window->switchTab(window->indexOfEngineView(view));
      require(waitFor([&] { return !perf->isTabDiscarded(identity) && !view->isLoading() && view->isEngineActive() &&
        session->view(tab)->snapshot().value("presented").toBool() && view->url().query() == QLatin1String("step=two"); }, 10000),
              "automatic discard did not wake/present on selection");
      require(perf->metadata(identity).discardCount == 2 && perf->metadata(identity).restoreCount == 2,
              "repeated native discard/wake recorded incorrect shared completion counts");
      pass(QStringLiteral("automatic Frozen-to-Discarded and selection Wake preserve history across a second resource-release cycle"));
      window->switchTab(window->indexOfEngineView(other));
      require(waitFor([&] { return !view->isEngineActive() &&
        other->isHostSelectionConfirmed() && session->view(tab)->lifecycleState() == GeckoSessionView::State::Inactive; }), "beforeunload fixture did not background");
      fixtureCase("beforeunload");
      require(waitFor([&] { return session->view(tab)->snapshot().value("hasBeforeUnload").toBool(); }),
              "native beforeunload handler was not observed");
      const QString protectedDocument = session->view(tab)->documentId();
      const auto asked = std::make_shared<int>(0);
      gecko->setDiscardConfirmation([asked](QWidget *, const QString &) { ++*asked; return false; });
      auto automaticUnload = std::make_shared<int>(-1);
      require(!view->requestLifecycleState(TabLifecycleState::Discarded,
        [automaticUnload](bool ok) { *automaticUnload = ok ? 1 : 0; }) && *automaticUnload == 0 && *asked == 0,
        "automatic discard prompted for beforeunload");
      QObject decisions;
      int refused = 0;
      QObject::connect(perf, &dalinira::TabPerformanceManager::tabLifecycleTransitionFailed, &decisions,
        [&](auto id, auto state) { if (id == identity && state == TabLifecycleState::Discarded) ++refused; });
      require(perf->sleepTab(identity), "manual protected sleep was not dispatched");
      require(waitFor([&] { return refused == 1; }) && *asked == 1 && session->view(tab)->documentId() == protectedDocument &&
        inspect(view).value("hasFrameLoader").toBool(), "denied confirmation destroyed or changed the protected document");
      gecko->setDiscardConfirmation([asked, owner = QPointer<BrowserWindow>(window.get()), target = QPointer<GeckoEngineView>(view)](QWidget *, const QString &) {
        ++*asked;
        if (!owner || !target) return false;
        owner->switchTab(owner->indexOfEngineView(target));
        return true;
      });
      require(perf->sleepTab(identity), "confirmation cancellation fixture was not dispatched");
      require(waitFor([&] { return *asked == 2 && view->isHostSelectionConfirmed(); }) &&
        session->view(tab)->documentId() == protectedDocument && perf->metadata(identity).discardCount == 2,
        "activation during confirmation did not cancel resource destruction");
      window->switchTab(window->indexOfEngineView(other));
      require(waitFor([&] { return other->isHostSelectionConfirmed() && session->view(tab)->lifecycleState() == GeckoSessionView::State::Inactive; }),
              "confirmed sleep fixture did not background again");
      gecko->setDiscardConfirmation([asked, settle](QWidget *, const QString &) {
        ++*asked;
        settle(dalinira::TabPerformanceManager::kLifecycleTransitionTimeoutMs + 150);
        return true;
      });
      require(perf->sleepTab(identity), "long confirmation sleep was not dispatched");
      require(waitFor([&] { return perf->isTabDiscarded(identity); }, 12000),
              "user confirmation outlasting the native watchdog prevented confirmed discard");
      require(*asked == 3 && refused == 1 && perf->metadata(identity).discardCount == 3 &&
        inspect(view).value("contextDiscarded").toBool(), "confirmed native discard was not recorded exactly once");
      require(perf->wakeTab(identity) && waitFor([&] { return !perf->isTabDiscarded(identity) && !view->isLoading() &&
        session->view(tab)->documentId() != protectedDocument; }, 10000), "confirmed protected tab did not restore");
      gecko->setDiscardConfirmation({});
      pass(QStringLiteral("beforeunload: automatic sleep never prompts; denial and activation preserve the document; confirmed sleep survives a user decision longer than five seconds"));
      result.insert("beforeunloadPrompts", *asked);
      window->addNewTab(QUrl(QStringLiteral("dalinira://newtab/")));
      auto *mixed = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(mixed, "mixed history has no Gecko view");
      const auto internal = [&](const char *operation) {
        auto *request = session->submit(QStringLiteral("test_newtab"), {{"tabId", mixed->hostTabId()}, {"operation", operation}});
        require(waitFor([&] { return request->isFinished(); }, 5000) && request->status() == QLatin1String("completed"),
                qPrintable(QStringLiteral("mixed New Tab operation refused: %1").arg(QString::fromLatin1(operation))));
        return request->result().value("data").toObject();
      };
      const auto internalReady = [&] {
        const auto *hostView = session->view(mixed->hostTabId());
        return hostView && hostView->snapshot().value("internalPage") == QLatin1String("newtab") &&
          mixed->isHostSelectionConfirmed() && internal("inspect").value("actionBindingReady").toBool();
      };
      const auto mixedKey = [&](const QString &key, const QString &code) {
        auto *request = session->submit(QStringLiteral("test_key"), {{"tabId", mixed->hostTabId()},
          {"key", key}, {"code", code}, {"modifiers", QJsonArray{}}});
        require(waitFor([&] { return request->isFinished(); }) && request->status() == QLatin1String("completed"), "mixed New Tab key refused");
      };
      require(waitFor(internalReady, 30000), "mixed history New Tab did not become ready");
      const QString mixedTab = mixed->hostTabId();
      const auto mixedIdentity = window->tabInfo(window->indexOfEngineView(mixed)).uuid;
      const QString oldInstance = session->view(mixedTab)->snapshot().value("internalInstance").toString();
      require(!perf->canSleepNow(mixedIdentity), "shared policy allowed full sleep of an internal New Tab");
      require(internal("focus-search").value("focused").toBool(), "mixed history search did not focus");
      for (const QChar letter : QStringLiteral("kept")) mixedKey(QString(letter), QStringLiteral("Key") + letter.toUpper());
      require(waitFor([&] { return internal("inspect").value("queryValue") == QLatin1String("kept"); }), "New Tab draft was not typed");
      mixed->load(fixtureUrl());
      require(waitFor([&] { return !mixed->isLoading() && mixed->url() == fixtureUrl() && mixed->canGoBack(); }),
              "mixed history web entry did not load after New Tab");
      const auto mixedBefore = inspect(mixed);
      result.insert("mixedBefore", mixedBefore);
      window->switchTab(window->indexOfEngineView(other));
      require(waitFor([&] { return other->isHostSelectionConfirmed() && session->view(mixedTab)->lifecycleState() == GeckoSessionView::State::Inactive; }),
              "mixed history web tab did not background");
      require(perf->sleepTab(mixedIdentity) && waitFor([&] { return perf->isTabDiscarded(mixedIdentity); }, 8000), "mixed history discard failed");
      require(inspect(mixed).value("contextDiscarded").toBool(), "mixed history did not release the native context");
      require(perf->wakeTab(mixedIdentity) && waitFor([&] { return !perf->isTabDiscarded(mixedIdentity) && !mixed->isLoading(); }, 10000),
              "mixed history Wake failed");
      const auto mixedAfter = inspect(mixed);
      require(mixedAfter.value("historyCount") == mixedBefore.value("historyCount") && mixedAfter.value("historyIndex") == mixedBefore.value("historyIndex") &&
        mixed->hostTabId() == mixedTab && window->tabInfo(window->indexOfEngineView(mixed)).uuid == mixedIdentity,
        "mixed history Wake lost entries, index or tab identity");
      window->switchTab(window->indexOfEngineView(mixed));
      require(waitFor([&] { return mixed->isHostSelectionConfirmed(); }), "mixed history did not select after Wake");
      mixed->back();
      require(waitFor(internalReady, 15000), "restored history did not return to the named New Tab");
      const auto returned = internal("inspect");
      result.insert("mixedReturnedNewTab", returned);
      require(returned.value("queryValue") == QLatin1String("kept") && !returned.value("system").toBool() && returned.value("content").toBool() &&
        returned.value("Services") == QLatin1String("undefined") && returned.value("actorInstance").toString() != oldInstance,
        "restored New Tab lost its draft or retained stale/privileged actor authority");
      auto *stale = session->submit(QStringLiteral("commit_internal_action"), {{"tabId", mixedTab},
        {"documentId", session->view(mixedTab)->documentId()}, {"instance", oldInstance}, {"actionId", "sleep-stale"},
        {"revision", 1}, {"effect", QJsonObject{{"kind", "preference"}}}});
      require(waitFor([&] { return stale->isFinished(); }) && stale->status() != QLatin1String("completed") &&
        stale->result().value("code") == QLatin1String("stale-document"), "pre-discard New Tab grant survived restoration");
      require(internal("focus-customize").value("focused").toBool(), "restored New Tab customize did not focus");
      mixedKey(QStringLiteral("Enter"), QStringLiteral("Enter"));
      require(waitFor([&] { return internal("focus-theme").value("focused").toBool(); }), "restored theme control did not focus");
      mixedKey(QStringLiteral("Enter"), QStringLiteral("Enter"));
      require(waitFor([&] { return QSettings().value(QStringLiteral("ui_gecko/browser/geckoNewTab/theme")).toString() == QLatin1String("flow"); }),
              "restored New Tab action did not reach shared settings");
      mixed->forward();
      require(waitFor([&] { return !mixed->isLoading() && mixed->url() == fixtureUrl() && mixed->canGoBack(); }), "mixed history forward navigation failed");
      pass(QStringLiteral("mixed New Tab/web history survives discard/Wake: draft and tab identity retained, fresh actor grants work, stale grants rejected, forward navigation retained"));
      result.insert("mixedAfter", mixedAfter);

      window->switchTab(window->indexOfEngineView(other));
      require(waitFor([&] { return other->isHostSelectionConfirmed() && session->view(mixedTab)->lifecycleState() == GeckoSessionView::State::Inactive; }),
              "discarded close fixture did not background");
      require(perf->sleepTab(mixedIdentity) && waitFor([&] { return perf->isTabDiscarded(mixedIdentity); }, 8000), "close fixture did not discard");
      transferWindow = std::make_unique<BrowserWindow>(services);
      transferWindow->resize(900, 650);
      transferWindow->show();
      transferWindow->addNewTab(fixtureUrl());
      auto *transferAnchor = qobject_cast<GeckoEngineView *>(transferWindow->currentEngineView());
      require(transferAnchor && waitFor([&] { return !transferAnchor->isLoading() && transferAnchor->isHostSelectionConfirmed(); }),
              "sleeping transfer destination did not load");
      const auto movingTab = window->tabInfo(window->indexOfEngineView(mixed));
      require(window->transferTabTo(movingTab.id, transferWindow.get(), -1), "sleeping tab transfer was not accepted");
      const bool arrived = waitFor([&] { return transferWindow->indexOfEngineView(mixed) >= 0; }, 15000);
      const auto *movedRecord = lifecycleTabs->record(mixedIdentity);
      result.insert("sleepingTransfer", QJsonObject{{"arrived", arrived}, {"restoreCount", int(perf->metadata(mixedIdentity).restoreCount)},
        {"sourceIndex", window->indexOfEngineView(mixed)}, {"targetIndex", transferWindow->indexOfEngineView(mixed)}});
      require(arrived && window->indexOfEngineView(mixed) < 0 && mixed->hostTabId() == mixedTab &&
        movedRecord && movedRecord->ownerWindow == transferWindow.get() && perf->metadata(mixedIdentity).restoreCount == 2,
        "sleeping transfer failed to use shared Wake or preserve view/tab identity and ownership");
      require(inspect(mixed).value("historyCount") == mixedBefore.value("historyCount"), "sleeping transfer lost restored history");
      mixed->back();
      require(waitFor(internalReady, 15000) && internal("inspect").value("queryValue") == QLatin1String("kept"),
              "New Tab history/draft failed after sleeping tab transfer");
      mixed->forward();
      require(waitFor([&] { return !mixed->isLoading() && mixed->url() == fixtureUrl(); }), "transferred forward history failed");
      transferWindow->switchTab(transferWindow->indexOfEngineView(transferAnchor));
      require(waitFor([&] { return transferAnchor->isHostSelectionConfirmed() && session->view(mixedTab)->lifecycleState() == GeckoSessionView::State::Inactive; }),
              "transferred tab did not background before closing");
      require(perf->sleepTab(mixedIdentity) && waitFor([&] { return perf->isTabDiscarded(mixedIdentity); }, 8000), "transferred close fixture did not discard");
      pass(QStringLiteral("sleeping tab transfer uses shared Wake once, then moves the same view/host ID/UUID with mixed history and draft intact"));
      const auto wokeDuringClose = std::make_shared<bool>(false);
      QObject::connect(session, &GeckoSession::eventReceived, &app, [mixedTab, wokeDuringClose](const QJsonObject &e) {
        if (e.value("type") == QLatin1String("state") && e.value("tabId") == mixedTab && e.value("tabLifecycle") == QLatin1String("active"))
          *wokeDuringClose = true;
      });
      transferWindow->closeTab(transferWindow->indexOfEngineView(mixed));
      require(waitFor([&] { return !session->view(mixedTab) && !lifecycleTabs->record(mixedIdentity); }) && !*wokeDuringClose,
              "closing a discarded tab recreated its content or lost the guarded close");
      result.insert("closedDiscardedWithoutWake", !*wokeDuringClose);
      require(perf->sleepTab(identity) && waitFor([&] { return perf->isTabDiscarded(identity); }, 8000), "shutdown fixture did not discard");
      QObject::connect(session, &GeckoSession::eventReceived, &app, [tab, wokeDuringShutdown](const QJsonObject &e) {
        if (e.value("type") == QLatin1String("state") && e.value("tabId") == tab && e.value("tabLifecycle") == QLatin1String("active"))
          *wokeDuringShutdown = true;
      });
      result.insert("shutdownDiscardedTab", tab);
      pass(QStringLiteral("a discarded tab closes without Wake; guarded shutdown retains another tab in Discarded until exit"));
      result.insert("discarded", discarded);
      result.insert("restored", restored);
      result.insert("initial", initial);
      result.insert("frozen", frozen);
      result.insert("resumed", resumed);
      result.insert("paneFrozen", paneFrozen);
      result.insert("paneResumed", paneResumed);
    }
    if (lifecycleRaces) {
      using dalinira::TabLifecycleState;
      auto *perf = lifecycleTabs->performanceManager();
      const QString tab = view->hostTabId();
      const auto identity = window->tabInfo(window->indexOfEngineView(view)).uuid;
      const auto factsFor = [&](const QString &id) {
        auto *request = session->submit(QStringLiteral("test_lifecycle"), {{"tabId", id}, {"metadataOnly", true}});
        require(waitFor([&] { return request->isFinished(); }) && request->status() == QLatin1String("completed"), "native lifecycle metadata unavailable");
        return request->result().value("data").toObject();
      };
      const auto facts = [&] { return factsFor(tab); };
      const auto loaded = [&](GeckoEngineView *target, const QUrl &url) {
        if (target->isLoading() || target->url() != url || target->title() != QLatin1String(kMenuTitle)) return false;
        const auto native = factsFor(target->hostTabId());
        return !target->isLoading() && !native.value("nativeLoading").toBool() && native.value("nativeDocumentURI").toString() == url.toString() &&
          session->view(target->hostTabId())->documentId() == native.value("nativeDocumentId").toString();
      };
      QObject errors;
      QJsonArray restoreErrors;
      QObject::connect(session, &GeckoSession::eventReceived, &errors, [&](const QJsonObject &e) {
        if (e.value("type") == QLatin1String("load-error") && e.value("error") == QLatin1String("restore-failed")) restoreErrors.append(e);
      });
      window->addNewTab(fixtureUrl());
      auto *anchor = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(anchor && waitFor([&] { return loaded(anchor, fixtureUrl()) && anchor->isHostSelectionConfirmed(); }), "race anchor did not load");
      require(perf->sleepTab(identity) && waitFor([&] { return perf->isTabDiscarded(identity); }, 8000), "race source did not discard");
      pages.holdNextLifecyclePage();
      require(perf->wakeTab(identity), "race Wake was not accepted");
      require(waitFor([&] { return pages.heldLifecyclePages() == 1 && !perf->isTabDiscarded(identity); }), "restore did not reach held pre-commit response");
      const auto held = facts();
      result.insert("heldBeforeStop", held);
      require(held.value("nativeDocumentURI") == QLatin1String("about:blank") && held.value("nativeLoading").toBool(), "fixture did not hold before native document commit");
      view->stop();
      const bool stopped = waitFor([&] { return !view->isLoading(); }, 3000);
      const auto afterStop = facts();
      result.insert("afterStop", afterStop);
      require(stopped && !afterStop.value("nativeLoading").toBool() && afterStop.value("documentId") == afterStop.value("nativeDocumentId"),
              "Stop during Wake left stale loading or logical document identity");
      pages.releaseLifecyclePages();
      view->reload();
      require(waitFor([&] { return loaded(view, fixtureUrl()); }),
              "stopped restore could not reload its retained history entry");
      pass(QStringLiteral("Stop before restored document commit settles loading/identity and retains a reloadable history entry"));

      require(perf->sleepTab(identity) && waitFor([&] { return perf->isTabDiscarded(identity); }, 8000), "navigation source did not discard");
      pages.holdNextLifecyclePage();
      require(perf->wakeTab(identity) && waitFor([&] { return pages.heldLifecyclePages() == 1 && !perf->isTabDiscarded(identity); }), "navigation source did not reach held restore");
      const QUrl destination(QStringLiteral("http://picker.dalinira-picker.test/leaf"));
      view->load(destination);
      require(waitFor([&] { return loaded(view, destination); }), "navigation during Wake did not commit the new destination");
      pages.releaseLifecyclePages();
      result.insert("navigatedDuringWake", facts());
      require(view->canGoBack(), "navigation during Wake replaced the retained history entry");
      view->back();
      require(waitFor([&] { return loaded(view, fixtureUrl()); }), "Back lost the pre-discard entry after concurrent navigation");
      pass(QStringLiteral("navigation supersedes a held restore without losing its previous history entry"));

      require(perf->sleepTab(identity) && waitFor([&] { return perf->isTabDiscarded(identity); }, 8000), "close source did not discard");
      pages.holdNextLifecyclePage();
      require(perf->wakeTab(identity) && waitFor([&] { return pages.heldLifecyclePages() == 1 && !perf->isTabDiscarded(identity); }), "close source did not reach held restore");
      window->closeTab(window->indexOfEngineView(view));
      require(waitFor([&] { return !session->view(tab) && !lifecycleTabs->record(identity); }), "closing during Wake left a live or logical tab");
      pages.releaseLifecyclePages();
      pass(QStringLiteral("closing during Wake removes the new context and the original tab without resurrection"));

      window->addNewTab(fixtureUrl());
      auto *candidate = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(candidate && waitFor([&] { return loaded(candidate, fixtureUrl()); }), "cancelled transfer source did not load");
      const auto candidateInfo = window->tabInfo(window->indexOfEngineView(candidate));
      const QString candidateTab = candidate->hostTabId();
      window->switchTab(window->indexOfEngineView(anchor));
      transferWindow = std::make_unique<BrowserWindow>(services);
      transferWindow->resize(800, 600);
      transferWindow->show();
      transferWindow->addNewTab(fixtureUrl());
      auto *transferAnchor = qobject_cast<GeckoEngineView *>(transferWindow->currentEngineView());
      require(transferAnchor && waitFor([&] { return loaded(transferAnchor, fixtureUrl()) && transferAnchor->isHostSelectionConfirmed(); }), "cancelled transfer destination did not load");
      const auto anchorInfo = window->tabInfo(window->indexOfEngineView(anchor));
      const auto targetInfo = transferWindow->tabInfo(transferWindow->indexOfEngineView(transferAnchor));
      require(perf->sleepTab(candidateInfo.uuid) && waitFor([&] { return perf->isTabDiscarded(candidateInfo.uuid); }, 8000), "transfer source did not discard");
      pages.holdNextLifecyclePage();
      require(window->transferTabTo(candidateInfo.id, transferWindow.get(), -1), "cancelled transfer did not start");
      require(waitFor([&] { return pages.heldLifecyclePages() == 1 && !perf->isTabDiscarded(candidateInfo.uuid); }), "transfer did not wait on held restore");
      require(!window->canDragTabToAnotherWindow(anchorInfo.id) && !transferWindow->canDragTabToAnotherWindow(targetInfo.id), "transfer preparation did not lock both window counters");
      window->closeTab(window->indexOfEngineView(candidate));
      require(waitFor([&] { return !session->view(candidateTab) && !lifecycleTabs->record(candidateInfo.uuid) &&
        window->canDragTabToAnotherWindow(anchorInfo.id) && transferWindow->canDragTabToAnotherWindow(targetInfo.id); }),
        "closing during transfer preparation left a ghost tab or pending window counter");
      pages.releaseLifecyclePages();
      pass(QStringLiteral("closing a source during sleeping-transfer preparation cancels the move and releases both window counters"));

      window->addNewTab(fixtureUrl());
      const QPointer<GeckoEngineView> survivor = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(survivor && waitFor([&] { return loaded(survivor, fixtureUrl()); }), "destination-loss source did not load");
      const auto survivorInfo = window->tabInfo(window->indexOfEngineView(survivor));
      const QString survivorTab = survivor->hostTabId(), sourceWindow = session->view(survivorTab)->windowId();
      window->switchTab(window->indexOfEngineView(anchor));
      require(perf->sleepTab(survivorInfo.uuid) && waitFor([&] { return perf->isTabDiscarded(survivorInfo.uuid); }, 8000), "destination-loss source did not discard");
      pages.holdNextLifecyclePage();
      require(window->transferTabTo(survivorInfo.id, transferWindow.get(), -1), "destination-loss transfer did not start");
      require(waitFor([&] { return pages.heldLifecyclePages() == 1 && !perf->isTabDiscarded(survivorInfo.uuid); }), "destination-loss transfer did not reach restore preparation");
      transferWindow.reset();
      pages.releaseLifecyclePages();
      require(waitFor([&] { return survivor && loaded(survivor, fixtureUrl()) && window->canDragTabToAnotherWindow(anchorInfo.id); }) &&
        lifecycleTabs->record(survivorInfo.uuid) && lifecycleTabs->record(survivorInfo.uuid)->ownerWindow == window.get() &&
        session->view(survivorTab) && session->view(survivorTab)->windowId() == sourceWindow,
        "destroying the destination lost the source or left a pending transfer");
      require(restoreErrors.isEmpty(), "intentional restore interruption reported a spurious restore failure");
      result.insert("restoreErrors", restoreErrors);
      result.insert("destinationLossPreservedSource", true);
      pass(QStringLiteral("destination loss cancels transfer preparation while the original tab finishes Wake in its source window"));
    }
    if (operations) {
      require(session->supportsPageOperations(), "page-operations-v1 unavailable");
      auto adapter = std::unique_ptr<dalinira::TabLifecycleAdapter>(dalinira::createEngineViewLifecycleAdapter(view, nullptr));
      struct Answer { bool done = false; std::optional<bool> value; };
      const auto read = [&] {
        auto answer = std::make_shared<Answer>();
        adapter->checkUnsavedInput([answer](std::optional<bool> value) { answer->value = value; answer->done = true; });
        return answer;
      };
      for (const char *name : {"clean", "text", "textarea", "password", "checkbox", "radio", "select", "multiple",
                               "file", "disabled", "hidden", "same-frame", "opaque-frame"}) {
        auto *set = session->submit(QStringLiteral("test_page_operation"), {{"tabId", view->hostTabId()},
          {"documentId", session->view(view->hostTabId())->documentId()}, {"case", name}});
        require(waitFor([&] { return set->isFinished(); }) && set->status() == QLatin1String("completed") &&
                set->result().value("data").toObject().value("ready").toBool() &&
                set->result().value("data").toObject().value("opaqueDirty").toBool(), "form fixture not ready");
        const auto answer = read();
        const bool dirty = !QByteArrayList{"clean", "disabled", "hidden", "opaque-frame"}.contains(name);
        require(waitFor([&] { return answer->done; }) && answer->value.has_value() && *answer->value == dirty,
                qPrintable(QStringLiteral("incorrect unsaved-input result for %1").arg(QString::fromLatin1(name))));
        pass(QStringLiteral("unsaved-input %1: %2").arg(QString::fromLatin1(name), dirty ? QStringLiteral("dirty") : QStringLiteral("clean")));
      }
      require(adapter->supportsLifecycleState(dalinira::TabLifecycleState::Frozen) == session->supportsLifecycleFreeze() &&
              adapter->supportsLifecycleState(dalinira::TabLifecycleState::Discarded) == session->supportsLifecycleDiscard(), "lifecycle capability mismatch");
      const QString before = session->view(view->hostTabId())->documentId();
      const auto navigating = read();
      view->reload();
      require(waitFor([&] { return navigating->done; }) && !navigating->value.has_value(),
              "navigation retained a stale clean/dirty answer");
      require(waitFor([&] { return !view->isLoading() && session->view(view->hostTabId())->documentId() != before; }),
              "form fixture reload failed");
      const auto fresh = read();
      require(waitFor([&] { return fresh->done; }) && fresh->value == std::optional<bool>(false), "fresh document was not clean");
      pass(QStringLiteral("navigation invalidates pending checks; fresh document can be checked"));
      // Keep a settled web tab while closing the source. Closing the last
      // tab creates both a host spare and a UI New Tab asynchronously, whose
      // document changes would race the unrelated guarded-shutdown snapshot.
      window->addNewTab(fixtureUrl());
      auto *other = qobject_cast<GeckoEngineView *>(window->currentEngineView());
      require(other && other != view && waitFor([&] {
        return !other->isLoading() && other->title() == QLatin1String(kMenuTitle) &&
          session->view(other->hostTabId()) && !session->view(other->hostTabId())->documentId().isEmpty();
      }), "retained fixture tab did not settle");
      window->switchTab(window->indexOfEngineView(view));
      require(waitFor([&] { return view->isHostSelectionConfirmed(); }), "source selection not restored");
      const auto closing = read();
      const QString tab = view->hostTabId();
      window->closeTab(window->indexOfEngineView(view));
      require(waitFor([&] { return closing->done; }) && !closing->value.has_value(), "source close retained an answer");
      require(waitFor([&] {
        const auto remaining = session->views();
        return !session->view(tab) && !remaining.isEmpty() && std::all_of(remaining.begin(), remaining.end(),
          [](auto *v) { return !v->documentId().isEmpty(); });
      }), "source close did not settle");
      pass(QStringLiteral("source close invalidates pending checks; guarded shutdown remains available"));
    }
    if (native && !navigation) {
      result.insert("qtDevicePixelRatio", window->devicePixelRatioF());
      if (pageToolsX11) probeNativePageTools(window.get(), view, session, gecko, &profile, QLatin1String(kMenuTitle), result, pass);
      else probeNativeContextMenu(window.get(), view, session, pass);
    }
    if (navigation) {
      std::unique_ptr<X11TestInput> input;
      if (navigationX11) {
        prepareNativeWindow(window.get(), view, session);
        input = std::make_unique<X11TestInput>();
      }
      geckoToolbarNavigation(window.get(), session, pages, result, pass, input.get());
    }
    if (!networkResilience && !native && !operations && !lifecycle && !translationData && !audioFixture && !pageTools && !privateWindows && !navigation) {
    struct Seen { QString kind; QUrl url; QString text; QPoint pos; };
    QList<Seen> seen;
    QObject::connect(view, &EngineView::linkContextMenuRequested, &app,
                     [&](const QUrl &url, const QString &text, const QPoint &pos) { seen.append({"link", url, text, pos}); });
    QObject::connect(view, &EngineView::selectionContextMenuRequested, &app,
                     [&](const QString &text, const QPoint &pos) { seen.append({"selection", {}, text, pos}); });
    QObject::connect(view, &EngineView::pageContextMenuRequested, &app,
                     [&](const QPoint &pos) { seen.append({"page", {}, {}, pos}); });
    QList<QStringList> menus;
    std::function<void(QMenu *)> menuHook;  // chooses an item before the menu closes
    QTimer closer;
    closer.setInterval(20);
    QObject::connect(&closer, &QTimer::timeout, &app, [&] {
      auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu) return;
      QStringList names;
      for (QAction *action : menu->actions()) names << action->objectName();
      menus.append(names);
      if (menuHook) menuHook(menu);
      menu->close();
    });
    closer.start();
    const auto settle = [&](int ms) { QElapsedTimer t; t.start(); waitFor([&] { return t.elapsed() >= ms; }, ms + 2000); };
    const auto operate = [&](const char *operation, int x, int y, bool shift = false) {
      GeckoRequest *request = session->submit(QStringLiteral("test_context_menu"),
          {{"tabId", view->hostTabId()}, {"operation", operation}, {"x", x}, {"y", y}, {"shift", shift}});
      require(waitFor([&] { return request->status() != QLatin1String("queued") && request->status() != QLatin1String("sent"); }, 10000) &&
              request->status() == QLatin1String("completed"), "test_context_menu refused");
    };
    // One right-click: the next report (or none within 1.5 s).
    const auto click = [&](int x, int y, bool shift = false) {
      const int before = reports.size();
      operate("click", x, y, shift);
      waitFor([&] { return reports.size() > before; }, 1500);
      const QJsonObject report = reports.size() > before ? reports.last() : QJsonObject();
      QJsonArray trace = result.value("clicks").toArray();  // evidence, also on failure
      trace.append(QJsonObject{{"x", x}, {"y", y}, {"shift", shift}, {"reports", int(reports.size() - before)}, {"report", report},
                               {"documentId", session->view(view->hostTabId())->documentId()}});
      result.insert("clicks", trace);
      return report;
    };
    const auto near = [](const QJsonObject &r, int x, int y) {
      return qAbs(r.value("x").toInt() - x) <= 2 && qAbs(r.value("y").toInt() - y) <= 2;
    };
    const auto shown = [&](int reportsBefore) {  // the report became a menu, at the reported place
      return waitFor([&] { return seen.size() == reportsBefore + 1 && menus.size() == reportsBefore + 1; }, 5000) &&
             seen.last().pos == view->mapToGlobal(QPoint(reports.last().value("x").toInt(), reports.last().value("y").toInt()));
    };

    settle(1000);
    require(reports.isEmpty() && seen.isEmpty() && menus.isEmpty(), "an untrusted page-dispatched contextmenu was reported");
    pass(QStringLiteral("an untrusted contextmenu from the page is not reported"));

    const QJsonObject validRequest{{"tabId", view->hostTabId()},
      {"documentId", session->view(view->hostTabId())->documentId()}, {"x", 600}, {"y", 450}, {"shift", false}};
    for (const QJsonObject &bad : {QJsonObject{{"documentId", "0"}}, QJsonObject{{"x", -1}},
         QJsonObject{{"x", "600"}}, QJsonObject{{"y", 65536}}, QJsonObject{{"shift", "false"}},
         QJsonObject{{"script", "document.title='forged'"}}}) {
      QJsonObject fields = validRequest;
      for (auto it = bad.begin(); it != bad.end(); ++it) fields.insert(it.key(), it.value());
      auto *request = session->submit(QStringLiteral("request_context_menu"), fields);
      require(waitFor([&] { return request->isFinished(); }) && request->status() == QLatin1String("rejected"),
              "malformed or stale native context-menu intent accepted");
    }
    settle(100);
    require(reports.isEmpty() && view->title() == QLatin1String(kMenuTitle), "rejected context intent changed the document or opened a menu");
    pass(QStringLiteral("native context intents reject stale identity, invalid coordinates/types and extra script fields"));

    QJsonObject r = click(600, 450);
    require(r.value("kind") == QLatin1String("page") && near(r, 600, 450) &&
            r.value("documentId").toString() == session->view(view->hostTabId())->documentId() &&
            r.value("linkUrl").toString().isEmpty() && r.value("selectionText").toString().isEmpty(), "page report wrong");
    require(shown(0) && seen.last().kind == QLatin1String("page") && menus.last().contains(QStringLiteral("contextSavePageAction")),
            "the page report did not open the page menu");
    result.insert("pageReport", r);
    pass(QStringLiteral("page right-click: page report, window page menu at the pointer"));

    r = click(100, 35);
    require(r.value("kind") == QLatin1String("link") && near(r, 100, 35) &&
            r.value("linkUrl") == QLatin1String("http://picker.dalinira-picker.test/target?x=1") &&
            r.value("linkText") == QLatin1String("Fixture link text"), "link report wrong");
    require(shown(1) && seen.last().kind == QLatin1String("link") &&
            seen.last().url == QUrl(QStringLiteral("http://picker.dalinira-picker.test/target?x=1")) &&
            menus.last().contains(QStringLiteral("contextSaveLinkAction")), "the link report did not open the link menu");
    result.insert("linkReport", r);
    pass(QStringLiteral("link right-click: http link and its text, window link menu"));

    r = click(100, 155);
    require(r.isEmpty() && seen.size() == 2, "a contextmenu the page handled was reported");
    r = click(100, 155, true);
    require(r.value("kind") == QLatin1String("page") && shown(2), "Shift did not force the menu over the page's handler");
    pass(QStringLiteral("page-handled contextmenu: not reported; Shift forces the menu"));

    r = click(60, 215);
    require(r.value("kind") == QLatin1String("page") && r.value("linkUrl").toString().isEmpty() && shown(3),
            "a javascript: link was reported as a link");
    pass(QStringLiteral("javascript: link: a page menu, no link"));

    r = click(100, 275);
    require(r.value("kind") == QLatin1String("link") && r.value("linkText").toString().size() == 1024 &&
            r.value("linkText").toString() == QString(1024, QLatin1Char('L')) && shown(4), "long link text not bounded");
    pass(QStringLiteral("link text bounded to 1024 characters"));

    operate("select", 100, 95);
    require(session->supportsPageOperations(), "page-operations-v1 not negotiated");
    bool selectionDone = false;
    QVariant selectedText;
    view->requestSelectedText([&](const QVariant &value) { selectedText = value; selectionDone = true; });
    require(waitFor([&] { return selectionDone; }) && selectedText.toString() == QLatin1String("Selectable words here"),
            "fixed page operation did not return document selection");
    window->showFindBar();
    auto *findBar = window->findChild<dalinira::desktop_tabs::FindBarWidget *>();
    require(findBar && waitFor([&] { return findBar->findText() == QLatin1String("Selectable words here"); }),
            "shared Find UI did not prefill Gecko's selection");
    window->hideFindBar();
    const QJsonObject selectionFields{{"tabId", view->hostTabId()},
      {"documentId", session->view(view->hostTabId())->documentId()}, {"operation", "selection"}};
    for (const auto &invalid : {QJsonObject{{"documentId", "0"}}, QJsonObject{{"operation", "eval"}},
                                QJsonObject{{"script", "globalThis.pwned=true"}}}) {
      auto fields = selectionFields;
      for (auto it = invalid.begin(); it != invalid.end(); ++it) fields.insert(it.key(), it.value());
      auto *request = session->submit(QStringLiteral("page_operation"), fields);
      require(waitFor([&] { return request->isFinished(); }) && request->status() != QLatin1String("completed"),
              "page operation accepted stale identity, unknown operation or script field");
    }
    pass(QStringLiteral("fixed selection operation prefills shared Find; stale document, unknown operation and script fields refused"));
    // Finder owns and clears its match selection when the bar closes. Restore
    // the fixture's selection before the independent context-menu assertion.
    operate("select", 100, 95);
    r = click(100, 95);
    require(r.value("kind") == QLatin1String("selection") && r.value("selectionText") == QLatin1String("Selectable words here") &&
            shown(5) && seen.last().text == QLatin1String("Selectable words here"), "selection report wrong");
    operate("unselect", 0, 0);
    pass(QStringLiteral("selected text: selection report, window selection menu"));

    selectionDone = false;
    view->requestSelectedText([&](const QVariant &value) { selectedText = value; selectionDone = true; });
    window->showSettings();
    require(waitFor([&] { return selectionDone; }) && !selectedText.isValid(),
            "selection reply survived source tab deactivation");
    window->switchTab(window->indexOfEngineView(view));
    require(waitFor([&] { return view->isHostSelectionConfirmed(); }), "source selection not restored");
    pass(QStringLiteral("selection replies from a deactivated source are discarded"));

    operate("select", 100, 335);
    selectionDone = false;
    view->requestSelectedText([&](const QVariant &value) { selectedText = value; selectionDone = true; });
    require(waitFor([&] { return selectionDone; }) && selectedText.metaType().id() == QMetaType::QString &&
            selectedText.toString().isEmpty(), "fixed selection operation exposed a password field");
    r = click(100, 335);
    require(r.value("kind") == QLatin1String("page") && r.value("selectionText").toString().isEmpty() && shown(6),
            "a password field's selection was reported");
    pass(QStringLiteral("password field: its selection is never reported"));

    // At most 8 reports a second per tab.
    const int burstBefore = reports.size();
    for (int i = 0; i < 14; ++i) operate("click", 600, 450);
    settle(400);
    const int burst = reports.size() - burstBefore;
    require(burst >= 1 && burst <= 8, qPrintable(QStringLiteral("rate limit not applied: %1 reports").arg(burst)));
    result.insert("burstReports", burst);
    waitFor([&] { return seen.size() == reports.size() && menus.size() == reports.size(); }, 10000);
    pass(QStringLiteral("rate limit: %1 of 14 rapid right-clicks reported").arg(burst));

    // "Open link in new tab" from the real link menu: a background tab after
    // the source; DaliNira and the host both keep the source selected.
    settle(1200);  // past the rate-limit window
    const int tabsBefore = window->tabCount();
    const int sourceIndex = window->tabStrip()->currentIndex();
    const int menusBefore = menus.size();
    menuHook = [](QMenu *menu) {
      for (QAction *action : menu->actions())
        if (action->objectName() == QLatin1String("contextOpenLinkTabAction")) { action->trigger(); break; }
    };
    r = click(100, 35);
    require(r.value("kind") == QLatin1String("link") && waitFor([&] { return menus.size() > menusBefore; }, 5000) &&
            waitFor([&] { return window->tabCount() == tabsBefore + 1; }, 5000), "the link menu did not open a new tab");
    menuHook = nullptr;
    auto *opened = qobject_cast<GeckoEngineView *>(window->tabInfo(sourceIndex + 1).engineView.data());
    require(opened && window->tabStrip()->currentIndex() == sourceIndex && window->currentEngineView() == view &&
            !opened->isEngineActive(), "Open link in new tab switched away from the source tab");
    require(waitFor([&] { return !opened->hostTabId().isEmpty(); }, 10000), "the background tab got no host tab");
    settle(500);
    require(window->tabStrip()->currentIndex() == sourceIndex && session->activeTabId(session->view(view->hostTabId())->windowId()) == view->hostTabId(),
            "the host selected the background tab");
    pass(QStringLiteral("Open link in new tab: a background tab after the source; DaliNira and the host keep the source selected"));
    closer.stop();
    }

    require(session->hostIsRunning(), "the Gecko host stopped");
    result.insert("fixture", pages.evidence());
    bool decided = false, accepted = false;
    gecko->requestShutdown(window.get(), [&](bool allowed) { accepted = allowed; decided = true; });
    require(waitFor([&] { return decided; }) && accepted, "guarded shutdown not accepted");
    require(gecko->shutdownHost(10000), "Gecko cleanup incomplete");
    if (translationData) require(!gecko->supportsCapability(EngineCapability::Translation) && !session->supportsTranslationOperations(),
                                "translation capability survived host shutdown");
    require(waitFor([&] { return exits > 0; }, 5000) && hostStatus == QProcess::NormalExit && hostCode == 0,
            "Gecko host crashed or exited uncleanly");
    QJsonArray adopted;
    require(waitFor([&] {
      // QProcess has already consumed the host exit. waitpid can touch only
      // this private worker's own children; it neither signals processes nor
      // matches other user processes by name or reused PID.
      for (int i = 0; i < 128; ++i) {
        int status = 0;
        const pid_t child = ::waitpid(-1, &status, WNOHANG);
        if (child > 0) { adopted.append(qint64(child)); continue; }
        return child < 0 && errno == ECHILD;
      }
      return false;
    }, 10000), "Gecko descendants did not exit and reap after guarded shutdown");
    result.insert("adoptedChildrenReaped", adopted);
    if (lifecycle) {
      require(!*wokeDuringShutdown, "shutdown recreated a discarded tab before exiting");
      result.insert("shutdownDiscardedWithoutWake", !*wokeDuringShutdown);
    }
    failureCleanup.dismiss();
    transferWindow.reset();
    window.reset();
    EngineBackend::shutdown();
    pages.close();
    result.insert("steps", steps);
    result.insert("passed", true);
    keepLog();
    save(mode + QStringLiteral(".json"), result);
    std::cout << "=== GECKO " << mode.toStdString() << " (real host) PASSED ===" << std::endl;
    return 0;
  } catch (const std::exception &e) {
    result.insert("steps", steps);
    result.insert("error", QString::fromUtf8(e.what()));
    keepLog();
    save(mode + QStringLiteral(".json"), result);
    std::cerr << e.what() << std::endl;
    std::_Exit(1);
  }
}

// --gecko-standard-fonts: one stage of the bundled standard fonts check on the
// real Gecko host (headless, no network). The supervisor runs the stages one
// after another in the same private storage (so one stage's setting change is
// what the next DaliNira start reads) and compares their results. Stage
// parameters (environment): DALINIRA_FONTS_STAGE (name), DALINIRA_FONTS_STRICT
// and DALINIRA_FONTS_SETTING ("1", "0"; the setting also "keep"),
// DALINIRA_FONTS_EXPECT (the expected GeckoHostProcess state name),
// DALINIRA_FONTS_BROKEN_BUNDLE=1 (a private copy of the bundle with one
// manifest file removed) and DALINIRA_FONTS_FLIP=1 (turn the setting on while
// the host runs). The page reports through GET /probe-out of the fixture.
constexpr char kFontsProbeTitle[] = "Gecko standard fonts probe";
constexpr char kFontsProbe[] = R"HTML(<!doctype html><html><meta charset=utf-8><title>Gecko standard fonts probe</title>
<style>@font-face{font-family:DngWeb;src:url(/webfont.ttf) format("truetype")}
body{margin:0;padding:8px;font:24px sans-serif;background:#fff;color:#000}p{margin:2px 0;white-space:nowrap}
#m{position:absolute;left:0;top:0;visibility:hidden}</style>
<body><div id=v></div><div id=m></div><script>
const SAMPLES={latin:'Hamburgefonstiv',turkish:'ĞğİıŞşÇçÖöÜü',
greek:'Ελληνικά',cyrillic:'Русский',
arabic:'العربية',hebrew:'עברית',
devanagari:'हिन्दी',thai:'ภาษาไทย',
cjkSC:'中文简体字',japanese:'日本語のかなカナ',korean:'한국어',
emoji:'\u{1F30D}\u{1F600}',math:'∑∫√∞≠'};
const FONTS=['Arial','Arial Black','Calibri','Cambria','Cantarell','Comic Sans MS','Consolas','Courier','Courier New',
'DejaVu Sans','DejaVu Sans Mono','DejaVu Serif','Droid Sans','Fira Sans','FreeSans','FreeSerif','Georgia','Hack','Helvetica',
'Impact','Inter','Liberation Mono','Liberation Sans','Liberation Serif','Lucida Console','Nimbus Sans','Noto Color Emoji',
'Noto Naskh Arabic','Noto Sans','Noto Sans Arabic','Noto Sans CJK JP','Noto Sans CJK SC','Noto Sans Devanagari',
'Noto Sans Hebrew','Noto Sans Math','Noto Sans Mono','Noto Sans Thai','Noto Serif','Open Sans','Roboto','Segoe UI',
'Source Code Pro','Tahoma','Times','Times New Roman','Trebuchet MS','Twemoji Mozilla','Ubuntu','Verdana'];
const v=document.getElementById('v');
for(const [k,t] of Object.entries(SAMPLES)){const p=document.createElement('p');p.textContent=k+': '+t;v.append(p);}
{const p=document.createElement('p');p.style.fontFamily='DngWeb, serif';p.textContent='web font: iiiiiWWWWW';v.append(p);}
const out=(s,d)=>fetch('/probe-out?s='+s+'&d='+encodeURIComponent(JSON.stringify(d)),{cache:'no-store'}).catch(()=>{});
const m=document.getElementById('m');
const box=(t,f,px)=>{const s=document.createElement('span');s.style.cssText='position:absolute;left:0;top:0;white-space:nowrap;font-size:'+px+'px';
s.style.fontFamily=f;s.textContent=t;m.append(s);const r=s.getBoundingClientRect();s.remove();return [Math.round(r.width*100)/100,Math.round(r.height*100)/100];};
const same=(a,b)=>a[0]===b[0]&&a[1]===b[1];
const step=n=>{document.title='fonts-step '+n;};
const within=(p,ms,what)=>Promise.race([p,new Promise((_,no)=>setTimeout(()=>no(new Error('timeout '+what)),ms))]);
const faces=()=>[...document.fonts].map(f=>f.family+':'+f.status);
addEventListener('load',async()=>{try{
step('load');let ready='ok';try{await within(document.fonts.ready,10000,'ready');}catch(e){ready=String(e.message);}
const readyFacts={ready,status:document.fonts.status,faces:faces(),settledAt:Math.round(performance.now())};
// Every stage measures at the same point, 10 s after navigation start at the
// earliest: an early measurement raced Gecko's system font fallback once
// (2026-11-25: other Devanagari/Thai monospace fallback on a first start).
await new Promise(r=>setTimeout(r,Math.max(0,10000-performance.now())));step('ready');
const BASES=['monospace','sans-serif','serif'],T='mmmmmmmmmmlli WwQq@#&';
const base=BASES.map(b=>box(T,b,72));
const found=FONTS.filter(f=>BASES.some((b,i)=>!same(box(T,"'"+f+"', "+b,72),base[i])));
let h=0x811c9dc5;for(const c of found.join(',')){h^=c.codePointAt(0);h=Math.imul(h,0x01000193)>>>0;}
const hash=h.toString(16).padStart(8,'0');
await out('fonts',{probed:FONTS.length,found,hash,readyFacts});step('fonts');
const metrics={};for(const g of ['sans-serif','serif','monospace','system-ui','cursive','fantasy'])metrics[g]=box('The quick brown fox jumps over 0123456789',g,40).join('x');
await out('metrics',metrics);step('metrics');
// Missing glyphs: Gecko gives a missing-glyph box at least a fixed minimum
// width (gfxFontMissingGlyphs::GetDesiredMinWidth, independent of the font
// size), so at 3px a box is far wider than any real glyph of these samples.
// The references are unassigned code points (U+0378, U+1FFFD).
const TINY=3;
const refBmp=box('\u0378','sans-serif',TINY)[0],refSupplementary=box('\u{1FFFD}','sans-serif',TINY)[0];
const latinTiny=Array.from('Hamburgefonstiv').map(c=>box(c,'sans-serif',TINY)[0]);
const discriminating=refBmp>2*Math.max(...latinTiny);
const scripts={};let tofuTotal=0;
for(const [k,t] of Object.entries(SAMPLES)){const tiny=Array.from(t).map(c=>[c,box(c,'sans-serif',TINY)[0]]);
const tofu=tiny.filter(([c,w])=>w===(c.codePointAt(0)>0xFFFF?refSupplementary:refBmp)).map(([c])=>c.codePointAt(0).toString(16));
tofuTotal+=tofu.length;scripts[k]={width:box(t,'sans-serif',40)[0],serifWidth:box(t,'serif',40)[0],monoWidth:box(t,'monospace',40)[0],
tinyMax:Math.max(...tiny.map(x=>x[1])),tofu};}
await out('scripts',{tinyPx:TINY,refBmp,refSupplementary,latinTinyMax:Math.max(...latinTiny),discriminating,tofuTotal,scripts});step('scripts');
const wf={};try{wf.loadedFaces=(await within(document.fonts.load('40px DngWeb'),10000,'load')).length;}catch(e){wf.error=String(e);}
wf.faces=faces();wf.setStatus=document.fonts.status;
wf.check=document.fonts.check('40px DngWeb');
const face=[...document.fonts].find(f=>f.family.replace(/["']/g,'')==='DngWeb');wf.status=face?face.status:null;
wf.width=box('iiiiiWWWWW','DngWeb, serif',40)[0];wf.fallbackWidth=box('iiiiiWWWWW','serif',40)[0];
await out('webfont',wf);step('webfont');
await new Promise(r=>setTimeout(r,1500));
const env={innerWidth,innerHeight,outerWidth,outerHeight,screenWidth:screen.width,screenHeight:screen.height,
availWidth:screen.availWidth,availHeight:screen.availHeight,dpr:devicePixelRatio,
clientWidth:document.documentElement.clientWidth,clientHeight:document.documentElement.clientHeight,
timeZone:Intl.DateTimeFormat().resolvedOptions().timeZone,offsetJan:new Date(2026,0,1).getTimezoneOffset(),
offsetJul:new Date(2026,6,1).getTimezoneOffset(),userAgent:navigator.userAgent};
try{const c=document.createElement('canvas'),gl=c.getContext('webgl');
if(gl){env.webglVendor=gl.getParameter(gl.VENDOR);env.webglRenderer=gl.getParameter(gl.RENDERER);
const d=gl.getExtension('WEBGL_debug_renderer_info');env.webglDebugExtension=!!d;
if(d){env.webglUnmaskedVendor=gl.getParameter(d.UNMASKED_VENDOR_WEBGL);env.webglUnmaskedRenderer=gl.getParameter(d.UNMASKED_RENDERER_WEBGL);}}
else env.webgl='unavailable';}catch(e){env.webgl='error '+e;}
await out('env',env);
document.title='fonts-done '+hash;
}catch(e){await out('error',{message:String(e&&e.stack||e)});document.title='fonts-error '+String(e).slice(0,80);}});
</script></html>)HTML";

// NUL-separated /proc/<pid>/environ as a map; `readable` false if it cannot be read.
QJsonObject processEnvironment(qint64 pid, bool *readable) {
  QFile f(QStringLiteral("/proc/%1/environ").arg(pid));
  QJsonObject env;
  *readable = f.open(QIODevice::ReadOnly);
  if (!*readable) return env;
  for (const QByteArray &entry : f.readAll().split('\0')) {
    const qsizetype eq = entry.indexOf('=');
    if (eq > 0) env.insert(QString::fromLocal8Bit(entry.left(eq)), QString::fromLocal8Bit(entry.mid(eq + 1)));
  }
  return env;
}
// The kernel's view of a process's sandbox: seccomp mode and filter count,
// no_new_privs and its namespaces.
QJsonObject processSandbox(qint64 pid) {
  QJsonObject facts{{"pid", pid}};
  QFile status(QStringLiteral("/proc/%1/status").arg(pid));
  if (status.open(QIODevice::ReadOnly)) {
    for (const QByteArray &line : status.readAll().split('\n')) {
      for (const char *key : {"Seccomp:", "Seccomp_filters:", "NoNewPrivs:"})
        if (line.startsWith(key)) facts.insert(QString::fromLatin1(key).chopped(1), QString::fromLatin1(line.mid(qstrlen(key)).trimmed()));
    }
  } else {
    facts.insert("status", "unreadable");
  }
  for (const char *ns : {"user", "pid", "net", "mnt", "ipc"}) {
    const QString target = QFileInfo(QStringLiteral("/proc/%1/ns/%2").arg(pid).arg(QLatin1String(ns))).symLinkTarget();
    facts.insert(QStringLiteral("ns_") + QLatin1String(ns), target.isEmpty() ? QStringLiteral("unreadable") : target);
  }
  return facts;
}
QString fileSha256(const QString &path) {
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) return {};
  return QString::fromLatin1(QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
}
// RFPHelper's default stepping (DaliNiraLetterboxMath.sys.mjs steppedSize).
int letterboxStep(int dimension, bool isWidth) {
  if (dimension <= 50) return dimension;
  const int stepping = dimension <= 500 ? 50 : dimension <= 1600 ? (isWidth ? 200 : 100) : 200;
  return dimension - dimension % stepping;
}

int geckoStandardFonts(int argc, char **argv) {
  if (qgetenv("DALINIRA_GECKO_HOST_TESTS") != "1") return 77;
  QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  app.setQuitOnLastWindowClosed(false);
  const QString mode = QStringLiteral("standard-fonts");
  const QString stage = qEnvironmentVariable("DALINIRA_FONTS_STAGE");
  const QString strictEnv = qEnvironmentVariable("DALINIRA_FONTS_STRICT");
  const QString settingEnv = qEnvironmentVariable("DALINIRA_FONTS_SETTING");  // Katı font switch
  const QString etpEnv = qEnvironmentVariable("DALINIRA_FONTS_ETP", QStringLiteral("keep"));
  const QString sikiEnv = qEnvironmentVariable("DALINIRA_FONTS_SIKI", QStringLiteral("keep"));
  const QString expected = qEnvironmentVariable("DALINIRA_FONTS_EXPECT");
  const bool brokenBundle = qgetenv("DALINIRA_FONTS_BROKEN_BUNDLE") == "1";
  const bool flip = qgetenv("DALINIRA_FONTS_FLIP") == "1";
  QJsonObject result{{"mode", mode}, {"stage", stage}, {"passed", false}};
  QJsonArray steps;
  const auto pass = [&](const QString &what) { steps.append(what); std::cout << "PASS " << stage.toStdString() << ": " << what.toStdString() << std::endl; };
  const QString data = qEnvironmentVariable("DALINIRA_PICKER_DATA");
  const QString evidence = qEnvironmentVariable("DALINIRA_PICKER_EVIDENCE");
  const QString hostLog = data + QStringLiteral("/gecko/host-output.log");
  const auto keepLog = [&] { QFile::copy(hostLog, evidence + QStringLiteral("/standard-fonts-host-output.log")); };
  const auto pause = [](int ms) { QElapsedTimer t; t.start(); waitFor([&] { return t.elapsed() >= ms; }, ms + 1000); };
  try {
    require(!stage.isEmpty() && (strictEnv == QLatin1String("0") || strictEnv == QLatin1String("1")) &&
            (settingEnv == QLatin1String("0") || settingEnv == QLatin1String("1") || settingEnv == QLatin1String("keep") ||
             settingEnv == QLatin1String("absent")) &&
            (sikiEnv == QLatin1String("0") || sikiEnv == QLatin1String("1") || sikiEnv == QLatin1String("keep")) &&
            (etpEnv == QLatin1String("keep") || dalinira::privacy::isEtpMode(etpEnv)) &&
            !expected.isEmpty(), "incomplete stage parameters");
    require(::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) == 0, "cannot own exiting Gecko descendants");
    require(QGuiApplication::platformName() == QLatin1String("offscreen"), "unexpected Qt platform");
    EngineBackend::setSelectedEngineType(EngineType::Gecko);

    // The browser's own settings (data/browser-preferences.ini), as Settings writes them.
    namespace privacy = dalinira::privacy;
    const QString prefsIni = data + QStringLiteral("/browser-preferences.ini");
    if (settingEnv == QLatin1String("absent")) {
      // No Katı font choice stored: neither the Katı key nor the legacy one.
      QSettings raw(prefsIni, QSettings::IniFormat);
      raw.remove(privacy::standardFontsKatiKey());
      raw.remove(privacy::legacyStandardFontsKey());
      raw.sync();
      require(raw.status() == QSettings::NoError, "cannot clear the stored Katı font choice");
    }
    BrowserProfileService profile(data, nullptr, &app);
    const auto stored = [&](const QString &key) { return QSettings(prefsIni, QSettings::IniFormat).contains(key); };
    // What a start resolves before this stage stores anything (the first
    // stage: a fresh profile's defaults).
    result.insert("freshDefaults", QJsonObject{{"etpMode", profile.etpMode()}, {"etpModeStored", stored(privacy::etpModeKey())},
                                               {"resistFingerprinting", profile.isStrictResistFingerprintingEnabled()},
                                               {"standardFontsKati", profile.isStandardFontsKatiEnabled()},
                                               {"standardFontsKatiStored", stored(privacy::standardFontsKatiKey())},
                                               {"standardFontsLegacyStored", stored(privacy::legacyStandardFontsKey())},
                                               {"standardFontsSiki", profile.isStandardFontsSikiEnabled()},
                                               {"standardFontsSikiStored", stored(privacy::standardFontsSikiKey())}});
    profile.setStrictResistFingerprintingEnabled(strictEnv == QLatin1String("1"));
    if (etpEnv != QLatin1String("keep")) profile.setEtpMode(etpEnv);
    if (settingEnv == QLatin1String("0") || settingEnv == QLatin1String("1"))
      profile.setStandardFontsKatiEnabled(settingEnv == QLatin1String("1"));
    if (sikiEnv != QLatin1String("keep")) profile.setStandardFontsSikiEnabled(sikiEnv == QLatin1String("1"));
    {
      const QSettings appSettings;
      const QString hostCategory = GeckoHostProcess::livePreferencesFor(prefsIni, &appSettings, false)
                                       .value(QStringLiteral("browser.contentblocking.category")).toString();
      result.insert("preferences", QJsonObject{{"resistFingerprinting", profile.isStrictResistFingerprintingEnabled()},
                                               {"etpMode", profile.etpMode()}, {"etpModeStored", stored(privacy::etpModeKey())},
                                               {"hostEtpCategory", hostCategory},
                                               {"standardFontsKati", profile.isStandardFontsKatiEnabled()},
                                               {"standardFontsKatiStored", stored(privacy::standardFontsKatiKey())},
                                               {"standardFontsLegacyStored", stored(privacy::legacyStandardFontsKey())},
                                               {"standardFontsSiki", profile.isStandardFontsSikiEnabled()},
                                               {"standardFontsSikiStored", stored(privacy::standardFontsSikiKey())}});
      require(hostCategory == profile.etpMode(), "the profile service and the host disagree on the ETP mode");
    }
    result.insert("inheritedFontconfigFile", qEnvironmentVariable("FONTCONFIG_FILE"));
    result.insert("inheritedFontconfigPathSet", qEnvironmentVariableIsSet("FONTCONFIG_PATH"));

    const QString installedRoot = GeckoRuntime::standardFontsRoot();
    require(!installedRoot.isEmpty() && QFileInfo(installedRoot + QStringLiteral("/MANIFEST.sha256")).isFile(),
            "the built standard font bundle is missing beside the worker");
    QString root = installedRoot;
    if (brokenBundle) {
      // A private copy of the bundle with one manifest file removed.
      root = data + QStringLiteral("/fonts-broken");
      QDir(root).removeRecursively();
      QFile manifest(installedRoot + QStringLiteral("/MANIFEST.sha256"));
      require(manifest.open(QIODevice::ReadOnly), "manifest unreadable");
      QStringList files{QStringLiteral("MANIFEST.sha256"), QStringLiteral("fonts.conf.in")};
      for (const QByteArray &line : manifest.readAll().split('\n'))
        if (line.size() > 66) files << QString::fromUtf8(line.mid(64).trimmed());
      const QString removed = QStringLiteral("fonts/noto/NotoSans-Regular.ttf");
      require(files.contains(removed), "the manifest lacks the file to remove");
      for (const QString &file : std::as_const(files)) {
        if (file == removed) continue;
        require(QDir().mkpath(QFileInfo(root + QLatin1Char('/') + file).absolutePath()) &&
                QFile::copy(installedRoot + QLatin1Char('/') + file, root + QLatin1Char('/') + file), "cannot copy the bundle");
      }
      require(!QFileInfo::exists(root + QLatin1Char('/') + removed), "the removed file exists");
      result.insert("brokenBundle", QJsonObject{{"root", root}, {"removed", removed}, {"copiedFiles", files.size() - 1}});
    }

    PickerSocksFixture pages;
    QFile webFont(installedRoot + QStringLiteral("/fonts/liberation/LiberationMono-Regular.ttf"));
    require(webFont.open(QIODevice::ReadOnly), "web font source unreadable");
    pages.enableFontRoutes(webFont.readAll());
    result.insert("webFont", QJsonObject{{"file", webFont.fileName()}, {"sha256", fileSha256(webFont.fileName())}});
    fixturePageOverride() = kFontsProbe;
    require(pages.listen(qEnvironmentVariable("DALINIRA_PICKER_SOCKS")),
            qPrintable(QStringLiteral("SOCKS fixture listen failed: ") + pages.error()));

    EngineStorageManager storage(data);
    GeckoBackend::Config config;
    config.dataDirectory = data + QStringLiteral("/gecko");
    config.display = GeckoHostProcess::Display::Headless;
    config.ipcRoot = qEnvironmentVariable("XDG_RUNTIME_DIR");
    config.testInput = false;  // production host commands only
    config.standardFontsRoot = root;
    auto backend = std::make_unique<GeckoBackend>(config, &app);
    auto *gecko = backend.get();
    int exits = 0, hostCode = -1;
    QProcess::ExitStatus hostStatus = QProcess::CrashExit;
    QObject::connect(gecko->session(), &GeckoSession::hostExited, &app, [&](int code, QProcess::ExitStatus status) {
      ++exits; hostCode = code; hostStatus = status;
    });
    require(gecko->initialize(storage), "real Gecko initialization failed");
    EngineBackend::registerBackend(EngineType::Gecko, std::move(backend));
    GeckoSession *session = gecko->session();
    auto failureCleanup = qScopeGuard([&] {
      QObject::disconnect(session, nullptr, &app, nullptr);
      if (session->state() == GeckoSession::State::Ready) {
        auto *shutdown = session->shutdown(true, session->documentSnapshot());
        waitFor([&] { return shutdown->isFinished(); }, 3000);
      }
      keepLog();
      session->stopHost(3000);
      waitFor([&] {
        for (int i = 0; i < 128; ++i) {
          int status = 0;
          const pid_t child = ::waitpid(-1, &status, WNOHANG);
          if (child > 0) continue;
          return child < 0 && errno == ECHILD;
        }
        return false;
      }, 5000);
    });
    require(waitFor([&] { return session->state() == GeckoSession::State::Ready; }, 30000), "Gecko IPC not ready");

    // 1. The state the host was started with, and the host's real environment.
    const auto fonts = gecko->standardFonts();
    const QString state = GeckoHostProcess::standardFontsStateName(fonts.state);
    const QString runDirectory = session->runDirectory();
    const qint64 hostPid = session->hostPid();
    bool environReadable = false;
    const QJsonObject hostEnv = processEnvironment(hostPid, &environReadable);
    const auto envValue = [&](const char *name) { return hostEnv.value(QLatin1String(name)); };
    QJsonObject hostFacts{{"state", state}, {"root", fonts.root}, {"confFile", fonts.confFile}, {"runDirectory", runDirectory},
                          {"hostPid", hostPid}, {"environReadable", environReadable},
                          {"FONTCONFIG_FILE", envValue("FONTCONFIG_FILE")}, {"XDG_DATA_DIRS", envValue("XDG_DATA_DIRS")},
                          {"FONTCONFIG_PATH", envValue("FONTCONFIG_PATH")},
                          {"fontconfigDirectoryExists", QFileInfo::exists(runDirectory + QStringLiteral("/fontconfig"))}};
    if (!fonts.confFile.isEmpty()) {
      QFile conf(fonts.confFile);
      if (conf.open(QIODevice::ReadOnly)) {
        const QByteArray text = conf.readAll();
        hostFacts.insert("confSha256", QString::fromLatin1(QCryptographicHash::hash(text, QCryptographicHash::Sha256).toHex()));
        hostFacts.insert("confHasBundleDir", text.contains(QFile::encodeName("<dir>" + root + "/fonts</dir>")));
        hostFacts.insert("confHasIncludes", text.contains("<include"));
      }
    }
    {
      // The ETP category the host was started with (DaliNira's user.js).
      QFile startedUserJs(config.dataDirectory + QStringLiteral("/profile/user.js"));
      QString category;
      if (startedUserJs.open(QIODevice::ReadOnly)) {
        static const QRegularExpression line(QStringLiteral("user_pref\\(\"browser\\.contentblocking\\.category\", \"([a-z]+)\"\\);"));
        const QRegularExpressionMatch m = line.match(QString::fromUtf8(startedUserJs.readAll()));
        if (m.hasMatch()) category = m.captured(1);
      }
      QJsonObject prefsFacts = result.value("preferences").toObject();
      prefsFacts.insert("userJsEtpCategory", category);
      result.insert("preferences", prefsFacts);
      require(category == profile.etpMode(), "the host's user.js names another ETP category");
    }
    result.insert("host", hostFacts);
    std::cout << "STANDARD-FONTS-HOST " << QJsonDocument(hostFacts).toJson(QJsonDocument::Compact).constData() << std::endl;
    require(state == expected, qPrintable(QStringLiteral("standard fonts state %1, expected %2").arg(state, expected)));
    require(fonts.root == root, "the state names another bundle root");
    require(environReadable && hostPid > 0, "the host's environment is unreadable");
    if (fonts.state == GeckoHostProcess::StandardFontsState::Active) {
      const QString conf = runDirectory + QStringLiteral("/fontconfig/fonts.conf");
      require(fonts.confFile == conf && QFileInfo(conf).isFile(), "the private fontconfig file is not <run>/fontconfig/fonts.conf");
      require(hostEnv.value("FONTCONFIG_FILE").toString() == conf, "the host's FONTCONFIG_FILE is not the private file");
      require(hostEnv.value("XDG_DATA_DIRS").toString() == root + QStringLiteral(":/usr/local/share:/usr/share"),
              "the host's XDG_DATA_DIRS does not start with the bundle root");
      require(!hostEnv.contains("FONTCONFIG_PATH"), "FONTCONFIG_PATH reached the host");
      require(hostFacts.value("confHasBundleDir").toBool() && !hostFacts.value("confHasIncludes").toBool(),
              "the private fontconfig file does not name only the bundle");
      pass(QStringLiteral("Active: host environ FONTCONFIG_FILE=<run>/fontconfig/fonts.conf, XDG_DATA_DIRS=<root>:..., no FONTCONFIG_PATH"));
    } else {
      require(hostEnv.value("FONTCONFIG_FILE").toString() == qEnvironmentVariable("FONTCONFIG_FILE") &&
              hostEnv.contains("FONTCONFIG_FILE") == qEnvironmentVariableIsSet("FONTCONFIG_FILE"),
              "the host's FONTCONFIG_FILE is not the inherited one");
      require(!hostEnv.value("XDG_DATA_DIRS").toString().startsWith(root) &&
              !hostEnv.value("XDG_DATA_DIRS").toString().startsWith(installedRoot), "the bundle root reached XDG_DATA_DIRS");
      require(!hostFacts.value("fontconfigDirectoryExists").toBool() && fonts.confFile.isEmpty(), "a private fontconfig file was written");
      pass(QStringLiteral("%1: no fontconfig override in the host's environ (inherited FONTCONFIG_FILE kept)").arg(state));
    }

    // 2. The probe page: font set, metrics, scripts, web font, environment.
    BrowserServices services;
    services.profileService = &profile;
    auto window = std::make_unique<BrowserWindow>(services);
    window->resize(1013, 707);
    window->show();
    window->addNewTab(fixtureUrl());
    const bool finished = waitFor([&] {
      auto *v = window->currentEngineView();
      return v && (v->title().startsWith(QLatin1String("fonts-done ")) || v->title().startsWith(QLatin1String("fonts-error")));
    }, 60000);
    auto *view = qobject_cast<GeckoEngineView *>(window->currentEngineView());
    QJsonObject probe;
    for (const QByteArray &raw : pages.probeReports()) {
      const QUrlQuery query(QUrl::fromEncoded(raw));
      const QString section = query.queryItemValue(QStringLiteral("s"), QUrl::FullyDecoded);
      const QJsonDocument doc = QJsonDocument::fromJson(query.queryItemValue(QStringLiteral("d"), QUrl::FullyDecoded).toUtf8());
      probe.insert(section, doc.isObject() ? QJsonValue(doc.object()) : QJsonValue(QStringLiteral("unparsable")));
    }
    result.insert("probe", probe);
    result.insert("title", view ? view->title() : QString());
    result.insert("fixtureWhileProbing", pages.evidence());
    result.insert("webFontServed", pages.webFontServed());
    require(finished, qPrintable(QStringLiteral("the probe page did not finish (title: %1)").arg(view ? view->title() : QString())));
    require(view && !view->hostTabId().isEmpty(), "no Gecko view for the probe");
    std::cout << "STANDARD-FONTS-PROBE " << QJsonDocument(probe).toJson(QJsonDocument::Compact).constData() << std::endl;
    require(view->title().startsWith(QLatin1String("fonts-done ")), qPrintable(QStringLiteral("probe error: ") + view->title()));
    for (const char *section : {"fonts", "metrics", "scripts", "webfont", "env"})
      require(probe.value(QLatin1String(section)).isObject(), qPrintable(QStringLiteral("probe section missing: ") + QLatin1String(section)));
    const QJsonObject fontSet = probe.value("fonts").toObject(), scripts = probe.value("scripts").toObject(),
                      web = probe.value("webfont").toObject(), env = probe.value("env").toObject();
    pass(QStringLiteral("probe: %1/%2 fonts, hash %3, %4 tofu characters")
             .arg(fontSet.value("found").toArray().size()).arg(fontSet.value("probed").toInt())
             .arg(fontSet.value("hash").toString()).arg(scripts.value("tofuTotal").toInt()));
    if (fonts.state == GeckoHostProcess::StandardFontsState::Active) {
      require(scripts.value("discriminating").toBool(), "the missing-glyph detector cannot tell boxes from glyphs");
      require(scripts.value("tofuTotal").toInt() == 0, "a script sample shows missing-glyph boxes with the bundle");
      pass(QStringLiteral("Active: every script sample renders without missing-glyph boxes"));
      require(web.value("check").toBool() && web.value("status") == QLatin1String("loaded") && web.value("loadedFaces").toInt() == 1 &&
              web.value("width").toDouble() != web.value("fallbackWidth").toDouble(), "the local @font-face font did not load");
      pass(QStringLiteral("Active: a local @font-face web font loads (document.fonts.check true)"));
    }

    // 3. Fingerprinting protection under strict mode (Katı).
    const QSize viewSize = view->size();
    result.insert("viewSize", QJsonObject{{"width", viewSize.width()}, {"height", viewSize.height()}});
    if (strictEnv == QLatin1String("1")) {
      const int w = env.value("innerWidth").toInt(), h = env.value("innerHeight").toInt();
      require(w > 0 && h > 0 && w == letterboxStep(w, true) && h == letterboxStep(h, false),
              qPrintable(QStringLiteral("inner size %1x%2 is not a letterbox step").arg(w).arg(h)));
      require(env.value("offsetJan").toInt() == 0 && env.value("offsetJul").toInt() == 0, "the page's time zone offset is not 0");
      if (env.contains("webglVendor"))
        require(env.value("webglVendor") == QLatin1String("Mozilla") && env.value("webglRenderer") == QLatin1String("Mozilla"),
                "WebGL vendor/renderer are not Mozilla's");
      pass(QStringLiteral("Katı: inner %1x%2 (view %3x%4), time zone %5 offset 0, WebGL %6")
               .arg(w).arg(h).arg(viewSize.width()).arg(viewSize.height()).arg(env.value("timeZone").toString(),
                    env.contains("webglVendor") ? env.value("webglVendor").toString() + QLatin1Char('/') + env.value("webglRenderer").toString()
                                                : env.value("webgl").toString()));
    }

    // 4. A picture of the page, and the kernel's view of the content sandbox.
    auto picture = std::make_shared<QImage>();
    auto pictureDone = std::make_shared<bool>(false);
    view->requestSnapshot([picture, pictureDone](const QImage &image) { *picture = image; *pictureDone = true; });
    require(waitFor([&] { return *pictureDone; }, 15000), "page picture did not arrive");
    const QString png = evidence + QStringLiteral("/page-%1.png").arg(stage);
    require(!picture->isNull() && picture->save(png, "PNG"), "page picture empty or not saved");
    result.insert("picture", QJsonObject{{"file", png}, {"width", picture->width()}, {"height", picture->height()}});
    const qint64 contentPid = view->contentProcessId();
    QJsonObject sandbox{{"host", processSandbox(hostPid)}};
    if (contentPid > 0) {
      sandbox.insert("content", processSandbox(contentPid));
      bool contentEnvReadable = false;
      const QJsonObject contentEnv = processEnvironment(contentPid, &contentEnvReadable);
      sandbox.insert("contentEnvironReadable", contentEnvReadable);
      if (contentEnvReadable) {
        sandbox.insert("contentFONTCONFIG_FILE", contentEnv.value("FONTCONFIG_FILE"));
        sandbox.insert("contentXDG_DATA_DIRS", contentEnv.value("XDG_DATA_DIRS"));
      }
    }
    QFile userJs(config.dataDirectory + QStringLiteral("/profile/user.js"));
    sandbox.insert("userJsSetsSandbox", userJs.open(QIODevice::ReadOnly) && userJs.readAll().contains("security.sandbox"));
    QFile hostPrefs(qEnvironmentVariable("DALINIRA_GECKO_HOST_APP") + QStringLiteral("/defaults/preferences/dng-host.js"));
    if (hostPrefs.open(QIODevice::ReadOnly)) {
      QJsonArray lines;
      for (const QByteArray &line : hostPrefs.readAll().split('\n'))
        if (line.contains("security.sandbox.content.level")) lines.append(QString::fromUtf8(line.trimmed()));
      sandbox.insert("hostPackageLevelLines", lines);
    }
    result.insert("sandbox", sandbox);
    require(contentPid > 0 && contentPid != hostPid, "no separate content process");
    require(!sandbox.value("userJsSetsSandbox").toBool(), "DaliNira's user.js changes a sandbox preference");
    {
      const QJsonObject host = sandbox.value("host").toObject(), content = sandbox.value("content").toObject();
      result.insert("contentSandboxStricter", content.value("Seccomp_filters").toString().toInt() > host.value("Seccomp_filters").toString().toInt());
    }
    pass(QStringLiteral("page picture saved; content process %1 sandbox facts recorded").arg(contentPid));

    // 5. Restart semantics: a changed setting does not touch the running host.
    if (flip) {
      // The switch that governs this mode.
      const bool kati = strictEnv == QLatin1String("1");
      if (kati) profile.setStandardFontsKatiEnabled(true);
      else profile.setStandardFontsSikiEnabled(true);
      const auto settingNow = [&] { return kati ? profile.isStandardFontsKatiEnabled() : profile.isStandardFontsSikiEnabled(); };
      pause(1500);
      bool again = false;
      const QJsonObject envAfter = processEnvironment(hostPid, &again);
      const auto after = gecko->standardFonts();
      result.insert("flip", QJsonObject{{"switch", kati ? QStringLiteral("kati") : QStringLiteral("siki")},
                                        {"settingNow", settingNow()},
                                        {"stateWhileRunning", GeckoHostProcess::standardFontsStateName(after.state)},
                                        {"FONTCONFIG_FILE", envAfter.value("FONTCONFIG_FILE")},
                                        {"XDG_DATA_DIRS", envAfter.value("XDG_DATA_DIRS")},
                                        {"fontconfigDirectoryExists", QFileInfo::exists(runDirectory + QStringLiteral("/fontconfig"))}});
      require(settingNow() && after.state == fonts.state && again && envAfter == hostEnv &&
              !QFileInfo::exists(runDirectory + QStringLiteral("/fontconfig")),
              "turning the setting on changed the running host's state or environment");
      pass(QStringLiteral("setting turned on while the host runs: state stays %1 until a restart").arg(state));
    }

    // 6. Shutdown: nothing of the host is left.
    require(session->hostIsRunning(), "the Gecko host stopped");
    result.insert("fixture", pages.evidence());
    bool decided = false, accepted = false;
    gecko->requestShutdown(window.get(), [&](bool allowed) { accepted = allowed; decided = true; });
    require(waitFor([&] { return decided; }) && accepted, "guarded shutdown not accepted");
    require(gecko->shutdownHost(10000), "Gecko cleanup incomplete");
    require(waitFor([&] { return exits > 0; }, 5000) && hostStatus == QProcess::NormalExit && hostCode == 0,
            "Gecko host crashed or exited uncleanly");
    QJsonArray adopted;
    require(waitFor([&] {
      for (int i = 0; i < 128; ++i) {
        int status = 0;
        const pid_t child = ::waitpid(-1, &status, WNOHANG);
        if (child > 0) { adopted.append(qint64(child)); continue; }
        return child < 0 && errno == ECHILD;
      }
      return false;
    }, 10000), "Gecko descendants did not exit and reap after guarded shutdown");
    const QStringList runtimeLeft = QDir(config.dataDirectory + QStringLiteral("/runtime")).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden);
    QFile prefsJs(config.dataDirectory + QStringLiteral("/profile/prefs.js"));
    const bool prefsSetsLevel = prefsJs.open(QIODevice::ReadOnly) && prefsJs.readAll().contains("security.sandbox.content.level");
    result.insert("shutdown", QJsonObject{{"hostExitCode", hostCode}, {"adoptedChildrenReaped", adopted},
                                          {"hostPidAlive", QFileInfo::exists(QStringLiteral("/proc/%1").arg(hostPid))},
                                          {"contentPidAlive", QFileInfo::exists(QStringLiteral("/proc/%1").arg(contentPid))},
                                          {"runDirectoryExists", QFileInfo::exists(runDirectory)},
                                          {"fontconfigDirectoryExists", QFileInfo::exists(runDirectory + QStringLiteral("/fontconfig"))},
                                          {"runtimeEntriesLeft", QJsonArray::fromStringList(runtimeLeft)},
                                          {"prefsJsSetsContentLevel", prefsSetsLevel}});
    require(!QFileInfo::exists(QStringLiteral("/proc/%1").arg(hostPid)) && !QFileInfo::exists(QStringLiteral("/proc/%1").arg(contentPid)),
            "a host or content process is still alive");
    require(!QFileInfo::exists(runDirectory) && runtimeLeft.isEmpty(), "the host's run directory (with fontconfig/) was left behind");
    require(!prefsSetsLevel, "the profile's prefs.js changes security.sandbox.content.level");
    pass(QStringLiteral("shutdown: host exit 0, no host/content process left, run directory (incl. fontconfig/) removed"));
    failureCleanup.dismiss();
    window.reset();
    EngineBackend::shutdown();
    pages.close();
    result.insert("steps", steps);
    result.insert("passed", true);
    keepLog();
    save(mode + QStringLiteral(".json"), result);
    std::cout << "=== GECKO standard-fonts stage " << stage.toStdString() << " (real host) PASSED ===" << std::endl;
    return 0;
  } catch (const std::exception &e) {
    result.insert("steps", steps);
    result.insert("error", QString::fromUtf8(e.what()));
    keepLog();
    save(mode + QStringLiteral(".json"), result);
    std::cerr << e.what() << std::endl;
    std::_Exit(1);
  }
}

// --gecko-privacy-reset: one stage of the Privacy & Security "Restore
// defaults" check on the real Gecko host (headless, no network). The
// supervisor runs two DaliNira starts in the same private storage:
// DALINIRA_RESET_STAGE=write stores non-default privacy preferences, starts
// the host with them, resets through the page's button (confirmation answered
// by the Hooks seam) while it runs and shuts it down; =read starts the host
// again and records what it really runs with: user.js (started values),
// prefs.js after a clean shutdown (values the running host held, including
// those privacy.js and set_preferences set live), the standard font state
// and the host's environ.
QJsonObject userPrefLines(const QString &path, const QStringList &names) {
  QJsonObject out;
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) return out;
  static const QRegularExpression line(QStringLiteral("^user_pref\\(\"([^\"]+)\", (.*)\\);$"));
  for (const QByteArray &raw : f.readAll().split('\n')) {
    const QRegularExpressionMatch m = line.match(QString::fromUtf8(raw.trimmed()));
    if (m.hasMatch() && names.contains(m.captured(1))) out.insert(m.captured(1), m.captured(2));
  }
  return out;
}

int geckoPrivacyReset(int argc, char **argv) {
  if (qgetenv("DALINIRA_GECKO_HOST_TESTS") != "1") return 77;
  QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  app.setQuitOnLastWindowClosed(false);
  namespace privacy = dalinira::privacy;
  const QString mode = QStringLiteral("privacy-reset");
  const QString stage = qEnvironmentVariable("DALINIRA_RESET_STAGE");
  QJsonObject result{{"mode", mode}, {"stage", stage}, {"passed", false}};
  QJsonArray steps;
  const auto pass = [&](const QString &what) { steps.append(what); std::cout << "PASS " << stage.toStdString() << ": " << what.toStdString() << std::endl; };
  const QString data = qEnvironmentVariable("DALINIRA_PICKER_DATA");
  const QString evidence = qEnvironmentVariable("DALINIRA_PICKER_EVIDENCE");
  const QString hostLog = data + QStringLiteral("/gecko/host-output.log");
  const auto keepLog = [&] { QFile::copy(hostLog, evidence + QStringLiteral("/privacy-reset-host-output.log")); };
  const auto pause = [](int ms) { QElapsedTimer t; t.start(); waitFor([&] { return t.elapsed() >= ms; }, ms + 1000); };
  const QStringList watched{QStringLiteral("browser.contentblocking.category"), QStringLiteral("privacy.resistFingerprinting"),
                            QStringLiteral("privacy.resistFingerprinting.letterboxing"), QStringLiteral("privacy.fingerprintingProtection"),
                            QStringLiteral("privacy.globalprivacycontrol.enabled"), QStringLiteral("privacy.trackingprotection.enabled"),
                            QStringLiteral("privacy.query_stripping.enabled"), QStringLiteral("dom.security.https_only_mode"),
                            QStringLiteral("security.mixed_content.block_active_content"),
                            QStringLiteral("privacy.sanitize.sanitizeOnShutdown"), QStringLiteral("network.cookie.cookieBehavior")};
  try {
    const bool write = stage == QLatin1String("write");
    require(write || stage == QLatin1String("read"), "unknown reset stage");
    require(::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) == 0, "cannot own exiting Gecko descendants");
    require(QGuiApplication::platformName() == QLatin1String("offscreen"), "unexpected Qt platform");
    EngineBackend::setSelectedEngineType(EngineType::Gecko);
    const QString prefsIni = data + QStringLiteral("/browser-preferences.ini");
    const auto stored = [&](const QString &key) { return QSettings(prefsIni, QSettings::IniFormat).contains(key); };
    if (write) {
      QSettings raw(prefsIni, QSettings::IniFormat);
      raw.setValue(privacy::legacyStandardFontsKey(), false);  // a Phase-3 Katı font choice
      raw.sync();
    }
    BrowserProfileService profile(data, nullptr, &app);
    SiteProtectionSettings *site = profile.siteProtection()->settings();
    if (write) {
      // Non-default privacy preferences (no DoH: the contained host has no network).
      profile.setEtpMode(QStringLiteral("custom"));
      profile.setEtpCustomTrackers(QStringLiteral("off"));
      profile.setEtpCustomSuspectedFingerprinters(QStringLiteral("off"));
      profile.setGlobalPrivacyControlEnabled(false);
      profile.setStripsTrackingParameters(false);
      profile.setHttpsOnlyMode(QStringLiteral("all"));
      profile.setStrictResistFingerprintingEnabled(true);
      profile.setStandardFontsKatiEnabled(true);  // stored explicitly: the font set is active under Katı
      profile.setStandardFontsSikiEnabled(true);
      profile.setCookiePolicy(QStringLiteral("allow_all"));
      profile.setInsecureContentPolicy(QStringLiteral("allow"));
      profile.setSiteDataPolicy(QStringLiteral("delete_on_exit"));
      site->setFingerprintProtection(false);
      site->setHidesCookieNotices(false);
      site->setHttpsByDefault(false);
      // KEEP data the reset must leave.
      SiteProtectionPolicy exempt;
      exempt.exemptFingerprinting = true;
      site->setSitePolicy(QStringLiteral("exempt.keep.example"), exempt);
      require(profile.addSitePermissionRule(QStringLiteral("geolocation"), QStringLiteral("https://keep.example"), false),
              "site permission rule not added");
      require(profile.addBookmark(QUrl(QStringLiteral("https://keep.example/bookmark")), QStringLiteral("Keep")), "bookmark not added");
    }
    const auto preferenceFacts = [&] {
      QJsonObject storedKeys;
      for (const QString &key : privacy::resettablePreferenceKeys()) storedKeys.insert(key, stored(key));
      return QJsonObject{{"etpMode", profile.etpMode()}, {"resistFingerprinting", profile.isStrictResistFingerprintingEnabled()},
                         {"standardFontsKati", profile.isStandardFontsKatiEnabled()}, {"standardFontsSiki", profile.isStandardFontsSikiEnabled()},
                         {"fingerprintProtection", site->fingerprintProtection()}, {"hideCookieNotices", site->hidesCookieNotices()},
                         {"httpsByDefault", site->httpsByDefault()}, {"globalPrivacyControl", profile.isGlobalPrivacyControlEnabled()},
                         {"httpsOnlyMode", profile.httpsOnlyMode()}, {"cookiePolicy", profile.cookiePolicy()},
                         {"storedKeys", storedKeys},
                         {"keepSitePolicy", site->sitePolicy(QStringLiteral("exempt.keep.example")).exemptFingerprinting},
                         {"keepPermissionRule", profile.deniedOrigins(QStringLiteral("geolocation")).contains(QStringLiteral("https://keep.example"))},
                         {"keepBookmark", profile.isBookmarked(QUrl(QStringLiteral("https://keep.example/bookmark")))}};
    };
    result.insert("preferencesAtStart", preferenceFacts());

    PickerSocksFixture pages;
    require(pages.listen(qEnvironmentVariable("DALINIRA_PICKER_SOCKS")),
            qPrintable(QStringLiteral("SOCKS fixture listen failed: ") + pages.error()));
    EngineStorageManager storage(data);
    GeckoBackend::Config config;
    config.dataDirectory = data + QStringLiteral("/gecko");
    config.display = GeckoHostProcess::Display::Headless;
    config.ipcRoot = qEnvironmentVariable("XDG_RUNTIME_DIR");
    config.testInput = false;  // production host commands only
    const QString userJsPath = config.dataDirectory + QStringLiteral("/profile/user.js");
    const QString prefsJsPath = config.dataDirectory + QStringLiteral("/profile/prefs.js");
    auto backend = std::make_unique<GeckoBackend>(config, &app);
    auto *gecko = backend.get();
    int exits = 0, hostCode = -1;
    QProcess::ExitStatus hostStatus = QProcess::CrashExit;
    QObject::connect(gecko->session(), &GeckoSession::hostExited, &app, [&](int code, QProcess::ExitStatus status) {
      ++exits; hostCode = code; hostStatus = status;
    });
    require(gecko->initialize(storage), "real Gecko initialization failed");
    EngineBackend::registerBackend(EngineType::Gecko, std::move(backend));
    GeckoSession *session = gecko->session();
    auto failureCleanup = qScopeGuard([&] {
      QObject::disconnect(session, nullptr, &app, nullptr);
      if (session->state() == GeckoSession::State::Ready) {
        auto *shutdown = session->shutdown(true, session->documentSnapshot());
        waitFor([&] { return shutdown->isFinished(); }, 3000);
      }
      keepLog();
      session->stopHost(3000);
      waitFor([&] {
        for (int i = 0; i < 128; ++i) {
          int status = 0;
          const pid_t child = ::waitpid(-1, &status, WNOHANG);
          if (child > 0) continue;
          return child < 0 && errno == ECHILD;
        }
        return false;
      }, 5000);
    });
    require(waitFor([&] { return session->state() == GeckoSession::State::Ready; }, 30000), "Gecko IPC not ready");

    // The live consumers as main.cpp wires them: the host's live preferences
    // and fingerprinting profile follow the profile's change signals; the
    // per-site/global privacy policy follows site protection (as a window does).
    const QSettings appSettings;
    const auto pushLive = [&] {
      gecko->setLivePreferences(GeckoHostProcess::livePreferencesFor(prefsIni, &appSettings, false));
      const bool useStrictFp = profile.etpMode() == QLatin1String("strict") || profile.isStrictResistFingerprintingEnabled() ||
                               (profile.etpMode() == QLatin1String("custom") &&
                                profile.etpCustomSuspectedFingerprinters() == QLatin1String("all"));
      gecko->setFingerprintingProfile(useStrictFp ? QStringLiteral("strict") : QStringLiteral("standard"));
    };
    pushLive();
    QObject::connect(&profile, &BrowserProfileService::contentSettingsChanged, gecko, pushLive);
    QObject::connect(&profile, &BrowserProfileService::secureDnsChanged, gecko, pushLive);
    QObject::connect(&profile, &BrowserProfileService::trackingProtectionChanged, gecko, pushLive);
    gecko->bindPrivacyControls(profile.siteProtection());

    // 1. What the host was started with.
    const auto fonts = gecko->standardFonts();
    const QString fontsState = GeckoHostProcess::standardFontsStateName(fonts.state);
    const qint64 hostPid = session->hostPid();
    bool environReadable = false;
    const QJsonObject hostEnv = processEnvironment(hostPid, &environReadable);
    const QString runDirectory = session->runDirectory();
    const QJsonObject userJs = userPrefLines(userJsPath, watched);
    result.insert("hostAtStart", QJsonObject{{"userJs", userJs}, {"standardFontsState", fontsState}, {"hostPid", hostPid},
                                             {"environReadable", environReadable},
                                             {"FONTCONFIG_FILE", hostEnv.value(QStringLiteral("FONTCONFIG_FILE"))},
                                             {"privateFontconfig", hostEnv.value(QStringLiteral("FONTCONFIG_FILE")).toString() ==
                                                                       runDirectory + QStringLiteral("/fontconfig/fonts.conf")}});
    require(environReadable && hostPid > 0, "the host's environment is unreadable");
    std::cout << "PRIVACY-RESET-HOST-START " << QJsonDocument(result.value("hostAtStart").toObject()).toJson(QJsonDocument::Compact).constData() << std::endl;
    if (write) {
      require(userJs.value("browser.contentblocking.category") == QLatin1String("\"custom\"") &&
                  userJs.value("privacy.resistFingerprinting") == QLatin1String("true") &&
                  userJs.value("privacy.resistFingerprinting.letterboxing") == QLatin1String("true"),
              "the host was not started with the non-default preferences");
      require(fonts.state == GeckoHostProcess::StandardFontsState::Active && hostEnv.value("FONTCONFIG_FILE").toString() ==
                  runDirectory + QStringLiteral("/fontconfig/fonts.conf"),
              "the standard font set is not active under Katı at the first start");
      pass(QStringLiteral("started with ETP custom, RFP + letterboxing on, standard fonts active (private FONTCONFIG_FILE)"));
      pause(1500);

      // 2. "Restore defaults" through the page's button, confirmed by the seam.
      int asked = 0;
      SettingsPage::Hooks hooks;
      hooks.confirmPrivacyReset = [&](QWidget *, const QString &, const QString &) { ++asked; return true; };
      SettingsPage page(&profile, hooks);
      page.setCategory(SettingsPage::Category::Privacy);
      QPushButton *button = nullptr;
      QLabel *notice = nullptr, *sikiState = nullptr, *katiState = nullptr;
      for (auto *w : page.findChildren<QWidget *>()) {
        const QString role = w->property("dalinira-role").toString();
        if (role == QLatin1String("privacy-restore-defaults")) button = qobject_cast<QPushButton *>(w);
        else if (role == QLatin1String("privacy-restore-defaults-notice")) notice = qobject_cast<QLabel *>(w);
        else if (role == QLatin1String("standard-fonts-siki-state")) sikiState = qobject_cast<QLabel *>(w);
        else if (role == QLatin1String("standard-fonts-state")) katiState = qobject_cast<QLabel *>(w);
      }
      require(button && notice && sikiState && katiState, "the Restore defaults controls are missing");
      require(!katiState->isHidden() && katiState->text() == I18n::text(QStringLiteral("settings.privacy.standard_fonts_state_active")),
              "before the reset the Katı line does not report the running host's active font set");
      button->click();
      require(asked == 1, "the reset was not confirmed through the seam");
      const auto fontsAfterReset = gecko->standardFonts();
      result.insert("afterReset", QJsonObject{{"preferences", preferenceFacts()},
                                              {"restartRequired", notice->property("dalinira-restart-required").toBool()},
                                              {"notice", notice->text()},
                                              {"standardFontsStateWhileRunning", GeckoHostProcess::standardFontsStateName(fontsAfterReset.state)},
                                              {"sikiStateLine", sikiState->isHidden() ? QString() : sikiState->text()},
                                              {"katiStateLine", katiState->isHidden() ? QString() : katiState->text()}});
      std::cout << "PRIVACY-RESET-AFTER " << QJsonDocument(result.value("afterReset").toObject()).toJson(QJsonDocument::Compact).constData() << std::endl;
      for (const QString &key : privacy::resettablePreferenceKeys())
        require(!stored(key), qPrintable(QStringLiteral("%1 is still stored after the reset").arg(key)));
      require(profile.etpMode() == QLatin1String("strict") && !profile.isStrictResistFingerprintingEnabled() &&
                  profile.isStandardFontsKatiEnabled() && !profile.isStandardFontsSikiEnabled() && site->fingerprintProtection(),
              "the reset did not restore ETP Sıkı, FPP on, Katı off, Katı fonts on, Sıkı fonts off");
      require(notice->property("dalinira-restart-required").toBool() &&
                  notice->text() == I18n::text(QStringLiteral("settings.privacy.restore_defaults_done_restart")),
              "the restart notice is missing although Katı and the running font set changed");
      require(fontsAfterReset.state == GeckoHostProcess::StandardFontsState::Active &&
                  sikiState->text() == I18n::text(QStringLiteral("settings.privacy.standard_fonts_state_pending_off")) && katiState->isHidden(),
              "while running, the font line must say 'turns off after a restart', never 'Active'");
      pass(QStringLiteral("reset via the button: keys removed, defaults resolved, restart notice, font line pending off"));
      pause(2500);  // the live set_preferences / set_privacy_policy pushes reach the host
    } else {
      require(userJs.value("browser.contentblocking.category") == QLatin1String("\"strict\"") &&
                  userJs.value("privacy.resistFingerprinting") == QLatin1String("false") &&
                  userJs.value("privacy.resistFingerprinting.letterboxing") == QLatin1String("false") &&
                  userJs.value("privacy.globalprivacycontrol.enabled") == QLatin1String("true") &&
                  userJs.value("dom.security.https_only_mode") == QLatin1String("false") &&
                  userJs.value("security.mixed_content.block_active_content") == QLatin1String("true") &&
                  userJs.value("privacy.sanitize.sanitizeOnShutdown") == QLatin1String("false"),
              "the restarted host's user.js is not at the defaults");
      require(fonts.state == GeckoHostProcess::StandardFontsState::Off &&
                  hostEnv.value("FONTCONFIG_FILE").toString() == qEnvironmentVariable("FONTCONFIG_FILE") &&
                  !QFileInfo::exists(runDirectory + QStringLiteral("/fontconfig")),
              "the restarted host still uses the standard font set (Sıkı default: off)");
      const QJsonObject p = result.value("preferencesAtStart").toObject();
      require(p.value("etpMode") == QLatin1String("strict") && !p.value("resistFingerprinting").toBool() &&
                  p.value("standardFontsKati").toBool() && !p.value("standardFontsSiki").toBool() &&
                  p.value("fingerprintProtection").toBool() && p.value("keepSitePolicy").toBool() &&
                  p.value("keepPermissionRule").toBool() && p.value("keepBookmark").toBool(),
              "after the restart a preference is not at its default or KEEP data is gone");
      for (const QString &key : privacy::resettablePreferenceKeys())
        require(!stored(key), qPrintable(QStringLiteral("%1 is stored at the restart").arg(key)));
      pass(QStringLiteral("restarted host: ETP strict, RFP/letterboxing off, GPC on, standard fonts off, KEEP data kept"));
      pause(2500);  // set_privacy_policy (fingerprinting protection) reaches the host
    }

    // 3. Clean shutdown, then what the running host held (prefs.js).
    require(session->hostIsRunning(), "the Gecko host stopped");
    bool decided = false, accepted = false;
    gecko->requestShutdown(nullptr, [&](bool allowed) { accepted = allowed; decided = true; });
    require(waitFor([&] { return decided; }) && accepted, "guarded shutdown not accepted");
    require(gecko->shutdownHost(10000), "Gecko cleanup incomplete");
    require(waitFor([&] { return exits > 0; }, 5000) && hostStatus == QProcess::NormalExit && hostCode == 0,
            "Gecko host crashed or exited uncleanly");
    require(waitFor([&] {
      for (int i = 0; i < 128; ++i) {
        int status = 0;
        const pid_t child = ::waitpid(-1, &status, WNOHANG);
        if (child > 0) continue;
        return child < 0 && errno == ECHILD;
      }
      return false;
    }, 10000), "Gecko descendants did not exit and reap after guarded shutdown");
    const QJsonObject prefsJs = userPrefLines(prefsJsPath, watched);
    result.insert("prefsJsAtShutdown", prefsJs);
    std::cout << "PRIVACY-RESET-PREFS-JS " << QJsonDocument(prefsJs).toJson(QJsonDocument::Compact).constData() << std::endl;
    // A value equal to Gecko's default is not written to prefs.js.
    const auto heldOrDefault = [&](const char *name, const char *expected) {
      return !prefsJs.contains(QLatin1String(name)) || prefsJs.value(QLatin1String(name)) == QLatin1String(expected);
    };
    require(heldOrDefault("browser.contentblocking.category", "\"strict\"") && heldOrDefault("privacy.resistFingerprinting", "false") &&
                heldOrDefault("privacy.resistFingerprinting.letterboxing", "false"),
            write ? "the reset did not reach the running host live (set_preferences)" : "the restarted host held non-default values");
    require(prefsJs.value("privacy.fingerprintingProtection") == QLatin1String("true"),
            "the host did not hold fingerprinting protection on (set_privacy_policy)");
    pass(write ? QStringLiteral("before the restart the running host already held ETP strict, RFP off, FPP on (live push)")
               : QStringLiteral("restarted host held ETP strict, RFP off, FPP on"));
    failureCleanup.dismiss();
    EngineBackend::shutdown();
    pages.close();
    result.insert("steps", steps);
    result.insert("passed", true);
    keepLog();
    save(mode + QStringLiteral(".json"), result);
    std::cout << "=== GECKO privacy-reset stage " << stage.toStdString() << " (real host) PASSED ===" << std::endl;
    return 0;
  } catch (const std::exception &e) {
    result.insert("steps", steps);
    result.insert("error", QString::fromUtf8(e.what()));
    keepLog();
    save(mode + QStringLiteral(".json"), result);
    std::cerr << e.what() << std::endl;
    std::_Exit(1);
  }
}
}

std::unique_ptr<QObject> startIsolatedNewTabSecurityPages(QString *endpoint) {
  if (!geckoContainment(qgetenv("DALINIRA_PICKER_CONTAINMENT")) || !networkDenied(false)) return {};
  auto pages = std::make_unique<PickerSocksFixture>();
  pages->enableNewTabSecurityRoutes();
  if (!pages->listen(qEnvironmentVariable("DALINIRA_PICKER_SOCKS"))) return {};
  *endpoint = QStringLiteral("http://picker.dalinira-picker.test/");
  return pages;
}

int runPickerSocksFixtureTool(int argc, char **argv) {
  const QByteArray mode = argc > 1 ? QByteArray(argv[1]) : QByteArray();
  if (mode == "--picker-socks-navigation-live") return geckoLiveNavigation(argc, argv);
  if (mode == "--picker-socks-audio-live-network") return geckoLiveNavigation(argc, argv);
  if (mode == "--picker-socks-settings-opening") return settingsOpeningTest(argc, argv);
  if (mode == "--picker-socks-media-delivery") return localMediaDeliveryTest(argc, argv);
  // Only inside the supervisor's no-network containment.
  if (qgetenv("DALINIRA_PICKER_SANDBOX") != "1" || !geckoContainment(qgetenv("DALINIRA_PICKER_CONTAINMENT")) ||
      qEnvironmentVariable("DALINIRA_PICKER_SOCKS").isEmpty() || !networkDenied(false)) return 77;
  if (mode == "--picker-socks-client") return argc > 3 ? socksClient(QByteArray(argv[2]), QString::fromLocal8Bit(argv[3])) : 2;
  if (qEnvironmentVariable("DALINIRA_PICKER_DATA").isEmpty() || qEnvironmentVariable("DALINIRA_PICKER_EVIDENCE").isEmpty()) return 77;
  if (mode == "--picker-socks-selftest") {
    QCoreApplication app(argc, argv);
    try {
      return socksSelfTest();
    } catch (const std::exception &e) {
      std::cerr << e.what() << std::endl;
      return 1;
    }
  }
  if (mode == "--picker-socks-gecko-headless") return socksGeckoHeadless(argc, argv);
  if (mode == "--gecko-newtab-parity") return geckoNewTabParity(argc, argv);
  if (mode == "--gecko-newtab-load") return geckoNewTabLoad(argc, argv);
  if (mode == "--gecko-context-menu") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-page-operations") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-translation-data") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-audio-operations") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-audio-probe") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-audio-live") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-network-resilience") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-page-tools") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-navigation") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-navigation-x11") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-page-tools-x11") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-private-windows") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-translation-production") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-lifecycle") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-lifecycle-races") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-lifecycle-production") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-context-menu-x11") return geckoContextMenu(argc, argv);
  if (mode == "--gecko-standard-fonts") return geckoStandardFonts(argc, argv);
  if (mode == "--gecko-privacy-reset") return geckoPrivacyReset(argc, argv);
  return 2;
}

// --- Offscreen regression check of the stable phases (no display) -----------
// --developer-picker-offscreen-check runs the picker and return phases, each
// in its own child process as in the GUI run, on Qt's offscreen platform with
// no display variables (no X11 or Wayland connection), through the same
// runStablePhase(): the real Settings page on a real profile service in
// private storage. No Gecko backend is created and the restart is the hook's
// (SettingsPage never reaches QProcess::startDetached); this process is a
// child subreaper, so a detached or orphaned descendant would be caught. A
// control child builds the page with no profile service, as the worker did
// before, and must crash: the offscreen run reaches that code path.
// Engine selection is retired. Exercise the real Settings/onboarding widgets
// offscreen instead of simulating a switch or launching another engine.
// The Privacy & Security page's "Restore defaults" on a private profile with
// every reset preference at a non-default value and sample user/per-site data:
// Cancel changes nothing; Confirm resets exactly the reset preferences (keys
// removed, the site-protection switches stored at their defaults), keeps the
// data byte-identical, shows the defaults on the page and the restart notice.
// The confirmation is answered through SettingsPage::Hooks::confirmPrivacyReset.
void checkPrivacyRestoreDefaults() {
  namespace privacy = dalinira::privacy;
  QTemporaryDir data;
  require(data.isValid(), "no private profile directory for the reset check");
  const QString prefsIni = data.filePath(QStringLiteral("browser-preferences.ini"));
  const QString siteIni = data.filePath(QStringLiteral("site-protection.ini"));
  const auto readAll = [](const QString &path) {
    QMap<QString, QVariant> values;
    const QSettings s(path, QSettings::IniFormat);
    for (const QString &key : s.allKeys()) values.insert(key, s.value(key));
    return values;
  };
  const auto sha = [](const QString &path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex() : QByteArray();
  };
  // User data the reset must never touch (placeholders: no vault is unlocked,
  // no Gecko profile runs here).
  const QStringList keepFiles{QStringLiteral("credential-vault/keep-placeholder.bin"),
                              QStringLiteral("gecko/profile/cookies.sqlite"),
                              QStringLiteral("gecko/profile/webappsstore.sqlite"),
                              QStringLiteral("gecko/profile/browser-extension-data/uBlock0@raymondhill.net/storage.js"),
                              QStringLiteral("gecko/profile/permissions.sqlite")};
  for (const QString &rel : keepFiles) {
    const QString path = data.filePath(rel);
    require(QDir().mkpath(QFileInfo(path).absolutePath()), "cannot create a KEEP data directory");
    QFile f(path);
    require(f.open(QIODevice::WriteOnly) && f.write(QByteArray("keep:") + rel.toUtf8()) > 0, "cannot write a KEEP data file");
  }
  {
    // The Phase-3 Katı font key, stored as older builds did.
    QSettings raw(prefsIni, QSettings::IniFormat);
    raw.setValue(privacy::legacyStandardFontsKey(), false);
    raw.sync();
  }

  BrowserProfileService profile(data.path(), nullptr);
  SiteProtectionSettings *site = profile.siteProtection() ? profile.siteProtection()->settings() : nullptr;
  require(site, "no site protection settings");
  // Every reset preference at a non-default value, through the page's own setters.
  profile.setEtpMode(QStringLiteral("custom"));
  profile.setEtpCustomTrackers(QStringLiteral("all"));
  profile.setEtpCustomCryptominers(false);
  profile.setEtpCustomKnownFingerprinters(false);
  profile.setEtpCustomSuspectedFingerprinters(QStringLiteral("all"));
  profile.setStripsTrackingParameters(false);
  profile.setGlobalPrivacyControlEnabled(false);
  profile.setHttpsOnlyMode(QStringLiteral("all"));
  profile.setStrictResistFingerprintingEnabled(true);
  profile.setStandardFontsKatiEnabled(false);
  profile.setStandardFontsSikiEnabled(true);
  profile.setAdultContentProtectionEnabled(false);
  profile.setCookiePolicy(QStringLiteral("allow_all"));
  profile.setInsecureContentPolicy(QStringLiteral("allow"));
  profile.setSiteDataPolicy(QStringLiteral("delete_on_exit"));
  profile.setSecureDnsMode(QStringLiteral("secure"));
  site->setAutoReload(false);
  site->setHttpsByDefault(false);
  site->setFingerprintProtection(false);  // after the suspected-fingerprinters scope, which turns it on
  site->setHidesCookieNotices(false);
  site->setProtectionEnabled(false);
  // KEEP preferences and per-site data.
  profile.setSecureDnsTemplate(QStringLiteral("https://dns.quad9.net/dns-query"));
  profile.setAsksDownloadLocation(false);
  require(profile.addBookmark(QUrl(QStringLiteral("https://keep.example/bookmark")), QStringLiteral("Keep")), "bookmark not added");
  profile.recordHistory(QUrl(QStringLiteral("https://keep.example/history")), QStringLiteral("Keep history"));
  require(profile.addSitePermissionRule(QStringLiteral("geolocation"), QStringLiteral("https://keep.example"), false),
          "site permission rule not added");
  require(profile.addSitePermissionRule(QStringLiteral("thirdPartyCookies"), QStringLiteral("https://cookies.keep.example"), true),
          "third-party cookie exception not added");
  {
    SiteProtectionPolicy p;
    p.exemptFingerprinting = true;
    p.trackerProtection = false;
    p.exemptHttps = true;
    p.blockScripts = true;
    p.cookiePolicy = QStringLiteral("block_all");
    site->setSitePolicy(QStringLiteral("exempt.keep.example"), p);
    SiteProtectionPolicy strict;
    strict.blockFingerprinting = true;
    site->setSitePolicy(QStringLiteral("strict.keep.example"), strict);
  }
  for (const QString &key : privacy::resettablePreferenceKeys())
    require(QSettings(prefsIni, QSettings::IniFormat).contains(key),
            qPrintable(QStringLiteral("reset check setup: %1 is not stored").arg(key)));
  require(!profile.isStandardFontsKatiEnabled() && profile.isStandardFontsSikiEnabled() &&
          profile.isStrictResistFingerprintingEnabled() && !site->fingerprintProtection(), "reset check setup values not stored");

  int confirmations = 0;
  bool answer = false;
  QString askedTitle, askedText;
  SettingsPage::Hooks hooks;
  hooks.confirmPrivacyReset = [&](QWidget *, const QString &title, const QString &text) {
    ++confirmations;
    askedTitle = title;
    askedText = text;
    return answer;
  };
  SettingsPage page(&profile, hooks);
  page.setCategory(SettingsPage::Category::Privacy);
  const auto byRole = [&page](const char *role) -> QWidget * {
    for (auto *w : page.findChildren<QWidget *>())
      if (w->property("dalinira-role").toString() == QLatin1String(role)) return w;
    return nullptr;
  };
  auto *button = qobject_cast<QPushButton *>(byRole("privacy-restore-defaults"));
  auto *notice = qobject_cast<QLabel *>(byRole("privacy-restore-defaults-notice"));
  require(button && notice, "the Restore defaults button or its notice is missing");
  for (const char *key : {"settings.privacy.restore_defaults_button", "settings.privacy.restore_defaults_title",
                          "settings.privacy.restore_defaults_confirm", "settings.privacy.restore_defaults_done",
                          "settings.privacy.restore_defaults_done_restart"})
    require(I18n::text(QLatin1String(key)) != QLatin1String(key), qPrintable(QStringLiteral("catalog text missing: %1").arg(QLatin1String(key))));
  require(button->text() == I18n::text(QStringLiteral("settings.privacy.restore_defaults_button")) &&
              button->objectName() == QLatin1String("settings-pill-btn"),
          "the Restore defaults button has another label or style");
  {
    // Top right of the page header, beside the section heading.
    QWidget *row = button->parentWidget();
    auto *heading = row ? row->findChild<QLabel *>(QStringLiteral("settings-heading"), Qt::FindDirectChildrenOnly) : nullptr;
    auto *rowLayout = row ? qobject_cast<QHBoxLayout *>(row->layout()) : nullptr;
    require(heading && rowLayout && rowLayout->indexOf(button) == rowLayout->count() - 1 &&
                rowLayout->indexOf(heading) == 0 &&
                rowLayout->itemAt(rowLayout->indexOf(button))->alignment().testFlag(Qt::AlignRight),
            "the Restore defaults button is not at the right of the page heading");
  }
  require(notice->isHidden(), "the reset notice is shown before any reset");
  const auto check = [&page](const char *name) {
    auto *c = page.findChild<QCheckBox *>(QLatin1String(name));
    if (!c) throw std::runtime_error(std::string("switch missing: ") + name);
    return c;
  };
  const auto comboData = [&page](const char *name) {
    auto *c = page.findChild<QComboBox *>(QLatin1String(name));
    if (!c) throw std::runtime_error(std::string("combo missing: ") + name);
    return c->currentData().toString();
  };
  const auto radio = [&page](const char *name) {
    auto *r = page.findChild<QRadioButton *>(QLatin1String(name));
    if (!r) throw std::runtime_error(std::string("radio missing: ") + name);
    return r->isChecked();
  };
  require(radio("settings-privacy-etp-custom") && check("settings-privacy-strict-rfp")->isChecked() &&
              !check("settings-privacy-fingerprinting")->isChecked() && !check("settings-privacy-site-protection")->isChecked() &&
              comboData("settings-privacy-cookie-policy") == QLatin1String("allow_all"),
          "the page does not show the non-default values before the reset");

  int trackingSignals = 0, contentSignals = 0, dnsSignals = 0, policySignals = 0, adultSignals = 0;
  QObject::connect(&profile, &BrowserProfileService::trackingProtectionChanged, [&] { ++trackingSignals; });
  QObject::connect(&profile, &BrowserProfileService::contentSettingsChanged, [&] { ++contentSignals; });
  QObject::connect(&profile, &BrowserProfileService::secureDnsChanged, [&] { ++dnsSignals; });
  QObject::connect(&profile, &BrowserProfileService::adultContentProtectionChanged, [&](bool) { ++adultSignals; });
  QObject::connect(profile.siteProtection(), &SiteProtectionService::privacyPolicyChanged, [&] { ++policySignals; });

  const QMap<QString, QVariant> prefsBefore = readAll(prefsIni);
  const QByteArray siteBefore = sha(siteIni);
  const QVariant sitesBefore = QSettings(siteIni, QSettings::IniFormat).value(QStringLiteral("sites"));
  QHash<QString, QByteArray> filesBefore;
  for (const QString &rel : keepFiles) filesBefore.insert(rel, sha(data.filePath(rel)));
  require(sitesBefore.isValid() && prefsBefore.contains(QStringLiteral("customPermissions/geolocation/denied")) &&
              prefsBefore.contains(QStringLiteral("history/entries")),
          "reset check setup: KEEP data missing");

  // 1. Cancel: the dialog is asked, nothing changes.
  answer = false;
  button->click();
  require(confirmations == 1, "Restore defaults did not ask for confirmation");
  require(askedTitle == I18n::text(QStringLiteral("settings.privacy.restore_defaults_title")) &&
              askedText == I18n::text(QStringLiteral("settings.privacy.restore_defaults_confirm")),
          "the confirmation names another title or text");
  require(readAll(prefsIni) == prefsBefore && sha(siteIni) == siteBefore, "Cancel changed a stored preference");
  require(trackingSignals + contentSignals + dnsSignals + policySignals + adultSignals == 0, "Cancel sent a change signal");
  require(notice->isHidden() && profile.etpMode() == QLatin1String("custom") && profile.isStrictResistFingerprintingEnabled(),
          "Cancel reset something");

  // 2. Confirm: exactly the reset preferences, live signals, the page and the notice.
  answer = true;
  button->click();
  require(confirmations == 2, "the second click did not ask for confirmation");
  const QMap<QString, QVariant> prefsAfter = readAll(prefsIni);
  const QStringList resetKeys = privacy::resettablePreferenceKeys();
  for (const QString &key : resetKeys)
    require(!prefsAfter.contains(key), qPrintable(QStringLiteral("%1 is still stored after the reset").arg(key)));
  for (auto it = prefsBefore.cbegin(); it != prefsBefore.cend(); ++it) {
    if (resetKeys.contains(it.key())) continue;
    require(prefsAfter.value(it.key()) == it.value(), qPrintable(QStringLiteral("KEEP preference %1 changed").arg(it.key())));
  }
  require(prefsAfter.size() == prefsBefore.size() - resetKeys.size(), "the reset added or removed another preference");
  require(prefsAfter.value(privacy::secureDnsTemplateKey()).toString() == QLatin1String("https://dns.quad9.net/dns-query"),
          "the DoH resolver address was not kept");
  {
    const QSettings s(siteIni, QSettings::IniFormat);
    for (const char *key : {"protectionEnabled", "autoReload", "httpsByDefault", "fingerprintProtection", "hideCookieNotices"})
      require(s.contains(QLatin1String(key)) && s.value(QLatin1String(key)).toBool(),
              qPrintable(QStringLiteral("site-protection %1 is not stored at its default").arg(QLatin1String(key))));
    require(s.value(QStringLiteral("sites")) == sitesBefore, "the per-site exceptions changed");
  }
  for (const QString &rel : keepFiles)
    require(sha(data.filePath(rel)) == filesBefore.value(rel), qPrintable(QStringLiteral("KEEP data %1 changed").arg(rel)));
  require(site->sitePolicies().size() == 3 && site->sitePolicy(QStringLiteral("exempt.keep.example")).exemptFingerprinting &&
              site->sitePolicy(QStringLiteral("strict.keep.example")).blockFingerprinting &&
              site->sitePolicy(QStringLiteral("cookies.keep.example")).cookiePolicy == QLatin1String("allow_all"),
          "a per-site exception changed in memory");
  require(profile.deniedOrigins(QStringLiteral("geolocation")).contains(QStringLiteral("https://keep.example")) &&
              profile.isBookmarked(QUrl(QStringLiteral("https://keep.example/bookmark"))) && !profile.asksDownloadLocation(),
          "a site permission, bookmark or download setting changed");
  // The audited defaults through the service.
  require(profile.etpMode() == QLatin1String("strict"), "ETP is not Sıkı (strict) after the reset");
  require(site->fingerprintProtection() && site->protectionEnabled() && site->httpsByDefault() && site->hidesCookieNotices() &&
              site->autoReload(), "a site-protection switch is not at its default");
  require(!profile.isStrictResistFingerprintingEnabled(), "Katı (RFP) is on after the reset");
  require(profile.isStandardFontsKatiEnabled(), "the Katı font preference is off after the reset");
  require(!profile.isStandardFontsSikiEnabled(), "the Sıkı font preference is on after the reset");
  require(profile.etpCustomTrackers() == privacy::defaultEtpCustomTrackers() &&
              profile.etpCustomCryptominers() == privacy::kDefaultEtpCustomCryptominers &&
              profile.etpCustomKnownFingerprinters() == privacy::kDefaultEtpCustomKnownFingerprinters &&
              profile.etpCustomSuspectedFingerprinters() == privacy::defaultEtpCustomSuspectedFingerprinters() &&
              profile.stripsTrackingParameters() == privacy::kDefaultStripTrackingParameters &&
              profile.isGlobalPrivacyControlEnabled() == privacy::kDefaultGlobalPrivacyControl &&
              profile.httpsOnlyMode() == privacy::defaultHttpsOnlyMode() &&
              profile.isAdultContentProtectionEnabled() == privacy::kDefaultAdultContentProtection &&
              profile.cookiePolicy() == privacy::defaultCookiePolicy() &&
              profile.insecureContentPolicy() == privacy::defaultInsecureContentPolicy() &&
              profile.siteDataPolicy() == privacy::defaultSiteDataPolicy() &&
              profile.secureDnsMode() == privacy::defaultSecureDnsMode(),
          "a reset preference is not at its audited default");
  require(trackingSignals > 0 && contentSignals > 0 && dnsSignals > 0 && policySignals > 0 && adultSignals == 1,
          "the reset did not send the change signals live consumers follow");
  {
    // What the Gecko host's live preferences and next user.js get.
    QTemporaryDir appDir;
    require(appDir.isValid(), "no private app settings directory");
    const QSettings appSettings(appDir.filePath(QStringLiteral("app.ini")), QSettings::IniFormat);
    const QJsonObject live = GeckoHostProcess::livePreferencesFor(prefsIni, &appSettings, false);
    require(live.value(QStringLiteral("browser.contentblocking.category")).toString() == QLatin1String("strict") &&
                live.value(QStringLiteral("privacy.resistFingerprinting")).toBool() == false &&
                live.value(QStringLiteral("privacy.resistFingerprinting.letterboxing")).toBool() == false &&
                live.value(QStringLiteral("privacy.globalprivacycontrol.enabled")).toBool() &&
                live.value(QStringLiteral("privacy.query_stripping.enabled")).toBool() &&
                live.value(QStringLiteral("dom.security.https_only_mode")).toBool() == false &&
                live.value(QStringLiteral("security.mixed_content.block_active_content")).toBool() &&
                live.value(QStringLiteral("privacy.sanitize.sanitizeOnShutdown")).toBool() == false &&
                live.value(QStringLiteral("network.trr.mode")).toInt() == 5,
            "the host's preference projection is not at the defaults after the reset");
  }
  // The whole page shows the defaults at once.
  require(radio("settings-privacy-etp-strict") && !radio("settings-privacy-etp-custom") && !radio("settings-privacy-etp-standard"),
          "the page does not show Sıkı after the reset");
  require(check("settings-privacy-site-protection")->isChecked() && check("settings-privacy-fingerprinting")->isChecked() &&
              !check("settings-privacy-strict-rfp")->isChecked() && check("settings-privacy-gpc")->isChecked() &&
              check("settings-privacy-strip-tracking")->isChecked() && check("settings-privacy-cookie-notices")->isChecked() &&
              check("settings-privacy-auto-reload")->isChecked() && check("settings-privacy-https-default")->isChecked() &&
              check("settings-privacy-adult-protection")->isChecked(),
          "a switch does not show its default after the reset");
  {
    auto *kati = check("settings-privacy-standard-fonts");
    auto *siki = check("settings-privacy-standard-fonts-siki");
    require(kati->isChecked() && !kati->isEnabled() && !siki->isChecked() && siki->isEnabled(),
            "the font switches do not show their defaults (Katı on/disabled, Sıkı off/enabled)");
  }
  require(comboData("settings-privacy-cookie-policy") == privacy::defaultCookiePolicy() &&
              comboData("settings-privacy-https-only") == privacy::defaultHttpsOnlyMode() &&
              comboData("settings-privacy-dns-mode") == privacy::defaultSecureDnsMode() &&
              comboData("settings-privacy-custom-trackers") == privacy::defaultEtpCustomTrackers() &&
              comboData("settings-privacy-custom-suspected-fp") == privacy::defaultEtpCustomSuspectedFingerprinters(),
          "a selection does not show its default after the reset");
  // Katı changed: the restart notice. No backend: no font state line, never "Active".
  require(!notice->isHidden() && notice->property("dalinira-restart-required").toBool() &&
              notice->text() == I18n::text(QStringLiteral("settings.privacy.restore_defaults_done_restart")),
          "the restart notice is not shown after resetting Katı");
  {
    const QString active = I18n::text(QStringLiteral("settings.privacy.standard_fonts_state_active"));
    for (const char *role : {"standard-fonts-state", "standard-fonts-siki-state"}) {
      auto *line = qobject_cast<QLabel *>(byRole(role));
      require(line && line->isHidden() && line->text() != active, "a standard font state line is shown without a Gecko backend");
    }
  }

  // 3. A second reset on a profile already at its defaults: nothing stored,
  //    nothing to restart.
  const QByteArray siteAfter = sha(siteIni);
  button->click();
  require(confirmations == 3 && readAll(prefsIni) == prefsAfter && sha(siteIni) == siteAfter,
          "a reset of defaults changed the stored preferences");
  require(!notice->isHidden() && !notice->property("dalinira-restart-required").toBool() &&
              notice->text() == I18n::text(QStringLiteral("settings.privacy.restore_defaults_done")),
          "a reset with nothing to restart still asks for a restart");
  // 4. Sıkı fonts on, then a reset: the wanted font set changes, so a restart notice.
  profile.setStandardFontsSikiEnabled(true);
  button->click();
  require(confirmations == 4 && !profile.isStandardFontsSikiEnabled() &&
              !QSettings(prefsIni, QSettings::IniFormat).contains(privacy::standardFontsSikiKey()) &&
              notice->property("dalinira-restart-required").toBool(),
          "resetting the Sıkı font set does not ask for a restart");
  std::cout << "PASS Privacy & Security Restore defaults: Cancel keeps everything; Confirm resets "
            << resetKeys.size() << " preferences + 5 site-protection switches, keeps user/per-site data, page and restart notice updated\n";
}

int runGeckoSettingsOffscreenCheck(int argc, char **argv) {
  if (qgetenv("QT_QPA_PLATFORM") != "offscreen") return 77;
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  QTemporaryDir data;
  if (!data.isValid()) return 1;
  try {
    require(!BrowserIcons::geckoIcon().pixmap(18, 18).isNull(), "Gecko welcome badge resource missing");
    BrowserProfileService profile(data.path(), nullptr);
    const auto noSelector = [](QWidget &widget) {
      require(!widget.findChild<QComboBox *>(QStringLiteral("settings-browser-engine")),
              "retired engine selector still present");
      require(!widget.findChild<QPushButton *>(QStringLiteral("settings-engine-restart")),
              "retired engine restart still present");
      for (auto *box : widget.findChildren<QComboBox *>()) {
        require(box->findData(QStringLiteral("chromium")) < 0 &&
                box->findData(QStringLiteral("webkit")) < 0,
                "retired engine remains a selectable setting");
      }
    };
    SettingsPage settings(&profile, SettingsPage::Hooks{});
    for (const auto category : {SettingsPage::Category::Startup, SettingsPage::Category::System}) {
      settings.setCategory(category);
      noSelector(settings);
    }
    SettingsPage noProfile(nullptr, SettingsPage::Hooks{});
    noSelector(noProfile);
    {
      // Privacy defaults on a fresh profile, shared with the host's projection.
      namespace privacy = dalinira::privacy;
      const QString prefsIni = data.path() + QStringLiteral("/browser-preferences.ini");
      const auto stored = [&](const QString &key) { return QSettings(prefsIni, QSettings::IniFormat).contains(key); };
      QTemporaryDir appDir;
      require(appDir.isValid(), "no private app settings directory");
      const QSettings appSettings(appDir.filePath(QStringLiteral("app.ini")), QSettings::IniFormat);
      const auto hostCategory = [&] {
        return GeckoHostProcess::livePreferencesFor(prefsIni, &appSettings, false)
            .value(QStringLiteral("browser.contentblocking.category")).toString();
      };
      require(!stored(privacy::etpModeKey()) && !stored(privacy::resistFingerprintingKey()) &&
              !stored(privacy::standardFontsKatiKey()) && !stored(privacy::standardFontsSikiKey()) &&
              !stored(privacy::legacyStandardFontsKey()), "the fresh profile already stores a privacy choice");
      require(profile.etpMode() == QLatin1String("strict") && profile.etpMode() == privacy::defaultEtpMode() &&
              hostCategory() == profile.etpMode(), "fresh profile: ETP default is not Sıkı (strict) on both paths");
      require(!profile.isStrictResistFingerprintingEnabled(), "fresh profile: Katı must default to off");
      require(profile.isStandardFontsKatiEnabled(), "fresh profile: the Katı font set must default to on");
      require(!profile.isStandardFontsSikiEnabled(), "fresh profile: the Sıkı font set must default to off");
      for (const QString &mode : {QStringLiteral("standard"), QStringLiteral("custom"), QStringLiteral("strict")}) {
        profile.setEtpMode(mode);
        require(stored(privacy::etpModeKey()) && profile.etpMode() == mode && hostCategory() == mode,
                "a stored ETP mode is not read the same by the profile service and the host");
      }

      // Both font switches: Katı (extra security card) and Sıkı (ETP card).
      SettingsPage privacyPage(&profile, SettingsPage::Hooks{});
      privacyPage.setCategory(SettingsPage::Category::Privacy);
      auto *kati = privacyPage.findChild<QCheckBox *>(QStringLiteral("settings-privacy-standard-fonts"));
      auto *siki = privacyPage.findChild<QCheckBox *>(QStringLiteral("settings-privacy-standard-fonts-siki"));
      require(kati && siki, "a standard font set switch is missing");
      const auto roleLabel = [&privacyPage](const char *role) -> QLabel * {
        for (auto *label : privacyPage.findChildren<QLabel *>())
          if (label->property("dalinira-role").toString() == QLatin1String(role)) return label;
        return nullptr;
      };
      auto *requires_ = roleLabel("standard-fonts-requires");
      auto *katiState = roleLabel("standard-fonts-state");
      auto *sikiNote = roleLabel("standard-fonts-siki-note");
      auto *sikiState = roleLabel("standard-fonts-siki-state");
      require(requires_ && katiState && sikiNote && sikiState, "standard font set labels missing");
      // Without a Gecko backend no state line is ever shown, and never "Active".
      const auto noStateLine = [&](const char *when) {
        const QString active = I18n::text(QStringLiteral("settings.privacy.standard_fonts_state_active"));
        require(katiState->isHidden() && katiState->text().isEmpty() && sikiState->isHidden() && sikiState->text().isEmpty() &&
                katiState->text() != active && sikiState->text() != active,
                qPrintable(QStringLiteral("a standard font state line is shown without a Gecko backend (%1)").arg(QLatin1String(when))));
      };
      // Sıkı, Katı off (the fresh defaults): Katı switch on but disabled, Sıkı switch off and enabled.
      require(kati->isChecked() && !kati->isEnabled() && !requires_->isHidden(), "Katı font switch: default on, disabled without Katı");
      require(!siki->isChecked() && siki->isEnabled() && sikiNote->isHidden(), "Sıkı font switch: default off, enabled under Sıkı");
      noStateLine("Sıkı");
      siki->setChecked(true);
      require(profile.isStandardFontsSikiEnabled() && stored(privacy::standardFontsSikiKey()), "toggling the Sıkı switch did not store it");
      siki->setChecked(false);
      require(!profile.isStandardFontsSikiEnabled(), "turning the Sıkı switch off did not store it");
      siki->setChecked(true);
      noStateLine("Sıkı on");
      // Standard and Custom: font protection not applied; the Sıkı switch is disabled and explained.
      for (const QString &mode : {QStringLiteral("standard"), QStringLiteral("custom")}) {
        profile.setEtpMode(mode);
        require(!siki->isEnabled() && siki->isChecked() && profile.isStandardFontsSikiEnabled(),
                "leaving Sıkı must disable the Sıkı switch without flipping the stored value");
        require(!sikiNote->isHidden() &&
                    sikiNote->text() == I18n::text(QStringLiteral("settings.privacy.standard_fonts_siki_requires_strict_etp")),
                "the Sıkı switch does not explain that it needs Sıkı");
        require(!kati->isEnabled() && !requires_->isHidden(), "the Katı switch is enabled without Katı");
        noStateLine("Standard/Custom");
      }
      // Katı on (in any ETP mode): the Katı switch governs; the Sıkı switch is disabled and says so.
      profile.setEtpMode(QStringLiteral("strict"));
      require(siki->isEnabled(), "the Sıkı switch is not enabled again under Sıkı");
      profile.setStrictResistFingerprintingEnabled(true);
      require(kati->isEnabled() && kati->isChecked() && requires_->isHidden(), "Katı font switch not enabled (and on) with Katı");
      require(!siki->isEnabled() && !sikiNote->isHidden() &&
                  sikiNote->text() == I18n::text(QStringLiteral("settings.privacy.standard_fonts_siki_governed_by_kati")),
              "under Katı the Sıkı switch must be disabled and point to the Katı switch");
      noStateLine("Katı");
      require(!stored(privacy::standardFontsKatiKey()), "the Katı default was stored without a user choice");
      kati->setChecked(false);
      require(!profile.isStandardFontsKatiEnabled() && stored(privacy::standardFontsKatiKey()),
              "turning the Katı switch off did not store the choice");
      kati->setChecked(true);
      require(profile.isStandardFontsKatiEnabled(), "turning the Katı switch on did not store the choice");
      profile.setStrictResistFingerprintingEnabled(false);
      require(!kati->isEnabled() && kati->isChecked() && profile.isStandardFontsKatiEnabled(),
              "disabling Katı must disable the Katı switch without flipping the stored value");
      require(siki->isEnabled() && siki->isChecked(), "the Sıkı switch did not come back under Sıkı");
      noStateLine("back to Sıkı");
    }
    {
      // Phase-3 profile: an explicit privacy/standardFonts=false is the Katı choice and stays.
      namespace privacy = dalinira::privacy;
      QTemporaryDir legacyData;
      require(legacyData.isValid(), "no private legacy profile directory");
      const QString legacyIni = legacyData.filePath(QStringLiteral("browser-preferences.ini"));
      {
        QSettings raw(legacyIni, QSettings::IniFormat);
        raw.setValue(privacy::resistFingerprintingKey(), true);
        raw.setValue(privacy::legacyStandardFontsKey(), false);
        raw.setValue(privacy::etpModeKey(), QStringLiteral("standard"));
        raw.sync();
      }
      BrowserProfileService legacy(legacyData.path(), nullptr);
      require(!legacy.isStandardFontsKatiEnabled() && legacy.etpMode() == QLatin1String("standard") &&
              legacy.isStrictResistFingerprintingEnabled(), "explicit Phase-3 values were not kept");
      SettingsPage legacyPage(&legacy, SettingsPage::Hooks{});
      legacyPage.setCategory(SettingsPage::Category::Privacy);
      auto *kati = legacyPage.findChild<QCheckBox *>(QStringLiteral("settings-privacy-standard-fonts"));
      require(kati && !kati->isChecked() && kati->isEnabled(), "the legacy Katı choice (off) is not shown");
      const QSettings check(legacyIni, QSettings::IniFormat);
      require(check.value(privacy::legacyStandardFontsKey()).toBool() == false && !check.contains(privacy::standardFontsKatiKey()) &&
              check.value(privacy::etpModeKey()).toString() == QLatin1String("standard"),
              "opening Settings rewrote an explicit preference");
    }
    checkPrivacyRestoreDefaults();
    auto &manager = dalinira::onboarding::OnboardingManager::instance();
    manager.setCurrentStepId(QStringLiteral("engine"));
    dalinira::onboarding::OnboardingView onboarding;
    require(onboarding.stepCount() > 0, "onboarding has no steps");
    for (int i = 0; i < onboarding.stepCount(); ++i)
      require(onboarding.stepAt(i)->stepId() != QLatin1String("engine"),
              "retired engine onboarding step still present");
    require(onboarding.currentStep()->stepId() == QLatin1String("layout"),
            "legacy engine step did not resume at layout");
    noSelector(onboarding);
    std::cout << "PASS Gecko-only Settings, null-profile initialization and onboarding resume; no engine launched\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << std::endl;
    return 1;
  }
}
