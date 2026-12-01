// Real Gecko is opt-in and only inside the sealed private X11/network wrapper.
#include <QApplication>
#include <QAbstractNativeEventFilter>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QDir>
#include <QScreen>
#include <sys/stat.h>
#include <QProcess>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QWindow>
#include <QTimer>
#include <QResizeEvent>
#include <QLineEdit>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <iostream>
#include <QDateTime>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <xcb/xcb.h>
#include "browser_window.h"
#include "core/browser_profile_service.h"
#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_strip_widget.h"
#include "engine/engine_storage_manager.h"
#include "engine/gecko/gecko_backend.h"
#include "engine/x11_top_level_geometry.h"
#include "engine/gecko/gecko_session.h"
#include "engine/gecko/gecko_engine_view.h"
#include "engine/gecko/gecko_presentation_surface.h"
#include "engine/gecko/gecko_x11_embedder.h"
#include "session/session_store.h"
using namespace dalinira::engine;
#define CHECK(c) do { if(!(c)) {std::cerr<<"FAIL "<<__LINE__<<": "<<#c<<std::endl;return 1;} } while(false)
// Harness timeline marks (epoch ms), merged with the X11 timeline and logs.
static void mark(const char *what) { std::cout << "DNG-T " << what << " " << QDateTime::currentMSecsSinceEpoch() << std::endl; }
static bool waitFor(const std::function<bool()> &fn,int timeout=20000) {
  QElapsedTimer timer;timer.start();
  while(!fn() && timer.elapsed()<timeout) {QApplication::processEvents();QThread::msleep(5);}
  return fn();
}
class MapSequence final : public QAbstractNativeEventFilter {
 public:
  struct Entry {quint32 window; qint64 pid;}; QList<Entry> rootMaps;
  xcb_connection_t *connection=nullptr; xcb_window_t root=0; xcb_atom_t pidAtom=0;
  MapSequence() {
    connection=qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
    root=xcb_setup_roots_iterator(xcb_get_setup(connection)).data->root;
    auto *a=xcb_get_window_attributes_reply(connection,xcb_get_window_attributes(connection,root),nullptr);
    uint32_t mask=(a?a->your_event_mask:0)|XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY;free(a);
    xcb_change_window_attributes(connection,root,XCB_CW_EVENT_MASK,&mask);
    auto *p=xcb_intern_atom_reply(connection,xcb_intern_atom(connection,0,11,"_NET_WM_PID"),nullptr);
    if(p){pidAtom=p->atom;free(p);} xcb_flush(connection);
    qApp->installNativeEventFilter(this);
  }
  ~MapSequence(){qApp->removeNativeEventFilter(this);}
  bool nativeEventFilter(const QByteArray &,void *message,qintptr *) override {
    auto *e=static_cast<xcb_generic_event_t *>(message);
    if((e->response_type&0x7f)==XCB_MAP_NOTIFY) {
      auto *map=reinterpret_cast<xcb_map_notify_event_t *>(e);
      if(map->event==root) {
        qint64 pid=0;
        auto *p=xcb_get_property_reply(connection,xcb_get_property(connection,0,map->window,pidAtom,XCB_ATOM_CARDINAL,0,1),nullptr);
        if(p && xcb_get_property_value_length(p)==4) pid=*static_cast<uint32_t *>(xcb_get_property_value(p));
        free(p);
        rootMaps.append({map->window,pid});
        std::cout<<"ROOT-MAP window="<<map->window<<" pid="<<pid<<std::endl;
      }
    }
    return false;
  }
};
// --x11-wm-resize-fixture: Gecko-free reproduction of C6 layout-1 under a
// reparenting window manager (sealed runner --test-wm). A synthetic host
// window is embedded with the real GeckoX11Embedder; a second X connection
// records ConfigureNotify of the top level and of the host in server order.
// Criterion (the sealed analysis's): at every host configure the host matches
// its slot in the top level's current server geometry within 4 px.
// The plain QWidget::resize path is measured and reported (the bug); the
// product path dalinira::engine::resizeTopLevel must meet the criterion for
// growth and shrink.
static int runWmResizeFixture(bool legacyCompletionControl=false) {
  auto *c=qGuiApp->nativeInterface<QNativeInterface::QX11Application>()->connection();
  const auto root=xcb_setup_roots_iterator(xcb_get_setup(c)).data->root;
  auto atom=[&](const QByteArray &name){auto *r=xcb_intern_atom_reply(c,xcb_intern_atom(c,0,name.size(),name.constData()),nullptr);const auto a=r?r->atom:0;free(r);return a;};
  {
    auto *p=xcb_get_property_reply(c,xcb_get_property(c,0,root,atom("_NET_SUPPORTING_WM_CHECK"),XCB_ATOM_WINDOW,0,1),nullptr);
    const bool wm=p && xcb_get_property_value_length(p)==4;free(p);
    if(!wm){std::cout<<"FAIL wm-resize fixture needs a reparenting window manager (--test-wm)"<<std::endl;return 1;}
  }
  const uint32_t pid=QCoreApplication::applicationPid();
  const QByteArray tag="DNG-HOST wm-resize-fixture";
  const auto host=xcb_generate_id(c);
  xcb_create_window(c,XCB_COPY_FROM_PARENT,host,root,0,0,320,200,0,XCB_WINDOW_CLASS_INPUT_OUTPUT,XCB_COPY_FROM_PARENT,0,nullptr);
  xcb_change_property(c,XCB_PROP_MODE_REPLACE,host,atom("_NET_WM_PID"),XCB_ATOM_CARDINAL,32,1,&pid);
  xcb_change_property(c,XCB_PROP_MODE_REPLACE,host,atom("_NET_WM_NAME"),atom("UTF8_STRING"),8,tag.size(),tag.constData());
  xcb_flush(c);
  GeckoX11Embedder embedder;QString why;
  QWidget owner;owner.resize(800,600);
  auto *column=new QVBoxLayout(&owner);column->setContentsMargins(0,0,0,0);column->setSpacing(0);
  auto *chrome=new QWidget(&owner);chrome->setFixedHeight(100);column->addWidget(chrome);  // like the toolbar
  auto *area=new QWidget(&owner);column->addWidget(area,1);
  auto *areaLayout=new QVBoxLayout(area);areaLayout->setContentsMargins(0,0,0,0);
  auto *container=embedder.attach(pid,QString::fromUtf8(tag),area,&why);
  if(!container){std::cout<<"FAIL attach: "<<why.toStdString()<<std::endl;return 1;}
  areaLayout->addWidget(container);
  owner.show();
  CHECK(waitFor([&]{auto *a=xcb_get_window_attributes_reply(c,xcb_get_window_attributes(c,host),nullptr);const bool v=a&&a->map_state==XCB_MAP_STATE_VIEWABLE;free(a);return v;}));
  const auto top=static_cast<xcb_window_t>(owner.winId());
  CHECK(waitFor([&]{auto *t=xcb_query_tree_reply(c,xcb_query_tree(c,top),nullptr);const bool framed=t&&t->parent!=root;free(t);return framed;}));
  xcb_connection_t *obs=xcb_connect(nullptr,nullptr);
  CHECK(obs && !xcb_connection_has_error(obs));
  const uint32_t mask=XCB_EVENT_MASK_STRUCTURE_NOTIFY;
  xcb_change_window_attributes(obs,top,XCB_CW_EVENT_MASK,&mask);
  xcb_change_window_attributes(obs,host,XCB_CW_EVENT_MASK,&mask);
  xcb_flush(obs);
  struct Ev{xcb_window_t w;int x,y,wd,h;};
  QList<Ev> events;
  auto drain=[&]{while(auto *e=xcb_poll_for_event(obs)){if((e->response_type&0x7f)==XCB_CONFIGURE_NOTIFY){auto *n=reinterpret_cast<xcb_configure_notify_event_t *>(e);if(n->event==n->window)events.append({n->window,n->x,n->y,n->width,n->height});}free(e);}};
  // Keep measurement round trips and event subscriptions on the observer.
  auto geometry=[&](xcb_window_t w){auto *g=xcb_get_geometry_reply(obs,xcb_get_geometry(obs,w),nullptr);QRect r=g?QRect(g->x,g->y,g->width,g->height):QRect();free(g);return r;};
  // Wait until the server agrees with Qt: top level at Qt's size, host at its container's.
  auto settled=[&]{
    QApplication::processEvents();drain();
    const QSize want=embedder.hostNativeSize(container);
    const qreal r=owner.devicePixelRatioF();
    return geometry(host).size()==want && geometry(top).size()==QSize(qRound(owner.width()*r),qRound(owner.height()*r));
  };
  CHECK(waitFor(settled,8000));
  const auto offset=[&]{const QRect h=geometry(host);return h.topLeft();};
  // Replays the recorded stream: at every host configure, compare with the
  // top level's latest server size. Returns {violations, hostFirst}.
  auto analyse=[&](const QRect &topStart, const QPoint &hostOffset,const char *label){
    int ow=topStart.width(),oh=topStart.height(),violations=0,firstTop=-1,firstHost=-1;
    for(int i=0;i<events.size();i++){
      const auto &e=events[i];
      if(e.w==top){if(firstTop<0&&(e.wd!=topStart.width()||e.h!=topStart.height()))firstTop=i;ow=e.wd;oh=e.h;}
      else if(e.w==host){
        if(firstHost<0)firstHost=i;
        const int dev=std::max({-e.x,-e.y,std::abs(e.x+e.wd-ow),std::abs(e.y+e.h-oh)});
        if(dev>4){++violations;std::cout<<"  "<<label<<" host "<<e.wd<<"x"<<e.h<<" at "<<e.x<<","<<e.y<<" in top "<<ow<<"x"<<oh<<" deviation "<<dev<<std::endl;}
      }
    }
    const bool hostFirst=firstHost>=0 && (firstTop<0 || firstHost<firstTop);
    std::cout<<"WM-FIXTURE "<<label<<": "<<events.size()<<" configures, host-first="<<(hostFirst?"yes":"no")<<", violations="<<violations<<std::endl;
    (void)hostOffset;
    return std::make_pair(violations,hostFirst);
  };
  // Diagnostics for a step that does not settle: every size involved and the
  // recorded server stream (the criterion itself is unchanged).
  auto dump=[&](const char *label){
    const qreal r=owner.devicePixelRatioF();
    std::cout<<"  "<<label<<" state: qt="<<owner.width()<<"x"<<owner.height()<<" (dpr "<<r<<")"
             <<" server-top="<<geometry(top).width()<<"x"<<geometry(top).height()
             <<" host="<<geometry(host).width()<<"x"<<geometry(host).height()
             <<" container-native="<<embedder.hostNativeSize(container).width()<<"x"<<embedder.hostNativeSize(container).height()
             <<" container="<<container->width()<<"x"<<container->height()
             <<" min="<<owner.minimumWidth()<<"x"<<owner.minimumHeight()
             <<" max="<<owner.maximumWidth()<<"x"<<owner.maximumHeight()
             <<" state="<<int(owner.windowState())<<std::endl;
    for(const auto &e:events)std::cout<<"    "<<(e.w==top?"top ":"host")<<" "<<e.wd<<"x"<<e.h<<" at "<<e.x<<","<<e.y<<std::endl;
  };
  auto step=[&](const char *label,const QSize &requested,const std::function<void()> &resize)->std::pair<int,bool>{
    // A step that never settles counts as a violation (never as a pass).
    if(!waitFor(settled,8000)){std::cout<<"FAIL "<<label<<": not settled before the step"<<std::endl;dump(label);return {1,true};}
    drain();events.clear();
    const QRect start=geometry(top);const QPoint hostOffset=offset();
    // Deterministic adversarial schedule for the negative control only:
    // pause our private test WM so it cannot acknowledge the resize yet.
    // The production completion predicate must never accept the old size.
    int pausedWm=0;
    if(legacyCompletionControl){
      bool ok=false;pausedWm=qEnvironmentVariableIntValue("DALINIRA_FIXTURE_WM_PID",&ok);
      if(!ok || pausedWm<=1 || QProcess::execute(QStringLiteral("/usr/bin/kill"),{QStringLiteral("-STOP"),QString::number(pausedWm)})!=0){std::cout<<"FAIL negative control: private WM pause unavailable"<<std::endl;return {1,true};}
    }
    resize();
    // Agreement at the old size is not completion of an asynchronous request.
    const bool completed=waitFor([&]{return (legacyCompletionControl || owner.size()==requested) && settled();},8000);
    const QSize atCompletion=owner.size();
    if(pausedWm && QProcess::execute(QStringLiteral("/usr/bin/kill"),{QStringLiteral("-CONT"),QString::number(pausedWm)})!=0){std::cout<<"FAIL negative control: private WM resume failed"<<std::endl;return {1,true};}
    if(!completed){std::cout<<"FAIL "<<label<<": server and Qt never agreed at requested size"<<std::endl;dump(label);return {1,true};}
    // Negative control restores the old completion predicate only. The same
    // postcondition exposes its false success at the previous size, before
    // the WM has acted. A fixed sleep cannot turn that into a valid barrier.
    if(atCompletion!=requested){std::cout<<"FAIL "<<label<<": legacy completion accepted old size "<<atCompletion.width()<<"x"<<atCompletion.height()<<" instead of "<<requested.width()<<"x"<<requested.height()<<std::endl;dump(label);return {1,true};}
    QElapsedTimer quiet;quiet.start();while(quiet.elapsed()<200){QApplication::processEvents();drain();QThread::msleep(5);}
    return analyse(start,hostOffset,label);
  };
  // 1. The product path must never configure the host off its server slot
  //    (run first, from a clean state, like the C6 layout steps).
  const auto viaServer=[&](bool sent,const char *label){std::cout<<"WM-FIXTURE "<<label<<": server path "<<(sent?"used":"NOT used (QWidget fallback)")<<std::endl;};
  const auto grow=step("product grow",QSize(1300,950),[&]{viaServer(dalinira::engine::requestTopLevelResize(&owner,QSize(1300,950)),"product grow");});
  CHECK(grow.first==0 && !grow.second);
  const auto shrink=step("product shrink",QSize(760,540),[&]{viaServer(dalinira::engine::requestTopLevelResize(&owner,QSize(760,540)),"product shrink");});
  CHECK(shrink.first==0 && !shrink.second);
  const auto geometryStep=step("product setGeometry",QSize(1000,720),[&]{viaServer(dalinira::engine::requestTopLevelGeometry(&owner,QRect(owner.pos(),QSize(1000,720))),"product setGeometry");});
  CHECK(geometryStep.first==0 && !geometryStep.second);
  // 2. Reproduction: Qt's own resize of a visible top level (reported).
  const auto qtGrow=step("qt-resize grow",QSize(1200,900),[&]{owner.resize(1200,900);});
  const auto qtShrink=step("qt-resize shrink",QSize(700,520),[&]{owner.resize(700,520);});
  std::cout<<"WM-FIXTURE reproduction (plain QWidget::resize): "
           <<((qtGrow.first||qtShrink.first)?"REPRODUCED":"not reproduced")<<std::endl;
  CHECK(qtGrow.first>0 && qtGrow.second);
  CHECK(qtShrink.first>0 && qtShrink.second);
  xcb_disconnect(obs);
  container->hide();embedder.forget();delete container;
  std::cout<<"PASS wm-resize fixture: the product path resizes the top level before the embedded host"<<std::endl;
  return 0;
}

