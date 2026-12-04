#pragma once

#include "engine/web_app_manifest.h"
#include <QDeadlineTimer>
#include <QHash>
#include <QIcon>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <functional>
#include <utility>
#include <memory>
#include <QProcess>
#include <QUrl>

#include "engine/engine_capabilities.h"
#include "engine/gecko/gecko_host_process.h"
#include "engine/gecko/gecko_runtime.h"

class QWidget;

namespace dalinira::engine {

class GeckoIpcServer;
class GeckoSession;
class GeckoNativeDisplayTransport;

// One correlated, asynchronous command. It finishes exactly once:
// "completed" (the host accepted it; for a navigation that is not the end of
// the load), "rejected", "cancelled", "timed-out" or "disconnected".
// "mayHaveApplied" in the result of the last three says whether the host may
// already have acted on it: nothing is ever retried or rolled back.
class GeckoRequest : public QObject {
  Q_OBJECT
 public:
  QString id() const { return id_; }
  quint64 generation() const { return generation_; }
  QString status() const { return status_; }
  bool isFinished() const { return finished_; }
  QJsonObject result() const { return result_; }
  void cancel();

 signals:
  void finished(const QString &status, const QJsonObject &result);

 private:
  friend class GeckoSession;
  explicit GeckoRequest(GeckoSession *owner);
  void complete(const QString &status, const QJsonObject &result = {});

  QPointer<GeckoSession> owner_;
  QString id_;
  QString status_ = QStringLiteral("queued");
  quint64 generation_ = 0;
  bool finished_ = false;
  QJsonObject result_;
  QDeadlineTimer deadline_;
};

// One tab of the host, by its stable host tab id. A logical view, not a
// widget: it is shown through the native presentation surface of its host
// display window (one per session without multi-window-v1). The session owns
// it; once Closed or Lost it refuses every operation and may be retired with
// deleteLater().
class GeckoSessionView : public QObject {
  Q_OBJECT
 public:
  enum class State { Inactive, Active, Crashed, Closed, Lost };
  Q_ENUM(State)

  QString tabId() const { return id_; }
  // multi-window-v1: the host display window the tab is in; empty without
  // the feature. It changes only with a move DaliNira asked for (tab-move-v1).
  QString windowId() const { return windowId_; }
  quint64 generation() const { return generation_; }
  State lifecycleState() const { return lifecycle_; }
  QUrl url() const { return QUrl(state_.value(QStringLiteral("url")).toString()); }
  QString title() const { return state_.value(QStringLiteral("title")).toString(); }
  bool isLoading() const { return state_.value(QStringLiteral("loading")).toBool(); }
  bool canGoBack() const { return state_.value(QStringLiteral("canGoBack")).toBool(); }
  bool canGoForward() const { return state_.value(QStringLiteral("canGoForward")).toBool(); }
  bool isAudible() const { return state_.value(QStringLiteral("mediaAudible")).toBool(); }
  bool isMediaPlaying() const { return state_.value(QStringLiteral("mediaPlaying")).toBool(); }
  bool hasBeforeUnload() const { return state_.value(QStringLiteral("hasBeforeUnload")).toBool(); }
  QString documentId() const { return state_.value(QStringLiteral("documentId")).toString(); }
  qint64 contentProcessId() const;
  bool isEngineActive() const { return lifecycle_ == State::Active; }
  QJsonObject snapshot() const { return state_; }
  QJsonObject extensionAction() const { return extensionAction_; }

