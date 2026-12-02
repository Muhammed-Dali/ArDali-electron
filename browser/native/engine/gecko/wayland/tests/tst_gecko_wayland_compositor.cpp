// Stage 1 prototype suite: GeckoWaylandCompositor + GeckoWaylandPageWindow
// against dng_wayland_test_client (a Qt raster Wayland client) and
// dng_wayland_raw_client (plain libwayland, for protocol sequences a toolkit
// never sends). Engine-free.
//
// Runs only under tests/run-isolated.sh: QT_QPA_PLATFORM=offscreen for this
// process, a private XDG_RUNTIME_DIR/HOME under DNG_WL_TEST_ROOT for both
// processes, no DISPLAY / WAYLAND_DISPLAY / reachable D-Bus session. The
// client connects only to the private socket (absolute WAYLAND_DISPLAY).
//
// Absence checks: whenever a test asserts that something did NOT reach a
// client (a suppressed key, a frame callback of a hidden page), it first
// sends a positive marker that travels the same path after the suppressed
// event and waits for the marker; the client processes events in order, so
// once the marker is seen the suppressed event would have been seen too.

#include <QApplication>
#include <QUrl>
#include <QDropEvent>
#include <QMimeData>
#include <QInputMethodQueryEvent>
#include <QInputMethodEvent>
#include <QClipboard>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QKeyEvent>
#include <QProcess>
#include <QRegularExpression>
#include <QScreen>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QWaylandClient>
#include <QWaylandCompositor>
#include <QWaylandSurface>
#include <QWheelEvent>
#include <QWidget>
#include <QtMath>
#include <functional>
#include <qpa/qwindowsysteminterface.h>  // hardware-like key events (native scan codes), tests only
#include <memory>
#include <xkbcommon/xkbcommon.h>
#include <vector>

#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#include "gecko_wayland_admission.h"
#include "gecko_wayland_compositor.h"
#include "gecko_wayland_fractional_scale.h"
#include "gecko_wayland_page_window.h"
#include "gecko_wayland_gpu_device.h"  // GpuSourceLease
#include <linux/udmabuf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

using namespace dalinira::engine::wayland;

namespace {

QString testRoot() { return QString::fromLocal8Bit(qgetenv("DNG_WL_TEST_ROOT")); }

QString makePrivateDir(const QString &name, mode_t mode = 0700) {
  const QString path = testRoot() + QLatin1Char('/') + name;
  QDir().mkpath(path);
  chmod(QFile::encodeName(path).constData(), mode);
  return path;
}

QStringList dirEntries(const QString &dir) {
  return QDir(dir).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name);
}

QList<QJsonObject> readEvents(const QString &file) {
  QList<QJsonObject> events;
  QFile f(file);
  if (!f.open(QIODevice::ReadOnly)) return events;
  for (const QByteArray &line : f.readAll().split('\n'))
    if (!line.isEmpty()) events.append(QJsonDocument::fromJson(line).object());
  return events;
}

using Pred = std::function<bool(const QJsonObject &)>;

int countEvents(const QString &file, const Pred &pred) {
  int n = 0;
  for (const QJsonObject &e : readEvents(file))
    if (pred(e)) ++n;
  return n;
}

QJsonObject lastEvent(const QString &file, const Pred &pred) {
  QJsonObject last;
  for (const QJsonObject &e : readEvents(file))
    if (pred(e)) last = e;
  return last;
}

bool waitEvent(const QString &file, const Pred &pred, int timeoutMs = 5000) {
  QElapsedTimer t;
  t.start();
  while (t.elapsed() < timeoutMs) {
    if (countEvents(file, pred) > 0) return true;
    QTest::qWait(20);
  }
  return false;
}

Pred ev(const char *name) {
  return [name](const QJsonObject &e) { return e.value(QStringLiteral("ev")).toString() == QLatin1String(name); };
}

Pred keyEv(int key, const char *type = nullptr) {
  return [key, type](const QJsonObject &e) {
    return e.value("ev").toString() == "key" && e.value("key").toInt() == key &&
           (!type || e.value("type").toString() == QLatin1String(type));
  };
}

// A hardware-like key event (native scan code = xkb keycode, native
// modifiers = X11-style state) for `window`.
void nativeKey(QWindow *window, QEvent::Type type, int qtKey, Qt::KeyboardModifiers mods, quint32 scan,
               quint32 nativeMods = 0, const QString &text = {}) {
  QWindowSystemInterface::handleExtendedKeyEvent(window, type, qtKey, mods, scan, 0, nativeMods, text);
  QWindowSystemInterface::flushWindowSystemEvents();
}

QColor pixelAt(const QImage &frame, const QPointF &logical) {
  const QPoint device = (logical * frame.devicePixelRatio()).toPoint();
  if (!frame.rect().contains(device)) return {};
  return frame.pixelColor(device);
}

// Every sampled point of the logical area shows `colour`.
bool solid(const QImage &frame, QSize logical, const QColor &colour) {
  if (frame.isNull()) return false;
  for (int i = 1; i < 8; ++i)
    for (int j = 1; j < 8; ++j)
      if (pixelAt(frame, {logical.width() * i / 8.0, logical.height() * j / 8.0}) != colour) return false;
  return true;
}

int countColour(const QImage &frame, const QColor &colour) {
  int n = 0;
  const QRgb want = colour.rgba();
  for (int y = 0; y < frame.height(); ++y)
    for (int x = 0; x < frame.width(); ++x)
      if (frame.pixel(x, y) == want) ++n;
  return n;
}

bool onlyColours(const QImage &frame, const QList<QColor> &colours) {
  QList<QRgb> want;
  for (const QColor &c : colours) want.append(c.rgba());
  for (int y = 0; y < frame.height(); ++y)
    for (int x = 0; x < frame.width(); ++x)
      if (!want.contains(frame.pixel(x, y))) return false;
  return true;
}

// The GTK stand-in paints quadrants red/green/blue/yellow over its whole
// content. A presented frame that shows client content must show exactly
// that, right up to every edge of the page: a client-side title bar, a CSD
// shadow margin or a buffer of the wrong size (e.g. the 1280x800 default
// before the first configure) all break one of these points.
bool gtkEdgesExact(const QImage &frame, QSize logical, QString *why) {
  const qreal w = logical.width(), h = logical.height(), in = 2;  // 2 logical px inside the edge
  const QColor red(255, 0, 0), green(0, 255, 0), blue(0, 0, 255), yellow(255, 255, 0);
  const struct {
    QPointF at;
    QColor want;
  } points[] = {
      {{in, in}, red},           {{w * 0.25, in}, red},         {{w * 0.75, in}, green},
      {{w - in, in}, green},     {{in, h * 0.25}, red},         {{w - in, h * 0.25}, green},
      {{in, h * 0.75}, blue},    {{w - in, h * 0.75}, yellow},  {{in, h - in}, blue},
      {{w * 0.25, h - in}, blue}, {{w * 0.75, h - in}, yellow}, {{w - in, h - in}, yellow},
  };
  for (const auto &p : points) {
    const QColor got = pixelAt(frame, p.at);
    if (got != p.want) {
      if (why) *why = QStringLiteral("(%1,%2) is %3, want %4").arg(p.at.x()).arg(p.at.y()).arg(got.name(), p.want.name());
      return false;
    }
  }
  return true;
}

// Whether a frame shows client content at all (the page's own backing store
// is black before the first accepted commit).
bool showsContent(const QImage &frame, QSize logical) {
  return pixelAt(frame, {logical.width() * 0.25, logical.height() * 0.25}) != QColor(0, 0, 0) ||
         pixelAt(frame, {logical.width() * 0.75, logical.height() * 0.75}) != QColor(0, 0, 0);
}

quint64 startTimeOf(qint64 pid) {
  const auto stat = readProcStat(pid);
  return stat ? stat->startTime : 0;
}

const QColor kRed(255, 0, 0), kGreen(0, 255, 0), kBlue(0, 0, 255), kMagenta(255, 0, 255), kBlack(0, 0, 0);

}  // namespace


// A stand-in for the GPU copy device: like GeckoWaylandGpuDevice it keeps the
// source lease (the client's wl_buffer reference) until the test completes
// the copy, and its "copy" is a real dma-buf (udmabuf) filled with green,
// never the client's pixels, so a presented green frame proves the frame
// came through the import and readback path. CPU memory: not GPU evidence.
struct FakeImportDevice final : DmabufCommitImporter::Device {
  struct Image {
    std::shared_ptr<GpuSourceLease> lease;
    bool done = false;
    int fd = -1;
    QSize size;
  };
  QMap<quint64, Image> images;
  quint64 next = 0;
  int copies = 0, acquireFencesSeen = 0;
  ~FakeImportDevice() override {
    for (auto &img : images)
      if (img.fd >= 0) close(img.fd);
  }
  static int greenDmaBuf(QSize size) {
    const int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    const size_t bytes = (size_t(size.width()) * size.height() * 4 + 4095) & ~size_t(4095);
    const int mem = memfd_create("fake-gpu-copy", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    int buf = -1;
    if (dev >= 0 && mem >= 0 && ftruncate(mem, off_t(bytes)) == 0) {
      auto *px = static_cast<quint32 *>(mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, mem, 0));
      if (px != MAP_FAILED) {
        for (qint64 i = 0; i < qint64(size.width()) * size.height(); ++i) px[i] = 0xff00ff00u;
        munmap(px, bytes);
        udmabuf_create c{};
        c.memfd = uint32_t(mem);
        c.flags = UDMABUF_FLAGS_CLOEXEC;
        c.size = bytes;
        if (fcntl(mem, F_ADD_SEALS, F_SEAL_SHRINK) == 0) buf = ioctl(dev, UDMABUF_CREATE, &c);
      }
    }
    if (mem >= 0) close(mem);
    if (dev >= 0) close(dev);
    return buf;
  }
  DmabufCommitImporter::CopyStatus copy(const DmaBufLayout &layout, int acquire,
                                        std::shared_ptr<GpuSourceLease> lease, quint64 *image,
                                        QString *) override {
    ++copies;
    if (inspectAcquireFence(acquire) == AcquireFenceStatus::Signaled) ++acquireFencesSeen;
    else return DmabufCommitImporter::CopyStatus::Rejected;
    Image img;
    img.lease = std::move(lease);
    img.size = layout.pixels;
    img.fd = greenDmaBuf(layout.pixels);
    if (img.fd < 0) return DmabufCommitImporter::CopyStatus::Rejected;
    *image = ++next;
    images.insert(*image, std::move(img));
    return DmabufCommitImporter::CopyStatus::Submitted;
  }
  void complete(quint64 id) {
    images[id].done = true;
    images[id].lease.reset();  // the source is no longer read
  }
  DmabufCommitImporter::ImageStatus poll(quint64 id) override {
    if (!images.contains(id)) return DmabufCommitImporter::ImageStatus::Unknown;
    return images[id].done ? DmabufCommitImporter::ImageStatus::Ready : DmabufCommitImporter::ImageStatus::Pending;
  }
  DmabufCommitImporter::ReleaseStatus release(quint64 id) override {
    if (!images.contains(id)) return DmabufCommitImporter::ReleaseStatus::Unknown;
    if (!images[id].done) return DmabufCommitImporter::ReleaseStatus::Pending;
    close(images[id].fd);
    images.remove(id);
    return DmabufCommitImporter::ReleaseStatus::Released;
  }
  std::optional<OwnedDmaBufDescriptors> exportReady(quint64 id) override {
    if (!images.contains(id) || !images[id].done) return {};
    const Image &img = images[id];
    DmaBufLayout l;
    l.pixels = img.size;
    l.format = DmaBufArgb8888;
    l.planes = {{img.fd, 0, quint32(img.size.width() * 4), 0}};
    return OwnedDmaBufDescriptors::duplicate(l, {{DmaBufArgb8888, 0, false}}, 64ULL * 1024 * 1024);
  }
};


class TestGeckoWaylandCompositor : public QObject {
  Q_OBJECT

  struct Client {
    std::unique_ptr<QProcess> process;
    QString out;
    qint64 pid() const { return process ? process->processId() : 0; }
  };

  struct Session {
    std::unique_ptr<GeckoWaylandCompositor> compositor;
    std::unique_ptr<QWidget> top;
    QWidget *container = nullptr;
    GeckoWaylandPageWindow *page = nullptr;
    QString dir;
    Client client;
    SurfaceBinding binding;
    std::vector<std::unique_ptr<QWidget>> extraTops;  // further pages
    std::vector<Client> extraClients;
  };

  using Tweak = std::function<void(GeckoWaylandCompositor::Options &)>;

  int serial_ = 0;
  QList<qint64> surfaceClientPids_;  // pid of every client that created a surface
  QList<QPair<quint64, QString>> available_;  // surfaceAvailable of the latest compositor

  QString uniqueName(const char *prefix) { return QStringLiteral("%1%2").arg(QLatin1String(prefix)).arg(++serial_); }
  QString newTag(const char *prefix = "tag") { return QStringLiteral("%1%2abcdefgh").arg(QLatin1String(prefix)).arg(++serial_); }

