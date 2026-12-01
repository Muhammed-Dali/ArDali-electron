// GIO first: its headers use the identifier "signals", which Qt defines.
#if defined(DALINIRA_HAS_GIO)
#include <gio/gio.h>
#endif

#include "proxy_policy.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QHostAddress>
#include <QMutex>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcessEnvironment>
#include <QReadWriteLock>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

namespace dalinira::network {
namespace {

constexpr qint64 kMaxPacBytes = 512 * 1024;
constexpr int kPacFetchTimeoutMs = 5000;
constexpr qint64 kPacRefreshMs = 15 * 60 * 1000;   // a validated PAC is fetched again after this
constexpr qint64 kInputsRefreshMs = 5000;          // inputs re-read at least this often

const QStringList &proxyVariables() {
  static const QStringList names{QStringLiteral("http_proxy"), QStringLiteral("HTTP_PROXY"), QStringLiteral("https_proxy"),
                                 QStringLiteral("HTTPS_PROXY"), QStringLiteral("all_proxy"), QStringLiteral("ALL_PROXY"),
                                 QStringLiteral("no_proxy"), QStringLiteral("NO_PROXY")};
  return names;
}

const QStringList &desktopVariables() {
  static const QStringList names{QStringLiteral("XDG_CURRENT_DESKTOP"), QStringLiteral("XDG_SESSION_DESKTOP"),
                                 QStringLiteral("DESKTOP_SESSION"), QStringLiteral("KDE_FULL_SESSION"),
                                 QStringLiteral("GNOME_DESKTOP_SESSION_ID")};
  return names;
}

QString envValue(const QHash<QString, QString> &env, const QString &lower) {
  // The lower-case variable wins (curl, libproxy and the engines agree).
  const QString value = env.value(lower).trimmed();
  return value.isEmpty() ? env.value(lower.toUpper()).trimmed() : value;
}

bool isKdeSession(const QHash<QString, QString> &env) {
  return env.value(QStringLiteral("XDG_CURRENT_DESKTOP")).contains(QLatin1String("KDE"), Qt::CaseInsensitive) ||
         env.value(QStringLiteral("KDE_FULL_SESSION")).compare(QLatin1String("true"), Qt::CaseInsensitive) == 0;
}

bool isGnomeSession(const QHash<QString, QString> &env) {
  const QString desktop = env.value(QStringLiteral("XDG_CURRENT_DESKTOP")) + QLatin1Char(':') +
                          env.value(QStringLiteral("DESKTOP_SESSION")) + QLatin1Char(':') + env.value(QStringLiteral("XDG_SESSION_DESKTOP"));
  for (const char *name : {"GNOME", "Unity", "Budgie", "Cinnamon", "Pantheon"})
    if (desktop.contains(QLatin1String(name), Qt::CaseInsensitive)) return true;
  return !env.value(QStringLiteral("GNOME_DESKTOP_SESSION_ID")).isEmpty();
}

QStringList splitList(const QString &text) {
  QStringList out;
  for (QString item : text.split(QRegularExpression(QStringLiteral("[,\\s]+")), Qt::SkipEmptyParts)) {
    item = item.trimmed();
    if (!item.isEmpty()) out << item;
  }
  return out;
}

ProxyDecision blocked(const QString &source, const QString &reason) {
  ProxyDecision d;
  d.state = ProxyDecision::State::Blocked;
  d.source = source;
  d.reason = reason;
  return d;
}

// Minimal INI reader for kioslaverc's [Proxy Settings] group.
QHash<QString, QString> kdeProxyGroup(const QByteArray &content) {
  QHash<QString, QString> values;
  bool inGroup = false;
  for (const QByteArray &rawLine : content.split('\n')) {
    const QString line = QString::fromUtf8(rawLine).trimmed();
    if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
    if (line.startsWith(QLatin1Char('['))) {
      inGroup = line == QLatin1String("[Proxy Settings]");
      continue;
    }
    if (!inGroup) continue;
    const int eq = line.indexOf(QLatin1Char('='));
    if (eq <= 0) continue;
    QString key = line.left(eq).trimmed();
    key.remove(QRegularExpression(QStringLiteral("\\[\\$[a-z]+\\]$")));  // KDE's [$e] / [$i] markers
    values.insert(key, line.mid(eq + 1).trimmed());
  }
  return values;
}

// KDE writes "http://host port" (a space before the port) as well as "host:port".
QString kdeProxyUri(QString value) {
  value = value.trimmed();
  const QRegularExpression spacedPort(QStringLiteral("^(.*\\S)\\s+(\\d+)$"));
  const auto m = spacedPort.match(value);
  if (m.hasMatch()) value = m.captured(1) + QLatin1Char(':') + m.captured(2);
  return value;
}

}  // namespace

QString ProxyServer::schemeName() const {
  switch (scheme) {
    case Scheme::Http: return QStringLiteral("http");
    case Scheme::Https: return QStringLiteral("https");
    case Scheme::Socks5: return QStringLiteral("socks5h");
  }
  return QStringLiteral("http");
}

QString ProxyServer::redacted() const {
  const QString auth = user.isEmpty() && password.isEmpty() ? QString() : QStringLiteral("***@");
  const QString shownHost = host.contains(QLatin1Char(':')) ? QLatin1Char('[') + host + QLatin1Char(']') : host;
  return QStringLiteral("%1://%2%3:%4").arg(schemeName(), auth, shownHost).arg(port);
}

QString ProxyServer::uri() const {
  QUrl url;
  url.setScheme(schemeName());
  url.setHost(host);
  url.setPort(port);
  if (!user.isEmpty()) url.setUserName(user);
  if (!password.isEmpty()) url.setPassword(password);
  return url.toString(QUrl::FullyEncoded | QUrl::RemovePath);
}

std::optional<ProxyServer> parseProxyUri(const QString &text, QString *error) {
  QString value = text.trimmed();
  const auto fail = [&](const QString &why) {
    if (error) *error = why;
    return std::optional<ProxyServer>();
  };
  if (value.isEmpty()) return fail(QStringLiteral("empty proxy"));
  if (!value.contains(QLatin1String("://"))) value.prepend(QStringLiteral("http://"));
  const QUrl url(value, QUrl::StrictMode);
  if (!url.isValid() || url.host().isEmpty()) return fail(QStringLiteral("unparseable proxy URI"));
  ProxyServer server;
  const QString scheme = url.scheme().toLower();
  if (scheme == QLatin1String("http")) server.scheme = ProxyServer::Scheme::Http;
  else if (scheme == QLatin1String("https")) server.scheme = ProxyServer::Scheme::Https;
  else if (scheme == QLatin1String("socks5") || scheme == QLatin1String("socks5h")) server.scheme = ProxyServer::Scheme::Socks5;
  else return fail(QStringLiteral("unsupported proxy scheme %1:// (supported: http, https, socks5, socks5h)").arg(scheme));
  if (url.path().size() > 1 || url.hasQuery() || url.hasFragment()) return fail(QStringLiteral("a proxy URI has no path, query or fragment"));
  const int defaultPort = server.scheme == ProxyServer::Scheme::Socks5 ? 1080 : server.scheme == ProxyServer::Scheme::Https ? 443 : 80;
  const int port = url.port(defaultPort);
  if (port <= 0 || port > 65535) return fail(QStringLiteral("invalid proxy port"));
  server.host = url.host();
  server.port = quint16(port);
  server.user = url.userName(QUrl::FullyDecoded);
  server.password = url.password(QUrl::FullyDecoded);
  return server;
}

QString ProxyDecision::describe() const {
  QString state_;
  switch (state) {
    case State::Direct: state_ = directReason == DirectReason::UserChoice ? QStringLiteral("DIRECT (chosen)") : QStringLiteral("DIRECT (no proxy configured)"); break;
    case State::Proxy: state_ = QStringLiteral("PROXY"); break;
    case State::Pac: state_ = QStringLiteral("PAC"); break;
    case State::Auto: state_ = QStringLiteral("AUTO"); break;
    case State::Blocked: state_ = QStringLiteral("BLOCKED"); break;
    case State::Pending: state_ = QStringLiteral("PENDING"); break;
  }
  QStringList parts{state_, QStringLiteral("source=") + source};
  if (httpProxy) parts << QStringLiteral("http=") + httpProxy->redacted();
  if (httpsProxy) parts << QStringLiteral("https=") + httpsProxy->redacted();
  if (allProxy) parts << QStringLiteral("all=") + allProxy->redacted();
  if (!pacUrl.isEmpty()) parts << QStringLiteral("pac=") + pacUrl.toString(QUrl::RemoveUserInfo | QUrl::RemoveQuery);
  if (!exceptions.isEmpty()) parts << QStringLiteral("exceptions=%1").arg(exceptions.size());
  if (requireProxy) parts << QStringLiteral("require-proxy");
  if (!reason.isEmpty()) parts << QStringLiteral("reason=") + reason;
  return parts.join(QLatin1Char(' '));
}

namespace {

ProxyDecision fromServers(const QString &source, const QString &http, const QString &https, const QString &all,
                          const QStringList &exceptions) {
  ProxyDecision d;
  d.source = source;
  d.exceptions = exceptions;
  QString error;
  const auto take = [&](const QString &value, std::optional<ProxyServer> &slot, const char *name) {
    if (value.isEmpty()) return true;
    slot = parseProxyUri(value, &error);
    if (!slot) error = QStringLiteral("%1: %2").arg(QLatin1String(name), error);
    return bool(slot);
  };
  if (!take(http, d.httpProxy, "http proxy") || !take(https, d.httpsProxy, "https proxy") || !take(all, d.allProxy, "proxy for all schemes"))
    return blocked(source, error);
  if (!d.httpProxy && !d.httpsProxy && !d.allProxy) return blocked(source, QStringLiteral("no usable proxy in the configuration"));
  d.state = ProxyDecision::State::Proxy;
  return d;
}

ProxyDecision pacDecision(const QString &source, const QString &url, const QStringList &exceptions) {
  QUrl pac(url.trimmed());
  if (pac.isRelative() && url.trimmed().startsWith(QLatin1Char('/'))) pac = QUrl::fromLocalFile(url.trimmed());
  const QString scheme = pac.scheme().toLower();
  if (!pac.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https") && scheme != QLatin1String("file")))
    return blocked(source, QStringLiteral("invalid PAC address (http, https or file only)"));
  ProxyDecision d;
  d.state = ProxyDecision::State::Pending;
  d.source = source;
  d.pacUrl = pac;
  d.exceptions = exceptions;
  d.reason = QStringLiteral("the PAC is being fetched and validated");
  return d;
}

ProxyDecision decideKde(const QHash<QString, QString> &env, const QByteArray &content) {
  const QHash<QString, QString> kde = kdeProxyGroup(content);
  const QString type = kde.value(QStringLiteral("ProxyType"), QStringLiteral("0"));
  const QStringList exceptions = splitList(kde.value(QStringLiteral("NoProxyFor")));
  if (kde.value(QStringLiteral("ReversedException")).compare(QLatin1String("true"), Qt::CaseInsensitive) == 0 && type != QLatin1String("0"))
    return blocked(QStringLiteral("kde"), QStringLiteral("KDE's \"use proxy only for\" (reversed exceptions) is not supported"));
  if (type == QLatin1String("0")) {
    ProxyDecision d;
    d.state = ProxyDecision::State::Direct;
    d.directReason = ProxyDecision::DirectReason::NotConfigured;
    d.source = QStringLiteral("kde");
    return d;
  }
  if (type == QLatin1String("1"))
    return fromServers(QStringLiteral("kde"), kdeProxyUri(kde.value(QStringLiteral("httpProxy"))),
                       kdeProxyUri(kde.value(QStringLiteral("httpsProxy"))),
                       [&] {
                         QString socks = kdeProxyUri(kde.value(QStringLiteral("socksProxy")));
                         // KDE's SOCKS proxy is SOCKS 5 (written as socks://).
                         if (socks.startsWith(QLatin1String("socks://"), Qt::CaseInsensitive)) socks.replace(0, 5, QStringLiteral("socks5"));
                         return socks;
                       }(),
                       exceptions);
  if (type == QLatin1String("2")) return pacDecision(QStringLiteral("kde"), kde.value(QStringLiteral("Proxy Config Script")), exceptions);
  if (type == QLatin1String("3")) {
    ProxyDecision d;
    d.state = ProxyDecision::State::Auto;
    d.source = QStringLiteral("kde");
    d.reason = QStringLiteral("automatic proxy discovery (WPAD) is not supported");
    return d;
  }
  if (type == QLatin1String("4")) {
    // "Use system proxy configuration": the fields name environment variables.
    const auto var = [&](const char *key) { return envValue(env, kde.value(QLatin1String(key)).trimmed().toLower()); };
    const QString http = var("httpProxy"), https = var("httpsProxy"), socks = var("socksProxy");
    if (http.isEmpty() && https.isEmpty() && socks.isEmpty())
      return blocked(QStringLiteral("kde"), QStringLiteral("KDE proxy from environment variables, but they are not set"));
    return fromServers(QStringLiteral("kde"), http, https, socks, exceptions);
  }
  return blocked(QStringLiteral("kde"), QStringLiteral("unknown KDE proxy type"));
}

ProxyDecision decideGnome(const GnomeProxySettings &g) {
  if (g.mode == QLatin1String("none") || g.mode.isEmpty()) {
    ProxyDecision d;
    d.state = ProxyDecision::State::Direct;
    d.directReason = ProxyDecision::DirectReason::NotConfigured;
    d.source = QStringLiteral("gnome");
    return d;
  }
  if (g.mode == QLatin1String("auto")) {
    if (g.autoconfigUrl.trimmed().isEmpty()) {
      ProxyDecision d;
      d.state = ProxyDecision::State::Auto;
      d.source = QStringLiteral("gnome");
      d.reason = QStringLiteral("automatic proxy discovery (WPAD) is not supported");
      return d;
    }
    return pacDecision(QStringLiteral("gnome"), g.autoconfigUrl, g.ignoreHosts);
  }
  if (g.mode != QLatin1String("manual")) return blocked(QStringLiteral("gnome"), QStringLiteral("unknown GNOME proxy mode"));
  const auto server = [](const QString &scheme, const QString &host, int port, const QString &user = {}, const QString &password = {}) {
    if (host.trimmed().isEmpty() || port <= 0) return QString();
    QUrl url;
    url.setScheme(scheme);
    url.setHost(host.trimmed());
    url.setPort(port);
    if (!user.isEmpty()) url.setUserName(user);
    if (!password.isEmpty()) url.setPassword(password);
    return url.toString(QUrl::FullyEncoded);
  };
  const QString http = server(QStringLiteral("http"), g.httpHost, g.httpPort, g.useAuthentication ? g.authUser : QString(),
                              g.useAuthentication ? g.authPassword : QString());
  const QString https = server(QStringLiteral("http"), g.httpsHost, g.httpsPort);  // a CONNECT proxy
  const QString socks = server(QStringLiteral("socks5"), g.socksHost, g.socksPort);
  if (http.isEmpty() && https.isEmpty() && socks.isEmpty())
    return blocked(QStringLiteral("gnome"), QStringLiteral("GNOME manual proxy without a host"));
  return fromServers(QStringLiteral("gnome"), http, https, socks, g.ignoreHosts);
}

}  // namespace

ProxyDecision decide(const ProxyInputs &inputs) {
  const ProxySettings &s = inputs.settings;
  if (!s.valid) return blocked(QStringLiteral("dalinira"), s.invalidReason.isEmpty() ? QStringLiteral("unreadable proxy setting") : s.invalidReason);
  ProxyDecision d;
  if (s.mode == ProxySettings::Mode::Direct) {
    if (s.requireProxy) return blocked(QStringLiteral("dalinira"), QStringLiteral("\"Require a proxy\" is on, but Direct is selected"));
    d.state = ProxyDecision::State::Direct;
    d.directReason = ProxyDecision::DirectReason::UserChoice;
    d.source = QStringLiteral("dalinira");
    return d;
  }
  if (s.mode == ProxySettings::Mode::Manual) {
    d = fromServers(QStringLiteral("dalinira"), QString(), QString(), s.manualProxy, s.manualExceptions);
  } else {
    const QHash<QString, QString> &env = inputs.environment;
    const QString http = envValue(env, QStringLiteral("http_proxy")), https = envValue(env, QStringLiteral("https_proxy")),
                  all = envValue(env, QStringLiteral("all_proxy"));
    if (!http.isEmpty() || !https.isEmpty() || !all.isEmpty()) {
      d = fromServers(QStringLiteral("environment"), http, https, all, splitList(envValue(env, QStringLiteral("no_proxy"))));
    } else if (isKdeSession(env) && inputs.kioslaverc) {
      d = decideKde(env, *inputs.kioslaverc);
    } else if (isGnomeSession(env) && inputs.gnome) {
      d = decideGnome(*inputs.gnome);
    } else {
      d.state = ProxyDecision::State::Direct;
      d.directReason = ProxyDecision::DirectReason::NotConfigured;
      d.source = QStringLiteral("none");
    }
  }
  if (s.requireProxy && d.state == ProxyDecision::State::Direct)
    return blocked(d.source, QStringLiteral("\"Require a proxy\" is on, but no proxy is configured"));
  d.requireProxy = s.requireProxy;
  return d;
}

bool hostMatchesExceptions(const QString &rawHost, const QStringList &exceptions) {
  QString host = rawHost.trimmed().toLower();
  if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']'))) host = host.mid(1, host.size() - 2);
  if (host.isEmpty()) return false;
  const QHostAddress address(host);
  for (QString entry : exceptions) {
    entry = entry.trimmed().toLower();
    if (entry.isEmpty()) continue;
    if (entry == QLatin1String("*")) return true;
    const int slash = entry.indexOf(QLatin1Char('/'));
    if (slash > 0 && !address.isNull()) {
      const auto subnet = QHostAddress::parseSubnet(entry);
      if (!subnet.first.isNull() && address.isInSubnet(subnet)) return true;
      continue;
    }
    // "host:port" entries: the port is ignored (a host exception).
    if (entry.count(QLatin1Char(':')) == 1 && QHostAddress(entry).isNull()) entry = entry.section(QLatin1Char(':'), 0, 0);
    if (entry.startsWith(QLatin1String("*."))) entry = entry.mid(1);
    if (entry.startsWith(QLatin1Char('.'))) {
      if (host.endsWith(entry) || host == entry.mid(1)) return true;
    } else if (host == entry || host.endsWith(QLatin1Char('.') + entry)) {
      return true;
    }
  }
  return false;
}

