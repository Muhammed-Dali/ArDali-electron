// zwp_linux_dmabuf_v1 v4 server: protocol behaviour with a real libwayland
// client on a socketpair in this process. memfds stand in for dma-bufs: this
// is admission/ownership evidence only, never import or hardware evidence.
#include "gecko_wayland_linux_dmabuf.h"
#include "linux-dmabuf-v1-client-protocol.h"

#include <QtTest>
#include <wayland-client.h>
#include <wayland-server-core.h>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <cstring>

using namespace dalinira::engine::wayland;

namespace {
int openFds() {
  int n = 0;
  if (DIR *d = opendir("/proc/self/fd")) {
    while (readdir(d)) ++n;
    closedir(d);
  }
  return n;
}

int memfdOf(qint64 bytes) {
  const int fd = memfd_create("dmabuf-stand-in", MFD_CLOEXEC);
  if (fd >= 0 && ftruncate(fd, bytes) != 0) {
    close(fd);
    return -1;
  }
  return fd;
}

struct Feedback {
  int tableFd = -1;
  quint32 tableSize = 0;
  QByteArray mainDevice, targetDevice;
  QVector<quint16> indices;
  int tranchesDone = 0;
  bool done = false;
  ~Feedback() {
    if (tableFd >= 0) close(tableFd);
  }
};

void fbDone(void *data, zwp_linux_dmabuf_feedback_v1 *) { static_cast<Feedback *>(data)->done = true; }
void fbTable(void *data, zwp_linux_dmabuf_feedback_v1 *, int32_t fd, uint32_t size) {
  auto *f = static_cast<Feedback *>(data);
  if (f->tableFd >= 0) close(f->tableFd);
  f->tableFd = fd;
  f->tableSize = size;
}
void fbMain(void *data, zwp_linux_dmabuf_feedback_v1 *, wl_array *dev) {
  static_cast<Feedback *>(data)->mainDevice = QByteArray(static_cast<const char *>(dev->data), int(dev->size));
}
void fbTrancheDone(void *data, zwp_linux_dmabuf_feedback_v1 *) { ++static_cast<Feedback *>(data)->tranchesDone; }
void fbTarget(void *data, zwp_linux_dmabuf_feedback_v1 *, wl_array *dev) {
  static_cast<Feedback *>(data)->targetDevice = QByteArray(static_cast<const char *>(dev->data), int(dev->size));
}
void fbFormats(void *data, zwp_linux_dmabuf_feedback_v1 *, wl_array *indices) {
  auto *f = static_cast<Feedback *>(data);
  const auto *p = static_cast<const quint16 *>(indices->data);
  for (size_t i = 0; i < indices->size / sizeof(quint16); ++i) f->indices.append(p[i]);
}
void fbFlags(void *, zwp_linux_dmabuf_feedback_v1 *, uint32_t) {}
const zwp_linux_dmabuf_feedback_v1_listener kFeedbackListener = {fbDone, fbTable, fbMain, fbTrancheDone,
                                                                  fbTarget, fbFormats, fbFlags};

struct ParamsResult {
  wl_buffer *created = nullptr;
  bool failed = false;
};
void paramsCreated(void *data, zwp_linux_buffer_params_v1 *, wl_buffer *buffer) {
  static_cast<ParamsResult *>(data)->created = buffer;
}
void paramsFailed(void *data, zwp_linux_buffer_params_v1 *) { static_cast<ParamsResult *>(data)->failed = true; }
const zwp_linux_buffer_params_v1_listener kParamsListener = {paramsCreated, paramsFailed};

// One compositor-side display and one real client connected by a socketpair.
struct Pair {
  wl_display *server = wl_display_create();
  wl_client *serverClient = nullptr;
  wl_display *client = nullptr;
  wl_registry *registry = nullptr;
  zwp_linux_dmabuf_v1 *dmabuf = nullptr;
  LinuxDmabufServer dmabufServer;
  bool admitted = true;
  static void global(void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t version) {
    auto *p = static_cast<Pair *>(data);
    if (std::strcmp(interface, zwp_linux_dmabuf_v1_interface.name) == 0 && version >= 4)
      p->dmabuf = static_cast<zwp_linux_dmabuf_v1 *>(
          wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, 4));
  }
  static void globalRemove(void *, wl_registry *, uint32_t) {}
  bool start(int maxBuffers = 32, QString *why = nullptr) {
    LinuxDmabufServer::Config config;
    config.formats = {{DmaBufArgb8888, 0, false}, {DmaBufXrgb8888, 0, false}};
    config.mainDevice = makedev(226, 128);
    config.maxBuffersPerClient = maxBuffers;
    config.admitted = [this](wl_client *) { return admitted; };
    if (!dmabufServer.create(server, config, why)) return false;
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0) return false;
    serverClient = wl_client_create(server, fds[0]);
    client = wl_display_connect_to_fd(fds[1]);
    if (!serverClient || !client) return false;
    registry = wl_display_get_registry(client);
    static const wl_registry_listener listener = {global, globalRemove};
    wl_registry_add_listener(registry, &listener, this);
    pump();
    return true;
  }
  void pump(int rounds = 40) {
    for (int i = 0; i < rounds && client; ++i) {
      wl_display_flush(client);
      wl_event_loop_dispatch(wl_display_get_event_loop(server), 0);
      wl_display_flush_clients(server);
      if (wl_display_get_error(client)) return;
      while (wl_display_prepare_read(client) != 0) wl_display_dispatch_pending(client);
      pollfd pfd{wl_display_get_fd(client), POLLIN, 0};
      if (poll(&pfd, 1, 0) > 0)
        wl_display_read_events(client);
      else
        wl_display_cancel_read(client);
      wl_display_dispatch_pending(client);
    }
  }
  int clientError() const { return client ? wl_display_get_error(client) : 0; }
  uint32_t protocolErrorCode() const {
    const wl_interface *iface = nullptr;
    uint32_t id = 0;
    return client ? wl_display_get_protocol_error(client, &iface, &id) : 0;
  }
  wl_resource *serverResource(void *proxy) const {
    return wl_client_get_object(serverClient, wl_proxy_get_id(static_cast<wl_proxy *>(proxy)));
  }
  ~Pair() {
    if (client) wl_display_disconnect(client);
    // wl_display_destroy() does not destroy clients (and so their resources
    // and the server end of the socket): a compositor must do it first.
    wl_display_destroy_clients(server);
    dmabufServer.destroy();
    wl_display_destroy(server);
  }
};

