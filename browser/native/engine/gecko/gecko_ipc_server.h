#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QLocalServer>
#include <QObject>
#include <QPointer>
#include <QString>

class QLocalSocket;
class QTimer;

namespace dalinira::engine {

// DaliNira's side of the Gecko host IPC (protocol 3; the host side is
// browser/resources/gecko-host/chrome/content/ipc.js and tabs.js).
//
// Transport: a private directory (0700, created here, owned by this user)
// holding the Unix-domain socket and a one-shot token file (0600) that the
// host reads and deletes. Exactly one session: the peer must be the launched
// host process (SO_PEERCRED pid and uid), its first frame a "hello" carrying
// the token (compared in constant time) within the hello timeout.
// Frames: big-endian uint32 length (1..64 KiB) + one UTF-8 JSON object with a
// string "type". Every host frame after the welcome carries the session id
// and the next sequence number; every event type and field is validated.
// Anything malformed, oversized, out of order or from another session ends
// the session. Nothing received is ever evaluated as code, and no code is
// sent: commands are a fixed set of typed JSON messages.
// The host sends only http(s) URLs of at most 8192 characters without raw
// spaces or control characters; anything else is a protocol violation.
bool isGeckoWebUrlShape(const QString &spec);
// The rest of a URL is chosen by page content. Gecko serializes characters
// such as | ^ [ ] { } ` literally, which QUrl::StrictMode rejects: that must
// never end the session (it closed every Gecko tab). TolerantMode only
// canonicalizes their escaping; a URL Qt still cannot parse (e.g. '!' in a
// host) is no web URL for DaliNira: its request is blocked, other uses refused.
bool isGeckoPageWebUrl(const QString &spec);

class GeckoIpcServer : public QObject {
  Q_OBJECT

 public:
  static constexpr int kProtocol = 3;
  static constexpr int kMaxFrame = 64 * 1024;
  // sockaddr_un limit Gecko's portable socket code accepts.
  static constexpr int kMaxSocketPath = 103;

  explicit GeckoIpcServer(QObject *parent = nullptr);
  ~GeckoIpcServer() override;

  // Creates `directory` (which must not exist yet) and listens there.
  bool listen(const QString &directory, QString *error);
  QString directory() const { return directory_; }
  QString socketPath() const { return socketPath_; }
  QString tokenFilePath() const { return tokenFile_; }
  QString windowTag() const { return windowTag_; }
  bool tokenFileConsumed() const;

