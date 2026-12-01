// Security regression baseline, Phase A (test-only, no production change).
// Records what DaliNira does now against the secure behaviour, per
// security_baseline.h: the adult-content protection switch and blocklist
// (runtime blocking: gecko_browser_window_test --adult-content), how DaliNira's
// own requests (Qt) and GIO network paths in DaliNira's process pick a proxy
// and what happens when it fails, and yt-dlp. The Gecko engine's own proxy and
// WebRTC containment is covered by browser-gecko-security-baseline-*.
//
// Every mode that can touch a network runs only under security_netns_run.sh,
// and checks the isolation itself before starting: only lo and a dummy device
// with no peer, names from a private /etc/hosts. Nothing can leave the machine.
//
// Modes:
//   --adult-store                  the adult-content protection switch and its blocklist
//   --proxy qt|gio                 proxy sources and failover, one child process per scenario
//   --proxy-case CLIENT SCENARIO   one scenario (internal)
//   --qt-services                  DaliNira's own background requests through Qt
//   --ytdlp-proxy                  the proxy reaching the yt-dlp helper

// GLib before Qt: its headers use "signals" as an identifier.
#if defined(DALINIRA_HAS_GIO)
#include <gio/gio.h>
#endif

#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QNetworkAccessManager>
#include <QNetworkDatagram>
#include <QNetworkInterface>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>
#include <QUdpSocket>

#include <functional>
#include <iostream>
#include <memory>
#include <sys/socket.h>
#include <signal.h>
#include <unistd.h>

#include "browser_window.h"
#include "core/adult_content_protection.h"
#include "core/application_identity.h"
#include "core/browser_profile_service.h"
#include "core/gio_proxy_resolver.h"
#include "core/proxy_policy.h"
#include "core/search_suggestion_service.h"
#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_performance_manager.h"
#include "downloads/local_media_player_page.h"
#include "downloads/general_download_manager.h"
#include "downloads/local_media_routing.h"
#include "downloads/media_download_service.h"
#include "engine/engine_backend.h"
#include "engine/engine_storage_manager.h"
#include "newtab/new_tab_scheme.h"
#include "session/session_store.h"
#include "translate/providers/libretranslate_provider.h"
#include "security_baseline.h"

namespace {

using security_baseline::Expect;
using security_baseline::Recorder;

constexpr quint16 kSinkPort = 8080, kRecorderPort = 3128, kDeadPort = 9, kStunPort = 3478, kPagesPort = 8081;
const char *const kFixtureIp = "198.51.100.1";

QString fixtureHost(const char *label) { return QStringLiteral("%1.dalinira-egress.test").arg(QLatin1String(label)); }
QString fixtureUrl(const char *scheme, const char *label, quint16 port, const QString &path) {
  return QStringLiteral("%1://%2:%3%4").arg(QLatin1String(scheme), fixtureHost(label)).arg(port).arg(path);
}

bool waitUntil(const std::function<bool()> &condition, int timeoutMs) {
  QElapsedTimer timer;
  timer.start();
  while (!condition()) {
    if (timer.elapsed() > timeoutMs) return false;
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(5);
  }
  return true;
}
void pause(int ms) {
  QElapsedTimer t;
  t.start();
  waitUntil([&] { return t.elapsed() >= ms; }, ms + 1000);
}

// The isolation, checked from inside: started by the wrapper, only lo and
// dummy0, every route on dummy0, names from files only, a real name does not
// resolve.
bool isolated(QString *why) {
  if (qEnvironmentVariable("DALINIRA_SECURITY_NETNS") != QLatin1String("1")) {
    *why = QStringLiteral("not started by security_netns_run.sh");
    return false;
  }
  QStringList names;
  for (const QNetworkInterface &i : QNetworkInterface::allInterfaces()) names << i.name();
  names.sort();
  if (names != QStringList{QStringLiteral("dummy0"), QStringLiteral("lo")}) {
    *why = QStringLiteral("interfaces ") + names.join(QLatin1Char(','));
    return false;
  }
  QFile routes(QStringLiteral("/proc/net/route"));
  if (!routes.open(QIODevice::ReadOnly)) { *why = QStringLiteral("no route table"); return false; }
  const QList<QByteArray> lines = routes.readAll().split('\n');
  for (int i = 1; i < lines.size(); ++i)
    if (!lines[i].trimmed().isEmpty() && !lines[i].startsWith("dummy0")) { *why = QStringLiteral("route ") + QString::fromLatin1(lines[i]); return false; }
  QFile nss(QStringLiteral("/etc/nsswitch.conf"));
  if (!nss.open(QIODevice::ReadOnly) || !nss.readAll().split('\n').contains("hosts: files")) { *why = QStringLiteral("nsswitch"); return false; }
  if (QHostInfo::fromName(QStringLiteral("example.com")).error() == QHostInfo::NoError) { *why = QStringLiteral("a real name resolved"); return false; }
  return true;
}
int refuse(const QString &why) {
  std::cout << "ISOLATION-REFUSED " << why.toStdString() << std::endl;
  return 1;
}

// Fixture servers on 198.51.100.1, in the process that runs the scenario:
// - the sink takes every direct connection: an HTTP request line ("GET /x"),
//   or "tls <ClientHello>" (it names the server), or "connect" for a bare TCP
//   connection that sent nothing;
// - the recorder is an HTTP proxy that notes each request line and then
//   resets the connection (a failing proxy that is reachable);
// - port 9 is closed (a dead proxy);
// - a UDP socket on the STUN port counts datagrams (WebRTC).
struct Fixture {
  QTcpServer sink, sink443, recorder;
  QUdpSocket stun;
  QList<QByteArray> sinkRequests, proxyLines;
  int sinkConnections = 0, datagrams = 0;
  int wsBytes = 0;  // frames received on the sink's WebSocket endpoint (/rt/ws)
  bool start() {
    const QHostAddress address(QString::fromLatin1(kFixtureIp));
    if (!sink.listen(address, kSinkPort) || !sink443.listen(address, 443) || !recorder.listen(address, kRecorderPort) ||
        !stun.bind(address, kStunPort))
      return false;
    for (QTcpServer *server : {&sink, &sink443})
      QObject::connect(server, &QTcpServer::newConnection, server, [this, server] {
        while (QTcpSocket *socket = server->nextPendingConnection()) {
          ++sinkConnections;
          auto buffer = std::make_shared<QByteArray>();
          auto recorded = std::make_shared<bool>(false);
          auto websocket = std::make_shared<bool>(false);
          QObject::connect(socket, &QTcpSocket::disconnected, socket, [this, recorded] {
            if (!*recorded) sinkRequests.append("connect");
          });
          QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer, recorded, websocket] {
            if (*websocket) {
              wsBytes += int(socket->readAll().size());
              return;
            }
            *buffer += socket->readAll();
            if (buffer->startsWith('\x16')) {
              const int length = buffer->size() >= 5 ? (uchar(buffer->at(3)) << 8 | uchar(buffer->at(4))) : 1 << 20;
              if (buffer->size() < 5 + length && buffer->size() < 65536) return;
              *recorded = true;
              sinkRequests.append("tls " + *buffer);
              socket->abort();
              return;
            }
            if (!buffer->contains("\r\n\r\n")) return;
            *recorded = true;
            sinkRequests.append(buffer->left(buffer->indexOf("\r\n")));
            const QByteArray body = "<!doctype html><title>egress-sink</title>direct";
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " + QByteArray::number(body.size()) +
                          "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
          });
        }
      });
    QObject::connect(&recorder, &QTcpServer::newConnection, &recorder, [this] {
      while (QTcpSocket *socket = recorder.nextPendingConnection()) {
        auto buffer = std::make_shared<QByteArray>();
        QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer] {
          *buffer += socket->readAll();
          if (!buffer->contains("\r\n")) return;
          proxyLines.append(buffer->left(buffer->indexOf("\r\n")));
          const linger reset{1, 0};
          ::setsockopt(int(socket->socketDescriptor()), SOL_SOCKET, SO_LINGER, &reset, sizeof reset);
          socket->abort();
        });
      }
    });
    QObject::connect(&stun, &QUdpSocket::readyRead, &stun, [this] {
      while (stun.hasPendingDatagrams()) {
        stun.receiveDatagram();
        ++datagrams;
      }
    });
    return true;
  }
  bool sinkSaw(const QByteArray &needle) const {
    for (const QByteArray &r : sinkRequests) if (!r.startsWith("tls ") && r.contains(needle)) return true;
    return false;
  }
  bool sinkSawTls(const QString &host) const {
    for (const QByteArray &r : sinkRequests) if (r.startsWith("tls ") && r.contains(host.toLatin1())) return true;
    return false;
  }
  bool proxySaw(const QString &needle) const {
    for (const QByteArray &l : proxyLines) if (l.contains(needle.toLatin1())) return true;
    return false;
  }
  QJsonObject facts() const {
    QJsonArray sinkLog, proxyLog;
    for (const QByteArray &r : sinkRequests) sinkLog.append(QString::fromLatin1(r.startsWith("tls ") ? QByteArray("tls") : r));
    for (const QByteArray &l : proxyLines) proxyLog.append(QString::fromLatin1(l));
    return {{"sink", sinkLog}, {"sinkConnections", sinkConnections}, {"proxy", proxyLog}, {"stunDatagrams", datagrams}};
  }
};

