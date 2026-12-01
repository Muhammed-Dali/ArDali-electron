#pragma once

// Protocol model, NOT an authorization adapter for the existing compositor.
// All observe* inputs below are trusted native observations, never JSON/actor
// messages. No caller is installed in the product until Gecko and Qt can
// produce these observations. Resource IDs are non-reused broker instance
// cookies, NOT wl_resource numeric IDs or pointers.
#include <QMap>
#include <QSize>
#include <QString>
#include <QVector>
#include <optional>

namespace dalinira::engine::wayland::trusted {

struct Document {
  quint64 generation = 0, hostStart = 0, connection = 0, windowInstance = 0, epoch = 0, pipeline = 0;
  QString window, tab, document;
  bool operator==(const Document &o) const;
  bool valid() const;
};
struct Configure {
  quint64 epoch = 0; // broker epoch, never wraps with the xdg serial
  quint32 serial = 0;
  QSize logical;
  int scale120 = 120;
  quint64 renderFence = 0; // trusted native layout/renderer transaction fence
  bool operator==(const Configure &o) const;
};
struct SurfaceCommit {
  quint64 surface = 0, buffer = 0, serial = 0;
  qint64 copyBytes = 0;
};
struct RenderCertificate {
  Document document;
  Configure configure;
  SurfaceCommit commit;
  quint64 renderTransaction = 0;
};
struct QtCommit {
  quint64 candidate = 0, connection = 0, surface = 0, buffer = 0, serial = 0;
  bool operator==(const QtCommit &o) const;
};
struct PresentationReceipt {
  QtCommit commit;
  bool discarded = false;
};
struct InputLease {
  Document document;
  Configure configure;
  QtCommit presentation;
};
struct OwnedSnapshot {
  RenderCertificate certificate;
  // Broker allocation key for the immutable owned image AND the applied
  // source/destination/scale/tree geometry captured with it, never wl_buffer ID.
  quint64 reservation = 0;
};

class FrameLedger {
 public:
  enum class State { Empty, Waiting, Submitted, Presented, Invalidated };
  explicit FrameLedger(quint64 qtConnection, quint64 qtSurface,
                       qint64 byteLimit = 512LL * 1024 * 1024, int maxLayers = 64);
  FrameLedger(const FrameLedger &) = delete;
  FrameLedger &operator=(const FrameLedger &) = delete;
  // A resize keeps the prior certified scene. A document change drops it.
  // Waiting resizes never extend the original deadline (monotonic ms).
  bool begin(const Document &, const Configure &, const QVector<quint64> &surfaces, qint64 now);
  bool observeConfigureAck(const Document &, quint64 configureEpoch, quint32 serial);
  // Observe the real wl_surface.commit first. A mismatched certificate keeps
  // input closed. A nonzero return reserves bytes BEFORE copying client SHM.
  // Zero also means a same-epoch frame was deliberately dropped while an
  // immutable candidate is pending; no SHM copy may follow a zero return.
  quint64 observeCommit(const SurfaceCommit &, const RenderCertificate &);
  bool copied(quint64 reservation, bool succeeded);
  // The presenter must compose EXACTLY this manifest, from owned copies.
  // It must not recapture/re-read SHM or add an unlisted visible layer.
  std::optional<QVector<OwnedSnapshot>> manifest() const;
  quint64 preparePresentation();
  bool observeQtCommit(const QtCommit &);
  bool presented(const PresentationReceipt &);
  void surfaceDestroyed(quint64 surface);
  void bufferDestroyed(quint64 buffer); // before copy: revoke reservation
  void invalidate(); // navigation away, transfer, close, host/session lost
  void tick(qint64 now);
  State state() const { return state_; }
  bool inputAllowed() const { return state_ == State::Presented; }
  std::optional<Document> inputDocument() const;
  std::optional<InputLease> inputLease() const;
  // Check AGAIN at native dispatch against the native current document;
  // input already queued before a document swap cannot acquire new authority.
  bool acceptsInput(const InputLease &, const Document &nativeCurrent) const;
  qint64 reservedBytes() const;
  qint64 retainedBytes() const;

 private:
  using Snapshot = OwnedSnapshot;
  struct Layer { quint64 lastCommit = 0; std::optional<Snapshot> current, pending; };
  bool complete() const;
  void cancelCandidate();
  qint64 snapshotBytes() const;
  State state_ = State::Empty;
  Document document_;
  Configure configure_;
  QMap<quint64, Layer> layers_;
  QVector<Snapshot> retained_;
  qint64 limit_, presentationPeak_ = 0, deadline_ = 0, now_ = 0;
  int maxLayers_;
  quint64 qtConnection_, qtSurface_;
  bool acked_ = false;
  quint64 nextId_ = 0, candidate_ = 0, lastQtCommit_ = 0;
  std::optional<QtCommit> submitted_;
  std::optional<QtCommit> presented_;
};
} // namespace dalinira::engine::wayland::trusted