static int runNativeFixture() {
  MapSequence sequence;
  auto *c=sequence.connection;const auto root=sequence.root;
  auto atom=[&](const QByteArray &name){auto *r=xcb_intern_atom_reply(c,xcb_intern_atom(c,0,name.size(),name.constData()),nullptr);const auto a=r?r->atom:0;free(r);return a;};
  auto create=[&](bool overrideRedirect=false){
    const auto w=xcb_generate_id(c);const uint32_t overrideValue=overrideRedirect;
    xcb_create_window(c,XCB_COPY_FROM_PARENT,w,root,0,0,320,200,0,XCB_WINDOW_CLASS_INPUT_OUTPUT,
      XCB_COPY_FROM_PARENT,XCB_CW_OVERRIDE_REDIRECT,&overrideValue);return w;
  };
  const auto wm=create(), host=create();
  const uint32_t pid=QCoreApplication::applicationPid();
  const auto wmCheck=atom("_NET_SUPPORTING_WM_CHECK"),clients=atom("_NET_CLIENT_LIST");
  xcb_change_property(c,XCB_PROP_MODE_REPLACE,root,wmCheck,XCB_ATOM_WINDOW,32,1,&wm);
  xcb_change_property(c,XCB_PROP_MODE_REPLACE,root,clients,XCB_ATOM_WINDOW,32,1,&wm);
  const QByteArray tag="DNG-HOST synthetic-startup-fixture";
  auto identify=[&](xcb_window_t w,uint32_t owner){
    xcb_change_property(c,XCB_PROP_MODE_REPLACE,w,sequence.pidAtom,XCB_ATOM_CARDINAL,32,1,&owner);
    xcb_change_property(c,XCB_PROP_MODE_REPLACE,w,atom("_NET_WM_NAME"),atom("UTF8_STRING"),8,tag.size(),tag.constData());
    xcb_flush(c);
  };
  identify(host,pid);
  GeckoX11Embedder embedder;QString why;CHECK(embedder.isUsable(&why));
  CHECK(embedder.findHostWindow(pid,QString::fromUtf8(tag),&why).has_value());
  // A false PID, an ambiguous identity and override-redirect must still fail.
  identify(host,pid+100000);CHECK(!embedder.findHostWindow(pid+100000,QString::fromUtf8(tag),&why));identify(host,pid);
  const auto duplicate=create();identify(duplicate,pid);
  CHECK(!embedder.findHostWindow(pid,QString::fromUtf8(tag),&why));xcb_destroy_window(c,duplicate);xcb_flush(c);
  const auto overrideWindow=create(true);const QByteArray overrideTag="DNG-HOST override";
  xcb_change_property(c,XCB_PROP_MODE_REPLACE,overrideWindow,sequence.pidAtom,XCB_ATOM_CARDINAL,32,1,&pid);
  xcb_change_property(c,XCB_PROP_MODE_REPLACE,overrideWindow,atom("_NET_WM_NAME"),atom("UTF8_STRING"),8,overrideTag.size(),overrideTag.constData());xcb_flush(c);
  CHECK(!embedder.findHostWindow(pid,QString::fromUtf8(overrideTag),&why));xcb_destroy_window(c,overrideWindow);
  QWidget owner;owner.resize(640,480);QWidget parking(&owner);parking.hide();
  auto *container=embedder.attach(pid,QString::fromUtf8(tag),&parking,&why);CHECK(container);
  owner.show();parking.show();container->show();
  CHECK(waitFor([&]{auto *a=xcb_get_window_attributes_reply(c,xcb_get_window_attributes(c,host),nullptr);const bool mapped=a&&a->map_state==XCB_MAP_STATE_VIEWABLE;free(a);return mapped;}));
  bool descendant=false;auto current=host;
  for(int i=0;i<8 && current && current!=root;i++) {
    auto *tree=xcb_query_tree_reply(c,xcb_query_tree(c,current),nullptr);CHECK(tree);current=tree->parent;free(tree);
    if(current==owner.winId()){descendant=true;break;}
  }
  CHECK(descendant);QApplication::processEvents();
  for(auto event:sequence.rootMaps)CHECK(event.window!=host);
  CHECK(embedder.focusEmbedded());
  container->hide();embedder.forget();delete container;
  // An intermediate native ancestor mapped last: the embedder reports the page
  // window viewable on that ancestor's MapNotify (a pending keyboard hand-off
  // would otherwise wait forever).
  {
    const auto host2=create();const QByteArray tag2="DNG-HOST synthetic-ancestor-fixture";
    xcb_change_property(c,XCB_PROP_MODE_REPLACE,host2,sequence.pidAtom,XCB_ATOM_CARDINAL,32,1,&pid);
    xcb_change_property(c,XCB_PROP_MODE_REPLACE,host2,atom("_NET_WM_NAME"),atom("UTF8_STRING"),8,tag2.size(),tag2.constData());xcb_flush(c);
    GeckoX11Embedder embedder2;QWidget owner2;owner2.resize(640,480);
    QWidget intermediate(&owner2);intermediate.setAttribute(Qt::WA_NativeWindow);intermediate.setGeometry(0,0,640,480);
    int viewableReports=0;QObject::connect(&embedder2,&GeckoPresentationBackend::embeddedViewable,[&]{++viewableReports;});
    auto *container2=embedder2.attach(pid,QString::fromUtf8(tag2),&intermediate,&why);CHECK(container2);
    // A native container: the page window lives in the container's own
    // native window, an ancestor between the page and the top level.
    container2->setAttribute(Qt::WA_NativeWindow);
    owner2.show();intermediate.show();container2->show();
    const auto viewable=[&]{auto *a=xcb_get_window_attributes_reply(c,xcb_get_window_attributes(c,host2),nullptr);const bool v=a&&a->map_state==XCB_MAP_STATE_VIEWABLE;free(a);return v;};
    CHECK(waitFor(viewable));
    // Unmap/map only the intermediate native window at the X level (Qt's
    // widget state and the page window's own map state stay as they are), so
    // the ancestor is the window mapped last.
    const auto middle=static_cast<xcb_window_t>(container2->winId());
    const QJsonArray chain=embedder2.inspect(&owner2,container2).value("parentChain").toArray();
    CHECK(!chain.isEmpty() && chain.first().toString().startsWith(QStringLiteral("0x%1").arg(middle,0,16)));
    xcb_unmap_window(c,middle);xcb_flush(c);CHECK(waitFor([&]{return !viewable();}));QApplication::processEvents();
    const int before=viewableReports;
    xcb_map_window(c,middle);xcb_flush(c);  // only the intermediate ancestor is mapped now
    CHECK(waitFor([&]{return viewable() && viewableReports>before;},5000));
    std::cout<<"PASS engine-free X11: page window viewable after its intermediate native ancestor is mapped last is reported ("<<viewableReports-before<<")"<<std::endl;
    container2->hide();embedder2.forget();delete container2;xcb_destroy_window(c,host2);xcb_flush(c);
  }
  // The page area's size is kept: a self-resize of the embedded window is
  // corrected; repeated ones separated by other matching configures are
  // corrected each time; a client fighting every correction is bounded and
  // reported (never a silent permanent wrong size).
  {
    const auto host3=create();const QByteArray tag3="DNG-HOST synthetic-size-fixture";
    xcb_change_property(c,XCB_PROP_MODE_REPLACE,host3,sequence.pidAtom,XCB_ATOM_CARDINAL,32,1,&pid);
    xcb_change_property(c,XCB_PROP_MODE_REPLACE,host3,atom("_NET_WM_NAME"),atom("UTF8_STRING"),8,tag3.size(),tag3.constData());xcb_flush(c);
    GeckoX11Embedder embedder3;QWidget owner3;owner3.resize(700,500);
    int refused=0;QString refusedWhy;QObject::connect(&embedder3,&GeckoPresentationBackend::embeddedGeometryRefused,[&](const QString &why){if(!why.isEmpty()){++refused;refusedWhy=why;}});
    auto *container3=embedder3.attach(pid,QString::fromUtf8(tag3),&owner3,&why);CHECK(container3);
    container3->setGeometry(0,0,640,420);owner3.show();container3->show();
    const auto size=[&]{auto *g=xcb_get_geometry_reply(c,xcb_get_geometry(c,host3),nullptr);const QSize s=g?QSize(g->width,g->height):QSize();free(g);return s;};
    const QSize expected=embedder3.hostNativeSize(container3);
    CHECK(waitFor([&]{return size()==expected;}));
    const auto selfResize=[&](int w,int h){const uint32_t v[]={uint32_t(w),uint32_t(h)};xcb_configure_window(c,host3,XCB_CONFIG_WINDOW_WIDTH|XCB_CONFIG_WINDOW_HEIGHT,v);xcb_flush(c);};
    selfResize(1280,800);
    CHECK(waitFor([&]{QApplication::processEvents();return size()==expected;},3000));
    for(int i=0;i<8;i++){
      // Separate self-resizes (not a fight): each one corrected.
      QElapsedTimer t;t.start();while(t.elapsed()<350){QApplication::processEvents();QThread::msleep(5);}
      selfResize(1280,800);CHECK(waitFor([&]{return size()==expected;},3000));
    }
    CHECK(refused==0);
    std::cout<<"PASS engine-free X11: a self-resized page window is restored to the page area each time (9 corrections)"<<std::endl;
    // Native notifications may be queued long after Qt has resized again.
    // Replaying them while the live server size is right is not a fight.
    for(int i=0;i<12;i++) {
      xcb_configure_notify_event_t stale{};stale.response_type=XCB_CONFIGURE_NOTIFY;
      stale.window=host3;stale.width=uint16_t(500+i);stale.height=300;
      embedder3.nativeEventFilter("xcb_generic_event_t",&stale,nullptr);
    }
    CHECK(refused==0 && size()==expected);
    for(int i=0;i<12;i++)container3->resize(500+i*10,300+i*5);
    container3->resize(640,420);
    CHECK(waitFor([&]{return size()==expected;}));QApplication::processEvents();
    CHECK(refused==0);
    std::cout<<"PASS engine-free X11: stale configure backlog and rapid Qt resize do not report a size fight"<<std::endl;
    // A client that resizes again after every correction.
    int corrections=0;
    for(int i=0;i<12;i++){
      selfResize(1280,800);
      const bool corrected=waitFor([&]{return size()==expected;},100);
      if(corrected)++corrections;
    }
    CHECK(refused==1 && corrections<=4 && size()==QSize(1280,800));
    std::cout<<"PASS engine-free X11: a client fighting every correction is bounded ("<<corrections<<" corrections) and reported once: "<<refusedWhy.toStdString()<<std::endl;
    embedder3.retryGeometry();embedder3.synchronizePresentation(container3);
    CHECK(waitFor([&]{return size()==expected;}));
    for(int i=0;i<12 && refused<2;i++) {
      selfResize(1280,800);
      waitFor([&]{return size()==expected;},100);
    }
    CHECK(refused==2 && size()==QSize(1280,800));
    std::cout<<"PASS engine-free X11: an explicit retry gets a fresh bounded episode and reports a persistent fight again"<<std::endl;
    container3->hide();embedder3.forget();delete container3;xcb_destroy_window(c,host3);xcb_flush(c);
  }
  xcb_destroy_window(c,wm);xcb_delete_property(c,root,wmCheck);xcb_delete_property(c,root,clients);xcb_flush(c);
  std::cout<<"PASS engine-free X11: unmapped display absent from WM list is securely found, adopted before map and focused; false PID/ambiguity/override refused"<<std::endl;
  return 0;
}

