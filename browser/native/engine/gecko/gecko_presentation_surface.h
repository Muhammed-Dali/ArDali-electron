#pragma once

#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <functional>

class QWidget;

namespace dalinira::engine {

class GeckoEngineView;
class GeckoSession;
class GeckoPresentationBackend;

// One host display window, shared by the GeckoEngineViews of one browser
// window: it is embedded once, when the session is ready and a view of the
// window is first shown, and then moved into whichever view is active. Only
// views of that window can show it. Without multi-window-v1 there is one
// surface, for the first window that shows a page; with it, GeckoBackend
// binds one surface to each browser window and its host display window (by
// the id DaliNira issued; the presentation backend finds the window by its
// tag, whatever the transport).
//
// The surface is never destroyed together with a view or the window: a
// foreign X11 window is destroyed with its parent window, which would close
// the host's only window. A view going away first moves it to a hidden
// child of the window; the window closing moves it out of the window.
class GeckoPresentationSurface : public QObject {
  Q_OBJECT

 public:
  explicit GeckoPresentationSurface(GeckoSession *session, QObject *parent = nullptr,
                                    GeckoPresentationBackend *nativeBackend = nullptr);
  ~GeckoPresentationSurface() override;

  // Tests only: the presentation backend every surface creates from now on
  // (empty: the platform's own).
  using BackendFactory = std::function<GeckoPresentationBackend *(QObject *owner)>;
  static void setBackendFactoryForTesting(BackendFactory factory);

  // multi-window-v1: this surface presents host display window `windowId`
  // in browser window `owner`, and nothing else, ever.
  void bind(QWidget *owner, const QString &windowId);
  QString hostWindowId() const { return windowId_; }

  // Shows the surface in `view`; false when it cannot be shown there (another
  // window owns it, or there is no X11 surface yet): status() says why.
  bool present(GeckoEngineView *view);
  bool isPresenting(const GeckoEngineView *view) const;
  // The frame last presented for `view` while it is the presented view
  // (compositor-owned copy); null otherwise or where the transport has none.
  QImage lastFrameFor(const GeckoEngineView *view) const;
  bool isPageShown(const GeckoEngineView *view) const;
  void viewResized(GeckoEngineView *view);
  // Keyboard focus follows Qt's focus widget: the page gets the X11 input
  // focus while its view has Qt's focus (a click on the page gives the view
  // Qt's focus), and Qt gets it back when Qt's focus moves to another widget
  // of the window or the view is hidden. Only while the page holds the X11
  // focus is it ever moved, so no other application loses the keyboard.
  void focusPage(GeckoEngineView *view);
  void viewHidden(GeckoEngineView *view);
  void release(GeckoEngineView *view);
  QWidget *ownerWindow() const { return owner_; }
  // Where the host's window is in the X11 window tree (diagnostics, tests);
  // empty until it is embedded.
  QJsonObject inspect() const;
  QString status() const { return status_; }
  // Gecko refused or did not answer showing its adopted display: the page is
  // not shown (status() says so) until the next presentation attempt retries.
  bool presentationFailed() const { return displayShowFailed_; }

 signals:
  void statusChanged(const QString &status);

 protected:
  bool eventFilter(QObject *watched, QEvent *event) override;

 private:
  void tryEmbed();
  void showAdoptedDisplay();
  bool displayShowRequested_ = false;
  // Gecko acknowledged showing its adopted display (embedded-display-v1).
  // Until then GTK withdraws any map it did not ask for: the page's window is
  // neither mapped by DaliNira (synchronizePresentation) nor given the
  // keyboard, which a withdrawal would take away again.
  bool displayShown_ = false;
  bool displayShowFailed_ = false;
  bool displayReady() const;
  // Every condition under which the page may take the keyboard now.
  bool pageFocusAllowed(GeckoEngineView *view) const;
  // The page arrived after its view took Qt's focus (a late attach): the
  // keyboard follows once, one event-loop turn later, if that still holds.
  void queueKeyboardHandoff();
  bool keyboardHandoffQueued_ = false;
  // The page lost the keyboard to this window's own top level while its view
  // kept Qt's focus (the window manager's activation, X11 v11): it gets it
  // back one event-loop turn later, if that still holds. At most once per
  // Qt focus change in the window (or click on the page, or attach): when the
  // window manager takes it back again, it stays there and that is recorded,
  // never a loop.
  void queueKeyboardRecovery(QWidget *topLevel);
  void noteKeyboardRecovery(const QString &outcome);
  bool keyboardRecoveryQueued_ = false;
  bool keyboardRecoveryAvailable_ = true;
  int keyboardRecoveries_ = 0;
  int keyboardRecoveriesDeclined_ = 0;  // taken back again: not recovered
  QString lastKeyboardRecovery_;
  void restoreOverlayStacking();
  void scheduleOverlayStacking();
  bool overlayStackingQueued_ = false;
  // Set while restoreOverlayStacking raises overlays: the ZOrderChange events
  // those raises send must not queue another restack (endless ping-pong
  // between two overlays, seen as flickering panel buttons).
  bool restackingOverlays_ = false;
  void schedulePresentationSync();
  bool presentationSyncQueued_ = false;
  bool synchronizingPresentation_ = false;
  void park();
  QWidget *parking();
  void setStatus(const QString &status);
  void returnKeyboardToQt();
  void onFocusChanged(QWidget *old, QWidget *now);

  QPointer<GeckoSession> session_;
  QString windowId_;            // empty: the session's first window
  bool bound_ = false;
  bool windowClosed_ = false;   // its host display window closed for good
  GeckoPresentationBackend *embedder_ = nullptr;
  QPointer<QWidget> owner_;
  QPointer<QWidget> parking_;
  QPointer<QWidget> container_;
  QPointer<GeckoEngineView> current_;
  // A page-focus request focusEmbedded() refused only because the page's
  // native window was not viewable yet: completed (once) when the backend
  // reports it viewable, if its view still has Qt's focus and every gate of
  // focusPage still holds; dropped as soon as that intent changes.
  QPointer<GeckoEngineView> pendingPageFocus_;
  QTimer findTimer_;
  int findAttempts_ = 0;
  QString status_;
};

}  // namespace dalinira::engine
