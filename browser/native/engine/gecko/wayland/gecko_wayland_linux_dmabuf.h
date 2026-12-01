#pragma once
// zwp_linux_dmabuf_v1 version 4 server for the private compositor.
//
// Admission and ownership only: the advertised formats are the exact
// negotiation of the native importer (GeckoWaylandGpuDevice::formats()),
// never client hints; every created wl_buffer owns CLOEXEC duplicates of the
// client's descriptors after validateDmaBufLayout(). Creating a buffer is not
// evidence that it is GPU memory, that it imports, or that it is presented:
// only the real EGL import and presentation chain can show that.
//
// Not wired into GeckoWaylandCompositor by default; the compositor creates it
// only for an explicit, separately authorized native GPU mode.
#include "gecko_wayland_dmabuf.h"
#include <QString>
#include <QVector>
#include <functional>
#include <memory>

struct wl_client;
struct wl_display;
struct wl_global;
struct wl_resource;

namespace dalinira::engine::wayland {

struct DmaBufBuffer {
  OwnedDmaBufDescriptors descriptors;
};

class LinuxDmabufServer {
 public:
  struct Config {
    QVector<DmaBufFormat> formats;   // importer negotiation (non-empty)
    quint64 mainDevice = 0;          // dev_t of the importer's render node
    quint64 maxPlaneBytes = 64ULL * 1024 * 1024;
    int maxBuffersPerClient = 32;
    // Only the compositor's admitted host may bind (defence in depth behind
    // the global filter). Required.
    std::function<bool(wl_client *)> admitted;
    // Called once for every created wl_buffer, synchronously, before the
    // client can use it (before `created` / the create_immed request
    // returns). The compositor registers it with its surface machinery here.
    // Optional. Returning false destroys the buffer again and reports the
    // creation as failed (fail closed).
    std::function<bool(wl_resource *wlBuffer, const DmaBufBuffer &buffer)> bufferCreated;
  };

  LinuxDmabufServer();
  ~LinuxDmabufServer();
  LinuxDmabufServer(const LinuxDmabufServer &) = delete;
  LinuxDmabufServer &operator=(const LinuxDmabufServer &) = delete;

  bool create(wl_display *display, Config config, QString *why = nullptr);
  void destroy();  // removes the global; existing resources stay valid
  bool isCreated() const;
  // The advertised global (for the compositor's global filter); nullptr
  // before create() and after destroy(). Compared only.
  const wl_global *global() const;

  // The buffer created by any LinuxDmabufServer for this wl_buffer resource,
  // or nullptr (shm and every other buffer kind). Holding the returned owner
  // keeps its descriptors valid if the client destroys the wl_buffer.
  static std::shared_ptr<const DmaBufBuffer> buffer(wl_resource *wlBuffer);
  int liveBuffers() const;

  struct State;

 private:
  std::shared_ptr<State> state_;
};

}  // namespace dalinira::engine::wayland
