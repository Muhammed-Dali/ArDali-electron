#include "gecko_wayland_compositor.h"
#include "gecko_wayland_clipboard.h"
#include "gecko_wayland_text_input.h"
#include "gecko_wayland_linux_dmabuf.h"
#include "gecko_wayland_qt_buffer_registry.h"

#include <QDebug>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QWindow>
#include <QRegularExpression>
#include <QTimer>
#include <QWaylandClient>
#include <QWaylandCompositor>
#include <QWaylandSeat>
#include <QWaylandSurface>
#include <QWaylandViewporter>
#include <QWaylandXdgDecorationManagerV1>
#include <QWaylandXdgShell>
#include <QWaylandOutput>
#include <QWaylandOutputMode>
#include <QtMath>

#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include "dng-frame-seal-v1-server-protocol.h"

#include <cerrno>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "gecko_wayland_fractional_scale.h"
#include "gecko_wayland_keyboard.h"
#include "gecko_wayland_session_keyboard.h"
#include "gecko_wayland_page_window.h"
#include <QJsonArray>

namespace dalinira::engine::wayland {

class HostBootstrapOutput final : public QWaylandOutput {
 public:
  HostBootstrapOutput(GeckoWaylandCompositor *owner, qint64 pid)
      : QWaylandOutput(owner->waylandCompositor(), nullptr), owner_(owner), pid_(pid) {}
  void initialize() override {
    if (initialized_) return;
    initialized_ = true;
    owner_->beginOutputInit(this,pid_);
    QWaylandOutput::initialize();
    owner_->endOutputInit(this);
  }
 private:
  GeckoWaylandCompositor *owner_;
  qint64 pid_;
  bool initialized_ = false;
};

namespace {

const QLatin1String kTitlePrefix("DNG-HOST ");

// GTK3 defers seat setup until it has a data-device manager, and GTK/Gecko
// create a wl_data_source on every copy (Ctrl+C) and drag. Exposing Qt's real
// manager would enable unbrokered transfers between clients; refusing with a
// protocol error (the first version of this endpoint) disconnects the whole
// Gecko host — every tab — the first time a user copies text. This separate
// v1 endpoint is inert instead:
//  - data sources can be created (at most kMaxInertSources live per client)
//    and offered MIME types are ignored;
//  - set_selection(source) keeps that source as the client's own selection
//    (the previous one gets wl_data_source.cancelled, as when another client
//    takes the selection); set_selection(NULL) clears it;
//  - start_drag cancels its source at once: no drag happens;
//  - no wl_data_offer is ever created and wl_data_source.send is never sent:
//    no file descriptor and no byte ever moves between clients, and nothing
//    reaches the desktop clipboard.
// Stage 3 replaces this with a brokered selection/drag service.
constexpr int kMaxInertSources = 16;
constexpr int kMaxInertDevices = 8;
const char kSelectedMark = 0;  // user data of the source that is the client's selection
void sourceOffer(wl_client *, wl_resource *, const char *) {}
void releaseEmptyResource(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
const struct wl_data_source_interface inertSource = {sourceOffer, releaseEmptyResource, nullptr};
wl_iterator_result cancelSelected(wl_resource *resource, void *keep) {
  if (wl_resource_instance_of(resource, &wl_data_source_interface, &inertSource) && resource != keep &&
      wl_resource_get_user_data(resource) == &kSelectedMark) {
    wl_resource_set_user_data(resource, nullptr);
    wl_data_source_send_cancelled(resource);
  }
  return WL_ITERATOR_CONTINUE;
}
void inertDrag(wl_client *, wl_resource *, wl_resource *source, wl_resource *, wl_resource *, uint32_t) {
  if (source) wl_data_source_send_cancelled(source);
}
// Counts (for counters()): the device's user data is the compositor's
// selection counter, set at creation and valid while the display lives.
void inertSelection(wl_client *client, wl_resource *device, wl_resource *source, uint32_t) {
  if (auto *count = static_cast<int *>(wl_resource_get_user_data(device)); count && source) ++*count;
  wl_client_for_each_resource(client, cancelSelected, source);
  if (source) wl_resource_set_user_data(source, const_cast<char *>(&kSelectedMark));
}
const struct wl_data_device_interface emptyDevice = {inertDrag, inertSelection, releaseEmptyResource};
struct InstanceCount {
  const wl_interface *interface;
  const void *implementation;
  int n = 0;
};
wl_iterator_result countInstances(wl_resource *resource, void *data) {
  auto *count = static_cast<InstanceCount *>(data);
  if (wl_resource_instance_of(resource, count->interface, count->implementation)) ++count->n;
  return WL_ITERATOR_CONTINUE;
}
int instancesOf(wl_client *client, const wl_interface *interface, const void *implementation) {
  InstanceCount count{interface, implementation};
  wl_client_for_each_resource(client, countInstances, &count);
  return count.n;
}
void inertDataSource(wl_client *client, wl_resource *manager, uint32_t id) {
  if (instancesOf(client, &wl_data_source_interface, &inertSource) >= kMaxInertSources) {
    wl_resource_post_no_memory(manager);
    return;
  }
  wl_resource *source = wl_resource_create(client, &wl_data_source_interface, 1, id);
  if (!source) { wl_resource_post_no_memory(manager); return; }
  wl_resource_set_implementation(source, &inertSource, nullptr, nullptr);
}
void emptyDataDevice(wl_client *client, wl_resource *manager, uint32_t id, wl_resource *) {
  if (instancesOf(client, &wl_data_device_interface, &emptyDevice) >= kMaxInertDevices) {
    wl_resource_post_no_memory(manager);
    return;
  }
  wl_resource *device = wl_resource_create(client, &wl_data_device_interface, 1, id);
  if (!device) { wl_resource_post_no_memory(manager); return; }
  wl_resource_set_implementation(device, &emptyDevice, wl_resource_get_user_data(manager), nullptr);
  // No selection event: this endpoint never has an offer to announce.
}
const struct wl_data_device_manager_interface emptyManager = {inertDataSource, emptyDataDevice, releaseEmptyResource};
void bindEmptyManager(wl_client *client, void *selections, uint32_t, uint32_t id) {
  if (instancesOf(client, &wl_data_device_manager_interface, &emptyManager) >= 4) {  // fatal by design
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource *manager = wl_resource_create(client, &wl_data_device_manager_interface, 1, id);
  if (!manager) { wl_client_post_no_memory(client); return; }
  wl_resource_set_implementation(manager, &emptyManager, selections, nullptr);
}

// GTK3 on Wayland checks org_kde_kwin_server_decoration_manager (not
// zxdg_decoration_manager_v1) in gdk_wayland_display_prefers_ssd() to decide
// whether top-level GtkWindows add a client-side headerbar. Announcing Server
// mode (2) suppresses GTK3's client-side title bar on embedded pages.
constexpr uint32_t kKdeServerDecorationModeServer = 2u;
extern const struct wl_interface kKdeServerDecorationInterface;
const struct wl_interface *kKdeDecorationModeTypes[] = {nullptr};
const struct wl_interface *kKdeDecorationCreateTypes[] = {&kKdeServerDecorationInterface, &wl_surface_interface};
const struct wl_message kKdeDecorationRequests[] = {
    {"release", "", kKdeDecorationModeTypes},
    {"request_mode", "u", kKdeDecorationModeTypes},
};
const struct wl_message kKdeDecorationEvents[] = {
    {"mode", "u", kKdeDecorationModeTypes},
};
const struct wl_interface kKdeServerDecorationInterface = {
    "org_kde_kwin_server_decoration", 1, 2, kKdeDecorationRequests, 1, kKdeDecorationEvents,
};
const struct wl_message kKdeDecorationManagerRequests[] = {
    {"create", "no", kKdeDecorationCreateTypes},
};
const struct wl_message kKdeDecorationManagerEvents[] = {
    {"default_mode", "u", kKdeDecorationModeTypes},
};
const struct wl_interface kKdeServerDecorationManagerInterface = {
    "org_kde_kwin_server_decoration_manager", 1, 1, kKdeDecorationManagerRequests, 1, kKdeDecorationManagerEvents,
};
void kdeDecorationRequestMode(wl_client *, wl_resource *resource, uint32_t) {
  wl_resource_post_event(resource, 0, kKdeServerDecorationModeServer);
}
struct KdeServerDecorationImpl {
  void (*release)(wl_client *, wl_resource *);
  void (*request_mode)(wl_client *, wl_resource *, uint32_t);
};
const KdeServerDecorationImpl kKdeDecorationImpl = {releaseEmptyResource, kdeDecorationRequestMode};
// A decoration lives with its surface: when the wl_surface is destroyed the
// decoration object becomes inert (the client still owns the object id and
// releases it; destroying it server-side would break the client) and no
// longer counts as live. Live: at most one per surface, kMaxLiveDecorations
// per client; all, inert included: kMaxDecorationObjects per client.
constexpr int kMaxLiveDecorations = 64;
constexpr int kMaxDecorationObjects = 256;
struct DecorationLink {
  wl_listener surfaceDestroyed;
  wl_resource *decoration = nullptr;
  wl_resource *surface = nullptr;
};
void unlinkDecoration(DecorationLink *link) {
  wl_list_remove(&link->surfaceDestroyed.link);
  if (link->decoration) wl_resource_set_user_data(link->decoration, nullptr);
  delete link;
}
void decorationSurfaceDestroyed(wl_listener *listener, void *) {
  DecorationLink *link = wl_container_of(listener, link, surfaceDestroyed);
  unlinkDecoration(link);
}
void decorationDestroyed(wl_resource *decoration) {
  if (auto *link = static_cast<DecorationLink *>(wl_resource_get_user_data(decoration))) {
    link->decoration = nullptr;
    unlinkDecoration(link);
  }
}
struct DecorationCount {
  int all = 0, live = 0;
  wl_resource *surface = nullptr;
  bool surfaceTaken = false;
};
wl_iterator_result countDecorations(wl_resource *resource, void *data) {
  auto *count = static_cast<DecorationCount *>(data);
  if (!wl_resource_instance_of(resource, &kKdeServerDecorationInterface, &kKdeDecorationImpl)) return WL_ITERATOR_CONTINUE;
  ++count->all;
  if (auto *link = static_cast<DecorationLink *>(wl_resource_get_user_data(resource))) {
    ++count->live;
    if (link->surface == count->surface) count->surfaceTaken = true;
  }
  return WL_ITERATOR_CONTINUE;
}
void kdeDecorationCreate(wl_client *client, wl_resource *manager, uint32_t id, wl_resource *surface) {
  DecorationCount count;
  count.surface = surface;
  wl_client_for_each_resource(client, countDecorations, &count);
  // Fatal by design (README "Caps"): a toolkit creates one per toplevel.
  if (count.all >= kMaxDecorationObjects || count.live >= kMaxLiveDecorations) {
    wl_resource_post_no_memory(manager);
    return;
  }
  wl_resource *decoration = wl_resource_create(client, &kKdeServerDecorationInterface, 1, id);
  if (!decoration) { wl_resource_post_no_memory(manager); return; }
  DecorationLink *link = nullptr;
  if (!count.surfaceTaken) {  // a second one for the same surface stays inert
    link = new DecorationLink;
    link->decoration = decoration;
    link->surface = surface;
    link->surfaceDestroyed.notify = decorationSurfaceDestroyed;
    wl_resource_add_destroy_listener(surface, &link->surfaceDestroyed);
  }
  wl_resource_set_implementation(decoration, &kKdeDecorationImpl, link, decorationDestroyed);
  wl_resource_post_event(decoration, 0, kKdeServerDecorationModeServer);
}
struct KdeServerDecorationManagerImpl {
  void (*create)(wl_client *, wl_resource *, uint32_t, wl_resource *);
};
const KdeServerDecorationManagerImpl kKdeDecorationManagerImpl = {kdeDecorationCreate};
const KdeServerDecorationManagerImpl *kdeManagerImpl() { return &kKdeDecorationManagerImpl; }
constexpr int kMaxManagerBinds = 4;  // per client and manager global; fatal by design
void bindKdeDecorationManager(wl_client *client, void *, uint32_t, uint32_t id);
const KdeServerDecorationManagerImpl *kdeManagerImpl();
void bindKdeDecorationManager(wl_client *client, void *, uint32_t, uint32_t id) {
  if (instancesOf(client, &kKdeServerDecorationManagerInterface, kdeManagerImpl()) >= kMaxManagerBinds) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource *manager = wl_resource_create(client, &kKdeServerDecorationManagerInterface, 1, id);
  if (!manager) { wl_client_post_no_memory(client); return; }
  wl_resource_set_implementation(manager, &kKdeDecorationManagerImpl, nullptr, nullptr);
  wl_resource_post_event(manager, 0, kKdeServerDecorationModeServer);
}

// dng_frame_seal_manager_v1: render-side provenance from the admitted host.
// Surface and buffer arguments are typed objects of the same connection
// (libwayland rejects anything else); the index binds a seal to the one
// commit that applies exactly that buffer.
void sealDestroy(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }
void sealSeal(wl_client *, wl_resource *resource, wl_resource *surface, wl_resource *buffer,
              uint32_t width, uint32_t height, uint32_t documentHi, uint32_t documentLo, uint32_t frameHi,
              uint32_t frameLo) {
  auto *index = static_cast<AppliedCommitIndex *>(wl_resource_get_user_data(resource));
  if (index)
    index->seal(surface, buffer, width, height, (quint64(documentHi) << 32) | documentLo,
                (quint64(frameHi) << 32) | frameLo);
}
// v2: EGL renderers (eglSwapBuffers attaches and commits) never hold their
// wl_buffer; the index binds this seal to the buffer the surface's very next
// commit attaches, then applies every v1 rule to it.
void sealNextCommit(wl_client *, wl_resource *resource, wl_resource *surface, uint32_t width, uint32_t height,
                    uint32_t documentHi, uint32_t documentLo, uint32_t frameHi, uint32_t frameLo) {
  auto *index = static_cast<AppliedCommitIndex *>(wl_resource_get_user_data(resource));
  if (index)
    index->sealNextCommit(surface, width, height, (quint64(documentHi) << 32) | documentLo,
                          (quint64(frameHi) << 32) | frameLo);
}
const struct dng_frame_seal_manager_v1_interface kFrameSealImpl = {sealDestroy, sealSeal, sealNextCommit};
void bindFrameSealManager(wl_client *client, void *data, uint32_t version, uint32_t id) {
  if (instancesOf(client, &dng_frame_seal_manager_v1_interface, &kFrameSealImpl) >= kMaxManagerBinds) {
    wl_client_post_no_memory(client);
    return;
  }
  wl_resource *manager = wl_resource_create(client, &dng_frame_seal_manager_v1_interface, qMin<int>(version, 2), id);
  if (!manager) { wl_client_post_no_memory(client); return; }
  wl_resource_set_implementation(manager, &kFrameSealImpl, data, nullptr);
}

// Interfaces an admitted client may bind. Everything else Qt creates by
// default (wl_data_device_manager, qt_* extensions, text input, wl_drm, ...)
// stays invisible until it is brokered (Stage 3).
bool interfaceAllowed(const char *name) {
  static const char *const allowed[] = {
      "wl_compositor", "wl_subcompositor", "wl_shm", "wl_seat", "wl_output", "xdg_wm_base",
      "zxdg_decoration_manager_v1", "org_kde_kwin_server_decoration_manager",
      "wp_viewporter", "wp_fractional_scale_manager_v1",
  };
  for (const char *a : allowed)
    if (std::strcmp(a, name) == 0) return true;
  return false;
}

// A global that only exists for the span of one wl_global_get_name() call
// (see beginOutputInit); hidden from every client, never bindable.
const struct wl_interface kNameProbeInterface = {"dng_output_name_probe", 1, 0, nullptr, 0, nullptr};
void probeBind(wl_client *, void *, uint32_t, uint32_t) {}

// A leftover <socket> + <socket>.lock from a compositor that died. libwayland
// opens the lock file O_CREAT | O_RDWR | O_CLOEXEC and holds
// flock(LOCK_EX | LOCK_NB) on it for the display's lifetime, then unlinks a
// stale socket itself. Reclaim (unlink both) only when the lock file exists,
// both are ours and not symlinks, and the same flock succeeds, i.e. no live
// display holds it; otherwise fail closed.
bool reclaimStaleEndpoint(const QByteArray &socketPath, bool *reclaimed, QString *why) {
  *reclaimed = false;
  const QByteArray lockPath = socketPath + ".lock";
  struct stat sock {}, lock {};
  const bool haveSocket = lstat(socketPath.constData(), &sock) == 0;
  if (!haveSocket && errno != ENOENT) {
    *why = QStringLiteral("%1: %2").arg(QFile::decodeName(socketPath), QString::fromLocal8Bit(strerror(errno)));
    return false;
  }
  const bool haveLock = lstat(lockPath.constData(), &lock) == 0;
  if (!haveLock && errno != ENOENT) {
    *why = QStringLiteral("%1: %2").arg(QFile::decodeName(lockPath), QString::fromLocal8Bit(strerror(errno)));
    return false;
  }
  if (!haveSocket && !haveLock) return true;
  const QString name = QFile::decodeName(socketPath);
  if (!haveLock) {
    *why = QStringLiteral("%1 already exists without a lock file (cannot prove it is stale)").arg(name);
    return false;
  }
  if (!S_ISREG(lock.st_mode) || lock.st_uid != getuid() || lock.st_nlink != 1) {
    *why = QStringLiteral("%1.lock already exists and is not our plain lock file").arg(name);
    return false;
  }
  if (haveSocket && (!S_ISSOCK(sock.st_mode) || sock.st_uid != getuid())) {
    *why = QStringLiteral("%1 already exists and is not our socket").arg(name);
    return false;
  }
  const int fd = open(lockPath.constData(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NOCTTY);
  if (fd < 0) {
    *why = QStringLiteral("%1.lock: %2").arg(name, QString::fromLocal8Bit(strerror(errno)));
    return false;
  }
  struct stat opened {};
  if (fstat(fd, &opened) != 0 || opened.st_dev != lock.st_dev || opened.st_ino != lock.st_ino) {
    close(fd);
    *why = QStringLiteral("%1.lock changed while it was checked").arg(name);
    return false;
  }
  if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
    const int err = errno;
    close(fd);
    *why = err == EWOULDBLOCK
               ? QStringLiteral("%1.lock is held: another compositor is running").arg(name)
               : QStringLiteral("%1.lock: %2").arg(name, QString::fromLocal8Bit(strerror(err)));
    return false;
  }
  // Not held by any live display. Unlink while holding the lock.
  if (haveSocket) {
    struct stat again {};
    if (lstat(socketPath.constData(), &again) != 0 || again.st_dev != sock.st_dev || again.st_ino != sock.st_ino ||
        unlink(socketPath.constData()) != 0) {
      close(fd);
      *why = QStringLiteral("%1 changed while it was reclaimed").arg(name);
      return false;
    }
  }
  const bool lockGone = unlink(lockPath.constData()) == 0;
  close(fd);
  if (!lockGone) {
    *why = QStringLiteral("%1.lock could not be removed").arg(name);
    return false;
  }
  *reclaimed = true;
  return true;
}

bool validTag(const QString &tag) {
  static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-]{8,64}$"));
  return re.match(tag).hasMatch();
}

bool validSocketName(const QString &name) {
  static const QRegularExpression re(QStringLiteral("^[A-Za-z0-9_-][A-Za-z0-9._-]{0,31}$"));
  return re.match(name).hasMatch() && !name.endsWith(QLatin1String(".lock"));
}

}  // namespace

struct GeckoWaylandCompositor::ClientRecord {
  struct Box {
    wl_listener listener;  // first member: the listener pointer is the box
    ClientRecord *record;
  };
  Box destroyBox{};
  GeckoWaylandCompositor *owner = nullptr;
  wl_client *client = nullptr;
  quint64 serial = 0;
  qint64 pid = 0;
  qint64 hostPid = 0;
  quint64 generation = 0;  // the host's generation when this connection was admitted
  quint64 hostStartTime = 0;
  bool admitted = false;
  bool glxtestProbe = false;
  // Admitted at some point: counts against maxClientsPerHost until the
  // connection is actually destroyed (also while it is being disconnected).
  bool countsForHost = false;
  bool preconnected = false;
  bool hadSurface = false;
  int surfaces = 0;
  int toplevels = 0;
  qint64 ownedCopyBytes = 0;  // compositor-owned copies of this client's buffers
  QString why;
};

struct CreatedBox {
  wl_listener listener;  // first member
  GeckoWaylandCompositor *owner;
};

// A wl_subsurface resource and the surface it makes a sub-surface.
// QtWaylandCompositor 6.12 ignores wl_subsurface.destroy: its Subsurface
// class does not override subsurface_destroy, so the generated handler
// neither destroys the resource nor tells anyone, and
// subsurfaceChanged(child, nullptr) is never emitted for it. The request is
// observed with a libwayland protocol logger (called before dispatch); the
// resource's own destroy listener only cleans up when the client dies.
struct SubsurfaceWatch {
  wl_listener listener;  // first member
  GeckoWaylandCompositor *owner = nullptr;
  wl_resource *resource = nullptr;
  QPointer<QWaylandSurface> child;
  bool destroyRequested = false;
};

namespace {
wl_resource *surfaceResource(QWaylandSurface *surface) {
  return surface ? surface->resource() : nullptr;
}
}  // namespace

GeckoWaylandCompositor::GeckoWaylandCompositor(QObject *parent) : QObject(parent) {}

GeckoWaylandCompositor::~GeckoWaylandCompositor() { shutdown(); }

wl_display *GeckoWaylandCompositor::display() const { return compositor_ ? compositor_->display() : nullptr; }

bool GeckoWaylandCompositor::verifyPrivateDirectory(const QString &path, QString *why) {
  auto fail = [why](const QString &message) {
    if (why) *why = message;
    return false;
  };
  if (path.isEmpty() || !path.startsWith(QLatin1Char('/')))
    return fail(QStringLiteral("runtime directory must be an absolute path"));
  struct stat st {};
  const QByteArray native = QFile::encodeName(path);
  if (lstat(native.constData(), &st) != 0)
    return fail(QStringLiteral("runtime directory %1: %2").arg(path, QString::fromLocal8Bit(strerror(errno))));
  if (S_ISLNK(st.st_mode)) return fail(QStringLiteral("runtime directory %1 is a symlink").arg(path));
  if (!S_ISDIR(st.st_mode)) return fail(QStringLiteral("runtime directory %1 is not a directory").arg(path));
  if (st.st_uid != getuid())
    return fail(QStringLiteral("runtime directory %1 is owned by uid %2, not %3").arg(path).arg(st.st_uid).arg(getuid()));
  if ((st.st_mode & 07777) != 0700)
    return fail(QStringLiteral("runtime directory %1 has mode %2, not 0700")
                    .arg(path)
                    .arg(QString::number(st.st_mode & 07777, 8)));
  return true;
}

bool GeckoWaylandCompositor::start(const Options &options, QString *why) {
  auto fail = [why](const QString &message) {
    if (why) *why = message;
    qWarning().noquote() << "gecko-wayland: start refused:" << message;
    return false;
  };
  if (compositor_ || shuttingDown_) return fail(QStringLiteral("already running"));
  if (options.policy == AdmissionPolicy::JailedHost) {
    if (options.pidfd != PidfdRequirement::Required)
      return fail(QStringLiteral("JailedHost requires SO_PEERPIDFD (pid-only fallback refused)"));
    if (options.dmabuf.enabled)
      return fail(QStringLiteral("JailedHost refuses linux-dmabuf / GPU presentation"));
  }
  resetCounters();  // per session
  QString dirWhy;
  if (!verifyPrivateDirectory(options.runtimeDirectory, &dirWhy)) return fail(dirWhy);
  if (!validSocketName(options.socketName)) return fail(QStringLiteral("invalid socket name"));
  const QString path = options.runtimeDirectory + QLatin1Char('/') + options.socketName;
  const QByteArray native = QFile::encodeName(path);
  if (native.size() >= int(sizeof(sockaddr_un::sun_path)))
    return fail(QStringLiteral("socket path is %1 bytes, the limit is %2").arg(native.size()).arg(sizeof(sockaddr_un::sun_path) - 1));
  // A leftover endpoint of a compositor that died: reclaimed only when
  // provably stale and ours (see reclaimStaleEndpoint), else refused.
  bool reclaimed = false;
  QString reclaimWhy;
  if (!reclaimStaleEndpoint(native, &reclaimed, &reclaimWhy)) return fail(reclaimWhy);
  if (reclaimed) {
    ++staleEndpointsReclaimed_;
    qWarning().noquote() << "gecko-wayland: reclaimed the stale endpoint" << path << "(lock not held)";
  }
  // QtWaylandCompositor calls qFatal() when it cannot bind: never let it try
  // a path that exists (a live compositor's lock, a stale socket).
  struct stat st {};
  if (lstat(native.constData(), &st) == 0 || errno != ENOENT)
    return fail(QStringLiteral("%1 already exists").arg(path));
  if (lstat((native + ".lock").constData(), &st) == 0 || errno != ENOENT)
    return fail(QStringLiteral("%1.lock already exists").arg(path));

  options_ = options;
  socketPath_ = path;

  compositor_ = new QWaylandCompositor(this);
  // An absolute name: libwayland creates <path> and <path>.lock and unlinks
  // both when the display is destroyed. XDG_RUNTIME_DIR and WAYLAND_DISPLAY
  // of this process are neither read nor changed.
  compositor_->setSocketName(native);
  compositor_->setUseHardwareIntegrationExtension(false);

  // Extensions are not QObject children of their container: own them
  // (deleted in shutdown(), before the compositor).
  xdgShell_ = new QWaylandXdgShell(compositor_);
  xdgShell_->setParent(compositor_);
  decorations_ = new QWaylandXdgDecorationManagerV1();
  decorations_->setParent(compositor_);
  decorations_->setExtensionContainer(compositor_);
  decorations_->setPreferredMode(QWaylandXdgToplevel::ServerSideDecoration);
  viewporter_ = new QWaylandViewporter(compositor_);
  viewporter_->setParent(compositor_);

  connect(xdgShell_, &QWaylandXdgShell::toplevelCreated, this, &GeckoWaylandCompositor::handleToplevel);
  connect(xdgShell_, &QWaylandXdgShell::popupCreated, this, &GeckoWaylandCompositor::handlePopup);
  connect(compositor_, &QWaylandCompositor::surfaceCreated, this, &GeckoWaylandCompositor::handleSurfaceCreated);
  connect(compositor_, &QWaylandCompositor::subsurfaceChanged, this,
          [this](QWaylandSurface *child, QWaylandSurface *parent) {
            if (!child || shuttingDown_) return;
            // parent == nullptr: no longer a sub-surface; the wl_surface
            // lives on but is unmapped and must stop being drawn.
            releaseSubsurface(child);
            if (!parent) {
              appliedIndex_->clearSubsurface(surfaceResource(child));
              return;
            }
            watchSubsurface(child, parent);
            for (const auto &page : std::as_const(pages_))
              if (page && page->adoptSubsurface(child, parent)) return;
          });

  compositor_->create();
  // Tighten socket permissions inside the 0700 private directory so jailed
  // launchers (TorNetworkJail::verifyOwnedPrivateUnixSocket) observe 0600.
  ::chmod(native.constData(), 0600);
  // A container set after construction is not initialized by create().
  if (!decorations_->isInitialized()) decorations_->initialize();
  if (!viewporter_->isInitialized()) viewporter_->initialize();
  wl_display *wl = compositor_->display();

  createdListener_ = std::make_unique<CreatedBox>();
  createdListener_->owner = this;
  createdListener_->listener.notify = &GeckoWaylandCompositor::onClientCreated;
  wl_display_add_client_created_listener(wl, &createdListener_->listener);
  wl_display_set_global_filter(wl, &GeckoWaylandCompositor::globalFilter, this);
  if (options_.brokerClipboard) {
    clipboard_ = std::make_unique<ClipboardBroker>(
        wl,
        [this](wl_client *client) {
          const ClientRecord *rec = record(client);
          return rec && rec->admitted && !rec->glxtestProbe && !shuttingDown_;
        },
        QGuiApplication::clipboard(), ClipboardBroker::Limits());
    nullSelectionGlobal_ = const_cast<wl_global *>(clipboard_->global());
    // A drag may start only from the page that has the pointer button held
    // on that client's own surface.
    clipboard_->setDragPolicy([this](wl_client *client, wl_resource *origin) {
      for (const auto &page : std::as_const(pages_))
        if (page && page->dragAllowedFrom(client, origin)) return true;
      return false;
    });
  } else {
    nullSelectionGlobal_ = wl_global_create(wl, &wl_data_device_manager_interface, 1, &inertSelections_, bindEmptyManager);
  }
  if (options_.offerTextInput)
    textInput_ = std::make_unique<TextInputServer>(wl, [this](wl_client *client) {
      const ClientRecord *rec = record(client);
      return rec && rec->admitted && !rec->glxtestProbe && !shuttingDown_;
    });
  if (!nullSelectionGlobal_) {
    if (why) *why = QStringLiteral("could not create the empty selection endpoint");
    shutdown();
    return false;
  }
  if (options_.offerServerDecoration)
    kdeDecorationGlobal_ = wl_global_create(wl, &kKdeServerDecorationManagerInterface, 1, nullptr, bindKdeDecorationManager);
  frameSealGlobal_ = wl_global_create(wl, &dng_frame_seal_manager_v1_interface, 2, appliedIndex_.get(),
                                      bindFrameSealManager);
  if (!frameSealGlobal_) {
    if (why) *why = QStringLiteral("could not create the frame seal endpoint");
    shutdown();
    return false;
  }
  if (options_.offerServerDecoration && !kdeDecorationGlobal_) {
    if (why) *why = QStringLiteral("could not create the server decoration endpoint");
    shutdown();
    return false;
  }
  if (options_.dmabuf.enabled) {
    LinuxDmabufServer::Config config;
    config.formats = options_.dmabuf.formats;
    config.mainDevice = options_.dmabuf.mainDevice;
    config.maxBuffersPerClient = options_.dmabuf.maxBuffersPerClient;
    // Defence in depth behind globalFilter: the same admission rule at bind.
    config.admitted = [this](wl_client *client) {
      const ClientRecord *rec = record(client);
      return rec && rec->admitted && !shuttingDown_;
    };
    // Every dmabuf wl_buffer is known to Qt's buffer table before the client
    // can attach it, so Qt never hands it to its own (crashing) EGL client
    // buffer integration. Private Qt ABI: exact version only.
    QString abiWhy;
    if (!QtBufferRegistry::privateAbiMatches(&abiWhy)) {
      shutdown();
      return fail(QStringLiteral("dmabuf: %1").arg(abiWhy));
    }
    config.bufferCreated = [this](wl_resource *wlBuffer, const DmaBufBuffer &buffer) {
      return QtBufferRegistry::registerDmabuf(compositor_, wlBuffer, buffer.descriptors.layout().pixels);
    };
    dmabuf_ = std::make_unique<LinuxDmabufServer>();
    QString dmabufWhy;
    if (!dmabuf_->create(wl, std::move(config), &dmabufWhy)) {
      dmabuf_.reset();
      shutdown();
      return fail(QStringLiteral("dmabuf: %1").arg(dmabufWhy));
    }
  }
  // The lookup client for globalName(): an in-process socketpair whose peer
  // end we hold and never use.
  int nameFds[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, nameFds) == 0) {
    creatingNameClient_ = true;
    nameClient_ = wl_client_create(wl, nameFds[0]);
    creatingNameClient_ = false;
    if (nameClient_) {
      nameClientPeer_ = nameFds[1];
      nameClientListener_ = std::make_unique<CreatedBox>();
      nameClientListener_->owner = this;
      nameClientListener_->listener.notify = &GeckoWaylandCompositor::onNameClientDestroyed;
      wl_client_add_destroy_listener(nameClient_, &nameClientListener_->listener);
    } else {
      close(nameFds[0]);
      close(nameFds[1]);
    }
  }
  if (!nameClient_)
    qWarning().noquote() << "gecko-wayland: no lookup client: page outputs stay hidden from every client";
  requestLogger_ = wl_display_add_protocol_logger(wl, &GeckoWaylandCompositor::onProtocolMessage, this);
  // DaliNira's own wl_seat/wl_keyboard (see gecko_wayland_keyboard.h): every
  // wl_keyboard of the focused client gets the keyboard events; Qt's
  // QWaylandKeyboard (one keyboard per client) is never bound by a client.
  keyboard_ = std::make_unique<SeatKeyboard>(compositor_);
  keyboard_->setLiveStateSource([this](SeatKeyboard::FocusState *state) {
    if (!session_ || !session_->focused()) return false;
    *state = keyboardFocusState(KeyboardHint());
    return true;
  });
  // The keyboard focus left a browser window (another window or
  // application): releases happen there, unseen, so nothing of that window
  // is known to be held any more.
  connect(qGuiApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow *now) {
    QWindow *top = now;
    while (top && top->parent()) top = top->parent();
    for (auto it = hints_.begin(); it != hints_.end(); ++it)
      if (it.key() != top && it.key() != now) it->heldEvdev.clear();
  });
  {
    QString keyboardWhy;
    if (!keyboard_->initialize(options_.keymap, &keyboardWhy)) {
      if (why) *why = keyboardWhy;
      shutdown();
      return false;
    }
  }
  const SeatKeyboard::Keymap &km = options_.keymap;
  const bool configured = !km.text.isEmpty() || !km.rules.isEmpty() || !km.model.isEmpty() || !km.layout.isEmpty() ||
                          !km.variant.isEmpty() || !km.options.isEmpty();
  sessionKeyboardWhy_.clear();
  if (options_.followSessionKeyboard && !configured) {
    session_ = SessionKeyboard::create(&sessionKeyboardWhy_);
    if (session_) {
      connect(session_.get(), &SessionKeyboard::keymapChanged, this, [this](const QByteArray &text) {
        QString keymapWhy;
        if (keyboard_ && !keyboard_->setKeymapText(text, &keymapWhy))
          qWarning().noquote() << "gecko-wayland: session keymap not used:" << keymapWhy;
        scheduleFlush();
      });
      connect(session_.get(), &SessionKeyboard::repeatChanged, this, [this](int rate, int delay) {
        if (keyboard_) keyboard_->setRepeatInfo(rate, delay);
        scheduleFlush();
      });
    }
  } else if (configured) {
    sessionKeyboardWhy_ = QStringLiteral("a keymap is configured");
  }
  fractional_ = std::make_unique<FractionalScaleManager>(wl);

