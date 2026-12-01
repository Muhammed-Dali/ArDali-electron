// Synthetic IPC + raster host in ONE process: real launcher and ownership
// checks must see the same PID on IPC and Wayland. Never a Gecko executable.
#include <QGuiApplication>
#include <QClipboard>
#include <QKeySequence>
#include <QWindow>
#include <qpa/qplatformwindow_p.h>
#include <qpa/qplatformwindow.h>
#include <wayland-client.h>
#include "dng-frame-seal-v1-client-protocol.h"
#include <sys/mman.h>
#include <unistd.h>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <memory>
#include <vector>
#include <QPainter>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QScreen>
#include <QFile>
#include <QLocalSocket>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QHash>
#include <QTimer>
#include <QUuid>
#include <QtEndian>

class Host;
// Test-only producer. Owns the buffers and the exact seal/attach/commit;
// QWindow handles configure and input, without a competing QBackingStore.
class Raster final : public QWindow {
  struct Buffer {
    wl_buffer *buffer=nullptr;
    void *data=MAP_FAILED;
    size_t bytes=0;
    bool busy=true;
    ~Buffer() { if(buffer)wl_buffer_destroy(buffer); if(data!=MAP_FAILED)munmap(data,bytes); }
  };
  wl_registry *registry=nullptr;
  wl_shm *shm=nullptr;
  dng_frame_seal_manager_v1 *seal=nullptr;
  wl_display *display=nullptr;
  std::vector<std::unique_ptr<Buffer>> buffers;
  quint64 frame=0;
  bool pending=false;
  void initialize() {
    auto *app=qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    auto *native=nativeInterface<QNativeInterface::Private::QWaylandWindow>();
    if(!app || !native || !native->surface())qFatal("synthetic: native surface required");
    display=app->display();
    auto *wrapper=static_cast<wl_display *>(wl_proxy_create_wrapper(display));
    wl_proxy_set_queue(reinterpret_cast<wl_proxy *>(wrapper),wl_proxy_get_queue(reinterpret_cast<wl_proxy *>(native->surface())));
    registry=wl_display_get_registry(wrapper);
    wl_proxy_wrapper_destroy(wrapper);
    static const wl_registry_listener listener{
      [](void *data,wl_registry *r,uint32_t name,const char *iface,uint32_t) {
        auto *self=static_cast<Raster *>(data);
        if(!strcmp(iface,"wl_shm"))self->shm=static_cast<wl_shm *>(wl_registry_bind(r,name,&wl_shm_interface,1));
        if(!strcmp(iface,"dng_frame_seal_manager_v1"))self->seal=static_cast<dng_frame_seal_manager_v1 *>(wl_registry_bind(r,name,&dng_frame_seal_manager_v1_interface,1));
      }, [](void *,wl_registry *,uint32_t) {}};
    wl_registry_add_listener(registry,&listener,this);
    wl_display_flush(display);
  }
 public:
  Raster() {
    setSurfaceType(QSurface::RasterSurface); setFlags(Qt::Window|Qt::FramelessWindowHint);
    // Keep producing actual frames after IPC/Wayland ordering races, just
    // like a live renderer. A commit preceding the broker fence cannot lift it.
    auto *tick=new QTimer(this);
    connect(tick,&QTimer::timeout,this,[this]{if(isExposed())update();});
    tick->start(30);
  }
  ~Raster() override {
    buffers.clear();
    if(seal)dng_frame_seal_manager_v1_destroy(seal);
    if(shm)wl_shm_destroy(shm);
    if(registry)wl_registry_destroy(registry);
  }
  quint64 document=0;
  void update() {
    if(pending)return;
    pending=true;
    QTimer::singleShot(10,this,[this]{pending=false;render();});
  }
  void exposeEvent(QExposeEvent *) override { if(isExposed())update(); }
  void render() {
    if(!isExposed())return;
    if(!registry)initialize();
    if(!shm || !seal) { update();return; }
    auto *surface=nativeInterface<QNativeInterface::Private::QWaylandWindow>()->surface();
    const QSize logical=handle()->geometry().size();
    if(logical.isEmpty())return;
    const int scale=qMax(1,int(std::ceil(width()*devicePixelRatio()/logical.width())));
    const QSize pixels=logical*scale;
    if(pixels.isEmpty() || pixels.width()>8192 || pixels.height()>8192)qFatal("synthetic: invalid size");
    buffers.erase(std::remove_if(buffers.begin(),buffers.end(),[](const auto &b){return !b->busy;}),buffers.end());
    if(buffers.size()>=3){update();return;}
    auto b=std::make_unique<Buffer>();
    b->bytes=size_t(pixels.width())*pixels.height()*4;
    int fd=memfd_create("dng-synthetic-sealed",MFD_CLOEXEC);
    if(fd<0 || ftruncate(fd,off_t(b->bytes)))qFatal("synthetic: memfd allocation");
    b->data=mmap(nullptr,b->bytes,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if(b->data==MAP_FAILED)qFatal("synthetic: mmap");
    QImage image(static_cast<uchar *>(b->data),pixels.width(),pixels.height(),QImage::Format_ARGB32_Premultiplied);
    { QPainter p(&image);
      const int w=pixels.width(),h=pixels.height();
      p.fillRect(0,0,w/2,h/2,tl);p.fillRect(w/2,0,w-w/2,h/2,tr);
      p.fillRect(0,h/2,w/2,h-h/2,bl);p.fillRect(w/2,h/2,w-w/2,h-h/2,br);
    }
    auto *pool=wl_shm_create_pool(shm,fd,int(b->bytes));
    b->buffer=wl_shm_pool_create_buffer(pool,0,pixels.width(),pixels.height(),pixels.width()*4,WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);::close(fd);
    static const wl_buffer_listener released{[](void *data,wl_buffer *){static_cast<Buffer *>(data)->busy=false;}};
    wl_buffer_add_listener(b->buffer,&released,b.get());
    wl_surface_set_buffer_scale(surface,scale);
    wl_surface_attach(surface,b->buffer,0,0);
    const quint64 serial=++frame;
    dng_frame_seal_manager_v1_seal(seal,surface,b->buffer,pixels.width(),pixels.height(),
      uint32_t(document>>32),uint32_t(document),uint32_t(serial>>32),uint32_t(serial));
    wl_surface_damage_buffer(surface,0,0,pixels.width(),pixels.height());
    wl_surface_commit(surface);wl_display_flush(display);
    buffers.push_back(std::move(b));
  }
  Host *host=nullptr;
  QString windowId;
  // The same reactions as the real fixture page (wayland_real_probe.cpp):
  // 'a' cyan / 'b' black first quadrant, 'i' grey / "'" black third, the
  // dotless 'ı' purple fourth, the typed text "aiı" teal second, a click
  // magenta second; Ctrl+C copies.
  QColor tl=Qt::red, tr=Qt::green, bl=Qt::blue, br=Qt::yellow;
  QString value;
  void keyPressEvent(QKeyEvent *event) override {
    if(event->matches(QKeySequence::Copy)) { QGuiApplication::clipboard()->setText(value); return; }
    if(event->modifiers()&Qt::ControlModifier) return;  // Ctrl+A: select all
    const QString text=event->text();
    if(text==QStringLiteral("a")) tl=Qt::cyan;
    if(text==QStringLiteral("b")) tl=Qt::black;
    if(text==QStringLiteral("i")) bl=QColor(0x80,0x80,0x80);
    if(text==QStringLiteral("'")) bl=Qt::black;
    if(text==QString(QChar(0x0131))) br=QColor(0x80,0,0x80);
    if(text==QStringLiteral("z")) br=QColor(0,0x80,0);
    if(!text.isEmpty() && text.at(0).isPrint()) value+=text;
    if(value==QStringLiteral("ai")+QChar(0x0131)) tr=QColor(0,0x80,0x80);
    update();
  }
  void mousePressEvent(QMouseEvent *event) override {
    tr=Qt::magenta;
    if(event->position().x()<width()/2 && event->position().y()>=height()/2 &&
        value==QStringLiteral("ai")+QChar(0x0131)) bl=Qt::white;
    update();
  }
  void resizeEvent(QResizeEvent *event) override;
};
class Host final : public QObject {
 public:
  QLocalSocket socket;
  QByteArray input;
  QString session = QUuid::createUuid().toString(QUuid::Id128);
  QHash<QString,Raster *> windows;
  QHash<QString,QString> tabs, tabWindows;
  qint64 document=0;
  qint64 sequence=0, commandSequence=0;
  bool welcomed=false;
  void write(QJsonObject o, bool envelope=true) {
    if(envelope) { o["sessionId"]=session; o["sequence"]=++sequence; }
    const QByteArray bytes=QJsonDocument(o).toJson(QJsonDocument::Compact);
    QByteArray header(4,Qt::Uninitialized);qToBigEndian<quint32>(bytes.size(),header.data());
    socket.write(header+bytes);socket.flush();
  }
  bool start() {
    QFile token(qEnvironmentVariable("DNG_IPC_TOKEN_FILE"));
    if(!token.open(QIODevice::ReadOnly))return false;
    const QString secret=QString::fromLatin1(token.readAll().trimmed());token.close();token.remove();
    connect(&socket,&QLocalSocket::readyRead,this,[this]{read();});
    connect(&socket,&QLocalSocket::disconnected,qApp,[]{qApp->quit();});
    socket.connectToServer(qEnvironmentVariable("DNG_IPC_SOCKET"));
    if(!socket.waitForConnected(5000))return false;
    write({{"type","hello"},{"protocol",1},{"supportedProtocols",QJsonArray{1,2,3}},
      {"sessionId",session},{"token",secret},{"pid",QCoreApplication::applicationPid()},
      {"features",QJsonArray{"multi-window-v1","embedded-display-v1","embedded-display-size-v1"}}},false);
    return true;
  }
  void state(const QString &tab,const QString &url) {
    const quint64 current=quint64(++document);
    auto *window=windows.value(tabWindows.value(tab));
    if(window && url!=QLatin1String("https://fixture.invalid/new-document")) { window->document=current;window->update(); }
    write({{"type","state"},{"tabId",tab},{"windowId",tabWindows.value(tab)},
      {"title","synthetic fixture"},{"url",url},{"documentURI",url},{"remoteType","web"},
      {"contentPid",QCoreApplication::applicationPid()},{"loading",false},{"canGoBack",false},{"canGoForward",false},
      {"mediaPlaying",false},{"mediaAudible",false},{"hasBeforeUnload",false},{"crashed",false},
      {"documentId",QString::number(current)}});
  }
  void notifyContentPainted(const QString &wId, int w, int h) {
    write({{"type","content-painted"},{"windowId",wId},{"documentId",QString::number(document)},{"width",w},{"height",h}});
  }
  QString open(const QString &id,const QString &tag) {
    auto *window=new Raster;
    window->host=this;
    window->windowId=id;
    window->setTitle(QStringLiteral("DNG-HOST ")+tag);
    window->resize(900,700); windows.insert(id,window);
    // No map before present_window, as in the real host's display.js.
    write({{"type","window-tagged"},{"windowId",id},{"tag",tag}});
    const QString tab="tab-"+QUuid::createUuid().toString(QUuid::Id128);
    tabs.insert(id,tab);tabWindows.insert(tab,id);
    write({{"type","tab-created"},{"windowId",id},{"tabId",tab},{"source","window"},
      {"url","about:blank"},{"title",""},{"loading",false},{"active",true}});
    write({{"type","active-tab-changed"},{"windowId",id},{"tabId",tab}});
    state(tab,"about:blank");
    return tab;
  }
  void read() {
    input+=socket.readAll();
    while(input.size()>=4) {
      const quint32 length=qFromBigEndian<quint32>(input.constData());
      if(length>1024*1024){qApp->exit(4);return;}
      if(input.size()<length+4)return;
      const QJsonObject o=QJsonDocument::fromJson(input.mid(4,length)).object();input.remove(0,length+4);
      const QString type=o["type"].toString();
      if(!welcomed) {
        if(type!="welcome" || o["sessionId"]!=session || o["protocol"].toInt()!=3){qApp->exit(5);return;}
        welcomed=true;open(o["windowId"].toString(),o["windowTag"].toString());continue;
      }
      if(o["sessionId"]!=session || o["commandSequence"].toInteger()<=commandSequence){qApp->exit(6);return;}
      commandSequence=o["commandSequence"].toInteger();
      QJsonObject ack{{"type","ack"},{"requestId",o["requestId"]},{"command",type}};
      if(type=="present_window") {
        auto *window=windows.value(o["windowId"].toString());
        if(!window){qApp->exit(7);return;}
        // nsIBaseWindow::setSize takes native pixels. QWindow::resize takes
        // logical pixels: emulate the real launch contract at integer scale.
        // A not-yet-created QWindow reports DPR 1. GTK's native widget uses
        // its display scale even while hidden; mirror that using the screen.
        const qreal ratio=window->screen()->devicePixelRatio();
        window->resize(qRound(o["width"].toInt()/ratio),qRound(o["height"].toInt()/ratio)); window->show();
        ack["windowId"]=o["windowId"];
      } else if(type=="create_window") {
        ack["tabId"]=open(o["windowId"].toString(),o["tag"].toString());ack["windowId"]=o["windowId"];
      } else if(type=="load_url") {
        state(o["tabId"].toString(),o["url"].toString());ack["tabId"]=o["tabId"];
      } else if(type=="shutdown") {
        ack["documents"]=o["documents"];write(ack);
        QTimer::singleShot(10,qApp,[]{qApp->quit();});continue;
      }
      write(ack);
    }
  }
  ~Host() { qDeleteAll(windows); }
};
void Raster::resizeEvent(QResizeEvent *event) {
  QWindow::resizeEvent(event);
  update();
  if(host && !windowId.isEmpty()) {
    host->notifyContentPainted(windowId, width(), height());
  }
}
int main(int argc,char **argv) {
  qputenv("QT_QPA_PLATFORM","wayland");
  qputenv("QT_WAYLAND_CLIENT_BUFFER_INTEGRATION","none");
  QGuiApplication app(argc,argv);
  Host host; if(!host.start())return 3;
  return app.exec();
}
