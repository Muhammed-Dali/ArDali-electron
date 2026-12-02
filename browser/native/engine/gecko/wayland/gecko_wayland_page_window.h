#pragma once

// Stage 1 prototype: the presentation object of the native Wayland path.
//
// A QWindow placed in the page area through QWidget::createWindowContainer,
// so the page stays a native child window of the browser's top level on both
// backends (X11: the adopted foreign window; Wayland: this window, which Qt
// on Wayland turns into a wl_subsurface of the top level) and the existing
// native-overlay stacking rules carry over.
//
// It composites the bound host toplevel's surface tree (the root surface and
// its wl_subsurfaces, e.g. GTK's MozContainer subsurface) into its own
// backing store: shm buffers only, on the CPU, no GL needed. Zero-copy
// (dmabuf/EGL) is a Stage 2 item: either import the client's dmabuf as a
// texture (QWaylandBufferRef::toOpenGLTexture with a GL/RHI page window), or
// forward it to the parent compositor as a subsurface of this window.
//
// Client memory: a committed shm buffer is validated (format ARGB8888 or
// XRGB8888, stride >= width * 4, both dimensions within the compositor's
// limits, the client's owned copies within maxCopyBytesPerClient) and
// copied into a QImage DaliNira owns, at commit time, inside
// wl_shm_buffer_begin_access()/end_access(). Rendering (gecko_wayland_frame)
// sees only those copies; a client that attaches, rewrites or destroys a
// buffer after the commit cannot change what is presented. A buffer failing
// any check is never copied: the client is disconnected.
//
// Invariants Stage 2 must keep (the copy path's safety rests on them):
//  1. Every captureCommit() caller runs inside a libwayland dispatch of the
//     surface's client (today: wl_surface.commit -> redraw, and addNode()
//     from xdg_toplevel.set_title / wl_subcompositor.get_subsurface). After a
//     faulted access libwayland has posted an error to that client, and the
//     client is destroyed when the dispatch returns, before any render, so
//     the zero-filled copy is never presented. A caller outside a dispatch
//     must destroy the client itself after a faulted access (there is no
//     public way to ask libwayland whether the access faulted, so: always,
//     or never call it outside a dispatch).
//  2. The process must not install its own SIGBUS handler after the
//     compositor started: libwayland installs one on the first
//     begin_access() and stops working ("will not work properly") if
//     another replaces it (a crash reporter, a sanitizer runtime).
//  3. The #error guard in gecko_wayland_frame.cpp is checked at the top and
//     at the end of that file; it protects only that translation unit:
//     keep rendering code there.
//  4. The QtWaylandCompositor workarounds are version-bound and must be
//     re-checked on every Qt upgrade: wl_subsurface.destroy is ignored by
//     Qt 6.12 (observed with a protocol logger, see GeckoWaylandCompositor).
//     Since 2026-11-15 the wl_seat/wl_keyboard clients see are DaliNira's
//     (gecko_wayland_keyboard.h), not QWaylandKeyboard: no Qt private API.
//  5. Copies run on the GUI thread, only for committed damage. The first
//     buffer and size/format/viewport-mapping changes initialize the whole
//     owned snapshot. A separately compiled test-hook diagnostic can compare
//     the full SHM reference inside protected access; product builds cannot.
//     Not off-thread: wl_shm_buffer_end_access() posts the protocol error of
//     a faulted access itself, and libwayland's server API is not
//     thread-safe; full-frame cost waits for the dmabuf/GL path (README).
//  6. Nothing is presented, no input is routed and no keyboard focus is
//     given (a focusEmbedded() stays pending, see checkGate()) until the
//     client acked a configure of this page (every page configure carries `maximized`;
//     Qt's own initial configure does not). Content committed before the
//     binding (a toplevel that mapped at its own default size and got its
//     "DNG-HOST" title later) is presented only from the first commit whose
//     window geometry has the page size.
//
// Configure: xdg_toplevel size = this window's logical size (window
// geometry), states = maximized (+ activated while the page holds the
// keyboard: re-sent whenever the seat's keyboard focus enters or leaves this
// page, e.g. when another page takes it); scale = this window's device pixel
// ratio, sent as the integer wl_output scale (ceil) and as
// wp_fractional_scale_v1 (1/120 units). The wl_output of a page has a
// constant model string and is visible only to clients of the page's host.
// Frame callbacks are sent only after a frame was actually presented while
// the window is exposed: a hidden page throttles the client. A hidden page
// drops the keyboard and forwards no key.
//
// Keys: before a key reaches the client, a caller-supplied filter (the
// browser chrome's shortcuts: Ctrl+W/T/L, ...) may consume it. A key whose
// press was consumed never yields a forwarded release, and a forwarded
// press always gets its release forwarded while the page keeps the keyboard
// (the filter is asked about presses only). The pairing bookkeeping ends
// with every keyboard leave (focus to the chrome or another page, hide,
// detach): a release that went elsewhere never swallows a later press.
// Every focus change goes through GeckoWaylandCompositor::setSeatKeyboardFocus
// (SeatKeyboard::setFocus): leave to every wl_keyboard of the old client, a
// fresh xkb state, enter (no held key) + modifiers to every wl_keyboard of the
// new one (GDK's and the Gecko host's own). Auto-repeat events are not
// forwarded (Wayland clients repeat on their own from wl_keyboard.repeat_info).
//
// All signals are emitted queued (from the event loop): a slot may delete
// this window or shut the compositor down.