zwp_linux_buffer_params_v1 *paramsWith(Pair &p, int fd, uint32_t plane, uint32_t offset, uint32_t stride,
                                       quint64 modifier = 0) {
  auto *params = zwp_linux_dmabuf_v1_create_params(p.dmabuf);
  zwp_linux_buffer_params_v1_add(params, fd, plane, offset, stride, uint32_t(modifier >> 32),
                                 uint32_t(modifier & 0xffffffff));
  return params;
}
}  // namespace

class TestLinuxDmabuf : public QObject {
  Q_OBJECT
  int fdsAtStart = 0;
 private slots:
  void init() { fdsAtStart = openFds(); }
  void cleanup() { QCOMPARE(openFds(), fdsAtStart); }  // no descriptor leaks

  void feedbackAdvertisesExactlyTheImporterFormats() {
    Pair p;
    QVERIFY(p.start());
    QVERIFY(p.dmabuf);
    Feedback f;
    auto *feedback = zwp_linux_dmabuf_v1_get_default_feedback(p.dmabuf);
    zwp_linux_dmabuf_feedback_v1_add_listener(feedback, &kFeedbackListener, &f);
    p.pump();
    QVERIFY(f.done);
    QCOMPARE(f.tranchesDone, 1);
    QCOMPARE(f.tableSize, quint32(2 * 16));
    QVERIFY(f.tableFd >= 0);
    // The table is sealed read-only and contains format/modifier pairs.
    QVERIFY((fcntl(f.tableFd, F_GET_SEALS) & F_SEAL_WRITE) != 0);
    void *map = mmap(nullptr, f.tableSize, PROT_READ, MAP_PRIVATE, f.tableFd, 0);
    QVERIFY(map != MAP_FAILED);
    const auto *entry = static_cast<const quint32 *>(map);
    QCOMPARE(entry[0], DmaBufArgb8888);
    QCOMPARE(entry[4], DmaBufXrgb8888);
    QCOMPARE(*reinterpret_cast<const quint64 *>(entry + 2), quint64(0));
    munmap(map, f.tableSize);
    const dev_t dev = makedev(226, 128);
    QCOMPARE(f.mainDevice, QByteArray(reinterpret_cast<const char *>(&dev), sizeof dev));
    QCOMPARE(f.targetDevice, f.mainDevice);
    QCOMPARE(f.indices, QVector<quint16>({0, 1}));
    zwp_linux_dmabuf_feedback_v1_destroy(feedback);
  }

