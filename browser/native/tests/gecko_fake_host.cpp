// A stand-in for the DaliNira Gecko Host (browser/resources/gecko-host) for
// the adapter tests: it is launched exactly like Gecko's `firefox` from a
// test runtime directory and speaks the host side of IPC protocol 3 as
// ipc.js and tabs.js do. It runs no web content. One child process stands in
// for a content process; if it dies, every tab "crashes" as with a real
// content process crash.
//
// At start it writes <profile>/fake-host-report.json: its arguments,
// environment, core-file limit, parent-death signal, open file descriptors
// and the profile's user.js, so the tests can check what the launcher gave it.
//
// Test URLs (load_url) select behaviours: ".../dirty" pages have a
// beforeunload handler; ".../silent" is never answered; ".../stale" is
// answered twice, first for a request id nobody sent; ".../wrong-command"
// is answered as another command; ".../break-sequence" sends an event out of
// sequence; ".../exit" ends the host; ".../open-popup" opens a tab of its
// own (source "content", with its opener) at http://fake.test/popup;
// ".../bad-shortcut" reports a shortcut that is no shortcut;
// ".../shortcut-from-background" reports Ctrl+T for that tab, active or not.
//
// Keys: "set_shortcuts" as the real host; with DNG_TEST_INPUT=1, "test_key"
// is a key typed into the tab: a key of the shortcut set is reported as a
// "shortcut" event of that tab, any other key goes to the page, whose title
// then lists the keys it received ("keys:Ctrl+C,A").

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRandomGenerator>
#include <QSet>
#include <QTimer>
#include <QtEndian>

#include <csignal>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

namespace {

QString randomHex(int bytes) {
  QByteArray raw(bytes, Qt::Uninitialized);
  for (char &c : raw) c = static_cast<char>(QRandomGenerator::global()->generate());
  return QString::fromLatin1(raw.toHex());
}

struct Tab {
  QString id;
  QString url = QStringLiteral("about:blank");
  QString documentId;
  QStringList back;
  QStringList forward;
  bool dirty = false;
  bool crashed = false;
  QStringList typed;  // keys the page received
  double zoom = 1.0;
  QString findText;   // M3-B6: matches are occurrences in the URL's last segment
  int findCurrent = 0;
};

class FakeHost : public QObject {
 public:
  bool start() {
    const QString tokenFile = qEnvironmentVariable("DNG_IPC_TOKEN_FILE");
    QFile token(tokenFile);
    if (!token.open(QIODevice::ReadOnly)) return false;
    token_ = QString::fromLatin1(token.readAll().trimmed());
    token.close();
    QFile::remove(tokenFile);  // as the real host: the token is single-use
    spawnContent();
    connect(&socket_, &QLocalSocket::readyRead, this, [this] { read(); });
    connect(&socket_, &QLocalSocket::disconnected, qApp, [] { QCoreApplication::exit(0); });
    socket_.connectToServer(qEnvironmentVariable("DNG_IPC_SOCKET"));
    if (!socket_.waitForConnected(5000)) return false;
    sessionId_ = randomHex(16);
    QJsonObject hello{{"type", "hello"}, {"protocol", 1}, {"supportedProtocols", QJsonArray{1, 2, 3}},
                      {"sessionId", sessionId_}, {"token", token_}, {"pid", QCoreApplication::applicationPid()}};
    QJsonArray features;
    if (qEnvironmentVariable("DNG_FAKE_NO_CORE_FEATURES") != QLatin1String("1")) features.append(QStringLiteral("core-features-v1"));
    if (qEnvironmentVariable("DNG_FAKE_NO_CONTEXT_MENU") != QLatin1String("1")) features.append(QStringLiteral("context-menu-v1"));
    if (qEnvironmentVariable("DNG_FAKE_NO_LOGIN_FILL") != QLatin1String("1")) features.append(QStringLiteral("login-fill-v1"));
    if (qEnvironmentVariable("DNG_TEST_INPUT") == QLatin1String("1")) {
      features.append(QStringLiteral("network-filter-v1"));
      features.append(QStringLiteral("web-app-navigation-v1"));
      features.append(QStringLiteral("web-app-v1"));
      features.append(QStringLiteral("web-app-identity-v1"));
    }
    if (!features.isEmpty()) hello.insert(QStringLiteral("features"), features);
    writeFrame(hello);
    return true;
  }

