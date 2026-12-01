#include <QApplication>
#include <QDir>
#include <QFile>
#include <QLineEdit>
#include <QLocalSocket>
#include <QJsonDocument>
#include <QJsonArray>
#include <QtEndian>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QWaylandSurface>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include "gecko_wayland_host_connection.h"
#include "gecko_wayland_gpu_device.h"
#include "gecko_wayland_presentation_adapter.h"
#include "gecko_wayland_page_window.h"
#include "../gecko_session.h"
#include "../gecko_ipc_server.h"

using namespace dalinira::engine;
using namespace dalinira::engine::wayland;
namespace {
bool writeFile(const QString &name,const QByteArray &data) { QFile f(name);return f.open(QIODevice::WriteOnly)&&f.write(data)==data.size(); }
QString fixtureRoot() { return qEnvironmentVariable("DNG_WL_TEST_ROOT"); }
bool makeRuntime(const QString &root) {
  if(!QDir().mkpath(root+"/modules"))return false;
  if(!QFile::copy(QStringLiteral(DNG_SYNTHETIC_HOST),root+"/firefox"))return false;
  QFile::setPermissions(root+"/firefox",QFileDevice::ReadOwner|QFileDevice::WriteOwner|QFileDevice::ExeOwner|QFileDevice::ReadGroup|QFileDevice::ExeGroup|QFileDevice::ReadOther|QFileDevice::ExeOther);
  return writeFile(root+"/libxul.so",{})&&writeFile(root+"/plugin-container",{})&&
    writeFile(root+"/platform.ini","[Build]\nMilestone=160.0a1\n")&&
    writeFile(root+"/modules/AppConstants.sys.mjs","NIGHTLY_BUILD: true,\n");
}
bool waitRequest(GeckoRequest *r) { return QTest::qWaitFor([&]{return r->isFinished();},10000)&&r->status()=="completed"; }
QColor pixel(GeckoWaylandPageWindow *page,QPointF point) {
  const QImage frame=page->presentedFrame();
  if(frame.isNull())return {};
  return frame.pixelColor(qRound(point.x()*frame.devicePixelRatio()),qRound(point.y()*frame.devicePixelRatio()));
}
}
class TestWaylandHost : public QObject {
  Q_OBJECT
 private slots:
  void paintHintsCannotAuthorizeOrKillSession() {
    QTemporaryDir directory(fixtureRoot()+"/ipc-XXXXXX");
    QVERIFY(directory.isValid());
    GeckoIpcServer server;
    QString why;
    QVERIFY2(server.listen(directory.path()+"/i", &why), qPrintable(why));
    server.setExpectedPeerPid(QCoreApplication::applicationPid());
    QFile tokenFile(server.tokenFilePath());
    QVERIFY(tokenFile.open(QIODevice::ReadOnly));
    const QString token = QString::fromLatin1(tokenFile.readAll().trimmed());
    tokenFile.close();
    QLocalSocket socket;
    socket.connectToServer(server.socketPath());
    QVERIFY(socket.waitForConnected(2000));
    const auto send = [&](QJsonObject message) {
      const auto payload = QJsonDocument(message).toJson(QJsonDocument::Compact);
      QByteArray frame(4, Qt::Uninitialized);
      qToBigEndian<quint32>(quint32(payload.size()), frame.data());
      socket.write(frame + payload);
      socket.flush();
    };
    const QString sessionId("0123456789abcdef0123456789abcdef");
    send({{"type", "hello"}, {"protocol", 1}, {"supportedProtocols", QJsonArray{1, 2, 3}},
          {"sessionId", sessionId}, {"token", token}, {"pid", QCoreApplication::applicationPid()}});
    QVERIFY(QTest::qWaitFor([&] { return server.isAuthenticated(); }));
    QSignalSpy received(&server, &GeckoIpcServer::messageReceived);
    QSignalSpy closed(&server, &GeckoIpcServer::sessionClosed);
    for (int i = 1; i <= 1000; ++i) {
      QJsonObject hint{{"type", "content-painted"}, {"sessionId", sessionId}, {"sequence", i},
                      {"windowId", "foreign-window"}, {"documentId", "stale-document"},
                      {"width", -1.5}, {"height", 1e100}, {"unexpected", QJsonObject{}}};
      send(hint); // malformed body with a valid envelope
      send(hint); // replay
      hint["sessionId"] = "other-session";
      hint["sequence"] = 9007199254740991LL;
      send(hint); // foreign generation cannot advance the sequence
    }
    for (int i = 1001; i <= 1004; ++i)
      send({{"type", "content-painted"}, {"sessionId", sessionId}, {"sequence", i},
            {"unexpected", QString(60000, QLatin1Char('x'))}});
    send({{"type", "focus"}, {"reason", "x"}, {"active", true},
          {"sessionId", sessionId}, {"sequence", 1005}});
    QVERIFY(QTest::qWaitFor([&] { return received.size() == 1 || !closed.isEmpty(); }, 10000));
    QVERIFY(closed.isEmpty());
    QVERIFY(server.isAuthenticated());
    QCOMPARE(received.size(), 1);
    QCOMPARE(received.first().at(0).toJsonObject().value("type").toString(), QStringLiteral("focus"));
  }