namespace {
bool isLoopbackHost(const QString &host) {
  const QString h = host.toLower();
  if (h == QLatin1String("localhost") || h.endsWith(QLatin1String(".localhost"))) return true;
  const QHostAddress address(h.startsWith(QLatin1Char('[')) ? h.mid(1, h.size() - 2) : h);
  return !address.isNull() && address.isLoopback();
}

}  // namespace

// The PAC runs in dalinira-pac-sandbox (core/pac_sandbox_main.cpp), never in
// this process: a PAC is untrusted, and the JS engine has no memory limit of
// its own. One sandbox per evaluator, over a socket pair; a sandbox that
// times out, crashes or hits a limit is killed and the evaluation fails
// (BLOCKED for the caller, never DIRECT). It is started again on the next
// evaluation.
QString pacSandboxExecutable() {
  const QString name = QStringLiteral("dalinira-pac-sandbox");
  QStringList candidates;
  if (QCoreApplication::instance()) candidates << QDir(QCoreApplication::applicationDirPath()).filePath(name);
  candidates << QStringLiteral("/usr/lib/dalinira-browser/") + name << QStringLiteral("/usr/local/lib/dalinira-browser/") + name;
  for (const QString &candidate : candidates) {
    const QFileInfo info(candidate);
    if (info.isFile() && info.isExecutable()) return info.canonicalFilePath();
  }
  return {};
}