  GeckoRequest *load(const QUrl &url);
  GeckoRequest *loadNewTab(const QString &bundleId, const QJsonObject &state);
  GeckoRequest *updateNewTabState(const QString &instance, const QJsonObject &state);
  // Search suggestion rows for the New Tab instance's latest request (data only).
  GeckoRequest *newTabSuggestions(const QString &instance, qint64 requestId, const QString &query, const QJsonArray &rows);
  GeckoRequest *commitNewTabAction(const QJsonObject &event, const QJsonObject &effect);
  GeckoRequest *retireNewTab(const QString &instance);
  GeckoRequest *reload();
  GeckoRequest *stop();
  GeckoRequest *back();
  GeckoRequest *forward();
  // Selects this view. Deactivating a view on its own is not supported (one
  // surface): select another view instead.
  GeckoRequest *setEngineActive(bool active);
  // Without `discard`, a document with a beforeunload handler is not closed
  // ("beforeunload-confirmation-required"). Discard is bound to the document
  // the user confirmed for: a different document is not closed.
  GeckoRequest *close(bool discard = false, const QString &confirmedDocumentId = {});
  // After a content process crash: a fresh document at the same URL under the
  // same tab id; input, history and opener are lost.
  GeckoRequest *recoverDocument();
  // tab-move-v1: this tab's live document moves to open display window
  // `windowId` (selected there unless !activate), bound to the current
  // document. The host refuses a stale, crashed, busy (loading, closing,
  // permission prompt, picker, internal page operation) or same-window move;
  // a refused or failed move leaves the tab where it was.
  GeckoRequest *moveToWindow(const QString &windowId, bool activate = true);

  // M3-B6 core features (rejected unless GeckoSession::supportsCoreFeatures()).
  // Full-page zoom of this tab, 0.3 to 5; the reply's "zoom" is the factor
  // Gecko applied.
  GeckoRequest *setZoom(qreal factor);
  // Gecko's own find in page; the result arrives as findResult() with
  // `sequence` and the document the search ran in.
  GeckoRequest *find(const QString &text, bool backwards, bool caseSensitive, bool again, qint64 sequence);
  GeckoRequest *clearFind();
  GeckoRequest *answerNetwork(const QString &id, const QString &action, const QString &redirectUrl = {});
  // DaliNira's decision on a permissionRequested(); the host grants it only
  // if the requesting document is still the tab's current one. `remember`:
  // the decision is one DaliNira keeps (a profile rule, "always", "block").
  GeckoRequest *answerPermission(const QString &permissionId, bool grant, bool remember = false);
  // User-approved login form autofill (login-fill-v1) for `documentId` at
  // canonical HTTPS `origin`. Credentials are never retained in pending state.
  GeckoRequest *fillLogin(const QString &documentId, const QString &origin,
                          const QString &username, const QString &password);
  // The current document's favicon; null until the host reported one.
  QIcon icon() const { return icon_; }
  // Network requests that arrived before anything listened (a
  // page-opened tab is bound to its widget on the next event-loop turn):
  // held, bounded, for the binder to answer. The host's deadline still applies.
  QList<QJsonObject> takeHeldRequests() { return std::exchange(heldRequests_, {}); }

