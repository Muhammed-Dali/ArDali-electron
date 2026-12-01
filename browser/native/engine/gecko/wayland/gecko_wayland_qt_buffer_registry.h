#pragma once
// The one place the compositor uses Qt WaylandCompositor private API
// (QtWayland::BufferManager / ClientBuffer), by explicit operator decision
// (2026-11-17, option A).
//
// Why: QWaylandSurface hands every non-shm wl_buffer to Qt's client buffer
// integrations. Qt 6.12's wayland-egl integration calls
// eglQueryWaylandBufferWL without checking that EGL initialized; with the
// offscreen QPA (or any system where its EGL setup fails) attaching a dmabuf
// wl_buffer jumps to address 0 and kills the browser. Registering our own
// ClientBuffer for each zwp_linux_dmabuf_v1 buffer when it is created means
// Qt finds it in its buffer table and never asks the integrations.
//
// The ClientBuffer carries no pixels and no GL texture: Qt cannot present
// it (the page counts it as unsupported) until the native GPU path imports
// it. Private ABI: usable only when the Qt runtime is exactly the version
// this was compiled against (privateAbiMatches()); otherwise the compositor
// refuses to offer dmabuf at all.
#include <QSize>
#include <QString>

class QWaylandCompositor;
struct wl_resource;

namespace dalinira::engine::wayland {

class QtBufferRegistry {
 public:
  // Exact Qt version match (compile time == runtime).
  static bool privateAbiMatches(QString *why = nullptr);
  // Registers wlBuffer (a live zwp_linux_dmabuf_v1 wl_buffer) with Qt's
  // buffer manager. Qt owns the ClientBuffer from here on and deletes it
  // after the resource is destroyed and no QWaylandBufferRef holds it.
  static bool registerDmabuf(QWaylandCompositor *compositor, wl_resource *wlBuffer, QSize pixels);
  // ClientBuffers created by registerDmabuf() and not yet deleted by Qt.
  static int liveBuffers();
  // (No lookup helper on purpose: BufferManager::getBuffer() on a buffer
  // that is not registered runs Qt's integrations, the crash path. Identify
  // dmabuf buffers with LinuxDmabufServer::buffer().)
};

}  // namespace dalinira::engine::wayland
