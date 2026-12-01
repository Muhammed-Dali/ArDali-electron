// Real Qt Wayland client + real SHM commits and wp_presentation wire events.
// The private headless fixture synthesizes feedback after inspecting applied
// state. This tests transport/association, NOT physical desktop presentation.
#include "gecko_wayland_shm_presenter.h"
#include <QApplication>
#include <QBackingStore>
#include <QPainter>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QWaylandBufferRef>
#include <QWaylandCompositor>
#include <QWaylandOutput>
#include <QWaylandSurface>
#include <QWaylandView>
#include <QWaylandXdgShell>
#include <QWindow>
#include <wayland-server-core.h>
#include "presentation-time-server-protocol.h"
#include <cstdio>
#include <cstring>
#include <list>
#include <map>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
using namespace dalinira::engine::wayland;
using namespace dalinira::engine::wayland::trusted;
namespace {
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "FAIL presenter client line %d: %s\n", __LINE__, #x); return 1; } } while (false)
int client() {
  REQUIRE(QGuiApplication::platformName().startsWith("wayland"));
  const QString mode = qEnvironmentVariable("DNG_PRESENTER_MODE");
  QWindow window; window.setSurfaceType(QSurface::RasterSurface); window.setFlag(Qt::FramelessWindowHint);
  window.resize(400, 300); window.show();
  REQUIRE(QTest::qWaitForWindowExposed(&window));
  GeckoWaylandShmPresenter presenter(&window, mode == "budget" ? 1 : 16 * 1024 * 1024);
  QSignalSpy failed(&presenter, &GeckoWaylandShmPresenter::failed);
  QSignalSpy feedback(&presenter, &GeckoWaylandShmPresenter::feedback);
  QString why;
  REQUIRE(presenter.initialize(&why));
  REQUIRE(QTest::qWaitFor([&] { return presenter.isReady() || !failed.isEmpty(); }));
  if (mode == "unsupported") { REQUIRE(!presenter.isReady()); REQUIRE(!failed.isEmpty()); return 0; }
  REQUIRE(presenter.isReady());
  const auto target = presenter.target();
  FrameLedger ledger(target.connection, target.surface);
  const Document doc{1, 2, 3, 4, 1, 5, "win-fixture", "tab-fixture", "42"};
  const Configure cfg{1, 17, {400, 300}, qRound(window.devicePixelRatio() * 120), 10};
  REQUIRE(ledger.begin(doc, cfg, {1}, 0)); REQUIRE(ledger.observeConfigureAck(doc, 1, 17));
  const SurfaceCommit observed{1, 100, 1, 400 * 300 * 4};
  const RenderCertificate simulatedUpstream{doc, cfg, observed, 10};
  const auto reservation = ledger.observeCommit(observed, simulatedUpstream);
  REQUIRE(reservation && ledger.copied(reservation, true));
  const quint64 candidate = ledger.preparePresentation(); REQUIRE(candidate);
  bool recorded = false;
  QObject::connect(&presenter, &GeckoWaylandShmPresenter::committed, &presenter,
      [&](const QtCommit &commit) { recorded = ledger.observeQtCommit(commit); });
  QObject::connect(&presenter, &GeckoWaylandShmPresenter::feedback, &presenter,
      [&](const PresentationReceipt &receipt) { ledger.presented(receipt); });
  const QSize pixels = (QSizeF(window.size()) * window.devicePixelRatio()).toSize();
  QImage frame(pixels, QImage::Format_ARGB32_Premultiplied);
  frame.setDevicePixelRatio(window.devicePixelRatio()); frame.fill(QColor(17, 91, 153));
  if (qEnvironmentVariableIsSet("DNG_PRESENTER_BASELINE")) {
    // The previous real submit path: flushing a QBackingStore cannot supply
    // the missing exact buffer/commit observation or a presentation receipt.
    QBackingStore legacy(&window); legacy.resize(window.size());
    const QRect rect(QPoint(), window.size()); legacy.beginPaint(rect);
    { QPainter painter(legacy.paintDevice()); painter.drawImage(rect, frame); }
    legacy.endPaint(); legacy.flush(rect);
    REQUIRE(recorded); // expected FAIL before the native presenter integration
  }
  const bool submitted = presenter.submit(candidate, frame, &why);
  if (mode == "budget") {
    REQUIRE(!submitted); REQUIRE(presenter.allocatedBytes() == 0); REQUIRE(!recorded); return 0;
  }
  REQUIRE(submitted); REQUIRE(recorded); REQUIRE(!ledger.inputAllowed()); REQUIRE(feedback.isEmpty());
  REQUIRE(!presenter.submit(candidate, frame, &why)); // bounded outstanding receipt
  if (mode == "cancel") { presenter.cancel(); ledger.invalidate(); }
  // Explicit harness barrier: the server cannot acknowledge before this
  // assertion that a real submit has NOT opened input.
  printf("ALLOW-FEEDBACK\n"); fflush(stdout);
  if (mode == "cancel") {
    window.hide(); REQUIRE(presenter.allocatedBytes() == 0); REQUIRE(!ledger.inputAllowed()); return 0;
  }
  REQUIRE(QTest::qWaitFor([&] { return !feedback.isEmpty() || !failed.isEmpty(); }));
  REQUIRE(failed.isEmpty()); REQUIRE(feedback.size() == 1);
  const auto receipt = feedback.first().first().value<PresentationReceipt>();
  REQUIRE(receipt.commit.candidate == candidate);
  REQUIRE(receipt.commit.connection == target.connection && receipt.commit.surface == target.surface);
  REQUIRE(receipt.commit.buffer && receipt.commit.serial == 1);
  REQUIRE(receipt.discarded == (mode == "discard"));
  REQUIRE(ledger.inputAllowed() == (mode != "discard"));
  window.hide(); REQUIRE(!presenter.isReady()); REQUIRE(presenter.allocatedBytes() == 0);
  return 0;
}

class Fixture : public QObject {
 public:
  struct Surface {
    QPointer<QWaylandSurface> object;
    std::unique_ptr<QWaylandView> view;
    quint64 wireCommit = 0, applied = 0;
    uint32_t attached = 0, appliedBuffer = 0;
  };
  struct Feedback { Fixture *owner; wl_resource *resource; wl_resource *surface; quint64 commit; };
  QWaylandCompositor compositor;
  std::unique_ptr<QWaylandXdgShell> shell;
  std::map<wl_resource *, std::unique_ptr<Surface>> surfaces;
  std::list<Feedback *> pending;
  wl_global *global = nullptr;
  wl_protocol_logger *logger = nullptr;
  qint64 expectedPid = 0;
  bool allow = false, discard = false, bad = false;
  int snapshots = 0;
  ~Fixture() override {
    if (logger) wl_protocol_logger_destroy(logger);
    if (global) wl_global_destroy(global);
    wl_display_destroy_clients(compositor.display());
    surfaces.clear();
  }
  static void destroyResource(wl_client *, wl_resource *r) { wl_resource_destroy(r); }
  static void feedbackRequest(wl_client *client, wl_resource *manager, wl_resource *surface, uint32_t id) {
    auto *f = static_cast<Fixture *>(wl_resource_get_user_data(manager));
    auto it = f->surfaces.find(surface);
    auto *resource = wl_resource_create(client, &wp_presentation_feedback_interface, 1, id);
    if (!resource) { wl_client_post_no_memory(client); return; }
    if (it == f->surfaces.end()) { wp_presentation_feedback_send_discarded(resource); wl_resource_destroy(resource); return; }
    auto *pending = new Feedback{f, resource, surface, it->second->wireCommit + 1};
    f->pending.push_back(pending);
    wl_resource_set_implementation(resource, nullptr, pending, [](wl_resource *r) {
      auto *p = static_cast<Feedback *>(wl_resource_get_user_data(r)); p->owner->pending.remove(p); delete p;
    });
  }
  static void bind(wl_client *client, void *data, uint32_t, uint32_t id) {
    const static struct wp_presentation_interface impl{destroyResource, feedbackRequest};
    auto *r = wl_resource_create(client, &wp_presentation_interface, 1, id);
    if (!r) { wl_client_post_no_memory(client); return; }
    wl_resource_set_implementation(r, &impl, data, nullptr); wp_presentation_send_clock_id(r, CLOCK_MONOTONIC);
  }
  static void protocol(void *data, wl_protocol_logger_type direction, const wl_protocol_logger_message *message) {
    if (direction != WL_PROTOCOL_LOGGER_REQUEST) return;
    auto *f = static_cast<Fixture *>(data); auto it = f->surfaces.find(message->resource);
    if (it == f->surfaces.end()) return;
    if (!std::strcmp(message->message->name, "attach"))
      it->second->attached = message->arguments[0].o ? wl_resource_get_id(reinterpret_cast<wl_resource *>(message->arguments[0].o)) : 0;
    if (!std::strcmp(message->message->name, "commit")) ++it->second->wireCommit;
  }
  void deliver() {
    if (!allow) return;
    const auto copy = pending;
    for (auto *p : copy) {
      auto it = surfaces.find(p->surface);
      if (it == surfaces.end() || it->second->applied < p->commit) continue;
      if (it->second->applied != p->commit || !it->second->appliedBuffer) bad = true;
      if (discard || bad) wp_presentation_feedback_send_discarded(p->resource);
      else wp_presentation_feedback_send_presented(p->resource, 0, 1, 0, 16666666, 0, uint32_t(p->commit), 0);
      wl_resource_destroy(p->resource);
    }
    wl_display_flush_clients(compositor.display());
  }
  bool start(const QString &socket, bool presentation) {
    compositor.setSocketName(socket.toUtf8()); compositor.create();
    auto *output = new QWaylandOutput(&compositor, nullptr);
    const QWaylandOutputMode mode({800, 600}, 60000);
    output->addMode(mode, true); output->setCurrentMode(mode);
    shell = std::make_unique<QWaylandXdgShell>(&compositor);
    connect(shell.get(), &QWaylandXdgShell::toplevelCreated, this, [](QWaylandXdgToplevel *top, QWaylandXdgSurface *) {
      top->sendConfigure({400, 300}, QList<QWaylandXdgToplevel::State>{QWaylandXdgToplevel::ActivatedState});
    });
    connect(&compositor, &QWaylandCompositor::surfaceCreated, this, [this](QWaylandSurface *object) {
      auto s = std::make_unique<Surface>(); s->object = object; s->view = std::make_unique<QWaylandView>(); s->view->setSurface(object);
      auto *resource = object->resource(); surfaces.emplace(resource, std::move(s));
      connect(object, &QWaylandSurface::redraw, this, [this, resource] {
        auto it = surfaces.find(resource); if (it == surfaces.end()) return;
        auto &s = *it->second; s.view->advance(); const auto buffer = s.view->currentBuffer();
        s.applied = s.wireCommit; s.appliedBuffer = buffer.hasBuffer() && buffer.wl_buffer() ? wl_resource_get_id(buffer.wl_buffer()) : 0;
        if (s.appliedBuffer) {
          if (s.appliedBuffer != s.attached || !buffer.isSharedMemory() ||
              s.object->destinationSize() != QSize(400, 300)) bad = true;
          else ++snapshots;
        }
        deliver();
      });
      connect(object, &QWaylandSurface::surfaceDestroyed, this, [this, resource] { surfaces.erase(resource); });
    });
    wl_display_set_global_filter(compositor.display(), [](const wl_client *client, const wl_global *, void *data) {
      pid_t pid = 0; uid_t uid = 0; gid_t gid = 0;
      wl_client_get_credentials(const_cast<wl_client *>(client), &pid, &uid, &gid);
      return pid == static_cast<Fixture *>(data)->expectedPid;
    }, this);
    logger = wl_display_add_protocol_logger(compositor.display(), protocol, this);
    if (presentation) global = wl_global_create(compositor.display(), &wp_presentation_interface, 1, this, bind);
    return QFile::exists(socket);
  }
};
}
class TestPresenter : public QObject {
  Q_OBJECT
 private slots:
  void actualQtWaylandSubmit_data() {
    QTest::addColumn<QString>("mode");
    for (const char *mode : {"present", "discard", "cancel", "budget", "unsupported"}) QTest::newRow(mode) << QString::fromLatin1(mode);
  }
  void actualQtWaylandSubmit() {
    QFETCH(QString, mode);
    QTemporaryDir root(qEnvironmentVariable("DNG_WL_TEST_ROOT") + "/p-XXXXXX"); QVERIFY(root.isValid());
    Fixture fixture; fixture.discard = mode == "discard";
    QVERIFY(fixture.start(root.path() + "/w", mode != "unsupported"));
    QProcess child; QProcessEnvironment env;
    env.insert("PATH", "/usr/bin:/bin"); env.insert("LANG", "C.UTF-8");
    env.insert("HOME", root.path()); env.insert("XDG_RUNTIME_DIR", root.path());
    env.insert("QT_QPA_PLATFORM", "wayland"); env.insert("QT_WAYLAND_CLIENT_BUFFER_INTEGRATION", "none");
    env.insert("QT_SCALE_FACTOR", qEnvironmentVariable("QT_SCALE_FACTOR", "1"));
    env.insert("WAYLAND_DISPLAY", root.path() + "/w"); env.insert("DBUS_SESSION_BUS_ADDRESS", "unix:path=" + root.path() + "/no-bus");
    env.insert("DNG_PRESENTER_CHILD", "1"); env.insert("DNG_PRESENTER_MODE", mode);
    if (qEnvironmentVariableIsSet("DNG_PRESENTER_BASELINE")) env.insert("DNG_PRESENTER_BASELINE", "1");
    child.setProcessEnvironment(env); child.setProgram(QCoreApplication::applicationFilePath());
    QByteArray output;
    connect(&child, &QProcess::readyReadStandardOutput, this, [&] {
      output += child.readAllStandardOutput();
      if (output.contains("ALLOW-FEEDBACK")) { fixture.allow = true; fixture.deliver(); }
    });
    child.start(); QVERIFY(child.waitForStarted()); fixture.expectedPid = child.processId();
    QVERIFY(QTest::qWaitFor([&] { return child.state() == QProcess::NotRunning; }, 15000));
    output += child.readAllStandardOutput(); output += child.readAllStandardError();
    QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0, output.constData());
    QVERIFY(!fixture.bad);
    if (mode == "present" || mode == "discard") QVERIFY(fixture.snapshots > 0);
  }
};
int main(int argc, char **argv) {
  QApplication app(argc, argv);
  if (qEnvironmentVariableIsSet("DNG_PRESENTER_CHILD")) return client();
  if (QGuiApplication::platformName() != "offscreen" || !qEnvironmentVariableIsEmpty("DISPLAY") ||
      !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") || qEnvironmentVariableIsEmpty("DNG_WL_TEST_ROOT")) return 2;
  TestPresenter test; return QTest::qExec(&test, argc, argv);
}
#include "tst_gecko_wayland_presenter.moc"