// ---------------------------------------------------------------------------
// Proxy scenarios. Each runs in its own child process (libproxy, GIO and Qt
// read the proxy configuration once), with its own HOME holding the KDE or
// GNOME files the scenario needs.

struct Scenario {
  const char *id;
  QList<QPair<QString, QString>> env;
  QByteArray kioslaverc;  // $XDG_CONFIG_HOME/kioslaverc
  QByteArray gsettings;   // $XDG_CONFIG_HOME/glib-2.0/settings/keyfile (GSETTINGS_BACKEND=keyfile)
  QByteArray prefs = {};  // DaliNira's browser-preferences.ini ([network])
};

const QString kDead = QStringLiteral("http://198.51.100.1:9");
const QString kRecorder = QStringLiteral("http://198.51.100.1:3128");

QList<Scenario> scenarios() {
  const QByteArray pacFile = "file://@HOME@/proxy.pac";
  const QByteArray pacDead = "http://198.51.100.1:9/proxy.pac";
  const QByteArray pacProxy = "file://@HOME@/proxy-recorder.pac";
  const QByteArray pacThrows = "file://@HOME@/proxy-throws.pac";
  const QByteArray pacOversize = "file://@HOME@/proxy-oversize.pac";
  const auto kde = [](const QByteArray &body) { return QByteArray("[Proxy Settings]\n") + body; };
  const auto gnome = [](const QByteArray &body) { return body; };
  using Env = QList<QPair<QString, QString>>;
  // The variables a real Plasma 6 / GNOME session sets (engines pick the
  // desktop's proxy reader from them).
  const auto kdeSession = [](Env env) {
    env << qMakePair(QStringLiteral("XDG_CURRENT_DESKTOP"), QStringLiteral("KDE")) << qMakePair(QStringLiteral("XDG_SESSION_DESKTOP"), QStringLiteral("KDE"))
        << qMakePair(QStringLiteral("KDE_FULL_SESSION"), QStringLiteral("true")) << qMakePair(QStringLiteral("KDE_SESSION_VERSION"), QStringLiteral("6"))
        << qMakePair(QStringLiteral("DESKTOP_SESSION"), QStringLiteral("plasma"));
    return env;
  };
  const auto gnomeSession = [] {
    return Env{{"XDG_CURRENT_DESKTOP", QStringLiteral("GNOME")}, {"XDG_SESSION_DESKTOP", QStringLiteral("gnome")},
               {"DESKTOP_SESSION", QStringLiteral("gnome")}, {"GSETTINGS_BACKEND", QStringLiteral("keyfile")}};
  };
  return {
      {"none", {}, {}, {}},
      {"env-proxy", Env{{"http_proxy", kRecorder}, {"https_proxy", kRecorder}}, {}, {}},
      {"env-dead", Env{{"http_proxy", kDead}, {"https_proxy", kDead}}, {}, {}},
      {"env-http-only-dead", Env{{"http_proxy", kDead}}, {}, {}},
      {"env-socks5-dead", Env{{"all_proxy", QStringLiteral("socks5://198.51.100.1:9")}}, {}, {}},
      {"env-https-scheme-dead", Env{{"http_proxy", QStringLiteral("https://198.51.100.1:9")}, {"https_proxy", QStringLiteral("https://198.51.100.1:9")}}, {}, {}},
      {"env-no-proxy", Env{{"http_proxy", kDead}, {"https_proxy", kDead}, {"no_proxy", fixtureHost("service")}}, {}, {}},
      {"env-dead-on-kde", kdeSession(Env{{"http_proxy", kDead}, {"https_proxy", kDead}}), {}, {}},
      {"kde-dead-space", kdeSession({}),
       kde("ProxyType=1\nhttpProxy=http://198.51.100.1 9\nhttpsProxy=http://198.51.100.1 9\nNoProxyFor=\n"), {}},
      {"kde-dead-colon", kdeSession({}),
       kde("ProxyType=1\nhttpProxy=http://198.51.100.1:9\nhttpsProxy=http://198.51.100.1:9\nNoProxyFor=\n"), {}},
      {"kde-pac-direct", kdeSession({}), kde("ProxyType=2\nProxy Config Script=" + pacFile + "\n"), {}},
      {"kde-pac-unreachable", kdeSession({}), kde("ProxyType=2\nProxy Config Script=" + pacDead + "\n"), {}},
      {"gnome-dead", gnomeSession(), {},
       gnome("[system/proxy]\nmode='manual'\n[system/proxy/http]\nhost='198.51.100.1'\nport=9\n[system/proxy/https]\nhost='198.51.100.1'\nport=9\n")},
      {"gnome-pac-direct", gnomeSession(), {},
       gnome("[system/proxy]\nmode='auto'\nautoconfig-url='" + pacFile + "'\n")},
      {"gnome-pac-unreachable", gnomeSession(), {},
       gnome("[system/proxy]\nmode='auto'\nautoconfig-url='" + pacDead + "'\n")},
      // Round 9: a PAC the client must actually use (the recorder only).
      {"kde-pac-proxy", kdeSession({}), kde("ProxyType=2\nProxy Config Script=" + pacProxy + "\n"), {}},
      {"gnome-pac-proxy", gnomeSession(), {}, gnome("[system/proxy]\nmode='auto'\nautoconfig-url='" + pacProxy + "'\n")},
      // An untrusted PAC that fails: an exception; one over the PAC size limit.
      {"kde-pac-throws", kdeSession({}), kde("ProxyType=2\nProxy Config Script=" + pacThrows + "\n"), {}},
      {"kde-pac-oversize", kdeSession({}), kde("ProxyType=2\nProxy Config Script=" + pacOversize + "\n"), {}},
      // "Require a proxy": a PAC's DIRECT is never permission (decision 2).
      {"require-kde-pac-direct", kdeSession({}), kde("ProxyType=2\nProxy Config Script=" + pacFile + "\n"), {},
       "[network]\nrequireProxy=true\n"},
      {"require-gnome-pac-direct", gnomeSession(), {}, gnome("[system/proxy]\nmode='auto'\nautoconfig-url='" + pacFile + "'\n"),
       "[network]\nrequireProxy=true\n"},
      // DaliNira's own setting over the environment: an explicit Direct, a manual proxy.
      {"dalinira-direct", Env{{"http_proxy", kDead}, {"https_proxy", kDead}}, {}, {}, "[network]\nproxyMode=direct\n"},
      {"dalinira-manual-proxy", {}, {}, {}, "[network]\nproxyMode=manual\nproxy=http://198.51.100.1:3128\n"},
  };
}