struct PacEvaluator::Engine {
  QByteArray script;
  pid_t pid = -1;
  int fd = -1;
  QByteArray pending;
  QString sandbox;  // "landlock seccomp" as the sandbox reports it

  ~Engine() { stop(); }
  void stop() {
    if (fd >= 0) ::close(fd);
    fd = -1;
    if (pid > 0) {
      ::kill(pid, SIGKILL);
      ::waitpid(pid, nullptr, 0);
    }
    pid = -1;
    pending.clear();
  }
  bool send(const QByteArray &data, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    qsizetype sent = 0;
    while (sent < data.size()) {
      const qint64 left = timeoutMs - timer.elapsed();
      if (left <= 0) return false;
      const ssize_t n = ::send(fd, data.constData() + sent, size_t(data.size() - sent),
                               MSG_NOSIGNAL | MSG_DONTWAIT);
      if (n < 0 && errno == EINTR) continue;
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        pollfd p{fd, POLLOUT, 0};
        const int ready = ::poll(&p, 1, int(left));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0 || (p.revents & (POLLERR | POLLHUP | POLLNVAL))) return false;
        continue;
      }
      if (n <= 0) return false;
      sent += n;
    }
    return true;
  }
  // One line from the sandbox within `timeoutMs`, or false.
  bool line(int timeoutMs, QByteArray *out) {
    QElapsedTimer timer;
    timer.start();
    while (true) {
      const qsizetype nl = pending.indexOf('\n');
      if (nl >= 0) {
        *out = pending.left(nl);
        pending.remove(0, nl + 1);
        return true;
      }
      const qint64 left = timeoutMs - timer.elapsed();
      if (left <= 0 || pending.size() > 16 * 1024) return false;
      pollfd p{fd, POLLIN, 0};
      const int r = ::poll(&p, 1, int(left));
      if (r < 0 && errno == EINTR) continue;
      if (r <= 0) return false;
      char buffer[4096];
      const ssize_t n = ::recv(fd, buffer, sizeof buffer, MSG_DONTWAIT);
      if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
      if (n <= 0) return false;
      pending.append(buffer, n);
    }
  }
  // Starts the sandbox and loads the script; on failure `error` says why.
  bool start(QString *error) {
    stop();
    const QString executable = pacSandboxExecutable();
    if (executable.isEmpty()) {
      *error = QStringLiteral("the PAC sandbox (dalinira-pac-sandbox) is missing");
      return false;
    }
    int pair[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
      *error = QStringLiteral("the PAC sandbox cannot be started");
      return false;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, pair[1], 0);
    posix_spawn_file_actions_adddup2(&actions, pair[1], 1);
    posix_spawn_file_actions_addopen(&actions, 2, "/dev/null", O_WRONLY, 0);
    const QByteArray path = QFile::encodeName(executable);
    char *const args[] = {const_cast<char *>(path.constData()), nullptr};
    char lang[] = "LANG=C.UTF-8";
    char platform[] = "QT_QPA_PLATFORM=minimal";
    char *const env[] = {lang, platform, nullptr};
    pid_t child = -1;
    const int rc = posix_spawn(&child, path.constData(), &actions, nullptr, args, env);
    posix_spawn_file_actions_destroy(&actions);
    ::close(pair[1]);
    if (rc != 0) {
      ::close(pair[0]);
      *error = QStringLiteral("the PAC sandbox cannot be started");
      return false;
    }
    pid = child;
    fd = pair[0];
    QByteArray answer;
    QElapsedTimer timer;
    timer.start();
    if (!send("S " + QByteArray::number(script.size()) + '\n' + script, 5000) ||
        !line(int(qMax<qint64>(0, 5000 - timer.elapsed())), &answer)) {
      stop();
      *error = QStringLiteral("the PAC sandbox did not load the PAC (time-out, crash or resource limit)");
      return false;
    }
    if (!answer.startsWith("OK")) {
      stop();
      *error = answer.startsWith("E ") ? QString::fromUtf8(answer.mid(2)).left(160) : QStringLiteral("the PAC sandbox failed");
      return false;
    }
    sandbox = QString::fromLatin1(answer.mid(3));
    return true;
  }
};

