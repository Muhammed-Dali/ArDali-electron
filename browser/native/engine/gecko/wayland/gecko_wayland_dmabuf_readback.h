#pragma once
// CPU readback of a ready linear GPU image (interim presentation path,
// operator decision 2026-11-17: "Önce CPU okuma").
//
// The page window is a raster QWindow; until a GL page window exists, the
// GPU copy (GeckoWaylandGpuDevice: single-plane linear ARGB8888) is mapped
// read-only and copied into a QImage inside DMA_BUF_IOCTL_SYNC
// (SYNC_START/SYNC_END | SYNC_READ) brackets. Gecko renders on the GPU;
// this final composition step is a CPU copy and is NOT zero-copy GPU
// presentation.
//
// Only what the importer allocates is accepted: one plane, modifier 0
// (linear), ARGB8888/XRGB8888, stride >= width * 4, the span within the
// file, size within limits. Anything else is refused (null image + why).
#include "gecko_wayland_dmabuf.h"
#include <QImage>

namespace dalinira::engine::wayland {

QImage readLinearDmaBuf(const DmaBufLayout &layout, QString *why = nullptr);

}  // namespace dalinira::engine::wayland
