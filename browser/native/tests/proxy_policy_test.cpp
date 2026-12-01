// P2.0a: DaliNira's proxy decision (core/proxy_policy). Pure decisions,
// parsing and validation, the PAC preflight and evaluator, change handling,
// credential redaction, and the Qt network factory's answers. Loopback only;
// the no-direct-connection guarantees are measured in the network namespace
// by the security baselines (browser-security-baseline-proxy-qt).
#include <gio/gio.h>

#include "core/gio_proxy_resolver.h"
#include "core/proxy_policy.h"

#include <QAuthenticator>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#include <iostream>
#include <future>
#include <csignal>
#include <unistd.h>

using namespace dalinira::network;
using State = ProxyDecision::State;

namespace {
int failures = 0, checks = 0;
QStringList logged;  // every message the process logs (credentials must never appear)

void check(bool ok, const char *what) {
  ++checks;
  if (!ok) {
    ++failures;
    std::cout << "FAIL " << what << std::endl;
  }
}

void wait(int ms, const std::function<bool()> &done) {
  QElapsedTimer t;
  t.start();
  while (t.elapsed() < ms && !done()) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}

ProxyInputs env(std::initializer_list<std::pair<const char *, const char *>> vars) {
  ProxyInputs in;
  for (const auto &[k, v] : vars) in.environment.insert(QString::fromLatin1(k), QString::fromLatin1(v));
  return in;
}

ProxyInputs kde(const QByteArray &body, std::initializer_list<std::pair<const char *, const char *>> extra = {}) {
  ProxyInputs in = env({{"XDG_CURRENT_DESKTOP", "KDE"}});
  for (const auto &[k, v] : extra) in.environment.insert(QString::fromLatin1(k), QString::fromLatin1(v));
  in.kioslaverc = QByteArray("[Proxy Settings]\n") + body;
  return in;
}

// A loopback HTTP server answering every request with `response`.
struct Server {
  QTcpServer server;
  QByteArray response;
  int hits = 0;
  QByteArray lastRequest;
  quint16 start() {
    server.listen(QHostAddress::LocalHost, 0);
    QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
      while (QTcpSocket *s = server.nextPendingConnection()) {
        QObject::connect(s, &QTcpSocket::readyRead, s, [this, s] {
          lastRequest = s->readAll();
          ++hits;
          s->write(response);
          s->disconnectFromHost();
        });
      }
    });
    return server.serverPort();
  }
};

QByteArray http(int status, const QByteArray &body, const QByteArray &extra = {}) {
  return "HTTP/1.1 " + QByteArray::number(status) + " X\r\nContent-Type: application/x-ns-proxy-autoconfig\r\n" + extra +
         "Content-Length: " + QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
}

// The decision once the policy has fetched and validated its PAC.
ProxyDecision resolved(const ProxyInputs &inputs) {
  ProxyPolicy &policy = ProxyPolicy::instance();
  policy.setInputsProviderForTesting([inputs] { return inputs; });
  ProxyDecision out;
  bool done = false;
  policy.whenResolved(8000, [&](const ProxyDecision &d) { out = d; done = true; });
  wait(9000, [&] { return done; });
  return out;
}
// Also selectable alone so a failed prerequisite never turns a diagnostic
// into an empty-list dereference or lets unrelated tests run afterwards.
bool pacNoDnsRegression() {
  const int before = failures;
  PacEvaluator good(QStringLiteral("function FindProxyForURL(u, h) { if (dnsDomainIs(h, '.lan')) return 'DIRECT';"
                                   " if (shExpMatch(h, '*.socks.example')) return 'SOCKS5 127.0.0.1:1080';"
                                   " if (isInNet(dnsResolve(h), '10.0.0.0', '255.0.0.0')) return 'DIRECT';"
                                   " return 'PROXY 127.0.0.1:3128; DIRECT'; }"));
  std::cout << "TEST pac-no-dns parent=" << QCoreApplication::applicationPid()
            << " helper=" << good.sandboxProcessIdForTesting() << std::endl;
  check(good.valid(), "valid PAC");
  if (!good.valid()) {
    std::cerr << "PAC fixture load failed: " << good.error().toStdString() << std::endl;
    return false;
  }
  const auto evaluate = [&](const char *url) {
    QString error;
    const QString answer = good.evaluate(QUrl(QString::fromLatin1(url)), 1000, &error);
    if (answer.isEmpty())
      std::cerr << "PAC fixture evaluation failed for " << url << ": " << error.toStdString() << std::endl;
    return parsePacResult(answer);
  };
  check(evaluate("http://a.lan/").kind == ProxyRoute::Kind::Direct, "PAC DIRECT entry");
  ProxyRoute r = evaluate("http://x.socks.example/");
  check(r.kind == ProxyRoute::Kind::Proxies && !r.proxies.isEmpty()
            && r.proxies.first().scheme == ProxyServer::Scheme::Socks5, "PAC SOCKS5");
  r = evaluate("http://elsewhere.example/");
  check(r.kind == ProxyRoute::Kind::Proxies && r.pacAllowsDirect && r.proxies.size() == 1, "PAC proxy then DIRECT: proxy first");
  check(!r.proxies.isEmpty() && r.proxies.first().port == 3128, "PAC no-DNS: dnsResolve() null, isInNet false, proxy chosen");
  std::cout << "TEST pac-no-dns " << (failures == before ? "PASS" : "FAIL") << std::endl;
  return failures == before;
}
}  // namespace

