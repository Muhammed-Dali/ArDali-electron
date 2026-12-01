#include "engine/x11_top_level_geometry.h"

#include <QGuiApplication>
#include <QScreen>
#include <QWidget>

#include <xcb/xcb.h>

namespace dalinira::engine {

namespace {

xcb_connection_t *xcbConnection() {
  if (QGuiApplication::platformName() != QLatin1String("xcb")) return nullptr;
  auto *x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
  return x11 ? x11->connection() : nullptr;
}

bool serverPathApplies(QWidget *window) {
  return window && window->isWindow() && window->isVisible() && window->internalWinId() &&
         !(window->windowState() & (Qt::WindowMaximized | Qt::WindowFullScreen | Qt::WindowMinimized));
}

QSize bounded(const QWidget *window, const QSize &size) {
  return size.expandedTo(window->minimumSize()).boundedTo(window->maximumSize()).expandedTo(QSize(1, 1));
}

bool send(QWidget *window, const QRect &logical, bool withPosition) {
  xcb_connection_t *conn = xcbConnection();
  if (!conn || !serverPathApplies(window)) return false;
  const qreal ratio = window->devicePixelRatioF();
  if (withPosition) {
    // Qt maps logical to native positions relative to the screen; only the
    // identity at the origin is known here. Elsewhere Qt's own call is used.
    const QScreen *screen = window->screen();
    if (!screen || screen->geometry().topLeft() != QPoint(0, 0)) return false;
  }
  const QSize size = bounded(window, logical.size());
  uint32_t values[4];
  uint16_t mask = 0;
  int n = 0;
  if (withPosition) {
    // Client-area position: Qt advertises StaticGravity for QWidget::setGeometry.
    values[n++] = uint32_t(int32_t(qRound(logical.x() * ratio)));
    values[n++] = uint32_t(int32_t(qRound(logical.y() * ratio)));
    mask |= XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y;
  }
  values[n++] = uint32_t(qMax(1, qRound(size.width() * ratio)));
  values[n++] = uint32_t(qMax(1, qRound(size.height() * ratio)));
  mask |= XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT;
  xcb_configure_window(conn, static_cast<xcb_window_t>(window->internalWinId()), mask, values);
  xcb_flush(conn);
  return true;
}

}  // namespace

bool requestTopLevelResize(QWidget *window, const QSize &size) {
  return window && send(window, QRect(window->pos(), size), false);
}

bool requestTopLevelGeometry(QWidget *window, const QRect &geometry) {
  return send(window, geometry, true);
}

void resizeTopLevel(QWidget *window, const QSize &size) {
  if (window && !requestTopLevelResize(window, size)) window->resize(size);
}

void setTopLevelGeometry(QWidget *window, const QRect &geometry) {
  if (window && !requestTopLevelGeometry(window, geometry)) window->setGeometry(geometry);
}

bool setTopLevelWindowClass(QWidget *window, const QByteArray &name) {
  xcb_connection_t *conn = xcbConnection();
  if (!conn || !window || !window->isWindow() || name.isEmpty() || name.contains('\0')) return false;
  // WM_CLASS: instance and class, each NUL-terminated.
  const QByteArray value = name + '\0' + name + '\0';
  xcb_change_property(conn, XCB_PROP_MODE_REPLACE, static_cast<xcb_window_t>(window->winId()), XCB_ATOM_WM_CLASS,
                      XCB_ATOM_STRING, 8, uint32_t(value.size()), value.constData());
  xcb_flush(conn);
  return true;
}

}  // namespace dalinira::engine