  void validImmediateBufferOwnsItsDescriptors() {
    Pair p;
    QVERIFY(p.start());
    const int fd = memfdOf(256 * 32);
    QVERIFY(fd >= 0);
    auto *params = paramsWith(p, fd, 0, 0, 256);
    wl_buffer *buffer = zwp_linux_buffer_params_v1_create_immed(params, 64, 32, DmaBufArgb8888, 0);
    zwp_linux_buffer_params_v1_destroy(params);
    close(fd);  // the client's own copy; the server must hold its duplicate
    p.pump();
    QCOMPARE(p.clientError(), 0);
    QCOMPARE(p.dmabufServer.liveBuffers(), 1);
    auto server = LinuxDmabufServer::buffer(p.serverResource(buffer));
    QVERIFY(server);
    const auto &layout = server->descriptors.layout();
    QCOMPARE(layout.pixels, QSize(64, 32));
    QCOMPARE(layout.format, DmaBufArgb8888);
    QCOMPARE(layout.planes.size(), 1);
    QCOMPARE(layout.planes[0].stride, quint32(256));
    const int serverFd = layout.planes[0].fd;
    QCOMPARE(fcntl(serverFd, F_GETFD), FD_CLOEXEC);
    wl_buffer_destroy(buffer);
    p.pump();
    QCOMPARE(p.dmabufServer.liveBuffers(), 0);
    QCOMPARE(fcntl(serverFd, F_GETFD), FD_CLOEXEC);
    server.reset();
    QCOMPARE(fcntl(serverFd, F_GETFD), -1);
  }

  void asynchronousCreateReportsCreated() {
    Pair p;
    QVERIFY(p.start());
    const int fd = memfdOf(256 * 32);
    auto *params = paramsWith(p, fd, 0, 0, 256);
    ParamsResult result;
    zwp_linux_buffer_params_v1_add_listener(params, &kParamsListener, &result);
    zwp_linux_buffer_params_v1_create(params, 64, 32, DmaBufXrgb8888, 0);
    close(fd);
    p.pump();
    QVERIFY(result.created);
    QVERIFY(!result.failed);
    QVERIFY(LinuxDmabufServer::buffer(p.serverResource(result.created)));
    wl_buffer_destroy(result.created);
    zwp_linux_buffer_params_v1_destroy(params);
    p.pump();
    QCOMPARE(p.dmabufServer.liveBuffers(), 0);
  }

  // Not negotiated (a tiled modifier, unsupported flags): failed, never a buffer.
  void unnegotiatedLayoutsFailWithoutABuffer_data() {
    QTest::addColumn<quint64>("modifier");
    QTest::addColumn<uint>("flags");
    QTest::addColumn<uint>("format");
    QTest::newRow("tiled-modifier") << quint64(0x0100000000000001ULL) << 0u << uint(DmaBufArgb8888);
    QTest::newRow("y-invert-flag") << quint64(0) << 1u << uint(DmaBufArgb8888);
    QTest::newRow("unknown-format") << quint64(0) << 0u << 0x3231564eu;  // NV12
  }
  void unnegotiatedLayoutsFailWithoutABuffer() {
    QFETCH(quint64, modifier);
    QFETCH(uint, flags);
    QFETCH(uint, format);
    Pair p;
    QVERIFY(p.start());
    const int fd = memfdOf(256 * 32);
    auto *params = paramsWith(p, fd, 0, 0, 256, modifier);
    ParamsResult result;
    zwp_linux_buffer_params_v1_add_listener(params, &kParamsListener, &result);
    zwp_linux_buffer_params_v1_create(params, 64, 32, format, flags);
    close(fd);
    p.pump();
    QVERIFY(result.failed);
    QVERIFY(!result.created);
    QCOMPARE(p.dmabufServer.liveBuffers(), 0);
    QCOMPARE(p.clientError(), 0);
    zwp_linux_buffer_params_v1_destroy(params);
    p.pump();
  }

  void invalidImmediateLayoutIsAProtocolError() {
    Pair p;
    QVERIFY(p.start());
    const int fd = memfdOf(256 * 32);
    auto *params = paramsWith(p, fd, 0, 0, 4);  // stride too small for 64 px
    zwp_linux_buffer_params_v1_create_immed(params, 64, 32, DmaBufArgb8888, 0);
    close(fd);
    p.pump();
    QVERIFY(p.clientError() != 0);
    QCOMPARE(p.protocolErrorCode(), uint32_t(ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER));
    QCOMPARE(p.dmabufServer.liveBuffers(), 0);
  }