  if (lstat(native.constData(), &st) != 0 || !S_ISSOCK(st.st_mode)) {
    shutdown();
    return fail(QStringLiteral("the compositor did not create %1").arg(path));
  }
  qInfo().noquote() << "gecko-wayland: listening on" << path;
  return true;
}

void GeckoWaylandCompositor::shutdown() {
  if (!compositor_ || shuttingDown_) return;
  shuttingDown_ = true;
  const QList<QPointer<GeckoWaylandPageWindow>> pages = pages_;
  for (const auto &page : pages)
    if (page) page->detachFromCompositor();
  pages_.clear();
  outputs_.clear();
  wl_display *wl = compositor_->display();
  wl_display_destroy_clients(wl);  // the lookup client too (its listener clears nameClient_)
  if (nameClient_) wl_client_destroy(nameClient_);
  nameClientListener_.reset();
  // After every client (their wl_buffers and descriptors are gone with them).
  dmabuf_.reset();
  for (auto &[resource, watch] : subsurfaces_) wl_list_remove(&watch->listener.link);  // none left normally
  subsurfaces_.clear();
  if (requestLogger_) wl_protocol_logger_destroy(requestLogger_);
  requestLogger_ = nullptr;
  if (nameClientPeer_ >= 0) close(nameClientPeer_);
  nameClientPeer_ = -1;
  clients_.clear();
  fractional_.reset();
  if (createdListener_) {
    wl_list_remove(&createdListener_->listener.link);
    createdListener_.reset();
  }
  toplevels_.clear();
  delete viewporter_;
  delete decorations_;
  delete xdgShell_;
  viewporter_ = nullptr;
  decorations_ = nullptr;
  xdgShell_ = nullptr;
  if (kdeDecorationGlobal_) wl_global_destroy(kdeDecorationGlobal_);
  kdeDecorationGlobal_ = nullptr;
  if (frameSealGlobal_) wl_global_destroy(frameSealGlobal_);
  frameSealGlobal_ = nullptr;
  textInput_.reset();  // after every client; destroys its global
  if (clipboard_) {
    clipboard_.reset();  // after every client; destroys its global
  } else if (nullSelectionGlobal_) {
    wl_global_destroy(nullSelectionGlobal_);
  }
  nullSelectionGlobal_ = nullptr;
  qDeleteAll(bootstrapOutputs_); bootstrapOutputs_.clear();
  session_.reset();
  hints_.clear();
  if (qGuiApp) disconnect(qGuiApp, &QGuiApplication::focusWindowChanged, this, nullptr);
  keyboard_.reset();  // before the display: it destroys its global and orphans its resources
  // Qt (6.12) never deletes the seats it creates: the default seat and its
  // keyboard's keymap file descriptor would outlive every session. Hidden
  // from clients (globalFilter), unused here; delete it while the display
  // still exists (its globals and resources go with it).
  delete compositor_->defaultSeat();
  delete compositor_;  // wl_display_destroy: unlinks the socket and its lock
  compositor_ = nullptr;

  const QByteArray native = QFile::encodeName(socketPath_);
  struct stat st {};
  for (const QByteArray &leftover : {native, native + ".lock"}) {
    if (lstat(leftover.constData(), &st) == 0) {
      qWarning().noquote() << "gecko-wayland: left behind after shutdown, removing:" << leftover;
      if (st.st_uid == getuid() && (S_ISSOCK(st.st_mode) || S_ISREG(st.st_mode))) unlink(leftover.constData());
    }
  }
  // Nothing of this session carries over to a later start(): the host
  // registry (pids, start times, generations), the tags already bound, the
  // per-surface/output/key state.
  hosts_.clear();
  usedTags_.clear();
  hiddenGlobals_.clear();
  preconnectHost_ = 0;
  shuttingDown_ = false;
  qInfo().noquote() << "gecko-wayland: shut down" << socketPath_;
}