PacEvaluator::PacEvaluator(const QString &script) : engine_(std::make_unique<Engine>()) {
  engine_->script = script.toUtf8();
  if (engine_->script.size() > kMaxPacBytes) {
    error_ = QStringLiteral("PAC too large");
    return;
  }
  if (engine_->script.isEmpty()) {
    error_ = QStringLiteral("empty PAC");
    return;
  }
  valid_ = engine_->start(&error_);
  if (!valid_) engine_->script.clear();
}

PacEvaluator::~PacEvaluator() = default;

QString PacEvaluator::sandboxDescription() const { return engine_ ? engine_->sandbox : QString(); }

qint64 PacEvaluator::sandboxProcessIdForTesting() const { return engine_ ? qint64(engine_->pid) : -1; }

QString PacEvaluator::evaluate(const QUrl &url, int timeoutMs, QString *error, UrlMode mode) {
  if (!valid_) {
    if (error) *error = error_;
    return {};
  }
  // A sandbox that ended (a previous time-out, crash or limit) starts again.
  if (engine_->fd < 0) {
    QString why;
    if (!engine_->start(&why)) {
      if (error) *error = why;
      return {};
    }
  }
  // Secure-path privacy: for https/wss the PAC sees only scheme and host.
  QUrl shown = url.adjusted(QUrl::RemoveUserInfo | QUrl::RemoveFragment);
  if (mode == UrlMode::SecurePathPrivacy &&
      (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("wss")))
    shown = QUrl(QStringLiteral("%1://%2/").arg(url.scheme(), url.host()));
  QByteArray query = "Q " + shown.toString(QUrl::FullyEncoded).toUtf8() + '\t' + url.host().toUtf8() + '\n';
  query.replace('\r', ' ');
  QByteArray answer;
  // The sandbox stops a query after 1 s itself; this bound covers a sandbox
  // that no longer answers at all.
  const int budget = qMax(timeoutMs, 1000) + 500;
  QElapsedTimer timer;
  timer.start();
  if (!engine_->send(query, budget) ||
      !engine_->line(int(qMax<qint64>(0, budget - timer.elapsed())), &answer)) {
    engine_->stop();
    if (error) *error = QStringLiteral("PAC evaluation failed (time-out, crash or resource limit)");
    return {};
  }
  if (!answer.startsWith("A ")) {
    if (error) *error = answer.startsWith("E ") ? QString::fromUtf8(answer.mid(2)).left(160) : QStringLiteral("PAC evaluation failed");
    return {};
  }
  return QString::fromUtf8(answer.mid(2));
}