  // Only a connection from this process is accepted.
  void setExpectedPeerPid(qint64 pid) {
    expectedPid_ = pid;
    expectedAncestorPid_ = -1;
    expectedAncestorStartTime_ = 0;
    expectedExecutable_.clear();
    expectedMaxDepth_ = 0;
  }
  // Jailed host (TorNetworkJail): the launched process is the sandbox
  // launcher; only a descendant of it within `maxDepth` generations whose
  // executable is exactly `executable` (the pinned GRE) is accepted. The peer
  // is identified by its pidfd (SO_PEERPIDFD) and ancestor /proc/<pid>/stat
  // start times are checked at every hop, so a pid reused before or during the
  // check is refused. Without SO_PEERPIDFD every connection is refused.
  void setExpectedPeerDescendant(qint64 ancestorPid, const QString &executable, int maxDepth);
  // Reads /proc/<pid>/stat field 22 (start time in clock ticks); 0 on error or zombie.
  static quint64 processStartTime(qint64 pid);
  // Pure jailed-peer check used by onNewConnection(): requires SO_PEERPIDFD,
  // pinned GRE executable, non-contentproc cmdline, start-time-verified
  // ancestor chain within maxDepth, and post-walk pidfd liveness.
  static bool verifyJailedPeer(int socketFd, qint64 peerPid, qint64 ancestorPid, quint64 ancestorStartTime,
                               const QString &expectedExecutable, int maxDepth, QString *why);
  void setHelloTimeout(int milliseconds) { helloTimeoutMs_ = milliseconds; }
  QString sessionId() const { return sessionId_; }
  bool supportsInternalDocuments() const { return internalDocuments_; }
  // Downloads, favicons, zoom, find and permissions (M3-B6).
  // Explicit embedder opt-in: raw/legacy sessions have no policy consumer.
  void setNetworkFilterEnabled(bool enabled) { if (!authenticated_) networkFilterRequested_ = enabled; }
  bool supportsNetworkFilter() const { return networkFilter_; }
  // Blocked requests may be answered with a packaged substitute ("resource").
  // Requests no tab owns (service and shared workers'): decided with the
  // worker's origin as first party (worker-network-request).
  bool supportsWorkerNetwork() const { return networkWorker_; }
  // Per-site privacy controls on Gecko's native mechanisms (set_privacy_policy,
  // clear_site_data): fingerprinting, cookies, scripts, site data.
  bool supportsPrivacyControls() const { return privacyControls_; }
  bool supportsPrivacySiteOverrides() const { return authenticated_ && privacySiteOverrides_; }
  bool supportsCookieNotices() const { return authenticated_ && cookieNotices_; }
  bool supportsPrivacyData() const { return authenticated_ && privacyData_; }
  bool supportsCoreFeatures() const { return coreFeatures_; }
  // Right-click reports for DaliNira's native menus (context-menu-v1).
  bool supportsContextMenu() const { return contextMenu_; }
  // Text fields' edit menu (context-menu-edit-v1): editable reports and
  // context_menu_edit commands.
  bool supportsContextMenuEdit() const { return contextMenuEdit_; }
  // Element fullscreen of a page (fullscreen-v1): fullscreen reports and
  // exit_fullscreen.
  bool supportsFullscreen() const { return fullscreen_; }
  // Installable web apps (web-app-v1): which documents can be installed.
  bool supportsWebApp() const { return webApp_; }
  bool supportsPageOperations() const { return pageOperations_; }
  bool supportsTranslationOperations() const { return authenticated_ && translationOperations_; }
  // The shared audio effects runtime's closed operations (audio-effects-v1).
  bool supportsAudioEffects() const { return authenticated_ && audioEffects_; }
  // Reader mode, print/PDF, page picture and "Save link as" (page-tools-v1).
  bool supportsPageTools() const { return authenticated_ && pageTools_; }
  // User-approved login form autofill (login-fill-v1).
  bool supportsLoginFill() const { return authenticated_ && loginFill_; }
  // Login form detection & submission capture (login-capture-v1).
  void setLoginCaptureEnabled(bool enabled) { if (!authenticated_) loginCaptureRequested_ = enabled; }
  bool supportsLoginCapture() const { return authenticated_ && loginCapture_; }
  // Private display windows (private-windows-v1, with multi-window-v1).
  bool supportsPrivateWindows() const { return authenticated_ && privateWindows_; }
  bool supportsLifecycleFreeze() const { return lifecycleFreeze_; }
  bool supportsLifecycleDiscard() const { return lifecycleDiscard_; }
  int protocol() const { return authenticated_ ? kProtocol : 0; }
  bool isAuthenticated() const { return authenticated_; }

