// Qt Wayland client operations scoped to individual native windows.
#include "gecko_wayland_subsurface_stacking.h"

#include <QGuiApplication>
#include <QVariant>
#include <QWindow>

#include <QtWaylandClient/private/qwaylandshellsurface_p.h>
#include <QtWaylandClient/private/qwaylandsubsurface_p.h>
#include <QtWaylandClient/private/qwaylandwindow_p.h>

namespace dalinira::engine::wayland {

namespace {
QtWaylandClient::QWaylandWindow *waylandWindow(QWindow *window) {
  if (!window || !window->handle()) return nullptr;
  return static_cast<QtWaylandClient::QWaylandWindow *>(window->handle());
}

constexpr auto kDesktopAppIdProperty = "daliniraDesktopAppId";

void applyShellAppId(QtWaylandClient::QWaylandWindow *native) {
  if (auto *shell = native->shellSurface())
    shell->setAppId(native->QObject::property(kDesktopAppIdProperty).toString());
}

template <typename NativeWindow>
void watchShellRole(NativeWindow *native, QWindow *window) {
  const auto apply = [native] { applyShellAppId(native); };
  // Apply after Qt assigns its default ID and before the initial surface
  // commit. Older Qt builds can apply after safely completing the remap.
  if constexpr (requires { &NativeWindow::surfaceRoleCreated; }) {
    QObject::connect(native, &NativeWindow::surfaceRoleCreated, native, apply);
  } else {
    QObject::connect(native, &NativeWindow::wlSurfaceCreated, native, apply, Qt::QueuedConnection);
    QObject::connect(window, &QWindow::visibleChanged, native, [apply](bool visible) {
      if (visible) apply();
    }, Qt::QueuedConnection);
  }
}
}  // namespace

void setTopLevelAppId(QWindow *window, const QString &appId) {
  if (QGuiApplication::platformName() != QLatin1String("wayland") || !window || !window->isTopLevel() ||
      appId.isEmpty()) return;
  auto *native = waylandWindow(window);
  if (!native) return;
  const QVariant previous = native->QObject::property(kDesktopAppIdProperty);
  if (previous.toString() == appId) return;
  native->QObject::setProperty(kDesktopAppIdProperty, appId);
  if (!previous.isValid()) watchShellRole(native, window);
  applyShellAppId(native);
}

bool placeNativeChildAbove(QWindow *overlay, QWindow *below, QWindow *topLevel) {
  if (QGuiApplication::platformName() != QLatin1String("wayland")) return false;
  if (!overlay || !below || !topLevel || overlay == below) return false;
  if (overlay->parent() != topLevel || below->parent() != topLevel) return false;
  if (!overlay->isVisible() || !below->isVisible()) return false;
  auto *overlayWindow = waylandWindow(overlay);
  auto *belowWindow = waylandWindow(below);
  auto *parentWindow = waylandWindow(topLevel);
  if (!overlayWindow || !belowWindow || !parentWindow) return false;
  QtWaylandClient::QWaylandSubSurface *subsurface = overlayWindow->subSurfaceWindow();
  QtWaylandClient::QWaylandSubSurface *belowSubsurface = belowWindow->subSurfaceWindow();
  // Siblings of one parent surface (the protocol's only valid references).
  if (!subsurface || !belowSubsurface || !subsurface->isInitialized() ||
      subsurface->parent() != parentWindow || belowSubsurface->parent() != parentWindow)
    return false;
  ::wl_surface *belowSurface = belowWindow->wlSurface();
  if (!belowSurface || !parentWindow->wlSurface()) return false;
  subsurface->place_above(belowSurface);
  // Subsurface order is parent state: applied by the parent's next commit.
  parentWindow->commit();
  return true;
}

}  // namespace dalinira::engine::wayland