ProxyRoute parsePacResult(const QString &result) {
  ProxyRoute route;
  // Validate the entire answer before accepting any DIRECT entry. Otherwise
  // "DIRECT garbage" or "NONSENSE; DIRECT" silently becomes permission.
  for (const QString &rawEntry : result.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
    const QStringList parts = rawEntry.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.isEmpty()) continue;
    const QString kind = parts.first().toUpper();
    if (kind == QLatin1String("DIRECT") && parts.size() == 1) continue;
    QString scheme;
    if (kind == QLatin1String("PROXY") || kind == QLatin1String("HTTP")) scheme = QStringLiteral("http");
    else if (kind == QLatin1String("HTTPS")) scheme = QStringLiteral("https");
    else if (kind == QLatin1String("SOCKS5") || kind == QLatin1String("SOCKS") || kind == QLatin1String("SOCKS4")) scheme = QStringLiteral("socks5");
    if (parts.size() != 2 || scheme.isEmpty() || !parseProxyUri(scheme + QStringLiteral("://") + parts.at(1), nullptr)) {
      route.kind = ProxyRoute::Kind::Blocked;
      route.reason = QStringLiteral("the PAC returned a malformed answer");
      return route;
    }
  }
  for (const QString &rawEntry : result.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
    const QStringList parts = rawEntry.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    if (parts.isEmpty()) continue;
    const QString kind = parts.first().toUpper();
    if (kind == QLatin1String("DIRECT")) {
      if (route.proxies.isEmpty()) {
        route.kind = ProxyRoute::Kind::Direct;
        return route;
      }
      route.pacAllowsDirect = true;
      break;
    }
    if (parts.size() != 2) continue;
    QString scheme;
    if (kind == QLatin1String("PROXY") || kind == QLatin1String("HTTP")) scheme = QStringLiteral("http");
    else if (kind == QLatin1String("HTTPS")) scheme = QStringLiteral("https");
    else if (kind == QLatin1String("SOCKS5")) scheme = QStringLiteral("socks5");
    else continue;  // SOCKS / SOCKS4: no remote DNS, not used
    if (const auto server = parseProxyUri(scheme + QStringLiteral("://") + parts.at(1), nullptr)) route.proxies << *server;
  }
  if (route.proxies.isEmpty()) {
    route.kind = ProxyRoute::Kind::Blocked;
    route.reason = QStringLiteral("the PAC returned no usable proxy");
  } else {
    route.kind = ProxyRoute::Kind::Proxies;
  }
  return route;
}

ProxyRoute routeFor(const ProxyDecision &decision, const QUrl &target, PacEvaluator *pac, PacEvaluator::UrlMode mode) {
  ProxyRoute route;
  const QString host = target.host();
  if (decision.requireProxy && decision.state == ProxyDecision::State::Direct) {
    route.kind = ProxyRoute::Kind::Blocked;
    route.reason = QStringLiteral("\"Require a proxy\" is on: Direct is not permitted");
    return route;
  }
  // DaliNira's own loopback services (the local media player) never use a proxy.
  if (!decision.requireProxy && decision.allowsConnections() && isLoopbackHost(host)) {
    route.kind = ProxyRoute::Kind::Direct;
    return route;
  }
  switch (decision.state) {
    case ProxyDecision::State::Direct:
      route.kind = ProxyRoute::Kind::Direct;
      return route;
    case ProxyDecision::State::Proxy: {
      if (!decision.requireProxy && hostMatchesExceptions(host, decision.exceptions)) {
        route.kind = ProxyRoute::Kind::Direct;  // an explicit exception of the configuration
        return route;
      }
      const QString scheme = target.scheme().toLower();
      std::optional<ProxyServer> server;
      if (scheme == QLatin1String("https") || scheme == QLatin1String("wss"))
        server = decision.httpsProxy ? decision.httpsProxy : decision.allProxy ? decision.allProxy : decision.httpProxy;
      else if (scheme == QLatin1String("http") || scheme == QLatin1String("ws"))
        server = decision.httpProxy ? decision.httpProxy : decision.allProxy;
      else
        server = decision.allProxy;
      if (!server) {
        route.kind = ProxyRoute::Kind::Blocked;
        route.reason = QStringLiteral("no configured proxy covers %1 requests").arg(scheme);
        return route;
      }
      route.kind = ProxyRoute::Kind::Proxies;
      route.proxies << *server;
      return route;
    }
    case ProxyDecision::State::Pac: {
      if (!decision.requireProxy && hostMatchesExceptions(host, decision.exceptions)) {
        route.kind = ProxyRoute::Kind::Direct;
        return route;
      }
      if (!pac || !pac->valid()) {
        route.kind = ProxyRoute::Kind::Blocked;
        route.reason = QStringLiteral("the PAC is not available");
        return route;
      }
      QString error;
      const QString answer = pac->evaluate(target, 1000, &error, mode);
      if (answer.isEmpty()) {
        route.kind = ProxyRoute::Kind::Blocked;
        route.reason = error.isEmpty() ? QStringLiteral("the PAC returned nothing") : error;
        return route;
      }
      ProxyRoute pacRoute = parsePacResult(answer);
      if (decision.requireProxy) {
        // A required proxy: the PAC's DIRECT is never permission to bypass it.
        pacRoute.pacAllowsDirect = false;
        if (pacRoute.kind == ProxyRoute::Kind::Direct) {
          pacRoute.kind = ProxyRoute::Kind::Blocked;
          pacRoute.reason = QStringLiteral("\"Require a proxy\" is on: the PAC's DIRECT is not used");
        }
      }
      return pacRoute;
    }
    case ProxyDecision::State::Auto:
    case ProxyDecision::State::Blocked:
    case ProxyDecision::State::Pending:
      break;
  }
  route.kind = ProxyRoute::Kind::Blocked;
  route.reason = decision.reason.isEmpty() ? QStringLiteral("no proxy decision") : decision.reason;
  return route;
}

ProxySettings loadSettings(const QString &preferencesFile) {
  ProxySettings s;
  if (preferencesFile.isEmpty() || !QFileInfo::exists(preferencesFile)) return s;  // the default: System
  const QSettings prefs(preferencesFile, QSettings::IniFormat);
  if (prefs.status() != QSettings::NoError) {
    s.valid = false;
    s.invalidReason = QStringLiteral("the preferences file is unreadable");
    return s;
  }
  const QString mode = prefs.value(QStringLiteral("network/proxyMode"), QStringLiteral("system")).toString().trimmed().toLower();
  if (mode == QLatin1String("system")) s.mode = ProxySettings::Mode::System;
  else if (mode == QLatin1String("direct")) s.mode = ProxySettings::Mode::Direct;
  else if (mode == QLatin1String("manual")) s.mode = ProxySettings::Mode::Manual;
  else {
    s.valid = false;
    s.invalidReason = QStringLiteral("unknown proxy mode in the preferences");
  }
  s.manualProxy = prefs.value(QStringLiteral("network/proxy")).toString();
  const QVariant exceptions = prefs.value(QStringLiteral("network/proxyExceptions"));
  s.manualExceptions = exceptions.typeId() == QMetaType::QStringList ? exceptions.toStringList() : splitList(exceptions.toString());
  s.requireProxy = prefs.value(QStringLiteral("network/requireProxy"), false).toBool();
  return s;
}