 private:
  void spawnContent() {
    content_ = new QProcess(this);
    content_->setProgram(QCoreApplication::applicationFilePath());
    content_->setArguments({QStringLiteral("--fake-content")});
    content_->setChildProcessModifier([] { ::prctl(PR_SET_PDEATHSIG, SIGKILL); });
    QProcess *process = content_;
    connect(process, &QProcess::finished, this, [this, process] {
      if (process != content_) return;
      // The content process died: every tab it hosted lost its document.
      for (Tab &tab : tabs_) {
        tab.crashed = true;
        send({{"type", "content-crashed"}, {"tabId", tab.id}, {"isTopFrame", true}});
        send({{"type", "session-state-lost"}, {"tabId", tab.id}, {"stateLost", true}, {"scope", "document"},
              {"reason", "content-process-crashed"}});
      }
      spawnContent();
    });
    content_->start();
    content_->waitForStarted(5000);
  }

  qint64 contentPid() const { return content_ ? content_->processId() : 0; }

  void writeFrame(const QJsonObject &message) {
    const QByteArray payload = QJsonDocument(message).toJson(QJsonDocument::Compact);
    QByteArray frame(4, Qt::Uninitialized);
    qToBigEndian<quint32>(static_cast<quint32>(payload.size()), frame.data());
    socket_.write(frame + payload);
    socket_.flush();
  }

  void send(QJsonObject message, qint64 sequence = 0) {
    message.insert(QStringLiteral("sessionId"), sessionId_);
    message.insert(QStringLiteral("sequence"), sequence ? sequence : ++sequence_);
    writeFrame(message);
  }

  void sendState(const Tab &tab) {
    const QString title = tab.typed.isEmpty() ? tab.url.section('/', -1) : QStringLiteral("keys:") + tab.typed.join(',');
    send({{"type", "state"}, {"tabId", tab.id}, {"url", tab.url}, {"title", title},
          {"loading", false}, {"canGoBack", !tab.back.isEmpty()}, {"canGoForward", !tab.forward.isEmpty()},
          {"documentURI", tab.url}, {"contentPid", tab.crashed ? QJsonValue() : QJsonValue(contentPid())},
          {"remoteType", "webIsolated=http://fake.test"}, {"mediaPlaying", false}, {"mediaAudible", false},
          {"progress", 1}, {"documentId", tab.documentId}, {"hasBeforeUnload", tab.dirty}, {"crashed", tab.crashed}});
  }

  void navigate(Tab &tab, const QString &url) {
    tab.url = url;
    tab.documentId = randomHex(8);
    tab.dirty = url.contains(QLatin1String("/dirty"));
    tab.typed.clear();
    send({{"type", "progress"}, {"tabId", tab.id}, {"phase", "start"}, {"value", 0}});
    sendState(tab);
    bool reopenedFailure = false;
    if (url == QLatin1String("https://prompt.fake.test/app/reopen-fails")) {
      for (const auto &other : std::as_const(tabs_))
        if (other.id != tab.id && other.url == url) reopenedFailure = true;
    }
    send({{"type", "progress"}, {"tabId", tab.id}, {"phase", "stop"}, {"value", 1},
          {"status", reopenedFailure ? "0x80004005" : "0x0"}, {"ok", !reopenedFailure}});
    if (qEnvironmentVariable("DNG_TEST_INPUT") == QLatin1String("1") &&
        url.startsWith(QLatin1String("https://prompt.fake.test/app/"))) {
      send({{"type", "web-app"}, {"tabId", tab.id}, {"documentId", tab.documentId},
            {"installable", true}, {"name", "Close"}, {"startUrl", "https://prompt.fake.test/app/start"},
            {"scope", "https://prompt.fake.test/app/"}, {"iconUrl", "https://prompt.fake.test/icon.png"},
            {"themeColor", ""}, {"manifestId", "https://prompt.fake.test/app-id"}});
    }
  }

