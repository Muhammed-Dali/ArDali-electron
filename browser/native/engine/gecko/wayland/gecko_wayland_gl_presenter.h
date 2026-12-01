#pragma once
// GL presentation of a page window (DALINIRA_NATIVE_WAYLAND_GPU only).
//
// The page window's surface is an OpenGL surface on Qt's own (session)
// EGL display; this class owns its QOpenGLContext. Two inputs:
//  - presentDmaBuf: the GPU device's linear copy of the page's dma-buf,
//    imported with EGL_EXT_image_dma_buf_import and drawn as a texture:
//    no CPU readback.
//  - presentImage: an already composed CPU frame (shm layers, popups,
//    subsurfaces), uploaded and drawn: the raster fallback, on the same
//    surface.
// After each swap a GPU fence is inserted; the previous dma-buf frame's
// EGLImage and descriptors are kept until that fence has signaled, so the
// copy is never released while the GPU may still sample it.
// Every failure is reported (why) and leaves the window to the caller's
// fallback; nothing is presented on failure.
#include "gecko_wayland_dmabuf.h"

#include <QImage>
#include <QRectF>
#include <QSize>
#include <QString>
#include <memory>

class QOpenGLContext;
class QWindow;

namespace dalinira::engine::wayland {

class GeckoWaylandGlPresenter {
 public:
  GeckoWaylandGlPresenter();
  ~GeckoWaylandGlPresenter();
  GeckoWaylandGlPresenter(const GeckoWaylandGlPresenter &) = delete;
  GeckoWaylandGlPresenter &operator=(const GeckoWaylandGlPresenter &) = delete;

  // Before a page window chooses its surface type: an EGL context on Qt's
  // display with dma-buf import and fence sync. False keeps raster.
  static bool supported(QString *why);
  // The window must have QSurface::OpenGLSurface.
  bool initialize(QWindow *window, QString *why);
  bool isValid() const;
  // Marks the outer Wayland/EGL display as lost (fail-closed, idempotent).
  // Stops all further makeCurrent/draw/swap calls on the dead EGL surface and
  // closes held DMA-BUF descriptors safely without invoking dead display APIs.
  void markDisplayLost() noexcept;
  bool isDisplayLost() const noexcept;
  size_t heldFrameCountForTesting() const noexcept;
  void retainDmaBufForTesting(OwnedDmaBufDescriptors descriptors);

  // Draws the copy into target (logical, window coordinates) and swaps.
  // Takes ownership of the descriptors (kept until the GPU is done).
  bool presentDmaBuf(OwnedDmaBufDescriptors descriptors, const QRectF &source, const QRectF &target,
                     QString *why);
  // Draws a composed frame covering the window and swaps.
  bool presentImage(const QImage &frame, QString *why);
  // Test hooks: the last presented frame read back from the GL surface
  // before the swap (DALINIRA_WAYLAND_GL_READBACK=1 only, otherwise null).
  QImage lastReadback() const { return readback_; }

  struct Counters {
    qint64 dmabufFrames = 0, imageFrames = 0, importFailures = 0, drawFailures = 0, fencesWaited = 0;
  };
  const Counters &counters() const { return counters_; }

 private:
  struct Private;
  std::unique_ptr<Private> d;
  Counters counters_;
  QImage readback_;
};

}  // namespace dalinira::engine::wayland