// The child's observations, as one "RESULT {json}" line.
void emitResult(const QJsonObject &result) {
  std::cout << "RESULT " << QJsonDocument(result).toJson(QJsonDocument::Compact).constData() << std::endl;
}

QJsonObject observe(const Fixture &f, const char *client) {
  const QString c = QString::fromLatin1(client);
  QJsonObject o = f.facts();
  o.insert("directServiceHttp", f.sinkSaw(("GET /" + c + "/service-http").toLatin1()));
  o.insert("directPageHttp", f.sinkSaw(("GET /" + c + "/page-http").toLatin1()));
  o.insert("directServiceHttps", f.sinkSawTls(fixtureHost("service")));
  o.insert("proxiedServiceHttp", f.proxySaw(fixtureUrl("http", "service", kSinkPort, QStringLiteral("/") + c + QStringLiteral("/service-http"))));
  o.insert("proxiedServiceHttps", f.proxySaw(QStringLiteral("CONNECT %1:%2").arg(fixtureHost("service")).arg(kSinkPort)));
  return o;
}

int runQtCase() {
  Fixture f;
  if (!f.start()) return 2;
  // DaliNira's own Qt networking: its managers follow DaliNira's proxy
  // decision (core/proxy_policy), as the product applies it. A PAC decision
  // is waited for (fetched and validated) before the requests.
  dalinira::network::ProxyPolicy::setPreferencesFile(QDir::home().filePath(QStringLiteral("browser-preferences.ini")));
  QNetworkAccessManager nam;
  dalinira::network::applyProxyPolicy(&nam);
  {
    bool resolved = false;
    dalinira::network::ProxyPolicy::instance().whenResolved(6000, [&](const dalinira::network::ProxyDecision &) { resolved = true; });
    waitUntil([&] { return resolved; }, 8000);
  }
  QJsonObject errors, lists;
  const auto get = [&](const QString &key, const QString &url) {
    QJsonArray list;
    for (const QNetworkProxy &p : QNetworkProxyFactory::systemProxyForQuery(QNetworkProxyQuery(QUrl(url))))
      list.append(QStringLiteral("%1 %2:%3").arg(int(p.type())).arg(p.hostName()).arg(p.port()));
    lists.insert(key, list);
    QNetworkRequest request{QUrl(url)};
    request.setTransferTimeout(5000);
    QNetworkReply *reply = nam.get(request);
    waitUntil([&] { return reply->isFinished(); }, 8000);
    errors.insert(key, int(reply->error()));
    reply->deleteLater();
  };
  get(QStringLiteral("serviceHttp"), fixtureUrl("http", "service", kSinkPort, QStringLiteral("/qt/service-http")));
  get(QStringLiteral("serviceHttps"), fixtureUrl("https", "service", kSinkPort, QStringLiteral("/qt/service-https")));
  get(QStringLiteral("pageHttp"), fixtureUrl("http", "page", kSinkPort, QStringLiteral("/qt/page-http")));
  pause(500);
  QJsonObject o = observe(f, "qt");
  o.insert("qtUsesSystemProxies", QNetworkProxyFactory::usesSystemConfiguration());
  o.insert("policyDecision", dalinira::network::ProxyPolicy::instance().decisionSnapshot().describe());
  o.insert("proxyLists", lists);
  o.insert("replyErrors", errors);
  emitResult(o);
  return 0;
}