 signals:
  void urlChanged(const QUrl &url);
  void historyChanged();  // canGoBack / canGoForward
  void titleChanged(const QString &title);
  void loadStarted();
  void loadFinished(bool success);
  void loadProgress(int progress);
  void audibleChanged(bool audible);
  void mediaPlayingChanged(bool playing);
  void resourceLifecycleChanged();
  void webProcessTerminated(int reason);
  void lifecycleStateChanged(dalinira::engine::GeckoSessionView::State state);
  // The host reported a new current document for this tab.
  void documentChanged(const QString &documentId);
  void iconChanged(const QIcon &icon);
  void findResult(const QString &documentId, qint64 sequence, int current, int total);
  // context-menu-v1: a right-click the page did not handle in `documentId`;
  // `kind` is page, link or selection, `position` the pointer in the view.
  void contextMenuRequested(const QString &documentId, const QString &kind, const QUrl &linkUrl,
                            const QString &linkText, const QString &selectionText, const QPoint &position);
  // context-menu-edit-v1: a right-click in a text field of `documentId`.
  // `menuId` binds the menu's command to that field; `editFlags` are
  // dalinira::engine::EditMenuFlag values, `position` the pointer in the view.
  void editableContextMenuRequested(const QString &documentId, const QString &menuId, int editFlags,
                                    const QPoint &position);
  // web-app-v1: whether `documentId` is an installable web app (validated
  // by the IPC server).
  void webAppReported(const QString &documentId, const dalinira::engine::WebAppManifest &app);
  // login-capture-v1: top-level HTTPS login form detected or submitted.
  void loginFormDetected(const QString &documentId, const QString &origin);
  void loginSubmitted(const QString &documentId, const QString &origin,
                      const QString &username, const QString &password);
  void loginFieldFocusChanged(const QString &documentId, const QString &origin,
                              bool focused, const QPoint &anchorPos, int fieldHeight);
  // fullscreen-v1: the page entered (true) or left (false) element fullscreen.
  void fullScreenChanged(bool on);
  void networkRequested(const QJsonObject &request);
  void permissionRequested(const QString &permissionId, const QString &kind, const QUrl &origin,
                           const QString &documentId);
  void permissionCancelled(const QString &permissionId);
  void stateLost(const QString &reason);
  void windowCloseRequested();
  // tab-move-v1: the tab is in another display window now.
  void windowChanged(const QString &windowId);

 private:
  friend class GeckoSession;
  GeckoSessionView(GeckoSession *session, const QString &id, quint64 generation);
  void update(const QJsonObject &state);
  void transition(State state);
  // A favicon for `documentId`: shown if that is the current document, kept
  // (only the latest) if the host reported it before the document's state.
  void receiveIcon(const QString &documentId, const QByteArray &png);
  GeckoRequest *command(const QString &type, QJsonObject fields = {});
  void deliverPolicyRequest(const QJsonObject &message);
  QList<QJsonObject> heldRequests_;
  QIcon icon_;
  QUrl restoringIconUrl_;
  QString pendingIconDocument_;
  QIcon pendingIcon_;

  QPointer<GeckoSession> session_;
  QString id_;
  QString windowId_;
  quint64 generation_ = 0;
  State lifecycle_ = State::Inactive;
  QJsonObject state_;
  QJsonObject extensionAction_;
};

// One Gecko host process and its authenticated IPC session (protocol 3), on
// the GUI thread. start() reports whether the launch was accepted; ready()
// follows once the host authenticated and tagged its window.
//
// Generations: every start() is a new generation with a new session id and
// request id prefix; replies, events and views of an earlier generation are
// ignored. Losing the host or the connection invalidates every view and
// pending request (their metadata stays in lostSessionSnapshot(), nothing is
// restored); a new start() begins an empty session with new tab ids.
class GeckoSession : public QObject {
  Q_OBJECT
 public:
  enum class State { Stopped, Starting, Ready, Stopping, Disconnected };
  Q_ENUM(State)

  struct Config {
    GeckoRuntimePaths runtime;
    // An existing directory of this user that nobody else can write; each
    // launch makes a private run directory (profile, HOME, logs) in it.
    QString runtimeRoot;
    // Parent of the private IPC directory; empty: the user's runtime
    // directory (XDG_RUNTIME_DIR). Socket paths must stay short.
    QString ipcRoot;
    GeckoHostProcess::Display display = GeckoHostProcess::Display::X11;
    std::shared_ptr<GeckoNativeDisplayTransport> nativeDisplay;
    int helloTimeoutMs = 10000;
    // See GeckoHostProcess::Config: a profile kept across launches (empty: a
    // fresh one per launch) and the host's log (empty: in the run directory).
    QString profileDirectory;
    QString logFile;
    bool networkFilter = false;  // explicit consumer opt-in; legacy sessions stay unfiltered
    // Explicit opt-in to multi-window-v1 (GeckoIpcServer::setMultiWindowEnabled);
    // without it, or with a host without it, the session has one window.
    bool multiWindow = false;
    // Explicit opt-in to tab-move-v1 (GeckoIpcServer::setTabMoveEnabled), only
    // with multiWindow.
    bool tabMove = false;
    // Disabled in Tor sessions so Lang Password never touches Tor tabs.
    bool loginCapture = true;
    bool testInput = false;  // GeckoHostProcess::Config::testInput (tests only)
    QString testExtensionXpi;  // GeckoHostProcess::Config::testExtensionXpi (tests only)
    QString standardFontsRoot;  // GeckoHostProcess::Config::standardFontsRoot
    // Who launches the host: empty → a direct GeckoHostProcess. The Tor
    // session passes a TorJailedGeckoHost (the host runs inside TorNetworkJail
    // and only its pinned GRE descendant may connect to the IPC server).
    std::function<GeckoHostProcess *(QObject *parent)> hostFactory;
  };

