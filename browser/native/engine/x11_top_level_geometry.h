#pragma once

#include <QByteArray>
#include <QRect>
#include <QSize>

class QWidget;

namespace dalinira::engine {

// Application-initiated geometry for a visible X11 top level.
//
// QWidget::resize/setGeometry on a visible top level updates Qt's widget
// geometry at once and lays the children out synchronously; Qt then
// configures an embedded foreign window (the Gecko host, which is not
// redirected) immediately, while the top level's own request waits for the
// window manager. For a moment the embedded page is larger or smaller than
// its parent on the X server (C6 layout-1, 2026-11-17).
//
// These helpers send the request to the X server for the top level only
// (a ConfigureRequest the window manager answers, or an immediate configure
// without one). Qt applies the resulting ConfigureNotify like any window
// manager resize, so the top level always changes before its children. When
// not applicable (not xcb, hidden, maximized/full screen/minimized, or a
// position Qt maps differently to native pixels) they fall back to the
// ordinary QWidget call. Size limits are applied as QWidget would.
//
// Consequence for callers: on the server path the widget's geometry() still
// has the old value right after the call; it changes when the window manager
// grants the request (or not at all, if it refuses).
bool requestTopLevelResize(QWidget *window, const QSize &size);
bool requestTopLevelGeometry(QWidget *window, const QRect &geometry);

// Convenience: server path when possible, otherwise QWidget::resize /
// QWidget::setGeometry. Use these for every resize of a visible browser window.
void resizeTopLevel(QWidget *window, const QSize &size);
void setTopLevelGeometry(QWidget *window, const QRect &geometry);

// X11 only: the top level's WM_CLASS (instance and class both `name`), which
// desktops match against a launcher's StartupWMClass to give the window its
// own taskbar entry. Creates the native window when needed; call it before
// the window is shown. False when not on xcb (native Wayland shares the
// application's app_id).
bool setTopLevelWindowClass(QWidget *window, const QByteArray &name);

}  // namespace dalinira::engine