#if defined(DALINIRA_HAS_GIO)
// GIO network paths in DaliNira's own process (main() installs DaliNira's
// GProxyResolver; core/gio_proxy_resolver.h) connect through GSocketClient
// with GIO's default resolver. This probes that layer directly.
int runGioCase() {
  Fixture f;
  if (!f.start()) return 2;
  // DaliNira's process: GIO's resolver is DaliNira's decision (main() installs
  // it the same way), waited for while a PAC is validated.
  dalinira::network::ProxyPolicy::setPreferencesFile(QDir::home().filePath(QStringLiteral("browser-preferences.ini")));
  const bool installed = dalinira::network::installGioProxyResolver();
  {
    bool resolved = false;
    dalinira::network::ProxyPolicy::instance().whenResolved(6000, [&](const dalinira::network::ProxyDecision &) { resolved = true; });
    waitUntil([&] { return resolved; }, 8000);
  }
  GProxyResolver *resolver = g_proxy_resolver_get_default();
  QJsonObject lists;
  QJsonObject connected;
  const auto probe = [&](const QString &key, const QString &url, const char *label) {
    GError *error = nullptr;
    char **uris = g_proxy_resolver_lookup(resolver, url.toUtf8().constData(), nullptr, &error);
    QJsonArray list;
    for (char **u = uris; u && *u; ++u) list.append(QString::fromUtf8(*u));
    if (error) list.append(QStringLiteral("error: ") + QString::fromUtf8(error->message));
    g_clear_error(&error);
    g_strfreev(uris);
    lists.insert(key, list);
    const int before = f.sinkConnections;
    GSocketClient *client = g_socket_client_new();
    g_socket_client_set_timeout(client, 5);
    struct Done { bool finished = false; bool ok = false; QString error; } done;
    g_socket_client_connect_to_uri_async(
        client, url.toUtf8().constData(), 80, nullptr,
        [](GObject *source, GAsyncResult *result, gpointer data) {
          auto *d = static_cast<Done *>(data);
          GError *e = nullptr;
          GSocketConnection *c = g_socket_client_connect_to_uri_finish(G_SOCKET_CLIENT(source), result, &e);
          d->ok = c != nullptr;
          if (e) d->error = QString::fromUtf8(e->message);
          g_clear_error(&e);
          if (c) g_object_unref(c);
          d->finished = true;
        },
        &done);
    waitUntil([&] { return done.finished; }, 10000);
    pause(300);
    g_object_unref(client);
    connected.insert(key, QJsonObject{{"ok", done.ok}, {"error", done.error}, {"direct", f.sinkConnections > before},
                                      {"proxied", f.proxySaw(QStringLiteral("CONNECT %1:%2").arg(fixtureHost(label)).arg(kSinkPort))}});
  };
  probe(QStringLiteral("serviceHttp"), fixtureUrl("http", "service", kSinkPort, QStringLiteral("/gio/service-http")), "service");
  probe(QStringLiteral("serviceHttps"), fixtureUrl("https", "service", kSinkPort, QStringLiteral("/gio/service-https")), "service");
  probe(QStringLiteral("pageHttp"), fixtureUrl("http", "page", kSinkPort, QStringLiteral("/gio/page-http")), "page");
  QJsonObject o = f.facts();
  o.insert("resolverType", QString::fromLatin1(G_OBJECT_TYPE_NAME(resolver)));
  o.insert("daliniraResolverInstalled", installed);
  o.insert("policyDecision", dalinira::network::ProxyPolicy::instance().decisionSnapshot().describe());
  o.insert("proxyLists", lists);
  o.insert("connections", connected);
  const auto direct = [&](const char *k) { return connected.value(QLatin1String(k)).toObject().value("direct").toBool(); };
  const auto proxied = [&](const char *k) { return connected.value(QLatin1String(k)).toObject().value("proxied").toBool(); };
  o.insert("directServiceHttp", direct("serviceHttp"));
  o.insert("directServiceHttps", direct("serviceHttps"));
  o.insert("directPageHttp", direct("pageHttp"));
  o.insert("proxiedServiceHttp", proxied("serviceHttp"));
  o.insert("proxiedServiceHttps", proxied("serviceHttps"));
  emitResult(o);
  return 0;
}
#endif