// --layout-steps: the page area, the host display's X geometry, the host's own
// reported inner size and the New Tab document's layout, at settled window
// sizes of the primary window and of a second, smaller window a tab is moved
// to (the "move tab to new window" path; a tab drag commits the same move).
static int g_geometryEvents=0;  // host "geometry" events (one per display resize event)
struct LayoutRow { QString which; QSize requested, page, host, hostInner, viewport; QJsonObject layout; QStringList failures; };
static QJsonObject newTabLayout(GeckoSession *session, GeckoEngineView *view) {
  auto *request=session->submit("test_newtab",{{"tabId",view->hostTabId()},{"operation","inspect-layout"}});
  waitFor([&]{return request->isFinished();},5000);
  return request->isFinished() && request->status()=="completed" ? request->result().value("data").toObject() : QJsonObject();
}
static LayoutRow measureLayout(const QString &which, GeckoBackend *gecko, GeckoSession *session, BrowserWindow *window,
                               const QHash<QString,QJsonObject> &geometryEvents, QSize requested) {
  LayoutRow row{which,requested,{},{},{},{},{},{}};
  auto *view=qobject_cast<GeckoEngineView *>(window->currentEngineView());
  if(!view){row.failures<<"no view";return row;}
  const qreal ratio=view->devicePixelRatioF();
  const auto pageNow=[&]{return QSize(qRound(view->width()*ratio),qRound(view->height()*ratio));};
  const auto hostNow=[&]{const auto g=gecko->surfaceFor(view)->inspect().value("geometry").toObject();return QSize(g.value("width").toInt(),g.value("height").toInt());};
  const QString windowId=gecko->surfaceFor(view)->hostWindowId().isEmpty()?session->primaryWindowId():gecko->surfaceFor(view)->hostWindowId();
  const auto innerNow=[&]{const auto e=geometryEvents.value(windowId);return QSize(e.value("browserWidth").toInt(),e.value("browserHeight").toInt());};
  // Settled: the host display has the page area's size and the host reported it.
  waitFor([&]{return hostNow()==pageNow() && innerNow()==QSize(qRound(pageNow().width()/ratio),qRound(pageNow().height()/ratio));},4000);
  QElapsedTimer settle;settle.start();while(settle.elapsed()<300){QApplication::processEvents();QThread::msleep(5);}
  row.page=pageNow();row.host=hostNow();row.hostInner=innerNow();row.layout=newTabLayout(session,view);
  row.viewport=QSize(row.layout.value("innerWidth").toInt(),row.layout.value("innerHeight").toInt());
  const QSize css(qRound(row.page.width()/ratio),qRound(row.page.height()/ratio));
  if(row.host!=row.page)row.failures<<QStringLiteral("host %1x%2 != page %3x%4").arg(row.host.width()).arg(row.host.height()).arg(row.page.width()).arg(row.page.height());
  if(row.hostInner!=css)row.failures<<QStringLiteral("host inner %1x%2 != page %3x%4 css").arg(row.hostInner.width()).arg(row.hostInner.height()).arg(css.width()).arg(css.height());
  if(row.viewport.width()!=css.width())row.failures<<QStringLiteral("document viewport %1 != page %2").arg(row.viewport.width()).arg(css.width());
  const auto rect=[&](const char *key){const auto o=row.layout.value(key).toObject();return o.isEmpty()?QRectF():QRectF(o.value("x").toDouble(),o.value("y").toDouble(),o.value("width").toDouble(),o.value("height").toDouble());};
  const QRectF search=rect("search"),clock=rect("clock");
  if(search.isNull())row.failures<<"no search box";
  else if(qAbs(search.center().x()-row.viewport.width()/2.0)>1.0)row.failures<<QStringLiteral("search centre %1 != viewport centre %2").arg(search.center().x()).arg(row.viewport.width()/2.0);
  if(!search.isNull()&&!clock.isNull()&&clock.intersects(search))row.failures<<QStringLiteral("clock %1,%2 %3x%4 overlaps search %5,%6 %7x%8").arg(clock.x()).arg(clock.y()).arg(clock.width()).arg(clock.height()).arg(search.x()).arg(search.y()).arg(search.width()).arg(search.height());
  if(row.layout.value("scrollWidth").toInt()>row.viewport.width())row.failures<<QStringLiteral("horizontal overflow %1 > %2").arg(row.layout.value("scrollWidth").toInt()).arg(row.viewport.width());
  std::cout<<"LAYOUT "<<which.toStdString()<<" requested="<<requested.width()<<"x"<<requested.height()
           <<" page="<<row.page.width()<<"x"<<row.page.height()<<" host="<<row.host.width()<<"x"<<row.host.height()
           <<" hostInner="<<row.hostInner.width()<<"x"<<row.hostInner.height()<<" viewport="<<row.viewport.width()<<"x"<<row.viewport.height()
           <<" clock="<<row.layout.value("clockClass").toString().toStdString()<<" "<<clock.x()<<","<<clock.y()<<" "<<clock.width()<<"x"<<clock.height()
           <<" search="<<search.x()<<","<<search.y()<<" "<<search.width()<<"x"<<search.height()
           <<" scrollWidth="<<row.layout.value("scrollWidth").toInt()<<" geometryEvents="<<g_geometryEvents
           <<(row.failures.isEmpty()?" OK":(" FAIL: "+row.failures.join("; ")).toStdString())<<std::endl;
  return row;
}
// Sample throughout a New Tab reload, including every resize event. Settled
// geometry alone cannot demonstrate that the page area stayed constant.
static int verifyNewTabLoadArea(const QString &which, BrowserWindow *window, GeckoSession *session) {
  auto *view=qobject_cast<GeckoEngineView *>(window->currentEngineView());
  if(!view || !session->view(view->hostTabId()))return 1;
  struct AreaWatch : QObject {
    QWidget *view;QSize expected;QFile out;QElapsedTimer elapsed;QString which;
    int samples=0,failures=0;
    AreaWatch(QWidget *v,QString label):view(v),expected(v->size()),out("/evidence/page-area-load.jsonl"),which(std::move(label)) {
      if(!out.open(QIODevice::WriteOnly|QIODevice::Append))return;
      elapsed.start();view->installEventFilter(this);
    }
    ~AreaWatch() override {view->removeEventFilter(this);}
    void sample(const char *kind,QSize size) {
      ++samples;if(size!=expected)++failures;
      const QJsonObject row{{"window",which},{"ms",elapsed.elapsed()},{"kind",kind},
        {"width",size.width()},{"height",size.height()},
        {"expectedWidth",expected.width()},{"expectedHeight",expected.height()}};
      out.write(QJsonDocument(row).toJson(QJsonDocument::Compact)+'\n');
    }
    bool eventFilter(QObject *,QEvent *e) override {
      if(e->type()==QEvent::Resize)sample("resize",static_cast<QResizeEvent *>(e)->size());
      return false;
    }
  } watch(view,which);
  if(!watch.out.isOpen() || watch.expected.isEmpty())return 1;
  const QString before=session->view(view->hostTabId())->documentId();
  QTimer timer;QObject::connect(&timer,&QTimer::timeout,&watch,[&]{watch.sample("sample",view->size());});
  watch.sample("before",view->size());timer.start(16);view->reload();
  const bool loaded=waitFor([&]{auto *host=session->view(view->hostTabId());
    return host && !host->documentId().isEmpty() && host->documentId()!=before && !view->isLoading();},10000);
  const auto layout=loaded?newTabLayout(session,view):QJsonObject();
  QElapsedTimer settle;settle.start();while(settle.elapsed()<300){QApplication::processEvents();QThread::msleep(5);}
  watch.sample("after",view->size());timer.stop();
  if(!loaded || layout.value("search").toObject().isEmpty() || watch.samples<3)++watch.failures;
  std::cout<<"PAGE-AREA-LOAD "<<which.toStdString()<<" samples="<<watch.samples<<" failures="<<watch.failures<<std::endl;
  return watch.failures;
}