  QProcessEnvironment clientEnvironment(const QString &socket) {
    QProcessEnvironment env;  // nothing inherited from the operator's session
    const QString root = testRoot();
    env.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
    env.insert(QStringLiteral("LANG"), QStringLiteral("C.UTF-8"));
    env.insert(QStringLiteral("HOME"), root + QStringLiteral("/client-home"));
    env.insert(QStringLiteral("XDG_RUNTIME_DIR"), root + QStringLiteral("/client-xdg"));
    env.insert(QStringLiteral("XDG_CONFIG_HOME"), root + QStringLiteral("/client-home/.config"));
    env.insert(QStringLiteral("XDG_CACHE_HOME"), root + QStringLiteral("/client-home/.cache"));
    env.insert(QStringLiteral("DBUS_SESSION_BUS_ADDRESS"), QStringLiteral("unix:path=") + root + QStringLiteral("/no-bus"));
    env.insert(QStringLiteral("DBUS_SYSTEM_BUS_ADDRESS"), QStringLiteral("unix:path=") + root + QStringLiteral("/no-bus"));
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("wayland"));
    env.insert(QStringLiteral("GDK_BACKEND"), QStringLiteral("wayland"));
    env.insert(QStringLiteral("GTK_USE_PORTAL"), QStringLiteral("0"));
    env.insert(QStringLiteral("QT_WAYLAND_CLIENT_BUFFER_INTEGRATION"), QStringLiteral("none"));  // shm only
    if (!socket.isEmpty()) env.insert(QStringLiteral("WAYLAND_DISPLAY"), socket);
    if (qEnvironmentVariableIsSet("DNG_WL_CLIENT_DEBUG")) env.insert(QStringLiteral("WAYLAND_DEBUG"), QStringLiteral("1"));
    return env;
  }

  Client spawnProcess(const QString &program, const QString &socket, const QStringList &args, QString out = {}) {
    Client c;
    c.out = out.isEmpty() ? testRoot() + QStringLiteral("/") + uniqueName("events-") + QStringLiteral(".jsonl") : out;
    c.process = std::make_unique<QProcess>();
    c.process->setProcessEnvironment(clientEnvironment(socket));
    c.process->setStandardOutputFile(c.out + QStringLiteral(".log"));
    c.process->setStandardErrorFile(c.out + QStringLiteral(".log"), QIODevice::Append);
    c.process->start(program, args + QStringList{QStringLiteral("--out"), c.out});
    c.process->waitForStarted(5000);
    return c;
  }

  Client spawnClient(const QString &socket, const QString &title, QStringList extra = {}) {
    return spawnProcess(QStringLiteral(DNG_WL_TEST_CLIENT), socket,
                        QStringList{QStringLiteral("--wait-stdin"), QStringLiteral("--title"), title} + extra);
  }

  // The raw client always waits for "go" on stdin.
  Client spawnRaw(const QString &socket, const QStringList &args) {
    return spawnProcess(QStringLiteral(DNG_WL_RAW_CLIENT), socket, args);
  }

  static void go(Client &c) {
    c.process->write("go\n");
    c.process->waitForBytesWritten(1000);
  }

  // Sends one raw-client step and waits until the client has round-tripped
  // it (the compositor dispatched every request of the step).
  static bool runStep(Client &c, const QString &line, bool *ok = nullptr, int timeoutMs = 5000) {
    const QString name = line.section(QLatin1Char(' '), 0, 0);
    const Pred done = [name](const QJsonObject &e) { return e.value("ev").toString() == "step" && e.value("name").toString() == name; };
    const int before = countEvents(c.out, done);
    c.process->write((line + QLatin1Char('\n')).toUtf8());
    c.process->waitForBytesWritten(1000);
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < timeoutMs) {
      if (countEvents(c.out, done) > before) {
        if (ok) *ok = lastEvent(c.out, done).value("ok").toBool();
        return true;
      }
      if (c.process->state() == QProcess::NotRunning) break;
      QTest::qWait(20);
    }
    if (ok) *ok = false;
    return false;
  }

  bool offerFractionalScale_ = true;

  bool startCompositor(Session &s, QString *why, const Tweak &tweak = {}) {
    s.dir = makePrivateDir(uniqueName("c"));
    s.compositor = std::make_unique<GeckoWaylandCompositor>();
    available_.clear();
    connect(s.compositor.get(), &GeckoWaylandCompositor::surfaceAvailable, this,
            [this](quint64 generation, const QString &windowId) { available_.append({generation, windowId}); });
    GeckoWaylandCompositor::Options o;
    o.runtimeDirectory = s.dir;
    o.socketName = QStringLiteral("w");
    o.offerFractionalScale = offerFractionalScale_;
    if (tweak) tweak(o);
    if (!s.compositor->start(o, why)) return false;
    connect(s.compositor->waylandCompositor(), &QWaylandCompositor::surfaceCreated, this,
            [this](QWaylandSurface *surface) {
              surfaceClientPids_.append(surface->client() ? surface->client()->processId() : -1);
            });
    return true;
  }

  // A page for `binding` in its own top-level widget of size `area`.
  GeckoWaylandPageWindow *showExtraPage(Session &s, const SurfaceBinding &binding, QString *why,
                                        QSize area = QSize(400, 300)) {
    auto *page = s.compositor->expectSurface(binding, why);
    if (!page) return nullptr;
    auto top = std::make_unique<QWidget>();
    top->resize(area);
    QWidget *container = QWidget::createWindowContainer(page, top.get());
    container->setGeometry(QRect(QPoint(), area));
    top->show();
    QWidget *raw = top.get();
    s.extraTops.push_back(std::move(top));
    if (!QTest::qWaitForWindowExposed(raw) || !QTest::qWaitFor([&] { return page->isExposed(); }, 5000)) return nullptr;
    return page;
  }

  // Creates the page for `binding` in a 400x300 page area and shows it.
  bool showPage(Session &s, const SurfaceBinding &binding, QString *why, QSize area = QSize(400, 300)) {
    s.binding = binding;
    s.page = s.compositor->expectSurface(binding, why);
    if (!s.page) return false;
    s.top = std::make_unique<QWidget>();
    s.top->resize(area);
    s.container = QWidget::createWindowContainer(s.page, s.top.get());
    s.container->setGeometry(QRect(QPoint(), area));
    s.top->show();
    return QTest::qWaitForWindowExposed(s.top.get()) && QTest::qWaitFor([&] { return s.page->isExposed(); }, 5000);
  }

  // Full happy path: compositor, registered client, page, mapped content.
  bool mapClient(Session &s, QStringList extra = {}, QSize area = QSize(400, 300), const Tweak &tweak = {}) {
    QString why;
    if (!startCompositor(s, &why, tweak)) {
      qWarning() << why;
      return false;
    }
    const QString tag = newTag();
    s.client = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST ") + tag, extra);
    const qint64 pid = s.client.pid();
    if (!s.compositor->registerHost(pid, startTimeOf(pid), 1, &why)) {
      qWarning() << why;
      return false;
    }
    if (!showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("win-1")}, &why, area)) {
      qWarning() << "showPage" << why;
      return false;
    }
    QSignalSpy content(s.page, &GeckoWaylandPageWindow::contentReady);
    go(s.client);
    // Initial black backing-store frames do not prove a client mapped.
    // Wait for actual accepted client content, including synchronous arrival.
    return QTest::qWaitFor([&] { return !content.isEmpty(); }, 10000);
  }

  // The same with the raw client: one toplevel in `colour` (plus `extra`
  // arguments), presented solid in the page.
  bool mapRaw(Session &s, const QString &colour = QStringLiteral("red"), QStringList extra = {},
              const Tweak &tweak = {}) {
    QString why;
    if (!startCompositor(s, &why, tweak)) {
      qWarning() << why;
      return false;
    }
    const QString tag = newTag("raw");
    s.client = spawnRaw(s.compositor->socketPath(),
                        QStringList{QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:%2").arg(tag, colour)} + extra);
    const qint64 pid = s.client.pid();
    if (!s.compositor->registerHost(pid, startTimeOf(pid), 1, &why)) {
      qWarning() << why;
      return false;
    }
    if (!showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("win-1")}, &why)) {
      qWarning() << "showPage" << why;
      return false;
    }
    go(s.client);
    return waitEvent(s.client.out, ev("ready")) && QTest::qWaitFor([&] { return s.page->hasSurface(); }, 5000) &&
           QTest::qWaitFor([&] { return s.page->isPresentable(); }, 5000);
  }

  // The GTK3 stand-in for the Gecko host window (1280x800 default size,
  // decorated): registered, bound to a page of `area`, mapped with content.
  bool mapGtk(Session &s, QStringList extra = {}, QSize area = QSize(400, 300), const Tweak &tweak = {},
              const std::function<void(Session &)> &beforeGo = {}, bool requireQuadrants = true) {
    QString why;
    if (!startCompositor(s, &why, tweak)) {
      qWarning() << why;
      return false;
    }
    const QString tag = newTag("gtk");
    s.client = spawnProcess(QStringLiteral(DNG_WL_GTK_CLIENT), s.compositor->socketPath(),
                            QStringList{QStringLiteral("--title"), QStringLiteral("DNG-HOST ") + tag} + extra);
    const qint64 pid = s.client.pid();
    if (!s.compositor->registerHost(pid, startTimeOf(pid), 1, &why)) {
      qWarning() << why;
      return false;
    }
    if (!showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("gtk-win")}, &why, area)) {
      qWarning() << "showPage" << why;
      return false;
    }
    QSignalSpy content(s.page, &GeckoWaylandPageWindow::contentReady);
    if (beforeGo) beforeGo(s);
    go(s.client);
    if (!QTest::qWaitFor([&] { return !content.isEmpty(); }, 10000) ||
        (requireQuadrants && !waitQuadrants(s, area, 5000))) {
      qWarning() << "gtk did not map" << s.page->inspect() << s.client.out;
      return false;
    }
    return true;
  }

  bool waitQuadrants(GeckoWaylandPageWindow *page, QSize logical, int timeoutMs = 5000) {
    const qreal w = logical.width(), h = logical.height();
    return QTest::qWaitFor(
        [&] {
          const QImage f = page->presentedFrame();
          return pixelAt(f, {w * 0.25, h * 0.25}) == QColor(255, 0, 0) &&
                 pixelAt(f, {w * 0.75, h * 0.25}) == QColor(0, 255, 0) &&
                 pixelAt(f, {w * 0.25, h * 0.75}) == QColor(0, 0, 255) &&
                 pixelAt(f, {w * 0.75, h * 0.75}) == QColor(255, 255, 0);
        },
        timeoutMs);
  }
  bool waitQuadrants(Session &s, QSize logical, int timeoutMs = 5000) { return waitQuadrants(s.page, logical, timeoutMs); }

  // Forces a fresh frame from the owned copies and waits for it.
  static bool presentAgain(GeckoWaylandPageWindow *page) {
    const int before = page->framesPresented();
    page->requestUpdate();
    return QTest::qWaitFor([&] { return page->framesPresented() > before; }, 3000);
  }

  // QProcess::waitForFinished() is false for a process that already exited.
  static bool exits(Client &c, int timeoutMs = 5000) {
    return c.process->state() == QProcess::NotRunning || c.process->waitForFinished(timeoutMs);
  }

  static void stop(Client &c) {
    if (c.process && c.process->state() != QProcess::NotRunning) {
      c.process->kill();
      c.process->waitForFinished(3000);
    }
  }

  void finish(Session &s) {
    stop(s.client);
    for (Client &c : s.extraClients) stop(c);
    s.extraTops.clear();
    s.top.reset();  // deletes the container and with it the page window
    s.compositor.reset();
  }

 private slots:
  void initTestCase() {
    QVERIFY2(!testRoot().isEmpty(), "run through tests/run-isolated.sh");
    QCOMPARE(QGuiApplication::platformName(), QStringLiteral("offscreen"));
    QVERIFY(qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"));
    QVERIFY(qEnvironmentVariableIsEmpty("DISPLAY"));
    makePrivateDir(QStringLiteral("client-home"));
    makePrivateDir(QStringLiteral("client-xdg"));
    qInfo() << "page DPR under test:" << qApp->devicePixelRatio();
  }

  // --- admission helpers (no compositor) ----------------------------------
  void procStatParsesHostileComm() {
    const auto s = parseProcStat("1234 (a) b (c) d) S 77 1 1 0 -1 4194560 1 0 0 0 0 0 0 0 20 0 1 0 98765 0 0\n");
    QVERIFY(s.has_value());
    QCOMPARE(s->pid, 1234);
    QCOMPARE(s->ppid, 77);
    QCOMPARE(s->startTime, quint64(98765));
    QVERIFY(!parseProcStat("garbage").has_value());
  }

  void admissionRefusesWrongUidAndReusedPid() {
    const qint64 self = getpid();
    const auto weak = PidfdRequirement::AllowWeakerWithoutPidfd;
    PeerCredentials peer{self, qint64(getuid()) + 1, -1};
    QList<RegisteredHost> hosts{{self, startTimeOf(self)}};
    QVERIFY(!decideAdmission(peer, getuid(), hosts, AdmissionPolicy::HostOrDescendant, weak).admitted);
    peer.uid = getuid();
    QVERIFY(decideAdmission(peer, getuid(), hosts, AdmissionPolicy::HostOrDescendant, weak).admitted);
    hosts[0].startTime += 1;  // same pid, another process
    const auto r = decideAdmission(peer, getuid(), hosts, AdmissionPolicy::HostOrDescendant, weak);
    QVERIFY(!r.admitted);
    QVERIFY2(r.why.contains(QLatin1String("reused")), qPrintable(r.why));
  }

  // Item 9: no SO_PEERPIDFD -> refused by default, weaker check only by opt-in.
  void admissionRequiresPidfdUnlessOptedIn() {
    const qint64 self = getpid();
    const QList<RegisteredHost> hosts{{self, startTimeOf(self)}};
    const PeerCredentials noPidfd{self, qint64(getuid()), -1};
    const auto refused = decideAdmission(noPidfd, getuid(), hosts, AdmissionPolicy::HostProcessOnly);
    QVERIFY(!refused.admitted);
    QVERIFY2(refused.why.contains(QLatin1String("SO_PEERPIDFD")), qPrintable(refused.why));
    QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("without SO_PEERPIDFD")));
    const auto weak = decideAdmission(noPidfd, getuid(), hosts, AdmissionPolicy::HostProcessOnly,
                                      PidfdRequirement::AllowWeakerWithoutPidfd);
    QVERIFY(weak.admitted);
    QVERIFY(!weak.pidfdChecked);
    QVERIFY2(weak.why.contains(QLatin1String("weaker")), qPrintable(weak.why));
    // With a real pidfd of the peer: admitted, pidfd-checked, by default.
    const int pidfd = int(syscall(SYS_pidfd_open, pid_t(self), 0));
    QVERIFY2(pidfd >= 0, "pidfd_open");
    const PeerCredentials withPidfd{self, qint64(getuid()), pidfd};
    const auto strong = decideAdmission(withPidfd, getuid(), hosts, AdmissionPolicy::HostProcessOnly);
    close(pidfd);
    QVERIFY2(strong.admitted, qPrintable(strong.why));
    QVERIFY(strong.pidfdChecked);
    // The options default to the strict settings (item 2 + 9).
    const GeckoWaylandCompositor::Options defaults;
    QVERIFY(defaults.policy == AdmissionPolicy::HostProcessOnly);
    QVERIFY(defaults.pidfd == PidfdRequirement::Required);
  }

  // Item 12: the global filter's rule, independent of any disconnect.
  void globalFilterRuleHidesEverythingFromUnadmitted() {
    const char *allowed[] = {"wl_compositor", "wl_subcompositor", "wl_shm", "wl_seat", "wl_output", "xdg_wm_base",
                             "zxdg_decoration_manager_v1", "org_kde_kwin_server_decoration_manager",
                             "wp_viewporter", "wp_fractional_scale_manager_v1"};
    for (const char *name : allowed) {
      QVERIFY2(!GeckoWaylandCompositor::interfaceVisible(false, name, true), name);
      QVERIFY2(GeckoWaylandCompositor::interfaceVisible(true, name, true), name);
    }
    for (const char *name : {"wl_data_device_manager", "qt_windowmanager", "zwp_text_input_manager_v2", "wl_drm", ""}) {
      QVERIFY2(!GeckoWaylandCompositor::interfaceVisible(false, name, true), name);
      QVERIFY2(!GeckoWaylandCompositor::interfaceVisible(true, name, true), name);
    }
    QVERIFY(!GeckoWaylandCompositor::interfaceVisible(true, "wp_fractional_scale_manager_v1", false));
    QVERIFY(!GeckoWaylandCompositor::interfaceVisible(true, nullptr, true));
  }

  // --- endpoint -------------------------------------------------------------
  void wrongModeDirectoryRefused() {
    GeckoWaylandCompositor c;
    GeckoWaylandCompositor::Options o;
    QString why;
    o.runtimeDirectory = makePrivateDir(uniqueName("open"), 0755);
    QVERIFY(!c.start(o, &why));
    QVERIFY2(why.contains(QLatin1String("mode")), qPrintable(why));
    QVERIFY(dirEntries(o.runtimeDirectory).isEmpty());
    o.runtimeDirectory = QStringLiteral("/tmp");  // root-owned, 1777
    QVERIFY(!c.start(o, &why));
    QVERIFY2(why.contains(QLatin1String("owned")), qPrintable(why));
    const QString target = makePrivateDir(uniqueName("real"));
    const QString link = testRoot() + QLatin1Char('/') + uniqueName("link");
    QVERIFY(QFile::link(target, link));
    o.runtimeDirectory = link;
    QVERIFY(!c.start(o, &why));
    QVERIFY2(why.contains(QLatin1String("symlink")), qPrintable(why));
    QVERIFY(dirEntries(target).isEmpty());
    QVERIFY(!c.isRunning());
  }

  // Item 12: every refused start() leaves the directory as it was.
  void failedStartLeavesNoFiles() {
    GeckoWaylandCompositor c;
    GeckoWaylandCompositor::Options o;
    QString why;
    o.runtimeDirectory = makePrivateDir(uniqueName("nofiles"));
    for (const QString &name : {QStringLiteral("../escape"), QStringLiteral("x.lock"), QStringLiteral(""),
                                QStringLiteral("a/b"), QString(40, QLatin1Char('n'))}) {
      o.socketName = name;
      QVERIFY2(!c.start(o, &why), qPrintable(name));
      QVERIFY2(dirEntries(o.runtimeDirectory).isEmpty(), qPrintable(name));
    }
    // A path longer than sun_path.
    QString deep = o.runtimeDirectory;
    while (QFile::encodeName(deep).size() < 110) deep += QStringLiteral("/dddddddddd");
    QVERIFY(QDir().mkpath(deep));
    chmod(QFile::encodeName(deep).constData(), 0700);
    o.runtimeDirectory = deep;
    o.socketName = QStringLiteral("w");
    QVERIFY(!c.start(o, &why));
    QVERIFY2(why.contains(QLatin1String("limit")), qPrintable(why));
    QVERIFY(dirEntries(deep).isEmpty());
    QVERIFY(!c.isRunning());
  }

  void startLeavesSessionEnvironmentAlone() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    QVERIFY(qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"));
    struct stat st {};
    QCOMPARE(lstat(QFile::encodeName(s.compositor->socketPath()).constData(), &st), 0);
    QVERIFY(S_ISSOCK(st.st_mode));
    QVERIFY(QFile::exists(s.compositor->socketPath() + QStringLiteral(".lock")));
    finish(s);
  }

  // Item 10: a leftover endpoint is reclaimed only when provably stale.
  void staleEndpointReclaimedOnlyWhenUnlocked() {
    const QString dir = makePrivateDir(uniqueName("stale"));
    const QString path = dir + QStringLiteral("/w");
    const QByteArray native = QFile::encodeName(path);
    auto leaveSocket = [&] {  // a socket inode whose listener is gone
      const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
      sockaddr_un addr{};
      addr.sun_family = AF_UNIX;
      std::memcpy(addr.sun_path, native.constData(), size_t(native.size()));
      const bool ok = fd >= 0 && ::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) == 0;
      if (fd >= 0) close(fd);
      return ok;
    };
    auto leaveLock = [&] {
      const int fd = open((native + ".lock").constData(), O_CREAT | O_RDWR | O_CLOEXEC, 0660);
      if (fd >= 0) close(fd);
      return fd >= 0;
    };
    GeckoWaylandCompositor::Options o;
    o.runtimeDirectory = dir;
    o.socketName = QStringLiteral("w");
    QString why;

    // 1. A benign leftover pair, lock not held: reclaimed, then listening.
    QVERIFY(leaveSocket());
    QVERIFY(leaveLock());
    {
      GeckoWaylandCompositor c;
      QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("reclaimed the stale endpoint")));
      QVERIFY2(c.start(o, &why), qPrintable(why));
      QCOMPARE(c.counters().value(QStringLiteral("staleEndpointsReclaimed")).toInt(), 1);
      c.shutdown();
      QVERIFY(dirEntries(dir).isEmpty());
    }
    // 2. The lock is held (as a live compositor holds it): fail closed,
    //    both files untouched.
    QVERIFY(leaveSocket());
    QVERIFY(leaveLock());
    {
      const int holder = open((native + ".lock").constData(), O_RDWR | O_CLOEXEC);
      QVERIFY(holder >= 0);
      QCOMPARE(flock(holder, LOCK_EX | LOCK_NB), 0);
      GeckoWaylandCompositor c;
      QVERIFY(!c.start(o, &why));
      QVERIFY2(why.contains(QLatin1String("held")), qPrintable(why));
      QCOMPARE(dirEntries(dir), QStringList({QStringLiteral("w"), QStringLiteral("w.lock")}));
      close(holder);  // released: now provably stale
      QVERIFY2(c.start(o, &why), qPrintable(why));
      c.shutdown();
      QVERIFY(dirEntries(dir).isEmpty());
    }
    // 3. A socket without a lock file cannot be proven stale.
    QVERIFY(leaveSocket());
    {
      GeckoWaylandCompositor c;
      QVERIFY(!c.start(o, &why));
      QVERIFY2(why.contains(QLatin1String("without a lock")), qPrintable(why));
      QCOMPARE(dirEntries(dir), QStringList({QStringLiteral("w")}));
    }
    QVERIFY(QFile::remove(path));
    // 4. A lock that is a symlink (or not a plain file) is not ours.
    const QString elsewhere = makePrivateDir(uniqueName("elsewhere")) + QStringLiteral("/file");
    {
      QFile f(elsewhere);
      QVERIFY(f.open(QIODevice::WriteOnly));
    }
    QVERIFY(QFile::link(elsewhere, path + QStringLiteral(".lock")));
    {
      GeckoWaylandCompositor c;
      QVERIFY(!c.start(o, &why));
      QVERIFY2(why.contains(QLatin1String("not our plain lock")), qPrintable(why));
      QVERIFY(QFile::exists(elsewhere));
      QCOMPARE(dirEntries(dir), QStringList({QStringLiteral("w.lock")}));
    }
    QVERIFY(QFile::remove(path + QStringLiteral(".lock")));
  }

  // --- happy path -----------------------------------------------------------
  void admittedClientMapsAndTagIsRecognised() {
    Session s;
    QVERIFY(mapClient(s));
    QVERIFY(s.page->hasSurface());
    QCOMPARE(available_.size(), 1);
    QCOMPARE(available_.first().first, quint64(1));
    QCOMPARE(available_.first().second, QStringLiteral("win-1"));
    const QJsonObject counters = s.compositor->counters();
    QCOMPARE(counters.value(QStringLiteral("admitted")).toInt(), 1);
    QCOMPARE(counters.value(QStringLiteral("refused")).toInt(), 0);
    QString why;
    QCOMPARE(s.compositor->page(1, QStringLiteral("win-1"), &why), s.page);
    qInfo().noquote() << "hidden globals:" << s.compositor->hiddenGlobals().join(QLatin1Char(' '));
    QVERIFY(s.compositor->hiddenGlobals().contains(QStringLiteral("wl_data_device_manager")));
    QVERIFY(!s.compositor->hiddenGlobals().contains(QStringLiteral("xdg_wm_base")));
    qInfo().noquote() << "page:" << QJsonDocument(s.page->inspect()).toJson(QJsonDocument::Compact);
    finish(s);
  }

  void configureSizeAndScaleHonoured() {
    Session s;
    QVERIFY(mapClient(s));
    QCOMPARE(s.page->lastConfigureSize(), QSize(400, 300));
    const qreal dpr = s.page->devicePixelRatio();
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "resize" && !e.value("child").toBool() && e.value("w").toInt() == 400 &&
             e.value("h").toInt() == 300;
    }));
    QVERIFY(waitEvent(s.client.out, [dpr](const QJsonObject &e) {
      return e.value("ev").toString() == "paint" && !e.value("child").toBool() && e.value("w").toInt() == 400 &&
             qFuzzyCompare(e.value("dpr").toDouble(), dpr);
    }));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "state" && e.value("maximized").toBool() && !e.value("fullscreen").toBool();
    }));
    // The client renders at the page's scale (not an upscaled 1x buffer):
    // buffer = logical x DPR, viewport destination = logical size.
    const QSize device = (QSizeF(400, 300) * dpr).toSize();
    QVERIFY(QTest::qWaitFor([&] { return s.page->rootSurface()->bufferSize() == device; }, 5000));
    QCOMPARE(s.page->rootSurface()->destinationSize(), QSize(400, 300));
    QVERIFY(waitQuadrants(s, QSize(400, 300)));
    const QImage f = s.page->presentedFrame();
    const int edge = device.width() / 2;  // red | green boundary, device pixels
    QCOMPARE(f.pixelColor(edge - 1, 1), QColor(255, 0, 0));
    QCOMPARE(f.pixelColor(edge, 1), QColor(0, 255, 0));
    const QJsonObject page = s.page->inspect();
    qInfo() << "buffer" << s.page->rootSurface()->bufferSize() << "destination"
            << s.page->rootSurface()->destinationSize() << "bufferScale" << s.page->rootSurface()->bufferScale();
    qInfo() << "dpr" << dpr << "outputScale" << page.value("outputScale").toInt() << "scale120"
            << page.value("scale120").toInt() << "client dpr" << lastEvent(s.client.out, ev("paint")).value("dpr").toDouble();
    finish(s);
  }

  void integerBufferScalePath() {
    // GTK 3 itself only knows integer scales (wl_output.scale +
    // wl_surface.set_buffer_scale); hide the fractional protocol so the Qt
    // client takes that path too.
    offerFractionalScale_ = false;
    Session s;
    const bool mapped = mapClient(s);
    offerFractionalScale_ = true;
    QVERIFY(mapped);
    const qreal dpr = s.page->devicePixelRatio();
    const int integer = qCeil(dpr - 0.001);
    QVERIFY(QTest::qWaitFor([&] { return s.page->rootSurface()->bufferScale() == integer; }, 5000));
    QVERIFY(QTest::qWaitFor([&] { return s.page->rootSurface()->bufferSize() == QSize(400, 300) * integer; }, 5000));
    QCOMPARE(s.page->rootSurface()->destinationSize(), QSize(400, 300));
    QVERIFY2(waitQuadrants(s, QSize(400, 300)), "integer-scale buffer not presented at the page's scale");
    qInfo() << "integer path: dpr" << dpr << "buffer" << s.page->rootSurface()->bufferSize() << "bufferScale"
            << s.page->rootSurface()->bufferScale() << "client dpr"
            << lastEvent(s.client.out, ev("paint")).value("dpr").toDouble();
    finish(s);
  }

  void presentedPixelsMatchQuadrants() {
    Session s;
    QVERIFY(mapClient(s));
    QVERIFY2(waitQuadrants(s, QSize(400, 300)), "presented frame does not show the four quadrants");
    const QImage f = s.page->presentedFrame();
    QCOMPARE(f.size(), (QSizeF(400, 300) * s.page->devicePixelRatio()).toSize());
    // Item 1: frames are composed from copies taken at commit time; render()
    // never touched a client buffer.
    QVERIFY(s.page->shmCopies() > 0);
    QCOMPARE(s.page->bufferAccessesDuringRender(), 0);
    // What was flushed to the platform window, not only our own copy.
    const QPixmap grabbed = s.page->screen()->grabWindow(s.page->winId(), 0, 0, 400, 300);
    if (!grabbed.isNull()) {
      const QImage g = grabbed.toImage();
      qInfo() << "grabWindow" << g.size() << "dpr" << g.devicePixelRatio() << "frame" << f.size();
      // The offscreen platform returns the backing store's native pixels
      // for a rect of the window's logical size (under QT_SCALE_FACTOR only
      // the top-left part of the device-pixel store): compare those raw
      // pixels with the composited frame, pixel for pixel.
      QVERIFY(g.width() <= f.width() && g.height() <= f.height());
      int mismatches = 0;
      for (int y = 0; y < g.height(); ++y)
        for (int x = 0; x < g.width(); ++x)
          if (g.pixel(x, y) != f.pixel(x, y)) ++mismatches;
      QCOMPARE(mismatches, 0);
    } else {
      qInfo() << "grabWindow unavailable on this platform";
    }
    finish(s);
  }

  void onlyCommittedDamageIsCopied_data() {
    QTest::addColumn<QString>("command");
    QTest::addColumn<int>("bufferScale");
    QTest::newRow("buffer-damage") << QStringLiteral("damage") << 1;
    QTest::newRow("surface-damage") << QStringLiteral("damage-surface") << 1;
    QTest::newRow("buffer-damage-scale2") << QStringLiteral("damage") << 2;
    QTest::newRow("surface-damage-scale2") << QStringLiteral("damage-surface") << 2;
  }

  void gtk3FirstFrameResizeAndKeyboard() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString tag = newTag("gtk");
    s.client = spawnProcess(QStringLiteral(DNG_WL_GTK_CLIENT), s.compositor->socketPath(),
                           {QStringLiteral("--title"), QStringLiteral("DNG-HOST ") + tag});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QVERIFY2(showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("gtk-win")}, &why), qPrintable(why));
    go(s.client);
    QVERIFY(QTest::qWaitFor([&] { return s.page->hasSurface(); }, 5000));
    // Asked before the first frame: refused (pending) unless the client
    // already acked a page configure; it completes when the gate opens.
    const bool early = s.page->focusEmbedded();
    QCOMPARE(early, s.page->isPresentable());
    QVERIFY(QTest::qWaitFor([&] { return s.page->ownsKeyboardFocus(); }, 5000));
    if (!waitQuadrants(s, QSize(400,300))) {
      qWarning() << s.page->inspect();
      s.page->presentedFrame().save(testRoot() + QStringLiteral("/gtk-first-frame.png"));
      QFAIL(qPrintable(s.client.out + QStringLiteral(".log")));
    }
    const auto events = readEvents(s.client.out);
    qInfo() << "gtk events after early focusEmbedded:" << events;
    const auto first = std::find_if(events.begin(), events.end(), ev("paint"));
    QVERIFY(first != events.end());
    QCOMPARE(first->value("w").toInt(), 400);
    QCOMPARE(first->value("h").toInt(), 300);
    s.top->resize(320,240); s.container->resize(320,240);
    QVERIFY(waitQuadrants(s, QSize(320,240)));
    QVERIFY(s.page->focusEmbedded());
    QTest::keyClick(s.page, Qt::Key_A);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && e.value("target").toString() == "area" && e.value("in").toBool();
    }));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "key" && e.value("key").toInt() == 'a' && e.value("type").toString() == "release";
    }));
    QCOMPARE(s.page->bufferAccessesDuringRender(), 0);
    finish(s);
  }

  // The Gecko host binds its own wl_seat and creates a second wl_keyboard and
  // wl_pointer next to GDK's (widget/gtk/nsWaylandDisplay.cpp). Every input
  // resource of the focused client must get the events, GDK's above all: it
  // turns wl_keyboard.enter into the GtkWindow focus-in that activates the
  // Gecko window, and its key events are the ones Gecko handles.
  void gtkWithGeckoSeatGetsKeysPointerAndActivation() {
    Session s;
    QVERIFY(mapGtk(s, {QStringLiteral("--gecko-seat")}));
    QVERIFY(waitEvent(s.client.out, ev("gecko-seat-caps")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("gecko-kbd-enter")));
    QVERIFY2(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "active" && e.value("active").toBool();
    }), "GtkWindow never became active: GDK's wl_keyboard got no enter");
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && e.value("target").toString() == "window" && e.value("in").toBool();
    }));
    QTest::keyClick(s.page, Qt::Key_A);
    QVERIFY2(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "key" && e.value("key").toInt() == 'a' && e.value("type").toString() == "press";
    }), "GDK's wl_keyboard got no key");
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "gecko-kbd-key" && e.value("state").toInt() == 1;
    }));
    QTest::mouseMove(s.page, QPoint(300, 75));
    QTest::mousePress(s.page, Qt::LeftButton, {}, QPoint(300, 75));
    QTest::mouseRelease(s.page, Qt::LeftButton, {}, QPoint(300, 75));
    QVERIFY2(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "button" && e.value("type").toString() == "press" &&
             qAbs(e.value("x").toDouble() - 300) < 1 && qAbs(e.value("y").toDouble() - 75) < 1;
    }), "GDK's wl_pointer got no button");
    QVERIFY(waitEvent(s.client.out, ev("gecko-ptr-button")));
    s.page->focusQt(s.top.get());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "active" && !e.value("active").toBool();
    }));
    QVERIFY(waitEvent(s.client.out, ev("gecko-kbd-leave")));
    finish(s);
  }

  // The X11 path once showed the host at its own 1280x800 for ~144 ms. Here
  // the GTK stand-in starts with that default size (and, in one row, gets
  // its "DNG-HOST" title only after it was shown): from the first presented
  // frame with content on, every frame must be exactly the page area, edge
  // to edge, with the window geometry of the page size. Then it follows a
  // resize down and back up.
  void gtkEveryFrameHasThePageSize_data() {
    QTest::addColumn<bool>("lateTitle");
    QTest::newRow("title-before-show") << false;
    QTest::newRow("title-after-show") << true;
  }
  void gtkEveryFrameHasThePageSize() {
    QFETCH(bool, lateTitle);
    Session s;
    const QSize area(400, 300);
    auto bad = std::make_shared<QStringList>();
    auto frames = std::make_shared<int>(0);
    auto auditing = std::make_shared<bool>(true);
    QStringList extra;
    if (lateTitle) extra << QStringLiteral("--late-title");
    QVERIFY(mapGtk(s, extra, area, {}, [&](Session &session) {
      GeckoWaylandPageWindow *page = session.page;
      connect(page, &GeckoWaylandPageWindow::framePresented, page, [page, area, bad, frames, auditing](const QImage &f) {
        if (!*auditing || !showsContent(f, area)) return;
        ++*frames;
        QString why;
        if (page->size() != area) bad->append(QStringLiteral("page size changed"));
        if (!gtkEdgesExact(f, area, &why)) bad->append(QStringLiteral("frame %1: %2").arg(*frames).arg(why));
        const QString geometry = page->inspect().value(QStringLiteral("windowGeometry")).toString();
        if (geometry != QStringLiteral("0,0 400x300")) bad->append(QStringLiteral("frame %1: geometry %2").arg(*frames).arg(geometry));
      });
    }));
    QTest::qWait(300);  // a few more frames (late title, activation, ...)
    *auditing = false;
    qInfo() << "content frames audited:" << *frames << "violations:" << *bad;
    QVERIFY(*frames >= 1);
    QVERIFY2(bad->isEmpty(), qPrintable(bad->join(QLatin1String("; "))));
    // Client side: bound before it was shown, GTK never painted at another
    // size. Titled late, it painted its 1280x800 default before the binding
    // (what the page must never present, checked above); after the title,
    // only the page size.
    bool titled = !lateTitle;
    int unboundPaints = 0;
    for (const QJsonObject &e : readEvents(s.client.out)) {
      if (e.value("ev").toString() == "title") titled = true;
      if (e.value("ev").toString() != "paint") continue;
      if (!titled) {
        ++unboundPaints;
        continue;
      }
      QVERIFY2(e.value("w").toInt() == 400 && e.value("h").toInt() == 300,
               qPrintable(QJsonDocument(e).toJson(QJsonDocument::Compact)));
    }
    qInfo() << "paints before the binding title:" << unboundPaints << "hidden unacked frames:"
            << s.page->inspect().value(QStringLiteral("unackedFramesHidden")).toInt();
    QCOMPARE(s.page->lastConfigureSize(), area);
    for (const QSize next : {QSize(200, 150), QSize(640, 420)}) {
      s.top->resize(next);
      s.container->resize(next);
      QVERIFY(QTest::qWaitFor([&] {
        QString why;
        const QImage f = s.page->presentedFrame();
        return s.page->lastConfigureSize() == next && gtkEdgesExact(f, next, &why);
      }, 5000));
      QVERIFY(waitEvent(s.client.out, [next](const QJsonObject &e) {
        return e.value("ev").toString() == "paint" && e.value("w").toInt() == next.width() &&
               e.value("h").toInt() == next.height();
      }));
    }
    QCOMPARE(s.page->bufferAccessesDuringRender(), 0);
    finish(s);
  }

  // GTK3 (and Gecko, nsWindow::IsAlwaysUndecoratedWindow / ShouldUseCSD)
  // draw a client-side title bar and shadow unless
  // gdk_wayland_display_prefers_ssd(): org_kde_kwin_server_decoration_manager
  // in Server mode. The maximized state alone removes the shadow, not the
  // title bar (the first real Gecko run showed it inside the page). With
  // the manager no decoration pixel is ever presented; without it (row
  // "no-server-decoration", the mechanism) the title bar is there.
  void gtkNoDecorationPresented_data() {
    QTest::addColumn<bool>("serverDecoration");
    QTest::addColumn<bool>("gtkCsd0");
    QTest::newRow("server-decoration") << true << false;
    QTest::newRow("no-server-decoration") << false << false;
    // GTK_CSD=0 (set by the Phase 2b launcher) does not help on Wayland.
    QTest::newRow("no-server-decoration-GTK_CSD=0") << false << true;
  }
  void gtkNoDecorationPresented() {
    QFETCH(bool, serverDecoration);
    QFETCH(bool, gtkCsd0);
    Session s;
    const QSize area(400, 300);
    QStringList extra{QStringLiteral("--no-titlebar-icons")};
    if (gtkCsd0) extra << QStringLiteral("--gtk-csd-0");
    // --no-titlebar-icons: GTK loads the close-button icon through glycin,
    // whose bwrap loader cannot run inside this suite's isolation (GTK
    // aborts); without buttons the title bar is still a title bar.
    QVERIFY(mapGtk(s, extra, area, [serverDecoration](GeckoWaylandCompositor::Options &o) {
      o.offerServerDecoration = serverDecoration;
    }, {}, serverDecoration));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "state" && e.value("maximized").toBool();
    }));
    QTest::qWait(200);
    QString why;
    const QImage frame = s.page->presentedFrame();
    const bool exact = gtkEdgesExact(frame, area, &why);
    qInfo() << "server decoration" << serverDecoration << "edges exact" << exact << why
            << "geometry" << s.page->inspect().value(QStringLiteral("windowGeometry")).toString();
    if (serverDecoration) {
      QVERIFY2(exact, qPrintable(why));
      QVERIFY(waitQuadrants(s, area));
    } else {
      // A client-side title bar across the top of the page: not content red.
      frame.save(testRoot() + QStringLiteral("/gtk-csd-titlebar.png"));
      QVERIFY(!exact);
      QVERIFY(pixelAt(frame, {area.width() * 0.25, 5}) != QColor(255, 0, 0));
    }
    finish(s);
  }

  // GTK3 knows integer scales only: buffer_scale = ceil(page DPR). At DPR 1
  // and 2 the page shows the client's pixels 1:1 (no colour but the four
  // quadrants); at 1.5 the 2x buffer is downsampled, and the only pixels
  // that are not a quadrant colour lie on the quadrant boundaries.
  void gtkScaleCrispOrDownsampled() {
    Session s;
    const QSize area(400, 300);
    QVERIFY(mapGtk(s, {}, area));
    const qreal dpr = s.page->devicePixelRatio();
    const int want = qCeil(dpr - 0.001);
    QVERIFY(waitEvent(s.client.out, [want](const QJsonObject &e) {
      return e.value("ev").toString() == "paint" && e.value("scale").toInt() == want;
    }));
    QVERIFY(presentAgain(s.page));
    QVERIFY(QTest::qWaitFor([&] { QString w; return gtkEdgesExact(s.page->presentedFrame(), area, &w); }, 3000));
    const QImage f = s.page->presentedFrame();
    const QList<QColor> quadrants{QColor(255, 0, 0), QColor(0, 255, 0), QColor(0, 0, 255), QColor(255, 255, 0)};
    int off = 0, offBoundary = 0;
    const qreal midX = f.width() / 2.0, midY = f.height() / 2.0;
    for (int y = 0; y < f.height(); ++y)
      for (int x = 0; x < f.width(); ++x) {
        const QRgb px = f.pixel(x, y);
        bool known = false;
        for (const QColor &c : quadrants) known = known || px == c.rgba();
        if (known) continue;
        ++off;
        if (qAbs(x + 0.5 - midX) > 2 && qAbs(y + 0.5 - midY) > 2) ++offBoundary;
      }
    qInfo() << "page DPR" << dpr << "client buffer scale" << want << "frame" << f.size() << "blended pixels" << off
            << "away from the quadrant boundaries" << offBoundary;
    if (qFuzzyCompare(dpr, qreal(want))) QCOMPARE(off, 0);
    QCOMPARE(offBoundary, 0);
    finish(s);
  }

  // Pointer motion, buttons and the wheel reach GDK at page coordinates; a
  // client cursor (wl_pointer.set_cursor with a cursor surface) is accepted
  // and never drawn into the page.
  void gtkPointerWheelAndCursor() {
    Session s;
    const QSize area(400, 300);
    QVERIFY(mapGtk(s, {QStringLiteral("--cursor")}, area));
    // wl_pointer.enter (GDK: enter-notify, no motion; GTK then sets its
    // cursor). Observed: GDK 3.24.52 emitted no motion-notify for motion that
    // arrived in the same dispatch as the enter (the trace shows enter,
    // set_cursor, motion, motion delivered); real pointers do not move twice
    // within a microsecond, so the motion here follows a short pause.
    QTest::mouseMove(s.page, QPoint(90, 70));
    QTest::qWait(100);
    QTest::mouseMove(s.page, QPoint(100, 80));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "motion" && qAbs(e.value("x").toDouble() - 100) < 1 &&
             qAbs(e.value("y").toDouble() - 80) < 1;
    }));
    QTest::mouseMove(s.page, QPoint(300, 200));
    QTest::mousePress(s.page, Qt::LeftButton, {}, QPoint(300, 200));
    QTest::mouseRelease(s.page, Qt::LeftButton, {}, QPoint(300, 200));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "button" && e.value("type").toString() == "press" && e.value("button").toInt() == 1 &&
             qAbs(e.value("x").toDouble() - 300) < 1 && qAbs(e.value("y").toDouble() - 200) < 1;
    }));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "button" && e.value("type").toString() == "release";
    }));
    QWheelEvent wheel(QPointF(300, 200), s.page->mapToGlobal(QPointF(300, 200)), QPoint(), QPoint(0, -120),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(s.page, &wheel);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "scroll" && e.value("dy").toDouble() > 0;
    }));
    qInfo() << "gtk scroll" << lastEvent(s.client.out, ev("scroll"));
    QVERIFY(presentAgain(s.page));
    QString why;
    QVERIFY2(gtkEdgesExact(s.page->presentedFrame(), area, &why), qPrintable(why));
    QCOMPARE(pixelAt(s.page->presentedFrame(), {300, 200}), QColor(255, 255, 0));  // no cursor drawn
    QCOMPARE(s.client.process->state(), QProcess::Running);
    finish(s);
  }

  // Frame callbacks drive GTK's frame clock: an animating client stops
  // painting while its page is hidden and resumes when shown.
  void gtkHiddenPageThrottlesFrames() {
    Session s;
    QVERIFY(mapGtk(s, {QStringLiteral("--animate")}));
    const int start = countEvents(s.client.out, ev("paint"));
    QVERIFY(QTest::qWaitFor([&] { return countEvents(s.client.out, ev("paint")) >= start + 5; }, 3000));
    s.container->hide();
    QVERIFY(QTest::qWaitFor([&] { return !s.page->isExposed(); }, 2000));
    QTest::qWait(100);
    const int hidden = countEvents(s.client.out, ev("paint"));
    QTest::qWait(700);
    const int whileHidden = countEvents(s.client.out, ev("paint")) - hidden;
    qInfo() << "gtk paints in 700 ms while hidden:" << whileHidden;
    QVERIFY2(whileHidden <= 1, qPrintable(QString::number(whileHidden)));
    s.container->show();
    QVERIFY(QTest::qWaitFor([&] { return countEvents(s.client.out, ev("paint")) >= hidden + whileHidden + 5; }, 3000));
    finish(s);
  }

  // A copy (GTK creates a wl_data_source and sets the selection) keeps the
  // client connected: the endpoint is inert, it never disconnects the host.
  void gtkCopyKeepsClientConnected() {
    Session s;
    QVERIFY(mapGtk(s, {QStringLiteral("--clipboard-on-key"), QStringLiteral("--gecko-seat")}));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "active" && e.value("active").toBool();
    }));
    QTest::keyClick(s.page, Qt::Key_C);
    QVERIFY(waitEvent(s.client.out, ev("clipboard")));
    QTest::keyClick(s.page, Qt::Key_A);  // still connected and served after the copy
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "key" && e.value("key").toInt() == 'a' && e.value("type").toString() == "release";
    }));
    QCOMPARE(s.client.process->state(), QProcess::Running);
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clientsGone")).toInt(), 0);
    QVERIFY(s.page->hasSurface());
    finish(s);
  }

  // The host closes its window (a quit): the page loses the surface, the
  // client exits normally; the compositor then shuts down without leftovers.
  void gtkClosesCleanly() {
    Session s;
    QVERIFY(mapGtk(s, {QStringLiteral("--quit-on-key")}));
    QSignalSpy lost(s.page, &GeckoWaylandPageWindow::surfaceLost);
    QVERIFY(s.page->focusEmbedded());
    QTest::keyClick(s.page, Qt::Key_Q);
    // Polling, not QProcess::waitForFinished(): GDK makes a round trip to
    // this compositor while it unmaps, which a blocked event loop never serves.
    QVERIFY(QTest::qWaitFor([&] { return s.client.process->state() == QProcess::NotRunning; }, 5000));
    QCOMPARE(s.client.process->exitStatus(), QProcess::NormalExit);
    QCOMPARE(s.client.process->exitCode(), 0);
    QVERIFY(lost.wait(3000) || !lost.isEmpty());
    QVERIFY(!s.page->hasSurface());
    QVERIFY(!s.page->ownsKeyboardFocus());
    QVERIFY(waitEvent(s.client.out, ev("exit")));
    const QString socket = s.compositor->socketPath();
    s.compositor->shutdown();
    QVERIFY(!QFile::exists(socket));
    QVERIFY(!QFile::exists(socket + QStringLiteral(".lock")));
    finish(s);
  }

  // The data-device endpoint GTK3 needs: inert (no offer, no fd, no byte
  // ever moves), never a reason to disconnect a client that copies or
  // drags, and bounded per client.
  // The seat's keymap is the one the client interprets keys with: the same
  // physical key (evdev KEY_Y, xkb keycode 29) is 'y' with a US layout and
  // 'z' with a German one; the German key right of 0 (xkb 21) is a dead key
  // the client composes itself (GDK reports dead_acute).
  // The seat's keymap is the one the client interprets keys with. Entries:
  // xkb keycode (prefix S: with Shift held) -> the keysym GDK reports.
  //  us: KEY_Y 'y', KEY_EQUAL '='; de: KEY_Y 'z', KEY_EQUAL dead_acute (a
  //  dead key the client composes); tr (Turkish Q): ı ş ğ i ö ç ü and
  //  Shift+i = İ.
  void seatKeymapLayoutReachesClient_data() {
    QTest::addColumn<QString>("layout");
    QTest::addColumn<QString>("keys");
    QTest::newRow("us") << QStringLiteral("us") << QStringLiteral("29:0x79 21:0x3d");
    QTest::newRow("de") << QStringLiteral("de") << QStringLiteral("29:0x7a 21:0xfe51");
    QTest::newRow("tr") << QStringLiteral("tr")
                        << QStringLiteral("31:0x2b9 47:0x1ba 34:0x2bb 48:0x69 59:0xf6 60:0xe7 35:0xfc S48:0x2a9");
  }
  void seatKeymapLayoutReachesClient() {
    QFETCH(QString, layout);
    QFETCH(QString, keys);
    Session s;
    QVERIFY(mapGtk(s, {QStringLiteral("--gecko-seat")}, QSize(400, 300), [layout](GeckoWaylandCompositor::Options &o) {
      o.keymap.layout = layout;
    }));
    QCOMPARE(s.compositor->seatKeyboard()->keymapLayout().isEmpty(), false);
    qInfo() << "seat keymap layout" << s.compositor->seatKeyboard()->keymapLayout();
    QCOMPARE(s.compositor->counters().value(QStringLiteral("sessionKeyboard")).toBool(), false);  // configured
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "active" && e.value("active").toBool();
    }));
    for (const QString &entry : keys.split(QLatin1Char(' '))) {
      const bool shift = entry.startsWith(QLatin1Char('S'));
      const quint32 code = entry.mid(shift ? 1 : 0).section(QLatin1Char(':'), 0, 0).toUInt();
      const int want = entry.section(QLatin1Char(':'), 1, 1).toInt(nullptr, 16);
      const int before = countEvents(s.client.out, [code](const QJsonObject &e) {
        return e.value("ev").toString() == "key" && e.value("code").toInt() == int(code) && e.value("type").toString() == "release";
      });
      const Qt::KeyboardModifiers mods = shift ? Qt::ShiftModifier : Qt::NoModifier;
      if (shift) nativeKey(s.page, QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier, 50);
      nativeKey(s.page, QEvent::KeyPress, Qt::Key_unknown, mods, code);
      nativeKey(s.page, QEvent::KeyRelease, Qt::Key_unknown, mods, code);
      if (shift) nativeKey(s.page, QEvent::KeyRelease, Qt::Key_Shift, Qt::NoModifier, 50);
      QVERIFY2(QTest::qWaitFor([&] {
        return countEvents(s.client.out, [code](const QJsonObject &e) {
                 return e.value("ev").toString() == "key" && e.value("code").toInt() == int(code) &&
                        e.value("type").toString() == "release";
               }) > before;
      }, 5000), qPrintable(entry));
      const int got = lastEvent(s.client.out, [code](const QJsonObject &e) {
        return e.value("ev").toString() == "key" && e.value("code").toInt() == int(code) && e.value("type").toString() == "press";
      }).value("key").toInt();
      QVERIFY2(got == want, qPrintable(QStringLiteral("%1: keysym 0x%2, want 0x%3").arg(entry).arg(got, 0, 16).arg(want, 0, 16)));
    }
    // The Gecko host's own keyboard gets the same evdev codes.
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "gecko-kbd-key";
    }));
    finish(s);
  }

  // Item 5: a keymap change (as from the session) reaches every bound
  // keyboard; the focused client re-enters and types with the new layout.
  void keymapChangeReachesBoundClients() {
    Session s;
    QVERIFY(mapGtk(s, {QStringLiteral("--gecko-seat")}, QSize(400, 300), [](GeckoWaylandCompositor::Options &o) {
      o.keymap.layout = QStringLiteral("us");
    }));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "active" && e.value("active").toBool();
    }));
    const int keymapsBefore = countEvents(s.client.out, ev("gecko-kbd-keymap"));
    // A Turkish keymap text, as a session compositor would send it.
    xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    const xkb_rule_names names{nullptr, nullptr, "tr", nullptr, nullptr};
    xkb_keymap *keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    QVERIFY(keymap);
    char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    const QByteArray turkish(text);
    std::free(text);
    xkb_keymap_unref(keymap);
    xkb_context_unref(context);
    QString why;
    QVERIFY2(s.compositor->seatKeyboard()->setKeymapText(turkish, &why), qPrintable(why));
    s.compositor->scheduleFlush();
    QVERIFY(QTest::qWaitFor([&] { return countEvents(s.client.out, ev("gecko-kbd-keymap")) > keymapsBefore; }, 5000));
    QCOMPARE(s.compositor->seatKeyboard()->keymapLayout(), QStringLiteral("Turkish"));
    QVERIFY(!s.compositor->seatKeyboard()->setKeymapText("not a keymap", &why));  // refused, kept
    QCOMPARE(s.compositor->seatKeyboard()->keymapLayout(), QStringLiteral("Turkish"));
    nativeKey(s.page, QEvent::KeyPress, Qt::Key_unknown, Qt::NoModifier, 31);
    nativeKey(s.page, QEvent::KeyRelease, Qt::Key_unknown, Qt::NoModifier, 31);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "key" && e.value("code").toInt() == 31 && e.value("type").toString() == "press" &&
             e.value("key").toInt() == 0x2b9;  // ı
    }));
    finish(s);
  }

  // Drag and drop inside one page client (ClipboardBroker).
  void dragInsideThePageDeliversTheData() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    QTest::mouseMove(s.page, QPoint(100, 100));
    QTest::mousePress(s.page, Qt::LeftButton, {}, QPoint(100, 100));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("drag-text Sürükle"), &ok)); QVERIFY(ok);
    QTRY_COMPARE_WITH_TIMEOUT(s.compositor->counters().value(QStringLiteral("clipboardDragsStarted")).toInt(), 1, 3000);
    QTest::mouseMove(s.page, QPoint(200, 150));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "dnd-enter" && e.value("x").toInt() == 200 && e.value("y").toInt() == 150;
    }));
    QTest::mouseMove(s.page, QPoint(210, 160));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "dnd-motion" && e.value("x").toInt() == 210;
    }));
    QTest::mouseRelease(s.page, Qt::LeftButton, {}, QPoint(210, 160));
    QVERIFY(waitEvent(s.client.out, ev("dnd-drop")));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "dnd-received" && e.value("text").toString() == QStringLiteral("Sürükle");
    }));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clipboardDrops")).toInt(), 1);
    QCOMPARE(countEvents(s.client.out, ev("source-cancelled")), 0);
    finish(s);
  }

  void dragWithoutAHeldButtonIsCancelled() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("drag-text x"), &ok)); QVERIFY(ok);
    QVERIFY(waitEvent(s.client.out, ev("source-cancelled")));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clipboardDragsStarted")).toInt(), 0);
    QTest::mouseMove(s.page, QPoint(200, 150));
    QTest::qWait(200);
    QCOMPARE(countEvents(s.client.out, ev("dnd-enter")), 0);
    finish(s);
  }

  // The user goes elsewhere mid-drag: the drag ends (source cancelled) and
  // the later release drops nothing.
  void dragEndsWhenThePageLosesFocus() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    QTest::mouseMove(s.page, QPoint(100, 100));
    QTest::mousePress(s.page, Qt::LeftButton, {}, QPoint(100, 100));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("drag-text y"), &ok)); QVERIFY(ok);
    QTRY_COMPARE_WITH_TIMEOUT(s.compositor->counters().value(QStringLiteral("clipboardDragsStarted")).toInt(), 1, 3000);
    s.page->focusQt(s.top.get());  // the user went elsewhere mid-drag
    QVERIFY(waitEvent(s.client.out, ev("source-cancelled")));
    QTest::mouseRelease(s.page, Qt::LeftButton, {}, QPoint(100, 100));
    QTest::qWait(200);
    QCOMPARE(countEvents(s.client.out, ev("dnd-drop")), 0);
    finish(s);
  }

  // Page -> desktop drag: leaving the page exports the allow-listed data to
  // the desktop drag (a fake sink: QDrag cannot run offscreen).
  bool startPageDrag(Session &s, const QString &text) {
    if (!mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}) || !waitEvent(s.client.out, ev("kb-bound")))
      return false;
    if (!s.page->focusEmbedded() || !waitEvent(s.client.out, ev("kb-enter"))) return false;
    QTest::mouseMove(s.page, QPoint(100, 100));
    QTest::mousePress(s.page, Qt::LeftButton, {}, QPoint(100, 100));
    bool ok = false;
    if (!runStep(s.client, QStringLiteral("drag-text ") + text, &ok) || !ok) return false;
    if (!QTest::qWaitFor([&] { return s.compositor->counters().value(QStringLiteral("clipboardDragsStarted")).toInt() == 1; }, 3000))
      return false;
    QTest::mouseMove(s.page, QPoint(200, 150));
    return waitEvent(s.client.out, ev("dnd-enter"));
  }

  void pageDragToTheDesktopCarriesOnlyAllowedData() {
    QString exportedText;
    QStringList exportedFormats;
    int sinkCalls = 0;
    Session t;
    QVERIFY(startPageDrag(t, QStringLiteral("Dışarı-Metin")));
    t.compositor->setDesktopDragSink([&](QWindow *, QMimeData *data) {
      ++sinkCalls;
      exportedText = data->text();
      exportedFormats = data->formats();
      delete data;
      return Qt::CopyAction;
    });
    QTest::mouseMove(t.page, QPoint(450, 150));  // past the page's right edge
    QVERIFY(QTest::qWaitFor([&] { return sinkCalls == 1; }, 3000));
    QCOMPARE(exportedText, QStringLiteral("Dışarı-Metin"));
    QVERIFY(!exportedFormats.contains(QStringLiteral("application/x-secret")));
    QVERIFY(waitEvent(t.client.out, ev("dnd-leave")));
    QCOMPARE(countEvents(t.client.out, [](const QJsonObject &e) {
               return e.value("ev").toString() == "source-send" && e.value("mime").toString() == "application/x-secret";
             }),
             0);
    QTest::qWait(100);
    QCOMPARE(countEvents(t.client.out, ev("source-cancelled")), 0);
    QCOMPARE(t.compositor->counters().value(QStringLiteral("clipboardExportsDropped")).toInt(), 1);
    QCOMPARE(t.page->inspect().value(QStringLiteral("desktopExportsRun")).toInt(), 1);
    finish(t);
  }

  void pageDragRefusedByTheDesktopCancelsTheSource() {
    Session t;
    QVERIFY(startPageDrag(t, QStringLiteral("hayir")));
    int sinkCalls = 0;
    t.compositor->setDesktopDragSink([&](QWindow *, QMimeData *data) {
      ++sinkCalls;
      delete data;
      return Qt::IgnoreAction;
    });
    QTest::mouseMove(t.page, QPoint(-30, 150));  // past the left edge
    QVERIFY(QTest::qWaitFor([&] { return sinkCalls == 1; }, 3000));
    QVERIFY(waitEvent(t.client.out, ev("source-cancelled")));
    QCOMPARE(t.compositor->counters().value(QStringLiteral("clipboardExportsDropped")).toInt(), 0);
    finish(t);
  }

  // Desktop -> page drop (Qt drag events on the page window).
  void desktopFileDropReachesThePage() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("dnd-accept text/uri-list"), &ok)); QVERIFY(ok);
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(QStringLiteral("/tmp/Belgeler/rapor çalışma.pdf"))});
    QDragEnterEvent enter(QPointF(100, 100), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(s.page, &enter);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "dnd-enter" && e.value("x").toInt() == 100 && e.value("y").toInt() == 100;
    }));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "offer-mime" && e.value("mime").toString() == "text/uri-list";
    }));
    // Qt shows acceptance once the page client accepted the type.
    QVERIFY(QTest::qWaitFor([&] {
      QDragMoveEvent move(QPointF(120, 110), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
      QCoreApplication::sendEvent(s.page, &move);
      return move.isAccepted();
    }, 3000));
    // Hovering is not dropping: nothing can be read yet.
    QVERIFY(runStep(s.client, QStringLiteral("dnd-early-read"), &ok)); QVERIFY(ok);
    QCOMPARE(lastEvent(s.client.out, ev("dnd-early")).value("bytes").toInt(), 0);
    QVERIFY(s.compositor->counters().value(QStringLiteral("clipboardDesktopReceivesBeforeDrop")).toInt() >= 1);
    QDropEvent drop(QPointF(120, 110), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(s.page, &drop);
    QVERIFY(drop.isAccepted());
    QVERIFY(waitEvent(s.client.out, ev("dnd-drop")));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "dnd-received" &&
             e.value("text").toString().contains(QStringLiteral("file:///tmp/Belgeler/rapor%20%C3%A7al%C4%B1%C5%9Fma.pdf"));
    }));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clipboardDesktopDrops")).toInt(), 1);
    QCOMPARE(s.page->inspect().value(QStringLiteral("desktopDropsAccepted")).toInt(), 1);
    finish(s);
  }

  // A drag that only passes over the page leaves it nothing to read, and a
  // type outside the allow-list is never offered.
  void desktopDragPassingOverReadsNothing() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("dnd-accept text/plain;charset=utf-8"), &ok)); QVERIFY(ok);
    QMimeData secret;
    secret.setData(QStringLiteral("application/x-secret"), QByteArrayLiteral("gizli"));
    QDragEnterEvent enterSecret(QPointF(100, 100), Qt::CopyAction, &secret, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(s.page, &enterSecret);
    QTest::qWait(200);
    QCOMPARE(countEvents(s.client.out, ev("dnd-enter")), 0);
    QDragLeaveEvent leaveSecret;
    QCoreApplication::sendEvent(s.page, &leaveSecret);
    QMimeData text;
    text.setText(QStringLiteral("geçerken"));
    QDragEnterEvent enter(QPointF(100, 100), Qt::CopyAction, &text, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(s.page, &enter);
    QVERIFY(waitEvent(s.client.out, ev("dnd-enter")));
    QDragLeaveEvent leave;
    QCoreApplication::sendEvent(s.page, &leave);
    QVERIFY(waitEvent(s.client.out, ev("dnd-leave")));
    QVERIFY(runStep(s.client, QStringLiteral("dnd-early-read"), &ok)); QVERIFY(ok);
    QCOMPARE(lastEvent(s.client.out, ev("dnd-early")).value("bytes").toInt(), 0);
    QCOMPARE(countEvents(s.client.out, ev("dnd-drop")), 0);
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clipboardDesktopDrops")).toInt(), 0);
    finish(s);
  }

  // Input methods (zwp_text_input_v3 bridged to Qt's input method).
  bool enableTextInput(Session &s, int purpose = 0) {
    bool ok = false;
    if (!mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")})) return false;
    if (!waitEvent(s.client.out, ev("kb-bound"))) return false;
    if (!runStep(s.client, QStringLiteral("ti-create"), &ok) || !ok) return false;
    if (!s.page->focusEmbedded() || !waitEvent(s.client.out, ev("ti-enter"))) return false;
    if (!runStep(s.client, QStringLiteral("ti-enable %1").arg(purpose), &ok) || !ok) return false;
    return QTest::qWaitFor([&] { return s.page->inspect().value(QStringLiteral("textInputActive")).toBool(); }, 3000);
  }

  void turkishCompositionReachesTheFocusedPage() {
    Session s;
    QVERIFY(enableTextInput(s));
    QInputMethodQueryEvent query(Qt::ImEnabled | Qt::ImSurroundingText | Qt::ImCursorPosition | Qt::ImCursorRectangle);
    QCoreApplication::sendEvent(s.page, &query);
    QCOMPARE(query.value(Qt::ImEnabled).toBool(), true);
    QCOMPARE(query.value(Qt::ImSurroundingText).toString(), QStringLiteral("Merhaba"));
    QCOMPARE(query.value(Qt::ImCursorPosition).toInt(), 7);
    QCOMPARE(query.value(Qt::ImCursorRectangle).toRectF().toRect(), QRect(10, 20, 2, 18));
    // Preedit "ş" with the cursor after it: 2 UTF-8 bytes.
    QInputMethodEvent pre(QStringLiteral("ş"), {QInputMethodEvent::Attribute(QInputMethodEvent::Cursor, 1, 1)});
    QCoreApplication::sendEvent(s.page, &pre);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "ti-preedit" && e.value("text").toString() == QStringLiteral("ş") &&
             e.value("begin").toInt() == 2 && e.value("end").toInt() == 2;
    }));
    QVERIFY(waitEvent(s.client.out, ev("ti-done")));
    // Commit Turkish text: exact UTF-8, and the preedit is cleared.
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("şğüçöıİ"));
    QCoreApplication::sendEvent(s.page, &commit);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "ti-commit" && e.value("text").toString() == QStringLiteral("şğüçöıİ");
    }));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "ti-preedit" && e.value("text").toString().isEmpty();
    }));
    // Replace the character before the cursor ("a" of Merhaba) with "ğ".
    QInputMethodEvent replace;
    replace.setCommitString(QStringLiteral("ğ"), -1, 1);
    QCoreApplication::sendEvent(s.page, &replace);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "ti-delete" && e.value("before").toInt() == 1 && e.value("after").toInt() == 0;
    }));
    QVERIFY(QTest::qWaitFor([&] {
      return countEvents(s.client.out, [](const QJsonObject &e) {
               return e.value("ev").toString() == "ti-commit" && e.value("text").toString() == QStringLiteral("ğ");
             }) == 1;
    }, 3000));
    QCOMPARE(s.page->inspect().value(QStringLiteral("imeEventsSent")).toInt(), 3);
    finish(s);
  }

  void passwordFieldIsHiddenFromTheInputMethod() {
    Session s;
    QVERIFY(enableTextInput(s, 8));  // content purpose: password
    QInputMethodQueryEvent query(Qt::ImHints);
    QCoreApplication::sendEvent(s.page, &query);
    const auto hints = Qt::InputMethodHints(query.value(Qt::ImHints).toInt());
    QVERIFY(hints & Qt::ImhHiddenText);
    QVERIFY(hints & Qt::ImhSensitiveData);
    QVERIFY(hints & Qt::ImhNoPredictiveText);
    finish(s);
  }

  // No input method for a page without the keyboard: no enter, ImEnabled
  // false, composed text goes nowhere; losing the keyboard ends it.
  void inputMethodOnlyForTheFocusedPage() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("ti-create"), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("ti-enable 0"), &ok)); QVERIFY(ok);
    QTest::qWait(200);
    QCOMPARE(countEvents(s.client.out, ev("ti-enter")), 0);
    QInputMethodQueryEvent query(Qt::ImEnabled);
    QCoreApplication::sendEvent(s.page, &query);
    QCOMPARE(query.value(Qt::ImEnabled).toBool(), false);
    QInputMethodEvent commit;
    commit.setCommitString(QStringLiteral("gizli"));
    QCoreApplication::sendEvent(s.page, &commit);
    QTest::qWait(200);
    QCOMPARE(countEvents(s.client.out, ev("ti-commit")), 0);
    // Focus, then focus elsewhere: enter, leave, and no input method.
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("ti-enter")));
    s.page->focusQt(s.top.get());
    QVERIFY(waitEvent(s.client.out, ev("ti-leave")));
    QInputMethodQueryEvent after(Qt::ImEnabled);
    QCoreApplication::sendEvent(s.page, &after);
    QCOMPARE(after.value(Qt::ImEnabled).toBool(), false);
    finish(s);
  }

  // Brokered clipboard (Options::brokerClipboard, the default).
  void focusedPageCopyReachesTheDesktopClipboard() {
    QGuiApplication::clipboard()->clear();
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("copy Merhaba-DaliNira"), &ok)); QVERIFY(ok);
    QTRY_COMPARE_WITH_TIMEOUT(QGuiApplication::clipboard()->text(), QStringLiteral("Merhaba-DaliNira"), 3000);
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clipboardPublished")).toInt(), 1);
    // Only the allow-listed type was asked for, never application/x-secret.
    QCOMPARE(countEvents(s.client.out, ev("source-send")), 1);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "source-send" && e.value("mime").toString() == "text/plain;charset=utf-8";
    }));
    finish(s);
  }

  void backgroundPageCopyIsNeverRead() {
    QGuiApplication::clipboard()->setText(QStringLiteral("before"));
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    bool ok = false;  // never focused
    QVERIFY(runStep(s.client, QStringLiteral("copy Gizli"), &ok)); QVERIFY(ok);
    QTest::qWait(300);
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("before"));
    QCOMPARE(countEvents(s.client.out, ev("source-send")), 0);
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clipboardRefusedUnfocused")).toInt(), 1);
    finish(s);
  }

  // The desktop clipboard is offered only to the page that has the
  // keyboard; once it loses the keyboard its offer reads nothing.
  void desktopClipboardIsOfferedOnlyToTheFocusedPage() {
    QGuiApplication::clipboard()->setText(QStringLiteral("Masaustu-1"));
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("empty-selection"), &ok)); QVERIFY(ok);  // creates the data device
    QTest::qWait(200);
    QCOMPARE(countEvents(s.client.out, ev("data-offer")), 0);  // not focused: nothing offered
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "data-offer" && e.value("selection").toBool();
    }));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "offer-mime" && e.value("mime").toString() == "text/plain;charset=utf-8";
    }));
    QVERIFY(runStep(s.client, QStringLiteral("paste"), &ok)); QVERIFY(ok);
    QCOMPARE(lastEvent(s.client.out, ev("pasted")).value("text").toString(), QStringLiteral("Masaustu-1"));
    // A desktop change while focused: a new offer with the new text.
    QGuiApplication::clipboard()->setText(QStringLiteral("Masaustu-2"));
    QVERIFY(QTest::qWaitFor([&] {
      return countEvents(s.client.out, [](const QJsonObject &e) {
               return e.value("ev").toString() == "data-offer" && e.value("selection").toBool();
             }) == 2;
    }, 3000));
    QVERIFY(runStep(s.client, QStringLiteral("paste"), &ok)); QVERIFY(ok);
    QCOMPARE(lastEvent(s.client.out, ev("pasted")).value("text").toString(), QStringLiteral("Masaustu-2"));
    // Focus elsewhere (the browser chrome): the page's offer is dead.
    s.page->focusQt(s.top.get());
    QVERIFY(waitEvent(s.client.out, ev("kb-leave")));
    QVERIFY(runStep(s.client, QStringLiteral("paste"), &ok)); QVERIFY(ok);
    QCOMPARE(lastEvent(s.client.out, ev("pasted")).value("bytes").toInt(), 0);
    QVERIFY(s.compositor->counters().value(QStringLiteral("clipboardReceivesRefused")).toInt() >= 1);
    finish(s);
  }

  void gtkSeatPrerequisiteNeverTransfersData_data() {
    QTest::addColumn<QString>("request");
    QTest::addColumn<bool>("survives");
    QTest::newRow("source-inert") << QStringLiteral("data-source") << true;
    QTest::newRow("selection-inert") << QStringLiteral("source-selection") << true;
    QTest::newRow("drag-inert") << QStringLiteral("start-drag") << true;
    QTest::newRow("drag-with-source-and-icon") << QStringLiteral("drag-with-source") << true;
    QTest::newRow("bounded-devices") << QStringLiteral("many-data-devices") << false;
    QTest::newRow("bounded-sources") << QStringLiteral("many-data-sources") << false;
  }

  void gtkSeatPrerequisiteNeverTransfersData() {
    QFETCH(QString, request);
    QFETCH(bool, survives);
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QCOMPARE(countEvents(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "global" && e.value("interface").toString() == "wl_data_device_manager";
    }), 1);  // Only the inert endpoint; Qt's transfer manager stays hidden.
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("empty-selection"), &ok));
    QVERIFY(ok);
    runStep(s.client, request, &ok);
    if (survives) {
      QVERIFY(ok);
      QVERIFY(runStep(s.client, QStringLiteral("empty-selection"), &ok));  // still served
      QVERIFY(ok);
      QCOMPARE(s.client.process->state(), QProcess::Running);
      QVERIFY(s.page->rootSurface());
      QCOMPARE(countEvents(s.client.out, ev("data-offer")), 0);
      if (request == QLatin1String("drag-with-source")) {
        QVERIFY(waitEvent(s.client.out, ev("source-cancelled")));  // no drag happens
        QCOMPARE(countEvents(s.client.out, ev("source-send")), 0);
      }
      if (request == QLatin1String("source-selection")) {
        // A second selection replaces the first: only the first is cancelled.
        QVERIFY(runStep(s.client, QStringLiteral("source-selection"), &ok));
        QVERIFY(waitEvent(s.client.out, ev("source-cancelled")));
        QCOMPARE(countEvents(s.client.out, ev("source-cancelled")), 1);
      }
    } else {
      QVERIFY(QTest::qWaitFor([&] { return s.client.process->state() == QProcess::NotRunning; }, 5000));
      QVERIFY(QTest::qWaitFor([&] { return !s.page->rootSurface(); }, 5000));
    }
    finish(s);
  }

  void onlyCommittedDamageIsCopied() {
    QFETCH(QString, command);
    QFETCH(int, bufferScale);
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red")));
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400,300), kRed); }, 5000));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("buffer-scale %1").arg(bufferScale), &ok));
    QVERIFY(ok);
    const qint64 before = s.page->copiedBytes();
    QVERIFY(runStep(s.client, command + QStringLiteral(" 12 17 8 9"), &ok));
    QVERIFY(ok);
    const int damageScale = command == QLatin1String("damage-surface") ? bufferScale : 1;
    const QPointF green(15.0 * damageScale / bufferScale, 20.0 * damageScale / bufferScale);
    qInfo() << "damage" << command << "buffer scale" << bufferScale << "bytes" << s.page->copiedBytes() - before
            << "source" << s.page->rootSurface()->sourceGeometry() << "destination" << s.page->rootSurface()->destinationSize();
    QVERIFY(QTest::qWaitFor([&] { return pixelAt(s.page->presentedFrame(), green) == kGreen; }, 5000));
    const qint64 expected = 8 * 9 * 4 * damageScale * damageScale;
    const qint64 copied = s.page->copiedBytes() - before;
    if (bufferScale == 2 && damageScale == 1) {
      // Qt rounds buffer damage outwards to integer surface coordinates;
      // require full coverage with at most one logical pixel of padding.
      QVERIFY(copied >= expected);
      QVERIFY(copied <= qint64((8 + 2 * bufferScale) * (9 + 2 * bufferScale) * 4));
    } else QCOMPARE(copied, expected);
    QCOMPARE(pixelAt(s.page->presentedFrame(), QPointF(50,50)), kRed);
    QCOMPARE(countColour(s.page->presentedFrame(), kBlue), 0);
    const qint64 after = s.page->copiedBytes();
    QVERIFY(runStep(s.client, QStringLiteral("commit"), &ok));
    QVERIFY(ok);
    QCOMPARE(s.page->copiedBytes(), after);  // state-only commit reads no client bytes
    QCOMPARE(s.page->bufferAccessesDuringRender(), 0);
    finish(s);
  }

  // Stage 2 prerequisite (performance): an animated 64x64 region in a
  // full-HD / 4K buffer. Before damage tracking every commit copied the
  // whole buffer (what a full-damage commit still costs, measured here as
  // the reference); now a commit copies only its damage.
  void damageCopyBytesAtLargeSizes_data() {
    QTest::addColumn<QSize>("buffer");
    QTest::newRow("1920x1080") << QSize(1920, 1080);
    QTest::newRow("3840x2160") << QSize(3840, 2160);
  }
  void damageCopyBytesAtLargeSizes() {
    QFETCH(QSize, buffer);
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red")));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("commit-size %1 %2 red").arg(buffer.width()).arg(buffer.height()), &ok, 15000));
    QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return s.page->rootSurface() && s.page->copiedBytes() > 0; }, 5000));
    const qint64 full = qint64(buffer.width()) * buffer.height() * 4;
    // Reference: one commit damaging everything (the old per-commit cost).
    qint64 before = s.page->copiedBytes();
    QVERIFY(runStep(s.client, QStringLiteral("damage 0 0 %1 %2").arg(buffer.width()).arg(buffer.height()), &ok, 15000));
    QVERIFY(ok);
    const qint64 fullCommit = s.page->copiedBytes() - before;
    // The animation: 30 commits, each damaging one 64x64 square that moves.
    constexpr int kFrames = 30, kSide = 64;
    QElapsedTimer timer;
    timer.start();
    before = s.page->copiedBytes();
    const int copiesBefore = s.page->shmCopies();
    for (int i = 0; i < kFrames; ++i) {
      const int x = (i * 97) % (buffer.width() - kSide), y = (i * 53) % (buffer.height() - kSide);
      QVERIFY(runStep(s.client, QStringLiteral("damage %1 %2 %3 %3").arg(x).arg(y).arg(kSide), &ok, 15000));
      QVERIFY(ok);
    }
    const qint64 perFrame = (s.page->copiedBytes() - before) / kFrames;
    qInfo().noquote() << QStringLiteral("COPY-BYTES buffer %1x%2: full-damage commit %3 bytes (old per-commit cost %4); "
                                        "animated 64x64 commit %5 bytes/frame over %6 frames (%7 commits copied, %8 ms incl. client)")
                             .arg(buffer.width()).arg(buffer.height()).arg(fullCommit).arg(full).arg(perFrame).arg(kFrames)
                             .arg(s.page->shmCopies() - copiesBefore).arg(timer.elapsed());
    QCOMPARE(fullCommit, full);
    QCOMPARE(perFrame, qint64(kSide) * kSide * 4);
    QCOMPARE(s.page->bufferAccessesDuringRender(), 0);
    finish(s);
  }

  // Item 1: what is presented is the compositor's copy of the committed
  // buffer: a new buffer attached but not committed, or the committed
  // buffer and its pool destroyed by the client, change nothing.
  void ownedCopySurvivesAttachAndBufferDestroy() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red")));
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    const int copies = s.page->shmCopies();
    QVERIFY(copies > 0);
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("attach green"), &ok));
    QVERIFY(ok);
    QVERIFY(presentAgain(s.page));
    QVERIFY2(solid(s.page->presentedFrame(), QSize(400, 300), kRed), "uncommitted attach reached the frame");
    QCOMPARE(countColour(s.page->presentedFrame(), kGreen), 0);
    QVERIFY(runStep(s.client, QStringLiteral("destroy-buffer"), &ok));
    QVERIFY(ok);
    QVERIFY(presentAgain(s.page));
    QVERIFY2(solid(s.page->presentedFrame(), QSize(400, 300), kRed), "destroyed buffer changed the frame");
    QCOMPARE(s.page->shmCopies(), copies);  // nothing was copied without a commit
    // Positive control: a committed buffer does replace the copy.
    QVERIFY(runStep(s.client, QStringLiteral("color blue"), &ok));
    QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kBlue); }, 5000));
    QVERIFY(s.page->shmCopies() > copies);
    QCOMPARE(s.page->bufferAccessesDuringRender(), 0);
    QVERIFY(s.compositor->counters().value(QStringLiteral("clients")).toInt() == 1);
    finish(s);
  }

  // Item 4: an over-limit buffer is never copied or presented; the client
  // is disconnected.
  void overLimitBufferNeverPresented() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red")));
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    int blueFrames = 0, frames = 0;
    connect(s.page, &GeckoWaylandPageWindow::framePresented, this, [&](const QImage &frame) {
      ++frames;
      if (countColour(frame, kBlue) > 0) ++blueFrames;
    });
    QSignalSpy gone(s.compositor.get(), &GeckoWaylandCompositor::clientGone);
    s.compositor->setMaxBufferPixelsForTesting(400 * 300);
    const int copies = s.page->shmCopies();
    QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("disconnecting client .* exceeds the limit")));
    s.client.process->write("commit-size 401 300 blue\n");
    QVERIFY(gone.wait(5000));
    QVERIFY(waitEvent(s.client.out, ev("disconnected")));
    QVERIFY(presentAgain(s.page) || !s.page->hasSurface());
    QTest::qWait(50);  // deliver the queued framePresented signals
    QCOMPARE(blueFrames, 0);
    QCOMPARE(s.page->shmCopies(), copies);
    QVERIFY(s.compositor->counters().value(QStringLiteral("oversizedBuffers")).toInt() >= 1);
    QCOMPARE(countColour(s.page->presentedFrame(), kBlue), 0);
    qInfo() << "frames seen after the over-limit commit" << frames;
    finish(s);
  }

  // Benign rejections: a well-formed wl_shm buffer the compositor does not
  // accept (stride below width x 4, or a format other than ARGB8888 /
  // XRGB8888 that wl_shm still advertises): never copied or presented, the
  // client is disconnected.
  void badStrideAndUnsupportedFormatRejected_data() {
    QTest::addColumn<QString>("step");
    QTest::addColumn<bool>("advertiseRgb565");
    QTest::addColumn<QString>("rejectedBy");  // the interface of the protocol error the client gets
    QTest::addColumn<QString>("warning");     // DaliNira's own rejection, empty when libwayland rejects
    constexpr quint32 rgb565 = 0x36314752;    // WL_SHM_FORMAT_RGB565
    QTest::newRow("stride-below-width-x4")
        << QStringLiteral("commit-raw 100 100 200 0 blue") << false << QStringLiteral("wl_display")
        << QStringLiteral("disconnecting client .*stride 200 is below");
    // wl_shm advertises ARGB8888/XRGB8888 only: libwayland itself refuses
    // any other format at create_buffer (nothing reaches the compositor).
    QTest::newRow("unadvertised-format") << QStringLiteral("commit-raw 100 100 200 %1 blue").arg(rgb565) << false
                                         << QStringLiteral("wl_shm_pool") << QString();
    // Advertised (test hook), so libwayland accepts it: DaliNira refuses it.
    QTest::newRow("advertised-unsupported-format") << QStringLiteral("commit-raw 100 100 200 %1 blue").arg(rgb565) << true
                                                   << QStringLiteral("wl_display")
                                                   << QStringLiteral("disconnecting client .*unsupported wl_shm format");
  }
  void badStrideAndUnsupportedFormatRejected() {
    QFETCH(QString, step);
    QFETCH(bool, advertiseRgb565);
    QFETCH(QString, rejectedBy);
    QFETCH(QString, warning);
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    if (advertiseRgb565) s.compositor->advertiseShmFormatForTesting(0x36314752);
    const QString tag = newTag("fmt");
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag)});
    QVERIFY2(s.compositor->registerHost(s.client.pid(), startTimeOf(s.client.pid()), 1, &why), qPrintable(why));
    QVERIFY(showPage(s, SurfaceBinding{s.client.pid(), tag, 1, QStringLiteral("win-1")}, &why));
    go(s.client);
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    QCOMPARE(countEvents(s.client.out, [](const QJsonObject &e) {
               return e.value("ev").toString() == "shm-format" && e.value("format").toInt() == 0x36314752;
             }),
             advertiseRgb565 ? 1 : 0);
    int blueFrames = 0;
    connect(s.page, &GeckoWaylandPageWindow::framePresented, this, [&](const QImage &frame) {
      if (countColour(frame, kBlue) > 0) ++blueFrames;
    });
    const int copies = s.page->shmCopies();
    QSignalSpy gone(s.compositor.get(), &GeckoWaylandCompositor::clientGone);
    if (!warning.isEmpty()) QTest::ignoreMessage(QtWarningMsg, QRegularExpression(warning));
    s.client.process->write((step + QLatin1Char('\n')).toUtf8());
    QVERIFY(gone.wait(5000));
    QVERIFY(waitEvent(s.client.out, ev("disconnected")));
    QCOMPARE(lastEvent(s.client.out, ev("disconnected")).value("interface").toString(), rejectedBy);
    QVERIFY(presentAgain(s.page) || !s.page->hasSurface());
    QTest::qWait(50);
    QCOMPARE(blueFrames, 0);
    QCOMPARE(s.page->shmCopies(), copies);
    if (!warning.isEmpty()) QVERIFY(s.page->inspect().value(QStringLiteral("rejectedBuffers")).toInt() >= 1);
    finish(s);
  }

  // Per-client budget for all owned copies, checked before allocation: the
  // second page of one client would push it over, so that copy is never
  // made and the client is disconnected.
  void ownedCopyBudgetPerClient() {
    // Deterministic order (the earlier version raced): the second page
    // reserves its presentation peak first (it has a root but no pixels),
    // and only then does its client commit a buffer, whose owned copy is the
    // allocation that crosses the budget. Snapshot overflow disconnects the
    // client; the copy is never made and nothing of that page is presented.
    Session s;
    QString why;
    const qint64 page = 400 * 300 * 4;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    QCOMPARE(GeckoWaylandCompositor::Options().maxCopyBytesPerClient, qint64(2) * 8192 * 8192 * 4);  // the default
    const QString tag1 = newTag("bud"), tag2 = newTag("bud");
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag1)});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QVERIFY(showPage(s, SurfaceBinding{pid, tag1, 1, QStringLiteral("w1")}, &why));
    GeckoWaylandPageWindow *page2 = showExtraPage(s, SurfaceBinding{pid, tag2, 1, QStringLiteral("w2")}, &why);
    QVERIFY2(page2, qPrintable(why));
    go(s.client);
    QVERIFY(QTest::qWaitFor([&] { return presentAgain(s.page) && solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    const qint64 owned1 = s.compositor->counters().value(QStringLiteral("ownedCopyBytes")).toInteger();
    const QSize device2 = (QSizeF(page2->size()) * page2->devicePixelRatio()).toSize();
    const qint64 present2 = qint64(device2.width()) * device2.height() * 4 * 4;
    // Room for the second page's presentation peak and half a page copy.
    s.compositor->setMaxCopyBytesForTesting(owned1 + present2 + page / 2);
    int fullBlue = 0;
    connect(page2, &GeckoWaylandPageWindow::framePresented, this, [&](const QImage &frame) {
      if (countColour(frame, kBlue) > 0) ++fullBlue;
    });
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("toplevel-late DNG-HOST %1:blue").arg(tag2), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] {
      return s.compositor->counters().value(QStringLiteral("ownedCopyBytes")).toInteger() == owned1 + present2;
    }, 5000));
    QSignalSpy gone(s.compositor.get(), &GeckoWaylandCompositor::clientGone);
    QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("disconnecting client .*per-client limit")));
    s.client.process->write("attach-late\n");
    QVERIFY(gone.wait(5000));
    QVERIFY(waitEvent(s.client.out, ev("disconnected")));
    QVERIFY(presentAgain(page2) || !page2->hasSurface());
    QTest::qWait(50);
    QCOMPARE(fullBlue, 0);
    QVERIFY(s.compositor->counters().value(QStringLiteral("copyBudgetRejections")).toInt() >= 1);
    finish(s);
  }

  void fullPageSubsurfaceResizeHasNoBlankEdges_data() {
    QTest::addColumn<bool>("documentViewport");
    QTest::newRow("document-viewport") << true;
    QTest::newRow("generic-surface-unchanged") << false;
  }
  void snapshotReferenceAuditDetectsUndamagedChanges() {
    Session s;QVERIFY(mapRaw(s,QStringLiteral("red")));
    s.compositor->setSnapshotAuditForTesting(true);
    bool ok=false;QVERIFY(runStep(s.client,QStringLiteral("damage 10 10 8 9"),&ok));QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&]{const auto layers=QJsonDocument::fromJson(s.page->presentedFrame().text("dngLayers").toUtf8()).array();
      return !layers.isEmpty() && layers.first().toObject().value("snapshotDifferences").toInt()>0;}));
    QCOMPARE(pixelAt(s.page->presentedFrame(),{200,200}),QColor(Qt::red));
    finish(s);
  }
  void sourceExpansionRefreshesPreviouslyHiddenDamage() {
    Session s;QVERIFY(mapRaw(s,QStringLiteral("red")));
    bool ok=false;
    QVERIFY(runStep(s.client,QStringLiteral("cropped-init 640 420 400 300"),&ok));QVERIFY(ok);
    QVERIFY(runStep(s.client,QStringLiteral("cropped-outside 400 300"),&ok));QVERIFY(ok);
    QVERIFY(runStep(s.client,QStringLiteral("viewport-src 0 0 640 420"),&ok));QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&]{return pixelAt(s.page->presentedFrame(),{398,298})==QColor(Qt::red);}));
    finish(s);
  }
  // Negative control: correct buffer/configure dimensions and a full copy
  // cannot certify the semantic size of the picture painted by the client.
  void freshSizedBufferCanCarryOldPaint() {
    Session s;QVERIFY(mapRaw(s,QStringLiteral("red")));
    s.page->setResizeContentToViewport(true);
    s.top->resize(640,420);s.container->resize(640,420);
    QVERIFY(QTest::qWaitFor([&]{return s.page->presentedFrame().text("dngPageSize")=="640x420" &&
      s.page->presentedFrame().text("dngSized")=="1";}));
    bool ok=false;QVERIFY(runStep(s.client,QStringLiteral("old-scene 640 420 400 300"),&ok));QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&]{const auto f=s.page->presentedFrame();
      const auto layers=QJsonDocument::fromJson(f.text("dngLayers").toUtf8()).array();
      return f.text("dngSized")=="1" && pixelAt(f,{100,75})==QColor(Qt::red) &&
        pixelAt(f,{1,418})==QColor(Qt::white) && !layers.isEmpty() &&
        layers.first().toObject().value("lastCopyFull").toBool();}));
    finish(s);
  }
  void fullPageSubsurfaceResizeHasNoBlankEdges() {
    QFETCH(bool,documentViewport);
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("white"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:gray")}));
    s.page->setResizeContentToViewport(documentViewport);
    const QColor gray(128,128,128);
    QVERIFY(QTest::qWaitFor([&]{return pixelAt(s.page->presentedFrame(),{1,298})==gray;}));
    int resizedFrames=0,badEdges=0;
    const auto audit=connect(s.page,&GeckoWaylandPageWindow::framePresented,this,[&](const QImage &frame){
      if(frame.deviceIndependentSize().toSize()!=QSize(640,420))return;
      ++resizedFrames;
      if(documentViewport && resizedFrames==1)frame.save(testRoot()+QStringLiteral("/resize-first.png"));
      if(pixelAt(frame,{1,418})!=gray || pixelAt(frame,{638,1})!=gray) {
        ++badEdges;
        qInfo()<<"RESIZE-EDGE"<<frame.text("dngRootSize")<<frame.text("dngSized")
               <<pixelAt(frame,{1,418})<<pixelAt(frame,{638,1});
      }
    });
    s.top->resize(640,420);s.container->resize(640,420);
    QVERIFY(QTest::qWaitFor([&]{return s.page->lastConfigureSize()==QSize(640,420) && resizedFrames>0;}));
    QTest::qWait(80);  // root has resized; the document subsurface is still 400x300
    bool ok=false;QVERIFY(runStep(s.client,QStringLiteral("sub-size 0 640 420 gray"),&ok));QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&]{const auto f=s.page->presentedFrame();return pixelAt(f,{1,418})==gray &&
      f.text("dngSized")=="1" && f.text("dngResizeScaled")=="0";}));
    disconnect(audit);
    QVERIFY(resizedFrames>0);
    if(documentViewport) {
      QCOMPARE(badEdges,0);
      QVERIFY(s.page->inspect().value("resizeScaledFrames").toInt()>0);
      bool ok=false;QVERIFY(runStep(s.client,QStringLiteral("destroy-subsurface"),&ok));QVERIFY(ok);
      QVERIFY(QTest::qWaitFor([&]{return pixelAt(s.page->presentedFrame(),{1,418})==QColor(Qt::white);}));
    } else {
      QVERIFY(badEdges>0);  // control: generic surfaces retain their declared geometry
      QCOMPARE(s.page->inspect().value("resizeScaledFrames").toInt(),0);
    }
    finish(s);
  }

  void fullViewportResizePointerMatchesScaledContent() {
    Session s;
    QVERIFY(mapClient(s,{QStringLiteral("--child"),QStringLiteral("0,0,400,300")}));
    s.page->setResizeContentToViewport(true);
    QVERIFY(QTest::qWaitFor([&]{return pixelAt(s.page->presentedFrame(),{1,298})==QColor(Qt::magenta);}));
    s.top->resize(640,420);s.container->resize(640,420);
    QVERIFY(QTest::qWaitFor([&]{return pixelAt(s.page->presentedFrame(),{638,418})==QColor(Qt::magenta);}));
    QTest::mouseMove(s.page,QPoint(480,315));
    QVERIFY(waitEvent(s.client.out,[](const QJsonObject &e){return e.value("ev")=="mouse" &&
      e.value("child").toBool() && qAbs(e.value("x").toDouble()-300)<1 && qAbs(e.value("y").toDouble()-225)<1;}));
    QTest::mousePress(s.page,Qt::LeftButton,Qt::NoModifier,QPoint(480,315));
    QTest::mouseMove(s.page,QPoint(160,105));
    QVERIFY(waitEvent(s.client.out,[](const QJsonObject &e){return e.value("ev")=="mouse" &&
      e.value("child").toBool() && qAbs(e.value("x").toDouble()-100)<1 && qAbs(e.value("y").toDouble()-75)<1;}));
    QTest::mouseRelease(s.page,Qt::LeftButton,Qt::NoModifier,QPoint(160,105));
    s.top->resize(320,240);s.container->resize(320,240);
    QVERIFY(QTest::qWaitFor([&]{return s.page->size()==QSize(320,240) &&
      s.page->presentedFrame().deviceIndependentSize().toSize()==QSize(320,240) &&
      pixelAt(s.page->presentedFrame(),{318,238})==QColor(Qt::magenta);}));
    const Pred at300225=[](const QJsonObject &e){return e.value("ev")=="mouse" && e.value("child").toBool() &&
      qAbs(e.value("x").toDouble()-300)<1 && qAbs(e.value("y").toDouble()-225)<1;};
    const int before=countEvents(s.client.out,at300225);
    QTest::mouseMove(s.page,QPoint(240,180));
    QVERIFY(QTest::qWaitFor([&]{return countEvents(s.client.out,at300225)>before;}));
    finish(s);
  }

  void partialSubsurfaceKeepsGeometryAfterViewportResize() {
    Session s;
    QVERIFY(mapRaw(s,QStringLiteral("white"),{QStringLiteral("--subsurface"),QStringLiteral("20,20,60,40:magenta")}));
    s.page->setResizeContentToViewport(true);
    s.top->resize(640,420);s.container->resize(640,420);
    QVERIFY(QTest::qWaitFor([&]{const auto f=s.page->presentedFrame();return f.text("dngSized")=="1" &&
      f.text("dngPageSize")=="640x420" && pixelAt(f,{30,30})==QColor(Qt::magenta) &&
      pixelAt(f,{90,60})==QColor(Qt::white);}));
    finish(s);
  }

  void subsurfaceIsCompositedAndHitTested() {
    Session s;
    QVERIFY(mapClient(s, {QStringLiteral("--child"), QStringLiteral("20,20,60,40")}));
    QVERIFY(QTest::qWaitFor([&] { return pixelAt(s.page->presentedFrame(), {50, 40}) == QColor(255, 0, 255); }, 5000));
    QCOMPARE(pixelAt(s.page->presentedFrame(), {300, 225}), QColor(255, 255, 0));
    QTest::mouseMove(s.page, QPoint(30, 30));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "mouse" && e.value("child").toBool() && e.value("x").toDouble() == 10 &&
             e.value("y").toDouble() == 10;
    }));
    finish(s);
  }

  // Item 8: subsurfaceChanged(child, nullptr): a destroyed wl_subsurface is
  // no longer drawn (its wl_surface still exists).
  void destroyedSubsurfaceStopsBeingDrawn() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("20,20,60,40:magenta")}));
    QVERIFY(QTest::qWaitFor([&] { return pixelAt(s.page->presentedFrame(), {50, 40}) == kMagenta; }, 5000));
    QCOMPARE(s.page->inspect().value(QStringLiteral("surfaces")).toInt(), 2);
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("destroy-subsurface"), &ok));
    QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return s.page->inspect().value(QStringLiteral("surfaces")).toInt() == 1; }, 3000));
    QVERIFY(presentAgain(s.page));
    QCOMPARE(countColour(s.page->presentedFrame(), kMagenta), 0);
    QVERIFY(solid(s.page->presentedFrame(), QSize(400, 300), kRed));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("subsurfacesUnmapped")).toInt(), 1);
    // The parent keeps committing: the old sub-surface stays unmapped.
    QVERIFY(runStep(s.client, QStringLiteral("color blue"), &ok));
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kBlue); }, 5000));
    QCOMPARE(countColour(s.page->presentedFrame(), kMagenta), 0);
    finish(s);
  }

  // D6: a new sub-surface goes on top of its own parent's children, not on
  // top of the whole tree. P1 (blue) is below P2 (green); C1 (magenta), a
  // child of P1 created after P2, lies entirely under P2 and must stay
  // hidden; C2 (cyan), a child of P2, is on top.
  void nestedSubsurfacesStackWithinTheirParent() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"),
                   {QStringLiteral("--subsurface"), QStringLiteral("20,20,100,100:blue"),         // 0: P1
                    QStringLiteral("--subsurface"), QStringLiteral("60,60,100,100:green"),        // 1: P2
                    QStringLiteral("--subsurface"), QStringLiteral("0@50,50,40,40:magenta"),      // 2: C1 at 70,70
                    QStringLiteral("--subsurface"), QStringLiteral("1@60,60,30,30:cyan")}));      // 3: C2 at 120,120
    QVERIFY(QTest::qWaitFor([&] { return s.page->inspect().value(QStringLiteral("surfaces")).toInt() == 5; }, 5000));
    const QColor cyan(0, 255, 255);
    QVERIFY(QTest::qWaitFor([&] {
      const QImage f = s.page->presentedFrame();
      return pixelAt(f, {30, 30}) == kBlue && pixelAt(f, {135, 135}) == cyan && pixelAt(f, {300, 200}) == kRed;
    }, 5000));
    QVERIFY(presentAgain(s.page));
    const QImage f = s.page->presentedFrame();
    QCOMPARE(pixelAt(f, {90, 90}), kGreen);  // C1's area: covered by P2
    QCOMPARE(pixelAt(f, {65, 65}), kGreen);
    QCOMPARE(countColour(f, kMagenta), 0);
    finish(s);
  }

  void keyAndPointerRoundTrip() {
    Session s;
    QVERIFY(mapClient(s));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(s.page->ownsKeyboardFocus());
    QVERIFY(s.page->lastConfigureActivated());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && e.value("in").toBool();
    }));
    QTest::keyClick(s.page, Qt::Key_A);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "key" && e.value("type").toString() == "press" &&
             e.value("key").toInt() == Qt::Key_A && e.value("text").toString() == "a";
    }));
    QVERIFY(waitEvent(s.client.out, keyEv(Qt::Key_A, "release")));
    QTest::mouseMove(s.page, QPoint(123, 45));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "mouse" && e.value("type").toString() == "move" &&
             e.value("x").toDouble() == 123 && e.value("y").toDouble() == 45;
    }));
    QTest::mouseMove(s.page, QPoint(310, 250));
    QTest::mousePress(s.page, Qt::LeftButton, {}, QPoint(310, 250));
    QTest::mouseRelease(s.page, Qt::LeftButton, {}, QPoint(310, 250));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "mouse" && e.value("type").toString() == "press" &&
             e.value("button").toInt() == int(Qt::LeftButton) && e.value("x").toDouble() == 310 &&
             e.value("y").toDouble() == 250;
    }));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "mouse" && e.value("type").toString() == "release";
    }));
    QWheelEvent wheel(QPointF(310, 250), s.page->mapToGlobal(QPointF(310, 250)), QPoint(), QPoint(0, 120),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(s.page, &wheel);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "wheel" && e.value("dy").toInt() > 0 && e.value("x").toDouble() == 310;
    }));
    qInfo() << "client wheel" << lastEvent(s.client.out, ev("wheel"));
    finish(s);
  }

  void focusQtRemovesKeyboardFocus() {
    Session s;
    QVERIFY(mapClient(s));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && e.value("in").toBool();
    }));
    s.page->focusQt(s.top.get());
    QVERIFY(!s.page->ownsKeyboardFocus());
    QVERIFY(!s.page->lastConfigureActivated());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && !e.value("in").toBool();
    }));
    QTest::keyClick(s.page, Qt::Key_B);  // suppressed
    // Marker: back to the page, a key that must arrive after the B would have.
    QVERIFY(s.page->focusEmbedded());
    QTest::keyClick(s.page, Qt::Key_C);
    QVERIFY(waitEvent(s.client.out, keyEv(Qt::Key_C, "release")));
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_B)), 0);
    finish(s);
  }

  // Item 11: the chrome's key filter decides first; press/release pairs stay
  // consistent.
  void keyFilterConsumesAndKeepsPairs() {
    Session s;
    QVERIFY(mapClient(s));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && e.value("in").toBool();
    }));
    int asked = 0;
    s.page->setKeyFilter([&asked](const QKeyEvent &e) {
      ++asked;
      return (e.modifiers() & Qt::ControlModifier) &&
             (e.key() == Qt::Key_W || e.key() == Qt::Key_T || e.key() == Qt::Key_L);
    });
    QTest::keyClick(s.page, Qt::Key_W, Qt::ControlModifier);
    QTest::keyClick(s.page, Qt::Key_T, Qt::ControlModifier);
    QTest::keyClick(s.page, Qt::Key_L, Qt::ControlModifier);
    QTest::keyClick(s.page, Qt::Key_A);  // marker, forwarded
    QVERIFY(waitEvent(s.client.out, keyEv(Qt::Key_A, "release")));
    for (int key : {Qt::Key_W, Qt::Key_T, Qt::Key_L}) QCOMPARE(countEvents(s.client.out, keyEv(key)), 0);
    QVERIFY(asked >= 4);
    QCOMPARE(s.page->inspect().value(QStringLiteral("keysConsumed")).toInt(), 3);

    // A consumed press never yields a forwarded release, even when the
    // filter would now forward.
    s.page->setKeyFilter([](const QKeyEvent &e) { return e.key() == Qt::Key_Q; });
    QTest::keyPress(s.page, Qt::Key_Q);
    s.page->setKeyFilter({});
    QTest::keyRelease(s.page, Qt::Key_Q);
    // A forwarded press always gets its release, even when the filter would
    // now consume it.
    QTest::keyPress(s.page, Qt::Key_E);
    s.page->setKeyFilter([](const QKeyEvent &) { return true; });
    QTest::keyRelease(s.page, Qt::Key_E);
    s.page->setKeyFilter({});
    // A release without a press of ours is never forwarded.
    QTest::keyRelease(s.page, Qt::Key_R);
    QTest::keyClick(s.page, Qt::Key_Z);  // marker
    QVERIFY(waitEvent(s.client.out, keyEv(Qt::Key_Z, "release")));
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_Q)), 0);
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_E, "press")), 1);
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_E, "release")), 1);
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_R)), 0);
    // Every key the client saw comes in press/release pairs.
    for (int key : {Qt::Key_A, Qt::Key_E, Qt::Key_Z})
      QCOMPARE(countEvents(s.client.out, keyEv(key, "press")), countEvents(s.client.out, keyEv(key, "release")));
    finish(s);
  }

  // D1: Ctrl+L consumed by the chrome, the focus moves to the URL bar, the L
  // release goes there (never to the page). Back in the page, the next "l"
  // is delivered, exactly once.
  void consumedKeyForgottenOnLeave() {
    Session s;
    QVERIFY(mapClient(s));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && e.value("in").toBool();
    }));
    s.page->setKeyFilter([](const QKeyEvent &e) { return (e.modifiers() & Qt::ControlModifier) && e.key() == Qt::Key_L; });
    QTest::keyPress(s.page, Qt::Key_L, Qt::ControlModifier);  // consumed
    s.page->focusQt(s.top.get());                               // the URL bar takes the keyboard
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && !e.value("in").toBool();
    }));
    // Delivered to the chrome, not the page. Through the window system (like
    // a real release): the QWidget overload bypasses QGuiApplication's
    // modifier tracking, so a later QTest event would still carry Ctrl.
    QTest::keyRelease(s.top->windowHandle(), Qt::Key_L, Qt::ControlModifier);
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(QTest::qWaitFor([&] {
      return countEvents(s.client.out, [](const QJsonObject &e) {
               return e.value("ev").toString() == "focus" && e.value("in").toBool();
             }) == 2;
    }, 5000));
    QTest::keyClick(s.page, Qt::Key_L);
    QTest::keyClick(s.page, Qt::Key_A);  // marker after the L
    QVERIFY(waitEvent(s.client.out, keyEv(Qt::Key_A, "release")));
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_L, "press")), 1);
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_L, "release")), 1);
    QCOMPARE(lastEvent(s.client.out, keyEv(Qt::Key_L, "press")).value("text").toString(), QStringLiteral("l"));
    finish(s);
  }

  // D2: a key held in the page while the keyboard leaves must not come back
  // with the next wl_keyboard.enter (pressed keys or modifiers), whether its
  // release reached another window of this process or never arrived at all
  // (released in another application). Default held state at refocus: none.
  void seatKeyboardStateResetAcrossLeave_data() {
    QTest::addColumn<bool>("native");  // hardware-like events with native scan codes, or QTest's (scan code 0)
    QTest::addColumn<bool>("releaseElsewhere");
    QTest::newRow("native-released-in-chrome") << true << true;
    QTest::newRow("native-release-lost") << true << false;
    QTest::newRow("synthetic-released-in-chrome") << false << true;
    QTest::newRow("synthetic-release-lost") << false << false;
  }
  void seatKeyboardStateResetAcrossLeave() {
    QFETCH(bool, native);
    QFETCH(bool, releaseElsewhere);
    // xkb keycodes of the seat's default (evdev) keymap.
    struct Key {
      int qt;
      quint32 scan;
      const char *text;
    };
    const Key ctrl{Qt::Key_Control, 37, ""}, shift{Qt::Key_Shift, 50, ""}, w{Qt::Key_W, 25, "w"}, W{Qt::Key_W, 25, "W"};
    auto send = [native](QWindow *window, QEvent::Type type, const Key &key, Qt::KeyboardModifiers mods) {
      if (native) {
        QWindowSystemInterface::handleExtendedKeyEvent(window, type, key.qt, mods, key.scan, 0, 0,
                                                       QString::fromLatin1(key.text));
        QWindowSystemInterface::flushWindowSystemEvents();
      } else if (type == QEvent::KeyPress) {
        QTest::keyPress(window, Qt::Key(key.qt), mods);
      } else {
        QTest::keyRelease(window, Qt::Key(key.qt), mods);
      }
    };
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    send(s.page, QEvent::KeyPress, ctrl, Qt::ControlModifier);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "kb-modifiers" && e.value("depressed").toInt() != 0;
    }));
    s.page->focusQt(s.top.get());  // e.g. a click in the browser chrome
    QVERIFY(waitEvent(s.client.out, ev("kb-leave")));
    if (releaseElsewhere) {
      send(s.top->windowHandle(), QEvent::KeyRelease, ctrl, Qt::NoModifier);
    } else {
      // A release can only be lost when another application had the
      // keyboard: the platform focus leaves this process, the release goes
      // there, then the browser window gets the focus back.
      QWindowSystemInterface::handleFocusWindowChanged(nullptr, Qt::ActiveWindowFocusReason);
      QWindowSystemInterface::flushWindowSystemEvents();
      QVERIFY(QTest::qWaitFor([] { return QGuiApplication::focusWindow() == nullptr; }, 2000));
      s.top->activateWindow();
      QVERIFY(QTest::qWaitFor([&] { return QGuiApplication::focusWindow() != nullptr; }, 2000));
    }
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(QTest::qWaitFor([&] { return countEvents(s.client.out, ev("kb-enter")) == 2; }, 5000));
    send(s.page, QEvent::KeyPress, w, Qt::NoModifier);
    send(s.page, QEvent::KeyRelease, w, Qt::NoModifier);
    // Then Shift+W: the modifiers event Shift causes carries the seat's
    // whole modifier state, so a stale Ctrl would show up there.
    send(s.page, QEvent::KeyPress, shift, Qt::ShiftModifier);
    send(s.page, QEvent::KeyPress, W, Qt::ShiftModifier);
    send(s.page, QEvent::KeyRelease, W, Qt::ShiftModifier);
    send(s.page, QEvent::KeyRelease, shift, Qt::NoModifier);
    // Everything the client saw after the leave (Qt sends the modifiers of
    // an enter just before the enter itself).
    auto afterLeave = [&] {
      QList<QJsonObject> after;
      bool left = false;
      for (const QJsonObject &e : readEvents(s.client.out)) {
        if (e.value("ev").toString() == "kb-leave") left = true;
        else if (left && e.value("ev").toString().startsWith(QLatin1String("kb-"))) after.append(e);
      }
      return after;
    };
    auto releases = [](const QList<QJsonObject> &events) {
      int n = 0;
      for (const QJsonObject &e : events)
        if (e.value("ev").toString() == "kb-key" && e.value("state").toInt() == 0) ++n;
      return n;
    };
    QVERIFY(QTest::qWaitFor([&] { return releases(afterLeave()) >= 3; }, 5000));  // w, W, Shift
    QTest::qWait(50);
    const QList<QJsonObject> after = afterLeave();
    QVERIFY(!after.isEmpty());
    qInfo().noquote() << "after refocus:" << QJsonDocument(QJsonArray::fromVariantList([&] {
                           QVariantList l;
                           for (const QJsonObject &e : after) l.append(e.toVariantMap());
                           return l;
                         }())).toJson(QJsonDocument::Compact);
    for (const QJsonObject &e : after)
      if (e.value("ev").toString() == "kb-enter") QCOMPARE(e.value("count").toInt(), 0);  // no stale pressed key
    constexpr int kControlMask = 4;  // xkb's Control modifier bit in the seat's default keymap
    bool sawShift = false;
    int keys = 0;
    for (const QJsonObject &e : after) {
      const int depressed = e.value("depressed").toInt();
      if (e.value("ev").toString() == "kb-modifiers") {
        QVERIFY2(!(depressed & kControlMask), "stale Ctrl in the seat's modifier state");
        if (depressed) sawShift = true;
      }
      if (e.value("ev").toString() == "kb-key" && keys++ < 2)
        QCOMPARE(depressed, 0);  // the first w press/release: a plain w, not Ctrl+W
    }
    QVERIFY(sawShift);  // the probe itself reached the client
    finish(s);
  }

  // [GATE 1] Before the client acked a page configure nothing is presented,
  // no keyboard focus is given and no key or click reaches it. A focus
  // request made meanwhile stays pending and completes when the gate opens
  // (row "pending-completes"), or is dropped if the intent changed (row
  // "intent-dropped"). Keys typed while closed are never delivered, and not
  // replayed later.
  void keysBeforeConfigureAckNeverDelivered_data() {
    QTest::addColumn<bool>("intentKept");
    QTest::newRow("pending-completes") << true;
    QTest::newRow("intent-dropped") << false;
  }
  void keysBeforeConfigureAckNeverDelivered() {
    QFETCH(bool, intentKept);
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString tag = newTag("hold");
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag),
                                                     QStringLiteral("--keyboard"), QStringLiteral("--hold-ack")});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QVERIFY2(showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("win-1")}, &why), qPrintable(why));
    go(s.client);
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(waitEvent(s.client.out, ev("configure-held")));
    QVERIFY(QTest::qWaitFor([&] { return s.page->hasSurface(); }, 5000));
    QVERIFY(!s.page->isPresentable());
    QVERIFY(!s.page->focusEmbedded());  // pending
    QVERIFY(!s.page->ownsKeyboardFocus());
    nativeKey(s.page, QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, 38, 0, QStringLiteral("a"));
    nativeKey(s.page, QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier, 38, 0, QStringLiteral("a"));
    QTest::mouseClick(s.page, Qt::LeftButton, {}, QPoint(100, 100));
    QVERIFY(presentAgain(s.page));
    QCOMPARE(pixelAt(s.page->presentedFrame(), {100, 100}), kBlack);  // committed, not presented
    QCOMPARE(s.page->inspect().value(QStringLiteral("gate")).toString(), QStringLiteral("closed"));
    if (!intentKept) s.page->focusQt(s.top.get());
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("ack"), &ok));
    QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return s.page->isPresentable(); }, 5000));
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    if (intentKept) {
      QVERIFY(QTest::qWaitFor([&] { return s.page->ownsKeyboardFocus(); }, 5000));
    } else {
      QTest::qWait(100);
      QVERIFY(!s.page->ownsKeyboardFocus());  // the dropped request did not come back
      QCOMPARE(countEvents(s.client.out, ev("kb-enter")), 0);
      QVERIFY(s.page->focusEmbedded());
    }
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    nativeKey(s.page, QEvent::KeyPress, Qt::Key_B, Qt::NoModifier, 56, 0, QStringLiteral("b"));
    nativeKey(s.page, QEvent::KeyRelease, Qt::Key_B, Qt::NoModifier, 56, 0, QStringLiteral("b"));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "kb-key" && e.value("key").toInt() == 48 && e.value("state").toInt() == 0;
    }));
    QCOMPARE(countEvents(s.client.out, ev("kb-enter")), 1);
    QCOMPARE(lastEvent(s.client.out, ev("kb-enter")).value("count").toInt(), 0);
    QCOMPARE(countEvents(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "kb-key" && e.value("key").toInt() == 30;
    }), 0);  // the A typed while closed: never delivered, never replayed
    finish(s);
  }

  // G1: a request made before the ack is dropped when Qt focus moves to the
  // chrome meanwhile: the ack then gives no enter and no `activated`; keys
  // typed (window-system path, to the focus widget) go to the chrome; a fresh
  // request after the ack works.
  void pendingFocusDroppedWhenChromeTakesFocus() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString tag = newTag("pend");
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag),
                                                     QStringLiteral("--keyboard"), QStringLiteral("--hold-ack")});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QVERIFY2(showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("win-1")}, &why), qPrintable(why));
    auto *chrome = new QLineEdit(s.top.get());  // e.g. the address field
    chrome->setGeometry(0, 0, 120, 24);
    chrome->show();
    go(s.client);
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(waitEvent(s.client.out, ev("configure-held")));
    QVERIFY(!s.page->focusEmbedded());  // pending
    QVERIFY(s.page->hasPendingFocus());
    // The user clicks into the address field before the host acked.
    s.top->activateWindow();
    chrome->setFocus();
    QVERIFY(QTest::qWaitFor([&] { return QGuiApplication::focusObject() == chrome; }, 2000));
    QVERIFY(QTest::qWaitFor([&] { return !s.page->hasPendingFocus(); }, 2000));  // dropped by the focus change
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("ack"), &ok));
    QVERIFY(QTest::qWaitFor([&] { return s.page->isPresentable(); }, 5000));
    QTest::qWait(150);
    QVERIFY(!s.page->ownsKeyboardFocus());
    QVERIFY(!s.page->lastConfigureActivated());
    QCOMPARE(countEvents(s.client.out, ev("kb-enter")), 0);
    nativeKey(s.top->windowHandle(), QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, 53, 0, QStringLiteral("x"));
    nativeKey(s.top->windowHandle(), QEvent::KeyRelease, Qt::Key_X, Qt::NoModifier, 53, 0, QStringLiteral("x"));
    QVERIFY(QTest::qWaitFor([&] { return chrome->text() == QLatin1String("x"); }, 2000));
    QCOMPARE(countEvents(s.client.out, ev("kb-key")), 0);
    // A fresh request after the ack works.
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    QVERIFY(QTest::qWaitFor([&] { return s.page->lastConfigureActivated(); }, 2000));
    finish(s);
  }

  // Item 4a: a keymap change re-enters with the CURRENT keyboard state: a
  // Ctrl held at enter and released during the visit is not resurrected; a
  // Caps Lock toggled during the visit stays on.
  void keymapChangeKeepsCurrentState() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    nativeKey(s.top->windowHandle(), QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier, 37);
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    QCOMPARE(lastEvent(s.client.out, ev("kb-enter")).value("count").toInt(), 1);
    nativeKey(s.page, QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier, 37);
    nativeKey(s.page, QEvent::KeyPress, Qt::Key_CapsLock, Qt::NoModifier, 66);
    nativeKey(s.page, QEvent::KeyRelease, Qt::Key_CapsLock, Qt::NoModifier, 66);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "kb-key" && e.value("key").toInt() == 58 && e.value("state").toInt() == 0;
    }));
    xkb_context *context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    const xkb_rule_names names{nullptr, nullptr, "de", nullptr, nullptr};
    xkb_keymap *keymap = xkb_keymap_new_from_names(context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    char *text = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    const QByteArray german(text);
    std::free(text);
    xkb_keymap_unref(keymap);
    xkb_context_unref(context);
    QString why;
    QVERIFY2(s.compositor->seatKeyboard()->setKeymapText(german, &why), qPrintable(why));
    s.compositor->scheduleFlush();
    QVERIFY(QTest::qWaitFor([&] { return countEvents(s.client.out, ev("kb-enter")) == 2; }, 5000));
    QCOMPARE(lastEvent(s.client.out, ev("kb-enter")).value("count").toInt(), 0);  // Ctrl stays released
    QJsonObject mods;
    bool second = false;
    int enters = 0;
    for (const QJsonObject &e : readEvents(s.client.out)) {
      if (e.value("ev").toString() == "kb-enter") second = ++enters == 2;
      else if (second && mods.isEmpty() && e.value("ev").toString() == "kb-modifiers") mods = e;
    }
    qInfo() << "after the keymap change:" << mods;
    QCOMPARE(mods.value("depressed").toInt(), 0);
    QVERIFY(mods.value("locked").toInt() & 2);  // Caps Lock still on
    finish(s);
  }

  // Item 4b: one held-key picture per browser window, shared by its pages:
  // Ctrl+Tab from page A to page B, Ctrl released in B, then a click into A
  // must not report Ctrl held.
  void heldKeysSharedByPagesOfOneWindow() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    s.top = std::make_unique<QWidget>();
    s.top->resize(800, 300);
    struct Side {
      Client client;
      GeckoWaylandPageWindow *page = nullptr;
      QWidget *container = nullptr;
    };
    Side sides[2];
    for (int i = 0; i < 2; ++i) {
      const QString tag = newTag(i ? "pageb" : "pagea");
      sides[i].client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag),
                                                              QStringLiteral("--keyboard")});
      const qint64 pid = sides[i].client.pid();
      QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
      sides[i].page = s.compositor->expectSurface(SurfaceBinding{pid, tag, 1, QStringLiteral("win-%1").arg(i)}, &why);
      QVERIFY2(sides[i].page, qPrintable(why));
      sides[i].container = QWidget::createWindowContainer(sides[i].page, s.top.get());
      sides[i].container->setGeometry(400 * i, 0, 400, 300);
    }
    s.top->show();
    QVERIFY(QTest::qWaitForWindowExposed(s.top.get()));
    for (Side &side : sides) {
      QVERIFY(QTest::qWaitFor([&] { return side.page->isExposed(); }, 5000));
      go(side.client);
      QVERIFY(waitEvent(side.client.out, ev("kb-bound")));
      QVERIFY(QTest::qWaitFor([&] { return side.page->isPresentable(); }, 5000));
    }
    GeckoWaylandPageWindow *a = sides[0].page, *b = sides[1].page;
    QVERIFY(a->focusEmbedded());
    QVERIFY(waitEvent(sides[0].client.out, ev("kb-enter")));
    nativeKey(a, QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier, 37);
    nativeKey(a, QEvent::KeyPress, Qt::Key_Tab, Qt::ControlModifier, 23);
    nativeKey(a, QEvent::KeyRelease, Qt::Key_Tab, Qt::ControlModifier, 23);
    // Ctrl+Tab: the browser shows page B while Ctrl is still held.
    QVERIFY(b->focusEmbedded());
    QVERIFY(waitEvent(sides[1].client.out, ev("kb-enter")));
    QCOMPARE(lastEvent(sides[1].client.out, ev("kb-enter")).value("count").toInt(), 1);  // Ctrl held into B
    nativeKey(b, QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier, 37);  // released in B
    QVERIFY(waitEvent(sides[1].client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "kb-key" && e.value("key").toInt() == 29 && e.value("state").toInt() == 0;
    }));
    QVERIFY(a->focusEmbedded());  // the click back into A
    QVERIFY(QTest::qWaitFor([&] { return countEvents(sides[0].client.out, ev("kb-enter")) == 2; }, 5000));
    QCOMPARE(lastEvent(sides[0].client.out, ev("kb-enter")).value("count").toInt(), 0);  // not held any more
    for (Side &side : sides) {
      stop(side.client);
    }
    finish(s);
  }

  // Item 5: an interactive resize sends a configure per step; the commits
  // in between are answers in progress and never add up to a lost-ack failure.
  void resizeNeverTripsLostAck() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString tag = newTag("rsz");
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag),
                                                     QStringLiteral("--hold-ack")});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QVERIFY2(showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("win-1")}, &why), qPrintable(why));
    s.page->setAckTimeout(0);
    QSignalSpy failed(s.page, &GeckoWaylandPageWindow::presentationFailed);
    go(s.client);
    QVERIFY(waitEvent(s.client.out, ev("configure-held")));
    bool ok = false;
    for (int step = 0; step < 4; ++step) {
      QVERIFY(runStep(s.client, QStringLiteral("spam-commits 100"), &ok));  // 400 in all, 120 is the limit
      const int configures = s.page->configuresSent();
      s.top->resize(400 - 20 * (step + 1), 300);
      s.container->resize(400 - 20 * (step + 1), 300);
      QVERIFY(QTest::qWaitFor([&] { return s.page->configuresSent() > configures; }, 2000));
    }
    QTest::qWait(100);
    QCOMPARE(failed.count(), 0);
    QCOMPARE(s.page->inspect().value(QStringLiteral("gate")).toString(), QStringLiteral("closed"));
    QVERIFY(runStep(s.client, QStringLiteral("ack"), &ok));
    QVERIFY(QTest::qWaitFor([&] { return s.page->isPresentable(); }, 5000));
    finish(s);
  }

  // G2: every content frame records what it was composed from; a commit of
  // another size than the page is counted (clipped/padded composition) and
  // marked in the frame.
  void misSizedCommitIsRecorded() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red")));
    QVERIFY(presentAgain(s.page));
    QImage frame = s.page->presentedFrame();
    QCOMPARE(frame.text(QStringLiteral("dngSized")), QStringLiteral("1"));
    QCOMPARE(frame.text(QStringLiteral("dngWindowGeometry")), QStringLiteral("400x300"));
    QCOMPARE(s.page->misSizedFrames(), 0);
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("commit-size 300 200 green"), &ok));  // ignores the page size
    QVERIFY(QTest::qWaitFor([&] { return s.page->misSizedFrames() > 0; }, 3000));
    frame = s.page->presentedFrame();
    QCOMPARE(frame.text(QStringLiteral("dngSized")), QStringLiteral("0"));
    QCOMPARE(frame.text(QStringLiteral("dngRootSize")), QStringLiteral("300x200"));
    QCOMPARE(frame.text(QStringLiteral("dngPageSize")), QStringLiteral("400x300"));
    finish(s);
  }

  // Item 6: a client that never acks the page configure gets an explicit
  // failure instead of a page that stays black: after a bounded wait started
  // when the page is presented, or at once when it keeps committing.
  void lostConfigureAckFailsExplicitly_data() {
    QTest::addColumn<bool>("byTimeout");
    QTest::newRow("bounded-wait") << true;
    QTest::newRow("commits-without-ack") << false;
  }
  void lostConfigureAckFailsExplicitly() {
    QFETCH(bool, byTimeout);
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString tag = newTag("lost");
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag),
                                                     QStringLiteral("--hold-ack")});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QVERIFY2(showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("win-1")}, &why), qPrintable(why));
    s.page->setAckTimeout(byTimeout ? 300 : 0);
    QSignalSpy failed(s.page, &GeckoWaylandPageWindow::presentationFailed);
    go(s.client);
    QVERIFY(waitEvent(s.client.out, ev("configure-held")));
    if (!byTimeout) {
      bool spammed = false;
      QVERIFY(runStep(s.client, QStringLiteral("spam-commits 130"), &spammed));
    }
    QVERIFY(failed.wait(3000) || !failed.isEmpty());
    qInfo() << "presentation failed:" << failed.first().value(0).toString();
    QCOMPARE(s.page->inspect().value(QStringLiteral("gate")).toString(), QStringLiteral("failed"));
    QVERIFY(!s.page->focusEmbedded());
    QVERIFY(presentAgain(s.page));
    QCOMPARE(pixelAt(s.page->presentedFrame(), {100, 100}), kBlack);
    // Recoverable: presented again (the retry), the page asks again; an ack
    // now opens the gate.
    const int configures = s.page->configuresSent();
    s.page->setAckTimeout(10000);
    s.container->hide();
    QVERIFY(QTest::qWaitFor([&] { return !s.page->isExposed(); }, 2000));
    s.container->show();
    QVERIFY(QTest::qWaitFor([&] { return s.page->isExposed(); }, 2000));
    QCOMPARE(s.page->inspect().value(QStringLiteral("gate")).toString(), QStringLiteral("closed"));
    QVERIFY(s.page->configuresSent() > configures);
    bool ok = false;
    QVERIFY(QTest::qWaitFor([&] { return countEvents(s.client.out, ev("configure-held")) >= 2; }, 5000));
    QVERIFY(runStep(s.client, QStringLiteral("ack"), &ok));
    QVERIFY(QTest::qWaitFor([&] { return s.page->isPresentable(); }, 5000));
    finish(s);
  }

  // Item 4: the page enters with the real keyboard state: a modifier held
  // across the click into the page is held for the client (Ctrl+C is Ctrl+C);
  // Caps/Num Lock match; a key released while the page was not focused is
  // not reported as held.
  void keyboardStateAtFocusIn_data() {
    QTest::addColumn<QString>("scenario");
    QTest::newRow("ctrl-held") << QStringLiteral("ctrl-held");
    QTest::newRow("locks-on") << QStringLiteral("locks-on");
    QTest::newRow("released-while-unfocused") << QStringLiteral("released-while-unfocused");
  }
  void keyboardStateAtFocusIn() {
    QFETCH(QString, scenario);
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QWindow *top = s.top->windowHandle();
    auto enters = [&] { return countEvents(s.client.out, ev("kb-enter")); };
    auto modifiersAfterLastEnter = [&] {
      QJsonObject mods;
      bool entered = false;
      for (const QJsonObject &e : readEvents(s.client.out)) {
        if (e.value("ev").toString() == "kb-enter") entered = true, mods = {};
        else if (entered && e.value("ev").toString() == "kb-modifiers" && mods.isEmpty()) mods = e;
      }
      return mods;
    };
    if (scenario == QLatin1String("ctrl-held")) {
      nativeKey(top, QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier, 37);
      QVERIFY(s.page->focusEmbedded());
      QVERIFY(QTest::qWaitFor([&] { return enters() == 1 && !modifiersAfterLastEnter().isEmpty(); }, 5000));
      const QJsonObject enter = lastEvent(s.client.out, ev("kb-enter"));
      QCOMPARE(enter.value("count").toInt(), 1);
      QCOMPARE(enter.value("keys").toArray().first().toInt(), 29);  // KEY_LEFTCTRL
      QVERIFY(modifiersAfterLastEnter().value("depressed").toInt() & 4);
      nativeKey(s.page, QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier, 54, 0, QStringLiteral("\x03"));
      nativeKey(s.page, QEvent::KeyRelease, Qt::Key_C, Qt::ControlModifier, 54, 0, QStringLiteral("\x03"));
      QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
        return e.value("ev").toString() == "kb-key" && e.value("key").toInt() == 46 && e.value("state").toInt() == 1 &&
               (e.value("depressed").toInt() & 4);
      }));  // Ctrl+C
      nativeKey(s.page, QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier, 37);
      QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
        return e.value("ev").toString() == "kb-key" && e.value("key").toInt() == 29 && e.value("state").toInt() == 0;
      }));  // the held Ctrl's release reaches the client
    } else if (scenario == QLatin1String("locks-on")) {
      // The browser window's last key event says Caps Lock (0x02) and Num
      // Lock (Mod2, 0x10) are on.
      // Delivered as a QKeyEvent to the window: Qt 6.12's offscreen QPA path
      // (QWindowSystemInterface) drops nativeModifiers, xcb sets them.
      for (QEvent::Type type : {QEvent::KeyPress, QEvent::KeyRelease}) {
        QKeyEvent key(type, Qt::Key_X, Qt::NoModifier, 53, 0, 0x12, QStringLiteral("X"));
        QCoreApplication::sendEvent(top, &key);
      }
      QVERIFY(s.page->focusEmbedded());
      QVERIFY(QTest::qWaitFor([&] { return enters() == 1 && !modifiersAfterLastEnter().isEmpty(); }, 5000));
      const int locked = modifiersAfterLastEnter().value("locked").toInt();
      qInfo() << "locked mods at focus-in" << locked;
      QVERIFY(locked & 2);   // Lock
      QVERIFY(locked & 16);  // Mod2 (NumLock)
      QCOMPARE(lastEvent(s.client.out, ev("kb-enter")).value("count").toInt(), 0);
    } else {
      nativeKey(top, QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier, 37);
      QVERIFY(s.page->focusEmbedded());
      QVERIFY(QTest::qWaitFor([&] { return enters() == 1; }, 5000));
      QCOMPARE(lastEvent(s.client.out, ev("kb-enter")).value("count").toInt(), 1);
      s.page->focusQt(s.top.get());
      QVERIFY(waitEvent(s.client.out, ev("kb-leave")));
      nativeKey(top, QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier, 37);  // released in the chrome
      QVERIFY(s.page->focusEmbedded());
      QVERIFY(QTest::qWaitFor([&] { return enters() == 2 && !modifiersAfterLastEnter().isEmpty(); }, 5000));
      QCOMPARE(lastEvent(s.client.out, ev("kb-enter")).value("count").toInt(), 0);
      QCOMPARE(modifiersAfterLastEnter().value("depressed").toInt(), 0);
    }
    finish(s);
  }

  // Items 8/9: per-client caps of the seat, keyboard, touch, decoration
  // manager and decoration objects. Over a cap is fatal for that client by
  // design (README "Caps"); decorations are tied to their surface, so a
  // client that creates and destroys surfaces never reaches the live cap.
  void seatAndDecorationCaps_data() {
    QTest::addColumn<QString>("step");
    QTest::addColumn<bool>("survives");
    QTest::newRow("seats") << QStringLiteral("many-seats") << false;
    QTest::newRow("keyboards") << QStringLiteral("many-keyboards") << false;
    QTest::newRow("touches") << QStringLiteral("many-touches") << false;
    QTest::newRow("kde-managers") << QStringLiteral("many-kde-managers") << false;
    QTest::newRow("kde-live-65") << QStringLiteral("kde-live 65") << false;
    QTest::newRow("kde-churn-100") << QStringLiteral("kde-churn 100") << true;
    QTest::newRow("kde-twice") << QStringLiteral("kde-twice 3") << true;
  }
  void seatAndDecorationCaps() {
    QFETCH(QString, step);
    QFETCH(bool, survives);
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    bool ok = false;
    runStep(s.client, step, &ok, 8000);
    if (survives) {
      QVERIFY(ok);
      QVERIFY(runStep(s.client, QStringLiteral("commit"), &ok));  // still served
      QCOMPARE(s.client.process->state(), QProcess::Running);
      QVERIFY(s.page->hasSurface());
    } else {
      QVERIFY(QTest::qWaitFor([&] { return s.client.process->state() == QProcess::NotRunning; }, 5000));
      QVERIFY(QTest::qWaitFor([&] { return !s.page->hasSurface(); }, 5000));
    }
    finish(s);
  }

  // Item 9: the focused client is killed: no leave is sent to the dead
  // surface, the seat drops the focus, and the compositor keeps serving.
  void focusedClientKilled() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    s.client.process->kill();  // SIGKILL: the client vanishes mid-session
    s.client.process->waitForFinished(3000);
    QVERIFY(QTest::qWaitFor([&] { return !s.page->hasSurface(); }, 5000));
    QVERIFY(!s.page->ownsKeyboardFocus());
    QVERIFY(s.compositor->seatKeyboard()->focus() == nullptr);
    QVERIFY(s.compositor->isRunning());
    // A key for the gone page goes nowhere; a new client of a new host is served.
    nativeKey(s.page, QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, 38, 0, QStringLiteral("a"));
    nativeKey(s.page, QEvent::KeyRelease, Qt::Key_A, Qt::NoModifier, 38, 0, QStringLiteral("a"));
    const QString tag = newTag("after");
    Client next = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:green").arg(tag),
                                                       QStringLiteral("--keyboard")});
    QString why;
    QVERIFY2(s.compositor->registerHost(next.pid(), startTimeOf(next.pid()), 1, &why), qPrintable(why));
    GeckoWaylandPageWindow *page = showExtraPage(s, SurfaceBinding{next.pid(), tag, 1, QStringLiteral("win-2")}, &why);
    QVERIFY2(page, qPrintable(why));
    go(next);
    QVERIFY(QTest::qWaitFor([&] { return page->isPresentable(); }, 5000));
    QVERIFY(waitEvent(next.out, ev("kb-bound")));
    QVERIFY(page->focusEmbedded());
    QVERIFY(waitEvent(next.out, ev("kb-enter")));
    s.extraClients.push_back(std::move(next));
    finish(s);
  }

  // Item 9: no selection ever crosses clients: client A holds a selection;
  // client B (with a data-device listener that would record any offer) gets
  // the keyboard — when a real compositor sends the selection offer — and
  // no offer arrives at either client.
  // One page's selection never reaches another client. With the brokered
  // clipboard the focused page is offered the desktop clipboard only: what
  // an unfocused page copied is never read, so it can neither be offered
  // nor reach the desktop.
  void selectionNeverOfferedToAnotherClient() {
    QGuiApplication::clipboard()->setText(QStringLiteral("Desktop-X"));
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("empty-selection"), &ok));
    QVERIFY(runStep(s.client, QStringLiteral("copy A-secret"), &ok));
    QVERIFY(ok);
    const QString tag = newTag("peer");
    Client peer = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:green").arg(tag),
                                                       QStringLiteral("--keyboard")});
    QString why;
    QVERIFY2(s.compositor->registerHost(peer.pid(), startTimeOf(peer.pid()), 1, &why), qPrintable(why));
    GeckoWaylandPageWindow *page = showExtraPage(s, SurfaceBinding{peer.pid(), tag, 1, QStringLiteral("win-2")}, &why);
    QVERIFY2(page, qPrintable(why));
    go(peer);
    QVERIFY(QTest::qWaitFor([&] { return page->isPresentable(); }, 5000));
    QVERIFY(waitEvent(peer.out, ev("kb-bound")));
    QVERIFY(runStep(peer, QStringLiteral("empty-selection"), &ok));
    QVERIFY(page->focusEmbedded());
    QVERIFY(waitEvent(peer.out, ev("kb-enter")));
    QVERIFY(runStep(peer, QStringLiteral("commit"), &ok));  // a round trip after the enter
    // The peer has the keyboard: it is offered the desktop's text, never A's.
    QVERIFY(runStep(peer, QStringLiteral("paste"), &ok)); QVERIFY(ok);
    QCOMPARE(lastEvent(peer.out, ev("pasted")).value("text").toString(), QStringLiteral("Desktop-X"));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, ev("kb-enter")));
    QVERIFY(runStep(s.client, QStringLiteral("commit"), &ok));
    // A's own (unfocused) selection was never read and never published.
    QCOMPARE(countEvents(s.client.out, ev("source-send")), 0);
    QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("Desktop-X"));
    QCOMPARE(countEvents(peer.out, [](const QJsonObject &e) {
               return e.value("ev").toString() == "pasted" && e.value("text").toString().contains("A-secret");
             }),
             0);
    s.extraClients.push_back(std::move(peer));
    finish(s);
  }

  // Item 12: no key reaches a hidden page's client.
  void keyboardNotDeliveredWhileHidden() {
    Session s;
    QVERIFY(mapClient(s));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && e.value("in").toBool();
    }));
    s.container->hide();
    QVERIFY(QTest::qWaitFor([&] { return !s.page->isExposed(); }, 2000));
    QVERIFY(!s.page->ownsKeyboardFocus());
    QVERIFY(!s.page->lastConfigureActivated());
    QVERIFY(!s.page->focusEmbedded());  // refused while hidden
    QTest::keyClick(s.page, Qt::Key_K);  // suppressed
    s.container->show();
    QVERIFY(QTest::qWaitFor([&] { return s.page->isExposed(); }, 2000));
    QVERIFY(s.page->focusEmbedded());
    QTest::keyClick(s.page, Qt::Key_M);  // marker
    QVERIFY(waitEvent(s.client.out, keyEv(Qt::Key_M, "release")));
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_K)), 0);
    finish(s);
  }

  // Item 8 + 12: two pages at once; the page that loses the keyboard to the
  // other drops `activated`, and its client gets no key meanwhile.
  void twoPagesFocusMovesActivated() {
    Session s;
    QVERIFY(mapClient(s));
    const QString tagB = newTag("pageb");
    Client clientB = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST ") + tagB);
    QString why;
    QVERIFY2(s.compositor->registerHost(clientB.pid(), startTimeOf(clientB.pid()), 1, &why), qPrintable(why));
    GeckoWaylandPageWindow *pageB = showExtraPage(s, SurfaceBinding{clientB.pid(), tagB, 1, QStringLiteral("win-b")}, &why);
    QVERIFY2(pageB, qPrintable(why));
    go(clientB);
    // Both present their own content at the same time.
    QVERIFY(waitQuadrants(s.page, QSize(400, 300)));
    QVERIFY(waitQuadrants(pageB, QSize(400, 300)));

    QVERIFY(s.page->focusEmbedded());
    QVERIFY(s.page->lastConfigureActivated());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && e.value("in").toBool();
    }));
    const int configuresA = s.page->configuresSent();
    QVERIFY(pageB->focusEmbedded());
    QVERIFY(!s.page->ownsKeyboardFocus());
    QVERIFY2(!s.page->lastConfigureActivated(), "page A still configured activated");
    QVERIFY(s.page->configuresSent() > configuresA);
    QVERIFY(pageB->lastConfigureActivated());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "focus" && !e.value("in").toBool();
    }));
    QTest::keyClick(s.page, Qt::Key_X);  // page A does not hold the keyboard
    QTest::keyClick(pageB, Qt::Key_Y);   // marker for B
    QVERIFY(waitEvent(clientB.out, keyEv(Qt::Key_Y, "release")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(!pageB->lastConfigureActivated());
    QTest::keyClick(s.page, Qt::Key_Z);  // marker for A
    QVERIFY(waitEvent(s.client.out, keyEv(Qt::Key_Z, "release")));
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_X)), 0);
    QCOMPARE(countEvents(clientB.out, keyEv(Qt::Key_X)), 0);
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_Y)), 0);
    s.extraClients.push_back(std::move(clientB));
    finish(s);
  }

  // --- refusals -------------------------------------------------------------
  void unregisteredClientRefusedBeforeSurface() {
    Session s;
    QVERIFY(mapClient(s));
    QSignalSpy refused(s.compositor.get(), &GeckoWaylandCompositor::clientRefused);
    Client stranger = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST strangerTag1"));
    const qint64 strangerPid = stranger.pid();
    go(stranger);
    QVERIFY(refused.wait(5000));
    QCOMPARE(refused.first().at(0).toLongLong(), strangerPid);
    qInfo() << "refusal:" << refused.first().at(1).toString();
    QVERIFY(exits(stranger));
    QVERIFY(stranger.process->exitCode() != 0 || stranger.process->exitStatus() != QProcess::NormalExit);
    QVERIFY(!surfaceClientPids_.contains(strangerPid));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("refused")).toInt(), 1);
    QVERIFY(countEvents(stranger.out, ev("paint")) == 0);
    finish(s);
  }

  // Item 12: with the disconnect deferred (test hook), a connected, refused
  // client lists its registry and sees no global at all.
  void refusedClientRegistryIsEmpty() {
    Session s;
    QVERIFY(mapClient(s));
    s.compositor->setRefusalGraceForTesting(2000);
    QSignalSpy refused(s.compositor.get(), &GeckoWaylandCompositor::clientRefused);
    Client stranger = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--registry-only")});
    go(stranger);
    QVERIFY(refused.wait(5000));
    QVERIFY(waitEvent(stranger.out, ev("globals")));
    const QJsonObject globals = lastEvent(stranger.out, ev("globals"));
    QCOMPARE(globals.value("count").toInt(), 0);
    QCOMPARE(countEvents(stranger.out, ev("global")), 0);
    const QJsonObject counters = s.compositor->counters();
    QVERIFY(counters.value(QStringLiteral("filterCallsUnadmitted")).toInt() > 0);
    QCOMPARE(counters.value(QStringLiteral("globalsShownUnadmitted")).toInt(), 0);
    // ... and the deferred disconnect still happens.
    QVERIFY(waitEvent(stranger.out, ev("disconnected"), 5000));
    QVERIFY(exits(stranger));
    finish(s);
  }

  void descendantAdmittedUnlessHostOnly() {
    for (const AdmissionPolicy policy : {AdmissionPolicy::HostOrDescendant, AdmissionPolicy::HostProcessOnly}) {
      for (const bool explicitPolicy : {true, false}) {
        if (!explicitPolicy && policy == AdmissionPolicy::HostOrDescendant) continue;
        // explicitPolicy false: the default options must refuse the child.
        Session s;
        QString why;
        QVERIFY2(startCompositor(s, &why,
                                 [policy, explicitPolicy](GeckoWaylandCompositor::Options &o) {
                                   if (explicitPolicy) o.policy = policy;
                                 }),
                 qPrintable(why));
        const QString tag = newTag("fork");
        s.client = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST ") + tag,
                               {QStringLiteral("--fork-child")});
        const qint64 wrapper = s.client.pid();
        QVERIFY2(s.compositor->registerHost(wrapper, startTimeOf(wrapper), 1, &why), qPrintable(why));
        QVERIFY(showPage(s, SurfaceBinding{wrapper, tag, 1, QStringLiteral("w")}, &why));
        QSignalSpy admitted(s.compositor.get(), &GeckoWaylandCompositor::clientAdmitted);
        QSignalSpy refused(s.compositor.get(), &GeckoWaylandCompositor::clientRefused);
        go(s.client);
        if (policy == AdmissionPolicy::HostOrDescendant) {
          QVERIFY(admitted.wait(5000));
          QVERIFY(admitted.first().at(0).toLongLong() != wrapper);
          QCOMPARE(admitted.first().at(1).toLongLong(), wrapper);
          QVERIFY(QTest::qWaitFor([&] { return s.page->hasSurface(); }, 5000));
          QVERIFY(waitEvent(s.client.out, [wrapper](const QJsonObject &e) {
            return e.value("ev").toString() == "start" && e.value("ppid").toInteger() == wrapper;
          }));
        } else {
          QVERIFY(refused.wait(5000));
          QVERIFY2(refused.first().at(1).toString().contains(QLatin1String("not a registered host")),
                   qPrintable(refused.first().at(1).toString()));
          QCOMPARE(admitted.count(), 0);
        }
        finish(s);
      }
    }
  }

  void duplicateAndUnknownTagsRefused() {
    Session s;
    QVERIFY(mapClient(s));
    QSignalSpy refused(s.compositor.get(), &GeckoWaylandCompositor::surfaceRefused);
    // A second registered host process claiming the bound tag.
    Client twin = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST ") + s.binding.tag);
    QString why;
    QVERIFY2(s.compositor->registerHost(twin.pid(), startTimeOf(twin.pid()), 1, &why), qPrintable(why));
    go(twin);
    QVERIFY(refused.wait(5000));
    QCOMPARE(refused.last().at(2).toString(), QStringLiteral("duplicate tag"));
    // An unknown tag.
    Client unknown = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST neverIssuedTag"));
    QVERIFY2(s.compositor->registerHost(unknown.pid(), startTimeOf(unknown.pid()), 1, &why), qPrintable(why));
    go(unknown);
    QVERIFY(refused.wait(5000));
    QCOMPARE(refused.last().at(2).toString(), QStringLiteral("unknown tag"));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("surfacesRefused")).toInt(), 2);
    QVERIFY(s.page->hasSurface());  // the original binding is untouched
    s.extraClients.push_back(std::move(twin));
    s.extraClients.push_back(std::move(unknown));
    finish(s);
  }

  // Item 12: a client of host B cannot claim a tag issued for host A.
  void tagOfAnotherHostRefused() {
    Session s;
    QVERIFY(mapClient(s));
    const QString tagA2 = newTag("hosta");
    QString why;
    GeckoWaylandPageWindow *pageA2 =
        s.compositor->expectSurface(SurfaceBinding{s.client.pid(), tagA2, 1, QStringLiteral("win-a2")}, &why);
    QVERIFY2(pageA2, qPrintable(why));
    QSignalSpy refused(s.compositor.get(), &GeckoWaylandCompositor::surfaceRefused);
    Client other = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:blue").arg(tagA2)});
    QVERIFY2(s.compositor->registerHost(other.pid(), startTimeOf(other.pid()), 1, &why), qPrintable(why));
    go(other);
    QVERIFY(refused.wait(5000));
    QCOMPARE(refused.last().at(0).toLongLong(), other.pid());
    QCOMPARE(refused.last().at(2).toString(), QStringLiteral("tag belongs to another host"));
    QVERIFY(!pageA2->hasSurface());
    QVERIFY(s.page->hasSurface());
    delete pageA2;
    s.extraClients.push_back(std::move(other));
    finish(s);
  }

  void staleGenerationRefused() {
    Session s;
    QVERIFY(mapClient(s));
    QSignalSpy lost(s.compositor.get(), &GeckoWaylandCompositor::surfaceLost);
    const qint64 pid = s.client.pid();
    QString why;
    QVERIFY(!s.compositor->registerHost(pid, startTimeOf(pid), 1, &why));  // not newer
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 2, &why), qPrintable(why));
    QVERIFY(lost.count() >= 1 || lost.wait(2000));
    QCOMPARE(lost.first().at(0).toULongLong(), quint64(1));
    QCOMPARE(lost.first().at(2).toString(), QStringLiteral("stale generation"));
    // The client was told: xdg_toplevel.close.
    QVERIFY2(waitEvent(s.client.out, [](const QJsonObject &e) {
               return e.value("ev").toString() == "close" && !e.value("child").toBool() && !e.value("popup").toBool();
             }),
             "the client never received xdg_toplevel.close");
    QVERIFY(!s.compositor->page(1, QStringLiteral("win-1"), &why));
    QCOMPARE(why, QStringLiteral("stale generation"));
    QVERIFY(!s.compositor->expectSurface(SurfaceBinding{pid, QStringLiteral("anotherTag01"), 1, QStringLiteral("w2")}, &why));
    QVERIFY2(why.contains(QLatin1String("stale generation")), qPrintable(why));
    QVERIFY(s.page->isStale());
    QVERIFY(!s.page->hasSurface());
    auto *fresh = s.compositor->expectSurface(SurfaceBinding{pid, QStringLiteral("anotherTag02"), 2, QStringLiteral("w2")}, &why);
    QVERIFY2(fresh, qPrintable(why));
    delete fresh;
    finish(s);
  }

  // Item 6: a connection admitted under generation 1 cannot claim a tag
  // issued for generation 2 of the same host.
  void olderGenerationConnectionCannotClaimNewerTag() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString tag = newTag("gen");
    s.client = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST ") + tag,
                           {QStringLiteral("--title-delay"), QStringLiteral("1500")});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QSignalSpy admitted(s.compositor.get(), &GeckoWaylandCompositor::clientAdmitted);
    QSignalSpy refused(s.compositor.get(), &GeckoWaylandCompositor::surfaceRefused);
    go(s.client);
    QVERIFY(admitted.wait(5000));
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 2, &why), qPrintable(why));
    QVERIFY(showPage(s, SurfaceBinding{pid, tag, 2, QStringLiteral("w")}, &why));
    QVERIFY(waitEvent(s.client.out, ev("titled"), 5000));
    QVERIFY(refused.count() >= 1 || refused.wait(3000));
    QVERIFY2(refused.last().at(2).toString().contains(QLatin1String("admitted under generation 1")),
             qPrintable(refused.last().at(2).toString()));
    QVERIFY(!s.page->hasSurface());
    QVERIFY(available_.isEmpty());
    finish(s);
  }

  void unregisterHostRevokesAndDisconnects() {
    Session s;
    QVERIFY(mapClient(s));
    QSignalSpy lost(s.compositor.get(), &GeckoWaylandCompositor::surfaceLost);
    QSignalSpy gone(s.compositor.get(), &GeckoWaylandCompositor::clientGone);
    const qint64 pid = s.client.pid();
    QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("disconnecting client .*host unregistered")));
    s.compositor->unregisterHost(pid);
    QVERIFY(lost.count() >= 1 || lost.wait(2000));
    QCOMPARE(lost.first().at(2).toString(), QStringLiteral("host unregistered"));
    QVERIFY(gone.count() >= 1 || gone.wait(5000));
    QCOMPARE(gone.first().at(0).toLongLong(), pid);
    QVERIFY(s.page->isStale());
    QVERIFY(!s.page->hasSurface());
    QCOMPARE(s.compositor->currentGeneration(pid), quint64(0));
    QString why;
    QVERIFY(!s.compositor->expectSurface(SurfaceBinding{pid, newTag(), 1, QStringLiteral("again")}, &why));
    QVERIFY2(why.contains(QLatin1String("not registered")), qPrintable(why));
    QVERIFY(exits(s.client));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clients")).toInt(), 0);
    finish(s);
  }

  // Item 12: a retitle after binding changes nothing.
  void retitleAfterBindKeepsBinding() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red")));
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    const QString tag2 = newTag("second");
    QString why;
    GeckoWaylandPageWindow *page2 = showExtraPage(s, SurfaceBinding{s.client.pid(), tag2, 1, QStringLiteral("win-2")}, &why);
    QVERIFY2(page2, qPrintable(why));
    const int refusedBefore = s.compositor->counters().value(QStringLiteral("surfacesRefused")).toInt();
    bool ok = false;
    QTest::ignoreMessage(QtInfoMsg, QRegularExpression(QStringLiteral("bound toplevel retitled")));
    QVERIFY(runStep(s.client, QStringLiteral("retitle 0 DNG-HOST ") + tag2, &ok));
    QVERIFY(ok);
    QVERIFY(presentAgain(s.page));
    QVERIFY(s.page->hasSurface());
    QVERIFY(!page2->hasSurface());
    QVERIFY(solid(s.page->presentedFrame(), QSize(400, 300), kRed));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("surfacesRefused")).toInt(), refusedBefore);
    QCOMPARE(available_.size(), 1);
    finish(s);
  }

  // Item 12: one client, two toplevels, two pages.
  void twoToplevelsFromOneClient() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString tag1 = newTag("one"), tag2 = newTag("two");
    s.client = spawnRaw(s.compositor->socketPath(),
                        {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag1),
                         QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:blue").arg(tag2)});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QVERIFY(showPage(s, SurfaceBinding{pid, tag1, 1, QStringLiteral("w1")}, &why));
    GeckoWaylandPageWindow *page2 = showExtraPage(s, SurfaceBinding{pid, tag2, 1, QStringLiteral("w2")}, &why);
    QVERIFY2(page2, qPrintable(why));
    go(s.client);
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    QVERIFY(QTest::qWaitFor([&] { return solid(page2->presentedFrame(), QSize(400, 300), kBlue); }, 5000));
    QCOMPARE(available_.size(), 2);
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clients")).toInt(), 1);
    finish(s);
  }

  void perHostClientLimit() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why, [](GeckoWaylandCompositor::Options &o) { o.maxClientsPerHost = 1; }), qPrintable(why));
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--registry-only"), QStringLiteral("--connections"),
                                                     QStringLiteral("2")});
    QVERIFY2(s.compositor->registerHost(s.client.pid(), startTimeOf(s.client.pid()), 1, &why), qPrintable(why));
    QSignalSpy refused(s.compositor.get(), &GeckoWaylandCompositor::clientRefused);
    go(s.client);
    QVERIFY(refused.wait(5000));
    QVERIFY2(refused.first().at(1).toString().contains(QLatin1String("already has 1 clients")),
             qPrintable(refused.first().at(1).toString()));
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "disconnected" && e.value("conn").toInt() == 1;
    }));
    QVERIFY(lastEvent(s.client.out, [](const QJsonObject &e) {
              return e.value("ev").toString() == "globals" && e.value("conn").toInt() == 0;
            }).value("count").toInt() > 0);
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clients")).toInt(), 1);
    // Pre-connected clients count against the same limit.
    QVERIFY2(s.compositor->registerHost(getpid(), startTimeOf(getpid()), 1, &why), qPrintable(why));
    QCOMPARE(s.compositor->createPreconnectedClient(s.client.pid(), &why), -1);  // host already at its limit
    QVERIFY2(why.contains(QLatin1String("already has 1 clients")), qPrintable(why));
    const int fd = s.compositor->createPreconnectedClient(getpid(), &why);
    QVERIFY2(fd >= 0, qPrintable(why));
    QCOMPARE(s.compositor->createPreconnectedClient(getpid(), &why), -1);
    QVERIFY2(why.contains(QLatin1String("already has 1 clients")), qPrintable(why));
    close(fd);
    finish(s);
  }

  // D7: a connection being disconnected still counts for its host until it
  // is really destroyed (here: unregisterHost disconnects on the next turn,
  // and the host is registered again at once).
  void disconnectingClientCountsUntilDestroyed() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why, [](GeckoWaylandCompositor::Options &o) { o.maxClientsPerHost = 1; }), qPrintable(why));
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--registry-only")});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QSignalSpy admitted(s.compositor.get(), &GeckoWaylandCompositor::clientAdmitted);
    QSignalSpy gone(s.compositor.get(), &GeckoWaylandCompositor::clientGone);
    go(s.client);
    QVERIFY(admitted.wait(5000));
    QVERIFY(waitEvent(s.client.out, ev("ready")));
    QTest::ignoreMessage(QtWarningMsg, QRegularExpression(QStringLiteral("disconnecting client .*host unregistered")));
    s.compositor->unregisterHost(pid);  // its connection is destroyed on the next turn
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clients")).toInt(), 1);  // not destroyed yet
    QCOMPARE(s.compositor->createPreconnectedClient(pid, &why), -1);
    QVERIFY2(why.contains(QLatin1String("already has 1 clients")), qPrintable(why));
    // The client sees its disconnect; then the slot is free again.
    QVERIFY(waitEvent(s.client.out, ev("disconnected")));
    QVERIFY(gone.count() >= 1 || gone.wait(5000));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("clients")).toInt(), 0);
    const int fd = s.compositor->createPreconnectedClient(pid, &why);
    QVERIFY2(fd >= 0, qPrintable(why));
    close(fd);
    finish(s);
  }

  void perClientSurfaceAndToplevelLimits() {
    for (const bool surfaces : {true, false}) {
      Session s;
      QString why;
      QVERIFY2(startCompositor(s, &why,
                               [](GeckoWaylandCompositor::Options &o) {
                                 o.maxSurfacesPerClient = 3;
                                 o.maxToplevelsPerClient = 1;
                               }),
               qPrintable(why));
      const QStringList args = surfaces ? QStringList{QStringLiteral("--surfaces"), QStringLiteral("5")}
                                        : QStringList{QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST a:red"),
                                                      QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST b:blue")};
      s.client = spawnRaw(s.compositor->socketPath(), args);
      QVERIFY2(s.compositor->registerHost(s.client.pid(), startTimeOf(s.client.pid()), 1, &why), qPrintable(why));
      QSignalSpy gone(s.compositor.get(), &GeckoWaylandCompositor::clientGone);
      QTest::ignoreMessage(QtWarningMsg, QRegularExpression(surfaces ? QStringLiteral("too many surfaces")
                                                                     : QStringLiteral("too many toplevels")));
      go(s.client);
      QVERIFY(gone.wait(5000));
      QVERIFY(waitEvent(s.client.out, ev("disconnected")));
      QCOMPARE(lastEvent(s.client.out, ev("disconnected")).value("interface").toString(), QStringLiteral("wl_display"));
      finish(s);
    }
  }

  // Item 7: constant wl_output model; a client sees only its host's pages'
  // outputs, also those created after it connected.
  void outputsAreHostScopedWithConstantModel() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    Client a = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--registry-only")});
    Client b = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--registry-only")});
    QVERIFY2(s.compositor->registerHost(a.pid(), startTimeOf(a.pid()), 1, &why), qPrintable(why));
    QVERIFY2(s.compositor->registerHost(b.pid(), startTimeOf(b.pid()), 1, &why), qPrintable(why));
    QVERIFY(showExtraPage(s, SurfaceBinding{a.pid(), newTag(), 1, QStringLiteral("secret-window-a1")}, &why));
    QVERIFY(showExtraPage(s, SurfaceBinding{b.pid(), newTag(), 1, QStringLiteral("secret-window-b1")}, &why));
    QVERIFY(QTest::qWaitFor([&] { return s.compositor->counters().value(QStringLiteral("pageOutputs")).toInt() == 2; }, 3000));
    go(a);
    go(b);
    QVERIFY(waitEvent(a.out, ev("ready")));
    QVERIFY(waitEvent(b.out, ev("ready")));
    // A page created after the clients connected: announced to its host only.
    QVERIFY(showExtraPage(s, SurfaceBinding{a.pid(), newTag(), 1, QStringLiteral("secret-window-a2")}, &why));
    QVERIFY(QTest::qWaitFor([&] { return countEvents(a.out, ev("output")) == 2; }, 3000));
    // Marker for b: a page of b's own host after a's, announced to b.
    QVERIFY(showExtraPage(s, SurfaceBinding{b.pid(), newTag(), 1, QStringLiteral("secret-window-b2")}, &why));
    QVERIFY(QTest::qWaitFor([&] { return countEvents(b.out, ev("output")) == 2; }, 3000));
    QCOMPARE(countEvents(a.out, ev("output")), 2);
    for (const Client *c : {&a, &b}) {
      for (const QJsonObject &e : readEvents(c->out)) {
        if (e.value("ev").toString() != "output") continue;
        QCOMPARE(e.value("model").toString(), QStringLiteral("DaliNira page"));
        QCOMPARE(e.value("make").toString(), QStringLiteral("DaliNira"));
      }
      QFile log(c->out);
      QVERIFY(log.open(QIODevice::ReadOnly));
      QVERIFY(!log.readAll().contains("secret-window"));
    }
    QCOMPARE(s.compositor->counters().value(QStringLiteral("outputNameMismatches")).toInt(), 0);
    s.extraClients.push_back(std::move(a));
    s.extraClients.push_back(std::move(b));
    finish(s);
  }

  // Item 12: viewport source/destination edge values are rejected (protocol
  // error) or clamped; no presented frame ever shows anything but the
  // client's colour and the black background.
  void viewportValuesRejectedOrClamped_data() {
    QTest::addColumn<QString>("step");
    // mustReject: the viewporter protocol requires an error and
    // QtWaylandCompositor 6.12 posts it. dest 0x0 and a 0x0 source also
    // require bad_value by the protocol, but Qt 6.12 accepts them and treats
    // them as "unset" (not distinguishable through its public API, so
    // DaliNira cannot add the error): they must at least never present
    // garbage.
    QTest::addColumn<bool>("mustReject");
    QTest::newRow("dest-zero") << QStringLiteral("viewport-dest 0 0") << false;
    QTest::newRow("dest-negative") << QStringLiteral("viewport-dest -5 -7") << true;
    QTest::newRow("dest-huge") << QStringLiteral("viewport-dest 1000000 1000000") << false;
    QTest::newRow("src-negative") << QStringLiteral("viewport-src -4 0 10 10") << true;
    QTest::newRow("src-zero-size") << QStringLiteral("viewport-src 0 0 0 0") << false;
    QTest::newRow("src-huge") << QStringLiteral("viewport-src 0 0 1000000 1000000") << true;
    QTest::newRow("src-partly-outside") << QStringLiteral("viewport-src 300 200 500 500") << true;
  }
  void viewportValuesRejectedOrClamped() {
    QFETCH(QString, step);
    QFETCH(bool, mustReject);
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red")));
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    int badFrames = 0;
    connect(s.page, &GeckoWaylandPageWindow::framePresented, this, [&](const QImage &frame) {
      if (!onlyColours(frame, {kRed, kBlack})) ++badFrames;
    });
    s.client.process->write((step + QLatin1Char('\n')).toUtf8());
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "disconnected" ||
             (e.value("ev").toString() == "step" && e.value("name").toString().startsWith("viewport"));
    }));
    const bool rejected = waitEvent(s.client.out, ev("disconnected"), 500);
    QVERIFY(presentAgain(s.page));
    QTest::qWait(50);
    const QJsonObject error = lastEvent(s.client.out, ev("disconnected"));
    qInfo().noquote() << step << (rejected ? "rejected:" : "accepted (clamped)") << error.value("interface").toString()
                      << error.value("protocol").toInt() << "page" << s.page->inspect().value("surfaces").toInt();
    if (mustReject) {
      QVERIFY2(rejected, "the viewporter protocol requires an error here");
      QCOMPARE(error.value("interface").toString(), QStringLiteral("wp_viewport"));
    }
    QCOMPARE(badFrames, 0);
    QVERIFY(onlyColours(s.page->presentedFrame(), {kRed, kBlack}));
    finish(s);
  }

  // Item 5: per-surface fractional-scale state dies with the surface.
  void fractionalStateFollowsSurfaceLifetime() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red")));
    FractionalScaleManager *fractional = s.compositor->fractionalScale();
    QVERIFY(fractional);
    const int tracked = fractional->trackedSurfaces();
    bool ok = false;
    for (int round = 0; round < 3; ++round) {
      QVERIFY(runStep(s.client, QStringLiteral("fractional-cycle"), &ok));
      QVERIFY2(ok, "fractional-scale cycle failed (protocol error?)");
      QCOMPARE(fractional->trackedSurfaces(), tracked);
    }
    QCOMPARE(countEvents(s.client.out, ev("preferred-scale")), 6);
    QCOMPARE(countEvents(s.client.out, ev("disconnected")), 0);
    QVERIFY(fractional->scaleSentTo(s.page->rootSurface()) == 0 || fractional->scaleSentTo(s.page->rootSurface()) >= 120);
    finish(s);
    QCOMPARE(s.compositor.get(), nullptr);
  }

  // --- re-entrancy (item 3) ------------------------------------------------
  void signalSlotMayShutDownAndDeletePage_data() {
    QTest::addColumn<QString>("signal");
    for (const char *name : {"clientAdmitted", "clientRefused", "clientGone", "surfaceAvailable", "pageSurfaceLost"})
      QTest::newRow(name) << QString::fromLatin1(name);
  }
  void signalSlotMayShutDownAndDeletePage() {
    QFETCH(QString, signal);
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString socket = s.compositor->socketPath();
    const QString tag = newTag("reent");
    s.client = spawnClient(socket, QStringLiteral("DNG-HOST ") + tag);
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QVERIFY(showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("w")}, &why));
    QPointer<GeckoWaylandPageWindow> page = s.page;
    int ran = 0;
    auto slot = [&] {
      if (ran++) return;
      s.compositor->shutdown();
      s.top.reset();  // deletes the container and the page with it
      s.page = nullptr;
    };
    GeckoWaylandCompositor *c = s.compositor.get();
    if (signal == "clientAdmitted") connect(c, &GeckoWaylandCompositor::clientAdmitted, this, slot);
    if (signal == "clientRefused") connect(c, &GeckoWaylandCompositor::clientRefused, this, slot);
    if (signal == "clientGone") connect(c, &GeckoWaylandCompositor::clientGone, this, slot);
    if (signal == "surfaceAvailable") connect(c, &GeckoWaylandCompositor::surfaceAvailable, this, slot);
    if (signal == "pageSurfaceLost") connect(page.data(), &GeckoWaylandPageWindow::surfaceLost, this, slot);
    if (signal == "clientRefused") {
      Client stranger = spawnClient(socket, QStringLiteral("DNG-HOST strangerTag9"));
      go(s.client);
      QVERIFY(QTest::qWaitFor([&] { return page && page->hasSurface(); }, 10000));
      go(stranger);
      s.extraClients.push_back(std::move(stranger));
    } else {
      go(s.client);
    }
    if (signal == "clientGone" || signal == "pageSurfaceLost") {
      QVERIFY(QTest::qWaitFor([&] { return page && page->hasSurface(); }, 10000));
      ::kill(pid_t(pid), SIGKILL);
    }
    QVERIFY2(QTest::qWaitFor([&] { return ran > 0; }, 10000), "the slot never ran");
    QTest::qWait(100);  // whatever else was queued runs against the shut-down compositor
    QCOMPARE(ran, 1);
    QVERIFY(!page);
    QVERIFY(!c->isRunning());
    QVERIFY(!QFileInfo::exists(socket));
    QVERIFY(!QFileInfo::exists(socket + QStringLiteral(".lock")));
    QVERIFY(exits(s.client));
    // The object is still usable afterwards.
    GeckoWaylandCompositor::Options o;
    o.runtimeDirectory = s.dir;
    o.socketName = QStringLiteral("w");
    QVERIFY2(c->start(o, &why), qPrintable(why));
    c->shutdown();
    finish(s);
  }

  // --- resize / visibility ----------------------------------------------------
  void resizeReconfigures() {
    Session s;
    QVERIFY(mapClient(s));
    QVERIFY(waitQuadrants(s, QSize(400, 300)));
    const int before = s.page->configuresSent();
    s.top->resize(320, 240);
    s.container->setGeometry(0, 0, 320, 240);
    QVERIFY(QTest::qWaitFor([&] { return s.page->lastConfigureSize() == QSize(320, 240); }, 3000));
    QVERIFY(s.page->configuresSent() > before);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "resize" && e.value("w").toInt() == 320 && e.value("h").toInt() == 240;
    }));
    QVERIFY2(waitQuadrants(s, QSize(320, 240)), "frame did not follow the new size");
    finish(s);
  }

  void hiddenPageStopsFrameCallbacks() {
    Session s;
    QVERIFY(mapClient(s, {QStringLiteral("--animate")}));
    QTest::qWait(300);
    int commits = s.page->commits();
    QTest::qWait(500);
    const int visibleCommits = s.page->commits() - commits;
    QVERIFY2(visibleCommits >= 5, qPrintable(QString::number(visibleCommits)));
    s.container->hide();
    QVERIFY(QTest::qWaitFor([&] { return !s.page->isExposed(); }, 2000));
    const int callbacks = s.page->frameCallbacksSent();
    const int presented = s.page->framesPresented();
    const int paints = countEvents(s.client.out, ev("paint"));
    // Marker: an event on the same connection sent while hidden, after any
    // frame callback that would have been sent: a new preferred fractional
    // scale. Once the client reports the new DPR it has processed
    // everything sent before it.
    QTest::qWait(150);  // give a wrongly sent frame callback time to be queued first
    FractionalScaleManager *fractional = s.compositor->fractionalScale();
    const int pageScale = s.page->inspect().value(QStringLiteral("scale120")).toInt();
    const int markerScale = pageScale + 60;
    fractional->setPreferredScale(s.page->rootSurface(), markerScale);
    s.compositor->scheduleFlush();
    QVERIFY2(waitEvent(s.client.out,
                       [markerScale](const QJsonObject &e) {
                         return e.value("ev").toString() == "dpr" && !e.value("child").toBool() &&
                                qFuzzyCompare(e.value("dpr").toDouble(), markerScale / 120.0);
                       }),
             "the marker scale never reached the client");
    // Paints the client made after the hide and before it processed the
    // marker (the marker's own repaint comes after it in the log).
    int hiddenPaints = 0, seenPaints = 0;
    for (const QJsonObject &e : readEvents(s.client.out)) {
      if (e.value("ev").toString() == "dpr" && qFuzzyCompare(e.value("dpr").toDouble(), markerScale / 120.0)) break;
      if (e.value("ev").toString() == "paint" && ++seenPaints > paints) ++hiddenPaints;
    }
    fractional->setPreferredScale(s.page->rootSurface(), pageScale);
    s.compositor->scheduleFlush();
    qInfo() << "commits visible/500ms" << visibleCommits << "client paints while hidden (before the marker)" << hiddenPaints;
    QCOMPARE(s.page->frameCallbacksSent(), callbacks);
    QCOMPARE(s.page->framesPresented(), presented);
    QVERIFY2(hiddenPaints <= 1, qPrintable(QString::number(hiddenPaints)));  // at most the frame in flight
    const int hiddenCommits = s.page->commits();
    s.container->show();
    QVERIFY(QTest::qWaitFor([&] { return s.page->commits() > hiddenCommits + 3; }, 3000));
    finish(s);
  }

  // --- lifecycle ----------------------------------------------------------------
  void shutdownRemovesEndpointAndClientExits() {
    Session s;
    QVERIFY(mapClient(s));
    const QString socket = s.compositor->socketPath();
    QSignalSpy lost(s.compositor.get(), &GeckoWaylandCompositor::surfaceLost);
    s.compositor->shutdown();
    QVERIFY(!s.compositor->isRunning());
    QVERIFY(!QFileInfo::exists(socket));
    QVERIFY(!QFileInfo::exists(socket + QStringLiteral(".lock")));
    QVERIFY(dirEntries(s.dir).isEmpty());
    QVERIFY(exits(s.client));
    qInfo() << "client exit" << s.client.process->exitStatus() << s.client.process->exitCode();
    QVERIFY(!s.page->hasSurface());
    QVERIFY(lost.count() >= 1 || lost.wait(2000));
    finish(s);
  }

  // D5: shutdown() then start(): nothing of the first session carries over.
  // The same host pid registers generation 1 again and its client binds the
  // same tag in the new session.
  void restartStartsAFreshSession() {
    Session s;
    QVERIFY(mapClient(s));
    const qint64 pid = s.client.pid();
    const QString tag = s.binding.tag;
    QString why;
    // A live host (this test process) at a high generation in session 1.
    QVERIFY2(s.compositor->registerHost(getpid(), startTimeOf(getpid()), 5, &why), qPrintable(why));
    s.compositor->shutdown();
    QVERIFY(exits(s.client));
    s.top.reset();
    available_.clear();
    QCOMPARE(s.compositor->currentGeneration(pid), quint64(0));
    QCOMPARE(s.compositor->currentGeneration(getpid()), quint64(0));
    QVERIFY(s.compositor->hiddenGlobals().isEmpty());
    GeckoWaylandCompositor::Options o;
    o.runtimeDirectory = s.dir;
    o.socketName = QStringLiteral("w");
    QVERIFY2(s.compositor->start(o, &why), qPrintable(why));
    // Generation 1 is "newer" again: session 1's generation 5 is gone.
    QVERIFY2(s.compositor->registerHost(getpid(), startTimeOf(getpid()), 1, &why), qPrintable(why));
    const QJsonObject fresh = s.compositor->counters();
    for (const char *key : {"admitted", "refused", "surfacesRefused", "clientsGone", "clients", "pendingToplevels",
                            "oversizedBuffers", "popupsDismissed"})
      QCOMPARE(fresh.value(QLatin1String(key)).toInt(), 0);
    QCOMPARE(fresh.value(QStringLiteral("lastRefusal")).toString(), QString());
    // A new host process reusing the old binding values: generation 1 and
    // the tag are free again, and its client maps.
    s.client = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST ") + tag);
    const qint64 pid2 = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid2, startTimeOf(pid2), 1, &why), qPrintable(why));
    QVERIFY2(showPage(s, SurfaceBinding{pid2, tag, 1, QStringLiteral("win-1")}, &why), qPrintable(why));
    go(s.client);
    QVERIFY(waitQuadrants(s, QSize(400, 300), 10000));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("surfacesRefused")).toInt(), 0);
    QCOMPARE(available_.size(), 1);  // the new session's binding only
    finish(s);
  }

  void clientCrashReported() {
    Session s;
    QVERIFY(mapClient(s));
    QSignalSpy gone(s.compositor.get(), &GeckoWaylandCompositor::clientGone);
    QSignalSpy lost(s.compositor.get(), &GeckoWaylandCompositor::surfaceLost);
    const qint64 pid = s.client.pid();
    ::kill(pid_t(pid), SIGKILL);
    QVERIFY(gone.wait(5000));
    QCOMPARE(gone.first().at(0).toLongLong(), pid);
    QVERIFY(gone.first().at(1).toBool());
    QVERIFY(gone.first().at(2).toBool());
    QVERIFY(lost.count() >= 1 || lost.wait(2000));
    QCOMPARE(lost.first().at(1).toString(), QStringLiteral("win-1"));
    qInfo() << "lost reason" << lost.first().at(2).toString();
    QVERIFY(!s.page->hasSurface());
    finish(s);
  }

  // --- extras -------------------------------------------------------------------
  // Options::dmabuf + an import device: a dmabuf commit on the page's root
  // surface is copied by the device and presented through the CPU readback;
  // the client's wl_buffer is not released while the copy still reads it.
  void dmabufCommitIsImportedAndReleasedAfterTheCopy() {
    FakeImportDevice device;
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why, [](GeckoWaylandCompositor::Options &o) {
               o.dmabuf.enabled = true;
               o.dmabuf.formats = {{DmaBufArgb8888, 0, false}, {DmaBufXrgb8888, 0, false}};
               o.dmabuf.mainDevice = 0xe280;  // a dev_t; the fake device ignores it
             }),
             qPrintable(why));
    s.compositor->setDmabufImportDevice(&device);
    const QString tag = newTag("dmabuf");
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag)});
    QVERIFY2(s.compositor->registerHost(s.client.pid(), startTimeOf(s.client.pid()), 1, &why), qPrintable(why));
    QVERIFY(showPage(s, SurfaceBinding{s.client.pid(), tag, 1, QStringLiteral("win-1")}, &why));
    go(s.client);
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    auto released = [&](int n) {
      return countEvents(s.client.out, [n](const QJsonObject &e) {
        return e.value("ev").toString() == "dmabuf-release" && e.value("n").toInt() == n;
      });
    };
    // Two dmabuf commits while the first copy still runs.
    s.client.process->write("dmabuf-attach red\n");
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "dmabuf-attached" && e.value("n").toInt() == 1;
    }));
    s.client.process->write("dmabuf-attach red\n");
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "dmabuf-attached" && e.value("n").toInt() == 2;
    }));
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 2; }, 3000));
    QCOMPARE(device.acquireFencesSeen, 2);  // a real implicit-sync fence each
    QCOMPARE(s.page->inspect().value(QStringLiteral("dmabufSubmitted")).toInt(), 2);
    // Buffer 1 is no longer the surface's, but the copy still reads it.
    QTest::qWait(300);
    QCOMPARE(released(1), 0);
    QVERIFY(solid(s.page->presentedFrame(), QSize(400, 300), kRed));  // nothing ready yet
    device.complete(1);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "dmabuf-release" && e.value("n").toInt() == 1;
    }));
    device.complete(2);
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kGreen); }, 5000));
    QVERIFY(s.page->inspect().value(QStringLiteral("dmabufFramesPresented")).toInt() >= 1);
    QCOMPARE(s.page->inspect().value(QStringLiteral("dmabufReadbackFailures")).toInt(), 0);
    QCOMPARE(released(2), 0);  // still the surface's current buffer
    finish(s);
  }

  // Without an import device a dmabuf commit is counted, never read.
  void dmabufWithoutImportDeviceIsUnsupported() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why, [](GeckoWaylandCompositor::Options &o) {
               o.dmabuf.enabled = true;
               o.dmabuf.formats = {{DmaBufArgb8888, 0, false}};
               o.dmabuf.mainDevice = 0xe280;
             }),
             qPrintable(why));
    const QString tag = newTag("dmabuf-none");
    s.client = spawnRaw(s.compositor->socketPath(), {QStringLiteral("--toplevel"), QStringLiteral("DNG-HOST %1:red").arg(tag)});
    QVERIFY2(s.compositor->registerHost(s.client.pid(), startTimeOf(s.client.pid()), 1, &why), qPrintable(why));
    QVERIFY(showPage(s, SurfaceBinding{s.client.pid(), tag, 1, QStringLiteral("win-1")}, &why));
    go(s.client);
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kRed); }, 5000));
    s.client.process->write("dmabuf-attach blue\n");
    QVERIFY(waitEvent(s.client.out, ev("dmabuf-attached")));
    QVERIFY(QTest::qWaitFor([&] { return s.page->inspect().value(QStringLiteral("unsupportedBuffers")).toInt() == 1; }, 3000));
    QCOMPARE(s.page->inspect().value(QStringLiteral("dmabufSubmitted")).toInt(), 0);
    finish(s);
  }

  void preconnectedSocketMaps() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString tag = newTag("pre");
    // The "host" here is this test process (registered); the fd is the
    // authority, so the client process needs no registration.
    QVERIFY2(s.compositor->registerHost(getpid(), startTimeOf(getpid()), 1, &why), qPrintable(why));
    const int fd = s.compositor->createPreconnectedClient(getpid(), &why);
    QVERIFY2(fd >= 0, qPrintable(why));
    QVERIFY(showPage(s, SurfaceBinding{getpid(), tag, 1, QStringLiteral("w")}, &why));
    Client c;
    c.out = testRoot() + QStringLiteral("/") + uniqueName("events-") + QStringLiteral(".jsonl");
    c.process = std::make_unique<QProcess>();
    QProcessEnvironment env = clientEnvironment(QString());
    env.insert(QStringLiteral("WAYLAND_SOCKET"), QStringLiteral("3"));
    c.process->setProcessEnvironment(env);
    c.process->setStandardErrorFile(c.out + QStringLiteral(".log"));
    c.process->setChildProcessModifier([fd] { dup2(fd, 3); });
    c.process->start(QStringLiteral(DNG_WL_TEST_CLIENT),
                     {QStringLiteral("--title"), QStringLiteral("DNG-HOST ") + tag, QStringLiteral("--out"), c.out});
    QVERIFY(c.process->waitForStarted(5000));
    close(fd);
    s.client = std::move(c);
    QVERIFY(QTest::qWaitFor([&] { return s.page->hasSurface(); }, 10000));
    QVERIFY(waitQuadrants(s, QSize(400, 300)));
    finish(s);
  }

  void lateTitleBindsAfterMap() {
    Session s;
    QString why;
    QVERIFY2(startCompositor(s, &why), qPrintable(why));
    const QString tag = newTag("late");
    s.client = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST ") + tag,
                           {QStringLiteral("--title-delay"), QStringLiteral("700")});
    const qint64 pid = s.client.pid();
    QVERIFY2(s.compositor->registerHost(pid, startTimeOf(pid), 1, &why), qPrintable(why));
    QVERIFY(showPage(s, SurfaceBinding{pid, tag, 1, QStringLiteral("w")}, &why));
    go(s.client);
    // Mapped untitled: neither presented nor configured by the page.
    QVERIFY(waitEvent(s.client.out, ev("paint")));
    QTest::qWait(200);
    QVERIFY(!s.page->hasSurface());
    QCOMPARE(s.compositor->counters().value(QStringLiteral("pendingToplevels")).toInt(), 1);
    QCOMPARE(countEvents(s.client.out, ev("titled")), 0);
    // The title arrives: bound, configured to the page area, presented.
    QVERIFY(QTest::qWaitFor([&] { return s.page->hasSurface(); }, 5000));
    QVERIFY(countEvents(s.client.out, ev("titled")) == 1);
    QVERIFY(waitQuadrants(s, QSize(400, 300)));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("pendingToplevels")).toInt(), 0);
    finish(s);
  }

  // A popup of the page's toplevel (Qt maps a tooltip as an xdg_popup) is
  // presented inside the page at its position, not dismissed; a press
  // outside it dismisses it (popup_done) and does not reach the page.
  void popupIsPresentedInsideThePage() {
    Session s;
    QVERIFY(mapClient(s, {QStringLiteral("--popup")}));
    const QColor cyan(0, 255, 255);
    QVERIFY(QTest::qWaitFor([&] {
      presentAgain(s.page);
      return countColour(s.page->presentedFrame(), cyan) > 0;
    }, 5000));
    QCOMPARE(s.compositor->counters().value(QStringLiteral("popupsAdopted")).toInt(), 1);
    QCOMPARE(s.page->inspect().value(QStringLiteral("popupsOpen")).toInt(), 1);
    // Where the client put it (10,10 50x30 relative to its window).
    const QImage f = s.page->presentedFrame();
    QCOMPARE(pixelAt(f, {35, 25}), cyan);
    QVERIFY(pixelAt(f, {80, 60}) != cyan);
    QTest::qWait(300);
    QCOMPARE(countEvents(s.client.out, [](const QJsonObject &e) {
               return e.value("ev").toString() == "hide" && e.value("popup").toBool();
             }),
             0);  // never dismissed on its own
    // A press on the page outside the popup dismisses it.
    const int pressesBefore = countEvents(s.client.out, ev("press"));
    QTest::mouseMove(s.page, QPoint(300, 200));
    QTest::mousePress(s.page, Qt::LeftButton, {}, QPoint(300, 200));
    QTest::mouseRelease(s.page, Qt::LeftButton, {}, QPoint(300, 200));
    QVERIFY2(waitEvent(s.client.out,
                       [](const QJsonObject &e) { return e.value("ev").toString() == "hide" && e.value("popup").toBool(); }),
             "the client never received xdg_popup.popup_done");
    QCOMPARE(s.page->inspect().value(QStringLiteral("popupsDismissedByClick")).toInt(), 1);
    QCOMPARE(s.page->inspect().value(QStringLiteral("popupsOpen")).toInt(), 0);
    QTest::qWait(100);
    QCOMPARE(countEvents(s.client.out, ev("press")), pressesBefore);  // consumed
    QVERIFY(QTest::qWaitFor([&] {
      presentAgain(s.page);
      return countColour(s.page->presentedFrame(), cyan) == 0;
    }, 3000));
    QVERIFY(s.page->hasSurface());
    finish(s);
  }

  // Popup keyboard (xdg_popup.grab): a grabbing popup of the page that has
  // the keyboard takes it; keys go there; when it goes away the page gets it
  // back. A popup without a grab (tooltip) never takes it.
  static int popupEnters(const QString &out, bool onPopup) {
    return countEvents(out, [onPopup](const QJsonObject &e) {
      return e.value("ev").toString() == "kb-enter" && e.value("popup").toBool() == onPopup;
    });
  }

  void grabbingPopupTakesKeyboardAndGivesItBack() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(QTest::qWaitFor([&] { return popupEnters(s.client.out, false) == 1; }, 5000));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("popup 20 20 60 40 cyan grab"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return popupEnters(s.client.out, true) == 1; }, 5000));
    QVERIFY(s.page->inspect().value(QStringLiteral("keyboardOnPopup")).toBool());
    QVERIFY(s.page->ownsKeyboardFocus());  // still this page's keyboard
    QCOMPARE(s.compositor->counters().value(QStringLiteral("popupGrabs")).toInt(), 1);
    // Down arrow (evdev 108, xkb 116) reaches the client while the popup has it.
    nativeKey(s.page, QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier, 116);
    nativeKey(s.page, QEvent::KeyRelease, Qt::Key_Down, Qt::NoModifier, 116);
    QVERIFY(waitEvent(s.client.out, [](const QJsonObject &e) {
      return e.value("ev").toString() == "kb-key" && e.value("key").toInt() == 108 && e.value("state").toInt() == 1;
    }));
    QCOMPARE(popupEnters(s.client.out, false), 1);  // no enter on the page meanwhile
    // Dismissed by a press outside: the keyboard returns to the page.
    QTest::mouseMove(s.page, QPoint(300, 200));
    QTest::mousePress(s.page, Qt::LeftButton, {}, QPoint(300, 200));
    QTest::mouseRelease(s.page, Qt::LeftButton, {}, QPoint(300, 200));
    QVERIFY(waitEvent(s.client.out, ev("popup-done")));
    QVERIFY(QTest::qWaitFor([&] { return popupEnters(s.client.out, false) == 2; }, 5000));
    QVERIFY(!s.page->inspect().value(QStringLiteral("keyboardOnPopup")).toBool());
    QVERIFY(s.page->ownsKeyboardFocus());
    finish(s);
  }

  void popupDestroyedByTheClientReturnsKeyboard() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(QTest::qWaitFor([&] { return popupEnters(s.client.out, false) == 1; }, 5000));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("popup 20 20 60 40 cyan grab"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return popupEnters(s.client.out, true) == 1; }, 5000));
    QVERIFY(runStep(s.client, QStringLiteral("popup-destroy"), &ok)); QVERIFY(ok);  // e.g. an item was chosen
    QVERIFY(QTest::qWaitFor([&] { return popupEnters(s.client.out, false) == 2; }, 5000));
    QVERIFY(s.page->ownsKeyboardFocus());
    QCOMPARE(s.page->inspect().value(QStringLiteral("popupsOpen")).toInt(), 0);
    finish(s);
  }

  void popupWithoutGrabNeverTakesKeyboard() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--keyboard")}));
    QVERIFY(waitEvent(s.client.out, ev("kb-bound")));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(QTest::qWaitFor([&] { return popupEnters(s.client.out, false) == 1; }, 5000));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("popup 20 20 60 40 cyan"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] {
      presentAgain(s.page);
      return countColour(s.page->presentedFrame(), QColor(0, 255, 255)) > 0;
    }, 5000));
    QTest::qWait(300);
    QCOMPARE(popupEnters(s.client.out, true), 0);
    QCOMPARE(countEvents(s.client.out, ev("kb-leave")), 0);
    QVERIFY(!s.page->inspect().value(QStringLiteral("keyboardOnPopup")).toBool());
    finish(s);
  }

  // A popup asked to sit past the page's edge is moved inside the page.
  void popupIsKeptInsideThePage() {
    Session s;
    QVERIFY(mapClient(s, {QStringLiteral("--popup"), QStringLiteral("--popup-at"), QStringLiteral("380,290")}));
    const QColor cyan(0, 255, 255);
    QVERIFY(QTest::qWaitFor([&] {
      presentAgain(s.page);
      return countColour(s.page->presentedFrame(), cyan) > 0;
    }, 5000));
    const QStringList g = s.page->inspect().value(QStringLiteral("topPopupGeometry")).toString().split(QRegularExpression(QStringLiteral("[, x]")));
    QCOMPARE(g.size(), 4);
    const QRect geometry(g[0].toInt(), g[1].toInt(), g[2].toInt(), g[3].toInt());
    QVERIFY2(QRect(QPoint(), s.page->size()).contains(geometry), qPrintable(s.page->inspect().value(QStringLiteral("topPopupGeometry")).toString()));
    const QImage f = s.page->presentedFrame();
    QCOMPARE(pixelAt(f, {s.page->width() - 25.0, s.page->height() - 15.0}), cyan);
    finish(s);
  }

  void oversizedBufferDisconnects() {
    Session s;
    QVERIFY(mapClient(s));
    QSignalSpy gone(s.compositor.get(), &GeckoWaylandCompositor::clientGone);
    s.compositor->setMaxBufferPixelsForTesting(200 * 200);
    s.top->resize(500, 400);
    s.container->setGeometry(0, 0, 500, 400);
    QVERIFY(QTest::qWaitFor([&] { return !gone.isEmpty() || s.page->hasPresentationFailed(); }, 5000));
    QVERIFY(s.compositor->counters().value(QStringLiteral("oversizedBuffers")).toInt() >= 1 ||
            s.page->hasPresentationFailed());
    QVERIFY(!s.page->isPresentable());
    finish(s);
  }

  void appliedBufferReceiptMatchesOwnedCopy() {
    Session s;
    QVERIFY(mapRaw(s)); QVERIFY(presentAgain(s.page));
    const auto initial = s.page->appliedCommit();
    QVERIFY(initial);
    QVERIFY(initial->copy && initial->buffer && initial->commit && initial->client && initial->surface);
    QCOMPARE(initial->surfaceObject, wl_resource_get_id(s.page->rootSurface()->resource()));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("attach green"), &ok)); QVERIFY(ok);
    const auto stillOld = s.page->appliedCommit();
    QVERIFY(stillOld); QCOMPARE(stillOld->copy, initial->copy);
    QVERIFY(runStep(s.client, QStringLiteral("commit"), &ok)); QVERIFY(ok);
    const auto applied = s.page->appliedCommit(); QVERIFY(applied);
    QVERIFY(applied->copy != initial->copy && applied->buffer != initial->buffer && applied->commit > initial->commit);
    QCOMPARE(applied->surface, initial->surface); QCOMPARE(applied->client, initial->client);
    // A recommit of the same resource without damage changes no pixel: the
    // applied record of the owned copy stays exactly the same (no new copy).
    QVERIFY(runStep(s.client, QStringLiteral("commit"), &ok)); QVERIFY(ok);
    const auto kept = s.page->appliedCommit();
    QVERIFY(kept);
    QCOMPARE(kept->copy, applied->copy);
    QCOMPARE(kept->commit, applied->commit);
    // New damage under the same buffer (no new attach): the content may have
    // changed under the record, so that use is ambiguous, never re-certified.
    QVERIFY(runStep(s.client, QStringLiteral("damage 0 0 10 10"), &ok)); QVERIFY(ok);
    QVERIFY(!s.page->appliedCommit());
    QVERIFY(runStep(s.client, QStringLiteral("color blue"), &ok)); QVERIFY(ok);
    QVERIFY(s.page->appliedCommit());
    finish(s);
  }

  void synchronizedChildIsCertifiedOnlyAfterApplication() {
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("20,20,60,40:magenta")}));
    QVERIFY(presentAgain(s.page));
    QWaylandSurface *child = nullptr;
    for (auto *surface : s.compositor->waylandCompositor()->surfaces())
      if (surface != s.page->rootSurface()) child = surface;
    QVERIFY(child);
    bool ok = false;
    // Initial pre-binding buffers are not seals. Produce a new single-use
    // child buffer after the page configure before testing cached application.
    QVERIFY(runStep(s.client, QStringLiteral("sub-size 0 60 40 magenta"), &ok)); QVERIFY(ok);
    const auto initial = s.page->appliedCommit(child); QVERIFY(initial);
    QVERIFY(runStep(s.client, QStringLiteral("sub-cached-size 0 60 40 blue"), &ok)); QVERIFY(ok);
    const auto beforeParent = s.page->appliedCommit(child);
    QVERIFY(!beforeParent || beforeParent->copy == initial->copy);
    QVERIFY(runStep(s.client, QStringLiteral("commit"), &ok)); QVERIFY(ok);
    const auto applied = s.page->appliedCommit(child); QVERIFY(applied);
    QVERIFY(applied->copy != initial->copy && applied->buffer != initial->buffer && applied->commit > initial->commit);
    finish(s);
  }

  void appliedBufferLifetimeCannotReuseCookie() {
    Session s; QVERIFY(mapRaw(s)); QVERIFY(presentAgain(s.page));
    const auto initial = s.page->appliedCommit(); QVERIFY(initial);
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("destroy-buffer"), &ok)); QVERIFY(ok);
    // Previously owned pixels remain valid; no reference to dead resources
    // is used to mint a later copy/commit identity.
    QVERIFY(runStep(s.client, QStringLiteral("color blue"), &ok)); QVERIFY(ok);
    const auto next = s.page->appliedCommit(); QVERIFY(next);
    QVERIFY(next->buffer != initial->buffer && next->copy != initial->copy);
    finish(s);
  }

  void securityFenceBlocksLiveInput() {
    Session s;
    QVERIFY(mapClient(s));
    QVERIFY(s.page->focusEmbedded());
    QVERIFY(s.page->ownsKeyboardFocus());
    s.page->armContentReadinessFence(QSize(640, 420), QStringLiteral("42"));
    QVERIFY(!s.page->ownsKeyboardFocus());
    QVERIFY(!s.page->focusEmbedded());
    QVERIFY(s.page->isAwaitingContentReady());
    finish(s);
  }

  void securityPaintHintIsNotCommitProof() {
    Session s;
    QVERIFY(mapClient(s));
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    for (int i = 0; i < 1000; ++i)
      s.page->notifyContentReady(s.page->size(), QStringLiteral("42"));
    QVERIFY(s.page->isAwaitingContentReady());
    finish(s);
  }

  // dng_frame_seal_v1: only a renderer seal for exactly the applied buffer,
  // laid out at the fenced size and committed after the fence, lifts it.
  static QSize rootBufferSize(GeckoWaylandPageWindow *page) {
    QWaylandSurface *root = page->rootSurface();
    return root ? root->bufferSize() : QSize();
  }
  static int certified(GeckoWaylandPageWindow *page) {
    return page->inspect().value(QStringLiteral("fencesCertified")).toInt();
  }
  static QString sealLine(const QSize &size, const QString &frame = {},
                          const QString &document = QStringLiteral("42")) {
    return QStringLiteral("seal %1 %2 %3%4").arg(size.width()).arg(size.height()).arg(document)
        .arg(frame.isEmpty() ? QString() : QStringLiteral(" ") + frame);
  }

  void sealedFrameLiftsFence() {
    Session s;
    QVERIFY(mapRaw(s)); QVERIFY(presentAgain(s.page));
    QVERIFY(s.page->focusEmbedded());
    const QSize buffer = rootBufferSize(s.page); QVERIFY(!buffer.isEmpty());
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    QVERIFY(s.page->isAwaitingContentReady());
    bool ok = false;
    QVERIFY(runStep(s.client, sealLine(buffer), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("color blue"), &ok)); QVERIFY(ok);
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->isAwaitingContentReady(), 3000);
    QCOMPARE(certified(s.page), 1);
    QVERIFY(!s.page->hasPresentationFailed());
    QTRY_VERIFY_WITH_TIMEOUT(s.page->ownsKeyboardFocus(), 3000);
    QVERIFY(s.compositor->counters().value(QStringLiteral("sealsAccepted")).toInt() >= 1);
    finish(s);
  }

  // dmabuf frames and renderer seals (fake import device, real udmabufs).
  static void dmabufOptions(GeckoWaylandCompositor::Options &o) {
    o.dmabuf.enabled = true;
    o.dmabuf.formats = {{DmaBufArgb8888, 0, false}, {DmaBufXrgb8888, 0, false}};
    o.dmabuf.mainDevice = 0xe280;
  }

  // The seal of a dmabuf commit lifts the fence only once that commit's
  // copy is presented, not when it is committed.
  void sealedDmabufFrameLiftsFenceWhenPresented() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {}, dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    const QSize buffer = rootBufferSize(s.page);
    QVERIFY(!buffer.isEmpty());
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    QVERIFY(s.page->isAwaitingContentReady());
    bool ok = false;
    QVERIFY(runStep(s.client, sealLine(buffer), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("dmabuf-attach red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    QVERIFY(s.compositor->counters().value(QStringLiteral("sealsAccepted")).toInt() >= 1);
    QTest::qWait(300);
    QVERIFY(s.page->isAwaitingContentReady());  // sealed, but not presented yet
    QCOMPARE(certified(s.page), 0);
    device.complete(1);
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->isAwaitingContentReady(), 3000);
    QCOMPARE(certified(s.page), 1);
    // Rendered on the next turn after the fence lifts.
    QTRY_VERIFY_WITH_TIMEOUT(solid(s.page->presentedFrame(), s.page->size(), kGreen), 3000);
    finish(s);
  }

  // Gecko's layout (r3 live run): a small shm root and the web content as a
  // dma-buf on a sub-surface of it. The sub-surface's frame is imported and
  // presented over the root; nothing is counted unsupported.
  void dmabufOnContentSubsurfaceIsPresented() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    QVERIFY(solid(s.page->presentedFrame(), QSize(400, 300), kRed));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 0 400 300 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    QCOMPARE(s.page->inspect().value(QStringLiteral("dmabufSubmitted")).toInt(), 1);
    QCOMPARE(s.page->inspect().value(QStringLiteral("gpuNode")).toString(), QStringLiteral("content-subsurface"));
    device.complete(1);
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kGreen); }, 5000));
    QVERIFY(s.page->inspect().value(QStringLiteral("dmabufFramesPresented")).toInt() >= 1);
    QCOMPARE(s.page->inspect().value(QStringLiteral("unsupportedBuffers")).toInt(), 0);
    QCOMPARE(s.page->inspect().value(QStringLiteral("dmabufReadbackFailures")).toInt(), 0);
    // The page-level proof is visible in the compositor's counters too.
    const QJsonArray pages = s.compositor->counters().value(QStringLiteral("pages")).toArray();
    QVERIFY(!pages.isEmpty());
    QCOMPARE(pages.first().toObject().value(QStringLiteral("gpuNode")).toString(),
             QStringLiteral("content-subsurface"));
    finish(s);
  }

  // The content sub-surface's seal certifies the page once its frame is presented.
  void sealedSubsurfaceDmabufFrameLiftsFence() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    bool ok = false;
    QVERIFY(runStep(s.client, sealLine(QSize(400, 300)), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 0 400 300 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    QTest::qWait(200);
    QVERIFY(s.page->isAwaitingContentReady());  // sealed, not presented yet
    device.complete(1);
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->isAwaitingContentReady(), 3000);
    QCOMPARE(certified(s.page), 1);
    QTRY_VERIFY_WITH_TIMEOUT(solid(s.page->presentedFrame(), s.page->size(), kGreen), 3000);
    finish(s);
  }

  // One import stream per page: once the root streams dma-buf, a dma-buf on a
  // sub-surface is refused (counted), never mixed into the root's order.
  void secondDmabufSurfaceIsUnsupported() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("dmabuf-attach red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    QCOMPARE(s.page->inspect().value(QStringLiteral("gpuNode")).toString(), QStringLiteral("root"));
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 0 400 300 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("secondDmabufSurfaceRefused")).toInt() == 1;
    }, 3000));
    QCOMPARE(s.page->inspect().value(QStringLiteral("unsupportedBuffers")).toInt(), 1);
    // The step also re-commits the toplevel, whose current buffer is still the
    // root's dma-buf: that re-commit is imported again (root stream, as before
    // this change). The sub-surface's own buffer never reaches the device.
    QCOMPARE(s.page->inspect().value(QStringLiteral("gpuNode")).toString(), QStringLiteral("root"));
    QVERIFY(device.copies <= 2);
    for (quint64 id = 1; id <= quint64(device.copies); ++id) device.complete(id);
    finish(s);
  }

  // A nested sub-surface (Gecko's native layer compositor) is not the GPU node.
  void nestedSubsurfaceDmabufIsUnsupported() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"),
                   {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red"),
                    QStringLiteral("--subsurface"), QStringLiteral("0@0,0,100,100:blue")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 1 100 100 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return s.page->inspect().value(QStringLiteral("unsupportedBuffers")).toInt() == 1; },
                            3000));
    QCOMPARE(device.copies, 0);
    QCOMPARE(s.page->inspect().value(QStringLiteral("gpuNode")).toString(), QStringLiteral("none"));
    finish(s);
  }

  // The GPU sub-surface goes away: its import stream goes with it (no
  // dangling node), and a later root dma-buf starts a new stream.
  void removedContentSubsurfaceDropsItsImport() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 0 400 300 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    device.complete(1);
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kGreen); }, 5000));
    QVERIFY(runStep(s.client, QStringLiteral("destroy-subsurface"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("gpuNode")).toString() == QStringLiteral("none");
    }, 3000));
    QVERIFY(presentAgain(s.page));
    QVERIFY(solid(s.page->presentedFrame(), QSize(400, 300), kRed));  // the root again
    QVERIFY(runStep(s.client, QStringLiteral("dmabuf-attach red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 2; }, 3000));
    QCOMPARE(s.page->inspect().value(QStringLiteral("gpuNode")).toString(), QStringLiteral("root"));
    device.complete(2);
    finish(s);
  }

  // --- protocol v2: seal_next_commit (Gecko's EGL path) -----------------------
  static int sealsAccepted(Session &s) {
    return s.compositor->counters().value(QStringLiteral("sealsAccepted")).toInt();
  }
  static int sealsDiscarded(Session &s) {
    return s.compositor->counters().value(QStringLiteral("sealsDiscarded")).toInt();
  }

  // Gecko's layout and order: seal_next_commit on the content sub-surface,
  // then eglSwapBuffers attaches + commits a dma-buf. The seal binds to that
  // buffer and lifts the fence once its copy is presented, not before.
  void sealNextCommitOnContentSubsurfaceLiftsFence() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("seal-next 0 400 300 42"), &ok)); QVERIFY(ok);
    QCOMPARE(countEvents(s.client.out, ev("seal-next-unavailable")), 0);  // v2 bound
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 0 400 300 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    QCOMPARE(sealsAccepted(s), 1);
    QTest::qWait(200);
    QVERIFY(s.page->isAwaitingContentReady());  // sealed, not presented yet
    device.complete(1);
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->isAwaitingContentReady(), 3000);
    QCOMPARE(certified(s.page), 1);
    finish(s);
  }

  // A commit without a new attach consumes the pending seal (discarded): the
  // next, unsealed frame never lifts the fence.
  void sealNextCommitWithoutAttachIsDiscarded() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {}, dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    const QSize buffer = rootBufferSize(s.page);
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    const int discardedBefore = sealsDiscarded(s);
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("seal-next -1 %1 %2 42").arg(buffer.width()).arg(buffer.height()), &ok));
    QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("commit"), &ok)); QVERIFY(ok);  // no attach
    QVERIFY(QTest::qWaitFor([&] { return sealsDiscarded(s) == discardedBefore + 1; }, 3000));
    QVERIFY(runStep(s.client, QStringLiteral("dmabuf-attach red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    device.complete(1);
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("dmabufFramesPresented")).toInt() == 1;
    }, 3000));
    QTest::qWait(300);
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(certified(s.page), 0);
    QCOMPARE(sealsAccepted(s), 0);
    finish(s);
  }

  // A replayed frame number (not strictly increasing) is discarded even when
  // it binds to a fresh buffer: a stale seal never certifies a new frame.
  void replayedSealNextFrameIsDiscarded() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("seal-next 0 400 300 42 7"), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 0 400 300 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    device.complete(1);
    QCOMPARE(sealsAccepted(s), 1);
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    const int discardedBefore = sealsDiscarded(s);
    QVERIFY(runStep(s.client, QStringLiteral("seal-next 0 400 300 42 7"), &ok)); QVERIFY(ok);  // replay
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 0 400 300 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies >= 2; }, 3000));
    for (quint64 id = 2; id <= quint64(device.copies); ++id) device.complete(id);
    QVERIFY(QTest::qWaitFor([&] { return sealsDiscarded(s) > discardedBefore; }, 3000));
    QCOMPARE(sealsAccepted(s), 1);
    QTest::qWait(300);
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(certified(s.page), 0);
    finish(s);
  }

  // A seal_next_commit for one surface never seals another surface's commit.
  void sealNextCommitIsBoundToItsSurface() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    bool ok = false;
    // Sealed for the toplevel, but the content frame arrives on the sub-surface.
    QVERIFY(runStep(s.client, QStringLiteral("seal-next -1 400 300 42"), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 0 400 300 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    device.complete(1);
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("dmabufFramesPresented")).toInt() == 1;
    }, 3000));
    QTest::qWait(300);
    QVERIFY(s.page->isAwaitingContentReady());  // the toplevel's seal certifies nothing here
    QCOMPARE(certified(s.page), 0);
    finish(s);
  }

  // wl_surface.set_opaque_region covering the content sub-surface is seen as
  // applied state (diagnostic; GL direct presentation itself needs a GPU).
  void opaqueRegionOfContentSubsurfaceIsTracked() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("sub-dmabuf-attach 0 400 300 red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    device.complete(1);
    QVERIFY(QTest::qWaitFor([&] { return solid(s.page->presentedFrame(), QSize(400, 300), kGreen); }, 5000));
    QCOMPARE(s.page->inspect().value(QStringLiteral("gpuRegionOpaque")).toBool(), false);
    QVERIFY(runStep(s.client, QStringLiteral("opaque-sub 0 400 300"), &ok)); QVERIFY(ok);
    QVERIFY(presentAgain(s.page));
    QTRY_VERIFY_WITH_TIMEOUT(s.page->inspect().value(QStringLiteral("gpuRegionOpaque")).toBool(), 3000);
    // A partial region does not count.
    QVERIFY(runStep(s.client, QStringLiteral("opaque-sub 0 200 300"), &ok)); QVERIFY(ok);
    QVERIFY(presentAgain(s.page));
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->inspect().value(QStringLiteral("gpuRegionOpaque")).toBool(), 3000);
    // Re-commits of the same dma-buf were imported again: complete them all.
    for (quint64 id = 2; id <= quint64(device.copies); ++id) device.complete(id);
    finish(s);
  }

  // --- buffer reuse (Mesa EGL swapchain) -------------------------------------
  // One sealed frame through the swapchain: seal_next_commit, attach the next
  // free pooled dma-buf, wait for its copy and complete it.
  static void sealedSwap(Session &s, FakeImportDevice &device, int frame) {
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("seal-next 0 400 300 42 %1").arg(frame), &ok)); QVERIFY(ok);
    const int before = device.copies;
    QVERIFY(runStep(s.client, QStringLiteral("swap-sub 0"), &ok)); QVERIFY(ok);
    QCOMPARE(countEvents(s.client.out, ev("swap-none-free")), 0);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == before + 1; }, 3000));
    device.complete(quint64(device.copies));
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("dmabufFramesPresented")).toInt() >= frame;
    }, 3000));
  }
  bool mapSwapchain(Session &s, FakeImportDevice &device, int buffers) {
    if (!mapRaw(s, QStringLiteral("red"), {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                dmabufOptions))
      return false;
    s.compositor->setDmabufImportDevice(&device);
    if (!presentAgain(s.page)) return false;
    bool ok = false;
    return runStep(s.client, QStringLiteral("pool-sub %1 400 300").arg(buffers), &ok) && ok;
  }

  // A released swapchain buffer attached again is a fresh use: its seal is
  // accepted and certifies a fence armed before it (r5: only first uses were).
  void releasedSwapchainBufferIsSealableAgain() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapSwapchain(s, device, 3));
    for (int frame = 1; frame <= 3; ++frame) sealedSwap(s, device, frame);
    QVERIFY(QTest::qWaitFor([&] {
      return s.compositor->counters().value(QStringLiteral("bufferReleases")).toInt() >= 2;
    }, 3000));
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    sealedSwap(s, device, 4);  // the pool's first buffer again, released before
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->isAwaitingContentReady(), 3000);
    QCOMPARE(certified(s.page), 1);
    QCOMPARE(sealsAccepted(s), 4);
    finish(s);
  }

  // Attaching the buffer the compositor still holds (no release in between)
  // is a relabel attempt: no record, the seal is discarded, nothing certifies.
  void reattachBeforeReleaseIsNotSealed() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapSwapchain(s, device, 2));
    sealedSwap(s, device, 1);
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    const int discardedBefore = sealsDiscarded(s);
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("seal-next 0 400 300 42 2"), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("reattach-held-sub 0"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return sealsDiscarded(s) == discardedBefore + 1; }, 3000));
    for (quint64 id = 2; id <= quint64(device.copies); ++id) device.complete(id);
    QTest::qWait(300);
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(certified(s.page), 0);
    QCOMPARE(sealsAccepted(s), 1);
    finish(s);
  }

  // Gecko's frame-callback commits (no attach, no damage): no new GPU copy,
  // the shown frame's seal is kept, nothing is discarded.
  void commitWithoutAttachOrDamageKeepsSealAndSkipsImport() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapSwapchain(s, device, 2));
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    sealedSwap(s, device, 1);
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->isAwaitingContentReady(), 3000);
    const int copies = device.copies;
    const int discardedBefore = sealsDiscarded(s);
    bool ok = false;
    for (int i = 0; i < 5; ++i) {
      QVERIFY(runStep(s.client, QStringLiteral("recommit-sub 0 0"), &ok)); QVERIFY(ok);
    }
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("unchangedDmabufCommits")).toInt() >= 5;
    }, 3000));
    QCOMPARE(device.copies, copies);           // no re-import
    QCOMPARE(sealsDiscarded(s), discardedBefore);
    QCOMPARE(sealsAccepted(s), 1);
    // The swapchain continues sealing after those commits.
    sealedSwap(s, device, 2);
    QCOMPARE(sealsAccepted(s), 2);
    finish(s);
  }

  // Damage without a new attach: the content may have changed under the
  // sealed buffer; the frame is re-imported but carries no seal, so a fence
  // armed before it stays armed.
  void commitWithDamageButNoAttachIsUnsealed() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapSwapchain(s, device, 2));
    sealedSwap(s, device, 1);
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    const int copies = device.copies;
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("recommit-sub 0 1"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == copies + 1; }, 3000));  // re-imported
    device.complete(quint64(device.copies));
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("dmabufFramesPresented")).toInt() >= 2;
    }, 3000));
    QTest::qWait(300);
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(certified(s.page), 0);
    finish(s);
  }

  // A buffer attached to a second surface shares its pixels: that use is never
  // sealed (the seal on the second surface is discarded).
  void bufferOnSecondSurfaceIsNotSealed() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"),
                   {QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red"),
                    QStringLiteral("--subsurface"), QStringLiteral("0,0,400,300:red")},
                   dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("pool-sub 2 400 300"), &ok)); QVERIFY(ok);
    sealedSwap(s, device, 1);
    const int discardedBefore = sealsDiscarded(s);
    QVERIFY(runStep(s.client, QStringLiteral("seal-next 1 400 300 42 2"), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("reattach-held-sub 1"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return sealsDiscarded(s) == discardedBefore + 1; }, 3000));
    QCOMPARE(sealsAccepted(s), 1);
    for (quint64 id = 2; id <= quint64(device.copies); ++id) device.complete(id);
    finish(s);
  }

  void unsealedDmabufFrameNeverLiftsFence() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {}, dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    bool ok = false;
    QVERIFY(runStep(s.client, QStringLiteral("dmabuf-attach red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 1; }, 3000));
    device.complete(1);
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("dmabufFramesPresented")).toInt() == 1;
    }, 3000));
    QTest::qWait(300);
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(certified(s.page), 0);
    finish(s);
  }

  // A sealed frame whose copy finishes after a newer, unsealed commit was
  // applied: the shown buffer is the newer one, so the older seal cannot
  // certify anything, not even once the older frame is presented.
  void olderSealedDmabufFrameCannotLiftFence() {
    FakeImportDevice device;
    Session s;
    QVERIFY(mapRaw(s, QStringLiteral("red"), {}, dmabufOptions));
    s.compositor->setDmabufImportDevice(&device);
    QVERIFY(presentAgain(s.page));
    const QSize buffer = rootBufferSize(s.page);
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    bool ok = false;
    QVERIFY(runStep(s.client, sealLine(buffer), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("dmabuf-attach red"), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("dmabuf-attach red"), &ok)); QVERIFY(ok);
    QVERIFY(QTest::qWaitFor([&] { return device.copies == 2; }, 3000));
    device.complete(1);
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("dmabufFramesPresented")).toInt() == 1;
    }, 3000));
    QTest::qWait(200);
    QVERIFY(s.page->isAwaitingContentReady());
    device.complete(2);
    QVERIFY(QTest::qWaitFor([&] {
      return s.page->inspect().value(QStringLiteral("dmabufFramesPresented")).toInt() == 2;
    }, 3000));
    QTest::qWait(200);
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(certified(s.page), 0);
    finish(s);
  }

  void documentFenceNeedsSettledDocumentAndSeal() {
    QFETCH(bool, settleFirst);
    Session s;
    QVERIFY(mapRaw(s)); QVERIFY(presentAgain(s.page));
    QVERIFY(s.page->focusEmbedded());
    const QSize buffer = rootBufferSize(s.page); QVERIFY(!buffer.isEmpty());
    s.page->armDocumentFence(QStringLiteral("7"));
    QVERIFY(s.page->isAwaitingContentReady());
    QVERIFY(!s.page->ownsKeyboardFocus());
    QVERIFY(!s.page->focusEmbedded());
    bool ok = false;
    if (settleFirst) s.page->setDocumentSettled(true);
    QVERIFY(runStep(s.client, QStringLiteral("seal-auto on 7"), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("color blue"), &ok)); QVERIFY(ok);
    QVERIFY(presentAgain(s.page));
    if (!settleFirst) {
      // A seal alone cannot lift a document fence while the document loads.
      QTest::qWait(150);
      QVERIFY(s.page->isAwaitingContentReady());
      s.page->setDocumentSettled(true);  // the sealed commit came after the fence
    }
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->isAwaitingContentReady(), 3000);
    QCOMPARE(certified(s.page), 1);
    QTRY_VERIFY_WITH_TIMEOUT(s.page->ownsKeyboardFocus(), 3000);
    finish(s);
  }
  void documentFenceNeedsSettledDocumentAndSeal_data() {
    QTest::addColumn<bool>("settleFirst");
    QTest::newRow("settled-then-sealed") << true;
    QTest::newRow("sealed-then-settled") << false;
  }

  void navigationFenceIgnoresOldDocumentFrames() {
    Session s;
    QVERIFY(mapRaw(s)); QVERIFY(presentAgain(s.page));
    bool ok = false;
    // The old document keeps painting frames of the same size while the new
    // one loads; then the broker learns the new document's identity.
    QVERIFY(runStep(s.client, QStringLiteral("seal-auto on 100"), &ok)); QVERIFY(ok);
    s.page->armDocumentFence(QString());
    s.page->setDocumentSettled(true);
    QVERIFY(runStep(s.client, QStringLiteral("color green"), &ok)); QVERIFY(ok);
    QVERIFY(presentAgain(s.page));
    QVERIFY(s.page->isAwaitingContentReady());     // document still unknown
    s.page->armDocumentFence(QStringLiteral("101"));
    s.page->setDocumentSettled(true);
    QVERIFY(runStep(s.client, QStringLiteral("color blue"), &ok)); QVERIFY(ok);
    QVERIFY(presentAgain(s.page)); QTest::qWait(150);
    QVERIFY(s.page->isAwaitingContentReady());     // same size, old document
    QCOMPARE(certified(s.page), 0);
    QVERIFY(runStep(s.client, QStringLiteral("seal-auto on 101"), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("color red"), &ok)); QVERIFY(ok);
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->isAwaitingContentReady(), 3000);
    QCOMPARE(certified(s.page), 1);
    finish(s);
  }

  void fencedFramesAreNotMisSized() {
    Session s;
    QVERIFY(mapRaw(s)); QVERIFY(presentAgain(s.page));
    const int misSized = s.page->misSizedFrames();
    s.page->armDocumentFence(QStringLiteral("9"));
    QVERIFY(presentAgain(s.page)); QVERIFY(presentAgain(s.page));
    QVERIFY(s.page->fencedFrames() >= 2);
    QCOMPARE(s.page->misSizedFrames(), misSized);
    finish(s);
  }

  void documentFenceSealBeforeNavigationDoesNotLift() {
    Session s;
    QVERIFY(mapRaw(s)); QVERIFY(presentAgain(s.page));
    const QSize buffer = rootBufferSize(s.page); QVERIFY(!buffer.isEmpty());
    bool ok = false;
    QVERIFY(runStep(s.client, sealLine(buffer), &ok)); QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("color green"), &ok)); QVERIFY(ok);
    QVERIFY(presentAgain(s.page));
    s.page->armDocumentFence(QStringLiteral("8"));
    s.page->setDocumentSettled(true);
    QTest::qWait(150);
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(certified(s.page), 0);
    finish(s);
  }

  void unsealedOrMismatchedFrameKeepsFence() {
    QFETCH(QString, kind);
    Session s;
    QVERIFY(mapRaw(s)); QVERIFY(presentAgain(s.page));
    const QSize buffer = rootBufferSize(s.page); QVERIFY(!buffer.isEmpty());
    bool ok = false;
    if (kind == QLatin1String("pre-arm")) {
      // Sealed and committed before the fence: no authority over it.
      QVERIFY(runStep(s.client, sealLine(buffer), &ok)); QVERIFY(ok);
      QVERIFY(runStep(s.client, QStringLiteral("color green"), &ok)); QVERIFY(ok);
      QVERIFY(presentAgain(s.page));
    }
    if (kind == QLatin1String("replayed-frame")) {
      QVERIFY(runStep(s.client, sealLine(buffer, QStringLiteral("7")), &ok)); QVERIFY(ok);
      QVERIFY(runStep(s.client, QStringLiteral("color green"), &ok)); QVERIFY(ok);
      QVERIFY(presentAgain(s.page));
    }
    s.page->armContentReadinessFence(s.page->size(), QStringLiteral("42"));
    QString seal;
    if (kind == QLatin1String("wrong-size")) seal = sealLine(buffer - QSize(10, 0));
    if (kind == QLatin1String("unknown-size")) seal = sealLine(QSize(0, 0));
    if (kind == QLatin1String("replayed-frame")) seal = sealLine(buffer, QStringLiteral("7"));
    if (kind == QLatin1String("recommit")) seal = sealLine(buffer);
    // Same size, but painted for another (older) document, or unidentified.
    if (kind == QLatin1String("other-document")) seal = sealLine(buffer, {}, QStringLiteral("41"));
    if (kind == QLatin1String("unknown-document")) seal = sealLine(buffer, {}, QStringLiteral("0"));
    if (!seal.isEmpty()) {
      QVERIFY(runStep(s.client, seal, &ok)); QVERIFY(ok);
    }
    // recommit: the pending client seal is never sent without a new attach,
    // and a commit of the already applied buffer cannot carry one.
    QVERIFY(runStep(s.client, kind == QLatin1String("recommit") ? QStringLiteral("commit")
                                                                 : QStringLiteral("color blue"), &ok));
    QVERIFY(ok);
    QVERIFY(presentAgain(s.page));
    QTest::qWait(150);
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(certified(s.page), 0);
    finish(s);
  }
  void unsealedOrMismatchedFrameKeepsFence_data() {
    QTest::addColumn<QString>("kind");
    for (const char *kind : {"unsealed", "wrong-size", "unknown-size", "pre-arm", "replayed-frame",
                             "recommit", "other-document", "unknown-document"})
      QTest::newRow(kind) << QString::fromLatin1(kind);
  }

  void securityFenceTimeoutFailsClosed() {
    Session s;
    QVERIFY(mapClient(s));
    s.page->armContentReadinessFence(QSize(640, 420), QStringLiteral("42"));
    QSignalSpy failed(s.page, &GeckoWaylandPageWindow::presentationFailed);
    QTimer resizeStorm;
    connect(&resizeStorm, &QTimer::timeout, s.page, [&] {
      s.page->armContentReadinessFence(QSize(640, 420), QStringLiteral("42"));
    });
    resizeStorm.start(50);
    // Past the deadline (a resize storm never extends it): fail closed
    // without killing the window. No picture is kept or shown, no input
    // reaches the page, and the fence keeps waiting for a certified paint.
    QTRY_VERIFY_WITH_TIMEOUT(s.page->inspect().value("fenceDeadlinesExpired").toInt() > 0, 6500);
    resizeStorm.stop();
    QVERIFY(failed.isEmpty());
    QVERIFY(!s.page->isStale());
    QVERIFY(s.page->hasSurface());
    QVERIFY(s.page->isAwaitingContentReady());
    QVERIFY(!s.page->focusEmbedded());
    QVERIFY(s.page->presentedFrame().isNull());
    // No copy of the page's content is retained: only the live window's
    // presentation budget stays reserved.
    QCOMPARE(s.compositor->counters().value("ownedCopyBytes").toInteger(),
             s.page->inspect().value("frameBudgetBytes").toInteger());
    QCOMPARE(s.page->inspect().value("retainedCopyBytes").toInteger(), qint64(0));
    finish(s);
  }

  void securityRetainedFrameBudget() {
    Session s;
    QVERIFY(mapClient(s));
    const qint64 before = s.compositor->counters().value("ownedCopyBytes").toInteger();
    s.page->armContentReadinessFence(QSize(640, 420), QStringLiteral("42"));
    const qint64 retained = s.page->inspect().value("retainedCopyBytes").toInteger();
    QVERIFY(retained > 0);
    QCOMPARE(s.compositor->counters().value("ownedCopyBytes").toInteger(), before + retained);
    finish(s);
  }

  void securityRetainedAndReplacementExceedBudget() {
    Session s;
    const qreal dpr = qEnvironmentVariable("QT_SCALE_FACTOR").toDouble();
    const QSize device = (QSizeF(400, 300) * dpr).toSize();
    const qint64 pixels = qint64(device.width()) * device.height() * 4;
    const qint64 snapshot = 400 * 300 * 4;
    // Exactly enough for the presentation peak, the current raw snapshot
    // and its retained scene. A replacement needs an additional reservation.
    QVERIFY(mapRaw(s, QStringLiteral("red"), {}, [=](GeckoWaylandCompositor::Options &o) {
      o.maxCopyBytesPerClient = 4 * pixels + 2 * snapshot;
    }));
    QVERIFY(presentAgain(s.page));
    s.page->armContentReadinessFence(QSize(640, 420), QStringLiteral("42"));
    QSignalSpy gone(s.compositor.get(), &GeckoWaylandCompositor::clientGone);
    s.client.process->write("color blue\n");
    QVERIFY2(gone.wait(5000), "retained scene plus replacement bypassed the memory limit");
    QVERIFY(!s.page->isPresentable());
    QVERIFY(!s.page->focusEmbedded());
    finish(s);
  }

  void securityRetentionExhaustionFailsClosed() {
    Session s;
    QVERIFY(mapClient(s));
    const auto before = s.compositor->counters().value("ownedCopyBytes").toInteger();
    s.compositor->setMaxCopyBytesForTesting(before);
    s.page->armContentReadinessFence(QSize(640, 420), QStringLiteral("42"));
    QVERIFY(s.page->hasPresentationFailed());
    QVERIFY(s.page->isStale());
    QVERIFY(!s.page->focusEmbedded());
    QVERIFY(s.page->presentedFrame().isNull());
    QCOMPARE(s.compositor->counters().value("ownedCopyBytes").toInteger(), qint64(0));
    finish(s);
  }

  void securityRepeatedShrinkAndIdentityChange() {
    Session s;
    QVERIFY(mapClient(s));
    s.page->setResizeContentToViewport(true);
    for (QSize target : {QSize(640, 420), QSize(200, 150), QSize(400, 300)}) {
      s.page->armContentReadinessFence(target, QStringLiteral("42"));
      s.top->resize(target);
      s.container->resize(target);
      s.page->resize(target);
      QVERIFY(!s.page->focusEmbedded());
      s.page->notifyContentReady(target, QStringLiteral("42"));
      QVERIFY(s.page->isAwaitingContentReady());
    }
    s.page->invalidateContent(QStringLiteral("navigation while waiting"));
    QVERIFY(!s.page->hasSurface());
    QVERIFY(!s.page->focusEmbedded());
    QVERIFY(s.page->presentedFrame().isNull());
    s.page->notifyContentReady(QSize(400, 300), QStringLiteral("42"));
    QVERIFY(!s.page->isPresentable());
    QCOMPARE(s.compositor->counters().value("ownedCopyBytes").toInteger(), qint64(0));
    finish(s);
  }

  void securityFenceDoesNotSendInputToAnotherWindow() {
    Session s;
    QVERIFY(mapClient(s));
    const QString tag = newTag("other");
    Client other = spawnClient(s.compositor->socketPath(), QStringLiteral("DNG-HOST ") + tag);
    QString why;
    QVERIFY2(s.compositor->registerHost(other.pid(), startTimeOf(other.pid()), 1, &why), qPrintable(why));
    auto *pageB = showExtraPage(s, {other.pid(), tag, 1, QStringLiteral("other-window")}, &why);
    QVERIFY2(pageB, qPrintable(why));
    go(other);
    QVERIFY(waitQuadrants(pageB, QSize(400, 300)));
    QTest::mouseMove(pageB, QPoint(50, 50));
    QVERIFY(waitEvent(other.out, ev("mouse")));
    QVERIFY(s.page->focusEmbedded());
    s.page->armContentReadinessFence(QSize(640, 420), QStringLiteral("42"));
    QVERIFY(pageB->focusEmbedded());
    QTest::keyClick(s.page, Qt::Key_X);
    QTest::mouseClick(s.page, Qt::LeftButton, Qt::NoModifier, QPoint(50, 50));
    QWheelEvent wheel(QPointF(50, 50), s.page->mapToGlobal(QPointF(50, 50)), {}, QPoint(0, 120),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(s.page, &wheel);
    QTest::keyClick(pageB, Qt::Key_Y);
    QVERIFY(waitEvent(other.out, keyEv(Qt::Key_Y, "release")));
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_X)), 0);
    QCOMPARE(countEvents(other.out, keyEv(Qt::Key_X)), 0);
    QCOMPARE(countEvents(s.client.out, ev("mouse")), 0);
    QCOMPARE(countEvents(other.out, ev("wheel")), 0);
    // Hidden while fenced: its pictures are dropped, the surface stays (a
    // navigation hides pages briefly), and it still takes no input.
    s.container->hide();
    QTRY_VERIFY(s.page->presentedFrame().isNull());
    QVERIFY(!s.page->isStale());
    QVERIFY(s.page->hasSurface());
    QVERIFY(s.page->isAwaitingContentReady());
    QVERIFY(pageB->isPresentable());
    QVERIFY(pageB->ownsKeyboardFocus());
    s.container->show();
    QTest::keyClick(s.page, Qt::Key_X);
    QTest::qWait(300);
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(countEvents(s.client.out, keyEv(Qt::Key_X)), 0);
    QCOMPARE(countEvents(other.out, keyEv(Qt::Key_X)), 0);
    s.extraClients.push_back(std::move(other));
    finish(s);
  }

  void fencePreservesSceneButRejectsUnprovenCertification() {
    Session s;
    const QSize initialSize(400, 300);
    const QSize targetSize(640, 420);
    QVERIFY(mapGtk(s, {}, initialSize));
    s.page->setResizeContentToViewport(true);
    QVERIFY(s.page->hasSurface());
    QVERIFY(waitQuadrants(s.page, initialSize));
    QCOMPARE(s.page->presentedFrame().text("dngSized"), QStringLiteral("1"));
    QCOMPARE(s.page->presentedFrame().text("dngResizeScaled"), QStringLiteral("0"));

    // 1. Arm fence for targetSize with document ID "doc-42"
    s.page->armContentReadinessFence(targetSize, QStringLiteral("doc-42"));
    QVERIFY(s.page->isAwaitingContentReady());

    // 2. Resize page and top-level
    s.top->resize(targetSize);
    s.container->resize(targetSize);
    s.page->resize(targetSize);

    // 3. Wait until GTK client has painted at targetSize and committed
    QVERIFY(waitEvent(s.client.out, [targetSize](const QJsonObject &e) {
      return e.value("ev").toString() == "paint" && e.value("w").toInt() == targetSize.width() &&
             e.value("h").toInt() == targetSize.height();
    }));
    QTest::qWait(100);

    // 4. While fence is armed, even though GTK committed at 640x420, scene is preserved as scaled
    QVERIFY(s.page->isAwaitingContentReady());
    QCOMPARE(s.page->presentedFrame().text("dngResizeScaled"), QStringLiteral("1"));
    QCOMPARE(s.page->presentedFrame().text("dngSized"), QStringLiteral("0"));

    // 5. Mismatched notifications do NOT disarm the fence
    s.page->notifyContentReady(targetSize, QStringLiteral("wrong-doc"));
    QVERIFY(s.page->isAwaitingContentReady());
    s.page->notifyContentReady(QSize(500, 500), QStringLiteral("doc-42"));
    QVERIFY(s.page->isAwaitingContentReady());

    // Even matching legacy IPC is not a trusted Wayland commit proof.
    s.page->notifyContentReady(targetSize, QStringLiteral("doc-42"));
    QVERIFY(s.page->isAwaitingContentReady());
    QVERIFY(!s.page->focusEmbedded());
    finish(s);
  }

  void documentFenceTracksPageResizeAndReconfiguresAfterHide() {
    Session s;
    QVERIFY(mapRaw(s));
    QVERIFY(presentAgain(s.page));
    bool ok = false;

    // 1. Arm a document fence at the current viewport size (e.g. closing New Tab
    //    while the bookmark bar is visible), hide the container (tab-close
    //    reparenting), and grow the page to the returning website's height
    //    without an explicit adapter re-arm.
    s.page->armDocumentFence(QStringLiteral("77"));
    s.page->setDocumentSettled(true);
    QVERIFY(s.page->isAwaitingContentReady());

    const int configuresBeforeHide = s.page->inspect().value("configuresSent").toInt();
    s.container->hide();
    QTRY_VERIFY(s.page->presentedFrame().isNull());
    QVERIFY(s.page->isAwaitingContentReady());

    // Re-showing at the same size must send a fresh configure so a static or
    // paused page repaints after QEvent::Hide dropped the prior content.
    s.container->show();
    QTRY_VERIFY_WITH_TIMEOUT(s.page->inspect().value("configuresSent").toInt() > configuresBeforeHide, 2000);
    QVERIFY(s.page->isAwaitingContentReady());

    // Growing the page (bookmark bar hiding on return to YouTube) must update
    // the fence target size so the returning document's sealed frame lifts it.
    const QSize taller(400, 340);
    s.top->resize(taller);
    s.container->resize(taller);
    s.page->resize(taller);
    QVERIFY(runStep(s.client, QStringLiteral("seal-auto on 77"), &ok));
    QVERIFY(ok);
    QVERIFY(runStep(s.client, QStringLiteral("color green"), &ok));
    QVERIFY(ok);
    QTRY_VERIFY_WITH_TIMEOUT(!s.page->isAwaitingContentReady(), 3000);
    QCOMPARE(certified(s.page), 1);
    finish(s);
  }
};

int main(int argc, char **argv) {
  const rlimit noCore{0, 0};
  setrlimit(RLIMIT_CORE, &noCore);
  // Never reach the operator's session, whatever the caller left set.
  if (qgetenv("QT_QPA_PLATFORM") != "offscreen") qFatal("QT_QPA_PLATFORM must be offscreen");
  if (!qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") || !qEnvironmentVariableIsEmpty("DISPLAY"))
    qFatal("WAYLAND_DISPLAY/DISPLAY must be unset");
  QApplication app(argc, argv);
  TestGeckoWaylandCompositor test;
  return QTest::qExec(&test, argc, argv);
}

#include "tst_gecko_wayland_compositor.moc"