int main(int argc, char *argv[]) {
  QCoreApplication app(argc, argv);
  qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &message) { logged << message; });
  const QString secret = QStringLiteral("S3cr3t-pass-word");
  if (app.arguments().contains(QStringLiteral("--pac-no-dns")))
    return pacNoDnsRegression() ? 0 : 1;

  // --- Parsing and validation ----------------------------------------------
  {
    QString error;
    auto p = parseProxyUri(QStringLiteral("proxy.example:3128"), &error);
    check(p && p->scheme == ProxyServer::Scheme::Http && p->host == QLatin1String("proxy.example") && p->port == 3128, "host:port is http");
    p = parseProxyUri(QStringLiteral("http://proxy.example"), &error);
    check(p && p->port == 80, "http default port");
    p = parseProxyUri(QStringLiteral("socks5://10.0.0.1:1080"), &error);
    check(p && p->scheme == ProxyServer::Scheme::Socks5, "socks5");
    p = parseProxyUri(QStringLiteral("socks5h://h:1"), &error);
    check(p && p->scheme == ProxyServer::Scheme::Socks5 && p->schemeName() == QLatin1String("socks5h"), "socks5h, remote DNS name");
    p = parseProxyUri(QStringLiteral("https://h:8443"), &error);
    check(p && p->scheme == ProxyServer::Scheme::Https, "https proxy parsed");
    for (const char *bad : {"socks://h:1", "socks4://h:1", "socks4a://h:1", "ftp://h:21", "http://h:0", "http://h:70000", "http://h:1/path",
                            "http://", "", "http://h:1?x"}) {
      error.clear();
      check(!parseProxyUri(QString::fromLatin1(bad), &error) && !error.isEmpty(), "invalid or unsupported proxy URI rejected");
    }
    p = parseProxyUri(QStringLiteral("http://alice:") + secret + QStringLiteral("@h:3128"), &error);
    check(p && p->user == QLatin1String("alice") && p->password == secret, "credentials parsed");
    check(p && !p->redacted().contains(secret) && !p->redacted().contains(QLatin1String("alice")) && p->redacted().contains(QLatin1String("***@")),
          "redacted proxy hides credentials");
    check(p && p->uri().contains(secret), "uri() keeps credentials (for a child's environment only)");
  }

  // --- Decisions --------------------------------------------------------------
  {
    ProxyDecision d = decide(ProxyInputs{});
    check(d.state == State::Direct && d.directReason == ProxyDecision::DirectReason::NotConfigured, "nothing configured: direct");
    ProxyInputs in;
    in.settings.mode = ProxySettings::Mode::Direct;
    d = decide(in);
    check(d.state == State::Direct && d.directReason == ProxyDecision::DirectReason::UserChoice, "explicit Direct setting: direct (chosen)");
    in.settings.requireProxy = true;
    check(decide(in).state == State::Blocked, "Direct with require-proxy: blocked");
    ProxyInputs none;
    none.settings.requireProxy = true;
    check(decide(none).state == State::Blocked, "require-proxy with nothing configured: blocked");
    in = ProxyInputs{};
    in.settings.valid = false;
    check(decide(in).state == State::Blocked, "unreadable setting: blocked");
    in = ProxyInputs{};
    in.settings.mode = ProxySettings::Mode::Manual;
    in.settings.manualProxy = QStringLiteral("socks5h://127.0.0.1:1080");
    d = decide(in);
    check(d.state == State::Proxy && d.allProxy && d.source == QLatin1String("dalinira"), "manual proxy");
    in.settings.manualProxy = QStringLiteral("socks4://127.0.0.1:1080");
    check(decide(in).state == State::Blocked, "manual unsupported scheme: blocked");

    d = decide(env({{"http_proxy", "http://p:3128"}, {"https_proxy", "http://q:3128"}}));
    check(d.state == State::Proxy && d.httpProxy && d.httpsProxy && d.source == QLatin1String("environment"), "env http/https");
    d = decide(env({{"all_proxy", "socks5://198.51.100.1:9"}}));
    check(d.state == State::Proxy && d.allProxy && d.allProxy->scheme == ProxyServer::Scheme::Socks5, "env all_proxy socks5");
    d = decide(env({{"http_proxy", "https://198.51.100.1:9"}, {"https_proxy", "https://198.51.100.1:9"}}));
    check(d.state == State::Proxy && d.httpsProxy && d.httpsProxy->scheme == ProxyServer::Scheme::Https, "env https:// proxy kept as https");
    check(decide(env({{"all_proxy", "socks4://h:1"}})).state == State::Blocked, "env unsupported scheme: blocked, never direct");
    d = decide(env({{"http_proxy", "http://lower:1"}, {"HTTP_PROXY", "http://upper:2"}}));
    check(d.httpProxy && d.httpProxy->host == QLatin1String("lower"), "lower-case variable wins");
    d = decide(env({{"HTTPS_PROXY", "http://upper:2"}}));
    check(d.httpsProxy && d.httpsProxy->host == QLatin1String("upper"), "upper-case variable used");
    d = decide(env({{"http_proxy", "http://p:1"}, {"no_proxy", "internal.example,.corp,10.0.0.0/8"}}));
    check(d.exceptions.size() == 3, "no_proxy exceptions");

    // KDE
    d = decide(kde("ProxyType=0\n"));
    check(d.state == State::Direct && d.source == QLatin1String("kde"), "KDE no proxy: direct");
    d = decide(kde("ProxyType=1\nhttpProxy=http://198.51.100.1 9\nhttpsProxy=http://198.51.100.1 9\nNoProxyFor=\n"));
    check(d.state == State::Proxy && d.httpProxy && d.httpProxy->port == 9, "KDE manual, space before the port");
    d = decide(kde("ProxyType=1\nhttpProxy=http://198.51.100.1:9\nhttpsProxy=http://198.51.100.1:9\n"));
    check(d.state == State::Proxy && d.httpsProxy && d.httpsProxy->port == 9, "KDE manual, colon");
    d = decide(kde("ProxyType=1\nsocksProxy=socks://198.51.100.1 1080\n"));
    check(d.state == State::Proxy && d.allProxy && d.allProxy->scheme == ProxyServer::Scheme::Socks5, "KDE SOCKS is SOCKS 5");
    d = decide(kde("ProxyType=2\nProxy Config Script=http://198.51.100.1:9/proxy.pac\n"));
    check(d.state == State::Pending && d.pacUrl.isValid(), "KDE PAC: pending until fetched");
    check(decide(kde("ProxyType=2\nProxy Config Script=ftp://x/pac\n")).state == State::Blocked, "KDE PAC bad scheme: blocked");
    d = decide(kde("ProxyType=3\n"));
    check(d.state == State::Auto, "KDE WPAD: auto (no connection)");
    d = decide(kde("ProxyType=4\nhttpProxy=HTTP_PROXY\n", {{"HTTP_PROXY", "http://from-env:8080"}}));
    check(d.state == State::Proxy && d.httpProxy && d.httpProxy->host == QLatin1String("from-env"), "KDE env-variable mode");
    check(decide(kde("ProxyType=4\nhttpProxy=HTTP_PROXY\n")).state == State::Blocked, "KDE env-variable mode without the variable: blocked");
    check(decide(kde("ProxyType=1\nhttpProxy=http://h:1\nReversedException=true\n")).state == State::Blocked, "KDE reversed exceptions: blocked");
    check(decide(kde("ProxyType=9\n")).state == State::Blocked, "KDE unknown type: blocked");
    ProxyInputs notKde = kde("ProxyType=1\nhttpProxy=http://h:1\n");
    notKde.environment.clear();
    check(decide(notKde).state == State::Direct, "kioslaverc ignored outside a KDE session");
    d = decide(kde("ProxyType=1\nhttpProxy=http://kde:1\n", {{"http_proxy", "http://env:2"}}));
    check(d.httpProxy && d.httpProxy->host == QLatin1String("env"), "environment wins over the desktop");

    // GNOME
    ProxyInputs g = env({{"XDG_CURRENT_DESKTOP", "GNOME"}});
    g.gnome = GnomeProxySettings{};
    g.gnome->mode = QStringLiteral("none");
    check(decide(g).state == State::Direct, "GNOME none: direct");
    g.gnome->mode = QStringLiteral("manual");
    g.gnome->httpHost = QStringLiteral("198.51.100.1");
    g.gnome->httpPort = 9;
    g.gnome->useAuthentication = true;
    g.gnome->authUser = QStringLiteral("bob");
    g.gnome->authPassword = secret;
    d = decide(g);
    check(d.state == State::Proxy && d.httpProxy && d.httpProxy->password == secret, "GNOME manual with authentication");
    check(!d.describe().contains(secret) && !d.describe().contains(QLatin1String("bob")), "decision description hides credentials");
    g.gnome->mode = QStringLiteral("auto");
    g.gnome->autoconfigUrl.clear();
    check(decide(g).state == State::Auto, "GNOME auto without a URL: auto");
    g.gnome->autoconfigUrl = QStringLiteral("http://198.51.100.1:9/proxy.pac");
    check(decide(g).state == State::Pending, "GNOME PAC: pending");
    g.gnome->mode = QStringLiteral("weird");
    check(decide(g).state == State::Blocked, "GNOME unknown mode: blocked");
  }

  // --- Routes and exceptions -----------------------------------------------------
  {
    check(hostMatchesExceptions(QStringLiteral("a.internal.example"), {QStringLiteral("internal.example")}), "suffix exception");
    check(hostMatchesExceptions(QStringLiteral("x.corp"), {QStringLiteral(".corp")}), "leading-dot exception");
    check(hostMatchesExceptions(QStringLiteral("x.corp"), {QStringLiteral("*.corp")}), "glob exception");
    check(!hostMatchesExceptions(QStringLiteral("notcorp"), {QStringLiteral(".corp")}), "suffix needs a dot boundary");
    check(hostMatchesExceptions(QStringLiteral("10.1.2.3"), {QStringLiteral("10.0.0.0/8")}), "CIDR exception");
    check(hostMatchesExceptions(QStringLiteral("h.example"), {QStringLiteral("h.example:8080")}), "host:port exception");
    check(hostMatchesExceptions(QStringLiteral("anything"), {QStringLiteral("*")}), "* exception");

    ProxyDecision d = decide(env({{"http_proxy", "http://h:1"}}));
    ProxyRoute r = routeFor(d, QUrl(QStringLiteral("https://site.example/")), nullptr);
    check(r.kind == ProxyRoute::Kind::Proxies && r.proxies.first().host == QLatin1String("h"), "https falls back to the http proxy (CONNECT), never direct");
    d = decide(env({{"https_proxy", "http://s:1"}}));
    r = routeFor(d, QUrl(QStringLiteral("http://site.example/")), nullptr);
    check(r.kind == ProxyRoute::Kind::Blocked, "http with only an https proxy: blocked, never direct");
    d = decide(env({{"all_proxy", "socks5://a:1"}, {"no_proxy", "service.example"}}));
    check(routeFor(d, QUrl(QStringLiteral("http://service.example/")), nullptr).kind == ProxyRoute::Kind::Direct, "configured exception: direct");
    check(routeFor(d, QUrl(QStringLiteral("http://other.example/")), nullptr).kind == ProxyRoute::Kind::Proxies, "other host: proxy");
    check(routeFor(d, QUrl(QStringLiteral("http://127.0.0.1:5/x")), nullptr).kind == ProxyRoute::Kind::Direct, "loopback services: direct");
    d.requireProxy = true;
    check(routeFor(d, QUrl(QStringLiteral("http://service.example/")), nullptr).kind == ProxyRoute::Kind::Proxies, "Require proxy overrides no_proxy");
    check(routeFor(d, QUrl(QStringLiteral("http://127.0.0.1:5/x")), nullptr).kind == ProxyRoute::Kind::Proxies, "Require proxy overrides loopback exemption");
    d.state = State::Direct;
    check(routeFor(d, QUrl(QStringLiteral("http://service.example/")), nullptr).kind == ProxyRoute::Kind::Blocked, "Require proxy rejects inconsistent Direct decision");
    for (State s : {State::Auto, State::Blocked, State::Pending}) {
      ProxyDecision b;
      b.state = s;
      check(routeFor(b, QUrl(QStringLiteral("http://127.0.0.1/")), nullptr).kind == ProxyRoute::Kind::Blocked, "not allowed: even loopback blocked");
      check(routeFor(b, QUrl(QStringLiteral("https://site.example/")), nullptr).kind == ProxyRoute::Kind::Blocked, "auto/blocked/pending: blocked");
    }
  }

  // --- PAC evaluator ---------------------------------------------------------------
  for (const char *answer : {"DIRECT garbage", "NONSENSE; DIRECT", "DIRECT; NONSENSE", "PROXY bad:99999; DIRECT"}) {
    check(parsePacResult(QString::fromLatin1(answer)).kind == ProxyRoute::Kind::Blocked, "Malformed PAC answer must not grant DIRECT");
  }
  {
    if (!pacNoDnsRegression()) return 1;
    check(parsePacResult(QStringLiteral("SOCKS 1.2.3.4:1080")).kind == ProxyRoute::Kind::Blocked, "PAC SOCKS (v4) not used");
    check(parsePacResult(QStringLiteral("nonsense")).kind == ProxyRoute::Kind::Blocked, "unparseable PAC answer: blocked");
    check(parsePacResult(QString()).kind == ProxyRoute::Kind::Blocked, "empty PAC answer: blocked");
    PacEvaluator path(QStringLiteral("function FindProxyForURL(u, h) { return u.indexOf('secret-path') >= 0 ? 'DIRECT' : 'PROXY 1.2.3.4:1'; }"));
    check(parsePacResult(path.evaluate(QUrl(QStringLiteral("https://h.example/secret-path?q")))).kind == ProxyRoute::Kind::Proxies,
          "https URL reaches the PAC without its path");
    check(!PacEvaluator(QStringLiteral("function FindProxyForURL(u,h) {")).valid(), "syntax error: invalid PAC");
    check(!PacEvaluator(QStringLiteral("var x = 1;")).valid(), "no FindProxyForURL: invalid PAC");
    check(!PacEvaluator(QStringLiteral("while (true) {}")).valid(), "PAC looping at load: invalid (bounded)");
    PacEvaluator loop(QStringLiteral("function FindProxyForURL(u, h) { while (true) {} }"));
    QString error;
    QElapsedTimer t;
    t.start();
    const QString answer = loop.evaluate(QUrl(QStringLiteral("http://h/")), 300, &error);
    check(answer.isEmpty() && t.elapsed() < 3000, "PAC looping at evaluation: stopped, no answer");
    PacEvaluator throws(QStringLiteral("function FindProxyForURL(u, h) { throw new Error('x'); }"));
    check(throws.evaluate(QUrl(QStringLiteral("http://h/"))).isEmpty(), "PAC throwing: no answer (blocked)");
    ProxyDecision pacDecision;
    pacDecision.state = State::Pac;
    check(routeFor(pacDecision, QUrl(QStringLiteral("http://h.example/")), &throws).kind == ProxyRoute::Kind::Blocked, "PAC error route: blocked");
    check(PacEvaluator(QString(600 * 1024, QLatin1Char(' '))).valid() == false, "oversized PAC: invalid");
  }

  // --- PAC preflight and the policy's states ---------------------------------------
  {
    const QByteArray pac = "function FindProxyForURL(u, h) { return 'PROXY 127.0.0.1:3128'; }";
    Server server;
    const quint16 port = server.start();
    const auto pacInputs = [&](const QString &path) {
      return kde("ProxyType=2\nProxy Config Script=http://127.0.0.1:" + QByteArray::number(port) + path.toLatin1() + "\n");
    };
    server.response = http(200, pac);
    ProxyDecision d = resolved(pacInputs(QStringLiteral("/ok.pac")));
    check(d.state == State::Pac && !d.pacScript.isEmpty(), "reachable valid PAC: Pac");
    ProxyRoute r = ProxyPolicy::instance().route(QUrl(QStringLiteral("https://site.example/")));
    check(r.kind == ProxyRoute::Kind::Proxies && r.proxies.first().port == 3128, "PAC route through the policy");
    check(!server.lastRequest.contains("Proxy-") && server.lastRequest.startsWith("GET /ok.pac"), "PAC fetched directly from its address");
    server.response = http(404, "nope");
    check(resolved(pacInputs(QStringLiteral("/missing.pac"))).state == State::Blocked, "PAC 404: blocked, not direct");
    server.response = http(302, "", "Location: http://127.0.0.1:1/elsewhere.pac\r\n");
    check(resolved(pacInputs(QStringLiteral("/redirect.pac"))).state == State::Blocked, "PAC redirect: blocked (not followed)");
    server.response = http(200, QByteArray(600 * 1024, ' '));
    check(resolved(pacInputs(QStringLiteral("/big.pac"))).state == State::Blocked, "oversized PAC: blocked");
    server.response = http(200, "function FindProxyForURL(u,h) {");
    check(resolved(pacInputs(QStringLiteral("/broken.pac"))).state == State::Blocked, "invalid PAC script: blocked");
    QTcpServer closed;
    closed.listen(QHostAddress::LocalHost, 0);
    const quint16 closedPort = closed.serverPort();
    closed.close();
    d = resolved(kde("ProxyType=2\nProxy Config Script=http://127.0.0.1:" + QByteArray::number(closedPort) + "/x.pac\n"));
    check(d.state == State::Blocked && d.reason.contains(QLatin1String("PAC")), "unreachable PAC: blocked, never direct");
    QTemporaryDir dir;
    QFile file(dir.filePath(QStringLiteral("proxy.pac")));
    file.open(QIODevice::WriteOnly);
    file.write(pac);
    file.close();
    check(resolved(kde("ProxyType=2\nProxy Config Script=file://" + dir.filePath(QStringLiteral("proxy.pac")).toUtf8() + "\n")).state == State::Pac,
          "PAC file");
    check(resolved(kde("ProxyType=2\nProxy Config Script=file://" + dir.filePath(QStringLiteral("absent.pac")).toUtf8() + "\n")).state == State::Blocked,
          "missing PAC file: blocked");
  }

  // --- Change handling ---------------------------------------------------------------
  {
    ProxyPolicy &policy = ProxyPolicy::instance();
    ProxyInputs current = env({{"http_proxy", "http://first:1"}});
    policy.setInputsProviderForTesting([&current] { return current; });
    QList<ProxyDecision> seen;
    const int listener = policy.addListener([&](const ProxyDecision &d) { seen << d; });
    const ProxyDecision first = policy.decision();
    check(first.state == State::Proxy && first.httpProxy->host == QLatin1String("first"), "initial decision");
    current = env({{"http_proxy", "http://second:1"}});
    policy.invalidate();
    const ProxyDecision second = policy.decision();
    check(second.httpProxy && second.httpProxy->host == QLatin1String("second") && second.generation > first.generation, "a change is picked up");
    current = ProxyInputs{};
    current.settings.requireProxy = true;
    policy.invalidate();
    check(policy.decision().state == State::Blocked, "require-proxy turned on: blocked at once");
    bool directSeen = false;
    for (const ProxyDecision &d : seen) directSeen = directSeen || d.state == State::Direct;
    check(!seen.isEmpty() && !directSeen, "listeners notified; no DIRECT in between");
    policy.removeListener(listener);
  }

  // --- Qt network factory -----------------------------------------------------------
  {
    ProxyPolicy &policy = ProxyPolicy::instance();
    ProxyInputs current;
    policy.setInputsProviderForTesting([&current] { return current; });
    QNetworkAccessManager nam;
    applyProxyPolicy(&nam);
    QNetworkProxyFactory *factory = nam.proxyFactory();
    const auto first = [&](const char *url) { return factory->queryProxy(QNetworkProxyQuery(QUrl(QString::fromLatin1(url)))).value(0); };
    current = env({{"all_proxy", "socks5://127.0.0.1:1080"}});
    policy.invalidate();
    QNetworkProxy p = first("http://site.example/");
    check(p.type() == QNetworkProxy::Socks5Proxy && (p.capabilities() & QNetworkProxy::HostNameLookupCapability), "factory: SOCKS5 with remote DNS");
    current = env({{"http_proxy", "https://198.51.100.1:9"}, {"https_proxy", "https://198.51.100.1:9"}});
    policy.invalidate();
    p = first("https://site.example/");
    check(p.type() == QNetworkProxy::HttpProxy && p.hostName() == QLatin1String("127.0.0.1") && p.port() == 0,
          "factory: an https:// proxy (unsupported by Qt) blocks, never direct");
    current = ProxyInputs{};
    policy.invalidate();
    check(first("http://site.example/").type() == QNetworkProxy::NoProxy, "factory: nothing configured: direct");
    current = kde("ProxyType=3\n");
    policy.invalidate();
    check(first("http://site.example/").port() == 0, "factory: auto (WPAD): blocked");
    // A blocked request fails without a connection anywhere.
    Server target;
    const quint16 port = target.start();
    current = env({{"all_proxy", "socks4://h:1"}});  // unsupported: blocked
    policy.invalidate();
    QNetworkRequest request(QUrl(QStringLiteral("http://127.0.0.2:%1/").arg(port)));
    request.setTransferTimeout(3000);
    QNetworkReply *reply = nam.get(request);
    wait(5000, [&] { return reply->isFinished(); });
    check(reply->isFinished() && reply->error() != QNetworkReply::NoError && target.hits == 0, "blocked request: error, no connection");
    reply->deleteLater();
  }

  // --- Helper environment (yt-dlp) -----------------------------------------------------
  {
    ProxyPolicy &policy = ProxyPolicy::instance();
    ProxyInputs current = env({{"https_proxy", "http://carol:" "S3cr3t-pass-word" "@198.51.100.1:3128"}});
    policy.setInputsProviderForTesting([&current] { return current; });
    QString error;
    auto e = proxyEnvironmentFor(QUrl(QStringLiteral("https://site.example/watch")), &error);
    bool hasCreds = false;
    for (const auto &[k, v] : e.value_or(QList<QPair<QString, QString>>{})) hasCreds = hasCreds || v.contains(secret);
    check(e && !e->isEmpty() && hasCreds, "helper gets the proxy (with its credentials) in its environment");
    current = env({{"all_proxy", "socks5://198.51.100.1:1080"}});
    policy.invalidate();
    e = proxyEnvironmentFor(QUrl(QStringLiteral("https://site.example/watch")), &error);
    check(e && !e->isEmpty() && e->first().second.startsWith(QLatin1String("socks5h://")), "helper SOCKS5 with remote DNS (socks5h)");
    current = ProxyInputs{};
    policy.invalidate();
    e = proxyEnvironmentFor(QUrl(QStringLiteral("https://site.example/watch")), &error);
    check(e && e->isEmpty(), "helper, nothing configured: no proxy variables");
    current = env({{"all_proxy", "socks4://h:1"}});
    policy.invalidate();
    error.clear();
    check(!proxyEnvironmentFor(QUrl(QStringLiteral("https://site.example/watch")), &error) && !error.isEmpty(), "helper, blocked: refused");
    current = kde("ProxyType=3\n");
    policy.invalidate();
    check(!proxyEnvironmentFor(QUrl(QStringLiteral("https://site.example/watch")), &error), "helper, auto (WPAD): refused");

    // The helper reaches hosts DaliNira never sees: it gets the whole policy,
    // never an empty (direct) environment because one target is an exception.
    const auto value = [](const std::optional<QList<QPair<QString, QString>>> &e, const char *name) {
      for (const auto &[k, v] : e.value_or(QList<QPair<QString, QString>>{}))
        if (k == QLatin1String(name)) return v;
      return QStringLiteral("<unset>");
    };
    current = env({{"https_proxy", "http://198.51.100.1:3128"}, {"no_proxy", ".corp.example,10.0.0.0/8,*.lan.example"}});
    policy.invalidate();
    e = proxyEnvironmentFor(QUrl(QStringLiteral("https://wiki.corp.example/v")), &error);
    check(e && value(e, "https_proxy") == QLatin1String("http://198.51.100.1:3128"),
          "helper, exception target: still the proxy for its other hosts");
    check(value(e, "no_proxy").split(QLatin1Char(',')).contains(QLatin1String(".corp.example"))
              && value(e, "no_proxy").split(QLatin1Char(',')).contains(QLatin1String(".lan.example"))
              && !value(e, "no_proxy").contains(QLatin1Char('/')),
          "helper no_proxy: the exceptions it can express (no CIDR: those hosts use the proxy)");
    check(value(e, "http_proxy") == QLatin1String("http://127.0.0.1:0") && value(e, "all_proxy") == QLatin1String("http://127.0.0.1:0"),
          "helper, scheme without a proxy: a dead proxy, never direct");
    e = proxyEnvironmentFor(QUrl(QStringLiteral("http://127.0.0.1:8080/")), &error);
    check(e && value(e, "https_proxy") == QLatin1String("http://198.51.100.1:3128")
              && value(e, "no_proxy").split(QLatin1Char(',')).contains(QLatin1String("127.0.0.1")),
          "helper, loopback target: loopback direct through no_proxy, the rest proxied");
    current.settings.requireProxy = true;
    policy.invalidate();
    e = proxyEnvironmentFor(QUrl(QStringLiteral("https://wiki.corp.example/v")), &error);
    check(e && value(e, "no_proxy").isEmpty() && value(e, "NO_PROXY").isEmpty(), "Required helper proxy removes all direct exemptions");
    current = env({{"http_proxy", "http://198.51.100.1:3128"}});
    policy.invalidate();
    e = proxyEnvironmentFor(QUrl(QStringLiteral("https://site.example/")), &error);
    check(value(e, "https_proxy") == QLatin1String("http://198.51.100.1:3128"), "helper https uses the http proxy, as routeFor does");
    QTemporaryDir pacDir;
    QFile pacFile(pacDir.filePath(QStringLiteral("helper.pac")));
    pacFile.open(QIODevice::WriteOnly);
    pacFile.write("function FindProxyForURL(url, host) {\n"
                  "  if (host == 'direct.example') return 'DIRECT';\n"
                  "  return 'SOCKS5 198.51.100.1:1080; DIRECT';\n}\n");
    pacFile.close();
    const ProxyInputs pacInputs = kde("ProxyType=2\nProxy Config Script=file://" + pacFile.fileName().toUtf8() + "\n");
    check(resolved(pacInputs).state == ProxyDecision::State::Pac, "helper PAC resolved");
    current = pacInputs;
    policy.setInputsProviderForTesting([&current] { return current; });  // resolved() installed its own
    e = proxyEnvironmentFor(QUrl(QStringLiteral("https://site.example/watch")), &error);
    check(e && value(e, "https_proxy") == QLatin1String("socks5h://198.51.100.1:1080")
              && value(e, "http_proxy") == value(e, "https_proxy") && value(e, "all_proxy") == value(e, "https_proxy"),
          "helper, PAC proxy: used for the whole run (socks5h)");
    error.clear();
    check(!proxyEnvironmentFor(QUrl(QStringLiteral("https://direct.example/")), &error) && error.contains(QLatin1String("PAC")),
          "helper, PAC DIRECT for the target: refused (its other hosts cannot follow the PAC)");
    current = ProxyInputs{};
    current.settings.mode = ProxySettings::Mode::Direct;
    policy.invalidate();
    e = proxyEnvironmentFor(QUrl(QStringLiteral("https://site.example/")), &error);
    check(e && e->isEmpty(), "helper, explicit Direct: no proxy variables");
  }

  // --- Round 9: the PAC sandbox (a PAC is untrusted input) -----------------------------
  {
    PacEvaluator ok(QStringLiteral("function FindProxyForURL(u, h) { return 'PROXY 198.51.100.1:3128'; }"));
    check(ok.valid() && ok.sandboxDescription().contains(QLatin1String("landlock")) && ok.sandboxDescription().contains(QLatin1String("seccomp")),
          "PAC sandbox: Landlock and seccomp applied");
    const qint64 pid = ok.sandboxProcessIdForTesting();
    check(pid > 0 && pid != QCoreApplication::applicationPid(), "PAC sandbox: a separate process");
    QFile status(QStringLiteral("/proc/%1/status").arg(pid)), limits(QStringLiteral("/proc/%1/limits").arg(pid));
    const QByteArray st = status.open(QIODevice::ReadOnly) ? status.readAll() : QByteArray();
    const QByteArray lim = limits.open(QIODevice::ReadOnly) ? limits.readAll() : QByteArray();
    check(st.contains("NoNewPrivs:\t1") && st.contains("Seccomp:\t2"), "PAC sandbox: no new privileges, seccomp filter");
    const auto limitLine = [&](const char *name) {
      for (const QByteArray &line : lim.split('\n')) if (line.startsWith(name)) return line.simplified();
      return QByteArray();
    };
    check(limitLine("Max address space").contains("1073741824") && limitLine("Max file size").contains(" 0 ") &&
              limitLine("Max core file size").contains(" 0 ") && limitLine("Max cpu time").contains("30"),
          "PAC sandbox: address space, file size, core and CPU limits");
    check(ok.evaluate(QUrl(QStringLiteral("https://a.example/"))) == QLatin1String("PROXY 198.51.100.1:3128"), "PAC sandbox: answers");
    PacEvaluator echo(QStringLiteral("function FindProxyForURL(u, h) { return u; }"));
    const QUrl fullRequest(QStringLiteral("https://user:secret@a.example:8443/path?key=value#fragment"));
    check(echo.evaluate(fullRequest) == QLatin1String("https://a.example/"),
          "PAC default keeps secure-path URL privacy");
    check(echo.evaluate(fullRequest, 1000, nullptr, PacEvaluator::UrlMode::FullRequestUrl) ==
              QLatin1String("https://a.example:8443/path?key=value"),
          "PAC native full URL retains secure path/query/port without credentials/fragment");
    check(echo.evaluate(QUrl(QStringLiteral("wss://a.example:8443/socket?key=value#fragment")),
                        1000, nullptr, PacEvaluator::UrlMode::FullRequestUrl) ==
              QLatin1String("wss://a.example:8443/socket?key=value"),
          "PAC native full URL retains secure WebSocket path");
    PacEvaluator stalled(QStringLiteral("function FindProxyForURL(u, h) { return 'PROXY 198.51.100.1:3128'; }"));
    const auto stalledPid = stalled.sandboxProcessIdForTesting();
    const bool stopped = stalledPid > 0 && ::kill(pid_t(stalledPid), SIGSTOP) == 0;
    QElapsedTimer backpressure;
    backpressure.start();
    QString stalledError;
    const QString stalledAnswer = stopped ? stalled.evaluate(
        QUrl(QStringLiteral("http://transport.example/") + QString(1024 * 1024, QLatin1Char('x'))), 1000, &stalledError) : QString();
    check(stopped && stalledAnswer.isEmpty() && !stalledError.isEmpty() && backpressure.elapsed() < 4500,
          "PAC helper transport backpressure times out when the child stops reading");
    check(stalled.evaluate(QUrl(QStringLiteral("https://recovered.example/"))) == QLatin1String("PROXY 198.51.100.1:3128"),
          "PAC helper restarts after a blocked transport write");
    // Memory: a PAC that allocates without bound ends only the sandbox.
    check(!PacEvaluator(QStringLiteral("var s = 'x'; while (true) s = s + s; function FindProxyForURL(u, h) { return 'DIRECT'; }")).valid(),
          "PAC allocating without bound at load: invalid, the browser process unaffected");
    PacEvaluator bomb(QStringLiteral("function FindProxyForURL(u, h) { if (h === 'bomb.example') { var a = []; while (true) a.push(new Array(1e6).join('x')); } return 'PROXY 198.51.100.1:3128'; }"));
    QString error;
    QElapsedTimer t;
    t.start();
    check(bomb.valid() && bomb.evaluate(QUrl(QStringLiteral("https://bomb.example/")), 1000, &error).isEmpty() && t.elapsed() < 6000,
          "PAC allocating without bound in a query: failed, bounded");
    check(bomb.evaluate(QUrl(QStringLiteral("https://fine.example/"))) == QLatin1String("PROXY 198.51.100.1:3128"),
          "PAC sandbox restarted after a failed query");
    // Nothing outside: no file, no socket from the PAC's engine (it has no
    // API for them; the sandbox's own restrictions are checked above).
    PacEvaluator probe(QStringLiteral("function FindProxyForURL(u, h) { return typeof XMLHttpRequest + ',' + typeof require + ',' + typeof Qt; }"));
    check(probe.evaluate(QUrl(QStringLiteral("https://a.example/"))) == QLatin1String("undefined,undefined,undefined"),
          "PAC engine: no network, module or Qt API");
  }

  // --- Round 9: the PAC's DIRECT with "Require a proxy" (decision 2) -------------------
  {
    ProxyDecision d;
    d.state = State::Pac;
    d.pacScript = QStringLiteral("function FindProxyForURL(u, h) { if (h === 'direct.example') return 'DIRECT';"
                                 " return 'PROXY 198.51.100.1:3128; DIRECT'; }");
    PacEvaluator pac(d.pacScript);
    ProxyRoute r = routeFor(d, QUrl(QStringLiteral("https://direct.example/")), &pac);
    check(r.kind == ProxyRoute::Kind::Direct, "PAC DIRECT accepted while direct connections are permitted");
    r = routeFor(d, QUrl(QStringLiteral("https://other.example/")), &pac);
    check(r.kind == ProxyRoute::Kind::Proxies && r.pacAllowsDirect, "PAC proxy with DIRECT fallback (permitted)");
    d.requireProxy = true;
    d.exceptions = {QStringLiteral("direct.example")};
    r = routeFor(d, QUrl(QStringLiteral("https://direct.example/")), &pac);
    check(r.kind == ProxyRoute::Kind::Blocked, "Required PAC DIRECT cannot bypass through an exception");
    r = routeFor(d, QUrl(QStringLiteral("http://127.0.0.1/")), &pac);
    check(r.kind == ProxyRoute::Kind::Proxies, "Required PAC evaluates loopback instead of going direct");
    r = routeFor(d, QUrl(QStringLiteral("https://direct.example/")), &pac);
    check(r.kind == ProxyRoute::Kind::Blocked, "Require a proxy: the PAC's DIRECT is refused (blocked)");
    r = routeFor(d, QUrl(QStringLiteral("https://other.example/")), &pac);
    check(r.kind == ProxyRoute::Kind::Proxies && !r.pacAllowsDirect, "Require a proxy: the PAC's DIRECT fallback is dropped");
    ProxyInputs in = kde("ProxyType=2\nProxy Config Script=http://198.51.100.1:9/x.pac\n");
    in.settings.requireProxy = true;
    check(decide(in).requireProxy && decide(in).describe().contains(QLatin1String("require-proxy")), "decision carries Require a proxy");
    PacEvaluator broken(QStringLiteral("function FindProxyForURL(u, h) { throw 1; }"));
    d.requireProxy = false;
    check(routeFor(d, QUrl(QStringLiteral("https://a.example/")), &broken).kind == ProxyRoute::Kind::Blocked,
          "a failed PAC evaluation is never DIRECT");
  }

  // --- Round 9: GIO in DaliNira's process ---------------------------------------------
  {
    ProxyPolicy &policy = ProxyPolicy::instance();
    ProxyInputs now = env({{"all_proxy", "socks5://dave:" "S3cr3t-pass-word" "@198.51.100.1:1080"}});
    policy.setInputsProviderForTesting([&now] { return now; });
    check(installGioProxyResolver(), "GIO: DaliNira's resolver is the default");
    GProxyResolver *resolver = g_proxy_resolver_get_default();
    const auto lookup = [&](const char *uri) {
      GError *e = nullptr;
      char **uris = g_proxy_resolver_lookup(resolver, uri, nullptr, &e);
      QString out;
      if (uris) out = QString::fromUtf8(uris[0] ? uris[0] : "");
      else out = QStringLiteral("error:") + QString::fromUtf8(e ? e->message : "?");
      g_clear_error(&e);
      g_strfreev(uris);
      return out;
    };
    check(lookup("https://a.example/") == QLatin1String("socks5://dave:S3cr3t-pass-word@198.51.100.1:1080"), "GIO: the decision's SOCKS5 proxy (with credentials)");
    now = env({{"all_proxy", "socks4://198.51.100.1:1"}});
    policy.invalidate();
    policy.decision();
    check(lookup("https://a.example/").startsWith(QLatin1String("error:Blocked by DaliNira")), "GIO: blocked -> an error, not direct://");
    now = ProxyInputs{};
    policy.invalidate();
    policy.decision();
    check(lookup("https://a.example/") == QLatin1String("direct://"), "GIO: no proxy configured -> direct://");
    check(lookup("http://127.0.0.1:8080/") == QLatin1String("direct://"), "GIO: loopback direct");
  }

  bool leaked = false;
  for (const QString &line : logged) leaked = leaked || line.contains(secret) || line.contains(QLatin1String("carol:"));
  check(!leaked, "no credential in any log message");
  std::cout << "=== PROXY POLICY: " << (checks - failures) << "/" << checks << " PASSED ===" << std::endl;
  return failures ? 1 : 0;
}