static int runLayoutSteps(GeckoBackend *gecko, GeckoSession *session, BrowserWindow *window, const BrowserServices &services) {
  QHash<QString,QJsonObject> geometryEvents;
  QObject observer;
  QObject::connect(session,&GeckoSession::eventReceived,&observer,[&](const QJsonObject &e){
    if(e.value("type")=="geometry"){++g_geometryEvents;geometryEvents.insert(e.value("windowId").toString(),e);}});
  int failures=0;
  const QList<QSize> primarySizes{{1400,900},{1137,776},{900,600},{700,500},{640,420},{1400,900}};
  // The product's resize path for a visible window (top level first).
  for(const QSize &size:primarySizes){dalinira::engine::resizeTopLevel(window,size);failures+=measureLayout("primary",gecko,session,window,geometryEvents,size).failures.size();}
  failures+=verifyNewTabLoadArea("primary",window,session);
  // A second, smaller window; the current tab moves into it.
  auto *second=BrowserWindow::createWindow(services,window);
  second->resize(852,582);second->show();
  CHECK(waitFor([&]{return second->isVisible();}));
  const auto tabId=window->findTabIdByIndex(window->indexOfEngineView(window->currentEngineView()));
  CHECK(window->transferTabTo(tabId,second,0));
  CHECK(waitFor([&]{auto *v=qobject_cast<GeckoEngineView *>(second->currentEngineView());return v && gecko->surfaceFor(v)->isPresenting(v) && !window->hasPendingTabTransfer();},15000));
  failures+=measureLayout("secondary-after-move",gecko,session,second,geometryEvents,QSize(852,582)).failures.size();
  failures+=verifyNewTabLoadArea("secondary-after-move",second,session);
  for(const QSize &size:QList<QSize>{{700,480},{640,420},{1200,820}}){dalinira::engine::resizeTopLevel(second,size);failures+=measureLayout("secondary",gecko,session,second,geometryEvents,size).failures.size();}
  std::cout<<"LAYOUT-SUMMARY failures="<<failures<<std::endl;
  return failures;
}