#include <QImage>
#include <QJsonObject>
#include <QMap>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QVariant>
#include <QWindow>
#include <functional>
#include <memory>
#include <vector>

#include "gecko_wayland_compositor.h"

class QBackingStore;
class QKeyEvent;
class QWaylandOutput;
class QWaylandSeat;
class QWaylandSurface;
class QWaylandView;
class QWaylandClient;
class QWaylandXdgSurface;
class QWaylandXdgPopup;
class QInputMethodEvent;
class QMimeData;
class QWaylandXdgToplevel;
class QWidget;
struct wl_client;

namespace dalinira::engine::wayland {
struct DmaBufBuffer;
class GeckoWaylandGlPresenter;  // gecko_wayland_gl_presenter.h (GPU builds only)

class GeckoWaylandPageWindow : public QWindow {
  Q_OBJECT

 public:
  ~GeckoWaylandPageWindow() override;

  // Returns true to consume the key press (it is not sent to the client).
  // Called only for presses (not auto-repeats) while the page holds the
  // keyboard. Default (unset): every key is forwarded.
  using KeyFilter = std::function<bool(const QKeyEvent &)>;
  void setKeyFilter(KeyFilter filter) { keyFilter_ = std::move(filter); }

  SurfaceBinding binding() const { return binding_; }
  bool hasSurface() const { return root() != nullptr; }
  bool isStale() const { return stale_; }
  // Idempotent fail-closed teardown when the outer Wayland display disconnects:
  // stops timers, marks GL presenter display-lost (releasing held DMA-BUF FDs
  // without touching dead EGL surfaces), detaches from internal compositor,
  // and blocks all further expose/resize/render/scale calls on the dead proxy.
  void markOuterDisplayLost(const QString &reason = {});
  bool isOuterDisplayLost() const noexcept { return outerDisplayLost_; }
  QWaylandSurface *rootSurface() const;
  std::optional<AppliedCommit> appliedCommit(QWaylandSurface *surface = nullptr) const;

