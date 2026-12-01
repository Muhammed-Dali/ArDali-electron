// Opt-in acceptance harness. Never run by the synthetic suite or CTest.
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonArray>
#include <QLineEdit>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QUuid>
#include <QCryptographicHash>
#include "gecko_wayland_host_connection.h"
#include "gecko_wayland_keyboard.h"
#include "gecko_wayland_presentation_adapter.h"
#include "gecko_wayland_page_window.h"
#include "../gecko_session.h"
#include "../gecko_presentation_backend.h"

using namespace dalinira::engine;
using namespace dalinira::engine::wayland;
static QString root;
static QJsonObject report;
static bool synthetic=false;
static void saveReport() { QFile f(root+"/result.json");if(f.open(QIODevice::WriteOnly))f.write(QJsonDocument(report).toJson()); }
static std::function<void()> cleanupOnFailure;
#define REQUIRE(condition) do { if(!(condition)){if(cleanupOnFailure){auto fn=std::move(cleanupOnFailure);cleanupOnFailure=nullptr;fn();}report["passed"]=false;report["failure"]=QStringLiteral(#condition);saveReport();qCritical()<<#condition;return 1;} } while(false)
static bool waitFor(const std::function<bool()> &condition) { return QTest::qWaitFor(condition,30000); }
static bool completed(GeckoRequest *request) { return waitFor([&]{return request->isFinished();})&&request->status()=="completed"; }
static QColor pixel(GeckoWaylandPageWindow *page,qreal x,qreal y) {
  const QImage image=page->presentedFrame();if(image.isNull())return {};
  return image.pixelColor(qBound(0,qRound(x*image.devicePixelRatio()),image.width()-1),
                          qBound(0,qRound(y*image.devicePixelRatio()),image.height()-1));
}
// The fixture's four quadrants reach every edge of the page: a title bar,
// a CSD shadow or a frame of another size breaks a sampled edge pixel.
// Rows y=1 and y=h-2, columns x=1 and x=w-2 (every 4 logical px, not within
// 3 px of the quadrant boundaries) and the four corners.
static QStringList edgeViolations(const QImage &frame,QSize logical,const QColor &tl,const QColor &tr,const QColor &bl,const QColor &br) {
  QStringList bad;
  if(frame.isNull()){bad<<"no frame";return bad;}
  const qreal dpr=frame.devicePixelRatio();const int w=logical.width(),h=logical.height();
  auto want=[&](int x,int y){return y<h/2 ? (x<w/2?tl:tr) : (x<w/2?bl:br);};
  auto check=[&](int x,int y){
    if(qAbs(x-w/2)<3||qAbs(y-h/2)<3)return;
    const QColor got=frame.pixelColor(qBound(0,qRound((x+0.5)*dpr-0.5),frame.width()-1),qBound(0,qRound((y+0.5)*dpr-0.5),frame.height()-1));
    if(got!=want(x,y)&&bad.size()<20)bad<<QStringLiteral("(%1,%2)=%3 want %4").arg(x).arg(y).arg(got.name(),want(x,y).name());
  };
  for(int x=1;x<w-1;x+=4){check(x,1);check(x,h-2);}
  for(int y=1;y<h-1;y+=4){check(1,y);check(w-2,y);}
  check(0,0);check(w-1,0);check(0,h-1);check(w-1,h-1);
  return bad;
}
static int inner(QApplication &app,const QString &gre,const QString &hostApp) {
  report["scope"]=synthetic ? "synthetic supervisor review; NOT real Gecko acceptance" :
      "real Gecko software Wayland, native Qt parent on private outer compositor";
  report["realGecko"]=!synthetic;
  QString why;
  auto transport=std::make_shared<GeckoWaylandHostConnection>(QStringLiteral("/tmp/runtime"));
  if(!transport->platformUsable(&why))report["platformRefused"]=why;
  REQUIRE(transport->platformUsable(&why));
  QTcpServer server;REQUIRE(server.listen(QHostAddress::LocalHost,0));
  const QString url=QStringLiteral("http://127.0.0.1:%1/fixture").arg(server.serverPort());
  const QByteArray html=R"HTML(<!doctype html><meta charset="utf-8"><meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'"><style>html,body{margin:0;width:100%;height:100%;overflow:hidden}body{display:grid;grid-template-columns:1fr 1fr;grid-template-rows:1fr 1fr}#a{background:#f00}#b{background:#0f0}#c{background:#00f}#d{background:#ff0}input{position:fixed;left:45%;top:45%;width:10%}input:focus{background:#123456}</style><div id=a></div><div id=b></div><div id=c></div><div id=d></div><input autofocus><script>const q=id=>document.getElementById(id).style;const inp=document.querySelector('input');document.addEventListener('keydown',e=>{if(e.key==='a')q('a').background='#0ff';if(e.key==='b')q('a').background='#000';if(e.key==='i')q('c').background='#808080';if(e.key==="'")q('c').background='#000';if(e.key==='\u0131')q('d').background='#800080';if(e.key==='z')q('d').background='#008000'});inp.addEventListener('input',()=>{if(inp.value==='a'+'i'+'\u0131')q('b').background='#008080'});document.addEventListener('pointerdown',e=>{q('b').background='#f0f';const el=document.elementFromPoint(e.clientX,e.clientY);if(el&&el.id==='c'&&inp.value==='a'+'i'+'\u0131')el.style.background='#fff'});</script>)HTML";
  QObject::connect(&server,&QTcpServer::newConnection,&app,[&]{
    while(auto *socket=server.nextPendingConnection()) {
      QObject::connect(socket,&QTcpSocket::disconnected,socket,&QObject::deleteLater);
      QObject::connect(socket,&QTcpSocket::readyRead,socket,[socket,html]{
        QByteArray request=socket->property("request").toByteArray()+socket->readAll();
        if(request.size()>16384){socket->abort();return;}
        socket->setProperty("request",request);
        if(!request.contains("\r\n\r\n"))return;
        const bool allowed=request.startsWith("GET /fixture HTTP/");
        const QByteArray body=allowed?html:QByteArray();
        socket->write((allowed?QByteArray("HTTP/1.1 200 OK\r\n"):QByteArray("HTTP/1.1 404 Not Found\r\n"))+
          "Content-Type: text/html; charset=utf-8\r\nContent-Length: "+QByteArray::number(body.size())+
          "\r\nConnection: close\r\n\r\n"+body);socket->disconnectFromHost();
      });
    }
  });
  GeckoSession session;
  bool hostWindowActive=false;
  QObject::connect(&session,&GeckoSession::eventReceived,&app,[&](const QJsonObject &event){
    if(event["type"]=="focus"&&event["windowId"]==session.primaryWindowId())hostWindowActive=event["active"].toBool();
  });
  QObject::connect(&session,&GeckoSession::disconnected,&app,[&](const QString &reason){report["disconnected"]=reason;saveReport();});
  QObject::connect(&session,&GeckoSession::viewCreated,&app,[&](GeckoSessionView *view,const QString &){
    auto answer=[view,url](const QJsonObject &request){view->answerNetwork(request["networkId"].toString(),request["url"].toString()==url?"allow":"block");};
    QObject::connect(view,&GeckoSessionView::networkRequested,view,answer);
    for (const auto &request : view->takeHeldRequests()) answer(request);
  });
  QDir().mkpath(root+"/runtime");QFile(root+"/runtime").setPermissions(QFile::ReadOwner|QFile::WriteOwner|QFile::ExeOwner);
  GeckoSession::Config config;config.runtime={gre,hostApp};config.runtimeRoot=root+"/runtime";
  config.ipcRoot="/tmp/runtime";config.logFile=root+"/gecko-host.log";
  config.multiWindow=true;config.networkFilter=true;
  config.display=GeckoHostProcess::Display::SoftwareWaylandPrototype;config.nativeDisplay=transport;
  const bool started=session.start(config,&why);
  if(!started)report["startRefused"]=why;
  REQUIRE(started);
#ifdef DNG_SNAPSHOT_AUDIT_PROBE
  report["scope"]="SHM reference diagnostic; NOT normal product acceptance";
  report["snapshotReferenceAudit"]=true;
  report["snapshotAuditEnabledAt"]="resize";
#endif
  cleanupOnFailure=[&]{
    if(session.state()==GeckoSession::State::Ready)completed(session.shutdown());
    report["cleanup"]=session.stopHost(10000);
  };
  REQUIRE(waitFor([&]{return session.state()==GeckoSession::State::Ready&&!session.views().isEmpty();}));
  REQUIRE(session.supportsEmbeddedDisplaySize());
  QWidget owner;owner.setWindowTitle("DNG-HOST "+qEnvironmentVariable("DNG_NATIVE_PARENT_TAG"));owner.resize(400,300);
  owner.show();owner.activateWindow();
  auto *adapter=transport->createPresentation(&session,&owner);
  auto *container=adapter->attach(session.hostPid(),"DNG-HOST "+session.windowTag(session.primaryWindowId()),&owner,&why);
  REQUIRE(container);container->resize(owner.size());container->show();
  REQUIRE(QTest::qWaitForWindowExposed(&owner));adapter->synchronizePresentation(container);
  auto *page=transport->compositor()->page(session.generation(),session.primaryWindowId(),&why);REQUIRE(page);
  REQUIRE(waitFor([&]{return page->isExposed();}));
  QObject::connect(page,&GeckoWaylandPageWindow::contentReady,&app,[&]{
    if(!report.contains("firstContent")) {report["firstContent"]=page->inspect();saveReport();}
  });
  // Every content frame carries what it was composed from (recorded by the
  // page window at composition time): the client's window geometry, the root
  // content size and the page size. Until the resize, every content frame
  // must be composed from a commit of exactly the FIRST content frame's page
  // size, and every frame showing the fixture is the fixture up to every
  // edge. After resize, EVERY output frame (including temporary scaling of
  // an old owned buffer) must be edge-exact. Separately require a genuinely
  // resized client scene; a scaled old scene cannot satisfy that condition.
  QStringList frameViolations;int contentFrames=0,fixtureFrames=0,resizedFrames=0,transitionalFrames=0,fencedFrames=0;
  bool auditFixture=true,resized=false;QString firstPageSize;
  QColor afterTl=Qt::cyan,afterTr=Qt::magenta,afterBl=QColor(0x80,0x80,0x80),afterBr=QColor(0x80,0,0x80);
  // Post-resize input changes the fixture on purpose: stage 0 -> click on c
  // (bottom-left white) -> key z (bottom-right green). A frame may show the
  // confirmed stage or the one the probe has just requested, nothing else.
  struct Stage { QColor bl, br; };
  const QList<Stage> stages{{afterBl, afterBr}, {Qt::white, afterBr}, {Qt::white, QColor(0, 0x80, 0)}};
  int confirmedStage = 0, requestedStage = 0;
  auto violation=[&](const QString &v){if(frameViolations.size()<40)frameViolations<<v;};
  QObject::connect(page,&GeckoWaylandPageWindow::framePresented,&app,[&](const QImage &frame){
    if(frame.text("dngSized").isEmpty())return;  // no client content in this frame
    ++contentFrames;
    const QString geometry=frame.text("dngWindowGeometry"),rootSize=frame.text("dngRootSize"),pageSize=frame.text("dngPageSize");
    if(firstPageSize.isEmpty())firstPageSize=pageSize;
    const QSize logical=frame.deviceIndependentSize().toSize();
    auto at=[&](qreal x,qreal y){return frame.pixelColor(qBound(0,qRound(x*frame.devicePixelRatio()),frame.width()-1),
                                                         qBound(0,qRound(y*frame.devicePixelRatio()),frame.height()-1));};
    if(!resized && frame.text("dngFenced")=="1") {
      ++fencedFrames;  // a document fence: the last coherent frame, no input
    } else if(!resized) {
      if(geometry!=firstPageSize||rootSize!=firstPageSize||pageSize!=firstPageSize||frame.text("dngSized")!="1")
        violation(QStringLiteral("frame %1 composed from geometry %2 / root %3 on page %4, first page %5").arg(contentFrames).arg(geometry,rootSize,pageSize,firstPageSize));
      if(auditFixture&&at(100,75)==QColor(Qt::red)&&at(300,75)==QColor(Qt::green)) {
        ++fixtureFrames;
        for(const QString &v:edgeViolations(frame,logical,Qt::red,Qt::green,Qt::blue,Qt::yellow))
          violation(QStringLiteral("fixture frame %1: %2").arg(fixtureFrames).arg(v));
      }
    } else if(pageSize=="640x420") {
      QStringList edges=edgeViolations(frame,logical,afterTl,afterTr,stages[confirmedStage].bl,stages[confirmedStage].br);
      if(!edges.isEmpty()&&requestedStage>confirmedStage&&
         edgeViolations(frame,logical,afterTl,afterTr,stages[requestedStage].bl,stages[requestedStage].br).isEmpty())
        edges.clear();
      for(const QString &v:edges)
        violation(QStringLiteral("resize output %1 (scaled %2): %3").arg(resizedFrames+transitionalFrames+1)
          .arg(frame.text("dngResizeScaled"),v));
      if(!edges.isEmpty() && !QFile::exists(root+"/resize-first-violation.png")) {
        frame.save(root+"/resize-first-violation.png");
        report["firstViolationLayers"]=QJsonDocument::fromJson(frame.text("dngLayers").toUtf8()).array();
        saveReport();
      }
      if(frame.text("dngSized")=="1") {
        ++resizedFrames;
      } else if(resizedFrames>0) {
        violation(QStringLiteral("mis-sized frame after the client's resize: geometry %1 root %2").arg(geometry,rootSize));
      } else {
        ++transitionalFrames;
      }
    }
  });
  REQUIRE(adapter->inspect(&owner,container)["insideQtTopLevel"].toBool());
  REQUIRE(completed(session.submit("present_window",{{"windowId",session.primaryWindowId()},
    {"width",qRound(container->width()*adapter->hostDevicePixelRatio(container->devicePixelRatioF()))},
    {"height",qRound(container->height()*adapter->hostDevicePixelRatio(container->devicePixelRatioF()))}})));
  REQUIRE(waitFor([&]{return adapter->hasSurface()&&page->framesPresented()>0;}));
  REQUIRE(waitFor([&]{return adapter->focusEmbedded();}));
  if(!synthetic)REQUIRE(waitFor([&]{return hostWindowActive;}));
  auto *view=session.views().first();REQUIRE(completed(view->load(QUrl(url))));
  const bool rendered=waitFor([&]{return !view->isLoading()&&!page->isAwaitingContentReady()&&pixel(page,100,75)==Qt::red&&pixel(page,300,75)==Qt::green&&pixel(page,100,225)==Qt::blue;});
  if(!rendered) {
    report["presentationFailure"]=page->inspect();report["viewFailure"]=view->snapshot();
    report["admissionFailure"]=transport->compositor()->counters();
    report["pageVisible"]=page->isVisible();report["pageExposed"]=page->isExposed();
    report["ownerSize"]=QStringLiteral("%1x%2").arg(owner.width()).arg(owner.height());
    page->presentedFrame().save(root+"/failed-frame.png");
  }
  REQUIRE(rendered);
  REQUIRE(page->presentedFrame().save(root+"/fixture-first.png"));
  report["fixturePresentation"]=page->inspect();
  REQUIRE(waitFor([&]{return fixtureFrames>0;}));  // the queued framePresented of the fixture frame
  auditFixture=false;
  report["contentFrames"]=contentFrames;report["fixtureFrames"]=fixtureFrames;report["firstPageSize"]=firstPageSize;
  report["frameViolations"]=QJsonArray::fromStringList(frameViolations);report["misSizedFramesBeforeResize"]=page->misSizedFrames();report["fencedFramesBeforeResize"]=page->fencedFrames();saveReport();
  REQUIRE(fixtureFrames>0);
  REQUIRE(firstPageSize==QStringLiteral("400x300"));
  REQUIRE(frameViolations.isEmpty());
  REQUIRE(page->misSizedFrames()==0);
  REQUIRE(waitFor([&]{return adapter->focusEmbedded();}));
  if(!synthetic)REQUIRE(waitFor([&]{return hostWindowActive;}));
  // The real key path: hardware keys (evdev codes) are injected at the OUTER
  // compositor's seat, i.e. the session; Qt (Wayland client) turns them into
  // key events with native scan codes for the browser window; the adapter
  // forwards them to the page window, whose forwardKey applies the key
  // filter and the gate and sends them to this compositor's seat keyboard,
  // which the host interprets with the session keymap (Turkish Q).
  SeatKeyboard *seat=transport->compositor()->seatKeyboard();REQUIRE(seat);
  report["keymapLayout"]=seat->keymapLayout();report["sessionKeyboard"]=transport->compositor()->counters()["sessionKeyboard"];
  REQUIRE(transport->compositor()->counters()["sessionKeyboard"].toBool());
  REQUIRE(waitFor([&]{return seat->keymapLayout()==QStringLiteral("Turkish");}));
  int keyRequest=0;
  auto inject=[&](const QString &codes){
    const int seq=++keyRequest;
    QFile request(root+"/key-request.tmp");
    if(!request.open(QIODevice::WriteOnly))return false;
    request.write(QStringLiteral("%1 %2").arg(seq).arg(codes).toUtf8());request.close();
    if(!QFile::rename(root+"/key-request.tmp",root+"/key-request"))return false;
    return waitFor([&]{return QFile::exists(root+QStringLiteral("/key-done-%1").arg(seq));});
  };
  // Native window activation is not proof that HTML autofocus has finished.
  // Focus the fixture's visible input by a native pointer gesture first.
  QTest::mouseClick(page,Qt::LeftButton,Qt::NoModifier,QPoint(200,145));
  container->setFocus(Qt::OtherFocusReason);
  // On Wayland the container may retain Qt's top-level focus window; the
  // adapter's gated widget filter then routes keys to this native page.
  REQUIRE(waitFor([&]{return adapter->focusEmbedded();}));
  if(!synthetic) {
    REQUIRE(waitFor([&]{return pixel(page,215,145)==QColor(0x12,0x34,0x56);}));
  }
  REQUIRE(inject("30"));  // KEY_A: 'a'
  REQUIRE(waitFor([&]{return pixel(page,100,75)==Qt::cyan;}));
  // The browser's shortcut decision point consumes KEY_B: it never reaches
  // content (it would turn the first quadrant black).
  auto *wayland=static_cast<GeckoWaylandPresentationAdapter *>(adapter);
  const int consumedBefore=page->inspect()["keysConsumed"].toInt();
  wayland->setKeyFilter([](const QKeyEvent &e){return e.key()==Qt::Key_B;});
  REQUIRE(inject("48"));
  QTest::qWait(500);
  REQUIRE(pixel(page,100,75)==Qt::cyan);
  REQUIRE(page->inspect()["keysConsumed"].toInt()>consumedBefore);
  wayland->setKeyFilter({});
  // Layout-dependent keys: KEY_APOSTROPHE is 'i' and KEY_I is the dotless
  // 'ı' on Turkish Q ("'" and 'i' on US). The input must then hold "aiı".
  REQUIRE(inject("40 23"));
  const bool turkish=waitFor([&]{return pixel(page,100,225)==QColor(0x80,0x80,0x80)&&pixel(page,300,225)==QColor(0x80,0,0x80)&&
                                       pixel(page,300,75)==QColor(0,0x80,0x80);});
  report["turkishKeys"]=QJsonArray{pixel(page,100,225).name(),pixel(page,300,225).name(),pixel(page,300,75).name()};saveReport();
  REQUIRE(turkish);
  // Copy with a selection, through the same path: Ctrl+A in the focused
  // input, then Ctrl+C. The toolkit creates a wl_data_source and sets the
  // selection; the inert endpoint keeps the client connected.
  const QJsonObject countersBeforeCopy=transport->compositor()->counters();
  REQUIRE(inject("+29 30 46 -29"));
  QTest::qWait(500);
  report["afterCopy"]=transport->compositor()->counters();saveReport();
  REQUIRE(session.state()==GeckoSession::State::Ready);REQUIRE(adapter->hasSurface());
  REQUIRE(transport->compositor()->counters()["clientsGone"].toInt()==countersBeforeCopy["clientsGone"].toInt());
  REQUIRE(transport->compositor()->counters()["inertSelections"].toInt()>countersBeforeCopy["inertSelections"].toInt());
  // Still responsive after the copy.
  QTest::mouseClick(page,Qt::LeftButton,Qt::NoModifier,QPoint(300,75));
  REQUIRE(waitFor([&]{return pixel(page,300,75)==Qt::magenta;}));
  QLineEdit address(&owner);address.setGeometry(0,0,200,24);address.setAttribute(Qt::WA_NativeWindow);address.show();
  adapter->keepBelowOverlay(&address);adapter->focusQt(&owner);address.setFocus();
  REQUIRE(!adapter->ownsKeyboardFocus());QTest::keyClick(&address,Qt::Key_B);
  REQUIRE(address.text()=="b");REQUIRE(pixel(page,100,75)==Qt::cyan);address.hide();
  resized=true;
#ifdef DNG_SNAPSHOT_AUDIT_PROBE
  transport->compositor()->setSnapshotAuditForTesting(true);
#endif
  QFile resize(root+"/resize-request");REQUIRE(resize.open(QIODevice::WriteOnly));resize.write("640 420");resize.close();
  REQUIRE(waitFor([&]{return owner.size()==QSize(640,420);}));container->resize(owner.size());adapter->synchronizePresentation(container);
  REQUIRE(waitFor([&]{return page->lastConfigureSize()==container->size()&&pixel(page,480,315)==QColor(0x80,0,0x80);}));
  // Resized: every frame composed from the client's 640x420 commit is the
  // whole page area, edge to edge (judged per frame in the handler above).
  REQUIRE(waitFor([&]{return resizedFrames>0;}));
  QTest::qWait(300);
  report["resizedFrames"]=resizedFrames;report["transitionalFrames"]=transitionalFrames;report["fencedFrames"]=fencedFrames;
  report["frameViolations"]=QJsonArray::fromStringList(frameViolations);saveReport();
  REQUIRE(frameViolations.isEmpty());
  REQUIRE(page->inspect()["windowGeometry"].toString()==QStringLiteral("0,0 640x420"));
  // dng_frame_seal_v1: the resize fence is lifted by a renderer seal for an
  // applied 640x420 commit, well before its 5 s fail-closed deadline.
  REQUIRE(QTest::qWaitFor([&]{return !page->isAwaitingContentReady();},4000));
  REQUIRE(!page->hasPresentationFailed());
  report["fencesCertified"]=page->inspect()["fencesCertified"].toInt();
  report["sealCounters"]=transport->compositor()->counters();saveReport();
  REQUIRE(page->inspect()["fencesCertified"].toInt()>=1);
  REQUIRE(transport->compositor()->counters()["sealsAccepted"].toInt()>=1);
  // Display and input agree after the resize: a click on quadrant c at its
  // resized position is hit-tested by the page onto element c, and a real
  // key reaches content.
  requestedStage=1;
  QTest::mouseClick(page,Qt::LeftButton,Qt::NoModifier,QPoint(160,315));
  REQUIRE(waitFor([&]{return pixel(page,160,315)==Qt::white;}));
  confirmedStage=1;
  container->setFocus();REQUIRE(waitFor([&]{return adapter->focusEmbedded();}));
  requestedStage=2;
  REQUIRE(inject("44"));  // KEY_Z
  REQUIRE(waitFor([&]{return pixel(page,480,315)==QColor(0,0x80,0);}));
  confirmedStage=2;
  QTest::qWait(300);
  // Every frame after the resize, including those after the input steps,
  // matched a legitimate fixture stage edge to edge.
  report["postResizeInput"]=true;report["frameViolations"]=QJsonArray::fromStringList(frameViolations);saveReport();
  REQUIRE(frameViolations.isEmpty());
  REQUIRE(page->presentedFrame().save(root+"/fixture-resized.png"));report["resizedPresentation"]=page->inspect();
  report["admission"]=transport->compositor()->counters();
  REQUIRE(waitFor([&]{return !view->isLoading()&&!view->documentId().isEmpty();}));
  cleanupOnFailure=nullptr;
  REQUIRE(completed(session.shutdown()));const auto cleanup=session.stopHost(10000);
  report["cleanup"]=cleanup;REQUIRE(cleanup["how"]=="graceful"&&cleanup["leftoversKilled"].toArray().isEmpty());
  REQUIRE(!QFile::exists(transport->socketPath()));
  report["passed"]=true;saveReport();qInfo()<<(synthetic?"PASS synthetic sealed probe":"PASS real Gecko private native Wayland probe");
  return 0;
}
static int outer(QApplication &,const QString &gre,const QString &hostApp) {
  GeckoWaylandCompositor compositor;GeckoWaylandCompositor::Options options;
  options.runtimeDirectory="/tmp/runtime";options.socketName="outer";QString why;
  // The outer compositor plays the desktop session: Turkish Q, the operator's
  // layout. The inner compositor must take it over from its session seat.
  options.keymap.layout=QStringLiteral("tr");
  REQUIRE(compositor.start(options,&why));
  const QString tag=QUuid::createUuid().toString(QUuid::Id128);
  QProcess child;QProcessEnvironment env;
  for(const QString &key:{QStringLiteral("PATH"),QStringLiteral("LANG"),QStringLiteral("HOME"),QStringLiteral("XDG_RUNTIME_DIR")})env.insert(key,qEnvironmentVariable(key.toLocal8Bit().constData()));
  env.insert("QT_QPA_PLATFORM","wayland");env.insert("QT_WAYLAND_CLIENT_BUFFER_INTEGRATION","none");
  env.insert("WAYLAND_DISPLAY",compositor.socketPath());env.insert("DNG_NATIVE_PARENT_TAG",tag);
  env.insert("DBUS_SESSION_BUS_ADDRESS","disabled:");env.insert("DBUS_SYSTEM_BUS_ADDRESS","disabled:");
  env.insert("QT_FORCE_STDERR_LOGGING","1");env.insert("QT_LOGGING_RULES","dalinira.gecko.*=true");
  env.insert("DALINIRA_WAYLAND_SHM_AUDIT",qEnvironmentVariable("DALINIRA_WAYLAND_SHM_AUDIT"));
  env.insert("DALINIRA_GECKO_HOST_TESTS","1");env.insert("DALINIRA_REAL_WAYLAND_ACCEPTANCE","1");
  child.setProcessEnvironment(env);child.setStandardOutputFile(root+"/inner.log");child.setStandardErrorFile(root+"/inner.log",QIODevice::Append);
  QStringList arguments{"--real-gecko","--inner","--gre",gre,"--host-app",hostApp,"--root",root};
  if(synthetic)arguments<<"--synthetic";
  child.start(QCoreApplication::applicationFilePath(),arguments);
  REQUIRE(child.waitForStarted(5000));const auto proc=readProcStat(child.processId());REQUIRE(proc);
  REQUIRE(compositor.registerHost(child.processId(),proc->startTime,1,&why));
  auto *page=compositor.expectSurface({child.processId(),tag,1,QStringLiteral("native-parent")},&why);REQUIRE(page);
  QWidget top;top.resize(400,300);auto *container=QWidget::createWindowContainer(page,&top);container->resize(400,300);top.show();top.activateWindow();
  REQUIRE(QTest::qWaitFor([&]{
    if(page->hasSurface())page->focusEmbedded();
    // Hardware keys for the inner browser window: "<seq> <code>..." with
    // "+c"/"-c" for press/release and "c" for both, sent by this (session)
    // compositor's seat keyboard to whatever has its keyboard focus.
    QFile request(root+"/key-request");
    if(request.exists()&&request.open(QIODevice::ReadOnly)) {
      const QStringList words=QString::fromUtf8(request.readAll()).split(' ',Qt::SkipEmptyParts);request.close();request.remove();
      if(!words.isEmpty()) {
        SeatKeyboard *keyboard=compositor.seatKeyboard();
        for(int i=1;i<words.size();++i) {
          const QString w=words[i];const quint32 code=w.mid(w.startsWith('+')||w.startsWith('-')?1:0).toUInt();
          if(!w.startsWith('-'))keyboard->sendEvdevKey(code,true);
          if(!w.startsWith('+'))keyboard->sendEvdevKey(code,false);
          compositor.scheduleFlush();QTest::qWait(30);
        }
        QFile done(root+"/key-done-"+words[0]);if(done.open(QIODevice::WriteOnly))done.close();
      }
    }
    if(QFile::exists(root+"/resize-request")&&container->size()!=QSize(640,420)) {top.resize(640,420);container->resize(640,420);}
    return child.state()==QProcess::NotRunning;
  },180000));
  REQUIRE(child.exitStatus()==QProcess::NormalExit);compositor.shutdown();return child.exitCode();
}
int main(int argc,char **argv) {
  QStringList args;for(int i=1;i<argc;++i)args<<QString::fromLocal8Bit(argv[i]);
  auto value=[&](const QString &key){int i=args.indexOf(key);return i>=0?args.value(i+1):QString();};
  synthetic=args.contains("--synthetic");
#ifdef DNG_SNAPSHOT_AUDIT_PROBE
  if(!synthetic && qEnvironmentVariable("DALINIRA_WAYLAND_SHM_AUDIT")!="1")return 77;
#endif
  if(synthetic) {
    // A synthetic invocation cannot accidentally run the real GRE. The
    // executable must byte-match this build's known synthetic Qt host.
    auto hash=[](QString name){QFile f(name);if(!f.open(QIODevice::ReadOnly))return QByteArray();
      QCryptographicHash digest(QCryptographicHash::Sha256);digest.addData(&f);return digest.result();};
    const auto expected=hash(QStringLiteral(DNG_SYNTHETIC_HOST));
    if(expected.isEmpty()||hash(value("--gre")+"/firefox")!=expected)return 2;
  } else if(!args.contains("--real-gecko")||qEnvironmentVariable("DALINIRA_GECKO_HOST_TESTS")!="1"||
     qEnvironmentVariable("DALINIRA_REAL_WAYLAND_ACCEPTANCE")!="1")return 77;
  root=value("--root");QString why;if(!GeckoWaylandCompositor::verifyPrivateDirectory(root,&why))return 2;
  QApplication app(argc,argv);
  return args.contains("--inner")?inner(app,value("--gre"),value("--host-app")):outer(app,value("--gre"),value("--host-app"));
}