#if defined(DALINIRA_HAS_GIO)
namespace {
std::optional<GnomeProxySettings> readGnome() {
  GSettingsSchemaSource *source = g_settings_schema_source_get_default();
  GSettingsSchema *schema = source ? g_settings_schema_source_lookup(source, "org.gnome.system.proxy", TRUE) : nullptr;
  if (!schema) return std::nullopt;
  GSettings *settings = g_settings_new_full(schema, nullptr, nullptr);
  g_settings_schema_unref(schema);
  const auto str = [](GSettings *s, const char *key) {
    gchar *value = g_settings_get_string(s, key);
    const QString out = QString::fromUtf8(value ? value : "");
    g_free(value);
    return out;
  };
  GnomeProxySettings g;
  g.mode = str(settings, "mode");
  g.autoconfigUrl = str(settings, "autoconfig-url");
  gchar **ignore = g_settings_get_strv(settings, "ignore-hosts");
  for (gchar **i = ignore; i && *i; ++i) g.ignoreHosts << QString::fromUtf8(*i);
  g_strfreev(ignore);
  const auto child = [&](const char *name, QString &host, int &port) {
    GSettings *c = g_settings_get_child(settings, name);
    if (!c) return;
    host = str(c, "host");
    port = g_settings_get_int(c, "port");
    if (QByteArray(name) == "http") {
      g.useAuthentication = g_settings_get_boolean(c, "use-authentication");
      g.authUser = str(c, "authentication-user");
      g.authPassword = str(c, "authentication-password");
    }
    g_object_unref(c);
  };
  child("http", g.httpHost, g.httpPort);
  child("https", g.httpsHost, g.httpsPort);
  child("socks", g.socksHost, g.socksPort);
  g_object_unref(settings);
  return g;
}
}  // namespace
#endif

ProxyInputs systemInputs(const QString &preferencesFile) {
  ProxyInputs inputs;
  const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  for (const QString &name : proxyVariables() + desktopVariables())
    if (env.contains(name)) inputs.environment.insert(name, env.value(name));
  const QString kioslaverc = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation) + QStringLiteral("/kioslaverc");
  QFile kde(kioslaverc);
  if (kde.open(QIODevice::ReadOnly)) inputs.kioslaverc = kde.read(256 * 1024);
#if defined(DALINIRA_HAS_GIO)
  if (isGnomeSession(inputs.environment)) inputs.gnome = readGnome();
#endif
  inputs.settings = loadSettings(preferencesFile);
  return inputs;
}

// ---------------------------------------------------------------------------

namespace {
QMutex s_preferencesMutex;
QString s_preferencesFile;

QString preferencesFilePath() {
  const QMutexLocker locker(&s_preferencesMutex);
  if (!s_preferencesFile.isEmpty()) return s_preferencesFile;
  return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/browser-preferences.ini");
}

QString inputsFingerprint(const ProxyInputs &inputs) {
  QStringList parts;
  QStringList keys = inputs.environment.keys();
  keys.sort();
  for (const QString &k : keys) parts << k + QLatin1Char('=') + inputs.environment.value(k);
  parts << QString::fromUtf8(inputs.kioslaverc.value_or(QByteArray("-")));
  if (inputs.gnome) {
    const GnomeProxySettings &g = *inputs.gnome;
    parts << g.mode << g.autoconfigUrl << g.httpHost << QString::number(g.httpPort) << g.httpsHost << QString::number(g.httpsPort)
          << g.socksHost << QString::number(g.socksPort) << g.ignoreHosts.join(QLatin1Char(',')) << QString::number(g.useAuthentication)
          << g.authUser << g.authPassword;
  }
  const ProxySettings &s = inputs.settings;
  parts << QString::number(int(s.mode)) << s.manualProxy << s.manualExceptions.join(QLatin1Char(',')) << QString::number(s.requireProxy)
        << QString::number(s.valid);
  return parts.join(QLatin1Char('\x1f'));
}

QString environmentFingerprint() {
  const QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  QStringList parts;
  for (const QString &name : proxyVariables() + desktopVariables()) parts << name + QLatin1Char('=') + env.value(name);
  return parts.join(QLatin1Char('\x1f'));
}

// A PAC evaluator per thread and PAC generation (QJSEngine is thread-affine).
struct ThreadPac {
  quint64 generation = 0;
  std::unique_ptr<PacEvaluator> evaluator;
};
thread_local ThreadPac t_pac;
}  // namespace

struct ProxyPolicy::Private {
  mutable QReadWriteLock lock;
  ProxyDecision current;            // what clients get
  QString fingerprint;              // of the inputs current was decided from
  QString envFingerprint;
  bool dirty = true;
  QElapsedTimer lastRead;
  std::function<ProxyInputs()> provider;
  quint64 generation = 0;
  // PAC
  QUrl pacFetching;
  QUrl pacCachedUrl;
  QString pacCachedScript;
  qint64 pacCachedAt = 0;
  QNetworkAccessManager *pacNetwork = nullptr;
  QPointer<QNetworkReply> pacReply;
  // Change tracking
  QFileSystemWatcher *watcher = nullptr;
  std::map<int, std::function<void(const ProxyDecision &)>> listeners;
  int nextListener = 1;
  QList<std::function<void(const ProxyDecision &)>> waiters;
#if defined(DALINIRA_HAS_GIO)
  GSettings *gnomeWatch = nullptr;
#endif

  ProxyPolicy *self = nullptr;

  void publish(ProxyDecision next) {
    {
      QWriteLocker locker(&lock);
      const bool changed = next.state != current.state || next.describe() != current.describe() || next.pacScript != current.pacScript;
      next.generation = changed ? ++generation : current.generation;
      current = next;
      if (!changed) return;
    }
    const ProxyDecision copy = decisionCopy();
    qInfo().noquote() << "[ProxyPolicy]" << copy.describe();
    for (const auto &[id, listener] : listeners) listener(copy);
    if (copy.state != ProxyDecision::State::Pending) {
      const auto pending = std::move(waiters);
      waiters.clear();
      for (const auto &waiter : pending) waiter(copy);
    }
  }

  ProxyDecision decisionCopy() const {
    QReadLocker locker(&lock);
    return current;
  }