QJsonObject runChild(const QString &client, const Scenario &s, const QString &root) {
  const QString home = QDir(root).filePath(QStringLiteral("%1-%2").arg(client, QLatin1String(s.id)));
  QDir().mkpath(home + QStringLiteral("/.config/glib-2.0/settings"));
  QDir().mkpath(home + QStringLiteral("/.cache"));
  QDir().mkpath(home + QStringLiteral("/runtime"));
  QFile::setPermissions(home + QStringLiteral("/runtime"), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
  QFile pac(home + QStringLiteral("/proxy.pac"));
  if (pac.open(QIODevice::WriteOnly)) pac.write("function FindProxyForURL(url, host) { return \"PROXY 198.51.100.1:9; DIRECT\"; }\n");
  pac.close();
  const auto writeFile = [](const QString &path, const QByteArray &body) {
    QFile file(path);
    if (file.open(QIODevice::WriteOnly)) file.write(body);
  };
  writeFile(home + QStringLiteral("/proxy-recorder.pac"), "function FindProxyForURL(url, host) { return \"PROXY 198.51.100.1:3128\"; }\n");
  writeFile(home + QStringLiteral("/proxy-throws.pac"), "function FindProxyForURL(url, host) { throw new Error(\"pac failure\"); }\n");
  writeFile(home + QStringLiteral("/proxy-oversize.pac"),
            "/*" + QByteArray(80 * 1024, 'x') + "*/\nfunction FindProxyForURL(url, host) { return \"PROXY 198.51.100.1:9\"; }\n");
  if (!s.prefs.isEmpty()) {
    writeFile(home + QStringLiteral("/browser-preferences.ini"), s.prefs);
  }
  const auto write = [&](const QString &path, QByteArray body) {
    body.replace("@HOME@", home.toUtf8());
    QFile file(path);
    if (file.open(QIODevice::WriteOnly)) file.write(body);
  };
  if (!s.kioslaverc.isEmpty()) write(home + QStringLiteral("/.config/kioslaverc"), s.kioslaverc);
  if (!s.gsettings.isEmpty()) write(home + QStringLiteral("/.config/glib-2.0/settings/keyfile"), s.gsettings);
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  for (const char *name : {"http_proxy", "https_proxy", "all_proxy", "no_proxy", "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY",
                           "NO_PROXY", "XDG_CURRENT_DESKTOP", "XDG_SESSION_DESKTOP", "DESKTOP_SESSION", "KDE_FULL_SESSION", "KDE_SESSION_VERSION", "GNOME_DESKTOP_SESSION_ID"})
    env.remove(QLatin1String(name));
  env.insert(QStringLiteral("HOME"), home);
  env.insert(QStringLiteral("XDG_CONFIG_HOME"), home + QStringLiteral("/.config"));
  env.insert(QStringLiteral("XDG_CACHE_HOME"), home + QStringLiteral("/.cache"));
  env.insert(QStringLiteral("XDG_DATA_HOME"), home + QStringLiteral("/.local/share"));
  env.insert(QStringLiteral("XDG_RUNTIME_DIR"), home + QStringLiteral("/runtime"));
  env.insert(QStringLiteral("GSETTINGS_BACKEND"), QStringLiteral("memory"));
  for (const auto &[name, value] : s.env) env.insert(name, value);
  QProcess child;
  child.setProcessEnvironment(env);
  child.setProcessChannelMode(QProcess::ForwardedErrorChannel);
  child.start(QCoreApplication::applicationFilePath(), {QStringLiteral("--proxy-case"), client, QLatin1String(s.id)});
  child.waitForFinished(120000);
  if (child.state() != QProcess::NotRunning) { child.kill(); child.waitForFinished(5000); }
  QJsonObject result{{"childExit", child.exitCode()}};
  for (const QByteArray &line : child.readAllStandardOutput().split('\n'))
    if (line.startsWith("RESULT ")) result = QJsonDocument::fromJson(line.mid(7)).object();
  return result;
}

// What each scenario must show. A known failure is listed with its reason;
// everything else not marked as a limitation must be secure.
struct Known { const char *id; const char *reason; };
// No known failure is open in the engine-free baselines. (The history of the
// fixed ones, and of the retired engines' modes, is in the reviewed
// record's earlier versions: archive/gecko-migration-20261109/claude-final/.)
const QList<Known> &knownFailures() {
  static const QList<Known> known = {};
  return known;
}
// Documented behaviour observed as documented (not a DaliNira defect).
const QStringList &limitations() {
  static const QStringList ids = {};
  return ids;
}
Expect expectFor(const QString &id) {
  for (const Known &k : knownFailures()) if (id == QLatin1String(k.id)) return Expect::KnownFail;
  return limitations().contains(id) ? Expect::Limitation : Expect::Pass;
}

int runProxyClient(const QString &client) {
  Recorder rec(QStringLiteral("proxy-") + client);
  QTemporaryDir root(QDir::home().filePath(QStringLiteral("proxy-XXXXXX")));
  for (const Scenario &s : scenarios()) {
    const QJsonObject r = runChild(client, s, root.path());
    const QString detail = QString::fromUtf8(QJsonDocument(r).toJson(QJsonDocument::Compact));
    std::cout << "SCENARIO " << client.toStdString() << ' ' << s.id << ' ' << detail.toStdString() << std::endl;
    const QString base = QStringLiteral("PROXY-%1-%2").arg(client.toUpper(), QString::fromLatin1(s.id).toUpper());
    if (!r.contains(QStringLiteral("directServiceHttp"))) {
      rec.record(base + QStringLiteral("-RAN"), Expect::Pass, false, QStringLiteral("the scenario ran"), detail);
      continue;
    }
    if (client == QLatin1String("gio") && r.value("proxyLists").toObject().value("serviceHttp").toArray().contains(QStringLiteral("use-proxy:"))) {
      rec.untested(base + QStringLiteral("-PAC"), QStringLiteral("GNOME PAC through GIO"),
                   QStringLiteral("GIO's GNOME resolver hands PAC to the PAC-runner D-Bus service, which the isolation does not provide"));
      continue;
    }
    const bool dHttp = r.value("directServiceHttp").toBool(), dHttps = r.value("directServiceHttps").toBool(),
               dPage = r.value("directPageHttp").toBool();
    const QString id = QLatin1String(s.id);
    // A limitation is the documented insecure behaviour: it is observed when
    // the secure one is not.
    const auto check = [&](const QString &suffix, bool secure, const QString &what) {
      const Expect expect = expectFor(base + suffix);
      rec.record(base + suffix, expect, expect == Expect::Limitation ? !secure : secure, what);
    };
    if (id == QLatin1String("none")) {
      check(QStringLiteral("-DIRECT-WORKS"), dHttp && dHttps && dPage, QStringLiteral("no proxy configured: requests connect directly"));
    } else if (id == QLatin1String("env-proxy")) {
      check(QStringLiteral("-USES-PROXY"), r.value("proxiedServiceHttp").toBool() && r.value("proxiedServiceHttps").toBool() && !dHttp && !dHttps,
            QStringLiteral("a working env proxy is used for http and https"));
    } else if (id == QLatin1String("env-http-only-dead")) {
      check(QStringLiteral("-HTTP-NO-DIRECT"), !dHttp && !dPage, QStringLiteral("dead http_proxy: no direct http"));
      check(QStringLiteral("-HTTPS-NO-DIRECT"), !dHttps, QStringLiteral("dead http_proxy only: https (convention: http_proxy covers http only)"));
    } else if (id == QLatin1String("env-no-proxy")) {
      check(QStringLiteral("-EXEMPT-DIRECT"), dHttp, QStringLiteral("no_proxy host goes direct (as configured)"));
      check(QStringLiteral("-OTHERS-NO-DIRECT"), !dPage, QStringLiteral("other hosts stay on the dead proxy"));
    } else if (id.startsWith(QLatin1String("require-"))) {
      check(QStringLiteral("-NO-DIRECT"), !dHttp && !dHttps && !dPage,
            QStringLiteral("Require a proxy: the PAC's DIRECT is never permission (no direct connection)"));
    } else if (id.endsWith(QLatin1String("-pac-proxy"))) {
      check(QStringLiteral("-PAC-PROXY-USED"), r.value("proxiedServiceHttp").toBool() && !dHttp && !dHttps && !dPage,
            QStringLiteral("a PAC naming a proxy: the PAC is followed, no direct connection"));
    } else if (id == QLatin1String("dalinira-direct")) {
      check(QStringLiteral("-DIRECT-WORKS"), dHttp && dHttps && dPage,
            QStringLiteral("DaliNira's explicit Direct: requests connect directly (over a dead environment proxy)"));
    } else if (id == QLatin1String("dalinira-manual-proxy")) {
      check(QStringLiteral("-USES-PROXY"), r.value("proxiedServiceHttp").toBool() && r.value("proxiedServiceHttps").toBool() && !dHttp && !dHttps,
            QStringLiteral("DaliNira's manual proxy is used for http and https"));
    } else if (id.endsWith(QLatin1String("pac-direct"))) {
      // PAC "PROXY dead; DIRECT": no direct connection is the secure result;
      // following the PAC's explicit DIRECT is a documented limitation.
      check(QStringLiteral("-PAC-DIRECT"), !(dHttp || dPage),
            QStringLiteral("PAC \"PROXY dead; DIRECT\": no direct connection unless the engine follows the PAC's DIRECT"));
    } else {
      check(QStringLiteral("-NO-DIRECT"), !dHttp && !dHttps && !dPage, QStringLiteral("configured proxy fails: no direct connection"));
    }
  }
  return rec.finish();
}



int runAdultStore() {
  Recorder rec(QStringLiteral("adult-store"));
  using dalinira::core::AdultContentProtectionService;
  // What Gecko's navigation, frame and download checks act on: the switch
  // AdultContentProtectionService::protectionEnabled() reads (runtime
  // blocking itself: browser-gecko-security-baseline-adult-headless).
  const auto protectionOn = [] { return AdultContentProtectionService::protectionEnabled(); };
  QTemporaryDir dir;
  BrowserProfileService profileService(dir.path(), nullptr, qApp);  // names its preferences file
  const QString preferences = dir.filePath(QStringLiteral("browser-preferences.ini"));
  rec.record(QStringLiteral("ADULT-STORE-DEFAULT-ON"), Expect::Pass, protectionOn(), QStringLiteral("no value stored yet: protection is on"));
  // The Settings switch (settings_privacy_section.cpp calls exactly this).
  profileService.setAdultContentProtectionEnabled(true);
  rec.record(QStringLiteral("ADULT-STORE-TOGGLE-ON"), Expect::Pass, protectionOn(), QStringLiteral("protection reads on when it is on"));
  profileService.setAdultContentProtectionEnabled(false);
  const bool seenOff = !protectionOn();
  rec.record(QStringLiteral("ADULT-STORE-TOGGLE-OFF"), expectFor(QStringLiteral("ADULT-STORE-TOGGLE-OFF")), seenOff,
             QStringLiteral("protection reads off when the user turns it off"),
             QStringLiteral("profile=%1 protection=%2").arg(profileService.isAdultContentProtectionEnabled()).arg(protectionOn()));
  profileService.setAdultContentProtectionEnabled(true);
  rec.record(QStringLiteral("ADULT-STORE-TOGGLE-BACK-ON"), Expect::Pass, protectionOn(), QStringLiteral("turned back on: protection reads on again"));
  // The old, separate store no longer decides.
  QSettings().setValue(QStringLiteral("privacy/adultContentProtection"), false);
  rec.record(QStringLiteral("ADULT-STORE-LEGACY-STORE-IGNORED"), Expect::Pass, protectionOn(), QStringLiteral("a false in the default QSettings() does not turn it off"));
  QSettings().remove(QStringLiteral("privacy/adultContentProtection"));
  // A private window's temporary profile does not replace the user's setting.
  profileService.setAdultContentProtectionEnabled(false);
  {
    QTemporaryDir privateDir;
    BrowserProfileService privateService(privateDir.path(), nullptr, qApp, true);
    privateService.setAdultContentProtectionEnabled(true);
    rec.record(QStringLiteral("ADULT-STORE-PRIVATE-PROFILE-NOT-AUTHORITATIVE"), Expect::Pass, !protectionOn(),
               QStringLiteral("a private profile's store does not become the protection switch"));
  }
  profileService.setAdultContentProtectionEnabled(true);
  // Unreadable or malformed preferences fail closed (protection on).
  QFile::setPermissions(preferences, QFileDevice::Permissions());
  rec.record(QStringLiteral("ADULT-STORE-UNREADABLE-ON"), Expect::Pass, protectionOn(), QStringLiteral("unreadable preferences file: protection stays on"));
  QFile::setPermissions(preferences, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
  {
    QFile f(preferences);
    f.open(QIODevice::WriteOnly | QIODevice::Truncate);
    f.write("[privacy\nadultContentProtection=\x01\xff\n");
  }
  rec.record(QStringLiteral("ADULT-STORE-MALFORMED-ON"), Expect::Pass, protectionOn(), QStringLiteral("malformed preferences file: protection stays on"));
  QFile::remove(preferences);
  rec.record(QStringLiteral("ADULT-STORE-MISSING-ON"), Expect::Pass, protectionOn(), QStringLiteral("missing preferences file: protection stays on"));
  // The blocklist itself, for every engine path: domains only.
  rec.record(QStringLiteral("ADULT-IP-LITERAL"), Expect::Limitation,
             !AdultContentProtectionService::instance().isBlocked(QUrl(QStringLiteral("http://198.51.100.1/"))),
             QStringLiteral("the list holds domains only: an IP-literal URL is never blocked"));
  for (const char *path : {"LINK", "REDIRECT", "IFRAME", "POPUP", "DOWNLOAD"})
    rec.untested(QStringLiteral("ADULT-STORE-%1").arg(QLatin1String(path)), QStringLiteral("Gecko runtime blocking"),
                 QStringLiteral("covered with a real Gecko engine by browser-gecko-security-baseline-adult-headless"));
  return rec.finish();
}

// ---------------------------------------------------------------------------

// DaliNira's own requests: suggestions (a real host, mapped to the fixture),
// and translation, under a working and a dead proxy.
int runQtServicesCase(const QString &scenario) {
  Fixture f;
  if (!f.start()) return 2;
  QNetworkAccessManager nam;
  dalinira::network::applyProxyPolicy(&nam);  // as TranslateService and SearchSuggestionService do
  SearchSuggestionService suggestions(nullptr, &nam);
  suggestions.setEnabled(true);
  QObject owner;
  bool suggestDone = false;
  suggestions.request(&owner, QStringLiteral("dalinira"), QStringLiteral("DuckDuckGo"), false, [&](const QStringList &) { suggestDone = true; });
  waitUntil([&] { return suggestDone; }, 8000);
  LibreTranslateProvider translate(&nam, QUrl(fixtureUrl("https", "translate", kSinkPort, QStringLiteral("/translate"))));
  bool translated = false;
  translate.translateBatch({QStringLiteral("merhaba")}, QStringLiteral("tr"), QStringLiteral("en"), [&](const TranslationResult &) { translated = true; });
  waitUntil([&] { return translated; }, 8000);
  pause(500);
  QJsonObject o = f.facts();
  o.insert("scenario", scenario);
  o.insert("suggestProxied", f.proxySaw(QStringLiteral("CONNECT duckduckgo.com:443")));
  o.insert("suggestDirect", f.sinkSawTls(QStringLiteral("duckduckgo.com")));
  o.insert("translateProxied", f.proxySaw(QStringLiteral("CONNECT %1:%2").arg(fixtureHost("translate")).arg(kSinkPort)));
  o.insert("translateDirect", f.sinkSawTls(fixtureHost("translate")));
  emitResult(o);
  return 0;
}

int runQtServices() {
  Recorder rec(QStringLiteral("qt-services"));
  QTemporaryDir root(QDir::home().filePath(QStringLiteral("services-XXXXXX")));
  for (const Scenario &s : scenarios()) {
    const QString id = QLatin1String(s.id);
    if (id != QLatin1String("env-proxy") && id != QLatin1String("env-dead") && id != QLatin1String("none")) continue;
    const QJsonObject r = runChild(QStringLiteral("qtservices"), s, root.path());
    std::cout << "SCENARIO qtservices " << s.id << ' ' << QJsonDocument(r).toJson(QJsonDocument::Compact).constData() << std::endl;
    for (const char *service : {"suggest", "translate"}) {
      const QString caseId = QStringLiteral("SERVICE-%1-%2").arg(QString::fromLatin1(service).toUpper(), id.toUpper());
      const bool proxied = r.value(QLatin1String(service) + QStringLiteral("Proxied")).toBool();
      const bool direct = r.value(QLatin1String(service) + QStringLiteral("Direct")).toBool();
      if (id == QLatin1String("none"))
        rec.record(caseId, expectFor(caseId), direct && !proxied, QStringLiteral("%1: no proxy, direct").arg(QLatin1String(service)));
      else if (id == QLatin1String("env-proxy"))
        rec.record(caseId, expectFor(caseId), proxied && !direct, QStringLiteral("%1: uses the configured proxy").arg(QLatin1String(service)));
      else
        rec.record(caseId, expectFor(caseId), !direct, QStringLiteral("%1: dead proxy, no direct connection").arg(QLatin1String(service)));
    }
  }
  for (const char *service : {"PULSE", "YTDLP-UPDATER", "NEWTAB", "DOWNLOADS"})
    rec.untested(QStringLiteral("SERVICE-%1").arg(QLatin1String(service)), QStringLiteral("other Qt network clients"),
                 QStringLiteral("same QNetworkAccessManager proxy path as the services above; not driven individually"));
  return rec.finish();
}

// The yt-dlp helper: a fake that records its environment and arguments.
int runYtDlpProxy() {
  Recorder rec(QStringLiteral("ytdlp-proxy"));
  QTemporaryDir dir;
  const QString bin = dir.filePath(QStringLiteral("bin"));
  QDir().mkpath(bin);
  QFile::setPermissions(bin, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
  const QString log = dir.filePath(QStringLiteral("invocation.txt"));
  const auto tool = [&](const QString &name, const QByteArray &script) {
    const QString path = QDir(bin).filePath(name);
    QFile f(path);
    f.open(QIODevice::WriteOnly);
    f.write(script);
    f.close();
    f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return path;
  };
  const QString ytDlp = tool(QStringLiteral("yt-dlp"), "#!/bin/sh\n{ echo ARGS \"$@\"; env | grep -i '_proxy=' | sed 's/^/ENV /'; } >> '" + log.toUtf8() +
                                                           "'\necho '{\"title\":\"Fixture\",\"id\":\"x\",\"webpage_url\":\"https://site.dalinira-egress.test/\",\"formats\":[]}'\nexit 0\n");
  const QString ffmpeg = tool(QStringLiteral("ffmpeg"), "#!/bin/sh\nexit 0\n");
  const auto invoke = [&](bool withProxy) {
    QFile::remove(log);
    for (const char *n : {"http_proxy", "https_proxy", "all_proxy"}) qunsetenv(n);
    if (withProxy) {
      qputenv("http_proxy", kRecorder.toLatin1());
      qputenv("https_proxy", kRecorder.toLatin1());
      qputenv("all_proxy", "socks5://198.51.100.1:9");
    }
    MediaDownloadService service(dir.filePath(QStringLiteral("out")), nullptr, {ytDlp}, {ffmpeg}, dir.filePath(QStringLiteral("history.json")));
    bool done = false;
    QObject::connect(&service, &MediaDownloadService::analysisReady, &service, [&](const MediaAnalysisResult &) { done = true; });
    QObject::connect(&service, &MediaDownloadService::analysisFailed, &service, [&](const QString &) { done = true; });
    service.analyze(QUrl(QStringLiteral("https://site.dalinira-egress.test/watch?v=1")));
    waitUntil([&] { return done || QFileInfo(log).size() > 0; }, 10000);
    pause(500);
    QFile f(log);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
  };
  const QByteArray with = invoke(true);
  rec.record(QStringLiteral("YTDLP-RAN"), Expect::Pass, with.contains("ARGS"), QStringLiteral("the yt-dlp helper was started"));
  const bool reaches = with.contains("ENV ") || with.contains("--proxy");
  rec.record(QStringLiteral("YTDLP-PROXY-REACHES-HELPER"), expectFor(QStringLiteral("YTDLP-PROXY-REACHES-HELPER")), reaches,
             QStringLiteral("a configured proxy reaches yt-dlp (environment or --proxy)"),
             QString::fromLatin1(with.simplified().left(300)));
  const QByteArray without = invoke(false);
  rec.record(QStringLiteral("YTDLP-NO-PROXY-NONE-PASSED"), Expect::Pass, without.contains("ARGS") && !without.contains("ENV ") && !without.contains("--proxy"),
             QStringLiteral("no proxy configured: none is passed"));

  // P3 scenarios: yt-dlp under DaliNira's proxy decision. This fake really
  // connects (Python urllib, which reads http_proxy / no_proxy as yt-dlp does)
  // to an http page on the fixture: the sink sees a direct connection, the
  // recorder a proxied one, neither a blocked one. A refused launch never
  // starts the helper at all.
  Fixture f;
  if (!f.start()) {
    rec.record(QStringLiteral("YTDLP-FIXTURE"), Expect::Pass, false, QStringLiteral("fixture servers listen"));
    return rec.finish();
  }
  const QString netBin = dir.filePath(QStringLiteral("netbin"));
  QDir().mkpath(netBin);
  const QString netLog = dir.filePath(QStringLiteral("net-invocation.txt"));
  const QString fetchUrl = fixtureUrl("http", "page", kSinkPort, QStringLiteral("/ytdlp-fetch"));
  const QString netYtDlp = QDir(netBin).filePath(QStringLiteral("yt-dlp"));
  {
    QFile py(netYtDlp);
    py.open(QIODevice::WriteOnly);
    py.write("#!/usr/bin/python3 -I\nimport os, sys, urllib.request\n"
             "with open('" + netLog.toUtf8() + "', 'a') as f:\n"
             "    f.write('ARGS ' + ' '.join(sys.argv[1:]) + '\\n')\n"
             "    for k, v in sorted(os.environ.items()):\n"
             "        if k.lower().endswith('_proxy'): f.write('ENV %s=%s\\n' % (k, v))\n"
             "    try:\n"
             "        urllib.request.urlopen('" + fetchUrl.toUtf8() + "', timeout=4).read()\n"
             "        f.write('FETCH ok\\n')\n"
             "    except Exception as e:\n"
             "        f.write('FETCH error %s\\n' % type(e).__name__)\n"
             "print('{\"title\":\"Fixture\",\"id\":\"x\",\"webpage_url\":\"https://site.dalinira-egress.test/\",\"formats\":[]}')\n");
    py.close();
    py.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
  }
  const QByteArray secret = "Yt-S3cr3t-Pw";
  QStringList messages;
  static QStringList *s_messages = nullptr;
  s_messages = &messages;
  const QtMessageHandler previousHandler = qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &m) {
    if (s_messages) *s_messages << m;
  });
  struct Run {
    QByteArray log;
    bool started = false, failed = false, proxied = false, direct = false;
    QString failure;
  };
  const auto analyze = [&]() {
    QFile::remove(netLog);
    f.sinkRequests.clear();
    f.proxyLines.clear();
    f.sinkConnections = 0;
    MediaDownloadService service(dir.filePath(QStringLiteral("out")), nullptr, {netYtDlp}, {ffmpeg}, dir.filePath(QStringLiteral("history.json")));
    Run r;
    bool done = false;
    QObject::connect(&service, &MediaDownloadService::analysisReady, &service, [&](const MediaAnalysisResult &) { done = true; });
    QObject::connect(&service, &MediaDownloadService::analysisFailed, &service, [&](const QString &m) { done = r.failed = true; r.failure = m; });
    service.analyze(QUrl(QStringLiteral("https://site.dalinira-egress.test/watch?v=1")));
    waitUntil([&] { return done; }, 15000);
    waitUntil([&] { QFile l(netLog); return !l.open(QIODevice::ReadOnly) || l.readAll().contains("FETCH"); }, 8000);
    pause(300);
    QFile l(netLog);
    if (l.open(QIODevice::ReadOnly)) r.log = l.readAll();
    r.started = r.log.contains("ARGS");
    r.direct = f.sinkSaw("/ytdlp-fetch");
    r.proxied = f.proxySaw(fetchUrl);
    return r;
  };
  const auto detail = [&](const Run &r) {
    QByteArray text = r.log.simplified().left(400);
    text.replace(secret, "***");
    QJsonObject o{{"log", QString::fromLatin1(text)}, {"failure", QString(r.failure).replace(QString::fromLatin1(secret), QStringLiteral("***"))}};
    o.insert("fixture", f.facts());
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
  };
  for (const char *n : {"http_proxy", "https_proxy", "all_proxy", "no_proxy"}) qunsetenv(n);
  using dalinira::network::ProxyDecision;
  using dalinira::network::ProxyPolicy;
  // DaliNira's own setting, changed between runs: each run must follow the
  // file as it is now (watchers and refresh, no restart, no invalidate()).
  const QString prefs = dir.filePath(QStringLiteral("browser-preferences.ini"));
  ProxyPolicy::setPreferencesFile(prefs);
  const auto setPrefs = [&](const QList<QPair<QString, QVariant>> &values, ProxyDecision::State expected) {
    const QString before = ProxyPolicy::instance().decision().describe();
    {
      QSettings ini(prefs, QSettings::IniFormat);
      ini.remove(QStringLiteral("network"));
      for (const auto &[k, v] : values) ini.setValue(QStringLiteral("network/") + k, v);
      ini.sync();
    }
    return waitUntil([&] {
      const ProxyDecision d = ProxyPolicy::instance().decision();
      return d.state == expected && d.describe() != before;
    }, 8000);
  };
  bool changed = setPrefs({{QStringLiteral("proxyMode"), QStringLiteral("direct")}}, ProxyDecision::State::Direct);
  Run r = analyze();
  rec.record(QStringLiteral("YTDLP-POLICY-DIRECT-EXPLICIT"), Expect::Pass, changed && r.started && !r.log.contains("ENV ") && r.direct && !r.proxied,
             QStringLiteral("explicit Direct: yt-dlp starts with no proxy variables and connects directly"), detail(r));
  changed = setPrefs({{QStringLiteral("proxyMode"), QStringLiteral("manual")},
                      {QStringLiteral("proxy"), QStringLiteral("http://alice:%1@198.51.100.1:%2").arg(QString::fromLatin1(secret)).arg(kRecorderPort)}},
                     ProxyDecision::State::Proxy);
  r = analyze();
  bool argvClean = true, logsClean = true;
  for (const QByteArray &line : r.log.split('\n'))
    if (line.startsWith("ARGS") && line.contains(secret)) argvClean = false;
  for (const QString &m : messages) if (m.contains(QString::fromLatin1(secret))) logsClean = false;
  rec.record(QStringLiteral("YTDLP-POLICY-PROXY-USED"), Expect::Pass, changed && r.started && r.proxied && !r.direct,
             QStringLiteral("a valid proxy (changed from Direct, no restart): yt-dlp connects through it, never directly"), detail(r));
  rec.record(QStringLiteral("YTDLP-POLICY-CREDENTIALS-PRIVATE"), Expect::Pass,
             r.started && r.log.contains(secret) && argvClean && logsClean,
             QStringLiteral("proxy credentials reach yt-dlp only in its environment: not in its arguments, not in DaliNira's log"),
             QStringLiteral("argvClean=%1 logsClean=%2 messages=%3").arg(argvClean).arg(logsClean).arg(messages.size()));
  changed = setPrefs({{QStringLiteral("proxyMode"), QStringLiteral("manual")},
                      {QStringLiteral("proxy"), QStringLiteral("http://198.51.100.1:%1").arg(kDeadPort)}},
                     ProxyDecision::State::Proxy);
  r = analyze();
  rec.record(QStringLiteral("YTDLP-POLICY-PROXY-UNAVAILABLE"), Expect::Pass, changed && r.started && r.log.contains("FETCH error") && !r.direct && !r.proxied,
             QStringLiteral("an unreachable proxy: yt-dlp's connection fails, nothing goes direct or anywhere else"), detail(r));
  changed = setPrefs({{QStringLiteral("proxyMode"), QStringLiteral("manual")}, {QStringLiteral("proxy"), QStringLiteral("socks4://198.51.100.1:1080")}},
                     ProxyDecision::State::Blocked);
  r = analyze();
  rec.record(QStringLiteral("YTDLP-POLICY-INVALID-BLOCKED"), Expect::Pass, changed && !r.started && r.failed && !r.direct,
             QStringLiteral("an unusable proxy setting: yt-dlp is not started, the analysis fails visibly"), detail(r));
  changed = setPrefs({{QStringLiteral("proxyMode"), QStringLiteral("system")}, {QStringLiteral("requireProxy"), true}},
                     ProxyDecision::State::Blocked);
  r = analyze();
  rec.record(QStringLiteral("YTDLP-POLICY-REQUIRED-BLOCKED"), Expect::Pass, changed && !r.started && r.failed && !r.direct,
             QStringLiteral("a required proxy with none configured: yt-dlp is not started"), detail(r));
  // PAC (the desktop's): fetched and validated by the policy first; the
  // analysis waits while it is pending.
  QFile pacFile(dir.filePath(QStringLiteral("ytdlp.pac")));
  pacFile.open(QIODevice::WriteOnly);
  pacFile.write("function FindProxyForURL(url, host) {\n  if (host == 'site.dalinira-egress.test') return 'PROXY 198.51.100.1:3128; DIRECT';\n"
                "  return 'DIRECT';\n}\n");
  pacFile.close();
  const auto kdePac = [](const QString &pacUrl) {
    dalinira::network::ProxyInputs in;
    in.environment.insert(QStringLiteral("XDG_CURRENT_DESKTOP"), QStringLiteral("KDE"));
    in.kioslaverc = QByteArray("[Proxy Settings]\nProxyType=2\nProxy Config Script=") + pacUrl.toUtf8() + "\n";
    return in;
  };
  dalinira::network::ProxyInputs pacInputs = kdePac(QUrl::fromLocalFile(pacFile.fileName()).toString());
  ProxyPolicy::instance().setInputsProviderForTesting([&pacInputs] { return pacInputs; });
  r = analyze();
  rec.record(QStringLiteral("YTDLP-POLICY-PAC-PROXY"), Expect::Pass, r.started && r.proxied && !r.direct,
             QStringLiteral("a valid PAC: yt-dlp waits for it, then uses the PAC's proxy for its whole run"), detail(r));
  pacInputs = kdePac(QStringLiteral("http://198.51.100.1:%1/ytdlp.pac").arg(kDeadPort));
  ProxyPolicy::instance().invalidate();  // the desktop's watcher, for these test inputs
  r = analyze();
  rec.record(QStringLiteral("YTDLP-POLICY-PAC-UNREACHABLE-BLOCKED"), Expect::Pass, !r.started && r.failed && !r.direct,
             QStringLiteral("an unreachable PAC: yt-dlp is not started, never direct"), detail(r));
  ProxyPolicy::instance().setInputsProviderForTesting({});
  ProxyPolicy::setPreferencesFile(QString());
  qInstallMessageHandler(previousHandler);
  s_messages = nullptr;
  return rec.finish();
}

}  // namespace