  void paramsMisuseIsAProtocolError_data() {
    QTest::addColumn<int>("misuse");
    QTest::addColumn<uint>("error");
    QTest::newRow("plane-set-twice") << 0 << uint(ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_SET);
    QTest::newRow("plane-index-4") << 1 << uint(ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_IDX);
    QTest::newRow("params-reused") << 2 << uint(ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED);
    QTest::newRow("plane-gap") << 3 << uint(ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INCOMPLETE);
    QTest::newRow("zero-size") << 4 << uint(ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_DIMENSIONS);
  }
  void paramsMisuseIsAProtocolError() {
    QFETCH(int, misuse);
    QFETCH(uint, error);
    Pair p;
    QVERIFY(p.start());
    const int a = memfdOf(256 * 32), b = memfdOf(256 * 32);
    auto *params = zwp_linux_dmabuf_v1_create_params(p.dmabuf);
    switch (misuse) {
      case 0:
        zwp_linux_buffer_params_v1_add(params, a, 0, 0, 256, 0, 0);
        zwp_linux_buffer_params_v1_add(params, b, 0, 0, 256, 0, 0);
        break;
      case 1:
        zwp_linux_buffer_params_v1_add(params, a, 4, 0, 256, 0, 0);
        break;
      case 2:
        zwp_linux_buffer_params_v1_add(params, a, 0, 0, 256, 0, 0);
        zwp_linux_buffer_params_v1_create(params, 64, 32, DmaBufArgb8888, 0);
        zwp_linux_buffer_params_v1_create(params, 64, 32, DmaBufArgb8888, 0);
        break;
      case 3:
        zwp_linux_buffer_params_v1_add(params, a, 1, 0, 256, 0, 0);
        zwp_linux_buffer_params_v1_create(params, 64, 32, DmaBufArgb8888, 0);
        break;
      case 4:
        zwp_linux_buffer_params_v1_add(params, a, 0, 0, 256, 0, 0);
        zwp_linux_buffer_params_v1_create(params, 0, 32, DmaBufArgb8888, 0);
        break;
    }
    close(a);
    close(b);
    p.pump();
    QVERIFY(p.clientError() != 0);
    QCOMPARE(p.protocolErrorCode(), uint32_t(error));
  }

  void unadmittedClientCannotBind() {
    Pair p;
    p.admitted = false;
    QVERIFY(p.start());
    QVERIFY(p.clientError() != 0);
    QCOMPARE(p.dmabufServer.liveBuffers(), 0);
  }

  void perClientBufferLimitFailsCleanly() {
    Pair p;
    QVERIFY(p.start(2));
    QVector<wl_buffer *> buffers;
    ParamsResult third;
    for (int i = 0; i < 3; ++i) {
      const int fd = memfdOf(256 * 32);
      auto *params = paramsWith(p, fd, 0, 0, 256);
      ParamsResult *result = i == 2 ? &third : new ParamsResult;
      zwp_linux_buffer_params_v1_add_listener(params, &kParamsListener, result);
      zwp_linux_buffer_params_v1_create(params, 64, 32, DmaBufArgb8888, 0);
      close(fd);
      p.pump();
      if (i < 2) {
        QVERIFY(result->created);
        buffers.append(result->created);
        delete result;
      }
      zwp_linux_buffer_params_v1_destroy(params);
    }
    QVERIFY(third.failed);
    QCOMPARE(p.dmabufServer.liveBuffers(), 2);
    for (auto *b : buffers) wl_buffer_destroy(b);
    p.pump();
    QCOMPARE(p.dmabufServer.liveBuffers(), 0);
  }

  void invalidConfigurationIsRefused() {
    wl_display *display = wl_display_create();
    LinuxDmabufServer server;
    LinuxDmabufServer::Config config;
    QString why;
    QVERIFY(!server.create(display, config, &why));  // no formats/admission/device
    config.formats = {{DmaBufArgb8888, 0, true}};      // external-only
    config.mainDevice = makedev(226, 128);
    config.admitted = [](wl_client *) { return true; };
    QVERIFY(!server.create(display, config, &why));
    QVERIFY(!server.isCreated());
    wl_display_destroy(display);
  }

  void otherBuffersAreNotDmabuf() {
    QVERIFY(!LinuxDmabufServer::buffer(nullptr));
  }
};

QTEST_GUILESS_MAIN(TestLinuxDmabuf)
#include "tst_gecko_wayland_linux_dmabuf.moc"
