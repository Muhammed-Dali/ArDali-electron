#pragma once

// Stage 1 prototype of the native Wayland presentation path (engine-free; not
// part of the product build, not used by BrowserWindow; the X11 embedder stays
// the product path). See docs/research/gecko/STABLE-STARTUP-WAYLAND-AUDIT-*.
//
// A private, nested Wayland compositor inside the DaliNira Qt process. The
// Gecko host (stock GTK Wayland backend) connects only to this endpoint; its
// "DNG-HOST <tag>" xdg_toplevel is presented by a GeckoWaylandPageWindow
// (a QWindow placed in the page area through QWidget::createWindowContainer).
//
// Endpoint: <runtime directory>/<socket name> (+ ".lock"), where the
// directory must be a real directory owned by this uid with mode 0700.
// Admission: a connection is accepted only when its peer (SO_PEERCRED +
// SO_PEERPIDFD, taken by the kernel at connect()) has our uid and is a
// registered host process (by default; a descendant only by the explicit
// HostOrDescendant opt-in). Until admitted, a client sees no globals; a
// refused client gets a protocol error at once and is disconnected on the
// next event-loop turn, before it can create any object but wl_registry.
//
// Re-entrancy: every signal of this class (and of GeckoWaylandPageWindow) is
// emitted queued, from the event loop, never from inside a libwayland
// callback. A connected slot may call shutdown() or delete a page. (The
// internal SeatKeyboard::focusChanged is synchronous and is connected only
// by page windows, which neither delete objects nor shut down from it.)
//
// Globals an admitted client sees: wl_compositor, wl_subcompositor, wl_shm,
// DaliNira's wl_seat (Qt's stays hidden), its host's wl_output(s), xdg_wm_base,
// zxdg_decoration_manager_v1, org_kde_kwin_server_decoration_manager (Server
// mode: GTK3/Gecko draw no client-side decoration), wp_viewporter,
// wp_fractional_scale_manager_v1, and an inert wl_data_device_manager (no
// offer, no transfer; Qt's real one stays hidden).

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QSize>
#include <QString>
#include <functional>
#include <limits>
#include <memory>
#include <unordered_map>

#include <wayland-server-core.h>  // wl_protocol_logger_type (an enum: no forward declaration)

#include "gecko_wayland_admission.h"
#include "gecko_wayland_applied_commit.h"
#include "gecko_wayland_dmabuf.h"
#include "gecko_wayland_dmabuf_importer.h"
#include "gecko_wayland_keyboard.h"

struct wl_client;
struct wl_display;
struct wl_global;
struct wl_listener;
struct wl_resource;

class QWaylandCompositor;
class QMimeData;
class QWaylandOutput;
class QWaylandSurface;
class QWindow;
class QWaylandXdgShell;
class QWaylandXdgSurface;
class QWaylandXdgToplevel;
class QWaylandXdgPopup;
class QWaylandXdgDecorationManagerV1;
class QWaylandViewporter;

namespace dalinira::engine::wayland {

class FractionalScaleManager;
class LinuxDmabufServer;
class ClipboardBroker;
class TextInputServer;
class SessionKeyboard;
class GeckoWaylandPageWindow;
class HostBootstrapOutput;
struct CreatedBox;
struct SubsurfaceWatch;

// Which host display window a page presents: the same identity rule as the
// X11 embedder (host pid + random "DNG-HOST <tag>" title), bound to the
// session generation and the window id DaliNira issued.
struct SurfaceBinding {
  qint64 hostPid = 0;
  QString tag;
  quint64 generation = 0;
  QString windowId;
};

// What a page knows of the real keyboard when no session keyboard is
// available (X11, offscreen): the keys held as seen by the key events of the
// browser window it is in (cleared when the keyboard focus leaves that
// window, i.e. before a release can happen elsewhere), and the X11-style
// state of the last such event (QKeyEvent::nativeModifiers: Lock 0x02,
// Mod2/NumLock 0x10).
struct KeyboardHint {
  QList<quint32> heldEvdev;
  quint32 nativeModifiers = 0;
  bool haveNativeModifiers = false;
};

class GeckoWaylandCompositor : public QObject {
  Q_OBJECT

