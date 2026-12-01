// Pure protocol-model tests. These simulate trusted native observations;
// they do NOT prove Gecko rendering, Wayland delivery or Qt presentation.
#include "gecko_trusted_frame_ledger.h"
#include <QtTest>
#include <limits>
using namespace dalinira::engine::wayland::trusted;
namespace {
Document doc() { return {1, 2, 3, 4, 1, 5, "win-a", "tab-a", "42"}; }
Configure config(int scale = 120) { return {1, 17, {400, 300}, scale, 10}; }
SurfaceCommit commit(quint64 surface = 1, quint64 serial = 1) {
  return {surface, 100 + serial, serial, 400 * 300 * 4};
}
RenderCertificate cert(SurfaceCommit c = commit(), Document d = doc(), Configure cfg = config()) {
  return {d, cfg, c, 10 + c.serial};
}
bool begin(FrameLedger &l, QVector<quint64> layers = {1}, Configure cfg = config(), Document d = doc(), qint64 now = 0) {
  return l.begin(d, cfg, layers, now) && l.observeConfigureAck(d, cfg.epoch, cfg.serial);
}
bool copy(FrameLedger &l, RenderCertificate c = cert()) {
  const auto reservation = l.observeCommit(c.commit, c);
  return reservation && l.copied(reservation, true);
}
QtCommit submission(FrameLedger &l, quint64 serial = 1) { return {l.preparePresentation(), 90, 91, 1000 + serial, serial}; }
bool publish(FrameLedger &l, quint64 serial = 1) {
  const auto q = submission(l, serial);
  return q.candidate && l.observeQtCommit(q) && l.presented({q, false});
}
}
class TestTrustedFrameLedger : public QObject {
  Q_OBJECT
 private slots:
  void certifiedPresentation_data() {
    QTest::addColumn<int>("scale");
    QTest::newRow("dpr1") << 120;
    QTest::newRow("dpr1.5") << 180;
    QTest::newRow("dpr2") << 240;
  }
  void certifiedPresentation() {
    QFETCH(int, scale);
    FrameLedger l(90, 91);
    const auto cfg = config(scale);
    QVERIFY(begin(l, {1, 2}, cfg));
    QVERIFY(!l.inputAllowed());
    QVERIFY(copy(l, cert(commit(1), doc(), cfg)));
    QVERIFY(!l.preparePresentation()); // a root never certifies a stale child
    QVERIFY(copy(l, cert(commit(2), doc(), cfg)));
    const auto manifest = l.manifest();
    QVERIFY(manifest && manifest->size() == 2);
    const auto q = submission(l);
    QVERIFY(q.candidate);
    QVERIFY(!l.presented({q, false})); // feedback before real Qt commit
    QVERIFY(l.observeQtCommit(q));
    QVERIFY(!l.inputAllowed()); // flush/submission is NOT presentation
    QVERIFY(l.presented({q, false}));
    QVERIFY(l.inputAllowed());
    QVERIFY(l.inputDocument() && *l.inputDocument() == doc());
    QVERIFY(!l.presented({q, false})); // duplicate receipt is inert
  }
  void mismatchedIdentity_data() {
    QTest::addColumn<int>("field");
    for (int i = 0; i < 18; ++i) QTest::newRow(qPrintable(QString::number(i))) << i;
  }
  void mismatchedIdentity() {
    QFETCH(int, field);
    FrameLedger l(90, 91);
    QVERIFY(begin(l));
    auto c = cert();
    switch (field) {
      case 0: ++c.document.generation; break;
      case 1: ++c.document.hostStart; break;
      case 2: ++c.document.connection; break;
      case 3: ++c.document.windowInstance; break;
      case 4: ++c.document.epoch; break;
      case 5: ++c.document.pipeline; break;
      case 6: c.document.window = "win-b"; break;
      case 7: c.document.tab = "tab-b"; break;
      case 8: c.document.document = "43"; break;
      case 9: ++c.configure.epoch; break;
      case 10: ++c.configure.serial; break;
      case 11: c.configure.logical = {640, 420}; break;
      case 12: c.configure.scale120 = 180; break;
      case 13: c.renderTransaction = 9; break;
      case 14: ++c.commit.surface; break;
      case 15: ++c.commit.buffer; break;
      case 16: ++c.commit.serial; break;
      case 17: --c.commit.copyBytes; break;
    }
    QVERIFY(!l.observeCommit(commit(), c));
    QVERIFY(!l.preparePresentation());
    QVERIFY(!l.inputAllowed());
    // A late label cannot change the identity of an already observed commit.
    QVERIFY(!l.observeCommit(commit(), cert()));
    QVERIFY(copy(l, cert(commit(1, 2))));
    QVERIFY(publish(l));
  }
  void copySupersededButCandidateCannotStarve() {
    FrameLedger l(90, 91);
    QVERIFY(begin(l));
    const auto old = l.observeCommit(commit(), cert());
    QVERIFY(old);
    const auto fresh = cert(commit(1, 2));
    const auto next = l.observeCommit(fresh.commit, fresh);
    QVERIFY(next);
    QVERIFY(!l.copied(old, true));
    QVERIFY(l.copied(next, true));
    const auto q = submission(l);
    QVERIFY(l.observeQtCommit(q));
    const qint64 reserved = l.reservedBytes();
    for (quint64 serial = 3; serial < 1003; ++serial) {
      const auto newer = cert(commit(1, serial));
      QVERIFY(!l.observeCommit(newer.commit, newer));
      QCOMPARE(l.reservedBytes(), reserved);
    }
    QVERIFY(l.presented({q, false})); // exact old candidate was really shown
    QVERIFY(l.inputAllowed());
    auto wrongDoc = cert(commit(1, 1003)); ++wrongDoc.document.epoch;
    QVERIFY(!l.observeCommit(wrongDoc.commit, wrongDoc));
    QVERIFY(!l.inputAllowed());
    QVERIFY(!l.presented({q, false}));
    QVERIFY(copy(l, cert(commit(1, 1004))));
    QVERIFY(publish(l, 2));
  }
  void presentationReceiptMustMatchOuterCommit() {
    FrameLedger l(90, 91);
    QVERIFY(begin(l));
    QVERIFY(copy(l));
    auto q = submission(l);
    auto wrong = q;
    ++wrong.connection;
    QVERIFY(!l.observeQtCommit(wrong));
    wrong = q; ++wrong.surface;
    QVERIFY(!l.observeQtCommit(wrong));
    QVERIFY(l.observeQtCommit(q));
    for (int field = 0; field < 5; ++field) {
      wrong = q;
      if (field == 0) ++wrong.candidate;
      if (field == 1) ++wrong.connection;
      if (field == 2) ++wrong.surface;
      if (field == 3) ++wrong.buffer;
      if (field == 4) ++wrong.serial;
      QVERIFY(!l.presented({wrong, false}));
    }
    QVERIFY(!l.inputAllowed());
    QVERIFY(!l.presented({q, true}));
    QCOMPARE(l.state(), FrameLedger::State::Waiting);
    QVERIFY(!l.presented({q, false})); // discarded frame cannot come back
    QVERIFY(publish(l, 2));
  }
  void unrelatedOuterBufferCommitRevokesCandidate() {
    FrameLedger l(90, 91);
    QVERIFY(begin(l)); QVERIFY(copy(l));
    const auto old = submission(l); QVERIFY(l.observeQtCommit(old));
    QVERIFY(!l.observeQtCommit({0, 90, 91, 9999, 2}));
    QVERIFY(!l.presented({old, false}));
    QVERIFY(!l.inputAllowed());
    QVERIFY(publish(l, 3));
    QVERIFY(!l.observeQtCommit({0, 90, 91, 0, 4})); // real outer unmap
    QCOMPARE(l.state(), FrameLedger::State::Invalidated);
    QCOMPARE(l.reservedBytes(), qint64(0));
  }
  void resizeShrinkAndNavigation() {
    FrameLedger l(90, 91);
    QVERIFY(begin(l)); QVERIFY(copy(l)); QVERIFY(publish(l));
    auto cfg = config(); cfg.epoch = 2; cfg.serial = 18; cfg.logical = {200, 150}; cfg.renderFence = 20;
    QVERIFY(l.begin(doc(), cfg, {1}, 100));
    QVERIFY(!l.inputAllowed());
    QCOMPARE(l.retainedBytes(), qint64(400 * 300 * 4));
    QVERIFY(!l.observeConfigureAck(doc(), 1, 17));
    QVERIFY(l.observeConfigureAck(doc(), 2, 18));
    auto c = cert(commit(1, 2), doc(), cfg); c.renderTransaction = 20;
    QVERIFY(copy(l, c)); QVERIFY(publish(l, 2));
    QCOMPARE(l.retainedBytes(), qint64(0));
    auto nextDoc = doc(); ++nextDoc.epoch; nextDoc.document = "43";
    ++cfg.epoch; cfg.serial = 19;
    QVERIFY(l.begin(nextDoc, cfg, {1}, 200));
    QVERIFY(!l.inputDocument());
    QCOMPARE(l.retainedBytes(), qint64(0)); // don't retain another document
    QVERIFY(l.observeConfigureAck(nextDoc, cfg.epoch, cfg.serial));
    c = cert(commit(1, 3), nextDoc, cfg); c.renderTransaction = 21;
    QVERIFY(copy(l, c)); QVERIFY(publish(l, 3));
    QVERIFY(l.inputDocument() && *l.inputDocument() == nextDoc);
  }
  void destructionAndSessionLoss_data() {
    QTest::addColumn<int>("reason");
    QTest::newRow("surface-destroyed") << 0;
    QTest::newRow("navigation-transfer-close-host-loss") << 1;
    QTest::newRow("timeout") << 2;
  }
  void destructionAndSessionLoss() {
    QFETCH(int, reason);
    FrameLedger l(90, 91);
    QVERIFY(begin(l)); QVERIFY(copy(l));
    const auto q = submission(l); QVERIFY(l.observeQtCommit(q));
    if (reason == 0) l.surfaceDestroyed(1);
    if (reason == 1) l.invalidate();
    if (reason == 2) l.tick(5000);
    QCOMPARE(l.state(), FrameLedger::State::Invalidated);
    QCOMPARE(l.reservedBytes(), qint64(0));
    QVERIFY(!l.presented({q, false}));
    QVERIFY(!l.inputAllowed());
    auto cfg = config(); ++cfg.epoch;
    QVERIFY(!l.begin(doc(), cfg, {1}, 5100)); // needs a new binding
  }
  void waitingResizeCannotPostponeTimeout() {
    FrameLedger l(90, 91);
    QVERIFY(begin(l));
    for (int n = 1; n <= 4; ++n) {
      auto cfg = config(); cfg.epoch += n; cfg.serial += n;
      QVERIFY(l.begin(doc(), cfg, {1}, n * 1000));
    }
    l.tick(5000);
    QCOMPARE(l.state(), FrameLedger::State::Invalidated);
    QCOMPARE(l.reservedBytes(), qint64(0));
  }
  void memoryPeakIncludesHeldCurrentAndReplacement() {
    const qint64 image = 400 * 300 * 4;
    FrameLedger l(90, 91, 6 * image);
    QVERIFY(begin(l)); QVERIFY(copy(l)); QVERIFY(publish(l));
    auto cfg = config(); ++cfg.epoch;
    QVERIFY(begin(l, {1}, cfg, doc(), 10));
    QCOMPARE(l.reservedBytes(), 5 * image);
    QVERIFY(copy(l, cert(commit(1, 2), doc(), cfg)));
    QCOMPARE(l.reservedBytes(), 6 * image);
    const auto next = cert(commit(1, 3), doc(), cfg);
    QVERIFY(!l.observeCommit(next.commit, next));
    QCOMPARE(l.state(), FrameLedger::State::Invalidated);
    QCOMPARE(l.reservedBytes(), qint64(0));
  }
  void copyFailureAndBufferLife() {
    FrameLedger l(90, 91);
    QVERIFY(begin(l));
    const auto id = l.observeCommit(commit(), cert()); QVERIFY(id);
    l.bufferDestroyed(commit().buffer);
    QVERIFY(!l.copied(id, true));
    QVERIFY(copy(l, cert(commit(1, 2))));
    l.bufferDestroyed(commit(1, 2).buffer); // copy is now owned
    QVERIFY(publish(l));
    const auto bad = cert(commit(1, 3));
    const auto reservation = l.observeCommit(bad.commit, bad); QVERIFY(reservation);
    QVERIFY(!l.copied(reservation, false));
    QCOMPARE(l.reservedBytes(), qint64(0));
    QVERIFY(!l.inputAllowed());
  }
  void independentWindowsAndBoundedState() {
    FrameLedger a(90, 91), b(90, 92);
    auto other = doc(); other.window = "win-b"; ++other.windowInstance;
    QVERIFY(begin(a)); QVERIFY(begin(b, {1}, config(), other));
    QVERIFY(copy(a)); QVERIFY(copy(b, cert(commit(), other)));
    const auto qa = submission(a); QVERIFY(a.observeQtCommit(qa));
    auto qb = submission(b); qb.surface = 92; QVERIFY(b.observeQtCommit(qb));
    QVERIFY(!a.presented({qb, false}));
    QVERIFY(!b.presented({qa, false}));
    QVERIFY(a.presented({qa, false})); QVERIFY(b.presented({qb, false}));
    a.invalidate(); QVERIFY(b.inputAllowed());
    FrameLedger bounded(90, 91);
    QVector<quint64> tooMany; for (int i = 1; i <= 65; ++i) tooMany.append(i);
    QVERIFY(!bounded.begin(doc(), config(), tooMany, 0));
    QVERIFY(!bounded.begin(doc(), config(), {1, 1}, 0));
    auto extreme = config(); extreme.logical = {std::numeric_limits<int>::max(), 1};
    QVERIFY(!bounded.begin(doc(), extreme, {1}, 0));
    QVERIFY(begin(bounded)); QVERIFY(copy(bounded));
    const auto candidate = bounded.preparePresentation();
    for (int i = 0; i < 10000; ++i) QCOMPARE(bounded.preparePresentation(), candidate);
  }
  void queuedInputCannotChangeItsDocument() {
    FrameLedger l(90, 91);
    QVERIFY(begin(l)); QVERIFY(copy(l)); QVERIFY(publish(l));
    const auto old = l.inputLease(); QVERIFY(old);
    QVERIFY(l.acceptsInput(*old, doc()));
    auto next = doc(); ++next.epoch; next.document = "43";
    QVERIFY(!l.acceptsInput(*old, next)); // native document changed first
    auto cfg = config(); ++cfg.epoch;
    QVERIFY(begin(l, {1}, cfg, next, 100));
    QVERIFY(!l.acceptsInput(*old, doc()));
    QVERIFY(copy(l, cert(commit(1, 2), next, cfg))); QVERIFY(publish(l, 2));
    QVERIFY(!l.acceptsInput(*old, next)); // old event cannot be retargeted
    const auto fresh = l.inputLease(); QVERIFY(fresh);
    QVERIFY(l.acceptsInput(*fresh, next));
    auto wrong = *fresh; ++wrong.presentation.buffer;
    QVERIFY(!l.acceptsInput(wrong, next));
  }
  void configureWrapAndMalformedBounds() {
    FrameLedger l(90, 91);
    auto cfg = config(); cfg.serial = std::numeric_limits<quint32>::max();
    QVERIFY(begin(l, {1}, cfg));
    QVERIFY(copy(l, cert(commit(), doc(), cfg))); QVERIFY(publish(l));
    ++cfg.epoch; cfg.serial = 0; // valid serial wrap; broker epoch must change
    QVERIFY(l.begin(doc(), cfg, {1}, 10));
    QVERIFY(!l.observeConfigureAck(doc(), 1, 0));
    QVERIFY(l.observeConfigureAck(doc(), 2, 0));
    QVERIFY(copy(l, cert(commit(1, 2), doc(), cfg))); QVERIFY(publish(l, 2));
    QVERIFY(!l.begin(doc(), cfg, {1}, 11)); // replay does not reset the ledger
    QVERIFY(l.inputAllowed());
    FrameLedger bounded(90, 91);
    auto invalid = doc(); invalid.document = QString(65, QLatin1Char('a'));
    QVERIFY(!bounded.begin(invalid, config(), {1}, 0));
    invalid = doc(); invalid.document = QString::fromUtf8("\xd0\xb0");
    QVERIFY(!bounded.begin(invalid, config(), {1}, 0));
    cfg = config(); cfg.scale120 = std::numeric_limits<int>::max();
    QVERIFY(!bounded.begin(doc(), cfg, {1}, 0));
    FrameLedger small(90, 91, 1);
    QVERIFY(!small.begin(doc(), config(), {1}, 0));
    QCOMPARE(small.reservedBytes(), qint64(0));
    FrameLedger excessiveLimit(90, 91, std::numeric_limits<qint64>::max());
    QVERIFY(!excessiveLimit.begin(doc(), config(), {1}, 0));
    FrameLedger excessiveLayers(90, 91, 512LL * 1024 * 1024, 1000);
    QVERIFY(!excessiveLayers.begin(doc(), config(), {1}, 0));
    FrameLedger missingTarget(0, 0);
    QVERIFY(!missingTarget.begin(doc(), config(), {1}, 0));
  }
};
QTEST_GUILESS_MAIN(TestTrustedFrameLedger)
#include "tst_gecko_trusted_frame_ledger.moc"