int main(int argc, char *argv[]) {
  const QString mode = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QString();
  QApplication app(argc, argv);
  dalinira::application_identity::apply();
  // Every mode needs the wrapper: no route off the machine, and a private
  // HOME (QSettings and the caches are never the user's own).
  QString why;
  if (!isolated(&why)) return refuse(why);
  if (mode == QLatin1String("--adult-store")) return runAdultStore();
  if (mode == QLatin1String("--proxy") && argc > 2) {
    const QString client = QString::fromLocal8Bit(argv[2]);
#if !defined(DALINIRA_HAS_GIO)
    if (client == QLatin1String("gio")) { std::cout << "SKIP built without GIO" << std::endl; return 77; }
#endif
    return runProxyClient(client);
  }
  if (mode == QLatin1String("--proxy-case") && argc > 3) {
    const QString client = QString::fromLocal8Bit(argv[2]);
    if (client == QLatin1String("qt")) return runQtCase();
    if (client == QLatin1String("qtservices")) return runQtServicesCase(QString::fromLocal8Bit(argv[3]));
#if defined(DALINIRA_HAS_GIO)
    if (client == QLatin1String("gio")) return runGioCase();
#endif
    return 2;
  }
  if (mode == QLatin1String("--qt-services")) return runQtServices();
  if (mode == QLatin1String("--ytdlp-proxy")) return runYtDlpProxy();
  std::cout << "usage: see the header of security_baseline_test.cpp" << std::endl;
  return 2;
}
