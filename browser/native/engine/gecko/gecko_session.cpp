#include "engine/gecko/gecko_session.h"
#include "engine/engine_view.h"

#include <QDir>
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <fcntl.h>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QBuffer>
#include <QPixmap>
#include <QLoggingCategory>
#include <QMetaMethod>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>
#include <QWidget>

#include <algorithm>
#include <sys/stat.h>
#include <unistd.h>

#include "engine/gecko/gecko_ipc_server.h"
#include "engine/gecko/gecko_native_display_transport.h"

Q_LOGGING_CATEGORY(lcGeckoSession, "dalinira.gecko.session")
// Startup barrier marks (epoch ms). Off unless QT_LOGGING_RULES enables
// dalinira.gecko.startup.info: measurement only, no behaviour.
Q_LOGGING_CATEGORY(lcGeckoStartupSession, "dalinira.gecko.startup", QtWarningMsg)

namespace dalinira::engine {

namespace {

// An existing directory of this user, reached without symlinks, that nobody
// else can write.
bool privateRoot(const QString &path, QString *error) {
  const QString clean = QDir::cleanPath(path);
  struct stat st {};
  if (path.isEmpty() || QDir::isRelativePath(path) || QFileInfo(clean).canonicalFilePath() != clean ||
      ::lstat(QFile::encodeName(clean).constData(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid() ||
      (st.st_mode & 0022) != 0) {
    *error = QStringLiteral("%1 is not an existing directory of this user that only it can write, without symlinks")
                 .arg(path);
    return false;
  }
  return true;
}

QString randomId(int length) { return QUuid::createUuid().toString(QUuid::Id128).left(length); }

}  // namespace

GeckoRequest::GeckoRequest(GeckoSession *owner) : QObject(owner), owner_(owner) {}

void GeckoRequest::cancel() {
  if (owner_) owner_->cancel(id_);
}

void GeckoRequest::complete(const QString &status, const QJsonObject &result) {
  if (finished_) return;
  finished_ = true;
  status_ = status;
  result_ = result;
  emit finished(status, result);
}

GeckoSessionView::GeckoSessionView(GeckoSession *session, const QString &id, quint64 generation)
    : QObject(session), session_(session), id_(id), generation_(generation) {}

qint64 GeckoSessionView::contentProcessId() const {
  return lifecycle_ == State::Crashed || lifecycle_ == State::Lost || lifecycle_ == State::Closed
             ? 0
             : state_.value(QStringLiteral("contentPid")).toInteger();
}

void GeckoSessionView::transition(State state) {
  if (lifecycle_ == state) return;
  lifecycle_ = state;
  if (state == State::Lost || state == State::Crashed || state == State::Closed) extensionAction_ = {};
  emit lifecycleStateChanged(state);
}

void GeckoSessionView::update(const QJsonObject &state) {
  const QJsonObject old = state_;
  state_ = state;
  if (old.value(QStringLiteral("tabLifecycle")) == QLatin1String("discarded") &&
      state.value(QStringLiteral("tabLifecycle")) == QLatin1String("active"))
    restoringIconUrl_ = QUrl(old.value(QStringLiteral("url")).toString());
  if (old.value(QStringLiteral("url")) != state.value(QStringLiteral("url"))) emit urlChanged(url());
  if (old.value(QStringLiteral("canGoBack")) != state.value(QStringLiteral("canGoBack")) ||
      old.value(QStringLiteral("canGoForward")) != state.value(QStringLiteral("canGoForward")))
    emit historyChanged();
  if (old.value(QStringLiteral("title")) != state.value(QStringLiteral("title"))) emit titleChanged(title());
  if (old.value(QStringLiteral("mediaAudible")) != state.value(QStringLiteral("mediaAudible"))) emit audibleChanged(isAudible());
  if (old.value(QStringLiteral("mediaPlaying")) != state.value(QStringLiteral("mediaPlaying")))
    emit mediaPlayingChanged(isMediaPlaying());
  if (!old.value(QStringLiteral("loading")).toBool() && isLoading()) emit loadStarted();
  if (old.value(QStringLiteral("documentId")) != state.value(QStringLiteral("documentId"))) {
    // A favicon belongs to one document: the next one starts without it.
    const bool hadIcon = !icon_.isNull();
    const bool sameRestoredUrl = !restoringIconUrl_.isEmpty() && restoringIconUrl_ == url();
    if (!sameRestoredUrl) icon_ = QIcon();
    if (!sameRestoredUrl || state.value(QStringLiteral("documentURI")) != QLatin1String("about:blank"))
      restoringIconUrl_ = QUrl();
    if (!pendingIconDocument_.isEmpty() && pendingIconDocument_ == documentId()) icon_ = pendingIcon_;
    pendingIconDocument_.clear();
    pendingIcon_ = QIcon();
    if (hadIcon || !icon_.isNull()) emit iconChanged(icon_);
    emit documentChanged(documentId());
  }
  if (old.value(QStringLiteral("tabLifecycle")) != state.value(QStringLiteral("tabLifecycle")))
    emit resourceLifecycleChanged();
}

void GeckoSessionView::receiveIcon(const QString &documentId, const QByteArray &png) {
  // Inspect dimensions before allocating decoded pixels, even if the host
  // or a compromised content process sends a small compressed image bomb.
  QBuffer buffer;
  buffer.setData(png);
  if (!buffer.open(QIODevice::ReadOnly)) return;
  QImageReader reader(&buffer, "PNG");
  const QSize size = reader.size();
  if (!size.isValid() || size.width() > 64 || size.height() > 64) return;
  const QImage image = reader.read();
  if (image.isNull()) return;
  const QIcon icon(QPixmap::fromImage(image));
  if (documentId == this->documentId()) {
    icon_ = icon;
    emit iconChanged(icon_);
  } else {
    pendingIconDocument_ = documentId;
    pendingIcon_ = icon;
  }
}

GeckoRequest *GeckoSessionView::setZoom(qreal factor) {
  return command(QStringLiteral("set_zoom"), {{"zoom", factor}});
}

GeckoRequest *GeckoSessionView::find(const QString &text, bool backwards, bool caseSensitive, bool again,
                                     qint64 sequence) {
  return command(QStringLiteral("find"), {{"text", text}, {"backwards", backwards}, {"caseSensitive", caseSensitive},
                                          {"again", again}, {"findSequence", sequence}});
}

GeckoRequest *GeckoSessionView::answerNetwork(const QString &id, const QString &action, const QString &redirectUrl) {
  return command(QStringLiteral("network_response"), {{"networkId", id}, {"action", action}, {"redirectUrl", redirectUrl}});
}

void GeckoSessionView::deliverPolicyRequest(const QJsonObject &message) {
  static const QMetaMethod network = QMetaMethod::fromSignal(&GeckoSessionView::networkRequested);
  if (isSignalConnected(network)) emit networkRequested(message);
  else if (heldRequests_.size() < 128) heldRequests_.append(message);
}

GeckoRequest *GeckoSessionView::clearFind() { return command(QStringLiteral("find_clear")); }

GeckoRequest *GeckoSessionView::answerPermission(const QString &permissionId, bool grant, bool remember) {
  return command(QStringLiteral("permission_response"),
                 {{"permissionId", permissionId}, {"grant", grant}, {"remember", remember}});
}

GeckoRequest *GeckoSessionView::fillLogin(const QString &documentId, const QString &origin,
                                          const QString &username, const QString &password) {
  if (!session_) return nullptr;
  if (generation_ != session_->generation() || lifecycle_ == State::Lost || lifecycle_ == State::Closed)
    return session_->submit(QStringLiteral("invalid_view"), {{QStringLiteral("tabId"), id_}});
  return session_->submitLoginFill(id_, documentId, origin, username, password);
}

GeckoRequest *GeckoSessionView::command(const QString &type, QJsonObject fields) {
  if (!session_) return nullptr;
  fields.insert(QStringLiteral("tabId"), id_);
  if (generation_ != session_->generation() || lifecycle_ == State::Lost || lifecycle_ == State::Closed)
    return session_->submit(QStringLiteral("invalid_view"), fields);
  return session_->submit(type, fields);
}

GeckoRequest *GeckoSessionView::load(const QUrl &url) {
  return command(QStringLiteral("load_url"), {{QStringLiteral("url"), url.toString()}});
}
GeckoRequest *GeckoSessionView::loadNewTab(const QString &bundleId, const QJsonObject &state) {
  return command(QStringLiteral("load_internal_page"), {{"page","newtab"},{"bundleId",bundleId},{"state",state},{"documentId",documentId()}});
}
GeckoRequest *GeckoSessionView::updateNewTabState(const QString &instance,const QJsonObject &state) {
  return command(QStringLiteral("internal_state"),{{"instance",instance},{"state",state},{"documentId",documentId()}});
}
GeckoRequest *GeckoSessionView::newTabSuggestions(const QString &instance, qint64 requestId, const QString &query, const QJsonArray &rows) {
  return command(QStringLiteral("internal_suggestions"),{{"instance",instance},{"id",requestId},{"query",query},{"rows",rows},{"documentId",documentId()}});
}
GeckoRequest *GeckoSessionView::commitNewTabAction(const QJsonObject &event,const QJsonObject &effect) {
  return command(QStringLiteral("commit_internal_action"),{{"documentId",event.value("documentId")},{"instance",event.value("instance")},{"actionId",event.value("actionId")},{"revision",event.value("revision")},{"effect",effect}});
}
GeckoRequest *GeckoSessionView::retireNewTab(const QString &instance) {
  return command(QStringLiteral("retire_internal"),{{"instance",instance},{"documentId",documentId()}});
}
GeckoRequest *GeckoSessionView::reload() { return command(QStringLiteral("reload")); }
GeckoRequest *GeckoSessionView::stop() { return command(QStringLiteral("stop")); }
GeckoRequest *GeckoSessionView::back() { return command(QStringLiteral("back")); }
GeckoRequest *GeckoSessionView::forward() { return command(QStringLiteral("forward")); }

GeckoRequest *GeckoSessionView::setEngineActive(bool active) {
  if (!session_) return nullptr;
  return active ? command(QStringLiteral("activate_tab"))
                : session_->submit(QStringLiteral("unsupported_deactivate"), {{QStringLiteral("tabId"), id_}});
}

GeckoRequest *GeckoSessionView::close(bool discard, const QString &confirmedDocumentId) {
  QJsonObject fields{{QStringLiteral("documentId"), discard ? confirmedDocumentId : (confirmedDocumentId.isEmpty() ? documentId() : confirmedDocumentId)}};
  if (discard) {
    fields.insert(QStringLiteral("discard"), true);
  }
  return command(QStringLiteral("close_tab"), fields);
}

GeckoRequest *GeckoSessionView::recoverDocument() { return command(QStringLiteral("recover_tab")); }

GeckoRequest *GeckoSessionView::moveToWindow(const QString &windowId, bool activate) {
  return command(QStringLiteral("move_tab"), {{"windowId", windowId}, {"documentId", documentId()}, {"activate", activate}});
}

GeckoSession::GeckoSession(QObject *parent) : QObject(parent) {}

GeckoSession::~GeckoSession() {
  if (state_ == State::Ready && !stopping_) {
    qCWarning(lcGeckoSession) << "destroyed with a live session; its documents are lost";
    loseSession(generation_, QStringLiteral("adapter-destroyed"));
  }
  stopHost(0);
}

bool GeckoSession::supportsCapability(EngineCapability capability) const {
  switch (capability) {
    case EngineCapability::Navigation:
    case EngineCapability::History:
    case EngineCapability::Popups:
      return true;
    case EngineCapability::PasswordAutofill:
      return supportsLoginFill();
    default:
      return false;
  }
}

bool GeckoSession::claimPresentation(QWidget *owner) {
  if (!owner || (presentationOwner_ && presentationOwner_ != owner)) return false;
  presentationOwner_ = owner;
  return true;
}

void GeckoSession::releasePresentation(QWidget *owner) {
  if (presentationOwner_ == owner) presentationOwner_ = nullptr;
}

qint64 GeckoSession::hostPid() const { return host_ ? host_->pid() : 0; }
bool GeckoSession::hostIsRunning() const { return host_ && host_->isRunning(); }
GeckoHostProcess::StandardFontsResult GeckoSession::standardFonts() const {
  return host_ ? host_->standardFonts() : GeckoHostProcess::StandardFontsResult{};
}
bool GeckoSession::supportsInternalDocuments() const { return ipc_ && ipc_->supportsInternalDocuments(); }
bool GeckoSession::supportsWorkerNetwork() const { return ipc_ && ipc_->supportsWorkerNetwork(); }
bool GeckoSession::supportsPrivacyControls() const { return ipc_ && ipc_->supportsPrivacyControls(); }
bool GeckoSession::supportsPrivacySiteOverrides() const { return ipc_ && ipc_->supportsPrivacySiteOverrides(); }
bool GeckoSession::supportsCookieNotices() const { return ipc_ && ipc_->supportsCookieNotices(); }
bool GeckoSession::supportsPrivacyData() const { return ipc_ && ipc_->supportsPrivacyData(); }
bool GeckoSession::supportsNetworkFilter() const { return ipc_ && ipc_->supportsNetworkFilter(); }
bool GeckoSession::supportsCoreFeatures() const { return ipc_ && ipc_->supportsCoreFeatures(); }
bool GeckoSession::supportsContextMenu() const { return ipc_ && ipc_->supportsContextMenu(); }
bool GeckoSession::supportsContextMenuEdit() const { return ipc_ && ipc_->supportsContextMenuEdit(); }
bool GeckoSession::supportsWebApp() const { return ipc_ && ipc_->supportsWebApp(); }
bool GeckoSession::supportsFullscreen() const { return ipc_ && ipc_->supportsFullscreen(); }
bool GeckoSession::supportsPageOperations() const { return ipc_ && ipc_->supportsPageOperations(); }
bool GeckoSession::supportsTranslationOperations() const { return ipc_ && ipc_->supportsTranslationOperations(); }
bool GeckoSession::supportsAudioEffects() const { return ipc_ && ipc_->supportsAudioEffects(); }
bool GeckoSession::supportsPageTools() const { return ipc_ && ipc_->supportsPageTools(); }
bool GeckoSession::supportsLoginFill() const { return ipc_ && ipc_->supportsLoginFill(); }
bool GeckoSession::supportsPrivateWindows() const { return ipc_ && ipc_->supportsPrivateWindows(); }
bool GeckoSession::supportsLifecycleFreeze() const { return ipc_ && ipc_->supportsLifecycleFreeze(); }
bool GeckoSession::supportsLifecycleDiscard() const { return ipc_ && ipc_->supportsLifecycleDiscard(); }
QString GeckoSession::publishNewTab(const QByteArray &markup,QString *error) {
  const QByteArray hash=QCryptographicHash::hash(markup,QCryptographicHash::Sha256).toHex();
  if(newTabBundles_.contains(hash))return newTabBundles_.value(hash);
  const QByteArray bytes=QJsonDocument(QJsonObject{{"version",1},{"html",QString::fromUtf8(markup)},{"sha256",QString::fromLatin1(hash)}}).toJson(QJsonDocument::Compact);
  if(state_!=State::Ready||bytes.size()>16*1024*1024||newTabBundleBytes_+bytes.size()>32*1024*1024){*error=QStringLiteral("New Tab bundle limit/session");return {};}
  const QString root=runDir_+QStringLiteral("/newtab");
  if(!QFileInfo::exists(root)&&::mkdir(QFile::encodeName(root).constData(),0700)!=0){*error=QStringLiteral("New Tab private directory");return {};}
  if(!privateRoot(root,error))return {};
  const QString id=randomId(32),path=root+QLatin1Char('/')+id+QStringLiteral(".json");
  const int fd=::open(QFile::encodeName(path).constData(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
  if(fd<0){*error=QStringLiteral("New Tab immutable publication");return {};}
  qint64 offset=0;while(offset<bytes.size()){const ssize_t n=::write(fd,bytes.constData()+offset,bytes.size()-offset);if(n<=0)break;offset+=n;}
  const bool ok=offset==bytes.size()&&::fsync(fd)==0;::close(fd);
  if(!ok){*error=QStringLiteral("New Tab publication failed");return {};}
  newTabBundleBytes_+=bytes.size();newTabBundles_.insert(hash,id);return id;
}
QString GeckoSession::windowTag() const { return ipc_ ? ipc_->windowTag() : QString(); }
bool GeckoSession::supportsEmbeddedDisplaySize() const {
  return supportsEmbeddedDisplay() && ipc_ && ipc_->supportsEmbeddedDisplaySize();
}

bool GeckoSession::supportsEmbeddedDisplay() const {
  return embeddedDisplayForTesting_ || (ipc_ && ipc_->supportsEmbeddedDisplay());
}
bool GeckoSession::supportsMultiWindow() const { return ipc_ && ipc_->supportsMultiWindow(); }
bool GeckoSession::supportsTabMove() const { return ipc_ && ipc_->supportsTabMove(); }
QString GeckoSession::primaryWindowId() const { return ipc_ ? ipc_->primaryWindowId() : QString(); }
QStringList GeckoSession::windowIds() const { return openWindows_; }
bool GeckoSession::isWindowOpen(const QString &windowId) const { return ipc_ && ipc_->isWindowTagged(windowId); }
QString GeckoSession::windowTag(const QString &windowId) const { return ipc_ ? ipc_->windowTag(windowId) : QString(); }

GeckoRequest *GeckoSession::createWindow(QString *windowId, bool isPrivate) {
  if (windowId) windowId->clear();
  if (!supportsMultiWindow()) return submit(QStringLiteral("create_window"));  // refused: feature required
  if (isPrivate && !supportsPrivateWindows()) return submit(QStringLiteral("invalid_window"));
  const GeckoIpcServer::WindowIdentity identity = state_ == State::Ready ? ipc_->issueWindow() : GeckoIpcServer::WindowIdentity{};
  if (identity.windowId.isEmpty()) return submit(QStringLiteral("invalid_window"));
  if (windowId) *windowId = identity.windowId;
  // The host waits up to 10 s for the window to load.
  QJsonObject fields{{"windowId", identity.windowId}, {"tag", identity.tag}};
  if (isPrivate) fields.insert(QStringLiteral("private"), true);
  return submit(QStringLiteral("create_window"), fields, 15000);
}

GeckoRequest *GeckoSession::closeWindow(const QString &windowId, bool discard, const QJsonObject &confirmedDocuments) {
  QJsonObject fields{{"windowId", windowId}, {"documents", discard ? confirmedDocuments : documentSnapshot(windowId)}};
  if (discard) fields.insert(QStringLiteral("discard"), true);
  return submit(QStringLiteral("close_window"), fields, 15000);
}

QJsonObject GeckoSession::documentSnapshot(const QString &windowId) const {
  QJsonObject result;
  for (auto *item : views())
    if (item->windowId() == windowId) result.insert(item->tabId(), item->documentId());
  return result;
}
int GeckoSession::protocol() const { return ipc_ ? ipc_->protocol() : 0; }

QList<GeckoHostProcess::ProcessId> GeckoSession::hostProcesses() const {
  return host_ ? host_->descendants() : QList<GeckoHostProcess::ProcessId>{};
}

QList<GeckoSessionView *> GeckoSession::views() const {
  QList<GeckoSessionView *> result;
  for (const auto &id : order_) {
    if (views_.value(id)) result.append(views_.value(id));
  }
  return result;
}

GeckoSessionView *GeckoSession::view(const QString &id) const { return views_.value(id); }

GeckoSessionView *GeckoSession::adopt(const QString &id) {
  if (views_.value(id)) return views_.value(id);
  auto *created = new GeckoSessionView(this, id, generation_);
  views_.insert(id, created);
  order_.append(id);
  return created;
}

bool GeckoSession::start(const Config &config, QString *error) {
  if (host_ && host_->isRunning()) {
    *error = QStringLiteral("host-already-running");
    return false;
  }
  const bool nativeWayland = config.display == GeckoHostProcess::Display::SoftwareWaylandPrototype ||
                             config.display == GeckoHostProcess::Display::IntelGpuWaylandPrototype;
  if (nativeWayland != bool(config.nativeDisplay)) {
    *error = QStringLiteral("native-display-transport-mismatch");
    return false;
  }
  QStringList problems;
  const GeckoValidatedRuntime runtime = GeckoRuntime::validate(config.runtime, &problems);
  if (!runtime.isValid()) {
    *error = problems.join(QStringLiteral("; "));
    return false;
  }
  const QString ipcRoot = config.ipcRoot.isEmpty()
                              ? QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
                              : config.ipcRoot;
  if (!privateRoot(config.runtimeRoot, error) || !privateRoot(ipcRoot, error)) return false;

  if (host_ || ipc_) stopHost(0);
  runtimeRoot_ = QDir::cleanPath(config.runtimeRoot);
  stopping_ = false;
  ++generation_;
  requestNumber_ = 0;
  requestPrefix_ = QStringLiteral("g%1_%2_").arg(generation_).arg(randomId(12));
  state_ = State::Starting;
  views_.clear();
  newTabBundles_.clear(); newTabBundleBytes_ = 0;
  order_.clear();
  activeId_.clear();
  activeByWindow_.clear();
  openWindows_.clear();
  ublockOriginInstalled_ = false;
  ublockOriginUserDisabled_ = false;
  if (ublockOriginActive_) {
    ublockOriginActive_ = false;
    ublockOriginVersion_.clear();
    emit ublockOriginActiveChanged(false);
  } else {
    ublockOriginVersion_.clear();
  }
  // Unique across launches and sessions, even when a pid is reused.
  runDir_ = QStringLiteral("%1/s%2-%3-%4")
                .arg(QDir::cleanPath(config.runtimeRoot))
                .arg(generation_)
                .arg(::getpid(), 0, 16)
                .arg(randomId(8));
  if (::mkdir(QFile::encodeName(runDir_).constData(), 0700) != 0) {
    *error = QStringLiteral("cannot create the run directory %1").arg(runDir_);
    runDir_.clear();
    state_ = State::Stopped;
    return false;
  }

  ipc_ = new GeckoIpcServer(this);
  ipc_->setHelloTimeout(config.helloTimeoutMs);
  ipc_->setNetworkFilterEnabled(config.networkFilter);
  ipc_->setMultiWindowEnabled(config.multiWindow);
  ipc_->setTabMoveEnabled(config.tabMove);
  ipc_->setLoginCaptureEnabled(config.loginCapture);
  const quint64 generation = generation_;
  connect(ipc_, &GeckoIpcServer::messageReceived, this,
          [this, generation](const QJsonObject &message) { receive(generation, message); });
  connect(ipc_, &GeckoIpcServer::sessionClosed, this,
          [this, generation](const QString &why) { loseSession(generation, why); });
  if (!ipc_->listen(QDir::cleanPath(ipcRoot) + QStringLiteral("/dalinira-gecko-") + randomId(16), error)) {
    ipc_->shutdown();
    removeRunDirectory();
    state_ = State::Stopped;
    return false;
  }
  host_ = config.hostFactory ? config.hostFactory(this) : new GeckoHostProcess(this);
  if (!host_) {
    if (error) *error = QStringLiteral("the host factory produced no host");
    ipc_->shutdown();
    removeRunDirectory();
    state_ = State::Stopped;
    return false;
  }
  connect(host_, &GeckoHostProcess::exited, this, [this, generation](int code, QProcess::ExitStatus status) {
    if (generation != generation_) return;
    // After it acknowledged a guarded shutdown, the host quits on its own: an
    // abnormal exit then (a crash while exiting, M3-B8 v12) is unexpected
    // unless DaliNira had to signal it. Reported only; nothing else changes.
    if (state_ == State::Stopping && (status != QProcess::NormalExit || code != 0) && !(host_ && host_->wasSignalled()))
      qCWarning(lcGeckoSession) << "the Gecko host exited abnormally after acknowledging the shutdown: pid"
                                << (host_ ? host_->pid() : 0) << "code" << code << "crashed"
                                << (status == QProcess::CrashExit);
    // Its last replies and events may still be unread: a shutdown ack, a
    // crash report.
    if (ipc_) ipc_->drain();
    loseSession(generation, QStringLiteral("host-exited"));
    if (ipc_) ipc_->shutdown();
    emit hostExited(code, status);
  });
  GeckoHostProcess::Config launch;
  launch.runtime = runtime;
  launch.runDirectory = runDir_;
  launch.socketPath = ipc_->socketPath();
  launch.tokenFile = ipc_->tokenFilePath();
  launch.display = config.display;
  launch.profileDirectory = config.profileDirectory;
  launch.logFile = config.logFile;
  launch.testInput = config.testInput;
  launch.testExtensionXpi = config.testExtensionXpi;
  launch.standardFontsRoot = config.standardFontsRoot;
  nativeDisplay_ = config.nativeDisplay;
  if (nativeDisplay_ && !nativeDisplay_->prepareLaunch(launch, generation_, error)) {
    // A busy transport may belong to another live session. A failed
    // prepare owns nothing; it must not revoke that other session.
    nativeDisplay_.reset();
    ipc_->shutdown();
    removeRunDirectory();
    state_ = State::Stopped;
    return false;
  }
  if (!host_->start(launch, error)) {
    if (nativeDisplay_) nativeDisplay_->stop();
    nativeDisplay_.reset();
    ipc_->shutdown();
    removeRunDirectory();
    state_ = State::Stopped;
    return false;
  }
  // Connections are handled from the event loop, so none is accepted before
  // the expected peer is known (the launched host, or for a jailed host its
  // pinned GRE descendant).
  host_->admitPeer(*ipc_);
  if (nativeDisplay_ && !nativeDisplay_->hostStarted(host_->pid(), generation_, error)) {
    stopHost(0);
    return false;
  }
  qCInfo(lcGeckoSession) << "session" << generation_ << "started host" << hostPid() << "in" << runDir_;
  qCInfo(lcGeckoStartupSession) << "DNG-T host-started" << QDateTime::currentMSecsSinceEpoch() << hostPid();
  return true;
}

GeckoRequest *GeckoSession::submit(const QString &type, QJsonObject fields, int timeoutMs) {
  fields.remove(QStringLiteral("username"));
  fields.remove(QStringLiteral("password"));
  const QString effectiveType = type == QLatin1String("fill_login") ? QStringLiteral("invalid_login_fill") : type;
  auto *request = new GeckoRequest(this);
  request->deadline_ = QDeadlineTimer(qMax(0, timeoutMs));
  request->generation_ = generation_;
  request->id_ = requestPrefix_ + QString::number(++requestNumber_);
  const QString id = request->id_;
  fields.insert(QStringLiteral("type"), effectiveType);
  fields.insert(QStringLiteral("protocol"), GeckoIpcServer::kProtocol);
  fields.insert(QStringLiteral("requestId"), id);
  pending_.insert(id, {request, effectiveType, fields.value(QStringLiteral("tabId")).toString(), fields});
  connect(request, &GeckoRequest::finished, this, [this, id](const QString &status, const QJsonObject &result) {
    qCDebug(lcGeckoSession) << "request" << id << status << result;
    emit requestFinished(id, status, result);
  });
  QTimer::singleShot(0, this, [this, id] {
    if (!pending_.contains(id)) return;  // cancelled while queued: never sent
    const Pending pending = pending_.value(id);
    if (!pending.request) {
      pending_.remove(id);
      return;
    }
    if (pending.request->deadline_.hasExpired()) {
      finish(id, QStringLiteral("timed-out"), {{"code", "deadline-exceeded"}, {"mayHaveApplied", false}});
      return;
    }
    if (pending.request->generation() != generation_ || state_ != State::Ready || !ipc_ || !ipc_->isAuthenticated()) {
      finish(id, QStringLiteral("rejected"), {{"code", "session-not-ready"}});
      return;
    }
    if (pending.type == QLatin1String("present_window") && embeddedDisplayForTesting_ &&
        !presentRepliesForTesting_.isEmpty()) {
      finish(id, presentRepliesForTesting_.takeFirst());
      return;
    }
    if (pending.type == QLatin1String("present_window") && !supportsEmbeddedDisplay()) {
      finish(id, QStringLiteral("rejected"), {{"code", "embedded-display-feature-required"}});
      return;
    }
    if (pending.type == QLatin1String("invalid_login_fill")) {
      finish(id, QStringLiteral("rejected"), {{"code", "invalid-argument"}});
      return;
    }
    if ((pending.type == QLatin1String("create_window") || pending.type == QLatin1String("close_window") ||
         pending.message.contains(QStringLiteral("windowId"))) && !supportsMultiWindow()) {
      finish(id, QStringLiteral("rejected"), {{"code", "multi-window-feature-required"}});
      return;
    }
    if ((pending.type == QLatin1String("move_tab") || pending.type == QLatin1String("test_move_fault")) && !supportsTabMove()) {
      finish(id, QStringLiteral("rejected"), {{"code", "tab-move-feature-required"}});
      return;
    }
    if (pending.type == QLatin1String("invalid_window")) {
      finish(id, QStringLiteral("rejected"), {{"code", "window-limit"}});
      return;
    }
    if (pending_.size() > 256 || pending.type == QLatin1String("invalid_view") ||
        pending.type == QLatin1String("unsupported_deactivate") || pending.type == QLatin1String("invalid_shortcuts")) {
      finish(id, QStringLiteral("rejected"),
             {{"code", pending.type == QLatin1String("unsupported_deactivate") ? "unsupported-independent-surface"
                       : pending.type == QLatin1String("invalid_shortcuts")   ? "invalid-shortcuts"
                                                                              : "invalid-view-or-request-limit"}});
      return;
    }
    if ((pending.type == QLatin1String("load_internal_page") || pending.type == QLatin1String("internal_state") ||
         pending.type == QLatin1String("internal_suggestions") ||
         pending.type == QLatin1String("commit_internal_action") || pending.type == QLatin1String("retire_internal")) && !supportsInternalDocuments()) {
      finish(id,QStringLiteral("rejected"),{{"code","internal-feature-required"}}); return;
    }
    if ((pending.type == QLatin1String("set_lifecycle") || pending.type == QLatin1String("set_view_active")) && !supportsLifecycleFreeze()) {
      finish(id, QStringLiteral("rejected"), {{"code", "lifecycle-feature-required"}});
      return;
    }
    if (pending.type == QLatin1String("web_app_icon") && !supportsWebApp()) {
      finish(id, QStringLiteral("rejected"), {{"code", "web-app-feature-required"}});
      return;
    }
    if (pending.type == QLatin1String("context_menu_edit") && !supportsContextMenuEdit()) {
      finish(id, QStringLiteral("rejected"), {{"code", "context-menu-edit-feature-required"}});
      return;
    }
    if (pending.type == QLatin1String("page_operation") && !supportsPageOperations()) {
      finish(id, QStringLiteral("rejected"), {{"code", "page-operation-feature-required"}});
      return;
    }
    if (pending.type == QLatin1String("page_operation") && pending.message.value(QStringLiteral("operation")).toString().startsWith(QLatin1String("translation-")) && !supportsTranslationOperations()) {
      finish(id, QStringLiteral("rejected"), {{"code", "translation-feature-required"}});
      return;
    }
    if ((pending.type == QLatin1String("save_link") || pending.type == QLatin1String("print_pdf") ||
         pending.type == QLatin1String("print_document") || pending.type == QLatin1String("snapshot") ||
         pending.type == QLatin1String("set_muted") || pending.type == QLatin1String("set_inactive_media") ||
         pending.type == QLatin1String("set_cookie_policy") ||
         pending.type == QLatin1String("set_preferences") ||
         (pending.type == QLatin1String("page_operation") &&
          pending.message.value(QStringLiteral("operation")).toString().startsWith(QLatin1String("reader-")))) &&
        !supportsPageTools()) {
      finish(id, QStringLiteral("rejected"), {{"code", "page-tools-feature-required"}});
      return;
    }
    if (pending.type == QLatin1String("page_operation") && pending.message.value(QStringLiteral("operation")).toString().startsWith(QLatin1String("audio-")) &&
        pending.message.value(QStringLiteral("operation")).toString() != QLatin1String("audio-probe") && !supportsAudioEffects()) {
      finish(id, QStringLiteral("rejected"), {{"code", "audio-feature-required"}});
      return;
    }
    if ((pending.type == QLatin1String("set_zoom") || pending.type == QLatin1String("find") ||
         pending.type == QLatin1String("find_clear") || pending.type == QLatin1String("permission_response")) &&
        !supportsCoreFeatures()) {
      finish(id, QStringLiteral("rejected"), {{"code", "core-feature-required"}});
      return;
    }
    if (pending.type == QLatin1String("network_response") && !supportsNetworkFilter()) {
      finish(id, QStringLiteral("rejected"), {{"code", "network-feature-required"}}); return;
    }
    if (pending.type == QLatin1String("worker_network_response") && !supportsWorkerNetwork()) {
      finish(id, QStringLiteral("rejected"), {{"code", "network-worker-feature-required"}}); return;
    }
    if ((pending.type == QLatin1String("set_privacy_policy") || pending.type == QLatin1String("clear_site_data")) &&
        !supportsPrivacyControls()) {
      finish(id, QStringLiteral("rejected"), {{"code", "privacy-controls-feature-required"}}); return;
    }
    if ((pending.type == QLatin1String("get_site_data_usage") || pending.type == QLatin1String("clear_browsing_data")) &&
        !supportsPrivacyData()) {
      finish(id, QStringLiteral("rejected"), {{"code", "privacy-data-feature-required"}}); return;
    }
    // Its tab-moved is accepted only for this very request.
    if (pending.type == QLatin1String("move_tab"))
      ipc_->expectMove(id, pending.tabId, pending.message.value(QStringLiteral("windowId")).toString());
    // Only emit presentationChanging for windows whose currently presented
    // document can actually be replaced by this command. Background tab
    // operations (create_tab activate=false, close/load/reload on an inactive
    // tab) and idempotent activate_tab on the already-active tab must not arm
    // an empty-document navigation fence that can never see a document change.
    auto activeForWindow = [this](const QString &winId) {
      return supportsMultiWindow() ? activeTabId(winId) : activeTabId();
    };
    const auto *item = view(pending.tabId);
    const QString from = item ? item->windowId() : pending.message.value(QStringLiteral("windowId")).toString();
    if (pending.type == QLatin1String("create_tab")) {
      if (pending.message.value(QStringLiteral("activate")).toBool(true))
        emit presentationChanging(from);
    } else if (pending.type == QLatin1String("activate_tab")) {
      if (item && pending.tabId != activeForWindow(from))
        emit presentationChanging(from);
    } else if (pending.type == QLatin1String("close_window")) {
      emit presentationChanging(from);
    } else if (pending.type == QLatin1String("move_tab")) {
      if (!item || pending.tabId == activeForWindow(from))
        emit presentationChanging(from);
      const QString to = pending.message.value(QStringLiteral("windowId")).toString();
      if (pending.message.value(QStringLiteral("activate")).toBool(true) || activeForWindow(to).isEmpty())
        emit presentationChanging(to);
    } else if (pending.type == QLatin1String("load_url") || pending.type == QLatin1String("load_internal_page") ||
               pending.type == QLatin1String("reload") || pending.type == QLatin1String("back") ||
               pending.type == QLatin1String("forward") || pending.type == QLatin1String("close_tab") ||
               pending.type == QLatin1String("recover_tab")) {
      const bool activeTab = !item || pending.tabId == activeForWindow(from);
      const bool historyBlocked = (pending.type == QLatin1String("back") && item && !item->canGoBack()) ||
                                  (pending.type == QLatin1String("forward") && item && !item->canGoForward());
      if (activeTab && !historyBlocked)
        emit presentationChanging(from);
    }
    if (!ipc_->send(pending.message)) {
      finish(id, QStringLiteral("disconnected"), {{"code", "send-failed"}});
      return;
    }
    pending.request->status_ = QStringLiteral("sent");
    emit requestSent(id);
  });
  QTimer::singleShot(qMax(1, timeoutMs), this, [this, id] {
    if (!pending_.contains(id)) return;
    const auto request = pending_.value(id).request;
    finish(id, QStringLiteral("timed-out"),
           {{"code", "deadline-exceeded"}, {"mayHaveApplied", request && request->status() == QLatin1String("sent")}});
  });
  return request;
}

GeckoRequest *GeckoSession::submitLoginFill(const QString &tabId, const QString &documentId, const QString &origin,
                                            const QString &username, const QString &password, int timeoutMs) {
  auto *request = new GeckoRequest(this);
  request->deadline_ = QDeadlineTimer(qMax(0, timeoutMs));
  request->generation_ = generation_;
  request->id_ = requestPrefix_ + QString::number(++requestNumber_);
  const QString id = request->id_;
  // Pending metadata intentionally omits username and password.
  const QJsonObject redacted{{QStringLiteral("type"), QStringLiteral("fill_login")},
                             {QStringLiteral("protocol"), GeckoIpcServer::kProtocol},
                             {QStringLiteral("requestId"), id},
                             {QStringLiteral("tabId"), tabId},
                             {QStringLiteral("documentId"), documentId},
                             {QStringLiteral("origin"), origin}};
  pending_.insert(id, {request, QStringLiteral("fill_login"), tabId, redacted});
  connect(request, &GeckoRequest::finished, this, [this, id](const QString &status, const QJsonObject &result) {
    qCDebug(lcGeckoSession) << "request" << id << status << result;
    emit requestFinished(id, status, result);
  });
  QString userCopy = username;
  QString passCopy = password;
  QTimer::singleShot(0, this, [this, id, userCopy = std::move(userCopy), passCopy = std::move(passCopy)]() mutable {
    const auto wipeSecrets = [userPtr = &userCopy, passPtr = &passCopy] {
      userPtr->fill(QChar());
      userPtr->clear();
      passPtr->fill(QChar());
      passPtr->clear();
    };
    if (!pending_.contains(id)) {
      wipeSecrets();
      return;
    }
    const Pending pending = pending_.value(id);
    if (!pending.request) {
      pending_.remove(id);
      wipeSecrets();
      return;
    }
    if (pending.request->deadline_.hasExpired()) {
      wipeSecrets();
      finish(id, QStringLiteral("timed-out"), {{"code", "deadline-exceeded"}, {"mayHaveApplied", false}});
      return;
    }
    if (pending.request->generation() != generation_ || state_ != State::Ready || !ipc_ || !ipc_->isAuthenticated()) {
      wipeSecrets();
      finish(id, QStringLiteral("rejected"), {{"code", "session-not-ready"}});
      return;
    }
    if (pending_.size() > 256) {
      wipeSecrets();
      finish(id, QStringLiteral("rejected"), {{"code", "invalid-view-or-request-limit"}});
      return;
    }
    if (!supportsLoginFill()) {
      wipeSecrets();
      finish(id, QStringLiteral("rejected"), {{"code", "login-fill-feature-required"}});
      return;
    }
    const QString docId = pending.message.value(QStringLiteral("documentId")).toString();
    const QString expectedOrigin = pending.message.value(QStringLiteral("origin")).toString();
    const QUrl originUrl(expectedOrigin, QUrl::StrictMode);
    const bool validOrigin = !expectedOrigin.isEmpty() && originUrl.isValid() &&
        originUrl.scheme() == QLatin1String("https") && !originUrl.host().isEmpty() &&
        originUrl.userInfo().isEmpty() && (originUrl.path().isEmpty() || originUrl.path() == QLatin1String("/")) &&
        !originUrl.hasQuery() && !originUrl.hasFragment() &&
        expectedOrigin == QStringLiteral("https://") + QString::fromLatin1(QUrl::toAce(originUrl.host().toLower())) +
                              (originUrl.port() > 0 && originUrl.port() != 443 ? QLatin1Char(':') + QString::number(originUrl.port()) : QString());
    auto *targetView = view(pending.tabId);
    if (!targetView || docId.isEmpty() || targetView->documentId() != docId || !validOrigin ||
        userCopy.isEmpty() || userCopy.size() > 1024 || passCopy.isEmpty() || passCopy.size() > 4096) {
      wipeSecrets();
      finish(id, QStringLiteral("rejected"),
             {{"code", targetView && !docId.isEmpty() && targetView->documentId() != docId ? "stale-document" : "invalid-argument"}});
      return;
    }
    QJsonObject wire = pending.message;
    wire.insert(QStringLiteral("username"), userCopy);
    wire.insert(QStringLiteral("password"), passCopy);
    wipeSecrets();
    const bool sent = ipc_->send(wire);
    wire.insert(QStringLiteral("username"), QString());
    wire.insert(QStringLiteral("password"), QString());
    wire.remove(QStringLiteral("username"));
    wire.remove(QStringLiteral("password"));
    if (!sent) {
      finish(id, QStringLiteral("disconnected"), {{"code", "send-failed"}});
      return;
    }
    pending.request->status_ = QStringLiteral("sent");
    emit requestSent(id);
  });
  QTimer::singleShot(qMax(1, timeoutMs), this, [this, id] {
    if (!pending_.contains(id)) return;
    const auto request = pending_.value(id).request;
    finish(id, QStringLiteral("timed-out"),
           {{"code", "deadline-exceeded"}, {"mayHaveApplied", request && request->status() == QLatin1String("sent")}});
  });
  return request;
}

GeckoRequest *GeckoSession::createView(const QUrl &url, bool activate, const QString &windowId, const QJsonObject &audioBootstrap) {
  QJsonObject fields{{QStringLiteral("activate"), activate}};
  if (!audioBootstrap.isEmpty() && supportsAudioEffects()) fields.insert(QStringLiteral("audioBootstrap"), audioBootstrap);
  if (!url.isEmpty()) fields.insert(QStringLiteral("url"), url.toString());
  // With several windows, every new tab names its window (the host refuses
  // one that is not open); without, a window is refused here.
  if (!windowId.isEmpty() || supportsMultiWindow())
    fields.insert(QStringLiteral("windowId"), windowId.isEmpty() ? primaryWindowId() : windowId);
  return submit(QStringLiteral("create_tab"), fields);
}

GeckoRequest *GeckoSession::listViews() { return submit(QStringLiteral("list_tabs")); }

GeckoRequest *GeckoSession::setShortcuts(const QStringList &shortcuts) {
  const bool valid = shortcuts.size() <= 256 && std::all_of(shortcuts.cbegin(), shortcuts.cend(), [](const QString &shortcut) {
    return GeckoIpcServer::isValidShortcut(shortcut);
  });
  if (!valid) return submit(QStringLiteral("invalid_shortcuts"));
  return submit(QStringLiteral("set_shortcuts"), {{QStringLiteral("shortcuts"), QJsonArray::fromStringList(shortcuts)}});
}

GeckoRequest *GeckoSession::shutdown(bool discard, const QJsonObject &confirmedDocuments) {
  QJsonObject fields{{QStringLiteral("documents"), discard ? confirmedDocuments : documentSnapshot()}};
  if (discard) fields.insert(QStringLiteral("discard"), true);
  return submit(QStringLiteral("shutdown"), fields);
}

QJsonObject GeckoSession::documentSnapshot() const {
  QJsonObject result;
  for (auto *item : views()) result.insert(item->tabId(), item->documentId());
  return result;
}

void GeckoSession::finish(const QString &id, const QString &status, const QJsonObject &result) {
  const Pending pending = pending_.take(id);
  if (pending.request) pending.request->complete(status, result);
}

bool GeckoSession::cancel(const QString &id) {
  if (!pending_.contains(id) || !pending_.value(id).request) return false;
  const bool sent = pending_.value(id).request->status() == QLatin1String("sent");
  finish(id, QStringLiteral("cancelled"), {{"code", "cancelled"}, {"mayHaveApplied", sent}});
  // A command still queued at the host is dropped there; one already
  // applied is not rolled back.
  if (sent && ipc_ && ipc_->isAuthenticated()) {
    ipc_->send({{"type", "cancel_request"},
                {"protocol", GeckoIpcServer::kProtocol},
                {"requestId", requestPrefix_ + QString::number(++requestNumber_)},
                {"targetRequestId", id}});
  }
  return true;
}

void GeckoSession::receive(quint64 generation, const QJsonObject &message) {
  if (generation != generation_ || state_ == State::Disconnected || state_ == State::Stopped) {
    qCDebug(lcGeckoSession) << "ignored an event of generation" << generation << message.value(QStringLiteral("type"));
    return;
  }
  const QString type = message.value(QStringLiteral("type")).toString();
  const QString id = message.value(QStringLiteral("tabId")).toString();
  if (type == QLatin1String("tab-created")) {
    auto *item = adopt(id);
    // The IPC server checked that the window is open and the tab new.
    item->windowId_ = message.value(QStringLiteral("windowId")).toString();
    item->update(message);
    emit viewCreated(item, message.value(QStringLiteral("source")).toString());
  } else if (type == QLatin1String("active-tab-changed")) {
    // Every window has its own selected tab (the IPC server checked that
    // the tab is in that window); the other windows keep theirs.
    const QString windowId = message.value(QStringLiteral("windowId")).toString();
    activeId_ = id;
    activeByWindow_.insert(windowId, id);
    for (auto *item : views()) {
      if (item->windowId() == windowId && item->lifecycleState() != GeckoSessionView::State::Crashed)
        item->transition(item->tabId() == id ? GeckoSessionView::State::Active : GeckoSessionView::State::Inactive);
    }
    emit activeViewChanged(view(id));
  } else if (type == QLatin1String("tab-closed")) {
    auto *closed = view(id);
    views_.remove(id);
    order_.removeAll(id);
    if (closed) {
      closed->transition(GeckoSessionView::State::Closed);
      emit viewClosed(closed);
    }
    for (const auto &requestId : pending_.keys()) {
      if (pending_.value(requestId).tabId == id && pending_.value(requestId).type != QLatin1String("close_tab"))
        finish(requestId, QStringLiteral("rejected"), {{"code", "view-closed"}});
    }
  } else if (type == QLatin1String("state")) {
    if (auto *item = view(id)) item->update(message);
  } else if (type == QLatin1String("progress")) {
    if (auto *item = view(id)) {
      emit item->loadProgress(qRound(message.value(QStringLiteral("value")).toDouble() * 100));
      if (message.value(QStringLiteral("phase")).toString() == QLatin1String("stop"))
        emit item->loadFinished(message.value(QStringLiteral("ok")).toBool());
    }
  } else if (type == QLatin1String("content-crashed")) {
    if (auto *item = view(id)) {
      item->transition(GeckoSessionView::State::Crashed);
      emit item->webProcessTerminated(1);
    }
  } else if (type == QLatin1String("session-state-lost")) {
    if (auto *item = view(id)) emit item->stateLost(message.value(QStringLiteral("reason")).toString());
  } else if (type == QLatin1String("recovered")) {
    if (auto *item = view(id)) {
      QJsonObject recovered = item->snapshot();
      recovered.insert(QStringLiteral("contentPid"), message.value(QStringLiteral("contentPid")));
      recovered.insert(QStringLiteral("url"), message.value(QStringLiteral("url")));
      recovered.insert(QStringLiteral("crashed"), false);
      recovered.insert(QStringLiteral("loading"), false);
      item->update(recovered);
      item->transition(activeByWindow_.value(item->windowId()) == id ? GeckoSessionView::State::Active
                                                                     : GeckoSessionView::State::Inactive);
    }
  } else if (type == QLatin1String("view-close-requested")) {
    if (auto *item = view(id)) emit item->windowCloseRequested();
  } else if (type == QLatin1String("shortcut")) {
    if (view(id))
      emit shortcutPressed(id, message.value(QStringLiteral("shortcut")).toString(), message.value(QStringLiteral("repeat")).toBool());
  } else if (type == QLatin1String("network-request")) {
    // A request DaliNira cannot parse cannot be judged: blocked (fails
    // closed), and the session and every other tab keep running.
    const bool judgeable = isGeckoPageWebUrl(message.value(QStringLiteral("url")).toString()) &&
                           isGeckoPageWebUrl(message.value(QStringLiteral("firstPartyUrl")).toString());
    if (!judgeable && !reportedUnparsedRequest_) {
      reportedUnparsedRequest_ = true;
      qCWarning(lcGeckoSession) << "blocking Gecko requests whose URL Qt cannot parse";
    }
    if (auto *item = judgeable ? view(id) : nullptr) item->deliverPolicyRequest(message);
    else submit(QStringLiteral("network_response"), {{"tabId", id}, {"networkId", message.value("networkId")},
                {"action", "block"}, {"redirectUrl", ""}});
  } else if (type == QLatin1String("worker-network-request")) {
    // A worker's request: decided by GeckoBackend using the site policy;
    // with nobody to decide, or a URL Qt cannot parse, it is blocked.
    static const QMetaMethod decide = QMetaMethod::fromSignal(&GeckoSession::workerNetworkRequested);
    const bool judgeable = isGeckoPageWebUrl(message.value(QStringLiteral("url")).toString()) &&
                           isGeckoPageWebUrl(message.value(QStringLiteral("firstPartyUrl")).toString());
    if (judgeable && isSignalConnected(decide)) emit workerNetworkRequested(message);
    else submit(QStringLiteral("worker_network_response"), {{"networkId", message.value("networkId")},
                {"action", "block"}, {"redirectUrl", ""}});
  } else if (type == QLatin1String("favicon")) {
    if (auto *item = view(id))
      item->receiveIcon(message.value(QStringLiteral("documentId")).toString(),
                        QByteArray::fromBase64(message.value(QStringLiteral("png")).toString().toLatin1()));
  } else if (type == QLatin1String("find-result")) {
    if (auto *item = view(id))
      emit item->findResult(message.value(QStringLiteral("documentId")).toString(),
                            message.value(QStringLiteral("findSequence")).toInteger(),
                            message.value(QStringLiteral("current")).toInt(), message.value(QStringLiteral("total")).toInt());
  } else if (type == QLatin1String("context-menu") &&
             message.value(QStringLiteral("kind")).toString() == QLatin1String("editable")) {
    // context-menu-edit-v1 (the IPC server validated the exact shape).
    const QJsonObject edit = message.value(QStringLiteral("edit")).toObject();
    int flags = 0;
    if (edit.value(QStringLiteral("undo")).toBool()) flags |= dalinira::engine::EditCanUndo;
    if (edit.value(QStringLiteral("cut")).toBool()) flags |= dalinira::engine::EditCanCut;
    if (edit.value(QStringLiteral("copy")).toBool()) flags |= dalinira::engine::EditCanCopy;
    if (edit.value(QStringLiteral("delete")).toBool()) flags |= dalinira::engine::EditCanDelete;
    if (edit.value(QStringLiteral("selectAll")).toBool()) flags |= dalinira::engine::EditCanSelectAll;
    if (auto *item = view(id))
      emit item->editableContextMenuRequested(message.value(QStringLiteral("documentId")).toString(),
                                              message.value(QStringLiteral("menuId")).toString(), flags,
                                              QPoint(message.value(QStringLiteral("x")).toInt(),
                                                     message.value(QStringLiteral("y")).toInt()));
  } else if (type == QLatin1String("context-menu")) {
    // A link Qt cannot parse is offered as the page it is on.
    const QString spec = message.value(QStringLiteral("linkUrl")).toString();
    const QString reported = message.value(QStringLiteral("kind")).toString();
    const bool link = reported == QLatin1String("link") && isGeckoPageWebUrl(spec);
    const QString kind = reported == QLatin1String("link") && !link ? QStringLiteral("page") : reported;
    if (auto *item = view(id))
      emit item->contextMenuRequested(message.value(QStringLiteral("documentId")).toString(), kind,
                                      link ? QUrl(spec, QUrl::TolerantMode) : QUrl(),
                                      link ? message.value(QStringLiteral("linkText")).toString() : QString(),
                                      message.value(QStringLiteral("selectionText")).toString(),
                                      QPoint(message.value(QStringLiteral("x")).toInt(), message.value(QStringLiteral("y")).toInt()));
  } else if (type == QLatin1String("web-app")) {
    // web-app-v1 (the IPC server validated the exact shape).
    dalinira::engine::WebAppManifest app;
    if (message.value(QStringLiteral("installable")).toBool()) {
      app.installable = true;
      app.name = message.value(QStringLiteral("name")).toString().trimmed();
      app.startUrl = QUrl(message.value(QStringLiteral("startUrl")).toString(), QUrl::StrictMode);
      const QString scope = message.value(QStringLiteral("scope")).toString();
      if (!scope.isEmpty()) app.scope = QUrl(scope, QUrl::StrictMode);
      app.iconUrl = QUrl(message.value(QStringLiteral("iconUrl")).toString(), QUrl::StrictMode);
      app.manifestId = QUrl(message.value(QStringLiteral("manifestId")).toString(), QUrl::StrictMode);
      const QString color = message.value(QStringLiteral("themeColor")).toString();
      if (!color.isEmpty()) app.themeColor = QColor(color);
    }
    if (auto *item = view(id)) emit item->webAppReported(message.value(QStringLiteral("documentId")).toString(), app);
  } else if (type == QLatin1String("login-form-detected")) {
    if (auto *item = view(id)) {
      emit item->loginFormDetected(message.value(QStringLiteral("documentId")).toString(),
                                   message.value(QStringLiteral("origin")).toString());
    }
  } else if (type == QLatin1String("login-field-focus")) {
    if (auto *item = view(id)) {
      emit item->loginFieldFocusChanged(
          message.value(QStringLiteral("documentId")).toString(),
          message.value(QStringLiteral("origin")).toString(),
          message.value(QStringLiteral("focused")).toBool(),
          QPoint(message.value(QStringLiteral("x")).toInt(), message.value(QStringLiteral("y")).toInt()),
          message.value(QStringLiteral("height")).toInt());
    }
  } else if (type == QLatin1String("login-submitted")) {
    if (auto *item = view(id)) {
      const QString docId = message.value(QStringLiteral("documentId")).toString();
      const QString origin = message.value(QStringLiteral("origin")).toString();
      QString username = message.value(QStringLiteral("username")).toString();
      QString password = message.value(QStringLiteral("password")).toString();
      emit item->loginSubmitted(docId, origin, username, password);
      username.fill(QChar());
      password.fill(QChar());
    }
  } else if (type == QLatin1String("fullscreen")) {
    if (auto *item = view(id)) emit item->fullScreenChanged(message.value(QStringLiteral("fullscreen")).toBool());
  } else if (type == QLatin1String("permission-request")) {
    // A request no browser tab can answer would wait forever: denied at once.
    const QString permissionId = message.value(QStringLiteral("permissionId")).toString();
    static const QMetaMethod requested = QMetaMethod::fromSignal(&GeckoSessionView::permissionRequested);
    auto *item = view(id);
    if (item && item->isSignalConnected(requested) && isGeckoPageWebUrl(message.value(QStringLiteral("origin")).toString())) {
      emit item->permissionRequested(permissionId, message.value(QStringLiteral("kind")).toString(),
                                     QUrl(message.value(QStringLiteral("origin")).toString()),
                                     message.value(QStringLiteral("documentId")).toString());
    } else {
      submit(QStringLiteral("permission_response"),
             {{"tabId", id}, {"permissionId", permissionId}, {"grant", false}, {"remember", false}});
    }
  } else if (type == QLatin1String("permission-cancelled")) {
    if (auto *item = view(id)) emit item->permissionCancelled(message.value(QStringLiteral("permissionId")).toString());
  } else if (type == QLatin1String("download-request")) {
    if (view(id)) emit downloadRequested(id, message);
  } else if (type == QLatin1String("download-blocked")) {
    if (view(id)) emit downloadBlocked(id, message.value(QStringLiteral("reason")).toString());
  } else if (type == QLatin1String("window-tagged")) {
    // The first window makes the session ready; with multi-window-v1 every
    // window opens with its tag.
    const QString windowId = message.value(QStringLiteral("windowId")).toString();
    const bool first = !supportsMultiWindow() || windowId == primaryWindowId();
    if (supportsMultiWindow()) openWindows_.append(windowId);
    if (first) {
      qCInfo(lcGeckoStartupSession) << "DNG-T session-ready" << QDateTime::currentMSecsSinceEpoch();
      state_ = State::Ready;
      emit ready();
    }
    if (supportsMultiWindow()) emit windowOpened(windowId);
  } else if (type == QLatin1String("tab-moved")) {
    // A move DaliNira asked for, from the tab's window (the IPC server checked).
    if (auto *item = view(id)) {
      const QString from = message.value(QStringLiteral("fromWindowId")).toString();
      const QString windowId = message.value(QStringLiteral("windowId")).toString();
      item->windowId_ = windowId;
      if (activeByWindow_.value(from) == id) activeByWindow_.remove(from);
      emit item->windowChanged(windowId);
      emit viewMoved(item, from, windowId);
    }
  } else if (type == QLatin1String("window-closed")) {
    // Its tabs were reported closed first (checked by the IPC server).
    const QString windowId = message.value(QStringLiteral("windowId")).toString();
    openWindows_.removeAll(windowId);
    activeByWindow_.remove(windowId);
    emit windowClosed(windowId, message.value(QStringLiteral("reason")).toString());
  } else if (type == QLatin1String("content-painted")) {
    const QString windowId = message.value(QStringLiteral("windowId")).toString();
    const QString documentId = message.value(QStringLiteral("documentId")).toString();
    const int width = qRound(message.value(QStringLiteral("width")).toDouble());
    const int height = qRound(message.value(QStringLiteral("height")).toDouble());
    qCDebug(lcGeckoSession) << "content-painted" << windowId << documentId << width << height;
    emit contentPainted(windowId, documentId, QSize(width, height));
  } else if (type == QLatin1String("extension-action")) {
    if (auto *item = view(id)) item->extensionAction_ = message;
  } else if (type == QLatin1String("extension-state")) {
    if (message.value(QStringLiteral("id")).toString() == QLatin1String("uBlock0@raymondhill.net")) {
      const bool active = message.value(QStringLiteral("active")).toBool();
      const QString version = message.value(QStringLiteral("version")).toString();
      const bool changed = (ublockOriginActive_ != active);
      ublockOriginInstalled_ = message.value(QStringLiteral("installed")).toBool();
      ublockOriginUserDisabled_ = message.value(QStringLiteral("userDisabled")).toBool();
      ublockOriginActive_ = active;
      ublockOriginVersion_ = active ? version : QString();
      if (changed) emit ublockOriginActiveChanged(active);
    }
  } else if (type == QLatin1String("extension-update")) {
    qCInfo(lcGeckoSession) << "extension-update" << message.value(QStringLiteral("state")).toString() << message.value(QStringLiteral("availableVersion")).toString();
    emit ublockOriginUpdate(message.value(QStringLiteral("state")).toString(),
                            message.value(QStringLiteral("currentVersion")).toString(),
                            message.value(QStringLiteral("availableVersion")).toString(),
                            message.value(QStringLiteral("error")).toString());
  } else if (type == QLatin1String("extensions-list")) {
    const QJsonArray list = message.value(QStringLiteral("extensions")).toArray();
    if (extensions_ != list) {
      extensions_ = list;
      emit extensionsChanged(extensions_);
    }
  } else if (type == QLatin1String("tracker-blocked")) {
    emit trackerBlocked(id,
                        message.value(QStringLiteral("site")).toString(),
                        message.value(QStringLiteral("category")).toString(),
                        message.value(QStringLiteral("count")).toInt(1));
  }

  if (type == QLatin1String("ack") || type == QLatin1String("error") ||
      (type == QLatin1String("tabs-list") && message.contains(QStringLiteral("requestId")))) {
    const QString requestId = message.value(QStringLiteral("requestId")).toString();
    if (!pending_.contains(requestId)) {
      // Cancelled, timed out or of an earlier session: dropped before any UI.
      qCDebug(lcGeckoSession) << "dropped a stale reply" << requestId << type;
      return;
    }
    const Pending expected = pending_.value(requestId);
    const QString command = message.value(QStringLiteral("command")).toString();
    if ((type == QLatin1String("tabs-list") && expected.type != QLatin1String("list_tabs")) ||
        (type != QLatin1String("tabs-list") && command != expected.type) ||
        (!expected.tabId.isEmpty() && message.value(QStringLiteral("tabId")).toString() != expected.tabId) ||
        (expected.type == QLatin1String("close_tab") &&
         (type == QLatin1String("ack") || message.value(QStringLiteral("code")) == QLatin1String("beforeunload-confirmation-required")) &&
         (expected.message.value(QStringLiteral("documentId")).toString().isEmpty() ||
          message.value(QStringLiteral("documentId")) != expected.message.value(QStringLiteral("documentId")))) ||
        (expected.type == QLatin1String("present_window") && type == QLatin1String("ack") &&
         message.value(QStringLiteral("windowId")) != expected.message.value(QStringLiteral("windowId"))) ||
        (expected.type == QLatin1String("create_window") && type == QLatin1String("ack") &&
         (message.value(QStringLiteral("windowId")) != expected.message.value(QStringLiteral("windowId")) ||
          !isWindowOpen(message.value(QStringLiteral("windowId")).toString()) ||
          !view(message.value(QStringLiteral("tabId")).toString()) ||
          view(message.value(QStringLiteral("tabId")).toString())->windowId() != message.value(QStringLiteral("windowId")).toString())) ||
        (expected.type == QLatin1String("move_tab") && type == QLatin1String("ack") &&
         (message.value(QStringLiteral("windowId")) != expected.message.value(QStringLiteral("windowId")) ||
          message.value(QStringLiteral("documentId")) != expected.message.value(QStringLiteral("documentId")) ||
          !view(expected.tabId) || view(expected.tabId)->windowId() != expected.message.value(QStringLiteral("windowId")).toString())) ||
        (expected.type == QLatin1String("close_window") &&
         (type == QLatin1String("ack") || message.value(QStringLiteral("code")) == QLatin1String("beforeunload-confirmation-required")) &&
         (message.value(QStringLiteral("windowId")) != expected.message.value(QStringLiteral("windowId")) ||
          message.value(QStringLiteral("documents")) != expected.message.value(QStringLiteral("documents")) ||
          (type == QLatin1String("ack") &&
           ipc_->windowState(message.value(QStringLiteral("windowId")).toString()) != GeckoIpcServer::WindowState::Closed))) ||
        (expected.type == QLatin1String("shutdown") &&
         (type == QLatin1String("ack") || message.value(QStringLiteral("code")) == QLatin1String("beforeunload-confirmation-required")) &&
         message.value(QStringLiteral("documents")) != expected.message.value(QStringLiteral("documents"))) ||
        (expected.type == QLatin1String("fill_login") && type == QLatin1String("ack") &&
         (message.value(QStringLiteral("data")).toObject().value(QStringLiteral("documentId")) !=
              expected.message.value(QStringLiteral("documentId")) ||
          !message.value(QStringLiteral("data")).toObject().value(QStringLiteral("filled")).toBool()))) {
      finish(requestId, QStringLiteral("rejected"), {{"code", "invalid-reply"}});
      return;
    }
    if (expected.request && expected.request->deadline_.hasExpired()) {
      finish(requestId, QStringLiteral("timed-out"), {{"code", "deadline-exceeded"}, {"mayHaveApplied", true}});
      return;
    }
    if (type == QLatin1String("ack") && expected.type == QLatin1String("shutdown")) {
      stopping_ = true;
      state_ = State::Stopping;
    }
    // The observed state first: a callback may open a modal loop, and a newer
    // operation inside it must not be overwritten by this older reply.
    emit eventReceived(message);
    finish(requestId, type == QLatin1String("error") ? QStringLiteral("rejected") : QStringLiteral("completed"), message);
    return;
  }
  emit eventReceived(message);
}

void GeckoSession::loseSession(quint64 generation, const QString &reason, bool keepDisplayUntilHostStops) {
  if (generation != generation_ || state_ == State::Disconnected || state_ == State::Stopped) return;
  state_ = State::Disconnected;
  ublockOriginInstalled_ = false;
  ublockOriginUserDisabled_ = false;
  if (ublockOriginActive_) {
    ublockOriginActive_ = false;
    ublockOriginVersion_.clear();
    emit ublockOriginActiveChanged(false);
  } else {
    ublockOriginVersion_.clear();
  }
  if (nativeDisplay_ && !keepDisplayUntilHostStops && reason != QLatin1String("adapter-destroyed") &&
      !(stopping_ && host_ && host_->isRunning()))
    nativeDisplay_->stop();
  lostViews_ = {};
  for (auto *item : views()) {
    QJsonObject snapshot = item->snapshot();
    snapshot.insert(QStringLiteral("tabId"), item->tabId());
    lostViews_.append(snapshot);
    item->transition(GeckoSessionView::State::Lost);
    if (!stopping_) emit item->stateLost(reason);
  }
  for (const auto &id : pending_.keys()) {
    const auto request = pending_.value(id).request;
    finish(id, QStringLiteral("disconnected"),
           {{"code", "session-lost"},
            {"stateLost", !stopping_},
            {"mayHaveApplied", request && request->status() == QLatin1String("sent")}});
  }
  if (!stopping_) {
    qCWarning(lcGeckoSession) << "session" << generation_ << "lost:" << reason;
    emit sessionStateLost(lostViews_, reason);
    emit disconnected(reason);
  }
}

bool GeckoSession::cancelStartup() {
  if (state_ != State::Starting || !views_.isEmpty()) return false;
  // Revoke IPC before waiting on the process tree, so a late ready event
  // cannot resurrect a cancelled startup.
  stopping_ = true;
  state_ = State::Stopping;
  if (ipc_) ipc_->shutdown();
  const QJsonObject cleanup = stopHost(1000);
  return !hostIsRunning() && state_ == State::Stopped &&
         cleanup.value(QStringLiteral("leftoversKilled")).toArray().isEmpty();
}

QJsonObject GeckoSession::stopHost(int graceMs) {
  if (state_ == State::Ready && !stopping_) return {{"how", "refused-live-session"}, {"requiresShutdown", true}};
  stopping_ = true;
  QJsonObject result;
  if (host_) result = host_->stop(graceMs);
  if (nativeDisplay_) nativeDisplay_->stop();
  nativeDisplay_.reset();
  if (ipc_) ipc_->shutdown();
  loseSession(generation_, QStringLiteral("stopped"));
  state_ = State::Stopped;
  if (ipc_) {
    ipc_->deleteLater();
    ipc_ = nullptr;
  }
  if (host_) {
    host_->deleteLater();
    host_ = nullptr;
  }
  removeRunDirectory();
  return result;
}

QJsonObject GeckoSession::forceStopHost(const QString &reason, int graceMs) {
  if (state_ == State::Ready || state_ == State::Starting) {
    // Revoke document and IPC state immediately. stopHost() tears down the
    // compositor after terminating the client, avoiding a live Wayland disconnect.
    loseSession(generation_, reason.isEmpty() ? QStringLiteral("force-stopped") : reason,
                /*keepDisplayUntilHostStops=*/true);
  }
  stopping_ = true;
  return stopHost(graceMs);
}

void GeckoSession::removeRunDirectory() {
  if (runDir_.isEmpty()) return;
  const QString directory = runDir_;
  runDir_.clear();
  // Only the directory start() made: directly in the runtime root, a real
  // directory of this user (QDir::removeRecursively does not follow links).
  struct stat st {};
  if (QFileInfo(directory).path() != runtimeRoot_ ||
      ::lstat(QFile::encodeName(directory).constData(), &st) != 0 || !S_ISDIR(st.st_mode) ||
      st.st_uid != ::getuid()) {
    qCWarning(lcGeckoSession) << "left the run directory alone:" << directory;
    return;
  }
  if (!QDir(directory).removeRecursively()) qCWarning(lcGeckoSession) << "could not remove" << directory;
}

}  // namespace dalinira::engine