// --clock-matrix: every corner-clock style x corner at many window sizes, in
// the real New Tab page. For each: where the clock would sit in its corner,
// whether the page moved it into the flow (.clock-inline), and the final
// rects. Asserted: no collision with search box, logo or shortcut row; no
// horizontal overflow; search box centred; at windows >= 1000x600 the clock
// keeps its corner. Rows go to /evidence/clock-matrix.jsonl.
static int runClockMatrix(GeckoBackend *gecko, GeckoSession *session, BrowserWindow *window) {
  QFile out(QStringLiteral("/evidence/clock-matrix.jsonl"));
  if(!out.open(QIODevice::WriteOnly|QIODevice::Truncate)) return 1;
  int failures=0,rows=0;
  const auto rect=[](const QJsonValue &v){const auto o=v.toObject();return o.isEmpty()?QRectF():QRectF(o.value("x").toDouble(),o.value("y").toDouble(),o.value("width").toDouble(),o.value("height").toDouble());};
  for(int width:{1400,1280,1137,1000,900,800,700,640}) for(int height:{800,700,600,560,480,420}) {
    window->resize(width,height);
    auto *view=qobject_cast<GeckoEngineView *>(window->currentEngineView());
    if(!view){++failures;continue;}
    const qreal ratio=view->devicePixelRatioF();
    const auto page=[&]{return QSize(qRound(view->width()*ratio),qRound(view->height()*ratio));};
    const auto host=[&]{const auto g=gecko->surfaceFor(view)->inspect().value("geometry").toObject();return QSize(g.value("width").toInt(),g.value("height").toInt());};
    waitFor([&]{return host()==page();},4000);
    QElapsedTimer settle;settle.start();while(settle.elapsed()<200){QApplication::processEvents();QThread::msleep(5);}
    auto *request=session->submit("test_newtab",{{"tabId",view->hostTabId()},{"operation","inspect-clock-matrix"}});
    waitFor([&]{return request->isFinished();},8000);
    const QJsonObject data=request->isFinished()?request->result().value("data").toObject():QJsonObject();
    const int vw=data.value("innerWidth").toInt(),vh=data.value("innerHeight").toInt();
    if(data.value("rows").toArray().size()!=28){++failures;std::cout<<"CLOCK-MATRIX missing style/position samples"<<std::endl;}
    if(host()!=page()||vw!=qRound(page().width()/ratio)){++failures;std::cout<<"CLOCK-MATRIX "<<width<<"x"<<height<<" FAIL host/viewport "<<host().width()<<"x"<<host().height()<<" vw="<<vw<<std::endl;}
    for(const QJsonValue &value:data.value("rows").toArray()) {
      QJsonObject row=value.toObject();++rows;
      QStringList problems;
      const QRectF clock=rect(row.value("clock"));const QJsonObject parts=row.value("parts").toObject();
      if(parts.value("shortcuts").toObject().value("items").toArray().size()<8)
        problems<<"missing visible shortcut items";
      const auto pieces=[&](const QJsonObject &set,const char *name){QList<QRectF> list;const QJsonObject o=set.value(name).toObject();
        if(o.contains("items"))for(const QJsonValue &item:o.value("items").toArray())list<<rect(item);else if(!o.isEmpty())list<<rect(o);return list;};
      for(const char *name:{"search","brand","shortcuts"})for(const QRectF &r:pieces(parts,name))if(!r.isNull()&&!clock.isNull()&&clock.intersects(r)){problems<<QStringLiteral("clock overlaps %1").arg(name);break;}
      const QRectF search=rect(parts.value("search"));
      if(!search.isNull()&&qAbs(search.center().x()-vw/2.0)>1.0)problems<<QStringLiteral("search centre %1 != %2").arg(search.center().x()).arg(vw/2.0);
      if(row.value("scrollWidth").toInt()>vw)problems<<QStringLiteral("horizontal overflow %1>%2").arg(row.value("scrollWidth").toInt()).arg(vw);
      if(width>=1000&&height>=600&&row.value("inline").toBool())problems<<"left its corner at a normal size";
      // Where it would collide in its corner (the collision table).
      QStringList collides;const QRectF corner=rect(row.value("corner"));const QJsonObject cornerParts=row.value("cornerParts").toObject();
      for(const char *name:{"search","brand","shortcuts"})for(const QRectF &r:pieces(cornerParts,name))if(!r.isNull()&&!corner.isNull()&&corner.adjusted(-12,-12,12,12).intersects(r)){collides<<name;break;}
      row.insert("window",QStringLiteral("%1x%2").arg(width).arg(height));row.insert("viewport",QStringLiteral("%1x%2").arg(vw).arg(vh));
      row.insert("cornerCollides",QJsonArray::fromStringList(collides));row.insert("problems",QJsonArray::fromStringList(problems));
      out.write(QJsonDocument(row).toJson(QJsonDocument::Compact)+"\n");
      if(!problems.isEmpty()){++failures;std::cout<<"CLOCK-MATRIX "<<width<<"x"<<height<<" "<<row.value("style").toString().toStdString()<<" "<<row.value("position").toString().toStdString()<<" FAIL: "<<problems.join("; ").toStdString()<<std::endl;}
    }
  }
  std::cout<<"CLOCK-MATRIX-SUMMARY rows="<<rows<<" failures="<<failures<<std::endl;
  return failures;
}
int main(int argc,char **argv) {
  const bool engineFree = argc > 1 && QByteArray(argv[1]) == "--x11-fixture";
  if (qgetenv("DALINIRA_SEALED_STARTUP") != "1" ||
      (engineFree ? qgetenv("DALINIRA_FAKE_HOST_TESTS") != "1" : qgetenv("DALINIRA_GECKO_HOST_TESTS") != "1")) return 77;
  QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
  CHECK(QGuiApplication::platformName()=="xcb" && !QFileInfo::exists("/dev/dri"));
  app.setOrganizationName("DaliNiraTest");app.setApplicationName("GeckoStartupWindow");
  if(app.arguments().contains("--x11-fixture")) return runNativeFixture();
  // Gecko-free, but run through the --test-wm sealed branch (a real window manager).
  if(app.arguments().contains("--x11-wm-resize-fixture")) return runWmResizeFixture(app.arguments().contains("--fixture-legacy-completion-control"));
  if(!app.arguments().contains("--child")) {
    QTemporaryDir base;CHECK(base.isValid());
    // --layout-steps: one start, measured at many window sizes.
    const int rounds=app.arguments().contains("--layout-steps")||app.arguments().contains("--clock-matrix")?1:3;
    for(int round=0;round<rounds;round++) {
      QProcess child; child.setProcessChannelMode(QProcess::ForwardedChannels);
      QStringList args{"--child",base.path(),QString::number(round)};
      for(const char *flag:{"--baseline","--product-order","--display-x11","--window-grab","--layout-steps","--clock-top-left","--clock-matrix"})
        if(app.arguments().contains(flag))args<<flag;
      child.start(app.applicationFilePath(),args);CHECK(child.waitForFinished(40000));
      CHECK(child.exitStatus()==QProcess::NormalExit && child.exitCode()==0);
    }
    std::cout<<(rounds==3?"PASS three isolated real-Gecko process launches":"PASS layout steps")<<std::endl;return 0;
  }
  mark("child-start");
  MapSequence sequence;
  const QString base=app.arguments().value(2);const int round=app.arguments().value(3).toInt();
  // --product-order: main.cpp's order (the browser window is built and shown
  // while the host still starts). --display-x11: the product's display mode
  // (GL probing at its default) instead of software-only X11.
  const bool productOrder=app.arguments().contains("--product-order");
  const bool windowGrab=app.arguments().contains("--window-grab");
  QSettings::setPath(QSettings::NativeFormat,QSettings::UserScope,base+"/settings");
  BrowserProfileService profile(base+"/data",nullptr);EngineStorageManager storage(base+"/data");
  CHECK(QDir().mkpath(base+"/ipc") && ::chmod(QFile::encodeName(base+"/ipc").constData(),0700)==0);
  GeckoBackend::Config config;config.ipcRoot=base+"/ipc";config.display=app.arguments().contains("--display-x11")?GeckoHostProcess::Display::X11:GeckoHostProcess::Display::SoftwareX11;config.testInput=true;
  auto backend=std::make_unique<GeckoBackend>(config);auto *gecko=backend.get();
  CHECK(gecko->initialize(storage));EngineBackend::registerBackend(EngineType::Gecko,std::move(backend));
  EngineBackend::setSelectedEngineType(EngineType::Gecko);
  mark("host-spawned");
  auto *session=gecko->session();
  QObject::connect(session,&GeckoSession::ready,[]{mark("session-ready");});
  TabManager tabs;SessionStore store(base+"/data");BrowserServices services;
  services.profileService=&profile;services.tabManager=&tabs;services.sessionStore=&store;
  QSettings().setValue("ui_gecko/browser/backgroundVisible",true);
  QSettings().setValue("ui_gecko/browser/backgroundSource","solid-ember");
  if(app.arguments().contains("--clock-matrix")) {
    // Fresh isolated settings only: exercise collisions with actual shortcut
    // tiles instead of accepting an empty row as coverage.
    QJsonArray shortcuts;
    for(int i=0;i<8;i++)shortcuts.append(QJsonObject{{"name",QStringLiteral("Fixture %1").arg(i)},
      {"url",QStringLiteral("https://shortcut.invalid/%1").arg(i)}});
    QSettings().setValue("ui_gecko/browser/showFrequentSites",true);
    QSettings().setValue("ui_gecko/browser/topSitesSource","custom");
    QSettings().setValue("ui_gecko/browser/customShortcuts",QJsonDocument(shortcuts).toJson(QJsonDocument::Compact));
  }
  if(app.arguments().contains("--clock-top-left"))QSettings().setValue("ui_gecko/browser/geckoNewTab/clockPosition","top-left");
  std::unique_ptr<BrowserWindow> window;
  auto showWindow=[&]{
    window=std::make_unique<BrowserWindow>(services);
    if(round==0)window->ensureInitialTab();else window->restoreSession(store.load());
    window->show();mark("window-shown");
  };
  if(productOrder)showWindow();
  CHECK(waitFor([&]{return session->state()==GeckoSession::State::Ready;}));
  const qint64 hostPid=session->hostPid();
  std::cout<<"DNG-T host-pid "<<hostPid<<std::endl;
  if(!productOrder)showWindow();
  CHECK(waitFor([&]{auto *view=qobject_cast<GeckoEngineView *>(window->currentEngineView());return view && gecko->surfaceFor(view)->isPresenting(view);}));
  mark("presenting");
  auto *view=qobject_cast<GeckoEngineView *>(window->currentEngineView());CHECK(view);
  CHECK(waitFor([&]{auto *host=session->view(view->hostTabId());return host &&
      host->snapshot().value("internalPage")=="newtab" && view->isHostSelectionConfirmed();}));
  auto *raster=session->submit("test_newtab",{{"tabId",view->hostTabId()},{"operation","render"}});
  CHECK(waitFor([&]{return raster->isFinished();}) && raster->status()=="completed");
  const QImage expected(session->runDirectory()+"/newtab/newtab-render.png");CHECK(!expected.isNull());
  CHECK(waitFor([&]{
    // Under a rootless XWayland server the root window has no contents: the
    // browser window's own image (it includes the embedded native child).
    const QImage screen=windowGrab?window->screen()->grabWindow(window->winId()).toImage()
                                  :window->screen()->grabWindow(0).toImage();
    for(auto fraction:{QPointF(.5,.7),QPointF(.7,.8),QPointF(.8,.6)}) {
      const QPoint local(qRound(view->width()*fraction.x()),qRound(view->height()*fraction.y()));
      const QPoint at=windowGrab?view->mapTo(window.get(),local)*screen.devicePixelRatio()
                                :(view->mapToGlobal(local)-window->screen()->geometry().topLeft())*screen.devicePixelRatio();
      const QColor actual=screen.pixelColor(at);
      const QColor wanted=expected.pixelColor(qRound(expected.width()*fraction.x()),qRound(expected.height()*fraction.y()));
      if(actual==QColor(18,24,32) || qAbs(actual.red()-wanted.red())+qAbs(actual.green()-wanted.green())+qAbs(actual.blue()-wanted.blue())>6)return false;
    }
    return true;
  },10000));
  mark("pixels-ok");
  CHECK(window->screen()->grabWindow(window->winId()).save(QStringLiteral("/evidence/startup-%1.png").arg(round)));
  CHECK(window->tabStrip()->count()==(round==0?1:3));
  if(round==0) {window->addNewTab(QUrl("dalinira://newtab/"));window->addNewTab(QUrl("dalinira://newtab/"));}
  // Guarded shutdown binds every current document. Wait for document IDs
  // and loading state to settle, as the existing real-host suites do.
  QElapsedTimer stable;stable.start();QStringList previous;
  CHECK(waitFor([&]{
    QStringList current;bool loading=false;
    for(auto *host:session->views()) {current<<host->tabId()+"="+host->documentId();loading|=host->documentId().isEmpty()||host->snapshot().value("loading").toBool();}
    if(loading || current!=previous){previous=current;stable.restart();return false;}
    return stable.elapsed()>=300;
  }));
  if(app.arguments().contains("--layout-steps")||app.arguments().contains("--clock-matrix")) {
    const int failures=app.arguments().contains("--clock-matrix")?runClockMatrix(gecko,session,window.get())
                                                                :runLayoutSteps(gecko,session,window.get(),services);
    QElapsedTimer quiet;quiet.start();QStringList prior;
    waitFor([&]{QStringList now;bool loading=false;for(auto *host:session->views()){now<<host->tabId()+"="+host->documentId();loading|=host->documentId().isEmpty()||host->snapshot().value("loading").toBool();}
      if(loading||now!=prior){prior=now;quiet.restart();return false;}return quiet.elapsed()>=300;});
    const bool stoppedLayout=gecko->shutdownHost(10000);
    QFile::copy(storage.engineDir(EngineType::Gecko)+"/host-output.log",QStringLiteral("/evidence/host-%1.log").arg(round));
    CHECK(stoppedLayout);
    for(QWidget *w:QApplication::topLevelWidgets())if(auto *bw=qobject_cast<BrowserWindow *>(w);bw&&bw!=window.get())bw->deleteLater();
    QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);QApplication::processEvents();
    window.reset();EngineBackend::shutdown();
    return failures?1:0;
  }
  auto *focused=qobject_cast<GeckoEngineView *>(window->currentEngineView());CHECK(focused);
  window->activateWindow();focused->setFocus(Qt::OtherFocusReason);
  CHECK(waitFor([&]{return gecko->surfaceFor(focused)->inspect().value("inputFocusOnEmbedded").toBool();}));
  auto *address=window->findChild<QLineEdit *>(QStringLiteral("omnibox"));CHECK(address);address->setFocus();
  CHECK(waitFor([&]{return gecko->surfaceFor(focused)->inspect().value("inputFocus").toString()==QStringLiteral("0x%1").arg(window->winId(),0,16);}));
  window->saveSessionNow();
  QApplication::processEvents();
  int standalone=0;for(auto e:sequence.rootMaps)if(e.pid==hostPid)standalone++;
  std::cout<<"STARTUP round="<<round<<" hostRootMaps="<<standalone<<" tabs="<<window->tabStrip()->count()<<std::endl;
  QJsonArray maps;for(auto event:sequence.rootMaps) maps.append(QJsonObject{{"window",qint64(event.window)},{"pid",event.pid}});
  QFile evidence(QStringLiteral("/evidence/maps-%1.json").arg(round));CHECK(evidence.open(QIODevice::WriteOnly));
  evidence.write(QJsonDocument(QJsonObject{{"hostPid",hostPid},{"hostRootMaps",standalone},{"maps",maps}}).toJson());evidence.close();
  const bool stopped=gecko->shutdownHost(10000);
  QFile::copy(storage.engineDir(EngineType::Gecko)+"/host-output.log",QStringLiteral("/evidence/host-%1.log").arg(round));
  CHECK(stopped);window.reset();EngineBackend::shutdown();
  CHECK(app.arguments().contains("--baseline")?standalone>0:standalone==0);
}