  Tab &createTab(const QString &url, const QString &source, const QString &requestId, const QString &opener = {}) {
    Tab tab;
    tab.id = QStringLiteral("tab-") + randomHex(16);
    tab.documentId = randomHex(8);
    order_.append(tab.id);
    tabs_.insert(tab.id, tab);
    QJsonObject created{{"type", "tab-created"}, {"tabId", tab.id}, {"url", tab.url}, {"title", ""},
                        {"loading", false}, {"active", false}, {"source", source}};
    if (!requestId.isEmpty()) created.insert(QStringLiteral("requestId"), requestId);
    if (!opener.isEmpty()) created.insert(QStringLiteral("openerTabId"), opener);
    send(created);
    Tab &stored = tabs_[tab.id];
    if (!url.isEmpty()) navigate(stored, url);
    else sendState(stored);
    return stored;
  }

  void activate(const QString &id) {
    active_ = id;
    send({{"type", "active-tab-changed"}, {"tabId", id}});
    sendState(tabs_[id]);
  }

  void ack(const QJsonObject &command, const QString &tabId = {}) {
    QJsonObject reply{{"type", "ack"}, {"command", command.value("type")}, {"requestId", command.value("requestId")}};
    if (!tabId.isEmpty()) reply.insert(QStringLiteral("tabId"), tabId);
    if (command.value("type") == QLatin1String("close_tab")) reply.insert("documentId", command.value("documentId"));
    if (command.value("type") == QLatin1String("shutdown")) reply.insert("documents", command.value("documents"));
    send(reply);
  }

  void error(const QJsonObject &command, const QString &code) {
    QJsonObject reply{{"type", "error"}, {"command", command.value("type")}, {"requestId", command.value("requestId")},
                      {"code", code}};
    if (command.contains(QStringLiteral("tabId"))) reply.insert(QStringLiteral("tabId"), command.value("tabId"));
    if (command.value("type") == QLatin1String("close_tab") && tabs_.contains(command.value("tabId").toString()))
      reply.insert("documentId", tabs_.value(command.value("tabId").toString()).documentId);
    if (command.value("type") == QLatin1String("shutdown")) {
      QJsonObject documents;
      for (const Tab &tab : std::as_const(tabs_)) documents.insert(tab.id, tab.documentId);
      reply.insert("documents", documents);
    }
    send(reply);
  }

  void read() {
    buffer_ += socket_.readAll();
    while (buffer_.size() >= 4) {
      const quint32 length = qFromBigEndian<quint32>(buffer_.constData());
      if (buffer_.size() < 4 + qsizetype(length)) return;
      const QJsonObject message = QJsonDocument::fromJson(buffer_.mid(4, length)).object();
      buffer_.remove(0, 4 + length);
      handle(message);
    }
  }