  // Same shape as GeckoX11Embedder.
  bool ownsKeyboardFocus() const;
  bool focusEmbedded();
  void focusQt(QWidget *owner);
  void setClickToFocus(bool enabled) { clickFocus_ = enabled; }
  // Document-host contract, opt-in by its presentation adapter: a surface
  // that covered the viewport continues to cover it during asynchronous
  // root/subsurface resize commits. Partial overlays keep their relative
  // geometry; pointer coordinates use the same transform as composition.
  void setResizeContentToViewport(bool enabled);
  // Document frame-readiness quarantine: retain the previous scene, block
  // input and bound the wait. Legacy content-painted IPC cannot certify a
  // commit; without a trusted protocol the deadline invalidates presentation.
  void armContentReadinessFence(const QSize &targetSize, const QString &documentId = QString());
  void notifyContentReady(const QSize &targetSize = QSize(), const QString &documentId = QString());
  // Cancelling an unverified fence invalidates the binding; never promotes
  // an arbitrary new snapshot into a coherent document scene.
  void disarmContentReadinessFence();
  // Fail closed when the IPC document/window identity changes. Reattachment
  // requires a newly issued binding; an old surface cannot regain authority.
  void invalidateContent(const QString &why);
  bool isAwaitingContentReady() const { return awaitingContentReady_; }
  // A navigation fence armed before its document was known (presentationChanging
  // for back/forward/load/reload): only a documentId can ever lift it.
  bool isAwaitingUnknownDocument() const {
    return awaitingContentReady_ && fenceRequiresDocument_ && fenceDocumentId_.isEmpty();
  }
  // The broker's view of the active document (identity unchanged, not
  // loading). Only ever a further precondition for a renderer seal: it can
  // delay lifting the fence, never lift it.
  void setDocumentSettled(bool settled);
  // A document change: input stops, the last coherent frame stays, and only
  // a seal after the new document settled lifts the fence (bounded).
  void armDocumentFence(const QString &documentId);
  // The presented tab changed while a fence retains the scene: the retained
  // frame is parked as `fromTab`'s last certified frame, and `toTab`'s own
  // parked frame (or nothing) is retained until `toTab` is certified, so a
  // tab switch never shows another tab's picture.
  void switchRetainedTab(const QString &fromTab, const QString &toTab, bool fromIsNewTab = false,
                         bool toIsNewTab = false);
  // The presented tab is a New Tab page that has no retained frame of its
  // own yet: retain the last certified New Tab frame (same page, same
  // background) until this one is certified, instead of an empty page.
  void retainNewTabTemplate();
  // New Tab customisation (background, theme, cards) changed: every saved
  // New Tab template is outdated and is never shown again.
  static void invalidateNewTabTemplates();
  // Nothing can be shown until the client acks a page configure. While the
  // page is presented (exposed) that wait is bounded by this (ms, <= 0: no
  // bound); then presentationFailed() is emitted (also, without waiting,
  // when the client keeps committing without an ack).
  void setAckTimeout(int ms) { ackWaitMs_ = ms; }
  // Whether the client acked a page configure (and, for content committed
  // before the binding, committed at the page size): presented, input routed.
  bool isPresentable() const { return gateOpen_; }
  bool hasPresentationFailed() const { return presentationFailed_; }
  // The embedder's rule whether a pending keyboard request may still
  // complete when the gate opens (default: the platform focus is still on
  // this page).
  void setFocusIntent(std::function<bool()> stillWanted) { focusIntent_ = std::move(stillWanted); }
  // Content frames composed from a client buffer/geometry of another size
  // than the page (clipped or padded): 0 unless the client lags a resize.
  int misSizedFrames() const { return misSizedFrames_; }
  int fencedFrames() const { return fencedFrames_; }
  // A keyboard request waits for the gate (see focusEmbedded()).
  bool hasPendingFocus() const { return wantKeyboard_ && !gateOpen_; }

  // The last frame presented, in device pixels (devicePixelRatio set).
  QImage presentedFrame() const { return frame_; }
  qreal effectiveScale() const { return devicePixelRatio(); }
  int frameCallbacksSent() const { return frameCallbacksSent_; }
  int framesPresented() const { return framesPresented_; }
  int commits() const { return commits_; }
  int configuresSent() const { return configuresSent_; }
  QSize lastConfigureSize() const { return lastConfigureSize_; }
  bool lastConfigureActivated() const { return lastConfigureActivated_; }
  // Test hooks: shm copies made at commit time, and client-buffer accesses
  // attempted while render() ran (must stay 0).
  int shmCopies() const { return shmCopies_; }
  qint64 copiedBytes() const { return copiedBytes_; }
  int bufferAccessesDuringRender() const { return bufferAccessesDuringRender_; }
  QJsonObject inspect() const;