 public:
  struct Options {
    QString runtimeDirectory;                 // must exist: ours, 0700
    QString socketName = QStringLiteral("dng-wl");
    // HostOrDescendant is a documented, weaker opt-in (see AdmissionPolicy).
    AdmissionPolicy policy = AdmissionPolicy::HostProcessOnly;
    // AllowWeakerWithoutPidfd is an explicit opt-in for kernels without
    // SO_PEERPIDFD; every such admission is logged as a warning.
    PidfdRequirement pidfd = PidfdRequirement::Required;
    int maxClientsPerHost = 8;
    int maxSurfacesPerClient = 256;
    int maxToplevelsPerClient = 16;
    QSize maxBufferSize{16384, 16384};        // per dimension, buffer pixels
    qint64 maxBufferPixels = qint64(8192) * 8192;
    // All snapshots, retained scenes, transient copies and presentation
    // allocation peaks for one client, reserved before allocation. Snapshot
    // overflow disconnects the client; presentation overflow quarantines its
    // page. Default overall budget: 512 MiB.
    qint64 maxCopyBytesPerClient = qint64(2) * 8192 * 8192 * 4;
    // wp_fractional_scale_manager_v1; without it a client only has the
    // integer wl_output scale (buffer_scale = ceil(DPR), downsampled here).
    bool offerFractionalScale = true;
    // org_kde_kwin_server_decoration_manager in Server mode: what GTK3 and
    // Gecko (gdk_wayland_display_prefers_ssd) read to draw no client-side
    // title bar or shadow. Off only to show what a client does without it.
    bool offerServerDecoration = true;
    // The brokered clipboard (ClipboardBroker) between the page that has
    // the keyboard and the desktop clipboard. Off: the inert endpoint (GTK's
    // seat prerequisite only; nothing is ever transferred).
    bool brokerClipboard = true;
    // zwp_text_input_v3 (input methods) for the client with the keyboard.
    bool offerTextInput = true;
    // The keymap every client gets (see SeatKeyboard). With all names and the
    // text empty and followSessionKeyboard set, the session's own keymap is
    // used whenever Qt is a Wayland client (SessionKeyboard), else
    // xkbcommon's defaults (XKB_DEFAULT_LAYOUT/VARIANT/OPTIONS, else "us").
    SeatKeyboard::Keymap keymap;
    bool followSessionKeyboard = true;
    // zwp_linux_dmabuf_v1 (v4) for admitted clients. OFF by default: only
    // the separately authorized native GPU mode turns it on, passing the
    // native importer's exact negotiation (GeckoWaylandGpuDevice formats and
    // render node), never client hints. With it on and the configuration
    // invalid, start() fails (no silent shm-only fallback). Buffers created
    // through it are owned descriptors only: not imported or presented here
    // (the page counts them as unsupported until the GPU path exists).
    struct Dmabuf {
      bool enabled = false;
      QVector<DmaBufFormat> formats;
      quint64 mainDevice = 0;  // dev_t of the importer's render node
      int maxBuffersPerClient = 32;
    } dmabuf;
  };

  explicit GeckoWaylandCompositor(QObject *parent = nullptr);
  ~GeckoWaylandCompositor() override;

  // Verifies the directory (lstat: a directory, not a symlink, owner = our
  // uid, mode exactly 0700) and the socket path, then listens. Never calls
  // into QtWaylandCompositor (which aborts the process on a failed bind)
  // unless the path is known to be usable. A <socket> + <socket>.lock pair
  // left by a compositor that died is reclaimed only when both are ours
  // (regular lock file, socket inode, our uid, no symlinks) and the lock is
  // provably not held (flock(LOCK_EX | LOCK_NB) succeeds, the same lock
  // libwayland takes for the display's lifetime); anything else fails
  // closed. A failed start() leaves no file behind.
  bool start(const Options &options, QString *why);
  bool isRunning() const { return compositor_ != nullptr; }
  QString socketPath() const { return socketPath_; }
  // Disconnects every client, detaches every page window, destroys the
  // display (libwayland unlinks the socket and its lock file) and checks
  // that neither is left. Idempotent; the destructor calls it. Nothing of
  // the session carries over to a later start(): the host registry and
  // generations, bound tags and per-surface state are cleared here, the
  // counters when start() runs.
  void shutdown();