  void initTestCase() {
    QVERIFY(!fixtureRoot().isEmpty());
    if(qEnvironmentVariableIsSet("DNG_NATIVE_PARENT_TAG"))
      QVERIFY(QGuiApplication::platformName().startsWith(QLatin1String("wayland")));
    else QCOMPARE(QGuiApplication::platformName(),QStringLiteral("offscreen"));
    QVERIFY(qEnvironmentVariableIsEmpty("DISPLAY"));
    if(!qEnvironmentVariableIsSet("DNG_NATIVE_PARENT_TAG"))QVERIFY(qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"));
  }
  void launcherEnvironmentAndRefusals() {
    GeckoHostProcess::Config launch;
    launch.display=GeckoHostProcess::Display::SoftwareWaylandPrototype;
    QString why;
    QProcessEnvironment hostile;
    hostile.insert("DISPLAY",":99");hostile.insert("WAYLAND_DISPLAY","/host/socket");
    hostile.insert("WAYLAND_SOCKET","12");hostile.insert("GDK_BACKEND","x11");
    hostile.insert("MOZ_DISABLE_CONTENT_SANDBOX","1");hostile.insert("LD_PRELOAD","/tmp/untrusted.so");
    QVERIFY(GeckoHostProcess::environmentFor(hostile,launch,"/private/home",&why).isEmpty());
    QTemporaryDir directory(fixtureRoot()+"/env-XXXXXX");QVERIFY(directory.isValid());
    const QString path=directory.path()+"/w";
    int fd=socket(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0);QVERIFY(fd>=0);
    sockaddr_un address{};address.sun_family=AF_UNIX;
    const QByteArray name=QFile::encodeName(path);QVERIFY(name.size()<int(sizeof address.sun_path));
    memcpy(address.sun_path,name.constData(),name.size()+1);
    QVERIFY(bind(fd,reinterpret_cast<sockaddr *>(&address),sizeof address)==0);
    launch.privateWaylandDisplay=path;
    const auto env=GeckoHostProcess::environmentFor(hostile,launch,"/private/home",&why);
    QVERIFY2(!env.isEmpty(),qPrintable(why));
    QCOMPARE(env.value("WAYLAND_DISPLAY"),path);QCOMPARE(env.value("GDK_BACKEND"),QStringLiteral("wayland"));
    QVERIFY(!env.contains("DISPLAY")&&!env.contains("XAUTHORITY")&&!env.contains("WAYLAND_SOCKET"));
    QVERIFY(!env.contains("LD_PRELOAD")&&!env.contains("MOZ_DISABLE_CONTENT_SANDBOX"));
    QCOMPARE(env.value("MOZ_AVOID_OPENGL_ALTOGETHER"),QStringLiteral("1"));
    QCOMPARE(env.value("MOZ_GTK_TITLEBAR_DECORATION"),QStringLiteral("none"));
    QCOMPARE(env.value("GTK_CSD"),QStringLiteral("0"));
    if (QFileInfo(QStringLiteral("/usr/share/glvnd/egl_vendor.d/50_mesa.json")).ownerId() == 0) {
      GeckoHostProcess::Config gpuLaunch = launch;
      gpuLaunch.display = GeckoHostProcess::Display::IntelGpuWaylandPrototype;
      QProcessEnvironment gpuHostile = hostile;
      gpuHostile.insert("__NV_PRIME_RENDER_OFFLOAD", "1");
      gpuHostile.insert("DRI_PRIME", "1");
      gpuHostile.insert("__GLX_VENDOR_LIBRARY_NAME", "nvidia");
      gpuHostile.insert("CUDA_VISIBLE_DEVICES", "0");
      gpuHostile.insert("__VK_LAYER_NV_optimus", "NVIDIA_only");
      const auto gpuEnv = GeckoHostProcess::environmentFor(gpuHostile, gpuLaunch, "/private/home", &why);
      QVERIFY2(!gpuEnv.isEmpty(), qPrintable(why));
      QCOMPARE(gpuEnv.value("WAYLAND_DISPLAY"), path);
      QCOMPARE(gpuEnv.value("GDK_BACKEND"), QStringLiteral("wayland"));
      QCOMPARE(gpuEnv.value("EGL_PLATFORM"), QStringLiteral("wayland"));
      QCOMPARE(gpuEnv.value("MOZ_ENABLE_WAYLAND"), QStringLiteral("1"));
      QCOMPARE(gpuEnv.value("MOZ_WEBRENDER"), QStringLiteral("1"));
      QCOMPARE(gpuEnv.value("__EGL_VENDOR_LIBRARY_FILENAMES"),
               QStringLiteral("/usr/share/glvnd/egl_vendor.d/50_mesa.json"));
      QVERIFY(!gpuEnv.contains("MOZ_AVOID_OPENGL_ALTOGETHER"));
      QVERIFY(!gpuEnv.contains("DISPLAY") && !gpuEnv.contains("XAUTHORITY"));
      QVERIFY(!gpuEnv.contains("__NV_PRIME_RENDER_OFFLOAD") && !gpuEnv.contains("DRI_PRIME") &&
              !gpuEnv.contains("__GLX_VENDOR_LIBRARY_NAME") && !gpuEnv.contains("CUDA_VISIBLE_DEVICES") &&
              !gpuEnv.contains("__VK_LAYER_NV_optimus"));
    }
    chmod(QFile::encodeName(directory.path()).constData(),0755);
    QVERIFY(GeckoHostProcess::environmentFor(hostile,launch,"/private/home",&why).isEmpty());
    close(fd);
    GeckoSession s;GeckoSession::Config config;
    config.display=GeckoHostProcess::Display::SoftwareWaylandPrototype;
    QVERIFY(!s.start(config,&why));QCOMPARE(why,QStringLiteral("native-display-transport-mismatch"));
    config.display=GeckoHostProcess::Display::IntelGpuWaylandPrototype;
    QVERIFY(!s.start(config,&why));QCOMPARE(why,QStringLiteral("native-display-transport-mismatch"));
    GeckoWaylandHostConnection native(fixtureRoot());
    QVERIFY(!native.platformUsable(&why)); // offscreen is not native Wayland

    if (!qEnvironmentVariableIsSet("DNG_NATIVE_PARENT_TAG") &&
        GeckoWaylandGpuDevice::openIntelRenderNode(&why) >= 0) {
      int probeFd = GeckoWaylandGpuDevice::openIntelRenderNode(&why);
      if (probeFd >= 0) close(probeFd);
      GeckoWaylandHostConnection gpuTransport(fixtureRoot(), GeckoWaylandHostConnection::Mode::OffscreenSyntheticFixture);
      GeckoHostProcess::Config gpuConfig;
      gpuConfig.display = GeckoHostProcess::Display::IntelGpuWaylandPrototype;
      QVERIFY2(gpuTransport.prepareLaunch(gpuConfig, 1, &why), qPrintable(why));
      QVERIFY(gpuTransport.gpuDevice() && gpuTransport.gpuDevice()->isInitialized());
      QVERIFY(gpuTransport.gpuDevice()->rendererName().contains(QLatin1String("Intel"), Qt::CaseInsensitive));
      QCOMPARE(gpuTransport.compositor()->counters().value(QStringLiteral("dmabufOffered")).toBool(), true);
      QCOMPARE(gpuTransport.compositor()->options().policy, AdmissionPolicy::HostAndGlxtestChild);
      QVERIFY(!gpuConfig.privateWaylandDisplay.isEmpty());
      gpuTransport.stop();
      QVERIFY(!gpuTransport.gpuDevice());
      QVERIFY(!gpuTransport.compositor()->isRunning());
    }
  }
  void sessionOwnershipPixelsInputResizeAndShutdown() {
    QTemporaryDir directory(fixtureRoot()+"/session-XXXXXX");QVERIFY(directory.isValid());
    QVERIFY(makeRuntime(directory.path()+"/gre"));
    QDir().mkpath(directory.path()+"/runtime");chmod(QFile::encodeName(directory.path()+"/runtime").constData(),0700);
    const bool native=qEnvironmentVariableIsSet("DNG_NATIVE_PARENT_TAG");
    auto transport=std::make_shared<GeckoWaylandHostConnection>(fixtureRoot(),native ? GeckoWaylandHostConnection::Mode::NativeWayland
        : GeckoWaylandHostConnection::Mode::OffscreenSyntheticFixture);
    GeckoSession session;
    GeckoSession::Config config;
    config.runtime={directory.path()+"/gre",QStringLiteral(DNG_HOST_APP)};
    config.runtimeRoot=directory.path()+"/runtime";config.ipcRoot=fixtureRoot();
    config.display=GeckoHostProcess::Display::SoftwareWaylandPrototype;config.nativeDisplay=transport;config.multiWindow=true;
    QString why;QVERIFY2(session.start(config,&why),qPrintable(why));
    const QString socketPath=transport->socketPath();
    // Under a Wayland session (the nested run) the compositor takes the
    // session's keymap: our own wl_keyboard on Qt's session seat.
    const QString expectLayout=qEnvironmentVariable("DNG_EXPECT_SESSION_LAYOUT");
    if(!expectLayout.isEmpty()) {
      QVERIFY2(transport->compositor()->counters()["sessionKeyboard"].toBool(),
               qPrintable(transport->compositor()->counters()["sessionKeyboardWhy"].toString()));
      QVERIFY(QTest::qWaitFor([&]{return transport->compositor()->seatKeyboard()->keymapLayout()==expectLayout;},5000));
      qInfo()<<"session keymap layout"<<transport->compositor()->seatKeyboard()->keymapLayout();
    } else if(!native) {
      QVERIFY(!transport->compositor()->counters()["sessionKeyboard"].toBool());  // offscreen: configured/default keymap
    }
    QVERIFY(QTest::qWaitFor([&]{return session.state()==GeckoSession::State::Ready;},10000));
    QVERIFY(session.supportsEmbeddedDisplaySize());
    {
      GeckoSession competing;
      QVERIFY(!competing.start(config,&why));
      QVERIFY(transport->matches(session.hostPid(),session.generation()));
      QCOMPARE(session.state(),GeckoSession::State::Ready);
    }
    QWidget owner;owner.resize(400,300);
    if(native)owner.setWindowTitle("DNG-HOST "+qEnvironmentVariable("DNG_NATIVE_PARENT_TAG"));
    owner.show();owner.activateWindow();
    auto *adapter=transport->createPresentation(&session,&owner);
    const QString title="DNG-HOST "+session.windowTag(session.primaryWindowId());
    QVERIFY(!adapter->attach(session.hostPid()+1,title,&owner,&why));
    QVERIFY(!adapter->attach(session.hostPid(),"DNG-HOST bad-tag",&owner,&why));
    QWidget *container=adapter->attach(session.hostPid(),title,&owner,&why);QVERIFY2(container,qPrintable(why));
    container->resize(400,300);container->show();
    QVERIFY(QTest::qWaitForWindowExposed(&owner));
    adapter->synchronizePresentation(container);
    auto *page=container->findChild<GeckoWaylandPageWindow *>();
    // QWindow ownership is native rather than QObject-child QWidget ownership.
    if(!page)page=transport->compositor()->page(session.generation(),session.primaryWindowId(),&why);
    QVERIFY(page);
    // embeddedViewable only once the page is presentable (configure acked).
    QList<bool> viewableWhilePresentable;
    connect(adapter,&GeckoPresentationBackend::embeddedViewable,this,[&]{viewableWhilePresentable<<page->isPresentable();});
    QSize firstContentSize;
    QImage firstHostFrame;
    connect(page,&GeckoWaylandPageWindow::contentReady,this,[&]{firstContentSize=page->rootSurface()->destinationSize();});
    connect(page,&GeckoWaylandPageWindow::framePresented,this,[&](const QImage &frame){
      if(firstHostFrame.isNull()&&frame.pixelColor(qRound(100*frame.devicePixelRatio()),qRound(75*frame.devicePixelRatio()))==Qt::red)
        firstHostFrame=frame;
    });
    QVERIFY(!adapter->hasSurface()); // GTK/Qt host is still hidden before IPC Show
    const qreal dpr=adapter->hostDevicePixelRatio(container->devicePixelRatioF());
    QVERIFY(waitRequest(session.submit("present_window",{{"windowId",session.primaryWindowId()},
      {"width",qRound(400*dpr)},{"height",qRound(300*dpr)}})));
    QVERIFY(QTest::qWaitFor([&]{return adapter->hasSurface()&&pixel(page,{100,75})==Qt::red;},10000));
    QVERIFY(QTest::qWaitFor([&]{return firstContentSize.isValid();}));
    QCOMPARE(firstContentSize,QSize(400,300));
    QVERIFY(QTest::qWaitFor([&]{return !firstHostFrame.isNull();}));
    QCOMPARE(firstHostFrame.pixelColor(qRound(300*firstHostFrame.devicePixelRatio()),qRound(75*firstHostFrame.devicePixelRatio())),QColor(Qt::green));
    QVERIFY(firstHostFrame.save(fixtureRoot()+(native?"/native-host-first.png":"/offscreen-host-first.png")));
    QCOMPARE(page->lastConfigureSize(),QSize(400,300));
    QCOMPARE(pixel(page,{300,75}),QColor(Qt::green));
    QWidget other;other.resize(400,300);other.show();
    QVERIFY(!adapter->attach(session.hostPid(),title,&other,&why));
    owner.activateWindow();QVERIFY(QTest::qWaitFor([&]{return owner.isActiveWindow();}));
    owner.windowHandle()->requestActivate();
    QVERIFY(QTest::qWaitFor([&]{return adapter->focusEmbedded();}));
    QVERIFY(!viewableWhilePresentable.isEmpty());
    QVERIFY(!viewableWhilePresentable.contains(false));
    // The browser's shortcut decision point sees the key first: consumed, it
    // never reaches the host; with the filter gone it does.
    auto *wayland=static_cast<GeckoWaylandPresentationAdapter *>(adapter);
    int asked=0;
    wayland->setKeyFilter([&](const QKeyEvent &e){++asked;return e.key()==Qt::Key_A;});
    QTest::keyClick(&owner,Qt::Key_A);
    QTest::qWait(300);
    QVERIFY(asked>=1);QCOMPARE(pixel(page,{100,75}),QColor(Qt::red));
    QVERIFY(page->inspect()["keysConsumed"].toInt()>=1);
    wayland->setKeyFilter({});
    // Offscreen window activation is asynchronous (the "other" window shown
    // above): the hand-off may have been undone meanwhile; ask again.
    QVERIFY(QTest::qWaitFor([&]{return adapter->focusEmbedded();}));
    QTest::keyClick(&owner,Qt::Key_A);
    QVERIFY(QTest::qWaitFor([&]{return pixel(page,{100,75})==Qt::cyan;}));
    QTest::mouseClick(page,Qt::LeftButton,Qt::NoModifier,QPoint(300,75));
    QVERIFY(QTest::qWaitFor([&]{return pixel(page,{300,75})==Qt::magenta;}));
    container->hide();QVERIFY(!adapter->focusEmbedded());
    container->show();owner.activateWindow();
    QVERIFY(QTest::qWaitFor([&]{return adapter->focusEmbedded();}));
    adapter->focusQt(&owner);QVERIFY(!adapter->ownsKeyboardFocus());
    // Clicking a Qt field of the same window (the address bar) while the page
    // holds the keyboard: the page lets go and the field keeps Qt's focus.
    QVERIFY(QTest::qWaitFor([&]{return adapter->focusEmbedded();}));
    QLineEdit address(&owner);address.setGeometry(0,0,200,24);address.show();address.setFocus();
    QVERIFY(QTest::qWaitFor([&]{return !adapter->ownsKeyboardFocus();}));
    QTest::qWait(50);
    QCOMPARE(QApplication::focusWidget(),static_cast<QWidget *>(&address));
    address.hide();
    // A second issued window has its own page and output; cannot reuse a tag.
    QString second;auto *opened=session.createWindow(&second);QVERIFY(waitRequest(opened));
    QVERIFY(QTest::qWaitFor([&]{return session.isWindowOpen(second);}));
    // One adapter presents one window: not the second window's tag.
    QVERIFY(!adapter->attach(session.hostPid(),"DNG-HOST "+session.windowTag(second),&owner,&why));
    auto *otherAdapter=transport->createPresentation(&session,&other);
    QVERIFY(!otherAdapter->attach(session.hostPid(),title,&other,&why));
    auto *otherContainer=otherAdapter->attach(session.hostPid(),"DNG-HOST "+session.windowTag(second),&other,&why);
    QVERIFY2(otherContainer,qPrintable(why));otherContainer->resize(320,240);otherContainer->show();
    QVERIFY(waitRequest(session.submit("present_window",{{"windowId",second},{"width",qRound(320*dpr)},{"height",qRound(240*dpr)}})));
    QVERIFY(QTest::qWaitFor([&]{return otherAdapter->hasSurface();}));
    // Resize starts a quarantine; only a document-bound seal on an applied
    // buffer can certify it. Legacy paint IPC remains powerless.
    owner.resize(640,420);container->resize(640,420);adapter->synchronizePresentation(container);
    QVERIFY(QTest::qWaitFor([&]{return page->lastConfigureSize()==QSize(640,420)&&pixel(page,{480,315})==Qt::yellow;}));
    QVERIFY(QTest::qWaitFor([&]{return !page->isAwaitingContentReady();},4000));
    QVERIFY(page->inspect()["fencesCertified"].toInt()>0);
    QVERIFY(transport->compositor()->counters()["sealsAccepted"].toInt()>0);
    // A navigation while waiting must stop all input before its command can
    // reach the live host (document fence: only a renderer seal after the new
    // document settled lifts it), without terminating that session.
    bool blockedBeforeSend = false;
    const auto observeSend = connect(&session, &GeckoSession::requestSent, this,
        [&](const QString &) {
          blockedBeforeSend = page->isAwaitingContentReady() && !page->ownsKeyboardFocus() &&
                              !adapter->focusEmbedded();
        });
    auto *active = session.view(session.activeTabId(session.primaryWindowId()));
    QVERIFY(active);
    QVERIFY(waitRequest(active->load(QUrl(QStringLiteral("https://fixture.invalid/new-document")))));
    disconnect(observeSend);
    QVERIFY(blockedBeforeSend);
    QCOMPARE(session.state(), GeckoSession::State::Ready);
    // Hidden while that fence waits: no retained picture, the surface stays,
    // and shown again it still takes no input until certified.
    container->hide();
    QVERIFY(QTest::qWaitFor([&]{return page->presentedFrame().isNull();}));
    QVERIFY(!page->isStale());
    QVERIFY(page->hasSurface());
    container->show();
    QVERIFY(page->isAwaitingContentReady());
    QVERIFY(!adapter->focusEmbedded());
    QVERIFY(otherAdapter->hasSurface());
    auto *shutdown=session.shutdown();QVERIFY(waitRequest(shutdown));
    const auto result=session.stopHost(5000);
    QCOMPARE(result.value("how").toString(),QStringLiteral("graceful"));
    QVERIFY(result.value("leftoversKilled").toArray().isEmpty());
    QVERIFY(!QFile::exists(socketPath));QVERIFY(!adapter->hasSurface());QVERIFY(!otherAdapter->hasSurface());
    QVERIFY(!adapter->focusEmbedded());
    // Same session object: a new launch must not resurrect old adapters.
    QVERIFY2(session.start(config,&why),qPrintable(why));
    QVERIFY(!adapter->hasSurface());
    QVERIFY(session.cancelStartup());QVERIFY(!QFile::exists(transport->socketPath()));
  }
  void nativeQtParentRoundTrip() {
    // A real Qt Wayland connection inside a separate private compositor;
    // the desktop compositor/socket remains entirely out of the fixture.
    QTemporaryDir directory(fixtureRoot()+"/outer-XXXXXX");QVERIFY(directory.isValid());
    GeckoWaylandCompositor outer;
    GeckoWaylandCompositor::Options options;options.runtimeDirectory=directory.path();options.socketName="w";
    options.keymap.layout=QStringLiteral("tr");  // the "session" layout the inner compositor must take over
    QString why;QVERIFY2(outer.start(options,&why),qPrintable(why));
    QProcess child;
    QProcessEnvironment env;
    env.insert("PATH","/usr/bin:/bin");env.insert("LANG","C.UTF-8");
    env.insert("HOME",fixtureRoot()+"/home");env.insert("XDG_RUNTIME_DIR",fixtureRoot()+"/xdg");
    env.insert("QT_QPA_PLATFORM","wayland");env.insert("QT_WAYLAND_CLIENT_BUFFER_INTEGRATION","none");
    env.insert("WAYLAND_DISPLAY",outer.socketPath());env.insert("DNG_WL_TEST_ROOT",fixtureRoot());
    env.insert("DBUS_SESSION_BUS_ADDRESS","unix:path="+fixtureRoot()+"/no-bus");
    env.insert("DBUS_SYSTEM_BUS_ADDRESS","unix:path="+fixtureRoot()+"/no-bus");
    const QString tag="native-parent-abcdefgh";env.insert("DNG_NATIVE_PARENT_TAG",tag);
    env.insert("DNG_EXPECT_SESSION_LAYOUT","Turkish");
    child.setProcessEnvironment(env);
    const QString output=fixtureRoot()+"/native-parent.log";
    child.setStandardOutputFile(output);child.setStandardErrorFile(output,QIODevice::Append);
    child.start(QCoreApplication::applicationFilePath(),{QStringLiteral("sessionOwnershipPixelsInputResizeAndShutdown")});
    QVERIFY(child.waitForStarted(5000));
    const auto process=readProcStat(child.processId());QVERIFY(process.has_value());
    QVERIFY2(outer.registerHost(child.processId(),process->startTime,1,&why),qPrintable(why));
    auto *page=outer.expectSurface({child.processId(),tag,1,QStringLiteral("native-parent")},&why);QVERIFY2(page,qPrintable(why));
    QWidget top;top.resize(400,300);
    QWidget *container=QWidget::createWindowContainer(page,&top);container->resize(400,300);top.show();top.activateWindow();
    QVERIFY(QTest::qWaitFor([&]{
      if(page->hasSurface())page->focusEmbedded();
      return child.state()==QProcess::NotRunning;
    },30000));
    QFile log(output);QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray text=log.readAll();qInfo().noquote()<<text;
    QCOMPARE(child.exitStatus(),QProcess::NormalExit);
    QCOMPARE(child.exitCode(),0);
    QVERIFY(text.contains("0 failed"));
    outer.shutdown();
  }
};
QTEST_MAIN(TestWaylandHost)
#include "tst_gecko_wayland_host.moc"