 signals:
  void contentReady();            // first frame with client content
  void presentable();             // the gate opened (see isPresentable())
  void presentationFailed(const QString &why);  // the gate will not open
  void surfaceLost(const QString &why);
  void embeddedClicked();
  void popupsDismissed();
  void configured(const QSize &size, bool activated);
  void framePresented(const QImage &frame);

 protected:
  bool event(QEvent *event) override;
  void exposeEvent(QExposeEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;
  void mousePressEvent(QMouseEvent *event) override;
  void mouseReleaseEvent(QMouseEvent *event) override;
  void mouseMoveEvent(QMouseEvent *event) override;
  void wheelEvent(QWheelEvent *event) override;
  void keyPressEvent(QKeyEvent *event) override;
  void keyReleaseEvent(QKeyEvent *event) override;
  void focusOutEvent(QFocusEvent *event) override;
  bool eventFilter(QObject *watched, QEvent *event) override;

 private:
  friend class GeckoWaylandCompositor;
  GeckoWaylandPageWindow(GeckoWaylandCompositor *compositor, const SurfaceBinding &binding);

  struct Node {
    QPointer<QWaylandSurface> surface;
    std::unique_ptr<QWaylandView> view;  // seat focus and wl_surface.enter only; never read for pixels
    Node *parent = nullptr;
    QPoint position;  // relative to the parent surface
    // Snapshot of the last accepted commit (compositor-owned).
    QImage content;
    QRectF source;       // content pixels
    QSizeF destination;  // logical
    bool viewportContent = false;  // observed covering the document viewport
    QImage coherentContent;
    QRectF coherentSource;
    QSizeF coherentDestination;
    int snapshotDifferences = 0;  // diagnostic test-hook build only
    bool snapshotAudited = false;
    bool lastCopyFull = false;
    bool forceFullCopy = false;
    int capturedAtCommit = 0;  // commits_ when this node's applied copy was taken
    quint64 sealFrameSeen = 0;
    int sealSeenAtCommit = 0;  // commits_ when that seal's buffer was copied  // damage of a deferred (synchronized) commit is unknown
    QRect lastCopiedBounds;
    // The surface's client, for the per-client owned-copy budget.
    const wl_client *client = nullptr;
    quint64 clientSerial = 0;
    qint64 contentBytes = 0;
    qint64 coherentBytes = 0;
    std::optional<AppliedCommit> applied;
    bool popup = false;  // an xdg_popup surface (top layer, input grab)
  };
  struct PopupEntry {
    QPointer<QWaylandXdgPopup> popup;
    QPointer<QWaylandXdgSurface> xdgSurface;
    Node *node = nullptr;
    Node *parent = nullptr;
    QRect geometry;  // configured, relative to the parent's window geometry
    quint32 objectId = 0;  // the xdg_popup's protocol id (for its grab)
    bool grabbed = false;
  };
  std::vector<PopupEntry> popups_;  // stacking order (nested popups after their parent)
  static constexpr int kMaxPopups = 8;
  int popupsShown_ = 0;
  int popupsDismissedByClick_ = 0;
  int popupsRefused_ = 0;

  void attachToplevel(QWaylandXdgToplevel *toplevel, QWaylandXdgSurface *xdgSurface);
  bool adoptSubsurface(QWaylandSurface *child, QWaylandSurface *parent);
  // xdg_popup of this page's toplevel (or of one of its popups), same
  // client: positioned inside the page area and drawn as the top layer.
  // false: not this page's (the compositor dismisses it).
  bool adoptPopup(QWaylandXdgPopup *popup, QWaylandXdgSurface *xdgSurface, quint32 objectId = 0);
  // xdg_popup.grab of (client, xdg_popup id): that popup takes the keyboard
  // while this page has it. false: not one of this page's popups.
  bool popupGrabRequested(const wl_client *client, quint32 objectId);
  // The surface that gets this page's keyboard: the topmost grabbing popup,
  // else the root surface.
  QWaylandSurface *keyboardTarget() const;
  // After popups changed: the keyboard follows keyboardTarget() if this page
  // has it (or wants it and lost it with a destroyed popup).
  void retargetKeyboard(bool hadKeyboard = false);
  // Qt input method bridge (zwp_text_input_v3 of the focused page client).
  bool textInputActive() const;
  // Drag and drop inside this page's client (ClipboardBroker drives it).
  bool dragAllowedFrom(const wl_client *client, wl_resource *origin);
  bool dragActive() const;
  void driveDrag(const QPointF &pagePos, quint32 time);
  // Desktop -> page drag (Qt's drag events on this window).
  void desktopDragEvent(QEvent *event);
  // The in-page drag left the page: export it to the desktop.
  void startDesktopExport();
  void runDesktopDrag(QMimeData *data);
  int desktopExportsRun_ = 0;
  int desktopDropsAccepted_ = 0;
  QVariant textInputQuery(Qt::InputMethodQuery query) const;
  void textInputEvent(QInputMethodEvent *event);
  int imeEventsSent_ = 0;
  bool textInputConnected_ = false;
  void positionPopup(int index);
  // Sends popup_done to popups_[from..] (topmost first) and stops drawing them.
  void dismissPopups(int from = 0);
  // Drops entries whose popup or node is gone; `hadKeyboard`: this page had
  // the keyboard before (taken while every node was still alive).
  void prunePopups(bool hadKeyboard = false);
  void releaseSubsurface(QWaylandSurface *child);
  void detachSurface(const QString &why);
  void revoke(const QString &why);       // stale generation / host gone
  void detachFromCompositor();           // compositor shutting down

  Node *root() const { return nodes_.empty() ? nullptr : nodes_.front().get(); }
  Node *nodeFor(QWaylandSurface *surface) const;
  Node *addNode(QWaylandSurface *surface, Node *parent);
  void removeNode(Node *node);
  void captureCommit(Node *node);
  // A committed zwp_linux_dmabuf_v1 buffer (with an import device) on the
  // page's GPU node: the root surface, or one direct non-popup sub-surface of
  // it (Gecko draws web content into such a sub-surface, its MozContainer).
  // GPU copy through DmabufCommitImporter, then the interim CPU readback
  // (readLinearDmaBuf) when the copy is current. One GPU node per page: the
  // importer keeps one commit order; a second dma-buf surface is unsupported.
  void captureDmabufCommit(Node *node, const QWaylandBufferRef &ref,
                           const std::shared_ptr<const DmaBufBuffer> &buffer);
  void pollDmabufImport();
  void dropDmabufImport();
  void dropRootGpuFrame();
  void captureAppliedFromCache();
  // Lifts the readiness fence only for a commit sealed by the host renderer
  // for exactly the fenced page size (dng_frame_seal_v1).
  bool certifyFenceFrom(const Node *n);
  void liftFence();
  void setContent(Node *node, const QImage &image);
  void releaseContent(const Node *node);
  void clearPresentationStorage();
  QPoint rootOffset(const Node *node) const;   // node origin in root-surface space
  QPoint geometryOrigin() const;               // window geometry origin
  QRectF presentationRect(const Node *node) const;
  QPointF surfaceLocal(const Node *node, const QPointF &pagePos) const;
  Node *hitTest(const QPointF &pagePos, QPointF *local) const;
  void routePointer(const QPointF &pagePos);
  QWaylandSeat *seat() const;
  void flush();
  void dropKeyboard();
  void forgetKeys();
  bool forwardKey(QKeyEvent *event, bool press);
  void post(std::function<void()> fn);

  bool pageConfigureAcked() const;
  bool focusStillWanted() const;
  const QObject *hintKey() const;  // the browser window whose held keys apply
  void checkGate();
  void noteCommitWhileClosed();
  void startAckWait();
  void failPresentation(const QString &why);
  void noteKeyboardState(const QKeyEvent &event);
  void watchTopLevel();
  void applyScale();
  void sendConfigure(bool force = false);
  void render();
  // A fenced frame with no certified layer is painted blank but not retained.
  QImage retainedFrame(const QImage &frame, bool content) const {
    return awaitingContentReady_ && !content ? QImage() : frame;
  }
  void scheduleRender();

  QPointer<GeckoWaylandCompositor> compositor_;
  SurfaceBinding binding_;
  bool stale_ = false;
  QWaylandOutput *output_ = nullptr;
  QBackingStore *backingStore_ = nullptr;
  QPointer<QWaylandXdgToplevel> toplevel_;
  QPointer<QWaylandXdgSurface> xdgSurface_;
  std::vector<std::unique_ptr<Node>> nodes_;   // bottom to top
  Node *grab_ = nullptr;                       // implicit pointer grab
  // wl_pointer.set_cursor from this page's client while it has pointer focus:
  // the cursor surface's SHM image (owned copy) becomes this window's QCursor.
  void handleCursorRequest(QWaylandSurface *surface, int hotspotX, int hotspotY, QWaylandClient *client);
  void applyCursorImage();
  // Last certified frames of recently shown tabs (owned copies, charged to
  // the per-client copy budget), most recent last.
  struct ParkedLayer {
    QPointer<QWaylandSurface> surface;
    const wl_client *client = nullptr;
    quint64 clientSerial = 0;
    QImage image;
    QRectF source;
    QSizeF destination;
    qint64 bytes = 0;
  };
  struct ParkedFrame {
    QString tab;
    std::vector<ParkedLayer> layers;
  };
  void releaseParked(ParkedFrame &frame);
  void clearParked();
  std::vector<ParkedFrame> parked_;
  ParkedFrame newTabTemplate_;  // last certified New Tab frame (own budget reservation)
  quint64 newTabTemplateGeneration_ = 0;  // customisation generation it was captured in
  bool retainedDropped_ = false;  // this fence retains another tab's frame (or none): no recapture
  QPointer<QWaylandSurface> cursorSurface_;
  std::unique_ptr<QWaylandView> cursorView_;
  QPoint cursorHotspot_;
  QMetaObject::Connection cursorCommit_;
  Qt::MouseButtons buttons_;
  bool clickFocus_ = true;
  bool wantKeyboard_ = false;
  bool contentSeen_ = false;
  bool rendering_ = false;
  bool resizeContentToViewport_ = false;
  bool awaitingContentReady_ = false;
  QSize fenceTargetSize_;
  QString fenceDocumentId_;
  QJsonObject lastFenceCheck_; // bounded passive diagnostics; never grants authority
  QTimer fenceTimeoutTimer_;
  int fenceArmedAtCommit_ = 0;
  bool documentSettled_ = true;
  bool fenceRequiresDocument_ = false;  // a navigation fence: certify only for a known document
  bool refocusAfterFence_ = false;
  bool reconfigureOnExpose_ = false;
  int fencesCertified_ = 0;
  int fenceDeadlinesExpired_ = 0;  // fences past their deadline (pictures dropped, still waiting)
  int resizeScaledFrames_ = 0;
  QImage frame_;
  qint64 frameBudgetBytes_ = 0;
  const wl_client *frameClient_ = nullptr;
  quint64 frameClientSerial_ = 0;
  bool frameSignalPending_ = false;
  KeyFilter keyFilter_;
  QSet<quint64> forwardedKeys_;  // pressed keys whose press reached the client
  QSet<quint64> consumedKeys_;   // pressed keys the filter consumed

  QSize lastConfigureSize_;
  bool lastConfigureActivated_ = false;
  bool configureSent_ = false;
  int configuresSent_ = 0;
  int frameCallbacksSent_ = 0;
  int framesPresented_ = 0;
  int commits_ = 0;
  int unsupportedBuffers_ = 0;
  int rejectedBuffers_ = 0;
  std::unique_ptr<DmabufCommitImporter> dmabufImporter_;
  QTimer dmabufPollTimer_;
  quint64 dmabufSerial_ = 0;
  // Per submitted serial: what that commit applied, kept until the serial
  // is presented (or can no longer be).
  struct DmabufFrame {
    QSizeF destination;
    std::optional<AppliedCommit> applied;  // the index's record of this applied buffer
    quint64 sealFrame = 0;                 // the renderer seal of this buffer, 0 = none
    int commit = 0;                        // commits_ when it was committed
  };
  QMap<quint64, DmabufFrame> dmabufFrames_;
  int dmabufSubmitted_ = 0;
  int dmabufRefused_ = 0;
  int dmabufFramesPresented_ = 0;
  int dmabufReadbackFailures_ = 0;
  // GL presentation (Intel GPU transport only; DALINIRA_NATIVE_WAYLAND_GPU).
  // glMode_: the surface is OpenGL and every frame goes through gl_. The
  // root's dma-buf copy is drawn directly; rootGpuFrame_ keeps its
  // descriptors so a later CPU composition (other layers, a resize fence)
  // reads it back only then (rootGpuOnly_: r->content is not filled yet).
  bool glMode_ = false;
  QString glWhy_;  // why GL presentation is not used, or its last failure
  std::shared_ptr<GeckoWaylandGlPresenter> gl_;
  // The node whose dma-buf commits are imported (root or its content
  // sub-surface; null until the first eligible dma-buf commit). The rootGpu*
  // members below describe this node's held frame, whichever node it is.
  Node *gpuNode_ = nullptr;
  bool gpuNodeEligible(const Node *n) const;
  std::shared_ptr<OwnedDmaBufDescriptors> rootGpuFrame_;
  bool rootGpuOnly_ = false;
  qint64 rootGpuKey_ = 0;  // gpuNode_->content.cacheKey() of the placeholder: any other content is not this frame
  qint64 glDirectFrames_ = 0, glComposedFrames_ = 0, glLateReadbacks_ = 0, glFailures_ = 0;
  int secondDmabufSurfaceRefused_ = 0;  // a dma-buf commit on another node than gpuNode_
  int unchangedDmabufCommits_ = 0;      // GPU-node commits without attach/damage: no re-import
  quint32 gpuFormat_ = 0;               // DRM fourcc of the last rendered GPU frame (diagnostics)
  bool gpuRegionOpaque_ = false;        // its surface's opaque region covered it (diagnostics)
  bool readbackRootGpuFrame(Node *gpuNode);
  bool ensureGlPresenter();  // lazily, once the platform window exists
  int shmCopies_ = 0;
  qint64 copiedBytes_ = 0;
  int bufferAccessesDuringRender_ = 0;
  int keysConsumed_ = 0;
  int unackedFramesHidden_ = 0;
  int misSizedFrames_ = 0;
  int fencedFrames_ = 0;
  std::function<bool()> focusIntent_;
  QPointer<QObject> pendingFocusObject_;  // Qt's focus when a pending request was made
  QPointer<QWindow> pendingFocusWindow_;
  bool requireSizedFirstFrame_ = false;  // content predates the binding
  bool gateOpen_ = false;                // a page configure acked (invariant 6)
  bool presentationFailed_ = false;
  int pendingFocusRequests_ = 0;
  int commitsWhileClosed_ = 0;
  static constexpr int kMaxCommitsWhileClosed = 120;
  QTimer ackTimer_;
  int ackWaitMs_ = 10000;

  QPointer<QWindow> watchedTop_;  // frames drawn without content: no page configure acked yet
  int outputScale_ = 1;
  int scale120_ = 120;
  bool outerDisplayLost_ = false;
};

}  // namespace dalinira::engine::wayland