void GeckoWaylandCompositor::resetCounters() {
  admitted_ = glxtestAdmitted_ = refused_ = surfacesRefused_ = clientsGone_ = popupsDismissed_ = popupsDone_ = popupsAdopted_ = popupGrabs_ = 0;
  oversizedBuffers_ = staleEndpointsReclaimed_ = filterCallsUnadmitted_ = globalsShownUnadmitted_ = 0;
  outputNameMismatches_ = subsurfacesUnmapped_ = copyBudgetRejections_ = inertSelections_ = 0;
  lastRefusal_.clear();
}

bool GeckoWaylandCompositor::reserveCopyBytes(const wl_client *client, quint64 serial, qint64 replacedBytes,
                                              qint64 newBytes, QString *why) {
  ClientRecord *rec = record(client);
  if (!rec || rec->serial != serial) {
    if (why) *why = QStringLiteral("buffer of an unknown client");
    return false;
  }
  const qint64 total = rec->ownedCopyBytes - replacedBytes + newBytes;
  if (newBytes > replacedBytes && total > options_.maxCopyBytesPerClient) {
    ++copyBudgetRejections_;
    if (why)
      *why = QStringLiteral("owned copies would take %1 bytes, the per-client limit is %2")
                 .arg(total)
                 .arg(options_.maxCopyBytesPerClient);
    return false;
  }
  rec->ownedCopyBytes = qMax<qint64>(0, total);
  return true;
}