  static bool verifyPrivateDirectory(const QString &path, QString *why);

  // The global filter's interface rule, without the per-client state: a
  // client that is not admitted sees nothing; an admitted one sees only the
  // allow-listed interfaces. wl_output is further limited to the outputs of
  // the client's own host's live pages (see globalFilter).
  static bool interfaceVisible(bool admitted, const char *interfaceName, bool offerFractionalScale);
  // Per-dimension and total buffer limits (Options).
  bool withinBufferLimits(const QSize &bufferSize) const;
  // Committed page buffers by kind (diagnostics, counters()): a page window
  // reports each commit it receives, before it accepts or rejects it.
  enum class FrameKind { Shm, Dmabuf, Unsupported };
  void noteFrameCommit(FrameKind kind) {
    ++(kind == FrameKind::Shm ? shmCommits_ : kind == FrameKind::Dmabuf ? dmabufCommits_ : unsupportedCommits_);
  }
  // GL presentation outcome of a page window frame (GPU transport).
  enum class GlFrame { Direct, Composed, Failed };
  void noteGlFrame(GlFrame kind, const QString &why = {}) {
    ++(kind == GlFrame::Direct ? glDirectFrames_ : kind == GlFrame::Composed ? glComposedFrames_ : glFailedFrames_);
    if (!why.isEmpty()) glLastWhy_ = why;
  }
  // Why a GL frame was composed on the CPU instead of drawn directly.
  void noteGlComposeReason(const QString &reason) { ++glComposeReasons_[reason]; }

  // Admission registry. A newer generation for a pid revokes the pages of
  // older generations (their surfaces are unpresented: surfaceLost "stale").
  // A connection belongs to the generation current when it was admitted: it
  // can never claim a tag issued for a later generation.
  bool registerHost(qint64 pid, quint64 startTime, quint64 generation, QString *why,
                    const QString &expectedExecutable = QString(), int maxDescendantDepth = 2);
  // Supplies a host-scoped monitor before GTK/Qt initializes, before any
  // display tag/page exists. It carries no surface or input authority.
  bool createHostBootstrapOutput(qint64 pid, qreal scale, QString *why);
  // Disconnects the host's clients and revokes its pages.
  void unregisterHost(qint64 pid);
  quint64 currentGeneration(qint64 pid) const;

  // A pre-connected client end (socketpair, CLOEXEC) for WAYLAND_SOCKET,
  // admitted for `hostPid` without a credential check: whoever holds the fd
  // is the client. Counts against maxClientsPerHost. -1 on failure.
  int createPreconnectedClient(qint64 hostPid, QString *why);

  // The page window that will present the host display window with this
  // binding (empty until the host maps it). Refused (nullptr) for an
  // unregistered host, a stale generation, a malformed or reused tag, or a
  // window id already expected in this generation. The page window is a
  // QWindow for QWidget::createWindowContainer: whoever embeds it owns it.
  GeckoWaylandPageWindow *expectSurface(const SurfaceBinding &binding, QString *why);
  // The page for (generation, window id), nullptr when stale or unknown.
  GeckoWaylandPageWindow *page(quint64 generation, const QString &windowId, QString *why) const;