  // multi-window-v1 (M3-B8 Phase 1b), an explicit embedder opt-in as the
  // network filter: several display windows in one host session. Every
  // window has an identity DaliNira issues here: a window id ("win-" + 32
  // hex) and a title tag (32 hex, how a presentation backend finds the
  // window), each used once per session and never again. The welcome names
  // the first window (open from the start); issueWindow() names one more for
  // create_window, which opens when the host reports it tagged. A window
  // closes for good with the host's "window-closed". Every report naming a
  // window must name an open one, and a tab only ever its own window (tabs do
  // not move); a forged, stale, duplicated or foreign identity ends the
  // session. Without the feature there is one window, named by windowTag().
  enum class WindowState { Unknown, Issued, Open, Closed };
  struct WindowIdentity {
    QString windowId;
    QString tag;
  };
  static constexpr int kMaxIssuedWindows = 64;
  void setMultiWindowEnabled(bool enabled) { if (!authenticated_) multiWindowRequested_ = enabled; }
  bool supportsEmbeddedDisplay() const { return embeddedDisplay_; }
  // present_window may carry the display's native width/height.
  bool supportsEmbeddedDisplaySize() const { return embeddedDisplaySize_; }
  bool supportsMultiWindow() const { return multiWindow_; }
  static bool isValidWindowId(const QString &windowId);
  QString primaryWindowId() const { return primaryWindowId_; }
  // A new identity for create_window; empty without the feature or past
  // kMaxIssuedWindows.
  WindowIdentity issueWindow();
  WindowState windowState(const QString &windowId) const;
  // Open and tagged by the host: presentable, and a target for new tabs.
  bool isWindowTagged(const QString &windowId) const;
  QString windowTag(const QString &windowId) const;
  // The window a tab of this session belongs to (multi-window-v1).
  QString windowOfTab(const QString &tabId) const { return tabWindows_.value(tabId); }

  // tab-move-v1 (M3-B8 Phase 1c), only with multi-window-v1 and an explicit
  // embedder opt-in: a tab moves to another open window only when DaliNira
  // asked for exactly that (move_tab, expectMove()). The host's "tab-moved"
  // must name a requested move of that tab to that window, from the window
  // the tab is in, once, before the request's reply; anything else ends the
  // session. The tab's window changes with the report.
  void setTabMoveEnabled(bool enabled) { if (!authenticated_) tabMoveRequested_ = enabled; }
  bool supportsTabMove() const { return tabMove_; }
  // The move_tab request `requestId` about to be sent: its tab-moved may follow
  // until the host's reply to it.
  void expectMove(const QString &requestId, const QString &tabId, const QString &windowId);

  // A browser shortcut as DaliNira and the host name it: "Ctrl+T",
  // "Ctrl+Shift+Tab", "Alt+ArrowLeft", "F5", "Ctrl++". Modifiers in that
  // order, Ctrl or Alt (not both: AltGr) unless the key is F1-F24, one named
  // key or one printable ASCII character (upper case); no Shift with a symbol
  // (the symbol is the key). Text editing and window-manager keys are never
  // shortcuts. browser/resources/gecko-host/chrome/content/keys.js agrees.
  static bool isValidShortcut(const QString &shortcut);
  // The M3-B6 host events (favicon, find-result, download-request,
  // download-blocked, permission-request, permission-cancelled): exact
  // shapes, bounded sizes, http(s) URLs only. Tab ids are checked separately.
  static bool isCoreEvent(const QString &type);
  static bool isValidCoreEvent(const QString &type, const QJsonObject &message);
  // context-menu-v1: exactly {documentId, kind (page|link|selection), linkUrl
  // (http(s), no user info, only for a link), linkText, selectionText, x, y},
  // bounded; x and y are the pointer in the tab's view. Tab ids are checked separately.
  // context-menu-edit-v1 (only when `allowEditable`) adds kind editable: then
  // also exactly menuId (32 hex digits) and edit {undo, cut, copy, delete,
  // selectAll} (booleans), with empty link and selection fields.
  static bool isValidContextMenuEvent(const QJsonObject &message, bool allowEditable = false);
  // fullscreen-v1: exactly {fullscreen (bool)}: the tab's page entered or
  // left element fullscreen. Tab ids are checked separately.
  static bool isValidFullscreenEvent(const QJsonObject &message);
  // web-app-v1: exactly {documentId, installable, name, startUrl, scope,
  // iconUrl, themeColor}. Not installable: every string empty. Installable:
  // a name (1..128), a secure start URL, a secure icon URL, an optional scope
  // of the start URL's origin and an optional #rrggbb colour. Secure means
  // https, or http on localhost; never credentials. Tab ids are checked separately.
  static bool isValidWebAppEvent(const QJsonObject &message, bool withIdentity = false);