void GeckoWaylandCompositor::releaseCopyBytes(const wl_client *client, quint64 serial, qint64 bytes) {
  ClientRecord *rec = record(client);
  if (rec && rec->serial == serial) rec->ownedCopyBytes = qMax<qint64>(0, rec->ownedCopyBytes - bytes);
}

quint64 GeckoWaylandCompositor::clientSerial(const wl_client *client) const {
  const ClientRecord *rec = record(client);
  return rec ? rec->serial : 0;
}

#ifdef DNG_WL_TEST_HOOKS
void GeckoWaylandCompositor::setMaxBufferPixelsForTesting(qint64 pixels) { options_.maxBufferPixels = pixels; }
void GeckoWaylandCompositor::setRefusalGraceForTesting(int ms) { refusalGraceMs_ = ms; }
void GeckoWaylandCompositor::advertiseShmFormatForTesting(quint32 format) {
  if (compositor_) wl_display_add_shm_format(compositor_->display(), format);
}
#endif

bool GeckoWaylandCompositor::registerHost(qint64 pid, quint64 startTime, quint64 generation, QString *why,
                                          const QString &expectedExecutable, int maxDescendantDepth) {
  auto fail = [why](const QString &message) {
    if (why) *why = message;
    return false;
  };
  const auto stat = readProcStat(pid);
  if (!stat) return fail(QStringLiteral("host %1 is not running").arg(pid));
  if (stat->startTime != startTime) return fail(QStringLiteral("host %1 start time does not match").arg(pid));
  QString pinnedExe;
  if (options_.policy == AdmissionPolicy::JailedHost) {
    if (expectedExecutable.isEmpty() || !expectedExecutable.startsWith(QLatin1Char('/')))
      return fail(QStringLiteral("JailedHost requires an absolute canonical executable path"));
    const QString canonical = QFileInfo(expectedExecutable).canonicalFilePath();
    struct stat exeSt {};
    if (canonical.isEmpty() || canonical != expectedExecutable ||
        ::lstat(QFile::encodeName(canonical).constData(), &exeSt) != 0 || !S_ISREG(exeSt.st_mode) ||
        (exeSt.st_mode & 0111) == 0) {
      return fail(QStringLiteral("JailedHost executable is not a canonical regular executable: %1").arg(expectedExecutable));
    }
    if (maxDescendantDepth < 1 || maxDescendantDepth > 8) {
      return fail(QStringLiteral("JailedHost maxDescendantDepth %1 out of range [1..8]").arg(maxDescendantDepth));
    }
    pinnedExe = canonical;
  }
  auto it = hosts_.find(pid);
  if (it != hosts_.end()) {
    if (it->startTime != startTime) return fail(QStringLiteral("pid %1 is registered for another process").arg(pid));
    if (generation <= it->generation)
      return fail(QStringLiteral("generation %1 is not newer than %2").arg(generation).arg(it->generation));
    it->generation = generation;
    it->expectedExecutable = pinnedExe;
    it->maxDescendantDepth = maxDescendantDepth;
    revokePages(pid, generation, QStringLiteral("stale generation"));
    return true;
  }
  hosts_.insert(pid, HostEntry{startTime, generation, pinnedExe, maxDescendantDepth});
  return true;
}

