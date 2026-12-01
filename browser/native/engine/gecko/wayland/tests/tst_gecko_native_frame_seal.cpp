#include "DngFrameSeal.h"
#include <QtTest>
using namespace mozilla::widget;
class TestNativeFrameSeal : public QObject {
  Q_OBJECT
 private slots:
  void exactBufferOnlyOnce() {
    int a=0;DngFrameSeal seal;DngFrameSealRecord record{640,480,7,11};
    QVERIFY(seal.Arm(&a,record));const auto result=seal.Take(&a);
    QVERIFY(result);QCOMPARE(result->document,uint64_t(7));QCOMPARE(result->frame,uint64_t(11));
    QVERIFY(!seal.Take(&a));
  }
  void failedOrSubstitutedAttachConsumesSeal() {
    int a=0,b=0;DngFrameSeal seal;
    QVERIFY(seal.Arm(&a,{640,480,7,11}));
    QVERIFY(!seal.Take(&b));QVERIFY(!seal.Take(&a));
  }
  void nullAttachConsumesSeal() {
    int a=0;DngFrameSeal seal;QVERIFY(seal.Arm(&a,{640,480,7,11}));
    QVERIFY(!seal.Take(nullptr));QVERIFY(!seal.Take(&a));
  }
  void transactionFailureCannotCarryToNextAttach() {
    int a=0;DngFrameSeal seal;QVERIFY(seal.Arm(&a,{640,480,7,11}));
    const auto consumed=seal.Take(&a);QVERIFY(consumed);
    // The caller failed to create its native transaction after consuming.
    QVERIFY(!seal.Take(&a));
    QVERIFY(seal.Arm(&a,{640,480,7,12}));QVERIFY(seal.Take(&a));
  }
  void invalidReplacementClearsOldProof_data() {
    QTest::addColumn<int>("field");
    for(int i=0;i<6;++i)QTest::newRow(qPrintable(QString::number(i)))<<i;
  }
  void invalidReplacementClearsOldProof() {
    QFETCH(int,field);int a=0;DngFrameSeal seal;
    QVERIFY(seal.Arm(&a,{640,480,7,11}));DngFrameSealRecord bad{640,480,7,12};
    switch(field){case 0:bad.width=0;break;case 1:bad.height=-1;break;case 2:bad.document=0;break;
      case 3:bad.frame=0;break;case 4:bad.width=16385;break;case 5:bad.height=16385;break;}
    QVERIFY(!seal.Arm(&a,bad));QVERIFY(!seal.Take(&a));
  }
  void cancelAndNewDocument() {
    int a=0,b=0;DngFrameSeal seal;QVERIFY(seal.Arm(&a,{640,480,7,11}));seal.Cancel();
    QVERIFY(!seal.Take(&a));QVERIFY(seal.Arm(&b,{800,600,8,12}));
    const auto result=seal.Take(&b);QVERIFY(result);QCOMPARE(result->document,uint64_t(8));
  }
};
QTEST_APPLESS_MAIN(TestNativeFrameSeal)
#include "tst_gecko_native_frame_seal.moc"