  QWaylandCompositor *waylandCompositor() const { return compositor_; }
  const Options &options() const { return options_; }
  FractionalScaleManager *fractionalScale() const { return fractional_.get(); }
  // The seat clients see (keymap, keyboard focus); nullptr while stopped.
  SeatKeyboard *seatKeyboard() const { return keyboard_.get(); }
  wl_display *display() const;
  QJsonObject counters() const;
  // Events DaliNira sends on its own initiative (configure, input, focus,
  // frame callbacks) sit in the client's buffer until the display is
  // flushed: flush on the next event-loop turn (never inside a libwayland
  // callback, where a failed flush could destroy the client being served).
  void scheduleFlush();
  QStringList hiddenGlobals() const { return hiddenGlobals_; }
  // The GPU copy device page windows import dmabuf commits through
  // (Options::dmabuf). Without one, a dmabuf commit is counted as
  // unsupported and never read. Not owned: it must outlive every page
  // window and the compositor (the native GPU mode owns the real device;
  // the test suite a fake one).
  void setDmabufImportDevice(DmabufCommitImporter::Device *device) { dmabufImportDevice_ = device; }
  DmabufCommitImporter::Device *dmabufImportDevice() const { return dmabufImportDevice_; }
  TextInputServer *textInput() const { return textInput_.get(); }
  ClipboardBroker *clipboard() const { return clipboard_.get(); }
  // Runs a page -> desktop drag of `data` (owned by the callee) and returns
  // the action the desktop took (Qt::IgnoreAction: not dropped). Unset: the
  // page window runs QDrag::exec. The suite sets one: QDrag cannot run
  // under the offscreen platform.
  using DesktopDragSink = std::function<Qt::DropAction(QWindow *page, QMimeData *data)>;
  void setDesktopDragSink(DesktopDragSink sink) { desktopDragSink_ = std::move(sink); }
  const DesktopDragSink &desktopDragSink() const { return desktopDragSink_; }

#ifdef DNG_WL_TEST_HOOKS
  // Test hooks: compiled only into dng_gecko_wayland_testhooks, the library
  // the suite links (CMake defines DNG_WL_TEST_HOOKS for it alone); the
  // product-style dng_gecko_wayland has none (checked at build time by
  // cmake/check_no_test_hooks.cmake).
  void setMaxBufferPixelsForTesting(qint64 pixels);
  void setMaxCopyBytesForTesting(qint64 bytes) { options_.maxCopyBytesPerClient = bytes; }
  void setSnapshotAuditForTesting(bool enabled) { snapshotAudit_ = enabled; }
  bool snapshotAuditForTesting() const { return snapshotAudit_; }
  // A refused client normally gets its protocol error at once, before any of
  // its requests is dispatched. With a grace period the error is skipped and
  // the client is destroyed after `ms`, so a test can watch the global
  // filter hide everything from a connected, refused client.
  void setRefusalGraceForTesting(int ms);
  // wl_shm advertises only ARGB8888/XRGB8888; a test adds another format so
  // the compositor's own format check (not libwayland's) can be exercised.
  void advertiseShmFormatForTesting(quint32 format);
#endif

 signals:
  void clientAdmitted(qint64 pid, qint64 hostPid);
  void clientRefused(qint64 pid, const QString &why);
  void clientGone(qint64 pid, bool admitted, bool hadSurface);
  void surfaceAvailable(quint64 generation, const QString &windowId);
  void surfaceRefused(qint64 pid, const QString &title, const QString &why);
  void surfaceLost(quint64 generation, const QString &windowId, const QString &why);
  void popupDismissed(qint64 pid);

 private:
  struct ClientRecord;
  struct HostEntry {
    quint64 startTime = 0;
    quint64 generation = 0;
    QString expectedExecutable;
    int maxDescendantDepth = 2;
  };
  struct ToplevelState {
    QPointer<QWaylandXdgToplevel> toplevel;
    QPointer<QWaylandXdgSurface> xdgSurface;
    wl_client *client = nullptr;
    enum class State { Pending, Bound, Refused } state = State::Pending;
  };

  static void onClientCreated(wl_listener *listener, void *data);
  static void onClientDestroyed(wl_listener *listener, void *data);
  static bool globalFilter(const wl_client *client, const wl_global *global, void *data);

