#include "gecko_wayland_frame.h"
#include <QtTest>
#include <limits>
using namespace dalinira::engine::wayland;

class TestWaylandFrame : public QObject {
  Q_OBJECT
 private slots:
  void invalidDpr_data() {
    QTest::addColumn<qreal>("dpr");
    QTest::newRow("zero") << qreal(0);
    QTest::newRow("negative") << qreal(-1);
    QTest::newRow("nan") << std::numeric_limits<qreal>::quiet_NaN();
    QTest::newRow("infinite") << std::numeric_limits<qreal>::infinity();
  }
  void invalidDpr() {
    QFETCH(qreal, dpr);
    QVERIFY(composeFrame(QSize(8, 8), dpr, {}).isNull());
  }
  void invalidLayer_data() {
    QTest::addColumn<QRectF>("source");
    QTest::addColumn<QRectF>("target");
    const auto nan = std::numeric_limits<qreal>::quiet_NaN();
    const auto inf = std::numeric_limits<qreal>::infinity();
    QTest::newRow("nan-source") << QRectF(nan, 0, 2, 2) << QRectF(0, 0, 2, 2);
    QTest::newRow("inf-target") << QRectF(0, 0, 2, 2) << QRectF(0, 0, inf, 2);
    QTest::newRow("outside-owned-copy") << QRectF(0, 0, 5, 2) << QRectF(0, 0, 2, 2);
  }
  void invalidLayer() {
    QFETCH(QRectF, source); QFETCH(QRectF, target);
    QImage image(4, 4, QImage::Format_ARGB32_Premultiplied); image.fill(Qt::red);
    QVERIFY(composeFrame(QSize(8, 8), 1, {{image, source, target}}).isNull());
  }
  void validFrame_data() {
    QTest::addColumn<qreal>("dpr");
    QTest::newRow("dpr1") << qreal(1);
    QTest::newRow("dpr1.5") << qreal(1.5);
    QTest::newRow("dpr2") << qreal(2);
  }
  void validFrame() {
    QFETCH(qreal, dpr);
    QImage image(4, 4, QImage::Format_ARGB32_Premultiplied); image.fill(Qt::red);
    const auto frame = composeFrame((QSizeF(8, 8)*dpr).toSize(), dpr,
                                   {{image, QRectF(0, 0, 4, 4), QRectF(-2, -2, 6, 6)}});
    QVERIFY(!frame.isNull());
    QCOMPARE(frame.devicePixelRatio(), dpr);
    QCOMPARE(frame.pixelColor(0, 0), QColor(Qt::red));
    QCOMPARE(frame.pixelColor(frame.width()-1, frame.height()-1), QColor(Qt::black));
  }
};
QTEST_APPLESS_MAIN(TestWaylandFrame)
#include "tst_gecko_wayland_frame.moc"