  void ensureWatchers() {
    if (watcher || provider) return;
    watcher = new QFileSystemWatcher(QCoreApplication::instance());
    const QString config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const QString prefs = preferencesFilePath();
    for (const QString &path : {config + QStringLiteral("/kioslaverc"), prefs})
      if (QFileInfo::exists(path)) watcher->addPath(path);
    // Directories too: editors and KDE replace the file atomically.
    for (const QString &dir : {config, QFileInfo(prefs).absolutePath()})
      if (QFileInfo(dir).isDir()) watcher->addPath(dir);
    QObject::connect(watcher, &QFileSystemWatcher::fileChanged, watcher, [this](const QString &) { dirty = true; });
    QObject::connect(watcher, &QFileSystemWatcher::directoryChanged, watcher, [this](const QString &) { dirty = true; });
#if defined(DALINIRA_HAS_GIO)
    GSettingsSchemaSource *source = g_settings_schema_source_get_default();
    if (GSettingsSchema *schema = source ? g_settings_schema_source_lookup(source, "org.gnome.system.proxy", TRUE) : nullptr) {
      gnomeWatch = g_settings_new_full(schema, nullptr, nullptr);
      g_settings_schema_unref(schema);
      g_signal_connect(gnomeWatch, "changed", G_CALLBACK(+[](GSettings *, gchar *, gpointer data) {
        static_cast<Private *>(data)->dirty = true;
      }), this);
    }
#endif
  }

  void refresh() {
    ensureWatchers();
    const QString env = environmentFingerprint();
    if (!dirty && env == envFingerprint && lastRead.isValid() && lastRead.elapsed() < kInputsRefreshMs &&
        !(current.state == ProxyDecision::State::Pac && QDateTime::currentMSecsSinceEpoch() - pacCachedAt > kPacRefreshMs))
      return;
    dirty = false;
    envFingerprint = env;
    lastRead.restart();
    const ProxyInputs inputs = provider ? provider() : systemInputs(preferencesFilePath());
    const QString fp = inputsFingerprint(inputs);
    ProxyDecision next = decide(inputs);
    if (next.state == ProxyDecision::State::Pending && !next.pacUrl.isEmpty()) {
      const bool cached = pacCachedUrl == next.pacUrl && !pacCachedScript.isEmpty() &&
                          QDateTime::currentMSecsSinceEpoch() - pacCachedAt <= kPacRefreshMs;
      if (cached) {
        next.state = ProxyDecision::State::Pac;
        next.pacScript = pacCachedScript;
        next.reason.clear();
      } else {
        // While a PAC is fetched again for the same address, the last
        // validated one stays in force: no window without a decision.
        if (current.state == ProxyDecision::State::Pac && current.pacUrl == next.pacUrl) {
          next = current;
        }
        startPacFetch(next.pacUrl, fp);
      }
    }
    fingerprint = fp;
    publish(next);
  }

  void pacFinished(const QUrl &url, const QString &fp, bool ok, const QByteArray &body, const QString &error) {
    if (pacFetching == url) pacFetching = QUrl();
    if (fp != fingerprint) return;  // inputs changed meanwhile: the next refresh decides
    ProxyDecision next = decide(provider ? provider() : systemInputs(preferencesFilePath()));
    if (next.pacUrl != url) return;
    QString why = error;
    if (ok) {
      const QString script = QString::fromUtf8(body);
      PacEvaluator check(script);
      if (check.valid()) {
        pacCachedUrl = url;
        pacCachedScript = script;
        pacCachedAt = QDateTime::currentMSecsSinceEpoch();
        next.state = ProxyDecision::State::Pac;
        next.pacScript = script;
        next.reason.clear();
        publish(next);
        return;
      }
      why = check.error();
    }
    // Unreachable or invalid: never DIRECT (also when a PAC that worked before
    // becomes unavailable).
    pacCachedScript.clear();
    publish(blocked(next.source, QStringLiteral("the PAC cannot be used: ") + why));
  }

  void startPacFetch(const QUrl &url, const QString &fp) {
    if (pacFetching == url) return;
    pacFetching = url;
    if (url.isLocalFile()) {
      QFile file(url.toLocalFile());
      QByteArray body;
      bool ok = false;
      QString error;
      if (!file.open(QIODevice::ReadOnly)) error = QStringLiteral("the PAC file cannot be read");
      else if (file.size() > kMaxPacBytes) error = QStringLiteral("the PAC file is too large");
      else { body = file.readAll(); ok = true; }
      QTimer::singleShot(0, QCoreApplication::instance(), [this, url, fp, ok, body, error] { pacFinished(url, fp, ok, body, error); });
      return;
    }
    if (!pacNetwork) {
      pacNetwork = new QNetworkAccessManager(QCoreApplication::instance());
      // The PAC itself is fetched directly from its configured address: it
      // names the proxies, so it cannot be fetched through them.
      pacNetwork->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    }
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(kPacFetchTimeoutMs);
    QNetworkReply *reply = pacNetwork->get(request);
    pacReply = reply;
    QObject::connect(reply, &QNetworkReply::downloadProgress, reply, [reply](qint64 received, qint64 total) {
      if (received > kMaxPacBytes || total > kMaxPacBytes) reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, reply, [this, reply, url, fp] {
      const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
      const QByteArray body = reply->read(kMaxPacBytes + 1);
      QString error;
      bool ok = false;
      if (reply->error() != QNetworkReply::NoError) error = QStringLiteral("the PAC cannot be fetched (%1)").arg(int(reply->error()));
      else if (status != 200) error = QStringLiteral("the PAC server answered %1 (redirects are not followed)").arg(status);
      else if (body.size() > kMaxPacBytes) error = QStringLiteral("the PAC is too large");
      else ok = true;
      reply->deleteLater();
      pacFinished(url, fp, ok, body, error);
    });
  }
};

ProxyPolicy::ProxyPolicy() : d(std::make_unique<Private>()) { d->self = this; }
ProxyPolicy::~ProxyPolicy() = default;

ProxyPolicy &ProxyPolicy::instance() {
  static ProxyPolicy policy;
  return policy;
}

void ProxyPolicy::setPreferencesFile(const QString &path) {
  {
    const QMutexLocker locker(&s_preferencesMutex);
    s_preferencesFile = path;
  }
  instance().invalidate();
}

void ProxyPolicy::invalidate() { d->dirty = true; }

void ProxyPolicy::setInputsProviderForTesting(std::function<ProxyInputs()> provider) {
  d->provider = std::move(provider);
  d->pacCachedScript.clear();
  d->pacCachedUrl = QUrl();
  d->dirty = true;
}

ProxyDecision ProxyPolicy::decision() {
  if (QCoreApplication::instance() && QThread::currentThread() == QCoreApplication::instance()->thread()) d->refresh();
  return d->decisionCopy();
}

ProxyDecision ProxyPolicy::decisionSnapshot() const { return d->decisionCopy(); }

ProxyRoute ProxyPolicy::route(const QUrl &target) {
  const ProxyDecision current = decision();
  PacEvaluator *pac = nullptr;
  if (current.state == ProxyDecision::State::Pac) {
    if (t_pac.generation != current.generation || !t_pac.evaluator) {
      t_pac.evaluator = std::make_unique<PacEvaluator>(current.pacScript);
      t_pac.generation = current.generation;
    }
    pac = t_pac.evaluator.get();
  }
  return routeFor(current, target, pac);
}

void ProxyPolicy::whenResolved(int timeoutMs, std::function<void(const ProxyDecision &)> callback) {
  const ProxyDecision now = decision();
  if (now.state != ProxyDecision::State::Pending) {
    QTimer::singleShot(0, QCoreApplication::instance(), [callback, now] { callback(now); });
    return;
  }
  auto fired = std::make_shared<bool>(false);
  auto once = [callback, fired](const ProxyDecision &decision) {
    if (*fired) return;
    *fired = true;
    callback(decision);
  };
  d->waiters << once;
  QTimer::singleShot(timeoutMs, QCoreApplication::instance(), [this, once] { once(decision()); });
}

int ProxyPolicy::addListener(std::function<void(const ProxyDecision &)> listener) {
  const int id = d->nextListener++;
  d->listeners.emplace(id, std::move(listener));
  return id;
}

void ProxyPolicy::removeListener(int id) { d->listeners.erase(id); }

// ---------------------------------------------------------------------------

namespace {
// Fails at once and never leaves the machine: a refused loopback port, by IP
// (no name lookup for the proxy, none for the target behind an HTTP proxy).
QNetworkProxy blockedProxy() { return QNetworkProxy(QNetworkProxy::HttpProxy, QStringLiteral("127.0.0.1"), 0); }

class PolicyProxyFactory final : public QNetworkProxyFactory {
 public:
  QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery &query) override {
    QUrl target = query.url();
    if (target.isEmpty()) {
      target.setScheme(query.protocolTag().isEmpty() ? QStringLiteral("http") : query.protocolTag());
      target.setHost(query.peerHostName());
      if (query.peerPort() > 0) target.setPort(query.peerPort());
    }
    const ProxyRoute route = ProxyPolicy::instance().route(target);
    if (route.kind == ProxyRoute::Kind::Direct) return {QNetworkProxy(QNetworkProxy::NoProxy)};
    if (route.kind == ProxyRoute::Kind::Proxies) {
      for (const ProxyServer &server : route.proxies) {
        if (server.scheme == ProxyServer::Scheme::Http) {
          QNetworkProxy proxy(QNetworkProxy::HttpProxy, server.host, server.port, server.user, server.password);
          return {proxy};
        }
        if (server.scheme == ProxyServer::Scheme::Socks5) {
          QNetworkProxy proxy(QNetworkProxy::Socks5Proxy, server.host, server.port, server.user, server.password);
          // The proxy resolves names: no local DNS for proxied hosts.
          proxy.setCapabilities(proxy.capabilities() | QNetworkProxy::HostNameLookupCapability);
          return {proxy};
        }
        // https:// (TLS to the proxy): Qt has no such proxy type; next entry.
      }
    }
    return {blockedProxy()};
  }
};
}  // namespace