  // Sends one command to the authenticated host; false if that is not possible.
  bool send(const QJsonObject &message);
  // Handles every frame the host already wrote (e.g. before it exited).
  void drain();
  void shutdown();

 signals:
  void authenticated(qint64 peerPid);
  void messageReceived(const QJsonObject &message);
  void sessionClosed(const QString &reason);
  void connectionRejected(const QString &reason);

 private:
  void onNewConnection();
  void onReadyRead();
  void rejectConnection(QLocalSocket *socket, const QString &reason);
  // setExpectedPeerDescendant() rules for one connecting peer.
  bool jailedPeerAccepted(int socketFd, qint64 peerPid, QString *why) const;
  void endSession(const QString &reason);
  bool handleFrame(const QByteArray &payload);
  bool sendFrame(const QJsonObject &message);
  bool validWindowReport(const QString &type, const QJsonObject &message) const;
  void recordWindowReport(const QString &type, const QJsonObject &message);

  struct WindowRecord {
    QString tag;
    WindowState state = WindowState::Unknown;
    bool tagged = false;
  };
  QHash<QString, WindowRecord> windows_;
  QHash<QString, QString> tabWindows_;  // tab id -> window id
  struct MoveExpectation {
    QString tabId;
    QString windowId;
    bool reported = false;
  };
  QHash<QString, MoveExpectation> moves_;  // move_tab request id -> its move
  bool tabMove_ = false;
  bool tabMoveRequested_ = false;
  QString primaryWindowId_;
  int issuedWindows_ = 0;
  bool primaryTagged_ = false;
  bool embeddedDisplay_ = false;
  bool embeddedDisplaySize_ = false;
  bool multiWindow_ = false;
  bool multiWindowRequested_ = false;

  QLocalServer server_;
  QPointer<QLocalSocket> session_;
  QTimer *helloTimer_ = nullptr;
  QByteArray buffer_;
  QByteArray token_;
  QString windowTag_;
  QString directory_;
  QString socketPath_;
  QString tokenFile_;
  QString sessionId_;
  qint64 expectedPid_ = -1;
  qint64 expectedAncestorPid_ = -1;        // jailed host: the sandbox launcher's pid
  quint64 expectedAncestorStartTime_ = 0;  // jailed host: launcher /proc/<pid>/stat starttime
  QString expectedExecutable_;             // jailed host: the pinned GRE executable
  int expectedMaxDepth_ = 0;
  qint64 peerPid_ = -1;
  qint64 eventSequence_ = 0;
  qint64 commandSequence_ = 0;
  int helloTimeoutMs_ = 10000;
  bool internalDocuments_ = false;
  bool coreFeatures_ = false;
  bool contextMenu_ = false;
  bool contextMenuEdit_ = false;
  bool fullscreen_ = false;
  bool webApp_ = false;
  bool webAppIdentity_ = false;
  bool pageOperations_ = false;
  bool translationOperations_ = false;
  bool audioEffects_ = false;
  bool pageTools_ = false;
  bool loginFill_ = false;
  bool loginCapture_ = false;
  bool loginCaptureRequested_ = true;
  bool privateWindows_ = false;
  bool lifecycleFreeze_ = false;
  bool lifecycleDiscard_ = false;
  bool networkFilter_ = false;
  bool networkWorker_ = false;
  bool webAppNavigation_ = false;
  bool privacyControls_ = false;
  bool privacySiteOverrides_ = false;
  bool cookieNotices_ = false;
  bool privacyData_ = false;
  bool networkFilterRequested_ = false;
  bool authenticated_ = false;
};

}  // namespace dalinira::engine
