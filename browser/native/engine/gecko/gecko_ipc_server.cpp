#include "engine/gecko/gecko_ipc_server.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QLoggingCategory>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QTimer>
#include <QUrl>
#include <QtEndian>

#include <algorithm>

#include <QScopeGuard>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

Q_LOGGING_CATEGORY(lcGeckoIpc, "dalinira.gecko.ipc")

namespace dalinira::engine {

namespace {

QByteArray randomHex(int bytes) {
  QByteArray raw(bytes, Qt::Uninitialized);
  QRandomGenerator::system()->generate(reinterpret_cast<quint32 *>(raw.data()),
                                       reinterpret_cast<quint32 *>(raw.data() + bytes));
  return raw.toHex();
}

bool constantTimeEquals(const QByteArray &a, const QByteArray &b) {
  if (a.size() != b.size()) return false;
  unsigned char diff = 0;
  for (qsizetype i = 0; i < a.size(); ++i) diff |= static_cast<unsigned char>(a[i] ^ b[i]);
  return diff == 0;
}

// Messages the host may send after authentication.
const QSet<QString> &hostMessageTypes() {
  static const QSet<QString> types = {
      QStringLiteral("internal-action"), QStringLiteral("window-tagged"), QStringLiteral("window-closed"), QStringLiteral("tab-moved"), QStringLiteral("state"), QStringLiteral("progress"),
      QStringLiteral("load-error"), QStringLiteral("geometry"), QStringLiteral("focus"), QStringLiteral("content-painted"),
      QStringLiteral("ack"), QStringLiteral("error"), QStringLiteral("content-crashed"),
      QStringLiteral("recovered"), QStringLiteral("tab-created"), QStringLiteral("tab-closed"),
      QStringLiteral("active-tab-changed"), QStringLiteral("tabs-list"),
      QStringLiteral("session-state-lost"), QStringLiteral("view-close-requested"), QStringLiteral("shortcut"),
      QStringLiteral("network-request"), QStringLiteral("worker-network-request"),
      QStringLiteral("favicon"), QStringLiteral("find-result"), QStringLiteral("download-request"),
      QStringLiteral("download-blocked"), QStringLiteral("permission-request"), QStringLiteral("permission-cancelled"),
      QStringLiteral("context-menu"), QStringLiteral("fullscreen"), QStringLiteral("web-app"),
      QStringLiteral("login-form-detected"), QStringLiteral("login-submitted"), QStringLiteral("login-field-focus"),
      QStringLiteral("extension-action"), QStringLiteral("extension-state"), QStringLiteral("extension-update"),
      QStringLiteral("extensions-list"), QStringLiteral("tracker-blocked"),
  };
  return types;
}

const QSet<QString> &namedShortcutKeys() {
  static const QSet<QString> keys = {
      QStringLiteral("Tab"), QStringLiteral("Enter"), QStringLiteral("Escape"), QStringLiteral("Backspace"),
      QStringLiteral("Delete"), QStringLiteral("Insert"), QStringLiteral("Home"), QStringLiteral("End"),
      QStringLiteral("PageUp"), QStringLiteral("PageDown"), QStringLiteral("ArrowLeft"), QStringLiteral("ArrowRight"),
      QStringLiteral("ArrowUp"), QStringLiteral("ArrowDown"), QStringLiteral("Space"),
  };
  return keys;
}

// As KeyboardShortcutService's reserved keys: they stay with the page.
const QSet<QString> &reservedShortcuts() {
  static const QSet<QString> reserved = [] {
    QSet<QString> set;
    for (const char *key : {"A", "C", "V", "X", "Y", "Z", "Insert", "Backspace", "Delete", "ArrowLeft", "ArrowRight",
                            "ArrowUp", "ArrowDown", "Home", "End"})
      set.insert(QStringLiteral("Ctrl+") + QLatin1String(key));
    for (const char *key : {"Z", "V", "ArrowLeft", "ArrowRight", "ArrowUp", "ArrowDown", "Home", "End"})
      set.insert(QStringLiteral("Ctrl+Shift+") + QLatin1String(key));
    for (const char *shortcut : {"Shift+F10", "Alt+F4", "Alt+Tab", "Alt+Shift+Tab"}) set.insert(QLatin1String(shortcut));
    return set;
  }();
  return reserved;
}

}  // namespace

bool isGeckoWebUrlShape(const QString &spec) {
  if (spec.isEmpty() || spec.size() > 8192) return false;
  for (const QChar c : spec)
    if (c.unicode() <= 0x20 || c.unicode() == 0x7f) return false;  // Gecko escapes spaces
  return spec.startsWith(QLatin1String("https://")) || spec.startsWith(QLatin1String("http://"));
}

bool isGeckoPageWebUrl(const QString &spec) {
  if (!isGeckoWebUrlShape(spec)) return false;
  const QUrl url(spec, QUrl::TolerantMode);
  return url.isValid() && (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http")) &&
         !url.host().isEmpty() && url.userInfo().isEmpty();
}

bool GeckoIpcServer::isCoreEvent(const QString &type) {
  static const QSet<QString> types = {
      QStringLiteral("favicon"), QStringLiteral("find-result"), QStringLiteral("download-request"),
      QStringLiteral("download-blocked"), QStringLiteral("permission-request"), QStringLiteral("permission-cancelled")};
  return types.contains(type);
}

bool GeckoIpcServer::isValidCoreEvent(const QString &type, const QJsonObject &msg) {
  static const QRegularExpression permissionId(QStringLiteral("^[0-9a-f]{32}$"));
  static const QHash<QString, QSet<QString>> schemas = {
      {QStringLiteral("favicon"), {QStringLiteral("documentId"), QStringLiteral("png")}},
      {QStringLiteral("find-result"), {QStringLiteral("documentId"), QStringLiteral("findSequence"), QStringLiteral("current"), QStringLiteral("total"), QStringLiteral("found")}},
      {QStringLiteral("download-request"), {QStringLiteral("documentId"), QStringLiteral("url"), QStringLiteral("referrer"), QStringLiteral("suggestedName"), QStringLiteral("mimeType"), QStringLiteral("totalBytes"), QStringLiteral("userAgent"), QStringLiteral("cookies"), QStringLiteral("private")}},
      {QStringLiteral("download-blocked"), {QStringLiteral("reason")}},
      {QStringLiteral("permission-request"), {QStringLiteral("documentId"), QStringLiteral("permissionId"), QStringLiteral("kind"), QStringLiteral("origin")}},
      {QStringLiteral("permission-cancelled"), {QStringLiteral("permissionId")}}};
  if (!schemas.contains(type)) return false;
  QSet<QString> allowed = schemas.value(type);
  allowed.unite({QStringLiteral("type"), QStringLiteral("tabId"), QStringLiteral("sessionId"), QStringLiteral("sequence")});
  for (auto it = msg.begin(); it != msg.end(); ++it) if (!allowed.contains(it.key())) return false;
  const auto text = [&](const char *key, int maxLength, bool allowEmpty = false) {
    const QJsonValue value = msg.value(QLatin1String(key));
    return value.isString() && value.toString().size() <= maxLength && (allowEmpty || !value.toString().isEmpty());
  };
  const auto integer = [&](const char *key, double min, double max) {
    const QJsonValue value = msg.value(QLatin1String(key));
    return value.isDouble() && value.toDouble() >= min && value.toDouble() <= max &&
           value.toDouble() == static_cast<double>(value.toInteger(-2));
  };
  // Page-chosen syntax is judged where the URL is used, never here.
  const auto webUrl = [](const QString &spec) { return isGeckoWebUrlShape(spec); };
  const bool document = text("documentId", 64);
  if (type == QLatin1String("favicon")) {
    if (!document || !text("png", 22000)) return false;
    const auto decoded = QByteArray::fromBase64Encoding(msg.value(QStringLiteral("png")).toString().toLatin1(),
                                                        QByteArray::AbortOnBase64DecodingErrors);
    return decoded && decoded.decoded.size() >= 8 && decoded.decoded.size() <= 16384 &&
           decoded.decoded.startsWith(QByteArrayLiteral("\x89PNG\r\n\x1a\n"));
  }
  if (type == QLatin1String("find-result")) {
    return document && integer("findSequence", 1, 9007199254740991.0) && integer("total", 0, 1000000) &&
           integer("current", 0, msg.value(QStringLiteral("total")).toDouble()) &&
           msg.value(QStringLiteral("found")).isBool();
  }
  if (type == QLatin1String("download-request")) {
    if (!text("documentId", 64, true) || !text("url", 8192) || !webUrl(msg.value(QStringLiteral("url")).toString()) ||
        !text("referrer", 8192, true) || !text("suggestedName", 255, true) || !text("mimeType", 255, true) ||
        !integer("totalBytes", -1, 9007199254740991.0) || !text("userAgent", 512, true) ||
        !msg.value(QStringLiteral("cookies")).isArray() ||
        (msg.contains(QStringLiteral("private")) && !msg.value(QStringLiteral("private")).isBool()))
      return false;
    const QString referrer = msg.value(QStringLiteral("referrer")).toString();
    if (!referrer.isEmpty() && !webUrl(referrer)) return false;
    const QJsonArray cookies = msg.value(QStringLiteral("cookies")).toArray();
    if (cookies.size() > 64) return false;
    for (const QJsonValue &value : cookies) {
      const QJsonObject cookie = value.toObject();
      const auto field = [&](const char *key, int maxLength, bool allowEmpty) {
        const QJsonValue v = cookie.value(QLatin1String(key));
        return v.isString() && v.toString().size() <= maxLength && (allowEmpty || !v.toString().isEmpty());
      };
      if (!value.isObject() || cookie.size() != 6 || !field("name", 4096, false) || !field("value", 4096, true) ||
          !field("domain", 255, false) || !field("path", 1024, false) || !cookie.value(QStringLiteral("secure")).isBool() ||
          !cookie.value(QStringLiteral("httpOnly")).isBool())
        return false;
    }
    return true;
  }
  if (type == QLatin1String("download-blocked")) {
    return msg.value(QStringLiteral("reason")).toString() == QLatin1String("unsupported-scheme");
  }
  if (type == QLatin1String("permission-request")) {
    const QString kind = msg.value(QStringLiteral("kind")).toString();
    // An origin whose host Qt cannot parse is denied by the session.
    const QString spec = msg.value(QStringLiteral("origin")).toString();
    const QUrl origin(spec, QUrl::TolerantMode);
    return document && permissionId.match(msg.value(QStringLiteral("permissionId")).toString()).hasMatch() &&
           (kind == QLatin1String("geolocation") || kind == QLatin1String("notifications")) && text("origin", 2048) &&
           webUrl(spec) && (!origin.isValid() || (!origin.host().isEmpty() && (origin.path().isEmpty() || origin.path() == QLatin1String("/")) &&
           !origin.hasQuery() && !origin.hasFragment() && origin.userInfo().isEmpty()));
  }
  if (type == QLatin1String("permission-cancelled")) {
    return permissionId.match(msg.value(QStringLiteral("permissionId")).toString()).hasMatch();
  }
  return false;
}

bool GeckoIpcServer::isValidWebAppEvent(const QJsonObject &msg, bool withIdentity) {
  static const QSet<QString> keys{QStringLiteral("type"), QStringLiteral("tabId"), QStringLiteral("sessionId"),
                                  QStringLiteral("sequence"), QStringLiteral("documentId"), QStringLiteral("installable"),
                                  QStringLiteral("name"), QStringLiteral("startUrl"), QStringLiteral("scope"),
                                  QStringLiteral("iconUrl"), QStringLiteral("themeColor")};
  const QString idKey = QStringLiteral("manifestId");
  if (msg.size() != keys.size() + (withIdentity ? 1 : 0) ||
      (withIdentity && !msg.value(idKey).isString())) return false;
  for (auto it = msg.begin(); it != msg.end(); ++it)
    if (!keys.contains(it.key()) && !(withIdentity && it.key() == idKey)) return false;
  for (const char *key : {"documentId", "name", "startUrl", "scope", "iconUrl", "themeColor"})
    if (!msg.value(QLatin1String(key)).isString()) return false;
  const QJsonValue installable = msg.value(QStringLiteral("installable"));
  const QString documentId = msg.value(QStringLiteral("documentId")).toString();
  if (!installable.isBool() || documentId.isEmpty() || documentId.size() > 64) return false;
  const QString name = msg.value(QStringLiteral("name")).toString();
  const QString startUrl = msg.value(QStringLiteral("startUrl")).toString();
  const QString scope = msg.value(QStringLiteral("scope")).toString();
  const QString iconUrl = msg.value(QStringLiteral("iconUrl")).toString();
  const QString themeColor = msg.value(QStringLiteral("themeColor")).toString();
  const QString manifestId = msg.value(idKey).toString();
  if (!installable.toBool())
    return name.isEmpty() && startUrl.isEmpty() && scope.isEmpty() && iconUrl.isEmpty() &&
        themeColor.isEmpty() && manifestId.isEmpty();
  const auto secure = [](const QString &spec) {
    if (spec.isEmpty() || spec.size() > 2048) return false;
    const QUrl url(spec, QUrl::StrictMode);
    const QString scheme = url.scheme();
    const QString host = url.host();
    const bool local = host == QLatin1String("localhost") || host == QLatin1String("127.0.0.1") ||
                       host == QLatin1String("::1");
    return url.isValid() && !host.isEmpty() && url.userInfo().isEmpty() &&
           (scheme == QLatin1String("https") || (scheme == QLatin1String("http") && local));
  };
  static const QRegularExpression color(QStringLiteral("^#[0-9a-f]{6}$"));
  if (name.trimmed().isEmpty() || name.size() > 128 || !secure(startUrl) || !secure(iconUrl) ||
      (!themeColor.isEmpty() && !color.match(themeColor).hasMatch()))
    return false;
  const QUrl start(startUrl);
  const auto optionalSameOrigin = [&](const QString &spec) {
    if (spec.isEmpty()) return true;
    const QUrl url(spec);
    return secure(spec) && url.scheme() == start.scheme() && url.host() == start.host() &&
           url.port() == start.port();
  };
  return optionalSameOrigin(scope) && optionalSameOrigin(manifestId);
}

bool GeckoIpcServer::isValidFullscreenEvent(const QJsonObject &msg) {
  static const QSet<QString> keys{QStringLiteral("type"), QStringLiteral("tabId"), QStringLiteral("sessionId"),
                                  QStringLiteral("sequence"), QStringLiteral("fullscreen")};
  if (msg.size() != keys.size()) return false;
  for (auto it = msg.begin(); it != msg.end(); ++it) if (!keys.contains(it.key())) return false;
  return msg.value(QStringLiteral("fullscreen")).isBool();
}

bool GeckoIpcServer::isValidContextMenuEvent(const QJsonObject &msg, bool allowEditable) {
  static const QSet<QString> baseKeys{QStringLiteral("type"), QStringLiteral("tabId"), QStringLiteral("sessionId"),
                                      QStringLiteral("sequence"), QStringLiteral("documentId"), QStringLiteral("kind"),
                                      QStringLiteral("linkUrl"), QStringLiteral("linkText"), QStringLiteral("selectionText"),
                                      QStringLiteral("x"), QStringLiteral("y")};
  static const QSet<QString> editableKeys = baseKeys + QSet<QString>{QStringLiteral("menuId"), QStringLiteral("edit")};
  const bool editable = msg.value(QStringLiteral("kind")).toString() == QLatin1String("editable");
  if (editable && !allowEditable) return false;
  const QSet<QString> &keys = editable ? editableKeys : baseKeys;
  if (msg.size() != keys.size()) return false;
  for (auto it = msg.begin(); it != msg.end(); ++it) if (!keys.contains(it.key())) return false;
  const auto text = [&](const char *key, int maxLength) {
    const QJsonValue value = msg.value(QLatin1String(key));
    return value.isString() && value.toString().size() <= maxLength;
  };
  const auto coordinate = [&](const char *key) {
    const QJsonValue value = msg.value(QLatin1String(key));
    return value.isDouble() && value.toDouble() >= 0 && value.toDouble() <= 65535 &&
           value.toDouble() == static_cast<double>(value.toInteger(-1));
  };
  const QString kind = msg.value(QStringLiteral("kind")).toString();
  if (!text("documentId", 64) || msg.value(QStringLiteral("documentId")).toString().isEmpty() ||
      !text("linkUrl", 8192) || !text("linkText", 1024) || !text("selectionText", 4096) ||
      !coordinate("x") || !coordinate("y"))
    return false;
  const QString linkUrl = msg.value(QStringLiteral("linkUrl")).toString();
  const QString linkText = msg.value(QStringLiteral("linkText")).toString();
  const QString selection = msg.value(QStringLiteral("selectionText")).toString();
  if (editable) {
    static const QRegularExpression menuId(QStringLiteral("^[0-9a-f]{32}$"));
    static const QStringList flags{QStringLiteral("undo"), QStringLiteral("cut"), QStringLiteral("copy"),
                                   QStringLiteral("delete"), QStringLiteral("selectAll")};
    const QJsonValue id = msg.value(QStringLiteral("menuId"));
    const QJsonValue edit = msg.value(QStringLiteral("edit"));
    if (!id.isString() || !menuId.match(id.toString()).hasMatch() || !edit.isObject() ||
        !linkUrl.isEmpty() || !linkText.isEmpty() || !selection.isEmpty())
      return false;
    const QJsonObject state = edit.toObject();
    if (state.size() != flags.size()) return false;
    for (const QString &flag : flags)
      if (!state.value(flag).isBool()) return false;
    return true;
  }
  // A link Qt cannot parse becomes a page menu in the session; the host
  // never sends one without a host or with credentials.
  if (kind == QLatin1String("link")) {
    const QUrl url(linkUrl, QUrl::TolerantMode);
    return isGeckoWebUrlShape(linkUrl) && (!url.isValid() || (!url.host().isEmpty() && url.userInfo().isEmpty()));
  }
  if (!linkUrl.isEmpty() || !linkText.isEmpty()) return false;
  if (kind == QLatin1String("selection")) return !selection.trimmed().isEmpty();
  return kind == QLatin1String("page") && selection.isEmpty();
}

bool GeckoIpcServer::isValidWindowId(const QString &windowId) {
  static const QRegularExpression pattern(QStringLiteral("^win-[0-9a-f]{32}$"));
  return pattern.match(windowId).hasMatch();
}

GeckoIpcServer::WindowIdentity GeckoIpcServer::issueWindow() {
  if (!authenticated_ || !multiWindow_ || issuedWindows_ >= kMaxIssuedWindows) return {};
  const auto used = [this](const QString &tag) {
    for (const WindowRecord &record : std::as_const(windows_))
      if (record.tag == tag) return true;
    return tag == windowTag_;
  };
  WindowIdentity identity;
  do {
    identity.windowId = QStringLiteral("win-") + QString::fromLatin1(randomHex(16));
    identity.tag = QString::fromLatin1(randomHex(16));
  } while (windows_.contains(identity.windowId) || used(identity.tag));
  ++issuedWindows_;
  windows_.insert(identity.windowId, {identity.tag, WindowState::Issued, false});
  return identity;
}

GeckoIpcServer::WindowState GeckoIpcServer::windowState(const QString &windowId) const {
  return windows_.value(windowId).state;
}

bool GeckoIpcServer::isWindowTagged(const QString &windowId) const {
  const WindowRecord record = windows_.value(windowId);
  return record.state == WindowState::Open && record.tagged;
}

QString GeckoIpcServer::windowTag(const QString &windowId) const { return windows_.value(windowId).tag; }

// The window identities in a report, against what DaliNira issued and the
// host reported so far (see setMultiWindowEnabled()).
bool GeckoIpcServer::validWindowReport(const QString &type, const QJsonObject &msg) const {
  const QJsonValue windowValue = msg.value(QStringLiteral("windowId"));
  const QString windowId = windowValue.toString();
  // Open: the first window from the welcome on (its tabs are announced
  // before it is tagged), any other once the host tagged it.
  const bool open = windowValue.isString() && windowState(windowId) == WindowState::Open;
  const QString tabId = msg.value(QStringLiteral("tabId")).toString();
  if (type == QLatin1String("window-tagged")) {
    const QString tag = msg.value(QStringLiteral("tag")).toString();
    if (!multiWindow_) return msg.size() == 4 && !primaryTagged_ && tag == windowTag_;
    const auto record = windows_.constFind(windowId);
    if (msg.size() != 5 || !windowValue.isString() || record == windows_.cend() || record->tagged || record->tag != tag)
      return false;
    return record->state == (windowId == primaryWindowId_ ? WindowState::Open : WindowState::Issued);
  }
  if (type == QLatin1String("window-closed")) {
    const QString reason = msg.value(QStringLiteral("reason")).toString();
    if (!multiWindow_ || msg.size() != 5 || !open || !windows_.value(windowId).tagged ||
        (reason != QLatin1String("closed") && reason != QLatin1String("lost")))
      return false;
    // Its tabs were reported closed first.
    return std::none_of(tabWindows_.cbegin(), tabWindows_.cend(), [&](const QString &window) { return window == windowId; });
  }
  if (type == QLatin1String("tab-created") || type == QLatin1String("active-tab-changed") ||
      type == QLatin1String("geometry") || type == QLatin1String("focus") ||
      type == QLatin1String("content-painted")) {
    if (!multiWindow_) return !msg.contains(QStringLiteral("windowId"));
    if (!open) return false;
    if (type == QLatin1String("tab-created")) return !tabWindows_.contains(tabId);
    if (type == QLatin1String("active-tab-changed")) return tabWindows_.value(tabId) == windowId;
    return true;
  }
  if (type == QLatin1String("tab-closed")) return !multiWindow_ || tabWindows_.contains(tabId);
  if (type == QLatin1String("tab-moved")) {
    static const QRegularExpression documentPattern(QStringLiteral("^[0-9]{1,64}$"));
    const QJsonValue from = msg.value(QStringLiteral("fromWindowId"));
    if (!tabMove_ || msg.size() != 7 || !open || !windows_.value(windowId).tagged || !from.isString() ||
        from.toString() == windowId || !tabWindows_.contains(tabId) || tabWindows_.value(tabId) != from.toString() ||
        !msg.value(QStringLiteral("documentId")).isString() ||
        !documentPattern.match(msg.value(QStringLiteral("documentId")).toString()).hasMatch())
      return false;
    return std::any_of(moves_.cbegin(), moves_.cend(), [&](const MoveExpectation &move) {
      return !move.reported && move.tabId == tabId && move.windowId == windowId;
    });
  }
  if (type == QLatin1String("tabs-list")) {
    for (const QJsonValue &tab : msg.value(QStringLiteral("tabs")).toArray()) {
      const QJsonObject entry = tab.toObject();
      if (!multiWindow_) {
        if (entry.contains(QStringLiteral("windowId"))) return false;
        continue;
      }
      const QString window = entry.value(QStringLiteral("windowId")).toString();
      if (windowState(window) != WindowState::Open ||
          tabWindows_.value(entry.value(QStringLiteral("tabId")).toString()) != window)
        return false;
    }
  }
  return true;
}

void GeckoIpcServer::recordWindowReport(const QString &type, const QJsonObject &msg) {
  const QString windowId = msg.value(QStringLiteral("windowId")).toString();
  if (type == QLatin1String("window-tagged")) {
    if (multiWindow_) {
      windows_[windowId].state = WindowState::Open;
      windows_[windowId].tagged = true;
    }
    if (!multiWindow_ || windowId == primaryWindowId_) primaryTagged_ = true;
  } else if (type == QLatin1String("window-closed")) {
    windows_[windowId].state = WindowState::Closed;
  } else if (multiWindow_ && type == QLatin1String("tab-created")) {
    tabWindows_.insert(msg.value(QStringLiteral("tabId")).toString(), windowId);
  } else if (multiWindow_ && type == QLatin1String("tab-closed")) {
    tabWindows_.remove(msg.value(QStringLiteral("tabId")).toString());
  } else if (type == QLatin1String("tab-moved")) {
    const QString tabId = msg.value(QStringLiteral("tabId")).toString();
    tabWindows_.insert(tabId, windowId);
    for (MoveExpectation &move : moves_) {
      if (!move.reported && move.tabId == tabId && move.windowId == windowId) {
        move.reported = true;
        break;
      }
    }
  } else if (type == QLatin1String("ack") || type == QLatin1String("error")) {
    // A move may be reported only before its request's reply.
    moves_.remove(msg.value(QStringLiteral("requestId")).toString());
  }
}

void GeckoIpcServer::expectMove(const QString &requestId, const QString &tabId, const QString &windowId) {
  if (tabMove_ && !requestId.isEmpty() && moves_.size() < 256) moves_.insert(requestId, {tabId, windowId, false});
}

bool GeckoIpcServer::isValidShortcut(const QString &shortcut) {
  static const QRegularExpression pattern(QStringLiteral("^(Ctrl\\+)?(Alt\\+)?(Shift\\+)?(.+)$"));
  static const QRegularExpression functionKey(QStringLiteral("^F([1-9]|1[0-9]|2[0-4])$"));
  if (shortcut.size() > 32 || reservedShortcuts().contains(shortcut)) return false;
  const auto match = pattern.match(shortcut);
  if (!match.hasMatch()) return false;
  const bool ctrl = match.hasCaptured(1);
  const bool alt = match.hasCaptured(2);
  const bool shift = match.hasCaptured(3);
  const QString key = match.captured(4);
  const bool isFunctionKey = functionKey.match(key).hasMatch();
  if ((!ctrl && !alt && !isFunctionKey) || (ctrl && alt)) return false;
  if (isFunctionKey || namedShortcutKeys().contains(key)) return true;
  // One printable ASCII character, upper case; Shift only with a letter or digit.
  if (key.size() != 1) return false;
  const char16_t c = key.front().unicode();
  if (c < u'!' || c > u'~' || (c >= u'a' && c <= u'z')) return false;
  return (c >= u'A' && c <= u'Z') || (c >= u'0' && c <= u'9') || !shift;
}

GeckoIpcServer::GeckoIpcServer(QObject *parent) : QObject(parent) {
  server_.setSocketOptions(QLocalServer::UserAccessOption);
  server_.setMaxPendingConnections(2);
  connect(&server_, &QLocalServer::newConnection, this, &GeckoIpcServer::onNewConnection);
}

GeckoIpcServer::~GeckoIpcServer() { shutdown(); }

bool GeckoIpcServer::listen(const QString &directory, QString *error) {
  const QByteArray dir = QFile::encodeName(directory);
  // mkdir fails for an existing path (or a symlink planted there).
  if (::mkdir(dir.constData(), 0700) != 0) {
    *error = QStringLiteral("cannot create the private IPC directory %1").arg(directory);
    return false;
  }
  directory_ = directory;
  struct stat st {};
  if (::lstat(dir.constData(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() ||
      (st.st_mode & 077) != 0) {
    *error = QStringLiteral("the IPC directory is not a private directory of this user");
    return false;
  }
  socketPath_ = directory + QStringLiteral("/host.sock");
  if (QFile::encodeName(socketPath_).size() > kMaxSocketPath) {
    *error = QStringLiteral("the IPC socket path is too long for Gecko: %1").arg(socketPath_);
    return false;
  }

  token_ = randomHex(32);
  windowTag_ = QString::fromLatin1(randomHex(16));
  tokenFile_ = directory + QStringLiteral("/token");
  const int fd = ::open(QFile::encodeName(tokenFile_).constData(),
                        O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    *error = QStringLiteral("cannot create the IPC token file");
    return false;
  }
  const QByteArray line = token_ + '\n';
  const bool written = ::write(fd, line.constData(), line.size()) == line.size();
  ::close(fd);
  if (!written) {
    *error = QStringLiteral("cannot write the IPC token file");
    return false;
  }
  if (!server_.listen(socketPath_)) {
    *error = server_.errorString();
    return false;
  }
  qCDebug(lcGeckoIpc) << "listening on" << socketPath_;
  return true;
}

bool GeckoIpcServer::tokenFileConsumed() const { return !tokenFile_.isEmpty() && !QFile::exists(tokenFile_); }

namespace {
#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77
#endif

constexpr int kMaxJailedDescendantDepth = 16;

struct ProcStatInfo {
  qint64 pid = 0;
  qint64 ppid = 0;
  quint64 startTime = 0;
  char state = '?';
  bool valid = false;
};

// Parses /proc/<pid>/stat (comm in parentheses may contain spaces or parentheses).
ProcStatInfo readProcStatInfo(qint64 pid) {
  ProcStatInfo info;
  if (pid <= 0) return info;
  QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
  if (!stat.open(QIODevice::ReadOnly)) return info;
  const QByteArray line = stat.read(4096);
  const int open = line.indexOf('(');
  const int close = line.lastIndexOf(')');
  if (open <= 0 || close < open) return info;
  bool ok = false;
  info.pid = line.left(open).trimmed().toLongLong(&ok);
  if (!ok || info.pid != pid) return info;
  const QList<QByteArray> fields = line.mid(close + 1).simplified().split(' ');
  // fields[0] = state (field 3), fields[1] = ppid (4), fields[19] = starttime (22)
  if (fields.size() < 20 || fields[0].size() != 1) return info;
  info.state = fields[0].at(0);
  info.ppid = fields[1].toLongLong(&ok);
  if (!ok) return info;
  info.startTime = fields[19].toULongLong(&ok);
  if (!ok || info.startTime == 0) return info;
  info.valid = true;
  return info;
}

// The pid a pidfd refers to (/proc/self/fdinfo/<fd>), -1 when reaped, 0 on error.
qint64 pidOfPidfd(int pidfd) {
  if (pidfd < 0) return 0;
  QFile fdinfo(QStringLiteral("/proc/self/fdinfo/%1").arg(pidfd));
  if (!fdinfo.open(QIODevice::ReadOnly)) return 0;
  const QByteArray data = fdinfo.read(16 * 1024);
  for (const QByteArray &line : data.split('\n')) {
    if (line.startsWith("Pid:")) {
      bool ok = false;
      const qint64 pid = line.mid(4).trimmed().toLongLong(&ok);
      return ok ? pid : 0;
    }
  }
  return 0;
}

bool isGeckoChildContentProcess(qint64 pid) {
  QFile cmdline(QStringLiteral("/proc/%1/cmdline").arg(pid));
  if (!cmdline.open(QIODevice::ReadOnly)) return false;
  const QList<QByteArray> args = cmdline.read(64 * 1024).split('\0');
  for (int i = 1; i < args.size(); ++i) {
    if (args.at(i) == "-contentproc") return true;
  }
  return false;
}
}  // namespace

quint64 GeckoIpcServer::processStartTime(qint64 pid) {
  const ProcStatInfo info = readProcStatInfo(pid);
  return (info.valid && info.state != 'Z') ? info.startTime : 0;
}

void GeckoIpcServer::setExpectedPeerDescendant(qint64 ancestorPid, const QString &executable, int maxDepth) {
  expectedPid_ = -1;
  expectedAncestorPid_ = ancestorPid;
  expectedAncestorStartTime_ = processStartTime(ancestorPid);
  expectedExecutable_ = executable;
  expectedMaxDepth_ = maxDepth;
}

bool GeckoIpcServer::verifyJailedPeer(int socketFd, qint64 peerPid, qint64 ancestorPid, quint64 ancestorStartTime,
                                      const QString &expectedExecutable, int maxDepth, QString *why) {
  auto refuse = [why](const QString &reason) {
    if (why) *why = reason;
    return false;
  };
  if (peerPid <= 0) return refuse(QStringLiteral("invalid peer pid"));
  if (ancestorPid <= 0 || ancestorStartTime == 0)
    return refuse(QStringLiteral("launcher pid %1 is not pinned (exited or invalid)").arg(ancestorPid));
  if (maxDepth <= 0 || maxDepth > kMaxJailedDescendantDepth)
    return refuse(QStringLiteral("invalid max descendant depth %1").arg(maxDepth));
  if (expectedExecutable.isEmpty() || !QDir::isAbsolutePath(expectedExecutable) ||
      expectedExecutable.endsWith(QLatin1String(" (deleted)")))
    return refuse(QStringLiteral("no valid pinned GRE executable"));

  // 1. Pin the peer: a pidfd for exactly the process that holds the socket.
  //    Fail-closed whenever SO_PEERPIDFD is unavailable (never fall back to pid-only).
  int pidfd = -1;
  socklen_t len = sizeof(pidfd);
  if (socketFd < 0 || ::getsockopt(socketFd, SOL_SOCKET, SO_PEERPIDFD, &pidfd, &len) != 0 ||
      len != sizeof(pidfd) || pidfd < 0) {
    return refuse(QStringLiteral("no SO_PEERPIDFD (kernel too old?)"));
  }
  const auto closePidfd = qScopeGuard([pidfd] { ::close(pidfd); });
  const qint64 initialPidfdPid = pidOfPidfd(pidfd);
  if (initialPidfdPid != peerPid) {
    return refuse(QStringLiteral("peer pidfd refers to pid %1, credentials say %2").arg(initialPidfdPid).arg(peerPid));
  }

  // 2. Exactly the pinned executable (the GRE is bind-mounted read-only at the
  //    same path inside the jail, so the link reads the same string).
  const QString exe = QFile::symLinkTarget(QStringLiteral("/proc/%1/exe").arg(peerPid));
  if (exe.isEmpty() || exe.endsWith(QLatin1String(" (deleted)")) || exe != expectedExecutable) {
    return refuse(QStringLiteral("executable %1 is not %2").arg(exe, expectedExecutable));
  }
  if (isGeckoChildContentProcess(peerPid)) {
    return refuse(QStringLiteral("Gecko child process (-contentproc) is not the host"));
  }

  // 3. A descendant of the pinned launcher within the allowed depth, with
  //    monotonic start times at every hop and exact launcher start-time match.
  ProcStatInfo current = readProcStatInfo(peerPid);
  if (!current.valid || current.state == 'Z') {
    return refuse(QStringLiteral("peer %1 has no live /proc stat").arg(peerPid));
  }
  bool found = false;
  for (int depth = 0; depth < maxDepth && current.ppid > 1; ++depth) {
    const ProcStatInfo parent = readProcStatInfo(current.ppid);
    if (!parent.valid) break;
    if (parent.startTime > current.startTime) {
      return refuse(QStringLiteral("ancestor %1 started after its child %2 (pid reused)")
                        .arg(parent.pid)
                        .arg(current.pid));
    }
    if (parent.pid == ancestorPid) {
      if (parent.startTime != ancestorStartTime) {
        return refuse(QStringLiteral("launcher pid %1 started at %2, not %3 (pid reused)")
                          .arg(ancestorPid)
                          .arg(parent.startTime)
                          .arg(ancestorStartTime));
      }
      found = true;
      break;
    }
    current = parent;
  }
  if (!found) {
    return refuse(QStringLiteral("not a descendant of the launcher %1 within %2 generations")
                      .arg(ancestorPid)
                      .arg(maxDepth));
  }

  // 4. The pinned process is still the one these checks read (no pid reuse).
  if (::syscall(SYS_pidfd_send_signal, pidfd, 0, nullptr, 0) != 0 || pidOfPidfd(pidfd) != peerPid) {
    return refuse(QStringLiteral("the peer exited during the check"));
  }
  return true;
}

bool GeckoIpcServer::jailedPeerAccepted(int socketFd, qint64 peerPid, QString *why) const {
  return verifyJailedPeer(socketFd, peerPid, expectedAncestorPid_, expectedAncestorStartTime_, expectedExecutable_,
                          expectedMaxDepth_, why);
}

void GeckoIpcServer::rejectConnection(QLocalSocket *socket, const QString &reason) {
  qCWarning(lcGeckoIpc) << "rejected connection:" << reason;
  socket->abort();
  socket->deleteLater();
  emit connectionRejected(reason);
}

void GeckoIpcServer::onNewConnection() {
  while (QLocalSocket *socket = server_.nextPendingConnection()) {
    struct ucred cred {};
    socklen_t len = sizeof(cred);
    if (::getsockopt(static_cast<int>(socket->socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) {
      rejectConnection(socket, QStringLiteral("no peer credentials"));
      continue;
    }
    if (cred.uid != ::getuid()) {
      rejectConnection(socket, QStringLiteral("peer uid %1 is not this user").arg(cred.uid));
      continue;
    }
    if (expectedAncestorPid_ > 0) {
      QString why;
      if (!jailedPeerAccepted(static_cast<int>(socket->socketDescriptor()), cred.pid, &why)) {
        rejectConnection(socket, QStringLiteral("jailed peer %1 refused: %2").arg(cred.pid).arg(why));
        continue;
      }
    } else if (expectedPid_ <= 0 || cred.pid != expectedPid_) {
      rejectConnection(socket, QStringLiteral("peer pid %1 is not the launched host %2").arg(cred.pid).arg(expectedPid_));
      continue;
    }
    if (session_) {
      rejectConnection(socket, QStringLiteral("a session already exists"));
      continue;
    }
    session_ = socket;
    socket->setReadBufferSize(2 * kMaxFrame);
    peerPid_ = cred.pid;
    buffer_.clear();
    connect(socket, &QLocalSocket::readyRead, this, &GeckoIpcServer::onReadyRead);
    connect(socket, &QLocalSocket::disconnected, this, [this] { endSession(QStringLiteral("host disconnected")); });
    helloTimer_ = new QTimer(this);
    helloTimer_->setSingleShot(true);
    connect(helloTimer_, &QTimer::timeout, this, [this] {
      if (!authenticated_) endSession(QStringLiteral("no hello in time"));
    });
    helloTimer_->start(helloTimeoutMs_);
  }
}

void GeckoIpcServer::onReadyRead() {
  if (!session_) return;
  // Bound both storage and work per event-loop turn, including a flood of
  // unauthoritative paint hints. A socket cannot grow our decode queue.
  buffer_ += session_->read(qMax<qsizetype>(0, 2 * kMaxFrame - buffer_.size()));
  int processed = 0;
  while (buffer_.size() >= 4) {
    const quint32 length = qFromBigEndian<quint32>(buffer_.constData());
    if (length == 0 || length > static_cast<quint32>(kMaxFrame)) {
      endSession(QStringLiteral("invalid frame length %1").arg(length));
      return;
    }
    if (buffer_.size() < 4 + static_cast<qsizetype>(length)) {
      if (session_->bytesAvailable())
        QTimer::singleShot(0, this, &GeckoIpcServer::onReadyRead);
      return;
    }
    const QByteArray payload = buffer_.mid(4, length);
    buffer_.remove(0, 4 + length);
    if (!handleFrame(payload)) return;
    if (++processed == 32) break;
  }
  if (session_ && (session_->bytesAvailable() || buffer_.size() >= 4))
    QTimer::singleShot(0, this, &GeckoIpcServer::onReadyRead);
}

bool GeckoIpcServer::handleFrame(const QByteArray &payload) {
  // The decoder runs only when its result becomes a QString.
  QStringDecoder utf8(QStringDecoder::Utf8);
  const QString decoded = utf8(payload);
  if (utf8.hasError()) {
    endSession(QStringLiteral("invalid UTF-8"));
    return false;
  }
  QJsonParseError parseError;
  const QJsonDocument doc = QJsonDocument::fromJson(payload, &parseError);
  if (parseError.error != QJsonParseError::NoError || !doc.isObject() ||
      !doc.object().value(QStringLiteral("type")).isString()) {
    endSession(QStringLiteral("malformed frame"));
    return false;
  }
  const QJsonObject msg = doc.object();
  const QString type = msg.value(QStringLiteral("type")).toString();

  if (!authenticated_) {
    const QByteArray token = msg.value(QStringLiteral("token")).toString().toLatin1();
    const bool ok = type == QLatin1String("hello") && msg.value(QStringLiteral("protocol")).isDouble() &&
                    msg.value(QStringLiteral("protocol")).toDouble() == 1 &&
                    msg.value(QStringLiteral("pid")).toInteger(-1) == peerPid_ && constantTimeEquals(token, token_);
    if (!ok) {
      endSession(QStringLiteral("authentication failed"));
      return false;
    }
    // DaliNira needs protocol 3's sessions, sequences and lifecycle guards.
    if (!msg.value(QStringLiteral("supportedProtocols")).toArray().contains(kProtocol)) {
      endSession(QStringLiteral("the host does not support protocol 3"));
      return false;
    }
    sessionId_ = msg.value(QStringLiteral("sessionId")).toString();
    static const QRegularExpression sessionPattern(QStringLiteral("^[0-9a-f]{32}$"));
    if (!sessionPattern.match(sessionId_).hasMatch()) {
      endSession(QStringLiteral("invalid session id"));
      return false;
    }
    const QJsonArray features = msg.value(QStringLiteral("features")).toArray();
    internalDocuments_ = features.contains(QStringLiteral("internal-document-v1"));
    coreFeatures_ = features.contains(QStringLiteral("core-features-v1"));
    contextMenu_ = features.contains(QStringLiteral("context-menu-v1"));
    contextMenuEdit_ = contextMenu_ && features.contains(QStringLiteral("context-menu-edit-v1"));
    fullscreen_ = features.contains(QStringLiteral("fullscreen-v1"));
    webApp_ = features.contains(QStringLiteral("web-app-v1"));
    webAppIdentity_ = webApp_ && features.contains(QStringLiteral("web-app-identity-v1"));
    pageOperations_ = features.contains(QStringLiteral("page-operations-v1"));
    translationOperations_ = pageOperations_ && features.contains(QStringLiteral("translation-runtime-v1"));
    audioEffects_ = pageOperations_ && features.contains(QStringLiteral("audio-effects-v1"));
    pageTools_ = pageOperations_ && features.contains(QStringLiteral("page-tools-v1"));
    loginFill_ = features.contains(QStringLiteral("login-fill-v1"));
    loginCapture_ = loginCaptureRequested_ && features.contains(QStringLiteral("login-capture-v1"));
    lifecycleFreeze_ = pageOperations_ && features.contains(QStringLiteral("lifecycle-freeze-v1"));
    lifecycleDiscard_ = lifecycleFreeze_ && features.contains(QStringLiteral("lifecycle-discard-v1"));
    networkFilter_ = networkFilterRequested_ && features.contains(QStringLiteral("network-filter-v1"));
    networkWorker_ = networkFilter_ && features.contains(QStringLiteral("network-worker-v1"));
    webAppNavigation_ = networkFilter_ && features.contains(QStringLiteral("web-app-navigation-v1"));
    privacyControls_ = networkFilterRequested_ && features.contains(QStringLiteral("privacy-controls-v1"));
    privacySiteOverrides_ = privacyControls_ && features.contains(QStringLiteral("privacy-site-overrides-v1"));
    cookieNotices_ = privacyControls_ && features.contains(QStringLiteral("cookie-notices-v1"));
    privacyData_ = privacyControls_ && features.contains(QStringLiteral("privacy-data-v1"));
    multiWindow_ = multiWindowRequested_ && features.contains(QStringLiteral("multi-window-v1"));
    embeddedDisplay_ = multiWindow_ && features.contains(QStringLiteral("embedded-display-v1"));
    embeddedDisplaySize_ = embeddedDisplay_ && features.contains(QStringLiteral("embedded-display-size-v1"));
    tabMove_ = multiWindow_ && tabMoveRequested_ && features.contains(QStringLiteral("tab-move-v1"));
    privateWindows_ = multiWindow_ && features.contains(QStringLiteral("private-windows-v1"));
    QJsonArray accepted;
    if (internalDocuments_) accepted.append(QStringLiteral("internal-document-v1"));
    if (coreFeatures_) accepted.append(QStringLiteral("core-features-v1"));
    if (contextMenu_) accepted.append(QStringLiteral("context-menu-v1"));
    if (contextMenuEdit_) accepted.append(QStringLiteral("context-menu-edit-v1"));
    if (fullscreen_) accepted.append(QStringLiteral("fullscreen-v1"));
    if (webApp_) accepted.append(QStringLiteral("web-app-v1"));
    if (webAppIdentity_) accepted.append(QStringLiteral("web-app-identity-v1"));
    if (pageOperations_) accepted.append(QStringLiteral("page-operations-v1"));
    if (translationOperations_) accepted.append(QStringLiteral("translation-runtime-v1"));
    if (audioEffects_) accepted.append(QStringLiteral("audio-effects-v1"));
    if (pageTools_) accepted.append(QStringLiteral("page-tools-v1"));
    if (loginFill_) accepted.append(QStringLiteral("login-fill-v1"));
    if (loginCapture_) accepted.append(QStringLiteral("login-capture-v1"));
    if (lifecycleFreeze_) accepted.append(QStringLiteral("lifecycle-freeze-v1"));
    if (lifecycleDiscard_) accepted.append(QStringLiteral("lifecycle-discard-v1"));
    if (networkFilter_) accepted.append(QStringLiteral("network-filter-v1"));
    if (networkWorker_) accepted.append(QStringLiteral("network-worker-v1"));
    if (webAppNavigation_) accepted.append(QStringLiteral("web-app-navigation-v1"));
    if (privacyControls_) accepted.append(QStringLiteral("privacy-controls-v1"));
    if (privacySiteOverrides_) accepted.append(QStringLiteral("privacy-site-overrides-v1"));
    if (cookieNotices_) accepted.append(QStringLiteral("cookie-notices-v1"));
    if (privacyData_) accepted.append(QStringLiteral("privacy-data-v1"));
    QJsonObject welcome{{"type", "welcome"}, {"protocol", kProtocol}, {"windowTag", windowTag_}, {"sessionId", sessionId_}};
    if (multiWindow_) {
      accepted.append(QStringLiteral("multi-window-v1"));
      // The first display window, open from the start.
      primaryWindowId_ = QStringLiteral("win-") + QString::fromLatin1(randomHex(16));
      windows_.insert(primaryWindowId_, {windowTag_, WindowState::Open, false});
      welcome.insert(QStringLiteral("windowId"), primaryWindowId_);
    }
    if (embeddedDisplay_) accepted.append(QStringLiteral("embedded-display-v1"));
    if (embeddedDisplaySize_) accepted.append(QStringLiteral("embedded-display-size-v1"));
    if (tabMove_) accepted.append(QStringLiteral("tab-move-v1"));
    if (privateWindows_) accepted.append(QStringLiteral("private-windows-v1"));
    welcome.insert(QStringLiteral("features"), accepted);
    authenticated_ = true;
    if (helloTimer_) helloTimer_->stop();
    // The token is single-use: a reconnect needs a new launch.
    token_ = randomHex(32);
    qCDebug(lcGeckoIpc) << "authenticated host" << peerPid_ << "token consumed:" << tokenFileConsumed();
    sendFrame(welcome);
    emit authenticated(peerPid_);
    return true;
  }

  const auto sequence = msg.value(QStringLiteral("sequence")).toInteger(-1);
  const bool currentEnvelope = msg.value("sequence").isDouble() &&
      msg.value("sequence").toDouble() == static_cast<double>(sequence) &&
      sequence <= 9007199254740991LL && msg.value(QStringLiteral("sessionId")).isString() &&
      msg.value(QStringLiteral("sessionId")).toString() == sessionId_ && sequence == eventSequence_ + 1;
  if (type == QLatin1String("content-painted")) {
    // Quarantined legacy message: it has no trusted commit identifier, so
    // even a perfect schema/window/document tuple grants no authority.
    // Consume only the next authentic envelope, never stale/foreign ones.
    // Malformed bodies and floods neither reach the session nor terminate it.
    if (currentEnvelope) eventSequence_ = sequence;
    return true;
  }
  if (!currentEnvelope) {
    endSession(QStringLiteral("stale or reordered session event"));
    return false;
  }
  eventSequence_ = sequence;
  if (!hostMessageTypes().contains(type)) {
    qCDebug(lcGeckoIpc) << "ignored unknown host message" << type.left(64);
    return true;
  }

  static const QRegularExpression tabIdPattern(QStringLiteral("^tab-[0-9a-f]{32}$"));
  const auto validTabId = [](const QJsonValue &value) {
    return value.isString() && tabIdPattern.match(value.toString()).hasMatch();
  };
  static const QSet<QString> tabEvents = {
      QStringLiteral("state"), QStringLiteral("progress"), QStringLiteral("load-error"),
      QStringLiteral("content-crashed"), QStringLiteral("recovered"), QStringLiteral("tab-created"),
      QStringLiteral("tab-closed"), QStringLiteral("active-tab-changed"), QStringLiteral("view-close-requested"),
      QStringLiteral("shortcut"), QStringLiteral("favicon"), QStringLiteral("find-result"),
      QStringLiteral("download-request"), QStringLiteral("download-blocked"), QStringLiteral("permission-request"),
      QStringLiteral("permission-cancelled"), QStringLiteral("tab-moved"), QStringLiteral("context-menu"),
      QStringLiteral("fullscreen"), QStringLiteral("web-app"), QStringLiteral("login-form-detected"),
      QStringLiteral("login-submitted"), QStringLiteral("login-field-focus"), QStringLiteral("extension-action"),
      QStringLiteral("tracker-blocked")};
  bool valid = !tabEvents.contains(type) || validTabId(msg.value(QStringLiteral("tabId")));
  const auto stringOrNull = [&](const char *key) {
    const auto value = msg.value(QString::fromLatin1(key));
    return value.isString() || value.isNull() || value.isUndefined();
  };
  const auto boolean = [&](const char *key) { return msg.value(QString::fromLatin1(key)).isBool(); };
  if (type == QLatin1String("tabs-list")) {
    const auto tabs = msg.value(QStringLiteral("tabs")).toArray();
    valid = msg.value(QStringLiteral("tabs")).isArray() && validTabId(msg.value(QStringLiteral("activeTabId"))) &&
            !tabs.isEmpty() && tabs.size() <= 32;
    QSet<QString> ids;
    for (const auto &tab : tabs) {
      const auto id = tab.toObject().value(QStringLiteral("tabId"));
      valid = valid && tab.isObject() && validTabId(id) && !ids.contains(id.toString());
      ids.insert(id.toString());
    }
    valid = valid && ids.contains(msg.value(QStringLiteral("activeTabId")).toString());
  } else if (type == QLatin1String("state")) {
    if (msg.contains(QStringLiteral("presented"))) valid = valid && lifecycleFreeze_ && boolean("presented");
    if (msg.contains(QStringLiteral("tabLifecycle")) || msg.contains(QStringLiteral("lifecycleSerial")))
      valid = valid && lifecycleFreeze_ && (msg.value(QStringLiteral("tabLifecycle")) == QLatin1String("active") ||
                                            msg.value(QStringLiteral("tabLifecycle")) == QLatin1String("frozen") ||
                                            (lifecycleDiscard_ && msg.value(QStringLiteral("tabLifecycle")) == QLatin1String("discarded"))) &&
          msg.value(QStringLiteral("lifecycleSerial")).isDouble() &&
          msg.value(QStringLiteral("lifecycleSerial")).toDouble() == double(msg.value(QStringLiteral("lifecycleSerial")).toInteger(-1)) &&
          msg.value(QStringLiteral("lifecycleSerial")).toInteger(-1) >= 0 &&
          msg.value(QStringLiteral("lifecycleSerial")).toDouble() <= 9007199254740991.0;
    valid = valid && msg.value(QStringLiteral("title")).isString() && stringOrNull("url") && stringOrNull("documentURI") &&
            stringOrNull("remoteType") && boolean("canGoBack") && boolean("canGoForward") &&
            (boolean("loading") || msg.value(QStringLiteral("loading")).isNull()) &&
            (msg.value(QStringLiteral("contentPid")).isNull() || msg.value(QStringLiteral("contentPid")).isDouble()) &&
            boolean("mediaPlaying") && boolean("mediaAudible") && msg.value(QStringLiteral("documentId")).isString() &&
            boolean("hasBeforeUnload") && boolean("crashed");
    if(msg.contains("internalPage") || msg.value("url")==QLatin1String("dalinira://newtab/")) {
      static const QRegularExpression bindingId(QStringLiteral("^[0-9a-f]{32}$"));
      const auto revision=msg.value("internalRevision");
      valid=valid && internalDocuments_ && msg.value("internalPage")==QLatin1String("newtab") &&
        msg.value("url")==QLatin1String("dalinira://newtab/") && msg.value("documentURI")==QLatin1String("about:dalinira-newtab") &&
        bindingId.match(msg.value("internalInstance").toString()).hasMatch() && revision.isDouble() &&
        revision.toDouble()==static_cast<double>(revision.toInteger(-1)) && revision.toInteger(-1)>0 && revision.toDouble()<=9007199254740991.0;
    }
  } else if (type == QLatin1String("extension-action")) {
    const auto color = [](const QJsonValue &value) {
      const auto channels = value.toArray();
      return channels.size() == 4 && std::all_of(channels.cbegin(), channels.cend(), [](const QJsonValue &v) {
        const int channel = v.toInt(-1);
        return channel >= 0 && channel <= 255;
      });
    };
    const auto boundedString = [&](const char *key, qsizetype limit) {
      const auto value = msg.value(QString::fromLatin1(key));
      return value.isString() && value.toString().size() <= limit;
    };
    valid = valid && boolean("visible");
    if (msg.value(QStringLiteral("visible")).toBool())
      valid = valid && boolean("enabled") && boundedString("title", 256) &&
              boundedString("badge", 16) && boundedString("icon", 21848) &&
              color(msg.value(QStringLiteral("foreground"))) && color(msg.value(QStringLiteral("background")));
  } else if (type == QLatin1String("extension-state")) {
    const auto idValue = msg.value(QStringLiteral("id"));
    const auto versionValue = msg.value(QStringLiteral("version"));
    const auto installed = msg.value(QStringLiteral("installed"));
    const auto userDisabled = msg.value(QStringLiteral("userDisabled"));
    valid = valid && idValue.isString() && !idValue.toString().isEmpty() && idValue.toString().size() <= 128 &&
            boolean("active") && versionValue.isString() && versionValue.toString().size() <= 64;
    if (!installed.isUndefined() || !userDisabled.isUndefined())
      valid = valid && installed.isBool() && userDisabled.isBool() &&
          (!msg.value(QStringLiteral("active")).toBool() || (installed.toBool() && !userDisabled.toBool())) &&
          (!userDisabled.toBool() || installed.toBool());
  } else if (type == QLatin1String("extension-update")) {
    // An update notice for the curated extension: state and bounded versions.
    static const QSet<QString> states = {QStringLiteral("available"), QStringLiteral("installing"),
                                         QStringLiteral("installed"), QStringLiteral("failed")};
    const auto optionalString = [&](const char *key, qsizetype limit) {
      const auto value = msg.value(QString::fromLatin1(key));
      return value.isUndefined() || (value.isString() && value.toString().size() <= limit);
    };
    valid = valid && msg.value(QStringLiteral("id")).toString() == QLatin1String("uBlock0@raymondhill.net") &&
            states.contains(msg.value(QStringLiteral("state")).toString()) &&
            optionalString("currentVersion", 64) && optionalString("availableVersion", 64) &&
            optionalString("error", 120);
  } else if (type == QLatin1String("extensions-list")) {
    const auto arrVal = msg.value(QStringLiteral("extensions"));
    valid = valid && arrVal.isArray();
    if (valid) {
      const QJsonArray arr = arrVal.toArray();
      valid = arr.size() <= 32;
      for (const QJsonValue &entryVal : arr) {
        if (!entryVal.isObject()) { valid = false; break; }
        const QJsonObject o = entryVal.toObject();
        const auto strOk = [&](const char *k, qsizetype max, bool nonEmpty = false) {
          const auto v = o.value(QString::fromLatin1(k));
          return v.isString() && (!nonEmpty || !v.toString().isEmpty()) && v.toString().size() <= max;
        };
        const auto permsVal = o.value(QStringLiteral("permissions"));
        bool permsOk = permsVal.isArray() && permsVal.toArray().size() <= 32;
        if (permsOk) {
          for (const QJsonValue &pv : permsVal.toArray()) {
            if (!pv.isString() || pv.toString().size() > 160) { permsOk = false; break; }
          }
        }
        if (!strOk("id", 128, true) || !strOk("name", 128, true) || !strOk("version", 64) ||
            !strOk("description", 256) || !strOk("updateAvailable", 64) ||
            !o.value(QStringLiteral("installed")).isBool() || !o.value(QStringLiteral("active")).isBool() ||
            !o.value(QStringLiteral("userDisabled")).isBool() || !o.value(QStringLiteral("signedVerified")).isBool() ||
            !o.value(QStringLiteral("policyAllowed")).isBool() || !o.value(QStringLiteral("hasOptions")).isBool() ||
            !o.value(QStringLiteral("canToggle")).isBool() || !o.value(QStringLiteral("canUninstall")).isBool() ||
            !o.value(QStringLiteral("signedState")).isDouble() || !permsOk) {
          valid = false;
          break;
        }
      }
    }
  } else if (type == QLatin1String("progress")) {
    const auto phase = msg.value(QStringLiteral("phase")).toString();
    const auto value = msg.value(QStringLiteral("value"));
    valid = valid &&
            (phase == QLatin1String("start") || phase == QLatin1String("change") || phase == QLatin1String("stop")) &&
            value.isDouble() && value.toDouble() >= 0 && value.toDouble() <= 1;
    if (phase == QLatin1String("stop")) valid = valid && boolean("ok") && msg.value(QStringLiteral("status")).isString();
  } else if (type == QLatin1String("load-error")) {
    valid = valid && msg.value(QStringLiteral("error")).isString() && stringOrNull("url");
  } else if (type == QLatin1String("content-crashed")) {
    valid = valid && boolean("isTopFrame");
  } else if (type == QLatin1String("recovered")) {
    valid = valid && msg.value(QStringLiteral("url")).isString() && msg.value(QStringLiteral("contentPid")).isDouble();
  } else if (type == QLatin1String("session-state-lost")) {
    valid = validTabId(msg.value(QStringLiteral("tabId"))) && boolean("stateLost") &&
            msg.value(QStringLiteral("scope")).toString() == QLatin1String("document") &&
            msg.value(QStringLiteral("reason")).isString();
  } else if (type == QLatin1String("tab-created")) {
    valid = valid && msg.value(QStringLiteral("title")).isString() && msg.value(QStringLiteral("url")).isString() &&
            boolean("loading") && boolean("active") && msg.value(QStringLiteral("source")).isString();
    if (msg.value(QStringLiteral("source")) == QLatin1String("extension"))
      valid = valid && boolean("select");
  } else if (type == QLatin1String("internal-action")) {
    static const QRegularExpression bindingId(QStringLiteral("^[0-9a-f]{32}$"));
    const auto revision=msg.value("revision");
    valid = internalDocuments_ && validTabId(msg.value("tabId")) && msg.value("documentId").isString() &&
      !msg.value("documentId").toString().isEmpty() && msg.value("documentId").toString().size()<=64 &&
      bindingId.match(msg.value("instance").toString()).hasMatch() && bindingId.match(msg.value("actionId").toString()).hasMatch() &&
      revision.isDouble() && revision.toDouble()==static_cast<double>(revision.toInteger(-1)) && revision.toInteger(-1)>0 && revision.toDouble()<=9007199254740991.0 && msg.value("action").isObject();
  } else if (type == QLatin1String("network-request")) {
    static const QSet<QString> keys{QStringLiteral("type"), QStringLiteral("sessionId"), QStringLiteral("sequence"),
      QStringLiteral("tabId"), QStringLiteral("networkId"), QStringLiteral("url"), QStringLiteral("firstPartyUrl"),
      QStringLiteral("destination"), QStringLiteral("method")};
    const QString activationKey = QStringLiteral("userNavigation");
    const bool hasActivation = msg.contains(activationKey);
    // GeckoSession blocks a request whose URL Qt cannot parse.
    const auto web = [](const QJsonValue &value) { return value.isString() && isGeckoWebUrlShape(value.toString()); };
    static const QSet<QString> destinations{QStringLiteral("document"), QStringLiteral("iframe"), QStringLiteral("script"),
      QStringLiteral("style"), QStringLiteral("image"), QStringLiteral("font"), QStringLiteral("video"),
      QStringLiteral("empty"), QStringLiteral("ping"), QStringLiteral("report"), QStringLiteral("object"), QStringLiteral("websocket"), QStringLiteral("other")};
    valid = networkFilter_ && validTabId(msg.value(QStringLiteral("tabId"))) &&
      msg.size() == keys.size() + (hasActivation ? 1 : 0) &&
      (!hasActivation || (webAppNavigation_ && msg.value(activationKey) == QJsonValue(true) &&
                          msg.value(QStringLiteral("destination")) == QLatin1String("document"))) &&
      web(msg.value(QStringLiteral("url"))) && web(msg.value(QStringLiteral("firstPartyUrl"))) &&
      QRegularExpression(QStringLiteral("^[0-9a-f]{32}$")).match(msg.value(QStringLiteral("networkId")).toString()).hasMatch() &&
      destinations.contains(msg.value(QStringLiteral("destination")).toString()) &&
      QRegularExpression(QStringLiteral("^[A-Za-z0-9!#$%&'*+.^_`|~-]{1,32}$")).match(msg.value(QStringLiteral("method")).toString()).hasMatch();
    for (const QString &key : keys) valid = valid && msg.contains(key);
  } else if (type == QLatin1String("worker-network-request")) {
    // A request no tab owns (a service or shared worker's): its first party
    // is the worker's own origin, a bare web origin.
    static const QSet<QString> keys{QStringLiteral("type"), QStringLiteral("sessionId"), QStringLiteral("sequence"),
      QStringLiteral("networkId"), QStringLiteral("url"), QStringLiteral("firstPartyUrl"),
      QStringLiteral("destination"), QStringLiteral("method")};
    static const QSet<QString> destinations{QStringLiteral("script"), QStringLiteral("style"), QStringLiteral("image"),
      QStringLiteral("font"), QStringLiteral("video"), QStringLiteral("empty"), QStringLiteral("ping"),
      QStringLiteral("report"), QStringLiteral("object"), QStringLiteral("websocket"), QStringLiteral("other")};
    const QString owner = msg.value(QStringLiteral("firstPartyUrl")).toString();
    const QUrl ownerUrl(owner);
    valid = networkWorker_ && msg.size() == keys.size() && msg.value(QStringLiteral("url")).isString() &&
      isGeckoWebUrlShape(msg.value(QStringLiteral("url")).toString()) && isGeckoWebUrlShape(owner) &&
      ownerUrl.path() == QLatin1String("/") && !ownerUrl.hasQuery() && !ownerUrl.hasFragment() && ownerUrl.userInfo().isEmpty() &&
      QRegularExpression(QStringLiteral("^[0-9a-f]{32}$")).match(msg.value(QStringLiteral("networkId")).toString()).hasMatch() &&
      destinations.contains(msg.value(QStringLiteral("destination")).toString()) &&
      QRegularExpression(QStringLiteral("^[A-Za-z0-9!#$%&'*+.^_`|~-]{1,32}$")).match(msg.value(QStringLiteral("method")).toString()).hasMatch();
    for (auto it = msg.begin(); it != msg.end(); ++it) valid = valid && keys.contains(it.key());
  } else if (isCoreEvent(type)) {
    valid = valid && coreFeatures_ && isValidCoreEvent(type, msg);
  } else if (type == QLatin1String("context-menu")) {
    valid = valid && contextMenu_ && isValidContextMenuEvent(msg, contextMenuEdit_);
  } else if (type == QLatin1String("fullscreen")) {
    valid = valid && fullscreen_ && isValidFullscreenEvent(msg);
  } else if (type == QLatin1String("web-app")) {
    valid = valid && webApp_ && isValidWebAppEvent(msg, webAppIdentity_);
  } else if (type == QLatin1String("login-form-detected") || type == QLatin1String("login-submitted") ||
             type == QLatin1String("login-field-focus")) {
    const auto validCanonicalHttpsOrigin = [](const QString &origin) {
      if (origin.isEmpty() || origin.size() > 512 || !origin.startsWith(QLatin1String("https://"))) return false;
      const QUrl parsed(origin, QUrl::StrictMode);
      if (!parsed.isValid() || parsed.scheme() != QLatin1String("https") || parsed.host().isEmpty() ||
          !parsed.userInfo().isEmpty() || !parsed.path().isEmpty() || parsed.hasQuery() || parsed.hasFragment()) {
        return false;
      }
      const QString rebuilt = parsed.port() > 0 && parsed.port() != 443
          ? QStringLiteral("https://%1:%2").arg(parsed.host()).arg(parsed.port())
          : QStringLiteral("https://%1").arg(parsed.host());
      return rebuilt == origin;
    };
    const QString docId = msg.value(QStringLiteral("documentId")).toString();
    const QString origin = msg.value(QStringLiteral("origin")).toString();
    valid = valid && loginCapture_ && msg.value(QStringLiteral("documentId")).isString() &&
            !docId.isEmpty() && docId.size() <= 64 && validCanonicalHttpsOrigin(origin);
    if (type == QLatin1String("login-form-detected")) {
      static const QSet<QString> keys{QStringLiteral("type"), QStringLiteral("sessionId"), QStringLiteral("sequence"),
                                      QStringLiteral("tabId"), QStringLiteral("documentId"), QStringLiteral("origin")};
      valid = valid && msg.size() == keys.size();
      for (auto it = msg.begin(); it != msg.end(); ++it) valid = valid && keys.contains(it.key());
    } else if (type == QLatin1String("login-field-focus")) {
      static const QSet<QString> keys{QStringLiteral("type"), QStringLiteral("sessionId"), QStringLiteral("sequence"),
                                      QStringLiteral("tabId"), QStringLiteral("documentId"), QStringLiteral("origin"),
                                      QStringLiteral("focused"), QStringLiteral("x"), QStringLiteral("y"),
                                      QStringLiteral("height")};
      const auto validInt = [&](const char *k, int maxVal) {
        const QJsonValue v = msg.value(QString::fromLatin1(k));
        const qint64 n = v.toInteger(-1);
        return v.isDouble() && v.toDouble() == static_cast<double>(n) && n >= 0 && n <= maxVal;
      };
      valid = valid && msg.size() == keys.size() && boolean("focused") &&
              validInt("x", 16384) && validInt("y", 16384) && validInt("height", 2048);
      for (auto it = msg.begin(); it != msg.end(); ++it) valid = valid && keys.contains(it.key());
    } else {
      static const QSet<QString> keys{QStringLiteral("type"), QStringLiteral("sessionId"), QStringLiteral("sequence"),
                                      QStringLiteral("tabId"), QStringLiteral("documentId"), QStringLiteral("origin"),
                                      QStringLiteral("username"), QStringLiteral("password")};
      const QJsonValue uVal = msg.value(QStringLiteral("username"));
      const QJsonValue pVal = msg.value(QStringLiteral("password"));
      valid = valid && msg.size() == keys.size() && uVal.isString() && pVal.isString() &&
              !uVal.toString().isEmpty() && uVal.toString().size() <= 1024 &&
              !pVal.toString().isEmpty() && pVal.toString().size() <= 4096;
      for (auto it = msg.begin(); it != msg.end(); ++it) valid = valid && keys.contains(it.key());
    }
  } else if (type == QLatin1String("shortcut")) {
    valid = valid && isValidShortcut(msg.value(QStringLiteral("shortcut")).toString()) && boolean("repeat");
  } else if (type == QLatin1String("focus")) {
    valid = boolean("active") && msg.value(QStringLiteral("reason")).isString();
  } else if (type == QLatin1String("geometry")) {
    for (const char *key : {"innerWidth", "innerHeight", "devicePixelRatio", "browserWidth", "browserHeight"})
      valid = valid && msg.value(QString::fromLatin1(key)).isDouble();
  } else if (type == QLatin1String("tracker-blocked")) {
    static const QSet<QString> keys{QStringLiteral("type"), QStringLiteral("sessionId"), QStringLiteral("sequence"),
                                    QStringLiteral("tabId"), QStringLiteral("site"), QStringLiteral("category"),
                                    QStringLiteral("count")};
    static const QSet<QString> categories{QStringLiteral("trackers"), QStringLiteral("trackingCookies"),
                                          QStringLiteral("socialTrackers"), QStringLiteral("cryptominers"),
                                          QStringLiteral("fingerprinters")};
    static const QRegularExpression hostPattern(QStringLiteral("^[a-z0-9.-]{1,253}$"));
    const QJsonValue siteVal = msg.value(QStringLiteral("site"));
    const QString siteStr = siteVal.toString();
    const bool siteOk = siteVal.isString() &&
                        (siteStr.isEmpty() || (hostPattern.match(siteStr).hasMatch() &&
                                               !siteStr.startsWith(QLatin1Char('.')) &&
                                               !siteStr.contains(QStringLiteral(".."))));
    const QJsonValue countVal = msg.value(QStringLiteral("count"));
    const qint64 countInt = countVal.toInteger(-1);
    const bool countOk = countVal.isDouble() && countVal.toDouble() == static_cast<double>(countInt) &&
                         countInt >= 1 && countInt <= 1000;
    valid = valid && privacyData_ && msg.size() == keys.size() && siteOk &&
            categories.contains(msg.value(QStringLiteral("category")).toString()) && countOk;
    for (auto it = msg.begin(); it != msg.end(); ++it) valid = valid && keys.contains(it.key());
  } else if (type == QLatin1String("ack") || type == QLatin1String("error")) {
    valid = msg.value(QStringLiteral("command")).isString();
    if (msg.contains(QStringLiteral("tabId"))) valid = valid && validTabId(msg.value(QStringLiteral("tabId")));
    if (type == QLatin1String("error")) valid = valid && msg.value(QStringLiteral("code")).isString();
  }
  valid = valid && validWindowReport(type, msg);
  if (!valid) {
    endSession(QStringLiteral("invalid %1 event").arg(type));
    return false;
  }
  recordWindowReport(type, msg);
  emit messageReceived(msg);
  return true;
}

void GeckoIpcServer::drain() {
  if (!session_) return;
  session_->waitForReadyRead(0);
  onReadyRead();
}

bool GeckoIpcServer::send(const QJsonObject &message) {
  if (!authenticated_) return false;
  QJsonObject envelope = message;
  envelope.insert(QStringLiteral("sessionId"), sessionId_);
  envelope.insert(QStringLiteral("commandSequence"), ++commandSequence_);
  return sendFrame(envelope);
}

bool GeckoIpcServer::sendFrame(const QJsonObject &message) {
  if (!session_ || session_->state() != QLocalSocket::ConnectedState) return false;
  QByteArray payload = QJsonDocument(message).toJson(QJsonDocument::Compact);
  if (payload.isEmpty() || payload.size() > kMaxFrame) {
    payload.fill('\0');
    return false;
  }
  QByteArray frame(4, Qt::Uninitialized);
  qToBigEndian<quint32>(static_cast<quint32>(payload.size()), frame.data());
  frame += payload;
  payload.fill('\0');
  const bool written = session_->write(frame) == frame.size();
  frame.fill('\0');
  if (!written) return false;
  // Callers may block the event loop next (shutdown); push the bytes now.
  session_->flush();
  return true;
}

void GeckoIpcServer::endSession(const QString &reason) {
  if (!session_) return;
  QLocalSocket *socket = session_;
  session_ = nullptr;
  const bool wasAuthenticated = authenticated_;
  authenticated_ = false;
  socket->disconnect(this);
  socket->abort();
  socket->deleteLater();
  qCDebug(lcGeckoIpc) << "session closed:" << reason << "authenticated:" << wasAuthenticated;
  emit sessionClosed(reason);
}

void GeckoIpcServer::shutdown() {
  endSession(QStringLiteral("embedder shutdown"));
  if (server_.isListening()) server_.close();
  // Only what listen() created.
  if (!tokenFile_.isEmpty()) QFile::remove(tokenFile_);
  if (!socketPath_.isEmpty()) QFile::remove(socketPath_);
  if (!directory_.isEmpty()) QDir().rmdir(directory_);
}

}  // namespace dalinira::engine