void applyProxyPolicy(QNetworkAccessManager *manager) {
  if (manager) manager->setProxyFactory(new PolicyProxyFactory);
}

namespace {
// What a helper understands as no_proxy (curl / Python urllib, yt-dlp): host
// and domain suffixes. Entries it cannot express (CIDR) are left out, so those
// hosts use the proxy: a mismatch never makes a connection direct.
QString helperNoProxy(const QStringList &exceptions) {
  QStringList out{QStringLiteral("localhost"), QStringLiteral("127.0.0.1"), QStringLiteral("::1")};
  for (QString entry : exceptions) {
    entry = entry.trimmed().toLower();
    if (entry.isEmpty() || entry.contains(QLatin1Char('/'))) continue;
    if (entry.count(QLatin1Char(':')) == 1 && QHostAddress(entry).isNull()) entry = entry.section(QLatin1Char(':'), 0, 0);
    if (entry.startsWith(QLatin1String("*."))) entry = entry.mid(1);
    if (!entry.isEmpty()) out << entry;
  }
  out.removeDuplicates();
  return out.join(QLatin1Char(','));
}
}  // namespace

std::optional<QList<QPair<QString, QString>>> proxyEnvironmentFor(const QUrl &target, QString *error) {
  ProxyPolicy &policy = ProxyPolicy::instance();
  const ProxyDecision decision = policy.decision();
  if (!decision.allowsConnections()) {
    if (error) *error = decision.reason.isEmpty() ? QStringLiteral("the proxy policy is not resolved") : decision.reason;
    return std::nullopt;
  }
  // A helper opens connections to hosts DaliNira never sees (a CDN, for
  // example), so it gets the policy as a whole, not one target's route: no
  // proxy variables only when the whole decision is Direct.
  if (decision.state == ProxyDecision::State::Direct) return QList<QPair<QString, QString>>{};
  QList<QPair<QString, QString>> env;
  const auto set = [&env](const char *name, const QString &value) {
    env << qMakePair(QString::fromLatin1(name), value);
    env << qMakePair(QString::fromLatin1(name).toUpper(), value);
  };
  // A scheme without a proxy gets a dead one: the helper fails, never goes direct.
  const QString dead = QStringLiteral("http://127.0.0.1:0");
  const auto uriOf = [&dead](const std::optional<ProxyServer> &server) { return server ? server->uri() : dead; };
  if (decision.state == ProxyDecision::State::Proxy) {
    // The same choice per scheme as routeFor().
    set("http_proxy", uriOf(decision.httpProxy ? decision.httpProxy : decision.allProxy));
    set("https_proxy", uriOf(decision.httpsProxy ? decision.httpsProxy
                             : decision.allProxy ? decision.allProxy : decision.httpProxy));
    set("all_proxy", uriOf(decision.allProxy));
    set("no_proxy", decision.requireProxy ? QString() : helperNoProxy(decision.exceptions));
    return env;
  }
  // Pac: the helper cannot ask the PAC per host, so the target's PAC proxy is
  // used for its whole run. A PAC that sends the target DIRECT would leave its
  // other hosts unrouted: refused.
  const ProxyRoute route = policy.route(target);
  if (route.kind == ProxyRoute::Kind::Proxies && !route.proxies.isEmpty()) {
    const QString uri = route.proxies.first().uri();
    set("http_proxy", uri);
    set("https_proxy", uri);
    set("all_proxy", uri);
    set("no_proxy", decision.requireProxy ? QString() : helperNoProxy({}));
    return env;
  }
  if (error) {
    *error = route.kind == ProxyRoute::Kind::Direct
        ? QStringLiteral("the PAC sends this address direct, and the helper's other connections cannot follow the PAC")
        : (route.reason.isEmpty() ? QStringLiteral("no proxy route") : route.reason);
  }
  return std::nullopt;
}

}  // namespace dalinira::network