  explicit GeckoSession(QObject *parent = nullptr);
  ~GeckoSession() override;
  bool usesNativeDisplay() const { return bool(nativeDisplay_); }

  bool supportsCapability(EngineCapability capability) const;
  bool start(const Config &config, QString *error);
  State state() const { return state_; }
  quint64 generation() const { return generation_; }
  QString runDirectory() const { return runDir_; }
  qint64 hostPid() const;
  bool hostIsRunning() const;
  // What the running host was started with for the bundled standard fonts.
  GeckoHostProcess::StandardFontsResult standardFonts() const;
  QString windowTag() const;
  int protocol() const;
  bool supportsInternalDocuments() const;
  bool supportsCoreFeatures() const;
  bool supportsContextMenu() const;
  bool supportsContextMenuEdit() const;
  bool supportsWebApp() const;
  bool supportsFullscreen() const;
  bool supportsPageOperations() const;
  bool supportsTranslationOperations() const;
  bool supportsAudioEffects() const;
  bool supportsPageTools() const;
  bool supportsLoginFill() const;
  bool supportsPrivateWindows() const;
  bool supportsLifecycleFreeze() const;
  bool supportsLifecycleDiscard() const;
  bool supportsNetworkFilter() const;
  bool supportsWorkerNetwork() const;
  bool supportsPrivacyControls() const;
  bool supportsPrivacySiteOverrides() const;
  bool supportsCookieNotices() const;
  bool supportsPrivacyData() const;
  bool isUBlockOriginActive() const { return ublockOriginActive_; }
  bool isUBlockOriginInstalled() const { return ublockOriginInstalled_; }
  bool isUBlockOriginUserDisabled() const { return ublockOriginUserDisabled_; }
  QString ublockOriginVersion() const { return ublockOriginVersion_; }
  GeckoRequest *manageUBlockOrigin(const QString &operation) {
    return submit(QStringLiteral("extension_manage_ubo"), {{QStringLiteral("operation"), operation}});
  }
  // The user accepted an update notice: install the offered uBlock Origin
  // version (the host verifies its signature; progress arrives as
  // ublockOriginUpdate signals). Null when the host does not support it.
  GeckoRequest *installUBlockOriginUpdate() {
    return submit(QStringLiteral("extension_update_install"), {{QStringLiteral("id"), QStringLiteral("uBlock0@raymondhill.net")}});
  }
  // General AddonManager extension inventory & management (Protocol 3).
  QJsonArray extensions() const { return extensions_; }
  GeckoRequest *listExtensions() {
    return submit(QStringLiteral("extensions_list"), {});
  }
  GeckoRequest *manageExtension(const QString &id, const QString &operation) {
    return submit(QStringLiteral("extension_manage"),
                  {{QStringLiteral("id"), id}, {QStringLiteral("operation"), operation}}, 30000);
  }
  QString publishNewTab(const QByteArray &markup, QString *error);

