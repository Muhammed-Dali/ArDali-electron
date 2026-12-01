#pragma once

// Stage 1 prototype: composition of a page frame from compositor-owned
// copies only. A FrameLayer holds a QImage that DaliNira allocated and
// filled (GeckoWaylandPageWindow::captureCommit copies each committed shm
// buffer inside wl_shm_buffer_begin_access()/end_access()); nothing here can
// reach a client's buffer: this translation unit does not see
// QWaylandBufferRef, QWaylandView or libwayland at all (enforced with #error
// in the .cpp).

#include <QColor>
#include <QImage>
#include <QRectF>
#include <QSize>
#include <vector>

namespace dalinira::engine::wayland {

struct FrameLayer {
  QImage image;   // owned copy (deep: not a view over client memory)
  QRectF source;  // image pixels, already clamped to image.rect()
  QRectF target;  // page logical coordinates
};

// `background` (black by default), then the layers bottom to top. deviceSize
// in device pixels; the result carries devicePixelRatio = dpr.
// Invalid/non-finite DPR or layer geometry (including a source outside its
// owned image) returns null, so callers quarantine instead of publishing a
// black/partial frame as content. Finite targets may extend outside the page.
QImage composeFrame(const QSize &deviceSize, qreal dpr, const std::vector<FrameLayer> &layers,
                    const QColor &background = QColor(Qt::black));

}  // namespace dalinira::engine::wayland
