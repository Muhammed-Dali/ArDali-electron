#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QRect>
#include <QString>

class QBoxLayout;
class QKeyEvent;
class QPropertyAnimation;
class QTimer;
class QWidget;

namespace dalinira::layout {

// Bookmarks bar visibility (Settings → Appearance → Bookmarks bar), one
// profile preference shared by every window and every engine. Stored in
// "browser/bookmarkBarVisibility" with the tokens the preference has always
// used ("new_tab", "always", "never") plus "floating". Absence means an
// automatic layout default; presence means a preserved explicit override.
// Legacy values keep their meaning, including the unknown-token fallback.
enum class BrowserLayoutMode;
enum class BookmarkBarMode { AlwaysShow, NewTabOnly, AutoHideFloating, Never };

QString bookmarkBarModeToString(BookmarkBarMode mode);
BookmarkBarMode bookmarkBarModeFromString(const QString &value);
BookmarkBarMode currentBookmarkBarMode();
BookmarkBarMode currentBookmarkBarMode(BrowserLayoutMode layout);
bool hasExplicitBookmarkBarMode();
void setPersistedBookmarkBarMode(BookmarkBarMode mode);

// Auto-hide floating mode only; ignored by the other modes.
struct FloatingBookmarkBarOptions {
  static constexpr int kDefaultRevealDelayMs = 150;
  static constexpr int kDefaultHideDelayMs = 400;
  static constexpr int kMaxRevealDelayMs = 1000;
  static constexpr int kMinHideDelayMs = 100;
  static constexpr int kMaxHideDelayMs = 3000;
  int revealDelayMs = kDefaultRevealDelayMs;
  int hideDelayMs = kDefaultHideDelayMs;
  bool animated = true;
};
FloatingBookmarkBarOptions currentFloatingBookmarkBarOptions();
void setPersistedFloatingBookmarkBarOptions(const FloatingBookmarkBarOptions &options);
// Reduced motion (accessibility) or animations turned off for the browser.
bool reducedMotionRequested();

// Where the bar is:
//   Hidden             not shown (mode, page, or fullscreen)
//   Docked             in the window layout under the navigation bar, taking
//                      its own row (Always, and NewTabOnly on New Tab)
//   FloatingCollapsed  floating mode, out of sight; the page has the space
//   FloatingRevealed   floating mode, over the top of the page; the page is
//                      never resized by it
enum class BookmarkBarPresentation { Hidden, Docked, FloatingCollapsed, FloatingRevealed };

QString bookmarkBarPresentationName(BookmarkBarPresentation presentation);
// The pointer-independent part: FloatingRevealed is never returned.
BookmarkBarPresentation resolveBookmarkBarPresentation(BookmarkBarMode mode, bool newTabActive, bool fullScreen);

// Places the window's existing bookmarks toolbar (its folders, menus, favicons
// and drag reordering are untouched) for the current mode, and runs the
// floating mode's reveal and hide. Pointer input is event-driven only: Qt
// mouse moves through an application filter that exists only in floating
// mode, and EngineView::pagePointerMoved where an engine reports them. The reveal
// band includes the navigation bar's lower edge, which Qt always sees, so a
// page that reports no pointer moves (Gecko's foreign window) still works.
class BookmarkBarController : public QObject {
  Q_OBJECT
 public:
  // Band reaching up into the navigation bar and down into the page.
  static constexpr int kRevealNavEdgePx = 6;
  static constexpr int kRevealPageEdgePx = 8;
  // Pointer slack around the revealed bar before a hide is scheduled.
  static constexpr int kHoldSlackPx = 12;
  static constexpr int kInsetPx = 8;
  static constexpr int kTopGapPx = 4;
  static constexpr int kCornerRadius = 10;
  static constexpr int kSlideMs = 140;

  // `bar` lives in `dockLayout` right after `dockAfter` while docked, and as
  // an overlay child of `overlayParent` over `pageArea` while floating.
  BookmarkBarController(QWidget *bar, QBoxLayout *dockLayout, QWidget *dockAfter,
                        QWidget *overlayParent, QWidget *pageArea, QObject *parent = nullptr);
  ~BookmarkBarController() override;