  // multi-window-v1: the host's display windows, by the ids DaliNira issued
  // (GeckoIpcServer). The first window exists from the start; createWindow()
  // asks for one more (windowId: its id at once; windowOpened() once the host
  // tagged it). closeWindow() closes one with its tabs, guarded as shutdown:
  // with beforeunload documents in it, it needs `discard` and
  // documentSnapshot(windowId) of exactly the documents confirmed. The last
  // window closes only with shutdown(). Refused without the feature.
  bool supportsEmbeddedDisplay() const;
  bool supportsEmbeddedDisplaySize() const;
  bool supportsMultiWindow() const;
  bool supportsTabMove() const;
  QString primaryWindowId() const;
  QStringList windowIds() const;  // open, tagged windows
  bool isWindowOpen(const QString &windowId) const;
  QString windowTag(const QString &windowId) const;
  QString activeTabId(const QString &windowId) const { return activeByWindow_.value(windowId); }
  // isPrivate: a private display window (private-windows-v1); its tabs use
  // Gecko's private browsing.
  GeckoRequest *createWindow(QString *windowId, bool isPrivate = false);
  GeckoRequest *closeWindow(const QString &windowId, bool discard = false, const QJsonObject &confirmedDocuments = {});
  QJsonObject documentSnapshot(const QString &windowId) const;
  QList<GeckoHostProcess::ProcessId> hostProcesses() const;

  // At most one widget presents the session's surface at a time.
  bool claimPresentation(QWidget *owner);
  void releasePresentation(QWidget *owner);

  // The tab the host last selected, in any window.
  QString activeTabId() const { return activeId_; }
  QList<GeckoSessionView *> views() const;
  GeckoSessionView *view(const QString &id) const;
  // A new tab in display window `windowId` (multi-window-v1; empty: the
  // first window).
  GeckoRequest *createView(const QUrl &url = {}, bool activate = true, const QString &windowId = {}, const QJsonObject &audioBootstrap = {});
  GeckoRequest *listViews();
  // The browser shortcuts the host keeps from its pages and reports as
  // shortcutPressed() instead (GeckoIpcServer::isValidShortcut; at most 256).
  // Every call replaces the previous set; an invalid set is rejected here.
  GeckoRequest *setShortcuts(const QStringList &shortcuts);
  GeckoRequest *submit(const QString &type, QJsonObject fields = {}, int timeoutMs = 5000);
  GeckoRequest *submitLoginFill(const QString &tabId, const QString &documentId, const QString &origin,
                                const QString &username, const QString &password, int timeoutMs = 5000);
  // Closes the whole host; with beforeunload documents open it needs
  // `discard` and documentSnapshot() of exactly the documents confirmed.
  GeckoRequest *shutdown(bool discard = false, const QJsonObject &confirmedDocuments = {});
  // Final cleanup after shutdown() was accepted (refused for a live session):
  // the host's process tree, its IPC directory and this session's own run
  // directory (never a persistent profile).
  // Cancel only the initial handshake before any host view is observed.
  // A ready session or any observed document still requires guarded shutdown.
  bool cancelStartup();
  QJsonObject stopHost(int graceMs = 8000);
  // Fail-closed emergency teardown (e.g. Tor loss or New Identity): marks the
  // session lost with `reason`, bypasses the live-session guard, kills the
  // host tree immediately, shuts down IPC, and removes the run directory.
  QJsonObject forceStopHost(const QString &reason, int graceMs = 0);
  bool cancel(const QString &requestId);
  QJsonArray lostSessionSnapshot() const { return lostViews_; }
  QJsonObject documentSnapshot() const;