void GeckoWaylandCompositor::unregisterHost(qint64 pid) {
  if (!hosts_.remove(pid)) return;
  revokePages(pid, std::numeric_limits<quint64>::max(), QStringLiteral("host unregistered"));
  QList<wl_client *> doomed;
  for (const auto &[client, rec] : clients_)
    if (rec->hostPid == pid) doomed.append(rec->client);
  for (wl_client *client : doomed) destroyClient(client, QStringLiteral("host unregistered"));
  if (auto *output = bootstrapOutputs_.take(pid)) { forgetOutput(output); delete output; }
}

bool GeckoWaylandCompositor::createHostBootstrapOutput(qint64 pid, qreal ratio, QString *why) {
  if (!compositor_ || !hosts_.contains(pid) || bootstrapOutputs_.contains(pid) || !qIsFinite(ratio) || ratio<1 || ratio>8) {
    if (why) *why=QStringLiteral("invalid or duplicate bootstrap output");
    return false;
  }
  auto *output = new HostBootstrapOutput(this,pid);
  const int scale=qCeil(ratio-0.001);
  output->setManufacturer(QStringLiteral("DaliNira"));output->setModel(QStringLiteral("DaliNira page"));
  output->setScaleFactor(scale);
  const QWaylandOutputMode mode(QSize(1280,800)*scale,60000);
  output->addMode(mode,true);output->setCurrentMode(mode);output->initialize();
  bootstrapOutputs_.insert(pid,output);
  return true;
}

quint64 GeckoWaylandCompositor::currentGeneration(qint64 pid) const {
  return hosts_.value(pid).generation;
}

int GeckoWaylandCompositor::createPreconnectedClient(qint64 hostPid, QString *why) {
  if (!compositor_) {
    if (why) *why = QStringLiteral("not running");
    return -1;
  }
  if (!hosts_.contains(hostPid)) {
    if (why) *why = QStringLiteral("host %1 is not registered").arg(hostPid);
    return -1;
  }
  int perHost = 0;
  for (const auto &[c, rec] : clients_)
    if (rec->countsForHost && rec->hostPid == hostPid) ++perHost;
  if (perHost >= options_.maxClientsPerHost) {
    if (why) *why = QStringLiteral("host %1 already has %2 clients").arg(hostPid).arg(perHost);
    return -1;
  }
  int fds[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0) {
    if (why) *why = QString::fromLocal8Bit(strerror(errno));
    return -1;
  }
  preconnectHost_ = hostPid;
  wl_client *client = wl_client_create(compositor_->display(), fds[0]);
  preconnectHost_ = 0;
  if (!client) {
    close(fds[0]);
    close(fds[1]);
    if (why) *why = QStringLiteral("wl_client_create failed");
    return -1;
  }
  return fds[1];
}

GeckoWaylandPageWindow *GeckoWaylandCompositor::expectSurface(const SurfaceBinding &binding, QString *why) {
  auto fail = [why](const QString &message) -> GeckoWaylandPageWindow * {
    if (why) *why = message;
    return nullptr;
  };
  if (!compositor_) return fail(QStringLiteral("not running"));
  const auto host = hosts_.constFind(binding.hostPid);
  if (host == hosts_.cend()) return fail(QStringLiteral("host %1 is not registered").arg(binding.hostPid));
  if (binding.generation != host->generation)
    return fail(QStringLiteral("stale generation %1 (current %2)").arg(binding.generation).arg(host->generation));
  if (!validTag(binding.tag)) return fail(QStringLiteral("malformed tag"));
  if (binding.windowId.isEmpty()) return fail(QStringLiteral("empty window id"));
  if (usedTags_.contains(binding.tag)) return fail(QStringLiteral("tag already used"));
  for (const auto &page : std::as_const(pages_)) {
    if (!page || page->isStale()) continue;
    if (page->binding().tag == binding.tag) return fail(QStringLiteral("tag already expected"));
    if (page->binding().hostPid == binding.hostPid && page->binding().generation == binding.generation &&
        page->binding().windowId == binding.windowId)
      return fail(QStringLiteral("window id already expected"));
  }
  auto *page = new GeckoWaylandPageWindow(this, binding);
  pages_.append(page);
  connect(page, &QObject::destroyed, this, [this, page] { forgetPage(page); });
  if (fractional_) fractional_->setDefaultScale(qRound(page->devicePixelRatio() * 120));
  return page;
}

void GeckoWaylandCompositor::post(std::function<void()> fn) {
  QMetaObject::invokeMethod(this, std::move(fn), Qt::QueuedConnection);
}

void GeckoWaylandCompositor::notifySurfaceLost(const SurfaceBinding &binding, const QString &why) {
  post([this, binding, why] { emit surfaceLost(binding.generation, binding.windowId, why); });
}

bool GeckoWaylandCompositor::withinBufferLimits(const QSize &size) const {
  return size.width() > 0 && size.height() > 0 && size.width() <= options_.maxBufferSize.width() &&
         size.height() <= options_.maxBufferSize.height() &&
         qint64(size.width()) * size.height() <= options_.maxBufferPixels;
}

void GeckoWaylandCompositor::noteKeyEvent(const QObject *topLevel, const QKeyEvent &event) {
  if (!topLevel) return;
  KeyboardHint &hint = hints_[topLevel];
  hint.nativeModifiers = event.nativeModifiers();
  hint.haveNativeModifiers = true;
  // Held keys by native scan code (xkb keycode = evdev + 8). Synthetic
  // events without one say nothing about the physical keyboard.
  if (event.isAutoRepeat() || event.nativeScanCode() < 8 || event.nativeScanCode() > 0xffff) return;
  const quint32 evdev = event.nativeScanCode() - 8;
  if (event.type() == QEvent::KeyPress) {
    if (!hint.heldEvdev.contains(evdev) && hint.heldEvdev.size() < 32) hint.heldEvdev.append(evdev);
  } else {
    hint.heldEvdev.removeAll(evdev);
  }
}

SeatKeyboard::FocusState GeckoWaylandCompositor::keyboardFocusState(const KeyboardHint &hint) const {
  SeatKeyboard::FocusState state;
  if (session_ && session_->focused()) {
    // The session compositor's own picture of the keyboard while the browser
    // window has its focus: held keys, latches, locks, the layout group.
    state.heldEvdev = session_->heldKeys();
    if (session_->hasModifiers()) {
      state.latched = session_->latched();
      state.locked = session_->locked();
      state.group = session_->group();
      state.hasLockState = true;
    }
    return state;
  }
  if (!keyboard_) return state;
  // The browser window's own key events (public QKeyEvent data only): the
  // keys held (SeatKeyboard keeps the modifier keys among them) and the lock
  // state of the last event.
  state.heldEvdev = hint.heldEvdev;
  if (hint.haveNativeModifiers) {
    state.locked = keyboard_->lockedFromX11State(hint.nativeModifiers);
    state.hasLockState = true;
  }
  return state;
}

bool GeckoWaylandCompositor::setSeatKeyboardFocus(QWaylandSurface *surface, const KeyboardHint &hint) {
  if (!keyboard_) return false;
  // Leave, a keyboard state rebuilt from the real keyboard (held modifier
  // keys, locks, group; no stale key of an earlier visit), then enter.
  keyboard_->setFocus(surface, surface ? keyboardFocusState(hint) : SeatKeyboard::FocusState());
  // The clipboard follows the keyboard: only that client may copy or paste.
  if (clipboard_) clipboard_->setFocusClient(keyboard_->focus() ? keyboard_->focus()->waylandClient() : nullptr);
  if (textInput_) textInput_->setFocus(keyboard_->focus() ? keyboard_->focus()->resource() : nullptr);
  return keyboard_->focus() == surface;
}

void GeckoWaylandCompositor::rejectBuffer(QWaylandSurface *surface, const QString &why) {
  ++oversizedBuffers_;
  if (ClientRecord *rec = record(surface->waylandClient())) destroyClient(rec->client, why);
}

// --- page outputs ---------------------------------------------------------

quint32 GeckoWaylandCompositor::globalName(const wl_global *global) const {
  // wl_global_get_name() asks the global filter on behalf of a client (it
  // reads that client's display) and returns 0 when the global is hidden
  // from it. The lookup client is ours, has no registry and never speaks,
  // and the filter answers "visible" for it only during this call.
  if (!nameClient_ || !global) return 0;
  nameLookup_ = true;
  const quint32 name = wl_global_get_name(global, nameClient_);
  nameLookup_ = false;
  return name;
}

quint32 GeckoWaylandCompositor::probeNextGlobalName() {
  wl_global *probe = wl_global_create(compositor_->display(), &kNameProbeInterface, 1, nullptr, &probeBind);
  if (!probe) return 0;
  const quint32 name = globalName(probe);
  wl_global_destroy(probe);
  return name;
}

void GeckoWaylandCompositor::releaseSubsurface(QWaylandSurface *child) {
  for (const auto &page : std::as_const(pages_))
    if (page) page->releaseSubsurface(child);
}