  void admit(wl_client *client);
  void refuseLater(wl_client *client, const QString &why);
  void destroyClient(wl_client *client, const QString &why);
  ClientRecord *record(const wl_client *client) const;
  void handleSurfaceCreated(QWaylandSurface *surface);
  void handleToplevel(QWaylandXdgToplevel *toplevel, QWaylandXdgSurface *xdgSurface);
  void handlePopup(QWaylandXdgPopup *popup, QWaylandXdgSurface *xdgSurface);
  void evaluateToplevel(QWaylandXdgToplevel *toplevel);
  void refuseToplevel(ToplevelState &state, const QString &title, const QString &why);
  void checkBuffer(QWaylandSurface *surface);
  void revokePages(qint64 hostPid, quint64 belowGeneration, const QString &why);
  void forgetPage(GeckoWaylandPageWindow *page);
  bool outputVisibleTo(const wl_global *global, const ClientRecord &client) const;
  void watchSubsurface(QWaylandSurface *child, QWaylandSurface *parent);
  void releaseSubsurface(QWaylandSurface *child);
  static void onSubsurfaceDestroyed(wl_listener *listener, void *data);
  static void onProtocolMessage(void *data, enum wl_protocol_logger_type direction,
                                const struct wl_protocol_logger_message *message);
  quint32 globalName(const wl_global *global) const;
  quint32 probeNextGlobalName();
  static void onNameClientDestroyed(wl_listener *listener, void *data);
  // Runs `fn` on the next event-loop turn (dropped if this object is gone):
  // how every signal leaves a libwayland callback.
  void post(std::function<void()> fn);

  // For GeckoWaylandPageWindow.
  friend class GeckoWaylandPageWindow;
  friend class PageOutput;
  friend class HostBootstrapOutput;
  void notifySurfaceLost(const SurfaceBinding &binding, const QString &why);
  void rejectBuffer(QWaylandSurface *surface, const QString &why);
  // Every keyboard focus change of a page goes through here: leave first,
  // then a fresh keyboard state (no pressed key, modifiers 0), then enter
  // (SeatKeyboard::setFocus).
  // `hint`: the page's view of the real keyboard, used when no session
  // keyboard is available (see KeyboardHint).
  bool setSeatKeyboardFocus(QWaylandSurface *surface, const KeyboardHint &hint);
  bool setSeatKeyboardFocus(QWaylandSurface *surface) { return setSeatKeyboardFocus(surface, KeyboardHint()); }
  SeatKeyboard::FocusState keyboardFocusState(const KeyboardHint &hint) const;
  // The held-key picture of one browser window (top-level), updated by the
  // key events every page of that window and the window itself receive, and
  // cleared when the keyboard focus leaves the window.
  void noteKeyEvent(const QObject *topLevel, const QKeyEvent &event);
  KeyboardHint keyboardHint(const QObject *topLevel) const { return hints_.value(topLevel); }
  // Owned-copy budget per client (Options::maxCopyBytesPerClient): reserve
  // before allocating a copy that replaces `replacedBytes` with `newBytes`.
  bool reserveCopyBytes(const wl_client *client, quint64 serial, qint64 replacedBytes, qint64 newBytes, QString *why);
  void releaseCopyBytes(const wl_client *client, quint64 serial, qint64 bytes);
  quint64 clientSerial(const wl_client *client) const;
  void resetCounters();
  // A page output's wl_output global is identified by its global name:
  // QtWaylandCompositor's public API does not expose an output's wl_global.
  // The name is predicted with a throw-away probe global right before the
  // output's initialize() and confirmed with another right after (exactly
  // one global created in between); an unconfirmed output is visible to no
  // client (fail closed).
  void beginOutputInit(const QObject *output, qint64 hostPid);
  void endOutputInit(const QObject *output);
  void forgetOutput(const QObject *output);