 signals:
  void ready();
  // A request no tab owns (a service or shared worker's), to decide and
  // answer with worker_network_response; unanswered, the host blocks it.
  void workerNetworkRequested(const QJsonObject &request);
  void eventReceived(const QJsonObject &event);
  void requestSent(const QString &id);
  void requestFinished(const QString &id, const QString &status, const QJsonObject &result);
  void viewClosed(dalinira::engine::GeckoSessionView *view);
  void viewCreated(dalinira::engine::GeckoSessionView *view, const QString &source);
  // multi-window-v1: the host tagged display window `windowId` (presentable),
  // or it closed for good ("closed" by closeWindow(), "lost" otherwise).
  void windowOpened(const QString &windowId);
  void windowClosed(const QString &windowId, const QString &reason);
  // tab-move-v1: a tab moved from one display window to another.
  void viewMoved(dalinira::engine::GeckoSessionView *view, const QString &fromWindowId, const QString &windowId);
  void activeViewChanged(dalinira::engine::GeckoSessionView *view);
  // Before an outgoing command can replace the presented document. Native
  // transports may revoke a binding that has no commit/document proof.
  void presentationChanging(const QString &windowId);
  void contentPainted(const QString &windowId, const QString &documentId, const QSize &size);
  // A key of the set given to setShortcuts() was pressed in the tab's page;
  // the page did not receive it.
  void shortcutPressed(const QString &tabId, const QString &shortcut, bool repeat);
  // A download Gecko did not start (DaliNira's download manager fetches it);
  // `request` is the validated "download-request" event.
  void downloadRequested(const QString &tabId, const QJsonObject &request);
  void downloadBlocked(const QString &tabId, const QString &reason);
  void disconnected(const QString &reason);
  void sessionStateLost(const QJsonArray &views, const QString &reason);
  void hostExited(int exitCode, QProcess::ExitStatus status);
  void ublockOriginActiveChanged(bool active);
  // state: available, installing, installed or failed (host update notices).
  void ublockOriginUpdate(const QString &state, const QString &currentVersion, const QString &availableVersion,
                          const QString &error);
  void extensionsChanged(const QJsonArray &extensions);
  // Genuine Gecko ETP content-blocking event reported by the host (normal windows only).
  void trackerBlocked(const QString &tabId, const QString &site, const QString &category, int count);

 private:
  std::shared_ptr<GeckoNativeDisplayTransport> nativeDisplay_;
  friend class GeckoSessionView;
  friend class GeckoSessionTestAccess;
  struct Pending {
    QPointer<GeckoRequest> request;
    QString type;
    QString tabId;
    QJsonObject message;
  };
  void receive(quint64 generation, const QJsonObject &message);
  void loseSession(quint64 generation, const QString &reason, bool keepDisplayUntilHostStops = false);
  GeckoSessionView *adopt(const QString &id);
  void finish(const QString &id, const QString &status, const QJsonObject &result = {});
  void removeRunDirectory();

  // Engine-free tests only (GeckoSessionTestAccess): the session behaves as
  // if embedded-display-v1 were negotiated and answers present_window from
  // this queue instead of a host. Never set by product code.
  bool embeddedDisplayForTesting_ = false;
  QStringList presentRepliesForTesting_;
  QHash<QByteArray, QString> newTabBundles_;
  qint64 newTabBundleBytes_ = 0;
  QPointer<QWidget> presentationOwner_;
  QPointer<GeckoIpcServer> ipc_;
  QPointer<GeckoHostProcess> host_;
  QHash<QString, QPointer<GeckoSessionView>> views_;
  QList<QString> order_;
  QHash<QString, Pending> pending_;
  QJsonArray lostViews_;
  QString runDir_;
  QString runtimeRoot_;
  QString activeId_;
  QHash<QString, QString> activeByWindow_;  // window id ("" without multi-window-v1) -> tab id
  QStringList openWindows_;                 // multi-window-v1: tagged, not closed
  QString requestPrefix_;
  quint64 generation_ = 0;
  quint64 requestNumber_ = 0;
  State state_ = State::Stopped;
  bool stopping_ = false;
  bool reportedUnparsedRequest_ = false;
  bool ublockOriginActive_ = false;
  bool ublockOriginInstalled_ = false;
  bool ublockOriginUserDisabled_ = false;
  QString ublockOriginVersion_;
  QJsonArray extensions_;
};

}  // namespace dalinira::engine
