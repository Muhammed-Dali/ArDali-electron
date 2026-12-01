#include "gecko_wayland_frame.h"

#include <QPainter>
#include <cmath>

// Rendering must never read client memory: keep every client-buffer API out
// of this translation unit.
#if defined(QWAYLANDBUFFERREF_H) || defined(QWAYLANDSURFACEVIEW_H) || defined(WAYLAND_SERVER_CORE_H) || \
    defined(WAYLAND_SERVER_H) || defined(QWAYLANDSURFACE_H)
#error "gecko_wayland_frame.cpp composes compositor-owned copies only"
#endif

namespace dalinira::engine::wayland {

QImage composeFrame(const QSize &deviceSize, qreal dpr, const std::vector<FrameLayer> &layers,
                    const QColor &background) {
  // Reject unusable metadata before allocating or publishing any pixels.
  // A non-null black/partial image must not stand in for a valid composition.
  if (deviceSize.isEmpty() || !std::isfinite(dpr) || dpr <= 0) return {};
  const auto finiteRect = [](const QRectF &r) {
    return std::isfinite(r.x()) && std::isfinite(r.y()) &&
           std::isfinite(r.width()) && std::isfinite(r.height()) &&
           std::isfinite(r.right()) && std::isfinite(r.bottom());
  };
  for (const FrameLayer &layer : layers) {
    if (layer.image.isNull()) continue;
    if (!finiteRect(layer.source) || !finiteRect(layer.target)) return {};
    if (layer.source.isEmpty() || layer.target.isEmpty()) continue;
    if (layer.source.left() < 0 || layer.source.top() < 0 ||
        layer.source.right() > layer.image.width() ||
        layer.source.bottom() > layer.image.height()) return {};
  }
  QImage frame(deviceSize, QImage::Format_ARGB32_Premultiplied);
  if (frame.isNull()) return {};
  frame.setDevicePixelRatio(dpr);
  frame.fill(background.isValid() ? background : QColor(Qt::black));
  QPainter painter(&frame);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
  for (const FrameLayer &layer : layers) {
    if (layer.image.isNull() || layer.source.isEmpty() || layer.target.isEmpty()) continue;
    painter.drawImage(layer.target, layer.image, layer.source);
  }
  painter.end();
  return frame;
}

}  // namespace dalinira::engine::wayland

// Checked again at the very end: the guard at the top only sees headers
// included before it; this one also catches an #include added further down.
// Both only protect this translation unit (keep rendering code here).
#if defined(QWAYLANDBUFFERREF_H) || defined(QWAYLANDSURFACEVIEW_H) || defined(WAYLAND_SERVER_CORE_H) || \
    defined(WAYLAND_SERVER_H) || defined(QWAYLANDSURFACE_H)
#error "gecko_wayland_frame.cpp composes compositor-owned copies only"
#endif