  // The window's state: called whenever the mode, the active tab's New Tab
  // state or fullscreen may have changed. Cheap when nothing changed.
  void update(BookmarkBarMode mode, bool newTabActive, bool fullScreen);
  void setFloatingOptions(const FloatingBookmarkBarOptions &options);
  FloatingBookmarkBarOptions floatingOptions() const { return options_; }

  // Global pointer position from a source Qt cannot see (an embedded page).
  void updateForPointer(const QPoint &globalPos);
  // A shortcut drag on the bar keeps it revealed until it ends.
  void setDragActive(bool active);
  // Keyboard access (shortcut "bookmarks.focus_bar"): reveals a collapsed
  // floating bar and focuses its first button. False where the mode shows no
  // bar (New Tab only on a website, always hidden, fullscreen). In the bar,
  // Left/Right/Home/End move between buttons, Enter/Space/Down open a folder
  // or a bookmark, Escape gives focus back to where it was.
  bool focusFromKeyboard();
  bool keyboardSessionActive() const { return keyboardSession_; }
  // A page that is another process's native window not parented under the
  // overlay parent (Gecko's foreign X11 window): the floating bar becomes a
  // native child of `host` (the browser window), stacked above the page as
  // the window's other overlays are, and appears without a slide (a native
  // window sliding from the top would pass over the navigation bar). Null:
  // the overlay parent hosts it.
  void setNativeOverlayHost(QWidget *host);
  QWidget *floatParent() const;
  // The widget that is placed, shown and stacked while floating: the bar, or
  // the plain native container holding it in a native host.
  QWidget *surface() const;
  // Visible, focusable buttons of the bar from left to right (the overflow
  // button included, the shortcuts' remove buttons not).
  QList<QWidget *> keyboardTargets() const;

  BookmarkBarMode mode() const { return mode_; }
  BookmarkBarPresentation presentation() const { return presentation_; }
  bool isFloating() const {
    return presentation_ == BookmarkBarPresentation::FloatingCollapsed ||
           presentation_ == BookmarkBarPresentation::FloatingRevealed;
  }
  // In overlayParent coordinates: shown, or slid up out of sight.
  QRect floatingRect(bool shown) const;
  // Global: where the pointer reveals the collapsed bar.
  QRect revealBand() const;
  bool hasApplicationFilter() const { return filterInstalled_; }

 signals:
  void presentationChanged(BookmarkBarPresentation presentation);

 protected:
  bool eventFilter(QObject *watched, QEvent *event) override;

 private:
  void applyPresentation(BookmarkBarPresentation next);
  void dock();
  void undock();
  void setFloatingStyle(bool floating);
  void ensureStacksAbovePage();
  void updateShape();
  void reveal();
  void collapse();
  void slideTo(const QRect &target, bool hideAtEnd);
  void stopSlide();
  void setApplicationFilter(bool installed);
  // The filter is wanted in floating mode and during keyboard access.
  void refreshApplicationFilter();
  void endKeyboardSession(bool restoreFocus);
  bool handleKeyboardKey(QWidget *target, QKeyEvent *event);
  bool pointerInBand(const QPoint &globalPos) const;
  bool pointerHeld(const QPoint &globalPos, int slack) const;
  bool focusInBar() const;
  bool transientBusy() const;
  bool belongsToWindow(QObject *object) const;
  void scheduleHide();
  void onRevealTimeout();
  void onHideTimeout();

  QPointer<QWidget> bar_;
  QPointer<QBoxLayout> dockLayout_;
  QPointer<QWidget> dockAfter_;
  QPointer<QWidget> overlayParent_;
  QPointer<QWidget> pageArea_;
  QPointer<QWidget> dockParent_;
  QPointer<QWidget> nativeHost_;
  QPointer<QWidget> floatHost_;
  BookmarkBarMode mode_ = BookmarkBarMode::NewTabOnly;
  BookmarkBarPresentation presentation_ = BookmarkBarPresentation::Hidden;
  FloatingBookmarkBarOptions options_;
  bool docked_ = true;
  bool fullScreen_ = false;
  bool dragging_ = false;
  bool filterInstalled_ = false;
  bool keyboardSession_ = false;
  QPointer<QWidget> returnFocus_;
  QPointer<QPropertyAnimation> slide_;
  QTimer *revealTimer_ = nullptr;
  QTimer *hideTimer_ = nullptr;
};

} // namespace dalinira::layout