void GeckoWaylandCompositor::watchSubsurface(QWaylandSurface *child, QWaylandSurface *parent) {
  wl_client *client = child->waylandClient();
  // Until its wl_subsurface is identified the child's synchronization is
  // unknown: its commits are never positive applied-commit evidence.
  appliedIndex_->setSubsurface(surfaceResource(child), surfaceResource(parent), -1);
  if (!client) return;
  // The wl_subsurface just created for `child` is the client's only
  // wl_subsurface resource not watched yet (every earlier one was watched
  // when its own subsurfaceChanged arrived).
  struct Scan {
    const std::unordered_map<wl_resource *, std::unique_ptr<SubsurfaceWatch>> *known;
    QList<wl_resource *> fresh;
  } scan{&subsurfaces_, {}};
  wl_client_for_each_resource(
      client,
      [](wl_resource *resource, void *data) {
        auto *s = static_cast<Scan *>(data);
        if (std::strcmp(wl_resource_get_class(resource), "wl_subsurface") == 0 && !s->known->count(resource))
          s->fresh.append(resource);
        return WL_ITERATOR_CONTINUE;
      },
      &scan);
  if (scan.fresh.size() != 1) {
    qWarning().noquote() << "gecko-wayland: cannot identify the wl_subsurface of a new sub-surface (" << scan.fresh.size()
                         << "candidates); its destruction will only be seen when the surface dies";
    return;
  }
  auto watch = std::make_unique<SubsurfaceWatch>();
  watch->owner = this;
  watch->resource = scan.fresh.first();
  watch->child = child;
  watch->listener.notify = &GeckoWaylandCompositor::onSubsurfaceDestroyed;
  wl_resource_add_destroy_listener(watch->resource, &watch->listener);
  subsurfaces_.emplace(watch->resource, std::move(watch));
  // A new wl_subsurface starts in synchronized mode (wl_subsurface).
  appliedIndex_->setSubsurface(surfaceResource(child), surfaceResource(parent), 1);
}

void GeckoWaylandCompositor::onSubsurfaceDestroyed(wl_listener *listener, void *) {
  auto *watch = reinterpret_cast<SubsurfaceWatch *>(listener);
  GeckoWaylandCompositor *self = watch->owner;
  wl_list_remove(&watch->listener.link);
  const QPointer<QWaylandSurface> child = watch->child;
  self->subsurfaces_.erase(watch->resource);  // frees watch
  if (child && self->appliedIndex_) self->appliedIndex_->clearSubsurface(child->resource());
  // wl_subsurface.destroy: "the sub-surface is unmapped immediately".
  if (child && !self->shuttingDown_) self->releaseSubsurface(child);
}

void GeckoWaylandCompositor::onProtocolMessage(void *data, wl_protocol_logger_type direction,
                                               const wl_protocol_logger_message *message) {
  auto *self = static_cast<GeckoWaylandCompositor *>(data);
  if (direction == WL_PROTOCOL_LOGGER_EVENT) {
    // Only wl_buffer.release: it ends a buffer's use for the commit index (a
    // later attach of it is a fresh, sealable frame). No other event is read.
    if (self->appliedIndex_ && !self->shuttingDown_ && message && message->resource && message->message &&
        !std::strcmp(wl_resource_get_class(message->resource), "wl_buffer") &&
        !std::strcmp(message->message->name, "release"))
      self->appliedIndex_->bufferReleased(message->resource);
    return;
  }
  if (direction != WL_PROTOCOL_LOGGER_REQUEST) return;
  if (self->appliedIndex_ && !self->shuttingDown_) self->appliedIndex_->request(message);
  // Qt 6.12 stubs xdg_popup.grab: the grab (menus, <select>) is taken from
  // the request log. get_popup precedes Qt's popupCreated in the same
  // dispatch; the grab follows later and is applied on the next turn.
  if (!self->shuttingDown_ && message->resource) {
    const char *cls = wl_resource_get_class(message->resource);
    const char *req = message->message->name;
    if (!std::strcmp(cls, "xdg_surface") && !std::strcmp(req, "get_popup") && message->arguments_count >= 1) {
      self->pendingPopupClient_ = wl_resource_get_client(message->resource);
      self->pendingPopupId_ = message->arguments[0].n;
    } else if (!std::strcmp(cls, "xdg_popup") && !std::strcmp(req, "grab")) {
      const wl_client *client = wl_resource_get_client(message->resource);
      const quint32 id = wl_resource_get_id(message->resource);
      ++self->popupGrabs_;
      QPointer<GeckoWaylandCompositor> guard(self);
      QTimer::singleShot(0, self, [guard, client, id] {
        if (!guard || guard->shuttingDown_) return;
        for (const auto &page : std::as_const(guard->pages_))
          if (page && page->popupGrabRequested(client, id)) return;
      });
    }
  }
  if (self->subsurfaces_.empty() || self->shuttingDown_) return;
  const auto it = self->subsurfaces_.find(message->resource);
  if (it == self->subsurfaces_.end()) return;
  SubsurfaceWatch *watch = it->second.get();
  const char *name = message->message->name;
  // Qt 6.12 stubs set_sync/set_desync; the mode is tracked here so that
  // synchronized commits are cached until the parent's state is applied.
  if (!std::strcmp(name, "set_sync") || !std::strcmp(name, "set_desync")) {
    if (watch->child && !watch->destroyRequested)
      self->appliedIndex_->setSync(watch->child->resource(), !std::strcmp(name, "set_sync"));
    return;
  }
  if (std::strcmp(name, "destroy") != 0) return;
  // Before Qt dispatches (and ignores) the request: only our page tree
  // changes here, nothing is destroyed.
  if (watch->destroyRequested) return;
  watch->destroyRequested = true;
  ++self->subsurfacesUnmapped_;
  if (watch->child) self->appliedIndex_->clearSubsurface(watch->child->resource());
  if (watch->child) self->releaseSubsurface(watch->child);
}

void GeckoWaylandCompositor::onNameClientDestroyed(wl_listener *listener, void *) {
  auto *box = reinterpret_cast<CreatedBox *>(listener);
  wl_list_remove(&box->listener.link);
  box->owner->nameClient_ = nullptr;
}

void GeckoWaylandCompositor::beginOutputInit(const QObject *output, qint64 hostPid) {
  if (!compositor_ || shuttingDown_) return;
  forgetOutput(output);
  const auto host = hosts_.constFind(hostPid);
  if (host == hosts_.cend()) return;  // unregistered meanwhile: visible to nobody
  const quint32 before = probeNextGlobalName();
  if (!before) return;
  // The output's wl_output global is the next one created (initialize()
  // creates exactly one; confirmed in endOutputInit).
  outputs_.append(OutputSlot{output, hostPid, host->startTime, before + 1, false});
}

void GeckoWaylandCompositor::endOutputInit(const QObject *output) {
  if (!compositor_ || shuttingDown_) return;
  for (int i = 0; i < outputs_.size(); ++i) {
    if (outputs_[i].output != output) continue;
    const quint32 after = probeNextGlobalName();
    if (after == outputs_[i].name + 1) {
      outputs_[i].confirmed = true;
      // The new global was announced to the connected clients of its host
      // from outside any dispatch: flush, or it waits for unrelated traffic.
      scheduleFlush();
    } else {
      // Not exactly one global created: the name is unknown, the output is
      // visible to nobody (a later bind of it fails as "invalid global").
      ++outputNameMismatches_;
      qCritical().noquote() << "gecko-wayland: page output global not identified (probe" << outputs_[i].name - 1
                            << "->" << after << "); hidden from every client";
      outputs_.removeAt(i);
    }
    return;
  }
}

void GeckoWaylandCompositor::forgetOutput(const QObject *output) {
  outputs_.removeIf([output](const OutputSlot &slot) { return slot.output == output; });
}

bool GeckoWaylandCompositor::outputVisibleTo(const wl_global *global, const ClientRecord &client) const {
  const quint32 name = globalName(global);
  if (!name) return false;
  for (const OutputSlot &slot : outputs_) {
    // Also while initialize() runs (not yet confirmed): that is when the
    // global is announced. A bind is checked again by libwayland, after
    // confirmation or removal.
    if (slot.name == name) return slot.hostPid == client.hostPid && slot.hostStartTime == client.hostStartTime;
  }
  return false;  // an output that is not a page's, or not identified
}

GeckoWaylandPageWindow *GeckoWaylandCompositor::page(quint64 generation, const QString &windowId, QString *why) const {
  for (const auto &page : pages_) {
    if (!page || page->binding().windowId != windowId || page->binding().generation != generation) continue;
    if (page->isStale() || currentGeneration(page->binding().hostPid) != generation) {
      if (why) *why = QStringLiteral("stale generation");
      return nullptr;
    }
    return page;
  }
  if (why) *why = QStringLiteral("unknown window");
  return nullptr;
}

void GeckoWaylandCompositor::forgetPage(GeckoWaylandPageWindow *page) {
  pages_.removeIf([page](const QPointer<GeckoWaylandPageWindow> &p) { return !p || p.data() == page; });
}

void GeckoWaylandCompositor::revokePages(qint64 hostPid, quint64 belowGeneration, const QString &why) {
  for (const auto &page : std::as_const(pages_)) {
    if (page && !page->isStale() && page->binding().hostPid == hostPid && page->binding().generation < belowGeneration)
      page->revoke(why);
  }
}

// --- admission ------------------------------------------------------------

GeckoWaylandCompositor::ClientRecord *GeckoWaylandCompositor::record(const wl_client *client) const {
  const auto it = clients_.find(client);
  return it == clients_.end() ? nullptr : it->second.get();
}

void GeckoWaylandCompositor::onClientCreated(wl_listener *listener, void *data) {
  auto *box = reinterpret_cast<CreatedBox *>(listener);
  if (box->owner->creatingNameClient_) return;  // our lookup client: no record, never admitted
  box->owner->admit(static_cast<wl_client *>(data));
}

void GeckoWaylandCompositor::admit(wl_client *client) {
  static quint64 serials = 0;
  auto rec = std::make_unique<ClientRecord>();
  rec->owner = this;
  rec->client = client;
  rec->serial = ++serials;
  if (preconnectHost_) {
    rec->admitted = true;
    rec->preconnected = true;
    rec->hostPid = preconnectHost_;
    rec->pid = 0;  // unknown: a socketpair's peer credentials are our own
    rec->why = QStringLiteral("pre-connected for host %1").arg(preconnectHost_);
  } else if (shuttingDown_) {
    rec->why = QStringLiteral("shutting down");
  } else {
    PeerCredentials peer = peerCredentials(wl_client_get_fd(client));
    QList<RegisteredHost> hosts;
    for (auto it = hosts_.cbegin(); it != hosts_.cend(); ++it)
      hosts.append({it.key(), it->startTime, it->expectedExecutable, it->maxDescendantDepth});
    const AdmissionResult result = decideAdmission(peer, getuid(), hosts, options_.policy, options_.pidfd);
    if (peer.pidfd >= 0) close(peer.pidfd);
    rec->pid = peer.pid;
    rec->admitted = result.admitted;
    rec->glxtestProbe = result.glxtestProbe;
    rec->hostPid = result.hostPid;
    rec->why = result.why;
  }
  if (rec->admitted) {
    int perHost = 0;
    for (const auto &[c, other] : clients_)
      if (other->countsForHost && other->hostPid == rec->hostPid) ++perHost;
    if (perHost >= options_.maxClientsPerHost) {
      rec->admitted = false;
      rec->glxtestProbe = false;
      rec->why = QStringLiteral("host %1 already has %2 clients").arg(rec->hostPid).arg(perHost);
    }
    rec->generation = hosts_.value(rec->hostPid).generation;
    rec->hostStartTime = hosts_.value(rec->hostPid).startTime;
    rec->countsForHost = rec->admitted;
  }
  rec->destroyBox.record = rec.get();
  rec->destroyBox.listener.notify = &GeckoWaylandCompositor::onClientDestroyed;
  wl_client_add_destroy_listener(client, &rec->destroyBox.listener);
  ClientRecord *raw = rec.get();
  clients_.emplace(client, std::move(rec));

  if (raw->admitted) {
    ++admitted_;
    if (raw->glxtestProbe) ++glxtestAdmitted_;
    qInfo().noquote() << "gecko-wayland: admitted:" << raw->why << "generation" << raw->generation;
    const qint64 pid = raw->pid, hostPid = raw->hostPid;
    post([this, pid, hostPid] { emit clientAdmitted(pid, hostPid); });
  } else {
    refuseLater(client, raw->why);
  }
}

