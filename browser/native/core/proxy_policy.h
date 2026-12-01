#pragma once

// DaliNira's one proxy decision (P2.0). Every DaliNira network client that
// adopts it uses the same answer; none falls back to a direct connection on
// its own. A configured or required proxy that cannot be used is BLOCKED:
// never DIRECT. DIRECT comes only from an explicit choice (DaliNira's "Direct"
// setting) or from a system configuration that names no proxy at all.
//
// Sources, in order: DaliNira's own setting (browser-preferences.ini,
// [network]), then the environment (http_proxy, https_proxy, all_proxy,
// no_proxy, upper-case too), then the desktop's configuration (KDE
// kioslaverc, GNOME org.gnome.system.proxy). DaliNira parses them itself;
// libproxy is not used (it turns an unusable proxy into DIRECT).
//
// Credentials stay inside ProxyServer: describe(), redacted() and every
// reason string carry none.

#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <functional>
#include <memory>
#include <optional>

class QNetworkAccessManager;

namespace dalinira::network {

struct ProxyServer {
  enum class Scheme { Http, Https, Socks5 };
  Scheme scheme = Scheme::Http;
  QString host;
  quint16 port = 0;
  QString user;
  QString password;
  // SOCKS5: the proxy resolves names (socks5h semantics). DaliNira never
  // resolves a name locally for a SOCKS5 proxy.
  QString schemeName() const;
  QString redacted() const;        // scheme://[***@]host:port
  QString uri() const;             // scheme://[user:password@]host:port (only for a child's environment)
  bool operator==(const ProxyServer &other) const = default;
};

// Parses a proxy URI as configured (env, KDE, DaliNira). Accepted schemes:
// http (also no scheme), https, socks5, socks5h. socks:// and socks4 are
// rejected (ambiguous / no remote DNS).
std::optional<ProxyServer> parseProxyUri(const QString &text, QString *error);

struct ProxySettings {
  enum class Mode { System, Direct, Manual };
  Mode mode = Mode::System;
  QString manualProxy;             // URI, for Manual
  QStringList manualExceptions;    // hosts / domains / CIDR-free suffixes
  bool requireProxy = false;       // never DIRECT, whatever the source says
  bool valid = true;               // false: the stored setting is unreadable or unknown
  QString invalidReason;
};

struct GnomeProxySettings {
  QString mode;                    // none, manual, auto
  QString autoconfigUrl;
  QString httpHost, httpsHost, socksHost;
  int httpPort = 0, httpsPort = 0, socksPort = 0;
  bool useAuthentication = false;
  QString authUser, authPassword;
  QStringList ignoreHosts;
};

struct ProxyInputs {
  QHash<QString, QString> environment;      // only the proxy and desktop variables matter
  std::optional<QByteArray> kioslaverc;     // file content, when present
  std::optional<GnomeProxySettings> gnome;  // when the schema is available
  ProxySettings settings;
};

struct ProxyDecision {
  enum class State {
    Direct,   // allowed: explicit user choice, or no proxy configured anywhere
    Proxy,    // explicit proxies (per target scheme)
    Pac,      // a PAC that was fetched and validated (pacScript)
    Auto,     // automatic discovery requested (WPAD): not supported, so no connection
    Blocked,  // a proxy is configured or required but cannot be used
    Pending,  // a PAC is being fetched: no connection until it is decided
  };
  enum class DirectReason { None, UserChoice, NotConfigured };
  State state = State::Pending;
  DirectReason directReason = DirectReason::None;
  QString source;                  // "dalinira", "environment", "kde", "gnome", "none"
  QString reason;                  // why Blocked / Pending / Auto (no credentials)
  std::optional<ProxyServer> httpProxy, httpsProxy, allProxy;
  QStringList exceptions;
  // "Require a proxy" is on: never DIRECT, also not when a PAC answers DIRECT
  // (a PAC's DIRECT is accepted only while direct connections are permitted).
  bool requireProxy = false;
  QUrl pacUrl;
  QString pacScript;
  quint64 generation = 0;
  bool allowsConnections() const { return state == State::Direct || state == State::Proxy || state == State::Pac; }
  QString describe() const;        // redacted, for logs and messages
};

// The decision for the given inputs. A PAC configuration yields Pending with
// pacUrl set: ProxyPolicy (below) fetches and validates it before any
// connection is made.
ProxyDecision decide(const ProxyInputs &inputs);

// A target's route under a decision.
struct ProxyRoute {
  enum class Kind { Direct, Proxies, Blocked };
  Kind kind = Kind::Blocked;
  QList<ProxyServer> proxies;      // in order; a client uses the first it supports
  bool pacAllowsDirect = false;    // a PAC listed DIRECT after its proxies (clients use only the first entry)
  QString reason;
};

bool hostMatchesExceptions(const QString &host, const QStringList &exceptions);

// PAC: FindProxyForURL with the standard helpers, in a separate sandbox
// process (dalinira-pac-sandbox: resource limits, Landlock, seccomp; never in
// the browser process). No DNS: dnsResolve() returns null and isResolvable()
// false, so a PAC never causes a local name lookup. Bounded run time; a
// time-out, crash or limit is a failed evaluation.
class PacEvaluator {
 public:
  explicit PacEvaluator(const QString &script);
  ~PacEvaluator();
  bool valid() const { return valid_; }
  QString error() const { return error_; }
  QString sandboxDescription() const;  // the restrictions the sandbox applied ("landlock seccomp")
  qint64 sandboxProcessIdForTesting() const;
  enum class UrlMode { SecurePathPrivacy, FullRequestUrl };
  // FullRequestUrl is for native per-request bridges; credentials/fragments
  // are still removed. SecurePathPrivacy (the default) shows a PAC only the
  // scheme and host of https/wss URLs.
  // The PAC's answer ("PROXY a:1; DIRECT"), or an empty string on error/timeout.
  QString evaluate(const QUrl &url, int timeoutMs = 1000, QString *error = nullptr,
                   UrlMode mode = UrlMode::SecurePathPrivacy);
 private:
  struct Engine;
  std::unique_ptr<Engine> engine_;
  bool valid_ = false;
  QString error_;
};

// Parses a PAC answer into a route. DIRECT first: Direct. Proxies first: the
// proxies (pacAllowsDirect when DIRECT follows). Nothing usable: Blocked.
ProxyRoute parsePacResult(const QString &result);

ProxyRoute routeFor(const ProxyDecision &decision, const QUrl &target, PacEvaluator *pac,
                    PacEvaluator::UrlMode mode = PacEvaluator::UrlMode::SecurePathPrivacy);

// Reads the real inputs of this process (environment, ~/.config/kioslaverc,
// GSettings) and DaliNira's setting from `preferencesFile`.
ProxyInputs systemInputs(const QString &preferencesFile);
ProxySettings loadSettings(const QString &preferencesFile);

// The process-wide policy: the current decision, its PAC (fetched and
// validated: bounded size and time, http(s) or file only, no redirects), and
// change tracking (environment fingerprint, kioslaverc and preferences file
// watchers, GSettings change notifications, a bounded refresh interval).
// Main thread only, except decisionSnapshot() and route(), which are safe from
// any thread.
class ProxyPolicy {
 public:
  static ProxyPolicy &instance();
  // BrowserProfileService names the persistent profile's preferences file.
  static void setPreferencesFile(const QString &path);
  // The current decision (refreshed when an input changed).
  ProxyDecision decision();
  ProxyDecision decisionSnapshot() const;
  // The route for a target. Pending/Auto/Blocked: Blocked.
  ProxyRoute route(const QUrl &target);
  // Calls back (main thread) once the decision is no longer Pending, or after
  // `timeoutMs` with whatever it is then.
  void whenResolved(int timeoutMs, std::function<void(const ProxyDecision &)> callback);
  // Listeners for decision changes (state, source or proxies).
  int addListener(std::function<void(const ProxyDecision &)> listener);
  void removeListener(int id);
  // Tests: inputs come from here instead of the system.
  void setInputsProviderForTesting(std::function<ProxyInputs()> provider);
  void invalidate();               // re-read inputs before the next decision
  ~ProxyPolicy();
 private:
  ProxyPolicy();
  struct Private;
  std::unique_ptr<Private> d;
};

// Applies the policy to one of DaliNira's own network managers (the Gecko
// host's proxy is configured separately).
void applyProxyPolicy(QNetworkAccessManager *manager);

// For a helper process (yt-dlp): the proxy environment (lower and upper case
// http_proxy, https_proxy, all_proxy, no_proxy) for a run that starts at
// `target`, or nullopt with `error` when the policy does not allow it now. The
// helper connects to hosts DaliNira never sees, so it gets the whole policy:
// an empty list only for a Direct decision (the caller must not pass inherited
// proxy variables either); a scheme without a proxy gets a dead one; a PAC's
// proxy for the target is used for the whole run, and a PAC answering DIRECT
// for it is refused. Credentials only ever travel in the returned environment.
std::optional<QList<QPair<QString, QString>>> proxyEnvironmentFor(const QUrl &target, QString *error);

}  // namespace dalinira::network