  void handle(const QJsonObject &message) {
    const QString type = message.value(QStringLiteral("type")).toString();
    if (!welcomed_) {
      // Only the welcome of the embedder this host authenticated to.
      if (type != QLatin1String("welcome") || message.value(QStringLiteral("protocol")).toInt() != 3 ||
          message.value(QStringLiteral("sessionId")).toString() != sessionId_) {
        QCoreApplication::exit(4);
        return;
      }
      welcomed_ = true;
      const QString tag = message.value(QStringLiteral("windowTag")).toString();
      Tab &first = createTab({}, QStringLiteral("startup"), {});
      activate(first.id);
      send({{"type", "window-tagged"}, {"tag", tag}});
      return;
    }
    const qint64 commandSequence = message.value(QStringLiteral("commandSequence")).toInteger();
    if (message.value(QStringLiteral("sessionId")).toString() != sessionId_ || commandSequence <= commandSequence_ ||
        message.value(QStringLiteral("protocol")).toInt() != 3) {
      QCoreApplication::exit(5);  // the real host ends a session it cannot trust
      return;
    }
    commandSequence_ = commandSequence;
    const QString tabId = message.value(QStringLiteral("tabId")).toString();
    if (message.contains(QStringLiteral("tabId")) && !tabs_.contains(tabId)) {
      error(message, QStringLiteral("unknown-tab"));
      return;
    }
    if (type == QLatin1String("create_tab")) {
      if (message.value("url") == QLatin1String("http://fake.test/dirty-late-creation")) {
        QTimer::singleShot(50, this, [this, message] {
          Tab &tab = createTab(message.value("url").toString(), QStringLiteral("embedder"), message.value("requestId").toString());
          ack(message, tab.id);
        });
        return;
      }
      Tab &tab = createTab(message.value(QStringLiteral("url")).toString(), QStringLiteral("embedder"),
                           message.value(QStringLiteral("requestId")).toString());
      ack(message, tab.id);
      if (message.value(QStringLiteral("activate")).toBool(true)) activate(tab.id);
    } else if (type == QLatin1String("activate_tab")) {
      ack(message, tabId);
      activate(tabId);
    } else if (type == QLatin1String("web_app_icon")) {
      const auto tab = tabs_.value(tabId);
      const bool iconAvailable = tab.url.startsWith(QLatin1String("https://prompt.fake.test/app/")) &&
          !tab.url.endsWith(QLatin1String("/failure")) && tab.documentId == message.value("documentId").toString();
      QTimer::singleShot(250, this, [this, message, tabId, iconAvailable] {
        if (!iconAvailable) return error(message, QStringLiteral("icon-unavailable"));
        // A local, one-pixel PNG with an intentionally delayed reply.
        send({{"type", "ack"}, {"command", message.value("type")}, {"requestId", message.value("requestId")},
              {"tabId", tabId}, {"data", QJsonObject{{"documentId", message.value("documentId")},
              {"png", "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAIAAACQd1PeAAAADElEQVR4nGP4z8AAAAMBAQDJ/pLvAAAAAElFTkSuQmCC"}}}});
      });
    } else if (type == QLatin1String("load_url")) {
      Tab &tab = tabs_[tabId];
      const QString url = message.value(QStringLiteral("url")).toString();
      if (tab.dirty) return error(message, QStringLiteral("beforeunload-navigation-blocked"));
      if (url.endsWith(QLatin1String("/silent"))) return;
      if (url.endsWith(QLatin1String("/exit"))) {
        ack(message, tabId);
        QCoreApplication::exit(0);
        return;
      }
      if (url.endsWith(QLatin1String("/break-sequence"))) {
        send({{"type", "focus"}, {"reason", "test"}, {"active", true}}, sequence_ + 5);
        return;
      }
      if (url.endsWith(QLatin1String("/wrong-command"))) {
        QJsonObject wrong = message;
        wrong.insert(QStringLiteral("type"), QStringLiteral("reload"));
        return ack(wrong, tabId);
      }
      if (url.endsWith(QLatin1String("/stale"))) {
        send({{"type", "ack"}, {"command", "load_url"}, {"requestId", "g999_stale_1"}, {"tabId", tabId}});
      }
      tab.forward.clear();
      tab.back.append(tab.url);
      ack(message, tabId);
      navigate(tab, url);
      if (url.endsWith(QLatin1String("/shortcut-from-background"))) {
        send({{"type", "shortcut"}, {"tabId", tabId}, {"shortcut", "Ctrl+T"}, {"repeat", false}});
        return;
      }
      if (url.endsWith(QLatin1String("/bad-shortcut"))) {
        send({{"type", "shortcut"}, {"tabId", tabId}, {"shortcut", "Ctrl+Alt+Q"}, {"repeat", false}});
        return;
      }
      if (url.endsWith(QLatin1String("/open-popup"))) {
        const QString popup = createTab(QStringLiteral("http://fake.test/popup"), QStringLiteral("content"), {}, tabId).id;
        activate(popup);
      }
    } else if (type == QLatin1String("back") || type == QLatin1String("forward")) {
      Tab &tab = tabs_[tabId];
      QStringList &from = type == QLatin1String("back") ? tab.back : tab.forward;
      QStringList &to = type == QLatin1String("back") ? tab.forward : tab.back;
      if (tab.dirty) return error(message, QStringLiteral("beforeunload-navigation-blocked"));
      if (from.isEmpty()) return error(message, QStringLiteral("no-history"));
      to.append(tab.url);
      ack(message, tabId);
      navigate(tab, from.takeLast());
    } else if (type == QLatin1String("test_history_entry") && qEnvironmentVariable("DNG_TEST_INPUT") == QLatin1String("1")) {
      // A frame's own history entry: the history grows, the URL stays.
      Tab &tab = tabs_[tabId];
      tab.back.append(tab.url);
      tab.forward.clear();
      ack(message, tabId);
      sendState(tab);
    } else if (type == QLatin1String("reload") || type == QLatin1String("stop")) {
      if (tabs_[tabId].crashed) return error(message, QStringLiteral("recovery-required"));
      ack(message, tabId);
      sendState(tabs_[tabId]);
    } else if (type == QLatin1String("recover_tab")) {
      Tab &tab = tabs_[tabId];
      if (!tab.crashed) return error(message, QStringLiteral("not-crashed"));
      tab.crashed = false;
      tab.back.clear();
      tab.forward.clear();
      tab.documentId = randomHex(8);
      tab.dirty = false;
      ack(message, tabId);
      send({{"type", "recovered"}, {"tabId", tabId}, {"url", tab.url}, {"contentPid", contentPid()}});
      sendState(tab);
    } else if (type == QLatin1String("list_tabs")) {
      QJsonArray tabs;
      for (const QString &id : std::as_const(order_))
        tabs.append(QJsonObject{{"tabId", id}, {"url", tabs_[id].url}, {"title", ""}, {"loading", false},
                                {"active", id == active_}});
      send({{"type", "tabs-list"}, {"tabs", tabs}, {"activeTabId", active_}, {"requestId", message.value("requestId")}});
    } else if (type == QLatin1String("close_tab")) {
      Tab &tab = tabs_[tabId];
      if (message.value("documentId").toString().isEmpty() || message.value("documentId").toString() != tab.documentId)
        return error(message, QStringLiteral("stale-document"));
      if (tab.url.contains("close-") && !closeFaults_.contains(tabId)) {
        closeFaults_.insert(tabId);
        if (tab.url.contains("close-timeout") || tab.url.contains("close-cancel")) return;
        if (tab.url.contains("close-unload-refused")) return error(message, QStringLiteral("unload-refused"));
        if (tab.url.contains("close-error")) return error(message, QStringLiteral("command-failed"));
        if (tab.url.contains("close-ipc-failure")) return error(message, QStringLiteral("send-failed"));
        QJsonObject reply{{"type", "ack"}, {"command", "close_tab"}, {"requestId", message.value("requestId")},
                          {"tabId", tabId}, {"documentId", tab.documentId}};
        if (tab.url.contains("close-missing-tab")) reply.remove("tabId");
        if (tab.url.contains("close-missing-document")) reply.remove("documentId");
        if (tab.url.contains("close-wrong-command")) reply.insert("command", "reload");
        if (tab.url.contains("close-wrong-document")) reply.insert("documentId", "other-document");
        send(reply); return;
      }
      if (message.value(QStringLiteral("discard")).toBool()) {
        if (message.value(QStringLiteral("documentId")).toString() != tab.documentId)
          return error(message, QStringLiteral("stale-document"));
      } else if (tab.dirty) {
        return error(message, QStringLiteral("beforeunload-confirmation-required"));
      }
      ack(message, tabId);
      tabs_.remove(tabId);
      order_.removeAll(tabId);
      send({{"type", "tab-closed"}, {"tabId", tabId}});
      if (order_.isEmpty()) activate(createTab({}, QStringLiteral("embedder"), {}).id);
      else if (active_ == tabId) activate(order_.last());
    } else if (type == QLatin1String("set_shortcuts")) {
      const QJsonValue list = message.value(QStringLiteral("shortcuts"));
      if (!list.isArray() || list.toArray().size() > 256) return error(message, QStringLiteral("invalid-argument"));
      shortcuts_.clear();
      for (const QJsonValue &shortcut : list.toArray()) shortcuts_.insert(shortcut.toString());
      ack(message);
    } else if (type == QLatin1String("test_key") && qEnvironmentVariable("DNG_TEST_INPUT") == QLatin1String("1")) {
      // A simplified name (see keys.js for the real one): modifiers, then the
      // key upper case; no Shift with a symbol.
      Tab &tab = tabs_[tabId];
      if (tabId != active_) return error(message, QStringLiteral("invalid-argument"));
      const QStringList modifiers = message.value(QStringLiteral("modifiers")).toVariant().toStringList();
      QString key = message.value(QStringLiteral("key")).toString();
      if (key.size() == 1) key = key.toUpper();
      const bool symbol = key.size() == 1 && !key.front().isLetterOrNumber();
      const QString name = QString(modifiers.contains(QLatin1String("Control")) ? "Ctrl+" : "") +
                           (modifiers.contains(QLatin1String("Alt")) ? "Alt+" : "") +
                           (modifiers.contains(QLatin1String("Shift")) && !symbol ? "Shift+" : "") + key;
      if (shortcuts_.contains(name)) {
        send({{"type", "shortcut"}, {"tabId", tabId}, {"shortcut", name}, {"repeat", false}});
      } else {
        tab.typed.append(name);
        sendState(tab);
      }
      ack(message, tabId);
    } else if (type == QLatin1String("set_zoom")) {
      const QJsonValue zoom = message.value(QStringLiteral("zoom"));
      if (!zoom.isDouble() || zoom.toDouble() < 0.3 || zoom.toDouble() > 5) return error(message, QStringLiteral("invalid-argument"));
      tabs_[tabId].zoom = zoom.toDouble();
      send({{"type", "ack"}, {"command", "set_zoom"}, {"requestId", message.value("requestId")}, {"tabId", tabId},
            {"zoom", tabs_[tabId].zoom}});
    } else if (type == QLatin1String("find")) {
      Tab &tab = tabs_[tabId];
      const QString text = message.value(QStringLiteral("text")).toString();
      const qint64 findSequence = message.value(QStringLiteral("findSequence")).toInteger();
      if (text.isEmpty() || findSequence < 1) return error(message, QStringLiteral("invalid-argument"));
      const int total = tab.url.section('/', -1).count(text, Qt::CaseInsensitive);
      if (!message.value(QStringLiteral("again")).toBool() || text != tab.findText) tab.findCurrent = total ? 1 : 0;
      else if (total) tab.findCurrent = message.value(QStringLiteral("backwards")).toBool()
                                            ? (tab.findCurrent + total - 2) % total + 1 : tab.findCurrent % total + 1;
      tab.findText = text;
      ack(message, tabId);
      send({{"type", "find-result"}, {"tabId", tabId}, {"documentId", tab.documentId}, {"findSequence", findSequence},
            {"current", tab.findCurrent}, {"total", total}, {"found", total > 0}});
    } else if (type == QLatin1String("find_clear")) {
      tabs_[tabId].findText.clear();
      ack(message, tabId);
    } else if (type == QLatin1String("network_response") &&
               qEnvironmentVariable("DNG_TEST_INPUT") == QLatin1String("1")) {
      if (message.value("networkId").toString().endsWith(QLatin1Char('f')))
        return error(message, QStringLiteral("stale-document"));
      ack(message, tabId);
    } else if (type == QLatin1String("permission_response")) {
      // Requests come from the test (GeckoSessionTestAccess::receive); every
      // well-formed answer is acknowledged with what it decided.
      const QString permissionId = message.value(QStringLiteral("permissionId")).toString();
      if (permissionId.size() != 32 || !message.value(QStringLiteral("grant")).isBool() ||
          !message.value(QStringLiteral("remember")).isBool())
        return error(message, QStringLiteral("invalid-argument"));
      send({{"type", "ack"}, {"command", "permission_response"}, {"requestId", message.value("requestId")},
            {"tabId", tabId}, {"granted", message.value(QStringLiteral("grant")).toBool()},
            {"remembered", message.value(QStringLiteral("remember")).toBool()}});
    } else if (type == QLatin1String("test_context_menu") && qEnvironmentVariable("DNG_TEST_INPUT") == QLatin1String("1")) {
      // Tests only: the host's right-click report for this tab, any field
      // replaced or added (another tab, a stale document, a bad payload).
      QJsonObject report{{"type", "context-menu"}, {"tabId", tabId}, {"documentId", tabs_.value(tabId).documentId},
                         {"kind", "page"}, {"linkUrl", ""}, {"linkText", ""}, {"selectionText", ""}, {"x", 10}, {"y", 10}};
      const QJsonObject fields = message.value(QStringLiteral("event")).toObject();
      for (auto it = fields.begin(); it != fields.end(); ++it) report.insert(it.key(), it.value());
      ack(message, tabId);
      send(report);
    } else if (type == QLatin1String("fill_login")) {
      if (qEnvironmentVariable("DNG_FAKE_NO_LOGIN_FILL") == QLatin1String("1"))
        return error(message, QStringLiteral("unknown-command"));
      static const QSet<QString> allowed{QStringLiteral("type"), QStringLiteral("protocol"), QStringLiteral("requestId"),
                                         QStringLiteral("sessionId"), QStringLiteral("commandSequence"), QStringLiteral("tabId"),
                                         QStringLiteral("documentId"), QStringLiteral("origin"), QStringLiteral("username"),
                                         QStringLiteral("password")};
      if (message.size() != allowed.size()) return error(message, QStringLiteral("invalid-argument"));
      for (auto it = message.begin(); it != message.end(); ++it)
        if (!allowed.contains(it.key())) return error(message, QStringLiteral("invalid-argument"));
      Tab &tab = tabs_[tabId];
      if (tab.crashed) return error(message, QStringLiteral("recovery-required"));
      const QString docId = message.value(QStringLiteral("documentId")).toString();
      const QString origin = message.value(QStringLiteral("origin")).toString();
      const QString username = message.value(QStringLiteral("username")).toString();
      const QString password = message.value(QStringLiteral("password")).toString();
      const QUrl originUrl(origin, QUrl::StrictMode);
      const bool validOrigin = !origin.isEmpty() && originUrl.isValid() && originUrl.scheme() == QLatin1String("https") &&
          !originUrl.host().isEmpty() && originUrl.userInfo().isEmpty() &&
          (originUrl.path().isEmpty() || originUrl.path() == QLatin1String("/")) &&
          !originUrl.hasQuery() && !originUrl.hasFragment();
      if (docId.isEmpty() || !validOrigin || username.isEmpty() || username.size() > 1024 ||
          password.isEmpty() || password.size() > 4096)
        return error(message, QStringLiteral("invalid-argument"));
      if (tabId != active_ || docId != tab.documentId || !tab.url.startsWith(origin + QLatin1Char('/')))
        return error(message, QStringLiteral("stale-document"));
      if (tab.url.endsWith(QLatin1String("/no-login-form")))
        return error(message, QStringLiteral("login-form-not-found"));
      tab.typed = QStringList{QStringLiteral("filled:") + origin};
      sendState(tab);
      send({{"type", "ack"}, {"command", "fill_login"}, {"requestId", message.value("requestId")},
            {"tabId", tabId}, {"data", QJsonObject{{"documentId", tab.documentId}, {"filled", true}}}});
    } else if (type == QLatin1String("cancel_request")) {
      send({{"type", "ack"}, {"command", "cancel_request"}, {"requestId", message.value("requestId")}, {"cancelled", false}});
    } else if (type == QLatin1String("shutdown")) {
      if (message.value(QStringLiteral("discard")).toBool()) {
        const QJsonObject documents = message.value(QStringLiteral("documents")).toObject();
        for (const Tab &tab : std::as_const(tabs_)) {
          if (documents.value(tab.id).toString() != tab.documentId) return error(message, QStringLiteral("stale-document"));
        }
      } else {
        for (const Tab &tab : std::as_const(tabs_)) {
          if (tab.dirty) return error(message, QStringLiteral("beforeunload-confirmation-required"));
        }
      }
      ack(message);
      // Tests (M3-B8 v12): a host that exits abnormally after acknowledging
      // the guarded shutdown, as a real host crashing while it exits.
      bool abnormal = false;
      for (const Tab &tab : std::as_const(tabs_))
        if (QUrl(tab.url).path() == QLatin1String("/exit-abnormally-after-shutdown")) abnormal = true;
      QCoreApplication::exit(abnormal ? 3 : 0);
    } else {
      error(message, QStringLiteral("unknown-command"));
    }
  }