void GeckoWaylandCompositor::refuseLater(wl_client *client, const QString &why) {
  ClientRecord *rec = record(client);
  if (!rec) return;
  ++refused_;
  lastRefusal_ = why;
  qWarning().noquote() << "gecko-wayland: refused client pid" << rec->pid << ":" << why;
  const qint64 pid = rec->pid;
  post([this, pid, why] { emit clientRefused(pid, why); });
  // The client sees no globals (globalFilter) and gets a protocol error now;
  // the connection is closed on the next event-loop turn (never from inside
  // a libwayland callback of that client).
  int graceMs = 0;
#ifdef DNG_WL_TEST_HOOKS
  graceMs = qMax(0, refusalGraceMs_);
#endif
  if (graceMs == 0) wl_client_post_implementation_error(client, "connection refused by DaliNira");
  const quint64 serial = rec->serial;
  QTimer::singleShot(graceMs, this, [this, client, serial] {
    ClientRecord *again = record(client);
    if (again && again->serial == serial) wl_client_destroy(client);
  });
}

void GeckoWaylandCompositor::destroyClient(wl_client *client, const QString &why) {
  ClientRecord *rec = record(client);
  if (!rec) return;
  qWarning().noquote() << "gecko-wayland: disconnecting client pid" << rec->pid << ":" << why;
  rec->admitted = false;  // no globals, no new objects; still counted for its host until destroyed
  rec->why = why;
  wl_client_post_implementation_error(client, "disconnected by DaliNira");
  const quint64 serial = rec->serial;
  QTimer::singleShot(0, this, [this, client, serial] {
    ClientRecord *again = record(client);
    if (again && again->serial == serial) wl_client_destroy(client);
  });
}

void GeckoWaylandCompositor::onClientDestroyed(wl_listener *listener, void *) {
  auto *box = reinterpret_cast<ClientRecord::Box *>(listener);
  ClientRecord *rec = box->record;
  GeckoWaylandCompositor *self = rec->owner;
  wl_list_remove(&box->listener.link);
  if (self->clipboard_) self->clipboard_->clientDestroyed(rec->client);
  const qint64 pid = rec->pid;
  const bool admitted = rec->admitted || rec->preconnected;
  const bool hadSurface = rec->hadSurface;
  const bool wasAdmitted = rec->admitted;
  self->clients_.erase(rec->client);  // frees rec
  ++self->clientsGone_;
  qInfo().noquote() << "gecko-wayland: client gone pid" << pid << "admitted" << wasAdmitted << "surface" << hadSurface;
  self->post([self, pid, admitted, hadSurface] { emit self->clientGone(pid, admitted, hadSurface); });
}

bool GeckoWaylandCompositor::interfaceVisible(bool admitted, const char *name, bool offerFractionalScale) {
  if (!admitted || !name) return false;
  if (!offerFractionalScale && std::strcmp(name, "wp_fractional_scale_manager_v1") == 0) return false;
  return interfaceAllowed(name);
}

bool GeckoWaylandCompositor::globalFilter(const wl_client *client, const wl_global *global, void *data) {
  auto *self = static_cast<GeckoWaylandCompositor *>(data);
  // Our own lookup client (globalName()): "visible" only inside a name
  // lookup; it has no registry, so nothing is ever announced to it.
  if (client == self->nameClient_) return self->nameLookup_;
  const wl_interface *interface = wl_global_get_interface(global);
  if (interface == &kNameProbeInterface) return false;
  const ClientRecord *rec = self->record(client);
  const bool admitted = rec && rec->admitted && !self->shuttingDown_;
  const char *name = interface->name;
  if (admitted && rec->glxtestProbe) {
    if (std::strcmp(name, "zwp_linux_dmabuf_v1") == 0)
      return self->dmabuf_ && global == self->dmabuf_->global();
    return std::strcmp(name, "wl_compositor") == 0 || std::strcmp(name, "wl_shm") == 0;
  }
  bool visible = interfaceVisible(admitted, name, self->options_.offerFractionalScale);
  if (std::strcmp(name, "wl_data_device_manager") == 0)
    visible = admitted && global == self->nullSelectionGlobal_;
  if (std::strcmp(name, "dng_frame_seal_manager_v1") == 0)
    visible = admitted && global == self->frameSealGlobal_;
  // Only ours, only when Options::dmabuf enabled it (never Qt's own).
  if (std::strcmp(name, "zwp_text_input_manager_v3") == 0)
    visible = admitted && self->textInput_ && global == self->textInput_->global();
  if (std::strcmp(name, "zwp_linux_dmabuf_v1") == 0)
    visible = admitted && self->dmabuf_ && global == self->dmabuf_->global();
  // Only DaliNira's seat; Qt's (and with it QWaylandKeyboard) stays hidden.
  if (std::strcmp(name, "wl_seat") == 0)
    visible = admitted && self->keyboard_ && global == self->keyboard_->global();
  if (visible && std::strcmp(name, "wl_output") == 0) visible = self->outputVisibleTo(global, *rec);
  if (!admitted) {
    ++self->filterCallsUnadmitted_;
    if (visible) ++self->globalsShownUnadmitted_;
    return false;
  }
  if (!visible && !interfaceAllowed(name)) {
    const QString iface = QString::fromLatin1(name);
    if (!self->hiddenGlobals_.contains(iface)) self->hiddenGlobals_.append(iface);
  }
  return visible;
}

// --- surfaces -------------------------------------------------------------

void GeckoWaylandCompositor::handleSurfaceCreated(QWaylandSurface *surface) {
  if (shuttingDown_) return;
  ClientRecord *rec = record(surface->waylandClient());
  if (!rec || !rec->admitted) {
    // Cannot happen (no wl_compositor without admission); fail closed.
    qCritical() << "gecko-wayland: surface from a client that is not admitted";
    if (rec) destroyClient(rec->client, QStringLiteral("surface without admission"));
    return;
  }
  if (rec->glxtestProbe) {
    destroyClient(rec->client, QStringLiteral("glxtest probe client may not create surfaces"));
    return;
  }
  rec->hadSurface = true;
  appliedIndex_->watchSurface(surface->resource(), rec->serial);
  if (++rec->surfaces > options_.maxSurfacesPerClient) {
    destroyClient(rec->client, QStringLiteral("too many surfaces"));
    return;
  }
  // Surfaces that are not (yet) part of a page: the page itself checks every
  // buffer before copying it (GeckoWaylandPageWindow::captureCommit).
  connect(surface, &QWaylandSurface::bufferSizeChanged, this, [this, surface] { checkBuffer(surface); });
  const wl_client *client = rec->client;
  const quint64 serial = rec->serial;
  connect(surface, &QWaylandSurface::surfaceDestroyed, this, [this, client, serial] {
    ClientRecord *r = record(client);
    if (r && r->serial == serial) --r->surfaces;
  });
}

void GeckoWaylandCompositor::checkBuffer(QWaylandSurface *surface) {
  const QSize size = surface->bufferSize();
  if (size.isEmpty() || withinBufferLimits(size)) return;  // empty: no buffer attached
  rejectBuffer(surface, QStringLiteral("buffer %1x%2 exceeds the limit").arg(size.width()).arg(size.height()));
}

void GeckoWaylandCompositor::handleToplevel(QWaylandXdgToplevel *toplevel, QWaylandXdgSurface *xdgSurface) {
  if (shuttingDown_) return;
  wl_client *client = xdgSurface->surface()->waylandClient();
  ClientRecord *rec = record(client);
  if (!rec || !rec->admitted) return;
  if (++rec->toplevels > options_.maxToplevelsPerClient) {
    destroyClient(client, QStringLiteral("too many toplevels"));
    return;
  }
  ToplevelState state;
  state.toplevel = toplevel;
  state.xdgSurface = xdgSurface;
  state.client = client;
  toplevels_.insert(toplevel, state);
  connect(toplevel, &QWaylandXdgToplevel::titleChanged, this, [this, toplevel] { evaluateToplevel(toplevel); });
  const quint64 serial = rec->serial;
  connect(toplevel, &QObject::destroyed, this, [this, toplevel, client, serial] {
    toplevels_.remove(toplevel);
    ClientRecord *r = record(client);
    if (r && r->serial == serial) --r->toplevels;
  });
  evaluateToplevel(toplevel);
}

void GeckoWaylandCompositor::refuseToplevel(ToplevelState &state, const QString &title, const QString &why) {
  state.state = ToplevelState::State::Refused;
  ++surfacesRefused_;
  lastRefusal_ = why;
  const ClientRecord *rec = record(state.client);
  const qint64 pid = rec ? rec->pid : 0;
  qWarning().noquote() << "gecko-wayland: refused toplevel" << title << "of pid" << pid << ":" << why;
  post([this, pid, title, why] { emit surfaceRefused(pid, title, why); });
}