  Options options_;
  QString socketPath_;
  QWaylandCompositor *compositor_ = nullptr;
  std::unique_ptr<AppliedCommitIndex> appliedIndex_ = std::make_unique<AppliedCommitIndex>();
  QWaylandXdgShell *xdgShell_ = nullptr;
  QWaylandXdgDecorationManagerV1 *decorations_ = nullptr;
  QWaylandViewporter *viewporter_ = nullptr;
  std::unique_ptr<FractionalScaleManager> fractional_;
  std::unique_ptr<CreatedBox> createdListener_;
  std::unordered_map<const wl_client *, std::unique_ptr<ClientRecord>> clients_;
  QHash<qint64, HostEntry> hosts_;
  qint64 preconnectHost_ = 0;   // set while creating a pre-connected client
  QHash<QWaylandXdgToplevel *, ToplevelState> toplevels_;
  QList<QPointer<GeckoWaylandPageWindow>> pages_;
  QSet<QString> usedTags_;
  QStringList hiddenGlobals_;
  QHash<qint64, QWaylandOutput *> bootstrapOutputs_;
  wl_global *nullSelectionGlobal_ = nullptr;  // GTK seat prerequisite; never transfers data
  wl_global *frameSealGlobal_ = nullptr;  // dng_frame_seal_manager_v1, admitted host only
  // Options::dmabuf only; destroyed in shutdown() after every client.
  std::unique_ptr<LinuxDmabufServer> dmabuf_;
  std::unique_ptr<ClipboardBroker> clipboard_;
  std::unique_ptr<TextInputServer> textInput_;  // Options::offerTextInput  // Options::brokerClipboard; owns nullSelectionGlobal_ then
  DmabufCommitImporter::Device *dmabufImportDevice_ = nullptr;
  DesktopDragSink desktopDragSink_;
  wl_global *kdeDecorationGlobal_ = nullptr;  // GTK3 server-side decoration negotiation; suppresses CSD titlebar
  // Visibility is fixed for an output's lifetime (host pid + start time), so
  // a client that was announced an output also gets its global_remove.
  struct OutputSlot {
    const QObject *output = nullptr;  // compared only, never dereferenced
    qint64 hostPid = 0;
    quint64 hostStartTime = 0;
    quint32 name = 0;
    bool confirmed = false;
  };
  QList<OutputSlot> outputs_;
  std::unordered_map<wl_resource *, std::unique_ptr<SubsurfaceWatch>> subsurfaces_;
  struct wl_protocol_logger *requestLogger_ = nullptr;
  int subsurfacesUnmapped_ = 0;
  int copyBudgetRejections_ = 0;
  qint64 shmCommits_ = 0, dmabufCommits_ = 0, unsupportedCommits_ = 0;
  qint64 glDirectFrames_ = 0, glComposedFrames_ = 0, glFailedFrames_ = 0;
  QString glLastWhy_;
  QMap<QString, qint64> glComposeReasons_;
  int inertSelections_ = 0;
  std::unique_ptr<SeatKeyboard> keyboard_;  // the seat clients see (Qt's is hidden)
  std::unique_ptr<SessionKeyboard> session_;  // the session's keyboard (Wayland session only)
  QHash<const QObject *, KeyboardHint> hints_;  // per browser window (key compared only)
  QString sessionKeyboardWhy_;
  // In-process client used only as the `client` argument of
  // wl_global_get_name() (see globalName()); never admitted, no registry.
  wl_client *nameClient_ = nullptr;
  int nameClientPeer_ = -1;
  std::unique_ptr<CreatedBox> nameClientListener_;
  bool creatingNameClient_ = false;
  mutable bool nameLookup_ = false;
  // Set for the whole of shutdown(): libwayland callbacks that run while the
  // display is torn down (client and surface destruction) only clean up,
  // and a nested shutdown() is a no-op.
  bool shuttingDown_ = false;
  bool flushQueued_ = false;
  // Always present (same class layout with and without DNG_WL_TEST_HOOKS);
  // only the test-hooks build can set it and only it reads it.
  int refusalGraceMs_ = 0;
  bool snapshotAudit_ = false;  // accessed only in the separately built test-hook library

  // counters
  int admitted_ = 0;
  int glxtestAdmitted_ = 0;
  int refused_ = 0;
  int surfacesRefused_ = 0;
  int clientsGone_ = 0;
  int popupsDismissed_ = 0;
  int popupsDone_ = 0;
  int popupsAdopted_ = 0;
  int popupGrabs_ = 0;
  // xdg_surface.get_popup seen in the request log just before Qt creates the
  // popup (same dispatch): the new xdg_popup's object id, for its grab.
  const wl_client *pendingPopupClient_ = nullptr;
  quint32 pendingPopupId_ = 0;
  int oversizedBuffers_ = 0;
  int staleEndpointsReclaimed_ = 0;
  int filterCallsUnadmitted_ = 0;
  int globalsShownUnadmitted_ = 0;
  int outputNameMismatches_ = 0;
  QString lastRefusal_;
};

}  // namespace dalinira::engine::wayland