  QLocalSocket socket_;
  QPointer<QProcess> content_;
  QByteArray buffer_;
  QString token_;
  QString sessionId_;
  QString active_;
  QHash<QString, Tab> tabs_;
  QStringList order_;
  QSet<QString> shortcuts_;
  QSet<QString> closeFaults_;
  qint64 sequence_ = 0;
  qint64 commandSequence_ = 0;
  bool welcomed_ = false;
};

void writeReport(const QStringList &arguments) {
  const int profileIndex = arguments.indexOf(QStringLiteral("-profile"));
  if (profileIndex < 0 || profileIndex + 1 >= arguments.size()) return;
  const QString profile = arguments.at(profileIndex + 1);
  rlimit core{};
  ::getrlimit(RLIMIT_CORE, &core);
  int deathSignal = 0;
  ::prctl(PR_GET_PDEATHSIG, &deathSignal);
  QJsonObject environment;
  for (const QString &entry : QProcessEnvironment::systemEnvironment().toStringList())
    environment.insert(entry.section('=', 0, 0), entry.section('=', 1));
  QJsonArray descriptors;
  for (const QString &fd : QDir(QStringLiteral("/proc/self/fd")).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
    descriptors.append(QFile::symLinkTarget(QStringLiteral("/proc/self/fd/") + fd));
  QFile userJs(profile + QStringLiteral("/user.js"));
  const QByteArray userJsText = userJs.open(QIODevice::ReadOnly) ? userJs.readAll() : QByteArray();
  const QJsonObject report{{"arguments", QJsonArray::fromStringList(arguments)},
                           {"environment", environment},
                           {"workingDirectory", QDir::currentPath()},
                           {"coreSoft", qint64(core.rlim_cur)},
                           {"coreHard", qint64(core.rlim_max)},
                           {"deathSignal", deathSignal},
                           {"descriptors", descriptors},
                           {"userJs", QString::fromUtf8(userJsText)}};
  QFile out(profile + QStringLiteral("/fake-host-report.json"));
  if (out.open(QIODevice::WriteOnly)) out.write(QJsonDocument(report).toJson());
}

}  // namespace

int main(int argc, char *argv[]) {
  if (argc == 2 && qstrcmp(argv[1], "--fake-content") == 0) {
    for (;;) ::pause();  // a content process that only dies with its host
  }
  // Before QCoreApplication opens descriptors of its own.
  QStringList arguments;
  for (int i = 1; i < argc; ++i) arguments.append(QString::fromLocal8Bit(argv[i]));
  writeReport(arguments);
  QCoreApplication app(argc, argv);
  FakeHost host;
  if (!host.start()) return 3;
  return app.exec();
}