void GeckoWaylandCompositor::evaluateToplevel(QWaylandXdgToplevel *toplevel) {
  auto it = toplevels_.find(toplevel);
  if (it == toplevels_.end() || !it->toplevel || !it->xdgSurface) return;
  ToplevelState &state = *it;
  const QString title = toplevel->title();
  if (state.state != ToplevelState::State::Pending) {
    if (state.state == ToplevelState::State::Bound)
      qInfo().noquote() << "gecko-wayland: bound toplevel retitled (identity unchanged):" << title;
    return;
  }
  if (!title.startsWith(kTitlePrefix)) return;  // not (yet) a host display window
  const QString tag = title.mid(kTitlePrefix.size());
  const ClientRecord *rec = record(state.client);
  if (!rec || !rec->admitted) return;

  if (usedTags_.contains(tag)) {
    refuseToplevel(state, title, QStringLiteral("duplicate tag"));
    return;
  }
  GeckoWaylandPageWindow *target = nullptr;
  for (const auto &page : std::as_const(pages_))
    if (page && !page->isStale() && page->binding().tag == tag) target = page;
  if (!target) {
    refuseToplevel(state, title, QStringLiteral("unknown tag"));
    return;
  }
  if (target->binding().hostPid != rec->hostPid) {
    refuseToplevel(state, title, QStringLiteral("tag belongs to another host"));
    return;
  }
  if (currentGeneration(rec->hostPid) != target->binding().generation) {
    refuseToplevel(state, title, QStringLiteral("stale generation"));
    return;
  }
  // The connection, not only the tag, must belong to the tag's generation:
  // a connection admitted before the host was re-registered stays bound to
  // the old generation.
  if (rec->generation != target->binding().generation) {
    refuseToplevel(state, title,
                   QStringLiteral("connection admitted under generation %1, tag issued for generation %2")
                       .arg(rec->generation)
                       .arg(target->binding().generation));
    return;
  }
  usedTags_.insert(tag);
  state.state = ToplevelState::State::Bound;
  target->attachToplevel(toplevel, state.xdgSurface);
  qInfo().noquote() << "gecko-wayland: bound" << title << "to window" << target->binding().windowId
                    << "generation" << target->binding().generation;
  const quint64 generation = target->binding().generation;
  const QString windowId = target->binding().windowId;
  post([this, generation, windowId] { emit surfaceAvailable(generation, windowId); });
}

void GeckoWaylandCompositor::handlePopup(QWaylandXdgPopup *popup, QWaylandXdgSurface *xdgSurface) {
  // Popups (menus, <select>) of a page's toplevel are drawn inside that
  // page (GeckoWaylandPageWindow::adoptPopup). Any other popup is dismissed
  // at once, so the client never waits on one and nothing it draws escapes
  // a page area.
  if (shuttingDown_) return;
  const wl_client *client = xdgSurface->surface() ? xdgSurface->surface()->waylandClient() : nullptr;
  const quint32 objectId = client && client == pendingPopupClient_ ? pendingPopupId_ : 0;
  pendingPopupClient_ = nullptr;
  pendingPopupId_ = 0;
  for (const auto &page : std::as_const(pages_))
    if (page && page->adoptPopup(popup, xdgSurface, objectId)) {
      ++popupsAdopted_;
      return;
    }
  ++popupsDismissed_;
  const ClientRecord *rec = record(xdgSurface->surface()->waylandClient());
  const qint64 pid = rec ? rec->pid : 0;
  post([this, pid] { emit popupDismissed(pid); });
  QPointer<QWaylandXdgPopup> guard(popup);
  QTimer::singleShot(0, this, [this, guard] {
    if (guard) {
      guard->sendPopupDone();
      ++popupsDone_;
    }
    scheduleFlush();
  });
}

void GeckoWaylandCompositor::scheduleFlush() {
  if (flushQueued_ || !compositor_) return;
  flushQueued_ = true;
  QMetaObject::invokeMethod(
      this,
      [this] {
        flushQueued_ = false;
        if (compositor_) wl_display_flush_clients(compositor_->display());
      },
      Qt::QueuedConnection);
}

QJsonObject GeckoWaylandCompositor::counters() const {
  QJsonObject o;
  o.insert(QStringLiteral("appliedTrackedSurfaces"), appliedIndex_->surfaces());
  o.insert(QStringLiteral("appliedTrackedBuffers"), appliedIndex_->buffers());
  o.insert(QStringLiteral("syncCachedCommits"), appliedIndex_->cachedCommits());
  o.insert(QStringLiteral("sealsAccepted"), appliedIndex_->sealsAccepted());
  o.insert(QStringLiteral("sealsDiscarded"), appliedIndex_->sealsDiscarded());
  o.insert(QStringLiteral("bufferReleases"), appliedIndex_->releases());
  qint64 ownedBytes = 0;
  for (const auto &entry : clients_) ownedBytes += entry.second->ownedCopyBytes;
  o.insert(QStringLiteral("ownedCopyBytes"), ownedBytes);
  o.insert(QStringLiteral("running"), compositor_ != nullptr);
  o.insert(QStringLiteral("socket"), socketPath_);
  o.insert(QStringLiteral("admitted"), admitted_);
  o.insert(QStringLiteral("glxtestAdmitted"), glxtestAdmitted_);
  o.insert(QStringLiteral("refused"), refused_);
  o.insert(QStringLiteral("surfacesRefused"), surfacesRefused_);
  o.insert(QStringLiteral("clientsGone"), clientsGone_);
  o.insert(QStringLiteral("popupsDismissed"), popupsDismissed_);
  o.insert(QStringLiteral("popupsDone"), popupsDone_);
  o.insert(QStringLiteral("popupsAdopted"), popupsAdopted_);
  o.insert(QStringLiteral("popupGrabs"), popupGrabs_);
  o.insert(QStringLiteral("oversizedBuffers"), oversizedBuffers_);
  o.insert(QStringLiteral("staleEndpointsReclaimed"), staleEndpointsReclaimed_);
  o.insert(QStringLiteral("filterCallsUnadmitted"), filterCallsUnadmitted_);
  o.insert(QStringLiteral("globalsShownUnadmitted"), globalsShownUnadmitted_);
  o.insert(QStringLiteral("outputNameMismatches"), outputNameMismatches_);
  o.insert(QStringLiteral("subsurfacesUnmapped"), subsurfacesUnmapped_);
  o.insert(QStringLiteral("keyboardFocusChanges"), keyboard_ ? keyboard_->focusChanges() : 0);
  o.insert(QStringLiteral("keymapLayout"), keyboard_ ? keyboard_->keymapLayout() : QString());
  o.insert(QStringLiteral("sessionKeyboard"), session_ != nullptr);
  o.insert(QStringLiteral("inertSelections"), inertSelections_);  // inert endpoint only: set_selection with a source, never offered
  if (textInput_) {
    const auto &t = textInput_->counters();
    o.insert(QStringLiteral("textInputEnables"), t.enables);
    o.insert(QStringLiteral("textInputCommits"), t.commits);
    o.insert(QStringLiteral("textInputEventsSent"), t.eventsSent);
  }
  if (clipboard_) {
    const auto &c = clipboard_->counters();
    o.insert(QStringLiteral("clipboardPublished"), c.published);
    o.insert(QStringLiteral("clipboardRefusedUnfocused"), c.refusedUnfocused);
    o.insert(QStringLiteral("clipboardOffersSent"), c.offersSent);
    o.insert(QStringLiteral("clipboardPastesServed"), c.pastesServed);
    o.insert(QStringLiteral("clipboardReceivesRefused"), c.receivesRefused);
    o.insert(QStringLiteral("clipboardTransfersAborted"), c.transfersAborted);
    o.insert(QStringLiteral("clipboardDragsStarted"), c.dragsStarted);
    o.insert(QStringLiteral("clipboardDragsRefused"), c.dragsRefused);
    o.insert(QStringLiteral("clipboardDrops"), c.drops);
    o.insert(QStringLiteral("clipboardDragTransfers"), c.dragTransfers);
    o.insert(QStringLiteral("clipboardDesktopDrops"), c.desktopDrops);
    o.insert(QStringLiteral("clipboardExports"), c.exports);
    o.insert(QStringLiteral("clipboardExportsDropped"), c.exportsDropped);
    o.insert(QStringLiteral("clipboardDesktopDropsServed"), c.desktopDropsServed);
    o.insert(QStringLiteral("clipboardDesktopReceivesBeforeDrop"), c.desktopReceivesBeforeDrop);
  }
  o.insert(QStringLiteral("sessionKeyboardWhy"), sessionKeyboardWhy_);
  o.insert(QStringLiteral("copyBudgetRejections"), copyBudgetRejections_);
  o.insert(QStringLiteral("shmCommits"), shmCommits_);
  o.insert(QStringLiteral("dmabufCommits"), dmabufCommits_);
  o.insert(QStringLiteral("unsupportedCommits"), unsupportedCommits_);
  o.insert(QStringLiteral("glDirectFrames"), glDirectFrames_);
  o.insert(QStringLiteral("glComposedFrames"), glComposedFrames_);
  o.insert(QStringLiteral("glFailedFrames"), glFailedFrames_);
  o.insert(QStringLiteral("glLastWhy"), glLastWhy_);
  QJsonObject reasons;
  for (auto it = glComposeReasons_.cbegin(); it != glComposeReasons_.cend(); ++it) reasons.insert(it.key(), it.value());
  o.insert(QStringLiteral("glComposeReasons"), reasons);
  QJsonArray pages;
  for (const auto &page : pages_) {
    if (!page) continue;
    const QJsonObject p = page->inspect();
    QJsonObject s;
    for (const char *key : {"dmabufSubmitted", "dmabufRefused", "dmabufFramesPresented", "dmabufReadbackFailures",
                            "dmabufCopiesInFlight", "dmabufImporter", "glMode", "glDirectFrames",
                            "glComposedFrames", "glLateReadbacks", "rejectedBuffers",
                            // page-level proof (r3: compositor-wide counts hid a page never shown)
                            "unsupportedBuffers", "fencesCertified", "awaitingContentReady", "gpuNode",
                            "secondDmabufSurfaceRefused", "shmCopies", "surfaces", "gpuFormat",
                            "gpuRegionOpaque"})
      if (p.contains(QLatin1String(key))) s.insert(QLatin1String(key), p.value(QLatin1String(key)));
    pages.append(s);
  }
  o.insert(QStringLiteral("pages"), pages);
  o.insert(QStringLiteral("dmabufOffered"), dmabuf_ != nullptr);
  o.insert(QStringLiteral("dmabufBuffers"), dmabuf_ ? dmabuf_->liveBuffers() : 0);
  // Process-wide: Qt-side records of dmabuf buffers not yet deleted by Qt.
  o.insert(QStringLiteral("dmabufQtBuffers"), QtBufferRegistry::liveBuffers());
  int confirmedOutputs = 0;
  for (const OutputSlot &slot : outputs_)
    if (slot.confirmed) ++confirmedOutputs;
  o.insert(QStringLiteral("pageOutputs"), confirmedOutputs);
  o.insert(QStringLiteral("lastRefusal"), lastRefusal_);
  o.insert(QStringLiteral("clients"), int(clients_.size()));
  o.insert(QStringLiteral("hiddenGlobals"), QJsonValue::fromVariant(hiddenGlobals_));
  int pending = 0;
  for (const auto &t : toplevels_)
    if (t.state == ToplevelState::State::Pending) ++pending;
  o.insert(QStringLiteral("pendingToplevels"), pending);
  return o;
}

}  // namespace dalinira::engine::wayland
