#pragma once

#include <QAbstractNativeEventFilter>
#include "engine/gecko/gecko_presentation_backend.h"
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QElapsedTimer>
#include <QSize>
#include <QString>
#include <optional>

#include <xcb/xcb.h>

class QWidget;

namespace dalinira::engine {

// Finds the Gecko host's X11 top-level window and embeds it in a Qt widget
// (QWindow::fromWinId + QWidget::createWindowContainer), and moves X input
// focus to it on click (Qt never sees clicks inside a foreign window).
//
// The window is accepted only if exactly one top-level (including an
// unmapped display awaiting adoption) has the
// host's _NET_WM_PID and the title "DNG-HOST <tag>" with the random tag only
// the authenticated host received, and the X server itself (X-Resource)
// reports the host as its owner.
//
// Needs Qt on xcb (XWayland on Wayland sessions); native Wayland cannot
// embed a foreign window. Not used by BrowserWindow yet.
class GeckoX11Embedder : public GeckoPresentationBackend, public QAbstractNativeEventFilter {
  Q_OBJECT

 public:
  struct HostWindow {
    xcb_window_t window = 0;
    qint64 netWmPid = 0;   // _NET_WM_PID (set by the client)
    qint64 serverPid = 0;  // owner according to the X server
    QString name;
    int candidatesForPid = 0;
  };

  explicit GeckoX11Embedder(QObject *parent = nullptr);
  ~GeckoX11Embedder() override;

  bool isUsable(QString *why) const override;
  QWidget *attach(qint64 pid, const QString &tag, QWidget *parent, QString *why) override;
  bool hasSurface() const override { return window_ != 0; }
  bool ownsKeyboardFocus() const override { return window_ && inputFocus() == window_; }
  void setClickToFocus(bool enabled) { clickFocus_ = enabled; }

  std::optional<HostWindow> findHostWindow(qint64 pid, const QString &name, QString *why) const;

  QWidget *embed(const HostWindow &window, QWidget *parent);
  void forget();
  xcb_window_t embeddedWindow() const { return window_; }

  QJsonObject inspect(QWidget *topLevel, QWidget *container) const;
  xcb_window_t inputFocus() const;
  // False when the embedded window is not viewable (X11 refuses to focus it).
  bool focusEmbedded();
  void focusQt(QWidget *topLevel);
  bool topLevelHasKeyboard() const override;
  bool keyboardInTopLevel() const override;
  // Native stacking, independent of QWidget's cached sibling order. Only
  // visible siblings inside our own Qt top-level are accepted; never focus.
  bool keepBelowOverlay(QWidget *overlay);
  void synchronizePresentation(QWidget *container) override;
  void retryGeometry() override;
  static bool needsOverlayRestack(const QList<xcb_window_t> &bottomToTop,
                                  xcb_window_t page, xcb_window_t overlay);

  // Whether a FocusOut only reports X input focus moving from Qt's top-level
  // into the embedded window inside it. Qt never sees the embedded window's
  // FocusIn (a foreign window has no xcb event listener), so it would take
  // this FocusOut for the window losing the keyboard and deactivate it 100 ms
  // later; Qt's setFocus() (the address bar on Ctrl+L) then only records the
  // focus child, no focus change follows and the page keeps the keyboard.
  // Such a FocusOut is kept from Qt.
  static bool isFocusMoveIntoEmbedded(const xcb_focus_out_event_t &event, xcb_window_t topLevel,
                                      xcb_window_t embedded, xcb_window_t focus);

  // Whether a FocusOut reports X input focus leaving the embedded window for
  // the Qt top-level it is embedded in, with no grab, and the focus (read
  // after the event) is on that top-level itself: what Qt does when it
  // handles the window manager's WM_TAKE_FOCUS after DaliNira gave the page
  // the keyboard. DaliNira's own focusQt() is told apart by the caller.
  static bool isFocusReturnToTopLevel(const xcb_focus_out_event_t &event, xcb_window_t embedded,
                                      xcb_window_t topLevel, xcb_window_t focus);

  bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override;

 private:
  xcb_atom_t atom(const char *name) const;
  QByteArray property(xcb_window_t window, xcb_atom_t prop, xcb_atom_t type) const;
  qint64 serverPidOf(xcb_window_t window) const;
  QList<xcb_window_t> clientList() const;
  QList<xcb_window_t> topLevelCandidates() const;
  bool hasWindowManager() const;
  // The embedded window when X input focus is on it or inside it, else the
  // focus window itself.
  xcb_window_t focusWithinEmbedded() const;

  xcb_connection_t *conn_ = nullptr;
  xcb_window_t root_ = 0;
  xcb_window_t window_ = 0;
  QPointer<QWidget> topLevel_;  // the Qt window the embedded window is in
  QPointer<QWidget> container_; // the widget whose area the embedded window fills
  // Another client (GTK applying the display's own size after its show)
  // resized the embedded window away from its container's size: the
  // container's size is asserted again on that ConfigureNotify. Bounded per
  // container size, so a client that keeps insisting cannot cause a loop.
  void reassertContainerSize(uint16_t width, uint16_t height);
  QSize reassertedFor_;
  int reasserts_ = 0;               // corrections in the current mismatch episode
  bool reassertPending_ = false;    // our own correction's ConfigureNotify is still to come
  // When our last correction landed: a client resizing again within
  // kFightWindowMs of it is fighting; a later self-resize is a new episode.
  QElapsedTimer correctionLanded_;
  bool geometryRefused_ = false;    // reported once per episode
  bool clickFocus_ = true;
  bool grabbed_ = false;
  bool returningToQt_ = false;  // focusQt() asked for the page's next FocusOut
};

}  // namespace dalinira::engine
