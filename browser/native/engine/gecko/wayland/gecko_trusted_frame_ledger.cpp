#include "gecko_trusted_frame_ledger.h"
#include <QSet>
#include <limits>
#include <algorithm>

namespace dalinira::engine::wayland::trusted {
bool Document::operator==(const Document &o) const {
  return generation == o.generation && hostStart == o.hostStart && connection == o.connection &&
      windowInstance == o.windowInstance && epoch == o.epoch && pipeline == o.pipeline &&
      window == o.window && tab == o.tab && document == o.document;
}
bool Document::valid() const {
  const auto bounded = [](const QString &s) { return !s.isEmpty() && s.size() <= 64 &&
      std::all_of(s.begin(), s.end(), [](QChar c) { const auto n = c.unicode();
        return (n >= '0' && n <= '9') || (n >= 'a' && n <= 'z') || (n >= 'A' && n <= 'Z') || n == '-'; }); };
  return generation && hostStart && connection && windowInstance && epoch && pipeline &&
      bounded(window) && bounded(tab) && bounded(document);
}
bool Configure::operator==(const Configure &o) const {
  return epoch == o.epoch && serial == o.serial && logical == o.logical && scale120 == o.scale120 && renderFence == o.renderFence;
}
bool QtCommit::operator==(const QtCommit &o) const {
  return candidate == o.candidate && connection == o.connection && surface == o.surface && buffer == o.buffer && serial == o.serial;
}
FrameLedger::FrameLedger(quint64 connection, quint64 surface, qint64 bytes, int layers)
    : limit_(bytes), maxLayers_(layers), qtConnection_(connection), qtSurface_(surface) {}
bool FrameLedger::begin(const Document &doc, const Configure &cfg, const QVector<quint64> &surfaces, qint64 now) {
  if (state_ == State::Invalidated || !qtConnection_ || !qtSurface_ || !doc.valid() || !cfg.epoch || !cfg.renderFence || now < now_ || now < 0 ||
      now > std::numeric_limits<qint64>::max() - 5000 || cfg.logical.width() <= 0 || cfg.logical.height() <= 0 ||
      cfg.logical.width() > 16384 || cfg.logical.height() > 16384 || cfg.scale120 < 120 || cfg.scale120 > 960 ||
      surfaces.isEmpty() || maxLayers_ <= 0 || maxLayers_ > 64 || surfaces.size() > maxLayers_ ||
      limit_ <= 0 || limit_ > 8LL * 1024 * 1024 * 1024) return false;
  const QSet<quint64> unique(surfaces.begin(), surfaces.end());
  if (unique.size() != surfaces.size() || unique.contains(0)) return false;
  const bool first = state_ == State::Empty;
  if (!first && (cfg.epoch <= configure_.epoch || doc.generation != document_.generation ||
      doc.hostStart != document_.hostStart || doc.connection != document_.connection ||
      doc.windowInstance != document_.windowInstance || doc.window != document_.window ||
      doc.epoch < document_.epoch || (doc.epoch == document_.epoch && !(doc == document_)) ||
      (doc == document_ && cfg.renderFence < configure_.renderFence))) return false;
  const qint64 w = (qint64(cfg.logical.width()) * cfg.scale120 + 119) / 120;
  const qint64 h = (qint64(cfg.logical.height()) * cfg.scale120 + 119) / 120;
  if (w > 16384 || h > 16384) return false;
  const qint64 peak = w * h * 4 * 4;
  // Retain only a completely certified scene of THIS document. Transfer
  // ownership of its metadata; don't count a shared alias as another image.
  if (state_ == State::Presented && doc == document_) {
    retained_.clear();
    for (const auto &layer : layers_) if (layer.current) retained_.append(*layer.current);
  } else if (!(doc == document_)) retained_.clear();
  if (first || state_ == State::Presented) deadline_ = now + 5000;
  now_ = now;
  document_ = doc;
  configure_ = cfg;
  // Preserve per-surface sequence high-water marks even through resize.
  QMap<quint64, Layer> next;
  for (quint64 id : surfaces) next.insert(id, Layer{layers_.value(id).lastCommit, {}, {}});
  layers_ = std::move(next);
  presentationPeak_ = qMax(presentationPeak_, peak);
  acked_ = false;
  cancelCandidate();
  if (reservedBytes() > limit_ || now >= deadline_) { invalidate(); return false; }
  return true;
}
bool FrameLedger::observeConfigureAck(const Document &doc, quint64 epoch, quint32 serial) {
  if (state_ != State::Waiting || !(doc == document_) || epoch != configure_.epoch || serial != configure_.serial) return false;
  acked_ = true;
  return true;
}
void FrameLedger::cancelCandidate() {
  candidate_ = 0;
  submitted_.reset();
  presented_.reset();
  state_ = State::Waiting;
}
quint64 FrameLedger::observeCommit(const SurfaceCommit &actual, const RenderCertificate &cert) {
  if (state_ == State::Empty || state_ == State::Invalidated) return 0;
  auto it = layers_.find(actual.surface);
  if (it == layers_.end() || !actual.serial || actual.serial <= it->lastCommit) return 0;
  it->lastCommit = actual.serial;
  if (!(cert.document == document_) || !(cert.configure == configure_) || !acked_ ||
      !actual.buffer || actual.copyBytes <= 0 || actual.copyBytes > limit_ ||
      cert.commit.surface != actual.surface || cert.commit.buffer != actual.buffer ||
      cert.commit.serial != actual.serial || cert.commit.copyBytes != actual.copyBytes || cert.renderTransaction < configure_.renderFence) {
    cancelCandidate();
    it->pending.reset();
    it->current.reset();
    return 0;
  }
  // The candidate manifest is immutable. Correct newer frames of the SAME
  // document/configure can be dropped without copying while its receipt is
  // pending. Otherwise a continuously animating host could starve readiness
  // forever. A mismatched actual commit above still revokes it immediately.
  if (candidate_) return 0;
  cancelCandidate();
  it->pending.reset();
  // Peak includes the previous snapshot of this layer until its replacement
  // has actually been copied. Never reserve after allocation.
  if (actual.copyBytes > limit_ - reservedBytes() || nextId_ == std::numeric_limits<quint64>::max()) {
    invalidate(); return 0;
  }
  const quint64 id = ++nextId_;
  it->pending = Snapshot{cert, id};
  return id;
}
bool FrameLedger::copied(quint64 reservation, bool succeeded) {
  if (state_ != State::Waiting || !reservation) return false;
  for (auto &layer : layers_) if (layer.pending && layer.pending->reservation == reservation) {
    if (!succeeded) { invalidate(); return false; }
    layer.current = std::move(layer.pending);
    layer.pending.reset();
    return true;
  }
  return false;
}
bool FrameLedger::complete() const {
  if (!acked_ || layers_.isEmpty()) return false;
  for (const auto &layer : layers_) if (!layer.current || layer.pending ||
      !(layer.current->certificate.document == document_) || !(layer.current->certificate.configure == configure_)) return false;
  return true;
}
std::optional<QVector<OwnedSnapshot>> FrameLedger::manifest() const {
  if (state_ != State::Waiting || !complete()) return {};
  QVector<OwnedSnapshot> result;
  for (const auto &layer : layers_) result.append(*layer.current);
  return result;
}
quint64 FrameLedger::preparePresentation() {
  if (state_ != State::Waiting || !complete()) return 0;
  if (candidate_) return candidate_; // no unbounded new candidates from repeats
  if (nextId_ == std::numeric_limits<quint64>::max()) { invalidate(); return 0; }
  candidate_ = ++nextId_;
  return candidate_;
}
bool FrameLedger::observeQtCommit(const QtCommit &commit) {
  if (state_ == State::Empty || state_ == State::Invalidated ||
      commit.connection != qtConnection_ || commit.surface != qtSurface_ ||
      !commit.serial || commit.serial <= lastQtCommit_) return false;
  lastQtCommit_ = commit.serial;
  if (!commit.buffer) { invalidate(); return false; }
  if (state_ != State::Waiting || !candidate_ || commit.candidate != candidate_ || !complete()) {
    cancelCandidate();
    return false;
  }
  submitted_ = commit;
  state_ = State::Submitted;
  return true;
}
bool FrameLedger::presented(const PresentationReceipt &receipt) {
  if (state_ != State::Submitted || !submitted_ || !(receipt.commit == *submitted_) || !complete()) return false;
  if (receipt.discarded) {
    cancelCandidate();
    return false;
  }
  // No native commit/configure/topology change may have occurred between
  // composition, outer commit and this exact presentation feedback. A true
  // receipt is provided by the trusted presenter, not a host/content echo.
  state_ = State::Presented;
  candidate_ = 0;
  presented_ = submitted_;
  submitted_.reset();
  retained_.clear();
  return true;
}
void FrameLedger::surfaceDestroyed(quint64 id) {
  if (layers_.contains(id)) invalidate();
}
void FrameLedger::bufferDestroyed(quint64 id) {
  if (state_ == State::Empty || state_ == State::Invalidated) return;
  for (auto &layer : layers_) if (layer.pending && layer.pending->certificate.commit.buffer == id) {
    layer.pending.reset();
    layer.current.reset();
    cancelCandidate();
  }
  // Completed owned copies survive destruction of the original wl_buffer.
}
void FrameLedger::invalidate() {
  state_ = State::Invalidated;
  layers_.clear(); retained_.clear(); submitted_.reset();
  presented_.reset();
  candidate_ = 0; presentationPeak_ = 0; acked_ = false;
}
void FrameLedger::tick(qint64 now) {
  if (now < now_) { invalidate(); return; }
  now_ = now;
  if ((state_ == State::Waiting || state_ == State::Submitted) && now >= deadline_) invalidate();
}
std::optional<Document> FrameLedger::inputDocument() const {
  return inputAllowed() ? std::optional<Document>(document_) : std::nullopt;
}
std::optional<InputLease> FrameLedger::inputLease() const {
  if (!inputAllowed() || !presented_) return {};
  return InputLease{document_, configure_, *presented_};
}
bool FrameLedger::acceptsInput(const InputLease &lease, const Document &nativeCurrent) const {
  return inputAllowed() && presented_ && lease.document == document_ && nativeCurrent == document_ &&
      lease.configure == configure_ && lease.presentation == *presented_;
}
qint64 FrameLedger::retainedBytes() const {
  qint64 n = 0;
  for (const auto &snapshot : retained_) n += snapshot.certificate.commit.copyBytes;
  return n;
}
qint64 FrameLedger::snapshotBytes() const {
  qint64 n = retainedBytes();
  for (const auto &layer : layers_) {
    if (layer.current) n += layer.current->certificate.commit.copyBytes;
    if (layer.pending) n += layer.pending->certificate.commit.copyBytes;
  }
  return n;
}
qint64 FrameLedger::reservedBytes() const { return presentationPeak_ + snapshotBytes(); }
} // namespace dalinira::engine::wayland::trusted
