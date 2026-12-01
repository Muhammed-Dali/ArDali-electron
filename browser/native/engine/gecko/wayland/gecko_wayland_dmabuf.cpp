#include "gecko_wayland_dmabuf.h"
#include <fcntl.h>
#include <linux/sync_file.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <utility>
#include <climits>

namespace dalinira::engine::wayland {
std::optional<quint64> validateDmaBufLayout(const DmaBufLayout &l,
    const QVector<DmaBufFormat> &negotiated, quint64 limit, QString *why) {
  const auto refuse=[why](const QString &text)->std::optional<quint64>{if(why)*why=text;return {};};
  if(l.pixels.width()<=0 || l.pixels.height()<=0 || l.pixels.width()>16384 || l.pixels.height()>16384 ||
     quint64(l.pixels.width())*quint64(l.pixels.height())>8192ULL*8192)
    return refuse(QStringLiteral("invalid native buffer dimensions"));
  if(l.format!=DmaBufArgb8888 && l.format!=DmaBufXrgb8888)
    return refuse(QStringLiteral("unsupported native pixel format"));
  if(l.planes.size()!=1)return refuse(QStringLiteral("packed RGB requires one plane"));
  const auto &p=l.planes.front();
  // Only linear packed RGB has an extent derivable from stride and height.
  // Tiled/compressed modifiers need their own reviewed layout rules.
  if(p.fd<0 || p.modifier!=0 || p.offset>INT_MAX || p.stride>INT_MAX ||
     p.offset%4 || p.stride%4 || quint64(p.stride)<quint64(l.pixels.width())*4)
    return refuse(QStringLiteral("invalid native buffer plane layout"));
  int matches=0;bool supported=false;
  for(const auto &f:negotiated)
    if(f.format==l.format && f.modifier==p.modifier){++matches;supported=!f.externalOnly;}
  if(matches!=1 || !supported)return refuse(QStringLiteral("native format/modifier not uniquely negotiated for 2D sampling"));
  const quint64 bytes=quint64(p.offset)+quint64(p.stride)*quint64(l.pixels.height());
  if(!limit || bytes>limit || bytes>DmaBufMaxSpanBytes)
    return refuse(QStringLiteral("native buffer span exceeds budget or absolute limit"));
  if(why)why->clear();
  return bytes;
}
void OwnedDmaBufDescriptors::clear() {
  for (const auto &p : layout_.planes) if (p.fd >= 0) ::close(p.fd);
  layout_ = {}; bytes_ = 0;
}
OwnedDmaBufDescriptors::~OwnedDmaBufDescriptors() { clear(); }
OwnedDmaBufDescriptors::OwnedDmaBufDescriptors(OwnedDmaBufDescriptors &&o) noexcept
    : layout_(std::move(o.layout_)), bytes_(std::exchange(o.bytes_, 0)) { o.layout_.planes.clear(); }
OwnedDmaBufDescriptors &OwnedDmaBufDescriptors::operator=(OwnedDmaBufDescriptors &&o) noexcept {
  if (this != &o) { clear(); layout_ = std::move(o.layout_); bytes_ = std::exchange(o.bytes_, 0); o.layout_.planes.clear(); }
  return *this;
}
std::optional<OwnedDmaBufDescriptors> OwnedDmaBufDescriptors::duplicate(const DmaBufLayout &layout,
    const QVector<DmaBufFormat> &formats, quint64 limit, QString *why) {
  const auto bytes = validateDmaBufLayout(layout, formats, limit, why);
  if (!bytes) return {};
  OwnedDmaBufDescriptors result;
  result.layout_ = layout; result.layout_.planes.clear(); result.bytes_ = *bytes;
  for (auto p : layout.planes) {
    p.fd = ::fcntl(p.fd, F_DUPFD_CLOEXEC, 0);
    if (p.fd < 0) { if (why) *why = QStringLiteral("cannot duplicate native buffer descriptor"); return {}; }
    result.layout_.planes.append(p);
  }
  return result;
}
AcquireFenceStatus inspectAcquireFence(int fd) {
  sync_file_info info{};
  if (fd < 0 || ::ioctl(fd, SYNC_IOC_FILE_INFO, &info) < 0) return AcquireFenceStatus::Invalid;
  if (info.status < 0) return AcquireFenceStatus::Failed;
  return info.status > 0 ? AcquireFenceStatus::Signaled : AcquireFenceStatus::Pending;
}
}
