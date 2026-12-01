// The optional Gecko adapter (browser/native/engine/gecko) without Gecko:
//  - runtime validation, on test runtimes broken in one way each;
//  - the host launcher's environment and arguments;
//  - the IPC server's transport security, against a client in this process;
//  - the X11 embedder off xcb (it must refuse, not crash);
//  - complete sessions against gecko_fake_host, which the real launcher
//    starts from a test runtime exactly as it starts Gecko's `firefox`:
//    authentication, requests, cancellation, deadlines, stale and invalid
//    replies, beforeunload guards, content and host crashes, sequence
//    violations, restarts, guarded shutdown and process-tree cleanup;
//  - a host never outliving its parent (SIGKILL of the parent).
// Every file goes to temporary directories of this test. The real Gecko host
// is tested by browser-gecko-host (gecko_host_test.cpp).

#include <QApplication>
#include <QBuffer>
#include <QImage>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QRegularExpression>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QSettings>
#include <QXmlStreamReader>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>
#include <QtEndian>

#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <iostream>
#include <sys/stat.h>
#include <unistd.h>

#include "engine/gecko/gecko_host_process.h"
#include "engine/gecko/gecko_ipc_server.h"
#include "engine/gecko/gecko_runtime.h"
#include "engine/gecko/gecko_session.h"
#include "engine/gecko/gecko_x11_embedder.h"

#define CHECK(condition)                                                                    \
  do {                                                                                      \
    if (!(condition)) {                                                                     \
      std::cout << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #condition << std::endl; \
      std::_Exit(1);                                                                        \
    }                                                                                       \
  } while (false)

namespace dalinira::engine {
class GeckoSessionTestAccess {
 public:
  static void receive(GeckoSession &session, quint64 generation, const QJsonObject &message) {
    session.receive(generation, message);
  }
  static GeckoIpcServer *ipc(GeckoSession &session) { return session.ipc_; }
  static QJsonObject pendingMessage(GeckoSession &session, const QString &id) {
    return session.pending_.value(id).message;
  }
};
}  // namespace dalinira::engine

namespace {

using namespace dalinira::engine;
using Access = GeckoSessionTestAccess;
using View = GeckoSessionView;

bool waitUntil(const std::function<bool()> &condition, int timeoutMs = 10000) {
  QElapsedTimer timer;
  timer.start();
  while (!condition()) {
    if (timer.elapsed() > timeoutMs) return false;
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(5);
  }
  return true;
}

QJsonObject result(GeckoRequest *request, const QString &status = QStringLiteral("completed")) {
  CHECK(request);
  CHECK(waitUntil([&] { return request->isFinished(); }));
  if (request->status() != status) {
    std::cout << "request " << request->id().toStdString() << ": " << request->status().toStdString() << " "
              << QJsonDocument(request->result()).toJson(QJsonDocument::Compact).toStdString() << std::endl;
  }
  CHECK(request->status() == status);
  return request->result();
}

bool alive(qint64 pid) {
  QFile stat(QStringLiteral("/proc/%1/stat").arg(pid));
  if (!stat.open(QIODevice::ReadOnly)) return false;
  const QByteArray text = stat.readAll();
  return text.mid(text.lastIndexOf(')') + 2, 1) != "Z";
}

bool writeFile(const QString &path, const QByteArray &content, QFile::Permissions permissions) {
  QFile file(path);
  return file.open(QIODevice::WriteOnly) && file.write(content) == content.size() && file.setPermissions(permissions);
}

constexpr QFile::Permissions kFileMode = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther;
constexpr QFile::Permissions kExecMode = kFileMode | QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther;

// A runtime directory around gecko_fake_host, laid out like Gecko's dist/bin.
QString makeFakeRuntime(const QString &dir) {
  CHECK(QDir().mkpath(dir + QStringLiteral("/modules")));
  QFile::remove(dir + QStringLiteral("/firefox"));
  CHECK(QFile::copy(QStringLiteral(DALINIRA_GECKO_FAKE_HOST), dir + QStringLiteral("/firefox")));
  CHECK(QFile(dir + QStringLiteral("/firefox")).setPermissions(kExecMode));
  CHECK(writeFile(dir + QStringLiteral("/libxul.so"), {}, kFileMode));
  CHECK(writeFile(dir + QStringLiteral("/plugin-container"), {}, kExecMode));
  CHECK(writeFile(dir + QStringLiteral("/platform.ini"), "[Build]\nMilestone=160.0a1\n", kFileMode));
  CHECK(writeFile(dir + QStringLiteral("/modules/AppConstants.sys.mjs"), "  NIGHTLY_BUILD: true,\n", kFileMode));
  return dir;
}

QString hostApplication() { return QStringLiteral(DALINIRA_GECKO_HOST_APP_DIR); }

QString makePrivateDirectory(const QString &path) {
  CHECK(QDir().mkpath(path));
  CHECK(::chmod(QFile::encodeName(path).constData(), 0700) == 0);
  return path;
}

// ---------------------------------------------------------------------------

void checkRuntimeValidation(const QString &base) {
  const QString gre = makeFakeRuntime(base + QStringLiteral("/gre"));
  QStringList problems;
  const auto valid = GeckoRuntime::validate({gre, hostApplication()}, &problems);
  if (!problems.isEmpty()) std::cout << problems.join(QLatin1Char('\n')).toStdString() << std::endl;
  CHECK(valid.isValid() && problems.isEmpty());
  CHECK(valid.executable == QFileInfo(gre).canonicalFilePath() + QStringLiteral("/firefox"));
  CHECK(valid.milestone == QStringLiteral("160.0a1"));
  CHECK(valid.updatePolicyFile == QFileInfo(hostApplication()).canonicalFilePath() + QStringLiteral("/distribution/policies.json"));

  const auto expectProblem = [&](const char *what, const GeckoRuntimePaths &paths, const char *fragment) {
    QStringList found;
    const bool usable = GeckoRuntime::validate(paths, &found).isValid();
    const bool mentioned = found.join(QLatin1Char('\n')).contains(QString::fromLatin1(fragment));
    if (usable || !mentioned) std::cout << what << ": " << found.join(QLatin1Char('|')).toStdString() << std::endl;
    CHECK(!usable && mentioned);
  };
  expectProblem("relative", {QStringLiteral("gre"), hostApplication()}, "not an absolute path");
  expectProblem("missing", {base + QStringLiteral("/nowhere"), hostApplication()}, "does not exist");

  const QString broken = makeFakeRuntime(base + QStringLiteral("/broken"));
  QFile::remove(broken + QStringLiteral("/libxul.so"));
  expectProblem("no libxul", {broken, hostApplication()}, "libxul.so is missing");
  makeFakeRuntime(broken);
  CHECK(writeFile(broken + QStringLiteral("/modules/AppConstants.sys.mjs"), "  NIGHTLY_BUILD: false,\n", kFileMode));
  expectProblem("not nightly", {broken, hostApplication()}, "not a Nightly development build");
  makeFakeRuntime(broken);
  CHECK(QDir().mkpath(broken + QStringLiteral("/distribution")));
  CHECK(writeFile(broken + QStringLiteral("/distribution/policies.json"), "{}", kFileMode));
  expectProblem("runtime policy", {broken, hostApplication()}, "take precedence");
  CHECK(QDir(broken + QStringLiteral("/distribution")).removeRecursively());
  CHECK(writeFile(broken + QStringLiteral("/platform.ini"), "[Build]\nMilestone=161.0a1\n", kFileMode));
  expectProblem("version", {broken, hostApplication()}, "not the version the host application supports");
  makeFakeRuntime(broken);
  CHECK(::chmod(QFile::encodeName(broken).constData(), 0775) == 0);
  expectProblem("group-writable runtime", {broken, hostApplication()}, "can be changed by other users");
  CHECK(::chmod(QFile::encodeName(broken).constData(), 0755) == 0);
  CHECK(QFile(broken + QStringLiteral("/firefox")).setPermissions(kExecMode | QFile::WriteGroup));
  expectProblem("group-writable executable", {broken, hostApplication()}, "only its owner can write");
  // An executable that leads outside the runtime.
  QFile::remove(broken + QStringLiteral("/firefox"));
  CHECK(QFile::link(gre + QStringLiteral("/firefox"), broken + QStringLiteral("/firefox")));
  expectProblem("executable outside", {broken, hostApplication()}, "leads outside");

  // A dedicated ESR runtime built without updater:
  makeFakeRuntime(broken);
  CHECK(writeFile(broken + QStringLiteral("/modules/AppConstants.sys.mjs"), "  MOZ_UPDATER: false,\n", kFileMode));
  CHECK(writeFile(broken + QStringLiteral("/platform.ini"), "[Build]\nMilestone=153.7.0\n", kFileMode));
  CHECK(GeckoRuntime::validate({broken, hostApplication()}, nullptr).isValid());

  // The host application: exactly DaliNira's update policy and name.
  const QString app = base + QStringLiteral("/app");
  CHECK(QDir().mkpath(app));
  for (const QString &entry : {QStringLiteral("application.ini"), QStringLiteral("omni.ja"), QStringLiteral("distribution/policies.json")}) {
    CHECK(QDir().mkpath(QFileInfo(app + QLatin1Char('/') + entry).path()));
    QFile::remove(app + QLatin1Char('/') + entry);
    CHECK(QFile::copy(hostApplication() + QLatin1Char('/') + entry, app + QLatin1Char('/') + entry));
    CHECK(QFile(app + QLatin1Char('/') + entry).setPermissions(kFileMode));
  }
  CHECK(GeckoRuntime::validate({gre, app}, nullptr).isValid());
  CHECK(writeFile(app + QStringLiteral("/distribution/policies.json"),
                  R"({"policies":{"DisableAppUpdate":true,"Extensions":{}}})", kFileMode));
  expectProblem("extra policy", {gre, app}, "must disable application updates and nothing else");
  CHECK(QFile::remove(app + QStringLiteral("/distribution/policies.json")));
  CHECK(QFile::copy(hostApplication() + QStringLiteral("/distribution/policies.json"),
                    app + QStringLiteral("/distribution/policies.json")));
  QFile ini(app + QStringLiteral("/application.ini"));
  CHECK(ini.setPermissions(kFileMode) && ini.open(QIODevice::ReadOnly));
  QByteArray text = ini.readAll();
  ini.close();
  CHECK(writeFile(app + QStringLiteral("/application.ini"), text.replace("Name=DaliNiraGeckoHost", "Name=Other"), kFileMode));
  expectProblem("other application", {gre, app}, "is not the DaliNira Gecko Host");

  // The configured development runtime, as it is on this machine.
  const GeckoRuntimePaths development = GeckoRuntime::developmentPaths();
  QStringList developmentProblems;
  GeckoRuntime::validate(development, &developmentProblems);
  std::cout << "INFO development runtime '" << development.greDirectory.toStdString() << "': "
            << (developmentProblems.isEmpty() ? std::string("usable")
                                              : developmentProblems.join(QStringLiteral("; ")).toStdString())
            << std::endl;
  std::cout << "PASS runtime validation" << std::endl;
}

void checkLaunchEnvironment() {
  QProcessEnvironment system;
  for (const auto &[name, value] : std::initializer_list<std::pair<const char *, const char *>>{
           {"PATH", "/usr/bin"}, {"LANG", "tr_TR.UTF-8"}, {"LC_TIME", "C"}, {"DISPLAY", ":9"},
           {"XAUTHORITY", "/run/user/1000/xauth"}, {"WAYLAND_DISPLAY", "wayland-0"},
           {"DBUS_SESSION_BUS_ADDRESS", "unix:path=/run/user/1000/bus"}, {"HOME", "/home/user"},
           {"LD_PRELOAD", "/tmp/evil.so"}, {"LD_LIBRARY_PATH", "/tmp/lib"}, {"GTK_MODULES", "evil"},
           {"GIO_EXTRA_MODULES", "/tmp/gio"}, {"QT_QPA_PLATFORM", "xcb"}, {"MOZ_FORCE_DISABLE_E10S", "1"},
           {"MOZ_HEADLESS", "1"}, {"GDK_BACKEND", "wayland"}, {"XDG_CONFIG_HOME", "/home/user/.config"}}) {
    system.insert(QString::fromLatin1(name), QString::fromLatin1(value));
  }
  GeckoHostProcess::Config config;
  config.runtime.applicationIni = QStringLiteral("/app/application.ini");
  config.socketPath = QStringLiteral("/run/ipc/host.sock");
  config.tokenFile = QStringLiteral("/run/ipc/token");
  QString error;
  QProcessEnvironment x11 = GeckoHostProcess::environmentFor(system, config, QStringLiteral("/run/s1/home"), &error);
  for (const char *dropped : {"LD_PRELOAD", "LD_LIBRARY_PATH", "GTK_MODULES", "GIO_EXTRA_MODULES", "QT_QPA_PLATFORM",
                              "MOZ_FORCE_DISABLE_E10S", "MOZ_HEADLESS", "WAYLAND_DISPLAY"}) {
    CHECK(!x11.contains(QString::fromLatin1(dropped)));
  }
  for (const auto &[name, value] : std::initializer_list<std::pair<const char *, const char *>>{
           {"PATH", "/usr/bin"}, {"LANG", "tr_TR.UTF-8"}, {"LC_TIME", "C"}, {"DISPLAY", ":9"},
           {"XAUTHORITY", "/run/user/1000/xauth"}, {"DBUS_SESSION_BUS_ADDRESS", "unix:path=/run/user/1000/bus"},
           {"HOME", "/run/s1/home"}, {"XDG_CONFIG_HOME", "/run/s1/home/.config"},
           {"XDG_CACHE_HOME", "/run/s1/home/.cache"}, {"XDG_DATA_HOME", "/run/s1/home/.local/share"},
           {"XDG_STATE_HOME", "/run/s1/home/.local/state"}, {"TMPDIR", "/run/s1/tmp"}, {"GDK_BACKEND", "x11"},
           {"EGL_PLATFORM", "x11"}, {"MOZ_CRASHREPORTER_DISABLE", "1"}, {"MOZ_DISABLE_UPDATE_PROCESSING", "1"},
           {"MOZ_GDB_SLEEP", "0"}, {"DNG_IPC_SOCKET", "/run/ipc/host.sock"}, {"DNG_IPC_TOKEN_FILE", "/run/ipc/token"}}) {
    CHECK(x11.value(QString::fromLatin1(name)) == QString::fromLatin1(value));
  }
  CHECK(!x11.contains(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER")));
  // Linux audio mixers (PulseAudio / PipeWire) must identify the Gecko host as
  // DaliNira with the DaliNira icon, never inheriting spoofed properties.
  {
    const QString pulseProp = x11.value(QStringLiteral("PULSE_PROP"));
    const QString pulseOverride = x11.value(QStringLiteral("PULSE_PROP_OVERRIDE"));
    const QString pipeWireProps = x11.value(QStringLiteral("PIPEWIRE_PROPS"));
    CHECK(pulseProp == pulseOverride);
    CHECK(pulseOverride.contains(QStringLiteral("application.name=\"DaliNira\"")) &&
          pulseOverride.contains(QStringLiteral("application.id=\"dalinira\"")) &&
          pulseOverride.contains(QStringLiteral("application.icon_name=\"dalinira\"")) &&
          !pulseOverride.contains(QStringLiteral("firefox"), Qt::CaseInsensitive));
    CHECK(pipeWireProps.contains(QStringLiteral("application.name=\"DaliNira\"")) &&
          pipeWireProps.contains(QStringLiteral("application.id=\"dalinira\"")) &&
          pipeWireProps.contains(QStringLiteral("application.icon-name=\"dalinira\"")) &&
          !pipeWireProps.contains(QStringLiteral("firefox"), Qt::CaseInsensitive));
    QProcessEnvironment spoofed = system;
    spoofed.insert(QStringLiteral("PULSE_PROP_OVERRIDE"), QStringLiteral("application.icon_name=firefox"));
    spoofed.insert(QStringLiteral("PIPEWIRE_PROPS"), QStringLiteral("{ application.icon-name=\"firefox\" }"));
    const auto clean = GeckoHostProcess::environmentFor(spoofed, config, QStringLiteral("/run/s1/home"), &error);
    CHECK(clean.value(QStringLiteral("PULSE_PROP_OVERRIDE")) == pulseOverride &&
          clean.value(QStringLiteral("PIPEWIRE_PROPS")) == pipeWireProps);
  }

  // Test extension (tests only): never inherited from the system environment,
  // passed only with testInput, only as an absolute canonical regular .xpi file.
  {
    CHECK(!x11.contains(QStringLiteral("DNG_TEST_EXTENSION_XPI")) && !x11.contains(QStringLiteral("DNG_TEST_INPUT")));
    QProcessEnvironment inherited = system;
    inherited.insert(QStringLiteral("DNG_TEST_EXTENSION_XPI"), QStringLiteral("/tmp/x.xpi"));
    inherited.insert(QStringLiteral("DNG_TEST_INPUT"), QStringLiteral("1"));
    const auto noLeak = GeckoHostProcess::environmentFor(inherited, config, QStringLiteral("/run/s1/home"), &error);
    CHECK(!noLeak.isEmpty() && !noLeak.contains(QStringLiteral("DNG_TEST_EXTENSION_XPI")) &&
          !noLeak.contains(QStringLiteral("DNG_TEST_INPUT")));
    QTemporaryDir dir;
    const QString canonical = QFileInfo(dir.path()).canonicalFilePath();
    const QString xpi = canonical + QStringLiteral("/ublock_origin.xpi");
    QFile file(xpi);
    CHECK(file.open(QIODevice::WriteOnly) && file.write("PK\x03\x04", 4) == 4);
    file.close();
    GeckoHostProcess::Config extension = config;
    const auto launch = [&](const QString &path, bool testInput) {
      extension.testInput = testInput;
      extension.testExtensionXpi = path;
      error.clear();
      return GeckoHostProcess::environmentFor(system, extension, QStringLiteral("/run/s1/home"), &error);
    };
    const auto accepted = launch(xpi, true);
    CHECK(accepted.value(QStringLiteral("DNG_TEST_EXTENSION_XPI")) == xpi &&
          accepted.value(QStringLiteral("DNG_TEST_INPUT")) == QStringLiteral("1"));
    CHECK(launch(xpi, false).isEmpty() && error.contains(QStringLiteral("test extension")));  // only with testInput
    QFile::link(xpi, canonical + QStringLiteral("/link.xpi"));
    {
      QFile empty(canonical + QStringLiteral("/empty.xpi"));
      CHECK(empty.open(QIODevice::WriteOnly));
    }
    QFile::copy(xpi, canonical + QStringLiteral("/archive.zip"));
    QDir(canonical).mkdir(QStringLiteral("dir.xpi"));
    for (const QString &bad : {QStringLiteral("ublock_origin.xpi"), canonical + QStringLiteral("/missing.xpi"),
                               canonical + QStringLiteral("/link.xpi"), canonical + QStringLiteral("/empty.xpi"),
                               canonical + QStringLiteral("/archive.zip"), canonical + QStringLiteral("/dir.xpi"),
                               canonical + QStringLiteral("/../") + QFileInfo(canonical).fileName() +
                                   QStringLiteral("/ublock_origin.xpi")})
      CHECK(launch(bad, true).isEmpty() && error.contains(QStringLiteral("test extension")));
  }

  // GPU selection passes only with values that choose an installed driver.
  CHECK(!x11.contains(QStringLiteral("__EGL_VENDOR_LIBRARY_FILENAMES")));
  const auto gpu = [&](const char *name, const char *value) {
    QProcessEnvironment with = system;
    with.insert(QString::fromLatin1(name), QString::fromLatin1(value));
    return GeckoHostProcess::environmentFor(with, config, QStringLiteral("/run/s1/home"), &error)
               .value(QString::fromLatin1(name), QStringLiteral("<dropped>")) == QString::fromLatin1(value);
  };
  CHECK(gpu("__GLX_VENDOR_LIBRARY_NAME", "mesa") && gpu("__GLX_VENDOR_LIBRARY_NAME", "nvidia"));
  CHECK(!gpu("__GLX_VENDOR_LIBRARY_NAME", "../../tmp/evil") && !gpu("__GLX_VENDOR_LIBRARY_NAME", ""));
  CHECK(!gpu("__GLX_VENDOR_LIBRARY_NAME", "mesa\n") && !gpu("DRI_PRIME", "1\n") && !gpu("CUDA_VISIBLE_DEVICES", "0\n"));
  CHECK(!gpu("__GLX_VENDOR_LIBRARY_NAME", "mesa nvidia") && !gpu("__GLX_VENDOR_LIBRARY_NAME", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
  CHECK(gpu("DRI_PRIME", "1") && gpu("DRI_PRIME", "pci-0000_01_00_0") && !gpu("DRI_PRIME", "1; rm"));
  CHECK(gpu("__NV_PRIME_RENDER_OFFLOAD", "1") && !gpu("__NV_PRIME_RENDER_OFFLOAD", "yes"));
  CHECK(gpu("__VK_LAYER_NV_optimus", "NVIDIA_only") && !gpu("__VK_LAYER_NV_optimus", "/tmp/layer"));
  CHECK(gpu("CUDA_VISIBLE_DEVICES", "") && gpu("CUDA_VISIBLE_DEVICES", "0,1") && !gpu("CUDA_VISIBLE_DEVICES", "GPU-x"));
  for (const char *file : {"/tmp/evil.json", "egl_vendor.d/50_mesa.json", "/usr/share/glvnd/egl_vendor.d/../../../tmp/x.json",
                           "/usr/share/glvnd/egl_vendor.d/missing.json", "/usr/share/glvnd/egl_vendor.d/50_mesa.so"})
    CHECK(!gpu("__EGL_VENDOR_LIBRARY_FILENAMES", file));
  CHECK(!gpu("__EGL_VENDOR_LIBRARY_FILENAMES", "") && !gpu("__EGL_VENDOR_LIBRARY_FILENAMES", ":"));
  if (QFileInfo(QStringLiteral("/usr/share/glvnd/egl_vendor.d/50_mesa.json")).ownerId() == 0) {
    CHECK(gpu("__EGL_VENDOR_LIBRARY_FILENAMES", "/usr/share/glvnd/egl_vendor.d/50_mesa.json"));
    // Every entry must pass, and at most four.
    CHECK(!gpu("__EGL_VENDOR_LIBRARY_FILENAMES", "/usr/share/glvnd/egl_vendor.d/50_mesa.json:/tmp/evil.json"));
    CHECK(!gpu("__EGL_VENDOR_LIBRARY_FILENAMES", "/usr/share/glvnd/egl_vendor.d/50_mesa.json\n"));
    CHECK(!gpu("__EGL_VENDOR_LIBRARY_FILENAMES",
               "/usr/share/glvnd/egl_vendor.d/50_mesa.json:/usr/share/glvnd/egl_vendor.d/50_mesa.json:"
               "/usr/share/glvnd/egl_vendor.d/50_mesa.json:/usr/share/glvnd/egl_vendor.d/50_mesa.json:"
               "/usr/share/glvnd/egl_vendor.d/50_mesa.json"));
  }
  // A manifest that is a symbolic link (here to a system one) never passes.
  {
    QTemporaryDir dir;
    const QString link = dir.path() + QStringLiteral("/50_mesa.json");
    QFile::link(QStringLiteral("/usr/share/glvnd/egl_vendor.d/50_mesa.json"), link);
    CHECK(!gpu("__EGL_VENDOR_LIBRARY_FILENAMES", link.toUtf8().constData()));
  }
  for (const char *file : {"/tmp/icd.json", "/usr/share/vulkan/icd.d/../../../tmp/icd.json"})
    CHECK(!gpu("VK_DRIVER_FILES", file) && !gpu("VK_ICD_FILENAMES", file));
  if (QFileInfo(QStringLiteral("/usr/share/vulkan/icd.d/intel_icd.json")).ownerId() == 0)
    CHECK(gpu("VK_DRIVER_FILES", "/usr/share/vulkan/icd.d/intel_icd.json"));
  for (const char *dropped : {"LIBVA_DRIVERS_PATH", "__EGL_VENDOR_LIBRARY_DIRS", "VK_ADD_DRIVER_FILES", "LIBGL_DRIVERS_PATH"})
    CHECK(!gpu(dropped, "/usr/lib/dri"));

  config.display = GeckoHostProcess::Display::Headless;
  const QProcessEnvironment headless = GeckoHostProcess::environmentFor(system, config, QStringLiteral("/run/s1/home"), &error);
  CHECK(!headless.contains(QStringLiteral("DISPLAY")) && !headless.contains(QStringLiteral("XAUTHORITY")));
  CHECK(!headless.contains(QStringLiteral("WAYLAND_DISPLAY")) && !headless.contains(QStringLiteral("GDK_BACKEND")));
  CHECK(headless.value(QStringLiteral("MOZ_HEADLESS")) == QStringLiteral("1"));
  CHECK(headless.value(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER")) == QStringLiteral("1"));

  config.display = GeckoHostProcess::Display::SoftwareX11;
  system.insert(QStringLiteral("MOZ_HEADLESS"), QStringLiteral("1"));
  system.insert(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER"), QStringLiteral("0"));
  const auto softwareX11 = GeckoHostProcess::environmentFor(system, config, QStringLiteral("/run/s1/home"), &error);
  CHECK(softwareX11.value(QStringLiteral("DISPLAY")) == QStringLiteral(":9"));
  CHECK(softwareX11.value(QStringLiteral("GDK_BACKEND")) == QStringLiteral("x11"));
  CHECK(softwareX11.value(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER")) == QStringLiteral("1"));
  CHECK(!softwareX11.contains(QStringLiteral("MOZ_HEADLESS")));
  CHECK(!softwareX11.contains(QStringLiteral("WAYLAND_DISPLAY")));
  config.display = GeckoHostProcess::Display::X11;
  const auto ordinaryX11 = GeckoHostProcess::environmentFor(system, config, QStringLiteral("/run/s1/home"), &error);
  CHECK(!ordinaryX11.contains(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER")));
  system.remove(QStringLiteral("DISPLAY"));
  config.display = GeckoHostProcess::Display::SoftwareX11;
  CHECK(GeckoHostProcess::environmentFor(system, config, QStringLiteral("/run/s1/home"), &error).isEmpty());
  config.display = GeckoHostProcess::Display::X11;
  error.clear();
  CHECK(GeckoHostProcess::environmentFor(system, config, QStringLiteral("/run/s1/home"), &error).isEmpty() &&
        error.contains(QStringLiteral("X11 display")));
  CHECK(GeckoHostProcess::argumentsFor(config, QStringLiteral("/run/s1/profile")) ==
        QStringList({QStringLiteral("-app"), QStringLiteral("/app/application.ini"), QStringLiteral("--new-instance"),
                     QStringLiteral("-profile"), QStringLiteral("/run/s1/profile")}));
  {
    QTemporaryDir wlDir;
    CHECK(wlDir.isValid());
    const QString canonicalDir = QFileInfo(wlDir.path()).canonicalFilePath();
    CHECK(::chmod(QFile::encodeName(canonicalDir).constData(), 0700) == 0);
    const QString wlSocket = canonicalDir + QStringLiteral("/w");
    QLocalServer server;
    CHECK(server.listen(wlSocket));
    GeckoHostProcess::Config wlConfig = config;
    wlConfig.privateWaylandDisplay = wlSocket;
    wlConfig.display = GeckoHostProcess::Display::SoftwareWaylandPrototype;
    QProcessEnvironment wlSystem = system;
    wlSystem.insert(QStringLiteral("DISPLAY"), QStringLiteral(":9"));
    wlSystem.insert(QStringLiteral("__NV_PRIME_RENDER_OFFLOAD"), QStringLiteral("1"));
    wlSystem.insert(QStringLiteral("DRI_PRIME"), QStringLiteral("1"));
    const auto swWayland = GeckoHostProcess::environmentFor(wlSystem, wlConfig, QStringLiteral("/run/s1/home"), &error);
    CHECK(!swWayland.isEmpty());
    CHECK(swWayland.value(QStringLiteral("WAYLAND_DISPLAY")) == wlSocket);
    CHECK(swWayland.value(QStringLiteral("GDK_BACKEND")) == QStringLiteral("wayland"));
    CHECK(swWayland.value(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER")) == QStringLiteral("1"));
    CHECK(!swWayland.contains(QStringLiteral("DISPLAY")) && !swWayland.contains(QStringLiteral("__NV_PRIME_RENDER_OFFLOAD")));
    if (QFileInfo(QStringLiteral("/usr/share/glvnd/egl_vendor.d/50_mesa.json")).ownerId() == 0) {
      wlConfig.display = GeckoHostProcess::Display::IntelGpuWaylandPrototype;
      const auto gpuWayland = GeckoHostProcess::environmentFor(wlSystem, wlConfig, QStringLiteral("/run/s1/home"), &error);
      CHECK(!gpuWayland.isEmpty());
      CHECK(gpuWayland.value(QStringLiteral("WAYLAND_DISPLAY")) == wlSocket);
      CHECK(gpuWayland.value(QStringLiteral("GDK_BACKEND")) == QStringLiteral("wayland"));
      CHECK(gpuWayland.value(QStringLiteral("EGL_PLATFORM")) == QStringLiteral("wayland"));
      CHECK(gpuWayland.value(QStringLiteral("MOZ_ENABLE_WAYLAND")) == QStringLiteral("1"));
      CHECK(gpuWayland.value(QStringLiteral("MOZ_WEBRENDER")) == QStringLiteral("1"));
      CHECK(gpuWayland.value(QStringLiteral("__EGL_VENDOR_LIBRARY_FILENAMES")) ==
            QStringLiteral("/usr/share/glvnd/egl_vendor.d/50_mesa.json"));
      CHECK(!gpuWayland.contains(QStringLiteral("MOZ_AVOID_OPENGL_ALTOGETHER")));
      CHECK(!gpuWayland.contains(QStringLiteral("DISPLAY")) && !gpuWayland.contains(QStringLiteral("DRI_PRIME")) &&
            !gpuWayland.contains(QStringLiteral("__NV_PRIME_RENDER_OFFLOAD")));
    }
    server.close();
  }
  std::cout << "PASS launch environment" << std::endl;
}

// A client of a GeckoIpcServer in this process (its pid is the peer pid).
struct IpcClient {
  QLocalSocket socket;
  QByteArray buffer;
  explicit IpcClient(const QString &path) {
    socket.connectToServer(path);
    CHECK(socket.waitForConnected(2000));
  }
  void raw(const QByteArray &bytes) {
    socket.write(bytes);
    socket.flush();
  }
  void send(const QJsonObject &message) {
    const QByteArray payload = QJsonDocument(message).toJson(QJsonDocument::Compact);
    QByteArray frame(4, Qt::Uninitialized);
    qToBigEndian<quint32>(static_cast<quint32>(payload.size()), frame.data());
    raw(frame + payload);
  }
  QJsonObject next() {
    QJsonObject message;
    CHECK(waitUntil([&] {
      buffer += socket.readAll();
      if (buffer.size() < 4) return false;
      const quint32 length = qFromBigEndian<quint32>(buffer.constData());
      if (buffer.size() < 4 + qsizetype(length)) return false;
      message = QJsonDocument::fromJson(buffer.mid(4, length)).object();
      buffer.remove(0, 4 + length);
      return true;
    }, 3000));
    return message;
  }
};

struct IpcFixture {
  GeckoIpcServer server;
  QString closedReason;
  QString rejectedReason;
  QString token;
  explicit IpcFixture(const QString &dir) {
    QString error;
    CHECK(server.listen(dir, &error));
    server.setExpectedPeerPid(QCoreApplication::applicationPid());
    QObject::connect(&server, &GeckoIpcServer::sessionClosed, [this](const QString &why) { closedReason = why; });
    QObject::connect(&server, &GeckoIpcServer::connectionRejected, [this](const QString &why) { rejectedReason = why; });
    QFile file(server.tokenFilePath());
    CHECK(file.open(QIODevice::ReadOnly));
    token = QString::fromLatin1(file.readAll().trimmed());
  }
  QJsonObject hello(const QJsonArray &protocols = {1, 2, 3}) const {
    return {{"type", "hello"}, {"protocol", 1}, {"supportedProtocols", protocols},
            {"sessionId", QStringLiteral("0123456789abcdef0123456789abcdef")}, {"token", token},
            {"pid", QCoreApplication::applicationPid()}};
  }
  bool closed(const char *fragment) {
    return waitUntil([&] { return closedReason.contains(QString::fromLatin1(fragment)); }, 3000);
  }
};

mode_t modeOf(const QString &path) {
  struct stat st {};
  return ::lstat(QFile::encodeName(path).constData(), &st) == 0 ? st.st_mode & 07777 : 0;
}

void checkTranslationNegotiation(const QString &base) {
  for (int features = 0; features < 4; ++features) {
    IpcFixture f(base + QStringLiteral("/features%1").arg(features));
    IpcClient client(f.server.socketPath());
    auto hello = f.hello();
    QJsonArray offered;
    if (features & 1) offered.append(QStringLiteral("page-operations-v1"));
    if (features & 2) offered.append(QStringLiteral("translation-runtime-v1"));
    hello.insert(QStringLiteral("features"), offered);
    client.send(hello);
    const auto welcome = client.next();
    CHECK(f.server.supportsTranslationOperations() == (features == 3));
    CHECK(welcome.value(QStringLiteral("features")).toArray().contains(QStringLiteral("translation-runtime-v1")) == (features == 3));
    client.socket.disconnectFromServer();
    CHECK(waitUntil([&] { return !f.server.isAuthenticated(); }));
    CHECK(!f.server.supportsTranslationOperations());
  }
  std::cout << "PASS translation feature dependencies and disconnect revocation" << std::endl;
}

void checkWebAppNavigationProtocol(const QString &base) {
  // The optional activation marker is negotiated, boolean and top-level only.
  for (int mode = 0; mode < 4; ++mode) {
    IpcFixture f(base + QStringLiteral("/app-nav%1").arg(mode));
    f.server.setNetworkFilterEnabled(true);
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    QJsonArray features{"network-filter-v1"};
    if (mode != 1) features.append(QStringLiteral("web-app-navigation-v1"));
    hello.insert("features", features);
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(welcome.value("features").toArray().contains(QStringLiteral("web-app-navigation-v1")) == (mode != 1));
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &) { ++received; });
    client.send({{"type", "network-request"}, {"sessionId", welcome.value("sessionId")}, {"sequence", 1},
      {"tabId", QStringLiteral("tab-") + QString(32, QLatin1Char('b'))}, {"networkId", QString(32, QLatin1Char('a'))},
      {"url", "https://external.example/"}, {"firstPartyUrl", "https://external.example/"},
      {"destination", mode == 2 ? "iframe" : "document"}, {"method", "GET"},
      {"userNavigation", mode == 3 ? QJsonValue("true") : QJsonValue(true)}});
    if (mode == 0) CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
    else CHECK(f.closed("invalid network-request event") && received == 0);
  }
  std::cout << "PASS negotiated web app navigation activation and message validation" << std::endl;
}

void checkIpcServer(const QString &base) {
  int n = 0;
  const auto dir = [&] { return base + QStringLiteral("/i%1").arg(++n); };
  checkTranslationNegotiation(makePrivateDirectory(base + QStringLiteral("/translation")));
  {
    const QString path = dir();
    IpcFixture f(path);
    CHECK(modeOf(path) == 0700 && modeOf(f.server.tokenFilePath()) == 0600 && QFile::exists(f.server.socketPath()));
    QString error;
    GeckoIpcServer again;
    CHECK(!again.listen(path, &error));  // never reuses an existing directory
    CHECK(!f.server.send({{"type", "load_url"}}));  // nothing before authentication
    IpcClient client(f.server.socketPath());
    client.send(f.hello());
    const QJsonObject welcome = client.next();
    CHECK(welcome.value("type") == "welcome" && welcome.value("protocol") == 3 &&
          welcome.value("sessionId") == "0123456789abcdef0123456789abcdef" &&
          welcome.value("windowTag").toString() == f.server.windowTag() && f.server.isAuthenticated());
    // One session only.
    IpcClient second(f.server.socketPath());
    CHECK(waitUntil([&] { return f.rejectedReason.contains(QStringLiteral("session already exists")); }));
    // Commands carry the session id and increasing sequence numbers.
    CHECK(f.server.send({{"type", "list_tabs"}}) && f.server.send({{"type", "list_tabs"}}));
    const QJsonObject first = client.next(), next = client.next();
    CHECK(first.value("sessionId") == welcome.value("sessionId") && first.value("commandSequence") == 1 &&
          next.value("commandSequence") == 2);
    // An unknown event in sequence is ignored; an event out of sequence ends the session.
    QStringList received;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived,
                     [&](const QJsonObject &m) { received.append(m.value("type").toString()); });
    client.send({{"type", "something-new"}, {"sessionId", welcome.value("sessionId")}, {"sequence", 1}});
    client.send({{"type", "focus"}, {"reason", "x"}, {"active", true}, {"sessionId", welcome.value("sessionId")}, {"sequence", 2}});
    CHECK(waitUntil([&] { return received == QStringList{QStringLiteral("focus")}; }));
    client.send({{"type", "focus"}, {"reason", "x"}, {"active", true}, {"sessionId", welcome.value("sessionId")}, {"sequence", 2}});
    CHECK(f.closed("stale or reordered"));
    f.server.shutdown();
    CHECK(!QFileInfo::exists(f.server.socketPath()) && !QFileInfo::exists(path));
  }
  const auto authenticated = [&](IpcFixture &f, IpcClient &client) {
    client.send(f.hello());
    return client.next().value("sessionId").toString();
  };
  const auto expectEnd = [&](const char *what, const std::function<void(IpcFixture &, IpcClient &, const QString &)> &act,
                             const char *reason) {
    IpcFixture f(dir());
    IpcClient client(f.server.socketPath());
    act(f, client, authenticated(f, client));
    if (!f.closed(reason)) std::cout << what << ": '" << f.closedReason.toStdString() << "'" << std::endl;
    CHECK(f.closedReason.contains(QString::fromLatin1(reason)));
  };
  expectEnd("oversized", [](IpcFixture &, IpcClient &c, const QString &) { c.raw(QByteArray::fromHex("00010001") + "x"); },
            "invalid frame length");
  expectEnd("utf8", [](IpcFixture &, IpcClient &c, const QString &) { c.raw(QByteArray::fromHex("00000002c328")); },
            "invalid UTF-8");
  expectEnd("not json", [](IpcFixture &, IpcClient &c, const QString &) { c.raw(QByteArray::fromHex("000000025b5d")); },
            "malformed frame");
  expectEnd("other session", [](IpcFixture &, IpcClient &c, const QString &) {
    c.send({{"type", "focus"}, {"reason", "x"}, {"active", true}, {"sessionId", "ffffffffffffffffffffffffffffffff"}, {"sequence", 1}});
  }, "stale or reordered");
  expectEnd("bad tab id", [](IpcFixture &, IpcClient &c, const QString &session) {
    c.send({{"type", "tab-closed"}, {"tabId", "tab-../../x"}, {"sessionId", session}, {"sequence", 1}});
  }, "invalid tab-closed event");
  expectEnd("bad window tag", [](IpcFixture &, IpcClient &c, const QString &session) {
    c.send({{"type", "window-tagged"}, {"tag", "0000"}, {"sessionId", session}, {"sequence", 1}});
  }, "invalid window-tagged event");

  const auto expectRefused = [&](const char *what, const std::function<void(IpcFixture &, IpcClient &)> &act, const char *reason) {
    IpcFixture f(dir());
    IpcClient client(f.server.socketPath());
    act(f, client);
    if (!f.closed(reason)) std::cout << what << ": '" << f.closedReason.toStdString() << "'" << std::endl;
    CHECK(f.closedReason.contains(QString::fromLatin1(reason)) && !f.server.isAuthenticated());
  };
  expectRefused("wrong token", [](IpcFixture &f, IpcClient &c) {
    QJsonObject hello = f.hello();
    hello.insert("token", QString(64, QLatin1Char('0')));
    c.send(hello);
  }, "authentication failed");
  expectRefused("wrong pid", [](IpcFixture &f, IpcClient &c) {
    QJsonObject hello = f.hello();
    hello.insert("pid", 1);
    c.send(hello);
  }, "authentication failed");
  expectRefused("old protocol", [](IpcFixture &f, IpcClient &c) { c.send(f.hello({1, 2})); }, "does not support protocol 3");
  expectRefused("no hello", [](IpcFixture &f, IpcClient &) { f.server.setHelloTimeout(1); }, "no hello in time");
  {
    IpcFixture f(dir());
    f.server.setExpectedPeerPid(1);  // another process
    IpcClient client(f.server.socketPath());
    CHECK(waitUntil([&] { return f.rejectedReason.contains(QStringLiteral("is not the launched host")); }));
  }
  {
    QString error;
    GeckoIpcServer server;
    CHECK(!server.listen(base + QLatin1Char('/') + QString(120, QLatin1Char('x')), &error) &&
          error.contains(QStringLiteral("too long")));
  }
  std::cout << "PASS ipc transport" << std::endl;
}

// M3-B6: the core-feature events are accepted only after negotiation and
// only in their exact, bounded shapes; anything else ends the session.
void checkCoreProtocol(const QString &base) {
  QByteArray png;
  {
    QImage image(16, 16, QImage::Format_ARGB32);
    image.fill(Qt::red);
    QBuffer buffer(&png);
    CHECK(buffer.open(QIODevice::WriteOnly) && image.save(&buffer, "PNG"));
  }
  const auto valid = [](const char *type, const QJsonObject &message) {
    return GeckoIpcServer::isValidCoreEvent(QString::fromLatin1(type), message);
  };
  const auto with = [](QJsonObject message, const char *key, const QJsonValue &value) {
    message.insert(QString::fromLatin1(key), value);
    return message;
  };
  const auto without = [](QJsonObject message, const char *key) {
    message.remove(QString::fromLatin1(key));
    return message;
  };

  const QJsonObject favicon{{"documentId", "42"}, {"png", QString::fromLatin1(png.toBase64())}};
  CHECK(valid("favicon", favicon));
  CHECK(!valid("favicon", with(favicon, "unrecognized", true)));
  CHECK(!valid("favicon", with(favicon, "png", QString::fromLatin1(QByteArray("GIF89a-not-png").toBase64()))));
  CHECK(!valid("favicon", with(favicon, "png", QStringLiteral("!!!not base64"))));
  CHECK(!valid("favicon", with(favicon, "png", QString::fromLatin1((png + QByteArray(17000, 'x')).toBase64()))));
  CHECK(!valid("favicon", without(favicon, "documentId")) && !valid("favicon", with(favicon, "documentId", QString(65, '1'))));

  const QJsonObject found{{"documentId", "42"}, {"findSequence", 3}, {"current", 2}, {"total", 5}, {"found", true}};
  CHECK(valid("find-result", found) && valid("find-result", with(with(found, "current", 0), "total", 0)));
  CHECK(!valid("find-result", with(found, "current", 6)) && !valid("find-result", with(found, "total", -1)));
  CHECK(!valid("find-result", with(found, "findSequence", 0)) && !valid("find-result", with(found, "current", 1.5)));
  CHECK(!valid("find-result", without(found, "found")) && !valid("find-result", with(found, "total", 1000001)));

  const QJsonObject cookie{{"name", "sid"}, {"value", "v"}, {"domain", ".example.com"}, {"path", "/"},
                           {"secure", true}, {"httpOnly", true}};
  const QJsonObject download{{"documentId", "42"}, {"url", "https://example.com/files/a.zip"},
                             {"referrer", "https://example.com/page"}, {"suggestedName", "a.zip"},
                             {"mimeType", "application/zip"}, {"totalBytes", 1024}, {"userAgent", "Gecko"},
                             {"cookies", QJsonArray{cookie}}};
  CHECK(valid("download-request", download) && valid("download-request", with(download, "totalBytes", -1)));
  CHECK(valid("download-request", with(with(download, "referrer", ""), "suggestedName", "")));
  for (const char *url : {"file:///etc/passwd", "javascript:alert(1)", "data:text/plain,x", "blob:https://example.com/1",
                          "about:blank", "ftp://example.com/a"})
    CHECK(!valid("download-request", with(download, "url", QString::fromLatin1(url))));
  // A page chooses these: the event is kept (the session survives) and
  // GeckoBackend::downloadContext(), which starts with this check, refuses them.
  for (const char *url : {"https://", "https://user:secret@example.com/a", "https://odd!host.example/a.zip"}) {
    CHECK(valid("download-request", with(download, "url", QString::fromLatin1(url))));
    CHECK(!isGeckoPageWebUrl(QString::fromLatin1(url)));
  }
  CHECK(!valid("download-request", with(download, "referrer", "file:///home")));
  CHECK(!valid("download-request", with(download, "suggestedName", QString(256, 'a'))));
  CHECK(!valid("download-request", with(download, "totalBytes", -2)) && !valid("download-request", without(download, "cookies")));
  CHECK(!valid("download-request", with(download, "cookies", QJsonArray{with(cookie, "extra", 1)})));
  CHECK(!valid("download-request", with(download, "cookies", QJsonArray{with(cookie, "name", "")})));
  CHECK(!valid("download-request", with(download, "cookies", QJsonArray{with(cookie, "secure", "yes")})));
  QJsonArray many;
  for (int i = 0; i < 65; ++i) many.append(cookie);
  CHECK(!valid("download-request", with(download, "cookies", many)));
  CHECK(valid("download-blocked", {{"reason", "unsupported-scheme"}}) && !valid("download-blocked", {{"reason", "x"}}));

  const QString id(32, QLatin1Char('a'));
  const QJsonObject permission{{"documentId", "42"}, {"permissionId", id}, {"kind", "geolocation"},
                               {"origin", "https://maps.example.com"}};
  CHECK(valid("permission-request", permission) && valid("permission-request", with(permission, "kind", "notifications")));
  CHECK(valid("permission-request", with(permission, "origin", "http://127.0.0.1:8080")));
  for (const char *kind : {"camera", "microphone", "screen", "midi", "persistent-storage", ""})
    CHECK(!valid("permission-request", with(permission, "kind", QString::fromLatin1(kind))));
  for (const char *origin : {"https://example.com/path", "https://example.com/?q", "https://u:p@example.com",
                             "file:///", "chrome://browser", "about:blank", "https://"})
    CHECK(!valid("permission-request", with(permission, "origin", QString::fromLatin1(origin))));
  CHECK(!valid("permission-request", with(permission, "permissionId", "../" + id.left(29))));
  // A host Qt cannot parse: kept (the session denies it), never fatal.
  CHECK(valid("permission-request", with(permission, "origin", "https://odd!host.example")) &&
        !isGeckoPageWebUrl(QStringLiteral("https://odd!host.example")));
  CHECK(valid("permission-cancelled", {{"permissionId", id}}) && !valid("permission-cancelled", {{"permissionId", "x"}}));
  CHECK(!valid("something-else", favicon) && !GeckoIpcServer::isCoreEvent(QStringLiteral("state")));

  // Negotiated in hello/welcome: without it a core event ends the session.
  for (const bool negotiated : {false, true}) {
    IpcFixture f(base + (negotiated ? QStringLiteral("/core-on") : QStringLiteral("/core-off")));
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    if (negotiated) hello.insert("features", QJsonArray{"internal-document-v1", "core-features-v1", "future-feature"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(welcome.value("features").toArray().contains(QStringLiteral("core-features-v1")) == negotiated);
    CHECK(!welcome.value("features").toArray().contains(QStringLiteral("future-feature")));
    CHECK(f.server.supportsCoreFeatures() == negotiated);
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &m) {
      if (m.value("type") == QLatin1String("favicon")) ++received;
    });
    QJsonObject event = favicon;
    event.insert("type", "favicon");
    event.insert("tabId", QStringLiteral("tab-") + QString(32, QLatin1Char('b')));
    event.insert("sessionId", welcome.value("sessionId"));
    event.insert("sequence", 1);
    client.send(event);
    if (!negotiated) {
      CHECK(f.closed("invalid favicon event") && received == 0);
      continue;
    }
    CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
    QJsonObject bad = with(with(permission, "kind", "camera"), "type", "permission-request");
    bad.insert("tabId", event.value("tabId"));
    bad.insert("sessionId", welcome.value("sessionId"));
    bad.insert("sequence", 2);
    client.send(bad);
    CHECK(f.closed("invalid permission-request event"));
  }
  // M3-B7: a distinct negotiated capability, not implied by core features.
  for (int fault = -1; fault < 7; ++fault) {
    IpcFixture f(base + QStringLiteral("/net%1").arg(fault));
    f.server.setNetworkFilterEnabled(fault != 6);
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    if (fault != 0) hello.insert("features", QJsonArray{"network-filter-v1"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(f.server.supportsNetworkFilter() == (fault != 0 && fault != 6));
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &) { ++received; });
    QJsonObject message{{"type", "network-request"}, {"sessionId", welcome.value("sessionId")}, {"sequence", 1},
      {"tabId", QStringLiteral("tab-") + QString(32, QLatin1Char('b'))}, {"networkId", QString(32, QLatin1Char('a'))},
      {"url", "https://ads.example/a.js"}, {"firstPartyUrl", "https://news.example/"},
      {"destination", "script"}, {"method", "GET"}};
    if (fault == 1) message.insert("url", "file:///etc/passwd");
    if (fault == 2) message.insert("networkId", "../wrong");
    if (fault == 3) message.insert("method", "GET\r\nInjected");
    if (fault == 4) message.insert("documentId", "claimed");
    if (fault == 5) message.insert("url", QString(8193, QLatin1Char('a')));
    client.send(message);
    if (fault == -1) {
      CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
      message.insert("method", "custom-method42");
      message.insert("sequence", 2);
      client.send(message);
      CHECK(waitUntil([&] { return received == 2; }) && f.closedReason.isEmpty());
    } else CHECK(f.closed("invalid network-request event") && received == 0);
  }
  // Phase C: a request no tab owns (a service or shared worker's), its own
  // negotiated capability. Its first party must be a bare web origin (the
  // worker's), it carries no tab and no document, and it is never a document.
  for (int fault = -1; fault < 9; ++fault) {
    IpcFixture f(base + QStringLiteral("/worker%1").arg(fault));
    f.server.setNetworkFilterEnabled(true);
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    hello.insert("features", fault == 0 ? QJsonArray{"network-filter-v1"} : QJsonArray{"network-filter-v1", "network-worker-v1"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(f.server.supportsWorkerNetwork() == (fault != 0));
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &) { ++received; });
    QJsonObject message{{"type", "worker-network-request"}, {"sessionId", welcome.value("sessionId")}, {"sequence", 1},
      {"networkId", QString(32, QLatin1Char('a'))}, {"url", "https://ads.example/a.js"},
      {"firstPartyUrl", "https://news.example/"}, {"destination", "empty"}, {"method", "GET"}};
    if (fault == 1) message.insert("firstPartyUrl", "https://news.example/page");   // not an origin
    if (fault == 2) message.insert("firstPartyUrl", "https://news.example/?q=1");   // not an origin
    if (fault == 3) message.insert("tabId", QStringLiteral("tab-") + QString(32, QLatin1Char('b')));  // claims a tab
    if (fault == 4) message.insert("destination", "document");                        // never a document
    if (fault == 5) message.insert("url", "file:///etc/passwd");
    if (fault == 6) message.insert("firstPartyUrl", "moz-extension://abc/");
    if (fault == 7) message.insert("method", "GET\r\nInjected");
    if (fault == 8) message.insert("firstPartyUrl", "https://user@news.example/");
    client.send(message);
    if (fault == -1) CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
    else CHECK(f.closed("invalid worker-network-request event") && received == 0);
  }
  // Page-chosen URL syntax Qt rejects strictly ('|' '^' '[' or '!' in a host,
  // a bad escape) is never a protocol violation: one such request used to end
  // the session and close every Gecko tab. GeckoSession judges it instead.
  CHECK(isGeckoPageWebUrl(QStringLiteral("https://shop.example/c?e=[1]|2^3")) &&
        !isGeckoPageWebUrl(QStringLiteral("https://odd!host.example/x.gif")) &&
        !isGeckoWebUrlShape(QStringLiteral("file:///etc/passwd")) && !isGeckoWebUrlShape(QStringLiteral("https://a.example/\x01")) &&
        !isGeckoWebUrlShape(QStringLiteral("https://a.example/") + QChar(1)));
  int pageCase = 0;
  for (const char *page : {"https://shop.example/c?e=[1]|2^3#f|x", "https://odd!host.example/x.gif", "https://x.example/%zz{`}"}) {
    IpcFixture f(base + QStringLiteral("/netpage%1").arg(pageCase++));
    f.server.setNetworkFilterEnabled(true);
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    hello.insert("features", QJsonArray{"network-filter-v1"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &) { ++received; });
    const QString tab = QStringLiteral("tab-") + QString(32, QLatin1Char('b'));
    client.send(QJsonObject{{"type", "network-request"}, {"sessionId", welcome.value("sessionId")}, {"sequence", 1},
      {"tabId", tab}, {"networkId", QString(32, QLatin1Char('a'))}, {"url", page}, {"firstPartyUrl", page},
      {"destination", "image"}, {"method", "GET"}});
    CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
  }
  std::cout << "PASS network filter capability and strict native request event validation" << std::endl;
  std::cout << "PASS core-feature events: negotiated, exact shapes, http(s) only, bounded" << std::endl;
}

// M3-B8 Phase 1b: multi-window-v1. Only DaliNira issues window identities;
// every report naming a window must name one this session issued and the
// host opened, and a tab never leaves its window. Anything else, or a window
// report without the negotiated feature, ends the session.
struct WindowHost {
  IpcFixture f;
  IpcClient client;
  QJsonObject welcome;
  QString session;
  qint64 sequence = 0;
  QStringList received;
  WindowHost(const QString &dir, bool optIn, bool feature, bool tabMove = false, bool embedded = false) : f(dir), client(f.server.socketPath()) {
    f.server.setMultiWindowEnabled(optIn);
    f.server.setTabMoveEnabled(tabMove);
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived,
                     [this](const QJsonObject &m) { received.append(m.value("type").toString()); });
    QJsonObject hello = f.hello();
    QJsonArray features;
    if (feature) features.append(QStringLiteral("multi-window-v1"));
    if (tabMove) features.append(QStringLiteral("tab-move-v1"));
    if (embedded) features.append(QStringLiteral("embedded-display-v1"));
    if (!features.isEmpty()) hello.insert("features", features);
    client.send(hello);
    welcome = client.next();
    session = welcome.value("sessionId").toString();
  }
  QString primary() const { return welcome.value("windowId").toString(); }
  void send(QJsonObject message) {
    message.insert("sessionId", session);
    message.insert("sequence", ++sequence);
    client.send(message);
  }
  // Sent, then a harmless report after it: true once that one arrived.
  bool accepted(const QJsonObject &message) {
    send(message);
    QJsonObject probe{{"type", "focus"}, {"reason", "probe"}, {"active", false}};
    if (f.server.supportsMultiWindow()) probe.insert("windowId", primary());
    const int before = received.count(QStringLiteral("focus"));
    send(probe);
    return waitUntil([&] { return received.count(QStringLiteral("focus")) > before || !f.closedReason.isEmpty(); }, 3000) &&
           f.closedReason.isEmpty() && f.server.isAuthenticated();
  }
  bool ended(const QJsonObject &message) {
    const QString type = message.value("type").toString();
    send(message);
    if (!f.closed(qPrintable(QStringLiteral("invalid %1 event").arg(type))))
      std::cout << "expected the end of the session at " << type.toStdString() << ", got '" << f.closedReason.toStdString()
                << "'" << std::endl;
    return f.closedReason == QStringLiteral("invalid %1 event").arg(type) && !f.server.isAuthenticated();
  }
};

QJsonObject tabCreated(const QString &tabId, const QString &windowId) {
  QJsonObject message{{"type", "tab-created"}, {"tabId", tabId}, {"title", ""}, {"url", "about:blank"},
                      {"loading", false}, {"active", true}, {"source", "startup"}};
  if (!windowId.isEmpty()) message.insert("windowId", windowId);
  return message;
}

void checkExtensionActionProtocol(const QString &base) {
  const QString tabId = QStringLiteral("tab-") + QString(32, QLatin1Char('a'));
  const QJsonObject action{{"type", "extension-action"}, {"tabId", tabId}, {"visible", true},
                           {"enabled", true}, {"title", "uBlock Origin"}, {"badge", "123"},
                           {"foreground", QJsonArray{255, 255, 255, 255}},
                           {"background", QJsonArray{180, 0, 0, 255}}, {"icon", ""}};
  {
    WindowHost host(base + QStringLiteral("/valid"), true, true);
    QJsonObject created = tabCreated(tabId, host.primary());
    created.insert("source", "extension");
    created.insert("select", false);
    CHECK(host.accepted(created));
    CHECK(host.accepted(action));
    CHECK(host.received.contains(QStringLiteral("extension-action")));
    CHECK(host.accepted({{"type", "extension-action"}, {"tabId", tabId}, {"visible", false}}));
    CHECK(host.accepted({{"type", "extension-state"}, {"id", "uBlock0@raymondhill.net"},
                         {"active", true}, {"version", "1.76.4"}}));
    CHECK(host.received.contains(QStringLiteral("extension-state")));
    CHECK(host.accepted({{"type", "extension-state"}, {"id", "uBlock0@raymondhill.net"},
                         {"active", false}, {"version", ""}}));
  }
  {
    WindowHost host(base + QStringLiteral("/bad-state"), true, true);
    CHECK(host.ended({{"type", "extension-state"}, {"id", ""}, {"active", true}, {"version", "1.76.4"}}));
  }
  {
    WindowHost host(base + QStringLiteral("/bad-state-active"), true, true);
    CHECK(host.ended({{"type", "extension-state"}, {"id", "uBlock0@raymondhill.net"},
                      {"active", "yes"}, {"version", "1.76.4"}}));
  }
  {
    WindowHost host(base + QStringLiteral("/bad-tab"), true, true);
    QJsonObject created = tabCreated(tabId, host.primary());
    created.insert("source", "extension");
    CHECK(host.ended(created));
  }
  {
    WindowHost host(base + QStringLiteral("/bad-color"), true, true);
    CHECK(host.accepted(tabCreated(tabId, host.primary())));
    QJsonObject malformed = action;
    malformed.insert("foreground", QJsonArray{256, 255, 255, 255});
    CHECK(host.ended(malformed));
  }
}

// context-menu-v1: one exact, bounded report shape, negotiated separately.
void checkContextMenuProtocol(const QString &base) {
  const auto with = [](QJsonObject message, const char *key, const QJsonValue &value) {
    message.insert(QString::fromLatin1(key), value);
    return message;
  };
  const auto without = [](QJsonObject message, const char *key) {
    message.remove(QString::fromLatin1(key));
    return message;
  };
  const QJsonObject envelope{{"type", "context-menu"}, {"tabId", QStringLiteral("tab-") + QString(32, QLatin1Char('c'))},
                             {"sessionId", QString(32, QLatin1Char('a'))}, {"sequence", 1}};
  const auto event = [&](const QJsonObject &fields) {
    QJsonObject message = envelope;
    for (auto it = fields.begin(); it != fields.end(); ++it) message.insert(it.key(), it.value());
    return message;
  };
  const auto valid = [](const QJsonObject &message) { return GeckoIpcServer::isValidContextMenuEvent(message); };
  const QJsonObject page = event({{"documentId", "42"}, {"kind", "page"}, {"linkUrl", ""}, {"linkText", ""},
                                  {"selectionText", ""}, {"x", 12}, {"y", 34}});
  const QJsonObject link = with(with(with(page, "kind", "link"), "linkUrl", "https://example.com/a?b#c"), "linkText", "Example");
  const QJsonObject selection = with(with(page, "kind", "selection"), "selectionText", "chosen words");
  CHECK(valid(page) && valid(link) && valid(selection));
  CHECK(valid(with(link, "linkUrl", "http://127.0.0.1:8080/x")) && valid(with(link, "linkText", "")));
  CHECK(valid(with(link, "selectionText", "also selected")));  // a link wins over a selection
  CHECK(valid(with(with(page, "x", 0), "y", 65535)));
  for (const char *url : {"file:///etc/passwd", "javascript:alert(1)", "data:text/html,x", "blob:https://example.com/1",
                          "about:blank", "ftp://example.com/a", "chrome://dng/content/host.xhtml", "https://",
                          "https://user:secret@example.com/a", "https://exa mple.com/", ""})
    CHECK(!valid(with(link, "linkUrl", QString::fromLatin1(url))));
  // Page-chosen characters Qt's strict parser rejects never end the session.
  CHECK(valid(with(link, "linkUrl", "https://example.com/a|b^[c]")) && valid(with(link, "linkUrl", "https://odd!host.example/")));
  CHECK(valid(with(link, "linkUrl", QStringLiteral("https://example.com/") + QString(8192 - 20, QLatin1Char('a')))));
  CHECK(!valid(with(link, "linkUrl", QStringLiteral("https://example.com/") + QString(8192, QLatin1Char('a')))));
  CHECK(valid(with(link, "linkText", QString(1024, QLatin1Char('t')))) && !valid(with(link, "linkText", QString(1025, QLatin1Char('t')))));
  CHECK(valid(with(selection, "selectionText", QString(4096, QLatin1Char('s')))));
  CHECK(!valid(with(selection, "selectionText", QString(4097, QLatin1Char('s')))));
  // Only a link carries link fields; a selection is not blank; a page has none.
  CHECK(!valid(with(page, "linkUrl", "https://example.com/")) && !valid(with(page, "linkText", "x")));
  CHECK(!valid(with(selection, "linkUrl", "https://example.com/")) && !valid(with(selection, "selectionText", "  \n ")));
  CHECK(!valid(with(page, "selectionText", "hidden")));
  for (const char *kind : {"image", "frame", "Link", ""}) CHECK(!valid(with(page, "kind", QString::fromLatin1(kind))));
  for (const QJsonValue &bad : {QJsonValue(-1), QJsonValue(65536), QJsonValue(1.5), QJsonValue("10"), QJsonValue()})
    CHECK(!valid(with(page, "x", bad)) && !valid(with(page, "y", bad)));
  CHECK(!valid(with(page, "documentId", "")) && !valid(with(page, "documentId", QString(65, QLatin1Char('1')))));
  CHECK(!valid(with(page, "documentId", 42)) && !valid(with(page, "linkText", QJsonValue())));
  for (const char *key : {"documentId", "kind", "linkUrl", "linkText", "selectionText", "x", "y"})
    CHECK(!valid(without(page, key)));
  CHECK(!valid(with(page, "screenX", 1)) && !valid(with(page, "frame", "child")));

  // context-menu-edit-v1: a text field's edit menu, only once negotiated.
  const auto validEdit = [](const QJsonObject &message) { return GeckoIpcServer::isValidContextMenuEvent(message, true); };
  const QJsonObject flags{{"undo", true}, {"cut", false}, {"copy", false}, {"delete", false}, {"selectAll", true}};
  const QJsonObject editable = with(with(with(page, "kind", "editable"), "menuId", QString(32, QLatin1Char('f'))), "edit", flags);
  CHECK(validEdit(editable) && !valid(editable));  // never without the feature
  CHECK(validEdit(page) && validEdit(link) && validEdit(selection));
  for (const char *id : {"", "F0000000000000000000000000000000", "0123456789abcdef0123456789abcde",
                         "0123456789abcdef0123456789abcdef0"})
    CHECK(!validEdit(with(editable, "menuId", QString::fromLatin1(id))));
  CHECK(!validEdit(with(editable, "menuId", 7)) && !validEdit(without(editable, "menuId")) && !validEdit(without(editable, "edit")));
  CHECK(!validEdit(with(editable, "edit", QJsonValue(true))) && !validEdit(with(editable, "edit", QJsonArray{})));
  for (const char *key : {"undo", "cut", "copy", "delete", "selectAll"}) {
    CHECK(!validEdit(with(editable, "edit", without(flags, key))));
    CHECK(!validEdit(with(editable, "edit", with(flags, key, 1))));
  }
  CHECK(!validEdit(with(editable, "edit", with(flags, "paste", true))));  // paste is decided by the browser
  // An edit menu never carries link or selection fields; other kinds never carry edit fields.
  CHECK(!validEdit(with(editable, "linkUrl", "https://example.com/")) && !validEdit(with(editable, "linkText", "x")) &&
        !validEdit(with(editable, "selectionText", "secret")));
  CHECK(!validEdit(with(with(page, "menuId", QString(32, QLatin1Char('f'))), "edit", flags)));

  // Negotiated in hello/welcome, independently of the core features: without
  // it, or with a bad payload, a report ends the session (the host never
  // sends either).
  for (int fault = 0; fault < 4; ++fault) {
    IpcFixture f(base + QStringLiteral("/menu%1").arg(fault));
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    if (fault != 0) hello.insert("features", QJsonArray{"core-features-v1", "context-menu-v1"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(welcome.value("features").toArray().contains(QStringLiteral("context-menu-v1")) == (fault != 0));
    CHECK(f.server.supportsContextMenu() == (fault != 0));
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &m) {
      if (m.value("type") == QLatin1String("context-menu")) ++received;
    });
    QJsonObject report = fault == 2 ? with(link, "linkUrl", "javascript:alert(1)")
                       : fault == 3 ? with(page, "tabId", "tab-1") : link;
    report.insert("sessionId", welcome.value("sessionId"));
    client.send(report);
    if (fault == 1) {
      CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
    } else {
      CHECK(f.closed("invalid context-menu event") && received == 0);
    }
  }
  // context-menu-edit-v1 is accepted only together with context-menu-v1; an
  // editable report is valid only once it was negotiated.
  for (int mode = 0; mode < 3; ++mode) {
    IpcFixture f(base + QStringLiteral("/edit%1").arg(mode));
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    hello.insert("features", mode == 0 ? QJsonArray{"core-features-v1", "context-menu-v1"}
                           : mode == 1 ? QJsonArray{"core-features-v1", "context-menu-edit-v1"}
                                       : QJsonArray{"core-features-v1", "context-menu-v1", "context-menu-edit-v1"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(welcome.value("features").toArray().contains(QStringLiteral("context-menu-edit-v1")) == (mode == 2));
    CHECK(f.server.supportsContextMenuEdit() == (mode == 2));
    if (mode == 1) continue;
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &m) {
      if (m.value("type") == QLatin1String("context-menu")) ++received;
    });
    QJsonObject report = editable;
    report.insert("sessionId", welcome.value("sessionId"));
    client.send(report);
    if (mode == 2) {
      CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
    } else {
      CHECK(f.closed("invalid context-menu event") && received == 0);
    }
  }
  std::cout << "PASS context-menu-v1: report shape, bounds, link schemes and negotiation" << std::endl;
}

// fullscreen-v1: one exact report shape {fullscreen}, negotiated separately.
void checkFullscreenProtocol(const QString &base) {
  const QJsonObject report{{"type", "fullscreen"}, {"tabId", QStringLiteral("tab-") + QString(32, QLatin1Char('f'))},
                           {"sessionId", QString(32, QLatin1Char('a'))}, {"sequence", 1}, {"fullscreen", true}};
  const auto with = [](QJsonObject message, const char *key, const QJsonValue &value) {
    message.insert(QString::fromLatin1(key), value);
    return message;
  };
  const auto valid = [](const QJsonObject &message) { return GeckoIpcServer::isValidFullscreenEvent(message); };
  CHECK(valid(report) && valid(with(report, "fullscreen", false)));
  for (const QJsonValue &bad : {QJsonValue(1), QJsonValue("true"), QJsonValue(), QJsonValue(QJsonArray{})})
    CHECK(!valid(with(report, "fullscreen", bad)));
  QJsonObject missing = report;
  missing.remove("fullscreen");
  CHECK(!valid(missing) && !valid(with(report, "element", "video")) && !valid(with(report, "documentId", "1")));

  // Without the feature, with a bad payload or a bad tab id, a report ends
  // the session (the host never sends one).
  for (int fault = 0; fault < 4; ++fault) {
    IpcFixture f(base + QStringLiteral("/fullscreen%1").arg(fault));
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    if (fault != 0) hello.insert("features", QJsonArray{"core-features-v1", "fullscreen-v1"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(welcome.value("features").toArray().contains(QStringLiteral("fullscreen-v1")) == (fault != 0));
    CHECK(f.server.supportsFullscreen() == (fault != 0));
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &m) {
      if (m.value("type") == QLatin1String("fullscreen")) ++received;
    });
    QJsonObject message = fault == 2 ? with(report, "fullscreen", "yes")
                        : fault == 3 ? with(report, "tabId", "tab-1") : report;
    message.insert("sessionId", welcome.value("sessionId"));
    client.send(message);
    if (fault == 1) {
      CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
    } else {
      CHECK(f.closed("invalid fullscreen event") && received == 0);
    }
  }
  std::cout << "PASS fullscreen-v1: report shape and negotiation" << std::endl;
}

// web-app-v1: one exact, bounded report shape, negotiated separately.
void checkWebAppProtocol(const QString &base) {
  const QJsonObject app{{"type", "web-app"}, {"tabId", QStringLiteral("tab-") + QString(32, QLatin1Char('e'))},
                        {"sessionId", QString(32, QLatin1Char('a'))}, {"sequence", 1}, {"documentId", "42"},
                        {"installable", true}, {"name", "YouTube"}, {"startUrl", "https://www.youtube.com/?feature=ytca"},
                        {"scope", "https://www.youtube.com/"}, {"iconUrl", "https://www.gstatic.com/yt/192.png"},
                        {"themeColor", "#ff0000"}};
  const auto with = [](QJsonObject message, const char *key, const QJsonValue &value) {
    message.insert(QString::fromLatin1(key), value);
    return message;
  };
  const auto valid = [](const QJsonObject &message) { return GeckoIpcServer::isValidWebAppEvent(message); };
  QJsonObject none = app;
  for (const char *key : {"name", "startUrl", "scope", "iconUrl", "themeColor"}) none.insert(QString::fromLatin1(key), "");
  none.insert("installable", false);
  CHECK(valid(app) && valid(none) && valid(with(app, "scope", "")) && valid(with(app, "themeColor", "")));
  CHECK(valid(with(with(with(app, "startUrl", "http://localhost:8080/"), "scope", ""), "iconUrl", "http://127.0.0.1/i.png")));
  // Not installable carries nothing; installable needs a name and secure URLs.
  CHECK(!valid(with(none, "name", "x")) && !valid(with(none, "startUrl", "https://a.example/")));
  CHECK(!valid(with(app, "name", "")) && !valid(with(app, "name", "   ")) && !valid(with(app, "name", QString(129, 'n'))));
  CHECK(valid(with(app, "name", QString(128, 'n'))));
  for (const char *url : {"http://www.youtube.com/", "file:///etc/passwd", "javascript:alert(1)", "https://user:pw@a.example/",
                          "https://", "data:text/html,x", ""})
    CHECK(!valid(with(app, "startUrl", QString::fromLatin1(url))) && !valid(with(app, "iconUrl", QString::fromLatin1(url))));
  CHECK(!valid(with(app, "startUrl", QStringLiteral("https://a.example/") + QString(2100, 'a'))));
  CHECK(!valid(with(app, "scope", "https://evil.example/")) && !valid(with(app, "scope", "http://www.youtube.com/")));
  for (const char *color : {"red", "#FF0000", "#ff00", "#ff000000", "rgb(1,2,3)"})
    CHECK(!valid(with(app, "themeColor", QString::fromLatin1(color))));
  CHECK(!valid(with(app, "installable", "true")) && !valid(with(app, "documentId", "")) &&
        !valid(with(app, "documentId", QString(65, '1'))) && !valid(with(app, "name", 7)));
  QJsonObject missing = app;
  missing.remove("iconUrl");
  CHECK(!valid(missing) && !valid(with(app, "manifest", "x")));
  const auto identity = with(app, "manifestId", "https://www.youtube.com/some-app");
  CHECK(!valid(identity) && GeckoIpcServer::isValidWebAppEvent(identity, true));
  CHECK(!GeckoIpcServer::isValidWebAppEvent(app, true));
  CHECK(GeckoIpcServer::isValidWebAppEvent(with(none, "manifestId", ""), true));
  CHECK(!GeckoIpcServer::isValidWebAppEvent(with(none, "manifestId", "https://www.youtube.com/id"), true));
  for (const char *badId : {"https://elsewhere.example/id", "https://www.youtube.com:8443/id", "https://user@www.youtube.com/id"})
    CHECK(!GeckoIpcServer::isValidWebAppEvent(with(app, "manifestId", QString::fromLatin1(badId)), true));

  // Without the feature, with a bad payload or a bad tab id, a report ends
  // the session (the host never sends one).
  for (int fault = 0; fault < 6; ++fault) {
    IpcFixture f(base + QStringLiteral("/webapp%1").arg(fault));
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    if (fault != 0) {
      QJsonArray features{"core-features-v1", "web-app-v1"};
      if (fault >= 4) features.append("web-app-identity-v1");
      hello.insert("features", features);
    }
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(welcome.value("features").toArray().contains(QStringLiteral("web-app-v1")) == (fault != 0));
    CHECK(welcome.value("features").toArray().contains(QStringLiteral("web-app-identity-v1")) == (fault >= 4));
    CHECK(f.server.supportsWebApp() == (fault != 0));
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &m) {
      if (m.value("type") == QLatin1String("web-app")) ++received;
    });
    QJsonObject message = fault == 2 ? with(app, "startUrl", "http://www.youtube.com/")
                        : fault == 3 ? with(app, "tabId", "tab-1") : fault == 4 ? identity : app;
    message.insert("sessionId", welcome.value("sessionId"));
    client.send(message);
    if (fault == 1 || fault == 4) {
      CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
    } else {
      CHECK(f.closed("invalid web-app event") && received == 0);
    }
  }
  std::cout << "PASS web-app-v1: report shape, bounds and negotiation" << std::endl;
}

void checkMultiWindowProtocol(const QString &base) {
  int n = 0;
  const auto dir = [&] { return base + QStringLiteral("/w%1").arg(++n); };
  const QString t1 = QStringLiteral("tab-") + QString(32, QLatin1Char('1'));
  const QString t2 = QStringLiteral("tab-") + QString(32, QLatin1Char('2'));
  const QRegularExpression windowIdPattern(QStringLiteral("^win-[0-9a-f]{32}$")), tagPattern(QStringLiteral("^[0-9a-f]{32}$"));
  const auto tagged = [](const QString &windowId, const QString &tag) {
    return QJsonObject{{"type", "window-tagged"}, {"windowId", windowId}, {"tag", tag}};
  };
  const auto closed = [](const QString &windowId, const QString &reason = QStringLiteral("closed")) {
    return QJsonObject{{"type", "window-closed"}, {"windowId", windowId}, {"reason", reason}};
  };

  // Not negotiated (no embedder opt-in, or a host without the feature): one
  // window, and no report may name a window.
  for (const auto &[optIn, feature] : {std::pair{false, true}, std::pair{true, false}}) {
    WindowHost h(dir(), optIn, feature);
    CHECK(!h.welcome.contains("windowId") && !h.welcome.value("features").toArray().contains(QStringLiteral("multi-window-v1")));
    CHECK(!h.f.server.supportsMultiWindow() && h.f.server.primaryWindowId().isEmpty() &&
          h.f.server.issueWindow().windowId.isEmpty());
    CHECK(h.accepted(tabCreated(t1, {})));
    CHECK(h.accepted({{"type", "window-tagged"}, {"tag", h.f.server.windowTag()}}));
    CHECK(h.ended({{"type", "window-tagged"}, {"tag", h.f.server.windowTag()}}));  // once
  }
  for (const QJsonObject &message : {tabCreated(t1, QStringLiteral("win-") + QString(32, QLatin1Char('a'))),
                                     QJsonObject{{"type", "window-closed"}, {"windowId", "win-" + QString(32, QLatin1Char('a'))}, {"reason", "closed"}}}) {
    WindowHost h(dir(), false, true);
    CHECK(h.ended(message));
  }
  {
    WindowHost h(dir(), false, true);
    CHECK(h.ended({{"type", "window-tagged"}, {"tag", h.f.server.windowTag()}, {"windowId", "win-" + QString(32, QLatin1Char('a'))}}));
  }

  // Embedded display activation is available only with both host support
  // and native multi-window opt-in. Old hosts never receive the new command.
  for (bool optIn : {false, true}) for (bool embedded : {false, true}) {
    WindowHost h(dir(), optIn, true, false, embedded);
    CHECK(h.f.server.supportsEmbeddedDisplay() == (optIn && embedded));
    CHECK(h.welcome.value("features").toArray().contains(QStringLiteral("embedded-display-v1")) == (optIn && embedded));
  }

  // Negotiated: the full life of a second window.
  {
    WindowHost h(dir(), true, true);
    GeckoIpcServer &server = h.f.server;
    CHECK(server.supportsMultiWindow() && h.welcome.value("features").toArray().contains(QStringLiteral("multi-window-v1")));
    CHECK(windowIdPattern.match(h.primary()).hasMatch() && server.primaryWindowId() == h.primary());
    CHECK(server.windowTag(h.primary()) == server.windowTag() && h.welcome.value("windowTag") == server.windowTag());
    CHECK(server.windowState(h.primary()) == GeckoIpcServer::WindowState::Open && !server.isWindowTagged(h.primary()));
    CHECK(h.accepted(tabCreated(t1, h.primary())) && server.windowOfTab(t1) == h.primary());
    CHECK(h.accepted(tagged(h.primary(), server.windowTag())) && server.isWindowTagged(h.primary()));
    const GeckoIpcServer::WindowIdentity second = server.issueWindow();
    CHECK(windowIdPattern.match(second.windowId).hasMatch() && tagPattern.match(second.tag).hasMatch());
    CHECK(second.windowId != h.primary() && second.tag != server.windowTag());
    CHECK(server.windowState(second.windowId) == GeckoIpcServer::WindowState::Issued && !server.isWindowTagged(second.windowId));
    CHECK(h.accepted(tagged(second.windowId, second.tag)) && server.isWindowTagged(second.windowId));
    CHECK(h.accepted(tabCreated(t2, second.windowId)) && server.windowOfTab(t2) == second.windowId);
    CHECK(h.accepted({{"type", "active-tab-changed"}, {"tabId", t2}, {"windowId", second.windowId}}));
    CHECK(h.accepted({{"type", "geometry"}, {"windowId", second.windowId}, {"innerWidth", 800}, {"innerHeight", 600},
                      {"devicePixelRatio", 1}, {"browserWidth", 800}, {"browserHeight", 600}}));
    CHECK(h.accepted({{"type", "tabs-list"}, {"activeTabId", t2},
                      {"tabs", QJsonArray{QJsonObject{{"tabId", t1}, {"windowId", h.primary()}},
                                          QJsonObject{{"tabId", t2}, {"windowId", second.windowId}}}}}));
    CHECK(h.accepted({{"type", "tab-closed"}, {"tabId", t2}}) && server.windowOfTab(t2).isEmpty());
    CHECK(h.accepted(closed(second.windowId)) && server.windowState(second.windowId) == GeckoIpcServer::WindowState::Closed);
    // Identities are unique in the session, never reused, and bounded.
    QSet<QString> ids{h.primary(), second.windowId}, tags{server.windowTag(), second.tag};
    int issued = 1;
    for (GeckoIpcServer::WindowIdentity next = server.issueWindow(); !next.windowId.isEmpty(); next = server.issueWindow()) {
      ++issued;
      ids.insert(next.windowId);
      tags.insert(next.tag);
    }
    CHECK(issued == GeckoIpcServer::kMaxIssuedWindows && ids.size() == issued + 1 && tags.size() == issued + 1);
  }

  // Forged, stale, duplicated, foreign or malformed window identities.
  const auto violation = [&](const char *what, const std::function<QJsonObject(WindowHost &)> &prepare) {
    WindowHost h(dir(), true, true);
    CHECK(h.accepted(tabCreated(t1, h.primary())));
    CHECK(h.accepted(tagged(h.primary(), h.f.server.windowTag())));
    const QJsonObject message = prepare(h);
    if (!h.ended(message)) std::cout << "not refused: " << what << std::endl;
    CHECK(!h.f.server.isAuthenticated());
  };
  const auto opened = [&](WindowHost &h) {
    const GeckoIpcServer::WindowIdentity identity = h.f.server.issueWindow();
    CHECK(h.accepted(tagged(identity.windowId, identity.tag)));
    return identity;
  };
  const QString unknown = QStringLiteral("win-") + QString(32, QLatin1Char('b'));
  violation("tab without a window", [&](WindowHost &) { return tabCreated(t2, {}); });
  violation("tab in an unknown window", [&](WindowHost &) { return tabCreated(t2, unknown); });
  violation("tab in a window not opened yet", [&](WindowHost &h) { return tabCreated(t2, h.f.server.issueWindow().windowId); });
  violation("tab announced twice", [&](WindowHost &h) { return tabCreated(t1, h.primary()); });
  violation("malformed window id", [&](WindowHost &) { return tabCreated(t2, QStringLiteral("win-XYZ")); });
  violation("window id of another type", [&](WindowHost &) {
    QJsonObject message = tabCreated(t2, {});
    message.insert("windowId", 7);
    return message;
  });
  violation("forged tag", [&](WindowHost &h) {
    return tagged(h.f.server.issueWindow().windowId, QString(32, QLatin1Char('c')));
  });
  violation("window never issued", [&](WindowHost &) { return tagged(unknown, QString(32, QLatin1Char('c'))); });
  violation("tagged twice", [&](WindowHost &h) { return tagged(h.primary(), h.f.server.windowTag()); });
  violation("extra field", [&](WindowHost &h) {
    const GeckoIpcServer::WindowIdentity identity = h.f.server.issueWindow();
    QJsonObject message = tagged(identity.windowId, identity.tag);
    message.insert("tabId", t2);
    return message;
  });
  violation("another session's window", [&](WindowHost &) {
    WindowHost other(dir(), true, true);
    const GeckoIpcServer::WindowIdentity foreign = other.f.server.issueWindow();
    return tagged(foreign.windowId, foreign.tag);
  });
  violation("a tab selected in another window", [&](WindowHost &h) {
    const GeckoIpcServer::WindowIdentity second = opened(h);
    return QJsonObject{{"type", "active-tab-changed"}, {"tabId", t1}, {"windowId", second.windowId}};
  });
  violation("a tab listed in another window", [&](WindowHost &h) {
    const GeckoIpcServer::WindowIdentity second = opened(h);
    return QJsonObject{{"type", "tabs-list"}, {"activeTabId", t1}, {"tabs", QJsonArray{QJsonObject{{"tabId", t1}, {"windowId", second.windowId}}}}};
  });
  violation("a window closed with its tabs", [&](WindowHost &h) { return closed(h.primary()); });
  violation("a window closed twice", [&](WindowHost &h) {
    const GeckoIpcServer::WindowIdentity second = opened(h);
    CHECK(h.accepted(closed(second.windowId)));
    return closed(second.windowId);
  });
  violation("a report from a closed window", [&](WindowHost &h) {
    const GeckoIpcServer::WindowIdentity second = opened(h);
    CHECK(h.accepted(closed(second.windowId)));
    return QJsonObject{{"type", "focus"}, {"windowId", second.windowId}, {"reason", "activate"}, {"active", true}};
  });
  violation("a closed window tagged again", [&](WindowHost &h) {
    const GeckoIpcServer::WindowIdentity second = opened(h);
    CHECK(h.accepted(closed(second.windowId)));
    return tagged(second.windowId, second.tag);
  });
  violation("an unknown close reason", [&](WindowHost &h) { return closed(opened(h).windowId, QStringLiteral("crashed")); });
  violation("a report without its window", [&](WindowHost &) {
    return QJsonObject{{"type", "focus"}, {"reason", "activate"}, {"active", true}};
  });
  violation("an unknown tab closed", [&](WindowHost &) { return QJsonObject{{"type", "tab-closed"}, {"tabId", t2}}; });
  std::cout << "PASS multi-window-v1 negotiation, DaliNira-issued unique identities, forged/stale/duplicated/foreign/malformed reports end the session" << std::endl;
}

void checkEmbedderWithoutXcb() {
  GeckoX11Embedder embedder;
  QString why;
  CHECK(!embedder.isUsable(&why) && why.contains(QStringLiteral("xcb")));
  why.clear();
  CHECK(!embedder.findHostWindow(QCoreApplication::applicationPid(), QStringLiteral("DNG-HOST x"), &why) && !why.isEmpty());
  QWidget parent;
  CHECK(embedder.embed({}, &parent) == nullptr && embedder.inputFocus() == 0);
  embedder.focusEmbedded();
  embedder.focusQt(&parent);
  std::cout << "PASS x11 embedder refuses without xcb" << std::endl;
}

// M3-B5 X11 regression: once the page took the keyboard, Qt deactivated the
// browser window 100 ms after the top-level's FocusOut (NotifyInferior), so
// Ctrl+L's setFocus() on the address bar changed no focus and the page kept
// the X11 keyboard. Only that FocusOut is kept from Qt.
void checkOverlayOrder() {
  // Pure decision coverage, not native-X11 evidence. Native sibling checks
  // and actual tab/overlay ordering remain in the authorized GUI tier.
  CHECK(GeckoX11Embedder::needsOverlayRestack({20, 10}, 10, 20));
  CHECK(!GeckoX11Embedder::needsOverlayRestack({10, 20}, 10, 20));
  CHECK(!GeckoX11Embedder::needsOverlayRestack({10, 20}, 10, 30));
  CHECK(!GeckoX11Embedder::needsOverlayRestack({10, 20}, 30, 20));
  CHECK(!GeckoX11Embedder::needsOverlayRestack({10, 20}, 10, 10));
  CHECK(!GeckoX11Embedder::needsOverlayRestack({}, 0, 20));
  CHECK(GeckoX11Embedder::needsOverlayRestack({40, 20, 30, 10}, 10, 20));
  CHECK(GeckoX11Embedder::needsOverlayRestack({40, 20, 30, 10}, 10, 30));
  std::cout << "PASS native overlay order decisions (missing/foreign IDs never selected)" << std::endl;
}

void checkFocusHandoffIntoEmbedded() {
  constexpr xcb_window_t top = 0x1200001, embedded = 0x3400001, other = 0x5600001, qtChild = 0x1200007;
  const auto out = [](xcb_window_t window, uint8_t detail, uint8_t mode = XCB_NOTIFY_MODE_NORMAL) {
    xcb_focus_out_event_t event {};
    event.response_type = XCB_FOCUS_OUT;
    event.event = window;
    event.detail = detail;
    event.mode = mode;
    return event;
  };
  // The page takes the keyboard: Qt's window stays active.
  CHECK(GeckoX11Embedder::isFocusMoveIntoEmbedded(out(top, XCB_NOTIFY_DETAIL_INFERIOR), top, embedded, embedded));
  CHECK(GeckoX11Embedder::isFocusMoveIntoEmbedded(out(top, XCB_NOTIFY_DETAIL_INFERIOR, XCB_NOTIFY_MODE_WHILE_GRABBED),
                                                  top, embedded, embedded));
  // Another application, the window manager, the root or no focus: Qt deactivates.
  for (const uint8_t detail : {XCB_NOTIFY_DETAIL_NONLINEAR, XCB_NOTIFY_DETAIL_NONLINEAR_VIRTUAL, XCB_NOTIFY_DETAIL_ANCESTOR,
                               XCB_NOTIFY_DETAIL_VIRTUAL, XCB_NOTIFY_DETAIL_POINTER, XCB_NOTIFY_DETAIL_POINTER_ROOT,
                               XCB_NOTIFY_DETAIL_NONE}) {
    CHECK(!GeckoX11Embedder::isFocusMoveIntoEmbedded(out(top, detail), top, embedded, embedded));
    CHECK(!GeckoX11Embedder::isFocusMoveIntoEmbedded(out(top, detail), top, embedded, other));
  }
  // Into the window but not the page (a native Qt child), or the focus has
  // already moved on by the time the event is read: Qt decides as usual.
  CHECK(!GeckoX11Embedder::isFocusMoveIntoEmbedded(out(top, XCB_NOTIFY_DETAIL_INFERIOR), top, embedded, qtChild));
  CHECK(!GeckoX11Embedder::isFocusMoveIntoEmbedded(out(top, XCB_NOTIFY_DETAIL_INFERIOR), top, embedded, other));
  CHECK(!GeckoX11Embedder::isFocusMoveIntoEmbedded(out(top, XCB_NOTIFY_DETAIL_INFERIOR), top, embedded, top));
  // Another window's FocusOut, or nothing embedded.
  CHECK(!GeckoX11Embedder::isFocusMoveIntoEmbedded(out(other, XCB_NOTIFY_DETAIL_INFERIOR), top, embedded, embedded));
  CHECK(!GeckoX11Embedder::isFocusMoveIntoEmbedded(out(embedded, XCB_NOTIFY_DETAIL_INFERIOR), top, embedded, embedded));
  CHECK(!GeckoX11Embedder::isFocusMoveIntoEmbedded(out(top, XCB_NOTIFY_DETAIL_INFERIOR), 0, embedded, embedded));
  CHECK(!GeckoX11Embedder::isFocusMoveIntoEmbedded(out(0, XCB_NOTIFY_DETAIL_INFERIOR), top, 0, 0));
  // Without xcb nothing is filtered (no embedded window).
  GeckoX11Embedder embedder;
  xcb_focus_out_event_t event = out(top, XCB_NOTIFY_DETAIL_INFERIOR);
  CHECK(!embedder.nativeEventFilter(QByteArrayLiteral("xcb_generic_event_t"), &event, nullptr));
  std::cout << "PASS focus moving into the page keeps Qt's window active; leaving it does not" << std::endl;
}

// X11 v11: the page's keyboard lost to the Qt top-level it is embedded in,
// with no grab (Qt handling the window manager's WM_TAKE_FOCUS), is the only
// FocusOut the surface may recover from.
void checkFocusReturnToTopLevel() {
  constexpr xcb_window_t top = 0x1200001, embedded = 0x3400001, other = 0x5600001, root = 0x4e4, qtChild = 0x1200007;
  const auto out = [](xcb_window_t window, uint8_t detail, uint8_t mode = XCB_NOTIFY_MODE_NORMAL) {
    xcb_focus_out_event_t event {};
    event.response_type = XCB_FOCUS_OUT;
    event.event = window;
    event.detail = detail;
    event.mode = mode;
    return event;
  };
  CHECK(GeckoX11Embedder::isFocusReturnToTopLevel(out(embedded, XCB_NOTIFY_DETAIL_ANCESTOR), embedded, top, top));
  // Grabs and ungrabs (menus, the window manager's own grabs): never.
  for (const uint8_t mode : {XCB_NOTIFY_MODE_GRAB, XCB_NOTIFY_MODE_UNGRAB, XCB_NOTIFY_MODE_WHILE_GRABBED})
    CHECK(!GeckoX11Embedder::isFocusReturnToTopLevel(out(embedded, XCB_NOTIFY_DETAIL_ANCESTOR, mode), embedded, top, top));
  // Another window or application, the root, no focus, or into the page: never.
  for (const uint8_t detail : {XCB_NOTIFY_DETAIL_NONLINEAR, XCB_NOTIFY_DETAIL_NONLINEAR_VIRTUAL, XCB_NOTIFY_DETAIL_VIRTUAL,
                               XCB_NOTIFY_DETAIL_INFERIOR, XCB_NOTIFY_DETAIL_POINTER, XCB_NOTIFY_DETAIL_POINTER_ROOT,
                               XCB_NOTIFY_DETAIL_NONE})
    CHECK(!GeckoX11Embedder::isFocusReturnToTopLevel(out(embedded, detail), embedded, top, top));
  // The destination must be this window's own top level, still focused when
  // the event is read (not the root, a native Qt child, another window, the
  // page again).
  for (const xcb_window_t focus : {root, qtChild, other, embedded, xcb_window_t(0)})
    CHECK(!GeckoX11Embedder::isFocusReturnToTopLevel(out(embedded, XCB_NOTIFY_DETAIL_ANCESTOR), embedded, top, focus));
  // Another window's FocusOut, or nothing embedded.
  CHECK(!GeckoX11Embedder::isFocusReturnToTopLevel(out(other, XCB_NOTIFY_DETAIL_ANCESTOR), embedded, top, top));
  CHECK(!GeckoX11Embedder::isFocusReturnToTopLevel(out(top, XCB_NOTIFY_DETAIL_ANCESTOR), embedded, top, top));
  CHECK(!GeckoX11Embedder::isFocusReturnToTopLevel(out(embedded, XCB_NOTIFY_DETAIL_ANCESTOR), 0, top, top));
  CHECK(!GeckoX11Embedder::isFocusReturnToTopLevel(out(embedded, XCB_NOTIFY_DETAIL_ANCESTOR), embedded, 0, 0));
  std::cout << "PASS only the page's keyboard lost to its own top level, with no grab, is recoverable" << std::endl;
}

// ---------------------------------------------------------------------------

struct Paths {
  QString gre;
  QString runtimeRoot;
  QString ipcRoot;
};

GeckoSession::Config sessionConfig(const Paths &paths) {
  GeckoSession::Config config;
  config.runtime = {paths.gre, hostApplication()};
  config.runtimeRoot = paths.runtimeRoot;
  config.ipcRoot = paths.ipcRoot;
  config.display = GeckoHostProcess::Display::Headless;
  return config;
}

void startReady(GeckoSession &session, const Paths &paths) {
  QString error;
  if (!session.start(sessionConfig(paths), &error)) std::cout << error.toStdString() << std::endl;
  CHECK(session.hostPid() > 0);
  CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }));
}

void loaded(View *view, const QString &fragment) {
  CHECK(view);
  CHECK(waitUntil([&] { return view->url().toString().contains(fragment) && !view->isLoading(); }));
}

QJsonObject launchReport(const GeckoSession &session) {
  QFile file(session.runDirectory() + QStringLiteral("/profile/fake-host-report.json"));
  CHECK(waitUntil([&] { return file.exists(); }));
  CHECK(file.open(QIODevice::ReadOnly));
  return QJsonDocument::fromJson(file.readAll()).object();
}

void checkSessionRefusals(const QString &base, const Paths &paths) {
  GeckoSession session;
  QString error;
  GeckoSession::Config config = sessionConfig(paths);
  config.runtime.greDirectory = base + QStringLiteral("/nowhere");
  CHECK(!session.start(config, &error) && error.contains(QStringLiteral("does not exist")) && session.hostPid() == 0);
  // A runtime root reached through a symlink, or writable by others.
  const QString link = base + QStringLiteral("/root-link");
  CHECK(QFile::link(paths.runtimeRoot, link));
  config = sessionConfig(paths);
  config.runtimeRoot = link;
  CHECK(!session.start(config, &error) && session.hostPid() == 0);
  const QString open = base + QStringLiteral("/open-root");
  CHECK(QDir().mkpath(open) && ::chmod(QFile::encodeName(open).constData(), 0777) == 0);
  config.runtimeRoot = open;
  CHECK(!session.start(config, &error) && session.hostPid() == 0);
  config = sessionConfig(paths);
  config.ipcRoot = open;
  CHECK(!session.start(config, &error) && session.hostPid() == 0);
  CHECK(QDir(paths.runtimeRoot).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
  std::cout << "PASS session refuses unsafe paths before launching" << std::endl;
}

void checkSession(const Paths &paths) {
  qputenv("DALINIRA_TEST_NOT_FOR_GECKO", "1");
  GeckoSession session;
  startReady(session, paths);
  CHECK(session.protocol() == 3 && session.views().size() == 1);
  CHECK(Access::ipc(session)->tokenFileConsumed());
  CHECK(modeOf(session.runDirectory()) == 0700);
  CHECK(session.supportsCapability(EngineCapability::Navigation) && !session.supportsCapability(EngineCapability::JavaScript) &&
        !session.supportsCapability(EngineCapability::PrivateProfile) &&
        session.supportsLoginFill() && session.supportsCapability(EngineCapability::PasswordAutofill));
  QWidget surface, other;
  CHECK(session.claimPresentation(&surface) && !session.claimPresentation(&other));

  // What the launcher gave the host.
  const QJsonObject report = launchReport(session);
  const QJsonObject env = report.value("environment").toObject();
  const QString run = session.runDirectory();
  CHECK(report.value("arguments").toArray().toVariantList() ==
        QVariantList({"-app", QFileInfo(hostApplication()).canonicalFilePath() + "/application.ini", "--new-instance",
                      "-profile", run + "/profile"}));
  CHECK(env.value("HOME") == run + "/home" && env.value("TMPDIR") == run + "/tmp" &&
        env.value("XDG_CONFIG_HOME") == run + "/home/.config" && env.value("MOZ_HEADLESS") == "1");
  CHECK(!env.contains("DALINIRA_TEST_NOT_FOR_GECKO") && !env.contains("QT_QPA_PLATFORM") &&
        !env.contains("LD_PRELOAD") && !env.contains("LD_LIBRARY_PATH"));
  CHECK(report.value("coreSoft").toInteger() == 0 && report.value("coreHard").toInteger() == 0);
  CHECK(report.value("deathSignal").toInt() == SIGTERM);
  CHECK(report.value("workingDirectory") == run);
  // Only the standard streams were inherited: /dev/null and the log. (The
  // descriptor that listed /proc/self/fd is already closed: no target.)
  QStringList inherited;
  for (const auto &target : report.value("descriptors").toArray()) {
    if (!target.toString().isEmpty() && !target.toString().startsWith(QLatin1String("/proc/")))
      inherited.append(target.toString());
  }
  CHECK(inherited == QStringList({"/dev/null", run + "/host-output.log", run + "/host-output.log"}));
  const QString userJs = report.value("userJs").toString();
  CHECK(userJs.contains("browser.policies.alternatePath") &&
        userJs.contains(QFileInfo(hostApplication()).canonicalFilePath() + "/distribution/policies.json") &&
        userJs.contains("toolkit.policies.perUserDir\", false"));
  CHECK(modeOf(run + "/profile/user.js") == 0600 && modeOf(run + "/profile") == 0700 && modeOf(run + "/home") == 0700);

  // A foreign client of the same user is refused; the session goes on.
  {
    QLocalSocket foreign;
    foreign.connectToServer(Access::ipc(session)->socketPath());
    CHECK(waitUntil([&] { return foreign.state() == QLocalSocket::UnconnectedState; }));
    CHECK(session.state() == GeckoSession::State::Ready);
  }
  CHECK(session.stopHost(0).value("how") == "refused-live-session" && session.state() == GeckoSession::State::Ready);

  // Views, activation and history.
  View *alpha = session.view(session.activeTabId());
  result(alpha->load(QUrl(QStringLiteral("http://fake.test/alpha"))));
  loaded(alpha, "alpha");
  const QString alphaDocument = alpha->documentId();
  View *beta = session.view(result(session.createView(QUrl(QStringLiteral("http://fake.test/beta")), false))
                                .value("tabId").toString());
  loaded(beta, "beta");
  CHECK(alpha != beta && session.activeTabId() == alpha->tabId() && beta->lifecycleState() == View::State::Inactive);
  for (int i = 0; i < 12; ++i) {
    beta->setEngineActive(true);
    alpha->setEngineActive(true);
  }
  CHECK(waitUntil([&] { return session.activeTabId() == alpha->tabId() && alpha->isEngineActive(); }));
  CHECK(alpha->documentId() == alphaDocument);
  CHECK(result(alpha->setEngineActive(false), "rejected").value("code") == "unsupported-independent-surface");
  {
    GeckoRequest *directFill = session.submit(
        QStringLiteral("fill_login"),
        {{"tabId", alpha->tabId()}, {"documentId", alphaDocument}, {"origin", "https://fake.test"},
         {"username", "alice"}, {"password", "secret-direct"}});
    const QJsonObject directPending = Access::pendingMessage(session, directFill->id());
    CHECK(!directPending.contains(QStringLiteral("username")) && !directPending.contains(QStringLiteral("password")));
    CHECK(result(directFill, "rejected").value("code") == "invalid-argument");

    result(alpha->load(QUrl(QStringLiteral("https://fake.test/login"))));
    loaded(alpha, "login");
    const QString loginDoc = alpha->documentId();
    GeckoRequest *fillReq = alpha->fillLogin(
        loginDoc, QStringLiteral("https://fake.test"), QStringLiteral("alice"), QStringLiteral("secret-pass"));
    const QJsonObject redactedPending = Access::pendingMessage(session, fillReq->id());
    CHECK(!redactedPending.contains(QStringLiteral("username")) && !redactedPending.contains(QStringLiteral("password")));
    const QJsonObject fillReply = result(fillReq);
    CHECK(fillReply.value("data").toObject().value("documentId").toString() == loginDoc &&
          fillReply.value("data").toObject().value("filled").toBool());
    CHECK(!QJsonDocument(fillReply).toJson(QJsonDocument::Compact).contains("secret-pass"));
    CHECK(waitUntil([&] { return alpha->title() == QLatin1String("keys:filled:https://fake.test"); }));

    CHECK(result(alpha->fillLogin(QStringLiteral("stale-doc"), QStringLiteral("https://fake.test"),
                                  QStringLiteral("alice"), QStringLiteral("secret-pass")),
                 "rejected").value("code") == "stale-document");
    CHECK(result(alpha->fillLogin(loginDoc, QStringLiteral("http://fake.test"),
                                  QStringLiteral("alice"), QStringLiteral("secret-pass")),
                 "rejected").value("code") == "invalid-argument");
    CHECK(result(beta->fillLogin(beta->documentId(), QStringLiteral("https://fake.test"),
                                 QStringLiteral("alice"), QStringLiteral("secret-pass")),
                 "rejected").value("code") == "stale-document");

    result(alpha->load(QUrl(QStringLiteral("https://fake.test/no-login-form"))));
    loaded(alpha, "no-login-form");
    CHECK(result(alpha->fillLogin(alpha->documentId(), QStringLiteral("https://fake.test"),
                                  QStringLiteral("alice"), QStringLiteral("secret-pass")),
                 "rejected").value("code") == "login-form-not-found");
    result(alpha->load(QUrl(QStringLiteral("http://fake.test/alpha"))));
    loaded(alpha, "alpha");
  }
  result(beta->load(QUrl(QStringLiteral("http://fake.test/page2"))));
  loaded(beta, "page2");
  result(beta->back());
  loaded(beta, "beta");
  CHECK(waitUntil([&] { return beta->canGoForward(); }));

  // Cancellation: queued (never sent) and sent (may have applied, completes once).
  const int viewCount = session.views().size();
  GeckoRequest *queued = session.createView();
  int queuedFinished = 0;
  QObject::connect(queued, &GeckoRequest::finished, [&] { ++queuedFinished; });
  queued->cancel();
  CHECK(!result(queued, "cancelled").value("mayHaveApplied").toBool());
  QThread::msleep(100);
  QCoreApplication::processEvents();
  CHECK(session.views().size() == viewCount && queuedFinished == 1);
  GeckoRequest *sent = session.listViews();
  int sentFinished = 0;
  const auto cancelOnSend = QObject::connect(&session, &GeckoSession::requestSent, [&](const QString &id) {
    if (id == sent->id()) sent->cancel();
  });
  QObject::connect(sent, &GeckoRequest::finished, [&] { ++sentFinished; });
  CHECK(result(sent, "cancelled").value("mayHaveApplied").toBool());
  QObject::disconnect(cancelOnSend);
  QThread::msleep(100);
  QCoreApplication::processEvents();
  CHECK(sentFinished == 1);

  // Deadlines: before dispatch nothing was sent; after it, it may have applied.
  CHECK(!result(session.submit(QStringLiteral("list_tabs"), {}, 0), "timed-out").value("mayHaveApplied").toBool());
  GeckoRequest *silent = session.submit(QStringLiteral("load_url"),
                                        {{"tabId", beta->tabId()}, {"url", "http://fake.test/silent"}}, 300);
  CHECK(result(silent, "timed-out").value("mayHaveApplied").toBool());

  // A reply nobody waits for is dropped; a reply to another command is refused.
  result(beta->load(QUrl(QStringLiteral("http://fake.test/stale"))));
  loaded(beta, "stale");
  CHECK(result(beta->load(QUrl(QStringLiteral("http://fake.test/wrong-command"))), "rejected").value("code") == "invalid-reply");
  CHECK(session.state() == GeckoSession::State::Ready);

  // Unsaved documents: nothing is closed or navigated away without a
  // confirmation bound to the very document.
  result(alpha->load(QUrl(QStringLiteral("http://fake.test/dirty"))));
  CHECK(waitUntil([&] { return alpha->hasBeforeUnload(); }));
  const QString dirtyDocument = alpha->documentId();
  CHECK(result(alpha->close(), "rejected").value("code") == "beforeunload-confirmation-required");
  CHECK(result(alpha->load(QUrl(QStringLiteral("http://fake.test/page2"))), "rejected").value("code") ==
        "beforeunload-navigation-blocked");
  CHECK(result(alpha->close(true, QStringLiteral("other-document")), "rejected").value("code") == "stale-document");
  CHECK(alpha->documentId() == dirtyDocument && alpha->lifecycleState() != View::State::Closed);
  result(alpha->close(true, dirtyDocument));
  CHECK(waitUntil([&] { return alpha->lifecycleState() == View::State::Closed; }));
  CHECK(session.view(beta->tabId()) == beta);
  CHECK(result(alpha->reload(), "rejected").value("code") == "invalid-view-or-request-limit");

  // A content process crash: the document is lost until explicitly recovered.
  const qint64 victim = beta->contentProcessId();
  bool owned = false;
  for (const auto &process : session.hostProcesses()) owned = owned || process.pid == victim;
  CHECK(victim > 0 && owned);
  int losses = 0;
  QObject::connect(beta, &View::stateLost, [&] { ++losses; });
  const QString crashedId = beta->tabId();
  CHECK(::kill(static_cast<pid_t>(victim), SIGKILL) == 0);
  CHECK(waitUntil([&] { return beta->lifecycleState() == View::State::Crashed && losses > 0; }));
  CHECK(beta->contentProcessId() == 0 && beta->tabId() == crashedId);
  CHECK(result(beta->reload(), "rejected").value("code") == "recovery-required");
  result(beta->recoverDocument());
  CHECK(waitUntil([&] { return beta->lifecycleState() != View::State::Crashed && beta->contentProcessId() > 0; }));
  CHECK(beta->tabId() == crashedId && beta->contentProcessId() != victim);

  // Events of an earlier generation change nothing.
  const QString selected = session.activeTabId();
  Access::receive(session, session.generation() - 1, {{"type", "active-tab-changed"}, {"tabId", crashedId}});
  CHECK(session.activeTabId() == selected);

  // An event out of sequence ends the session: every view and request is lost.
  const quint64 firstGeneration = session.generation();
  int sessionLosses = 0;
  QObject::connect(&session, &GeckoSession::sessionStateLost, [&] { ++sessionLosses; });
  GeckoRequest *broken = beta->load(QUrl(QStringLiteral("http://fake.test/break-sequence")));
  CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Disconnected; }));
  result(broken, "disconnected");
  CHECK(beta->lifecycleState() == View::State::Lost && sessionLosses == 1 && !session.lostSessionSnapshot().isEmpty());
  CHECK(result(beta->reload(), "rejected").value("code") == "session-not-ready");
  const qint64 oldHost = session.hostPid();
  const auto cleanup = session.stopHost(3000);
  CHECK(cleanup.value("leftoversKilled").toArray().isEmpty());
  CHECK(waitUntil([&] { return !alive(oldHost); }));

  // A restart is a new, empty session; nothing of the old one applies.
  startReady(session, paths);
  CHECK(session.generation() > firstGeneration && session.views().size() == 1 && session.activeTabId() != crashedId);
  Access::receive(session, firstGeneration, {{"type", "active-tab-changed"}, {"tabId", crashedId}});
  CHECK(session.activeTabId() != crashedId);

  // The host dies: the session is lost, its content process dies with it.
  const qint64 host = session.hostPid();
  qint64 content = 0;
  for (const auto &process : session.hostProcesses()) content = process.pid;
  CHECK(content > 0);
  bool exited = false;
  QObject::connect(&session, &GeckoSession::hostExited, [&] { exited = true; });
  CHECK(::kill(static_cast<pid_t>(host), SIGKILL) == 0);
  CHECK(waitUntil([&] { return exited && session.state() == GeckoSession::State::Disconnected; }));
  CHECK(waitUntil([&] { return !alive(content); }));
  session.stopHost(1000);

  // Guarded shutdown, then nothing of the host is left.
  startReady(session, paths);
  View *last = session.view(session.activeTabId());
  result(last->load(QUrl(QStringLiteral("http://fake.test/dirty"))));
  CHECK(waitUntil([&] { return last->hasBeforeUnload(); }));
  CHECK(result(session.shutdown(), "rejected").value("code") == "beforeunload-confirmation-required");
  CHECK(session.state() == GeckoSession::State::Ready);
  QList<qint64> tree{session.hostPid()};
  for (const auto &process : session.hostProcesses()) tree.append(process.pid);
  result(session.shutdown(true, session.documentSnapshot()));
  const auto final = session.stopHost(3000);
  CHECK(final.value("leftoversKilled").toArray().isEmpty());
  for (const qint64 pid : tree) CHECK(waitUntil([&] { return !alive(pid); }));
  session.releasePresentation(&surface);
  std::cout << "PASS session lifecycle against the fake host" << std::endl;
}

// Browser shortcuts: the names both sides accept, the host keeping the keys
// of the set it was given (and only those) from its pages, the test-only key
// input only when asked for, and a malformed report ending the session.
void checkShortcuts(const Paths &paths) {
  for (const char *name : {"Ctrl+T", "Ctrl+Shift+Tab", "Alt+ArrowLeft", "F5", "Shift+F3", "Ctrl++", "Ctrl+=", "Ctrl+1",
                           "Alt+Shift+P", "Ctrl+PageDown", "Alt+Home", "F11", "Ctrl+Shift+T"})
    CHECK(GeckoIpcServer::isValidShortcut(QLatin1String(name)));
  // Plain or Shift-only keys, AltGr, editing and window-manager keys, other
  // spellings and orders, symbols with Shift, non-ASCII keys.
  for (const char *name : {"T", "Shift+T", "Ctrl+Alt+Q", "Ctrl+C", "Ctrl+V", "Ctrl+A", "Ctrl+Z", "Ctrl+Shift+Z",
                           "Ctrl+ArrowLeft", "Alt+F4", "Alt+Tab", "Shift+F10", "Ctrl+t", "Ctrl+Shift++", "Shift+Ctrl+T",
                           "Ctrl+", "", "Meta+T", "Ctrl+F25", "Ctrl+Tab+X", "Ctrl+Space+", "Ctrl+\xc3\x96"})
    CHECK(!GeckoIpcServer::isValidShortcut(QString::fromUtf8(name)));

  GeckoSession session;
  GeckoSession::Config config = sessionConfig(paths);
  config.testInput = true;
  QString error;
  CHECK(session.start(config, &error));
  CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }));
  CHECK(launchReport(session).value("environment").toObject().value("DNG_TEST_INPUT") == "1");
  QStringList pressed;
  QObject::connect(&session, &GeckoSession::shortcutPressed, [&](const QString &tab, const QString &name, bool repeat) {
    pressed << tab + QLatin1Char(' ') + name + (repeat ? QStringLiteral(" repeat") : QString());
  });
  // Refused before anything is sent: one invalid name spoils the set.
  int sent = 0;
  QObject::connect(&session, &GeckoSession::requestSent, [&] { ++sent; });
  CHECK(result(session.setShortcuts({QStringLiteral("Ctrl+T"), QStringLiteral("Ctrl+C")}), "rejected").value("code") ==
        "invalid-shortcuts");
  CHECK(sent == 0);
  result(session.setShortcuts({QStringLiteral("Ctrl+T"), QStringLiteral("Ctrl+Shift+Tab"), QStringLiteral("Alt+ArrowLeft")}));
  View *page = session.view(session.activeTabId());
  result(page->load(QUrl(QStringLiteral("http://fake.test/keys"))));
  loaded(page, "/keys");
  const auto type = [&](const QString &key, const QStringList &modifiers) {
    return session.submit(QStringLiteral("test_key"), {{QStringLiteral("tabId"), page->tabId()}, {QStringLiteral("key"), key},
                                                     {QStringLiteral("code"), QString()},
                                                     {QStringLiteral("modifiers"), QJsonArray::fromStringList(modifiers)}});
  };
  result(type(QStringLiteral("t"), {QStringLiteral("Control")}));
  result(type(QStringLiteral("Tab"), {QStringLiteral("Control"), QStringLiteral("Shift")}));
  result(type(QStringLiteral("c"), {QStringLiteral("Control")}));
  result(type(QStringLiteral("a"), {}));
  CHECK(waitUntil([&] { return page->title() == QStringLiteral("keys:Ctrl+C,A"); }));
  CHECK(pressed == QStringList({page->tabId() + QStringLiteral(" Ctrl+T"), page->tabId() + QStringLiteral(" Ctrl+Shift+Tab")}));
  // A new set replaces the old one.
  result(session.setShortcuts({QStringLiteral("Alt+ArrowLeft")}));
  result(type(QStringLiteral("t"), {QStringLiteral("Control")}));
  result(type(QStringLiteral("ArrowLeft"), {QStringLiteral("Alt")}));
  CHECK(waitUntil([&] { return page->title() == QStringLiteral("keys:Ctrl+C,A,Ctrl+T"); }));
  CHECK(pressed.size() == 3 && pressed.last() == page->tabId() + QStringLiteral(" Alt+ArrowLeft"));
  // A report that is no browser shortcut ends the session.
  bool lost = false;
  QObject::connect(&session, &GeckoSession::disconnected, [&](const QString &why) {
    lost = why.contains(QStringLiteral("invalid shortcut event"));
  });
  page->load(QUrl(QStringLiteral("http://fake.test/bad-shortcut")));
  CHECK(waitUntil([&] { return lost && session.state() == GeckoSession::State::Disconnected; }));
  CHECK(pressed.size() == 3);
  session.stopHost(1000);

  // Without testInput, the host has no key input at all.
  startReady(session, paths);
  CHECK(!launchReport(session).value("environment").toObject().contains("DNG_TEST_INPUT"));
  page = session.view(session.activeTabId());
  CHECK(result(type(QStringLiteral("a"), {}), "rejected").value("code") == "unknown-command");
  result(session.shutdown(true, session.documentSnapshot()));
  session.stopHost(3000);
  std::cout << "PASS shortcuts kept from the page and reported; key input for tests only" << std::endl;
}

// A profile kept across launches: created private, reused, never deleted;
// DaliNira's user.js only; not started while another Gecko holds it.
// M3-B8 Phase 1c: tab-move-v1. A tab changes windows only through a move
// DaliNira asked for (expectMove), reported once, before the request's reply,
// from the tab's own window to another open one. Anything else ends the session.
void checkTabMoveProtocol(const QString &base) {
  int n = 0;
  const auto dir = [&] { return base + QStringLiteral("/m%1").arg(++n); };
  const QString t1 = QStringLiteral("tab-") + QString(32, QLatin1Char('1'));
  const QString t2 = QStringLiteral("tab-") + QString(32, QLatin1Char('2'));
  const auto tagged = [](const QString &windowId, const QString &tag) {
    return QJsonObject{{"type", "window-tagged"}, {"windowId", windowId}, {"tag", tag}};
  };
  const auto moved = [](const QString &tab, const QString &from, const QString &to, const QString &document = QStringLiteral("42")) {
    return QJsonObject{{"type", "tab-moved"}, {"tabId", tab}, {"documentId", document}, {"fromWindowId", from}, {"windowId", to}};
  };
  const auto reply = [](const QString &requestId, const QString &tab) {
    return QJsonObject{{"type", "ack"}, {"command", "move_tab"}, {"requestId", requestId}, {"tabId", tab}};
  };
  // Not negotiated: without multi-window-v1, without the embedder's opt-in, or without the host's feature.
  {
    WindowHost h(dir(), false, false, true);
    CHECK(!h.f.server.supportsTabMove() && !h.welcome.value("features").toArray().contains(QStringLiteral("tab-move-v1")));
  }
  {
    WindowHost h(dir(), true, true, false);
    CHECK(h.f.server.supportsMultiWindow() && !h.f.server.supportsTabMove());
    CHECK(h.accepted(tabCreated(t1, h.primary())) && h.accepted(tagged(h.primary(), h.f.server.windowTag())));
    const GeckoIpcServer::WindowIdentity second = h.f.server.issueWindow();
    CHECK(h.accepted(tagged(second.windowId, second.tag)));
    h.f.server.expectMove(QStringLiteral("g1_m_1"), t1, second.windowId);  // ignored: no feature
    CHECK(h.ended(moved(t1, h.primary(), second.windowId)));
  }
  // Negotiated: a requested move is reported once; the tab is in the new window.
  struct Moving {
    std::unique_ptr<WindowHost> h;
    GeckoIpcServer::WindowIdentity second;
  };
  const auto prepare = [&] {
    Moving m{std::make_unique<WindowHost>(dir(), true, true, true), {}};
    WindowHost &h = *m.h;
    CHECK(h.f.server.supportsTabMove() && h.welcome.value("features").toArray().contains(QStringLiteral("tab-move-v1")));
    CHECK(h.accepted(tabCreated(t1, h.primary())) && h.accepted(tagged(h.primary(), h.f.server.windowTag())));
    m.second = h.f.server.issueWindow();
    CHECK(h.accepted(tagged(m.second.windowId, m.second.tag)) && h.accepted(tabCreated(t2, m.second.windowId)));
    return m;
  };
  {
    Moving m = prepare();
    WindowHost &h = *m.h;
    h.f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    CHECK(h.accepted(moved(t1, h.primary(), m.second.windowId)) && h.f.server.windowOfTab(t1) == m.second.windowId);
    CHECK(h.accepted({{"type", "active-tab-changed"}, {"tabId", t1}, {"windowId", m.second.windowId}}));
    CHECK(h.accepted(reply(QStringLiteral("g1_m_1"), t1)));
    // Back again, as a second request; the first window, empty now, may close.
    h.f.server.expectMove(QStringLiteral("g1_m_2"), t1, h.primary());
    CHECK(h.accepted(moved(t1, m.second.windowId, h.primary())) && h.f.server.windowOfTab(t1) == h.primary());
    CHECK(h.accepted(reply(QStringLiteral("g1_m_2"), t1)));
    CHECK(h.accepted({{"type", "tab-closed"}, {"tabId", t2}}));
    CHECK(h.accepted({{"type", "window-closed"}, {"windowId", m.second.windowId}, {"reason", "closed"}}));
  }
  const auto violation = [&](const char *what, const std::function<QJsonObject(Moving &)> &act) {
    Moving m = prepare();
    const QJsonObject message = act(m);
    if (!m.h->ended(message)) std::cout << "not refused: " << what << std::endl;
    CHECK(!m.h->f.server.isAuthenticated());
  };
  violation("a move nobody asked for", [&](Moving &m) { return moved(t1, m.h->primary(), m.second.windowId); });
  violation("a move to another window than asked", [&](Moving &m) {
    const GeckoIpcServer::WindowIdentity third = m.h->f.server.issueWindow();
    CHECK(m.h->accepted(tagged(third.windowId, third.tag)));
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    return moved(t1, m.h->primary(), third.windowId);
  });
  violation("a move of another tab than asked", [&](Moving &m) {
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.h->primary());
    return moved(t2, m.second.windowId, m.h->primary());
  });
  violation("a move from a window the tab is not in", [&](Moving &m) {
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    return moved(t1, m.second.windowId, m.second.windowId);
  });
  violation("a move from the wrong window", [&](Moving &m) {
    const GeckoIpcServer::WindowIdentity third = m.h->f.server.issueWindow();
    CHECK(m.h->accepted(tagged(third.windowId, third.tag)));
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    return moved(t1, third.windowId, m.second.windowId);
  });
  violation("a move to a window not opened yet", [&](Moving &m) {
    const GeckoIpcServer::WindowIdentity pending = m.h->f.server.issueWindow();
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, pending.windowId);
    return moved(t1, m.h->primary(), pending.windowId);
  });
  violation("a move to a closed window", [&](Moving &m) {
    CHECK(m.h->accepted({{"type", "tab-closed"}, {"tabId", t2}}));
    CHECK(m.h->accepted({{"type", "window-closed"}, {"windowId", m.second.windowId}, {"reason", "closed"}}));
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    return moved(t1, m.h->primary(), m.second.windowId);
  });
  violation("a move reported twice", [&](Moving &m) {
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    CHECK(m.h->accepted(moved(t1, m.h->primary(), m.second.windowId)));
    return moved(t1, m.second.windowId, m.h->primary());
  });
  violation("a move after its reply", [&](Moving &m) {
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    CHECK(m.h->accepted(QJsonObject{{"type", "error"}, {"command", "move_tab"}, {"requestId", "g1_m_1"}, {"tabId", t1},
                                    {"code", "tab-busy"}}));
    return moved(t1, m.h->primary(), m.second.windowId);
  });
  violation("an unknown tab moved", [&](Moving &m) {
    const QString t3 = QStringLiteral("tab-") + QString(32, QLatin1Char('3'));
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t3, m.second.windowId);
    return moved(t3, m.h->primary(), m.second.windowId);
  });
  violation("a malformed document", [&](Moving &m) {
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    return moved(t1, m.h->primary(), m.second.windowId, QStringLiteral("../42"));
  });
  violation("an extra field", [&](Moving &m) {
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    QJsonObject message = moved(t1, m.h->primary(), m.second.windowId);
    message.insert("url", "https://example.com/");
    return message;
  });
  violation("the moved tab selected in its old window", [&](Moving &m) {
    m.h->f.server.expectMove(QStringLiteral("g1_m_1"), t1, m.second.windowId);
    CHECK(m.h->accepted(moved(t1, m.h->primary(), m.second.windowId)));
    return QJsonObject{{"type", "active-tab-changed"}, {"tabId", t1}, {"windowId", m.h->primary()}};
  });
  std::cout << "PASS tab-move-v1: only a requested move, once, before its reply, from the tab's window to an open one" << std::endl;
}

// A host without multi-window-v1 (the fake host): one window, and every
// window request is refused before it is sent.
void checkMultiWindowUnavailable(const Paths &paths) {
  GeckoSession session;
  GeckoSession::Config config = sessionConfig(paths);
  config.multiWindow = true;
  QString error;
  CHECK(session.start(config, &error));
  CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }));
  CHECK(!session.supportsMultiWindow() && session.primaryWindowId().isEmpty() && session.windowIds().isEmpty());
  QString windowId = QStringLiteral("unchanged");
  CHECK(result(session.createWindow(&windowId), "rejected").value("code") == QStringLiteral("multi-window-feature-required"));
  CHECK(windowId.isEmpty());
  CHECK(result(session.closeWindow(QStringLiteral("win-") + QString(32, QLatin1Char('a'))), "rejected").value("code") ==
        QStringLiteral("multi-window-feature-required"));
  CHECK(result(session.createView({}, false, QStringLiteral("win-") + QString(32, QLatin1Char('a'))), "rejected").value("code") ==
        QStringLiteral("multi-window-feature-required"));
  const QString tab = result(session.createView({}, false)).value("tabId").toString();
  CHECK(session.view(tab) && session.view(tab)->windowId().isEmpty());
  CHECK(!session.supportsTabMove());
  CHECK(result(session.view(tab)->moveToWindow(QStringLiteral("win-") + QString(32, QLatin1Char('a'))), "rejected").value("code") ==
        QStringLiteral("multi-window-feature-required"));
  result(session.shutdown());
  session.stopHost(5000);
  std::cout << "PASS without multi-window-v1: one window, window requests refused locally" << std::endl;
}

void checkUserJsPreferences(const QString &base) {
  const QString policy = base + QStringLiteral("/policies.json");
  // Baseline (no profile ini): emits update policy only.
  const QByteArray minimal = GeckoHostProcess::buildUserJs(policy);
  CHECK(minimal.contains("user_pref(\"browser.policies.alternatePath\""));
  CHECK(minimal.contains("user_pref(\"toolkit.policies.perUserDir\", false);"));
  CHECK(!minimal.contains("network.trr.mode"));

  // Full preference projection from browser-preferences.ini + Qt app settings.
  const QString iniPath = base + QStringLiteral("/browser-preferences.ini");
  const QString appIniPath = base + QStringLiteral("/app-settings.ini");
  {
    QSettings prefs(iniPath, QSettings::IniFormat);
    prefs.setValue(QStringLiteral("security/secureDnsMode"), QStringLiteral("secure"));
    prefs.setValue(QStringLiteral("security/secureDnsTemplate"), QStringLiteral("https://dns.quad9.net/dns-query"));
    prefs.setValue(QStringLiteral("content/javascriptEnabled"), false);
    prefs.setValue(QStringLiteral("content/jsOptimizationEnabled"), false);
    prefs.setValue(QStringLiteral("content/autoLoadImages"), false);
    prefs.setValue(QStringLiteral("content/popupsAllowed"), true);
    prefs.setValue(QStringLiteral("content/soundAllowed"), false);
    prefs.setValue(QStringLiteral("content/autoplayPolicy"), QStringLiteral("block_all"));
    prefs.setValue(QStringLiteral("content/protectedContentEnabled"), false);
    prefs.setValue(QStringLiteral("content/insecureContentPolicy"), QStringLiteral("allow"));
    prefs.setValue(QStringLiteral("content/siteDataPolicy"), QStringLiteral("delete_on_exit"));
    prefs.setValue(QStringLiteral("content/autoFullscreenAllowed"), true);
    prefs.sync();

    QSettings appPrefs(appIniPath, QSettings::IniFormat);
    appPrefs.setValue(QStringLiteral("spellcheck/enabled"), false);
    appPrefs.setValue(QStringLiteral("spellcheck/languages"),
                      QStringList{QStringLiteral("tr_TR"), QStringLiteral("bad;value\"")});
    appPrefs.setValue(QStringLiteral("language/preferredLanguages"),
                      QStringList{QStringLiteral("tr"), QStringLiteral("en-US"), QStringLiteral("x\";alert(1)")});
    appPrefs.sync();
  }

  const QSettings appPrefs(appIniPath, QSettings::IniFormat);
  const QByteArray projected = GeckoHostProcess::buildUserJs(policy, iniPath, &appPrefs, false);
  CHECK(projected.contains("user_pref(\"network.trr.mode\", 3);"));
  CHECK(projected.contains("user_pref(\"network.trr.uri\", \"https://dns.quad9.net/dns-query\");"));
  CHECK(projected.contains("user_pref(\"network.trr.custom_uri\", \"https://dns.quad9.net/dns-query\");"));
  CHECK(projected.contains("user_pref(\"javascript.enabled\", false);"));
  CHECK(projected.contains("user_pref(\"javascript.options.baselinejit\", false);"));
  CHECK(projected.contains("user_pref(\"javascript.options.ion\", false);"));
  CHECK(projected.contains("user_pref(\"permissions.default.image\", 2);"));
  CHECK(projected.contains("user_pref(\"dom.disable_open_during_load\", false);"));
  CHECK(projected.contains("user_pref(\"media.autoplay.default\", 5);"));
  CHECK(projected.contains("user_pref(\"media.eme.enabled\", false);"));
  CHECK(projected.contains("user_pref(\"security.mixed_content.block_active_content\", false);"));
  CHECK(projected.contains("user_pref(\"privacy.sanitize.sanitizeOnShutdown\", true);"));
  CHECK(projected.contains("user_pref(\"privacy.clearOnShutdown_v2.cookiesAndStorage\", true);"));
  CHECK(projected.contains("user_pref(\"full-screen-api.allow-trusted-requests-only\", false);"));
  CHECK(projected.contains("user_pref(\"layout.spellcheckDefault\", 0);"));
  CHECK(projected.contains("user_pref(\"spellchecker.dictionary\", \"tr_TR\");"));
  CHECK(projected.contains("user_pref(\"intl.accept_languages\", \"tr, en-US\");"));
  CHECK(!projected.contains("alert(1)") && !projected.contains("bad;value"));

  // livePreferencesFor() stays single-source-of-truth for live prefs and excludes restart-only JIT flags.
  const QJsonObject live = GeckoHostProcess::livePreferencesFor(iniPath, &appPrefs, false);
  CHECK(live.value(QStringLiteral("network.trr.mode")).toInt() == 3);
  CHECK(live.value(QStringLiteral("media.autoplay.default")).toInt() == 5);
  CHECK(live.value(QStringLiteral("javascript.enabled")).toBool(true) == false);
  CHECK(!live.contains(QStringLiteral("javascript.options.baselinejit")));
  CHECK(!live.contains(QStringLiteral("javascript.options.ion")));

  // Sound permission must remain distinct from autoplay policy.
  {
    QSettings prefs(iniPath, QSettings::IniFormat);
    prefs.setValue(QStringLiteral("content/soundAllowed"), false);
    prefs.setValue(QStringLiteral("content/autoplayPolicy"), QStringLiteral("allow"));
    prefs.sync();
  }
  const QJsonObject allowAutoplay = GeckoHostProcess::livePreferencesFor(iniPath, &appPrefs, false);
  CHECK(allowAutoplay.value(QStringLiteral("media.autoplay.default")).toInt() == 0);

  // Proxy configured: DoH must stay disabled (5) so DNS never bypasses proxy.
  const QByteArray proxied = GeckoHostProcess::buildUserJs(policy, iniPath, &appPrefs, true);
  CHECK(proxied.contains("user_pref(\"network.trr.mode\", 5);"));
  CHECK(!proxied.contains("network.trr.uri"));

  // Non-HTTPS or malformed DoH template is rejected back to mode 5.
  {
    QSettings prefs(iniPath, QSettings::IniFormat);
    prefs.setValue(QStringLiteral("security/secureDnsTemplate"), QStringLiteral("http://insecure.example/dns-query"));
    prefs.sync();
  }
  const QByteArray rejectedDoh = GeckoHostProcess::buildUserJs(policy, iniPath, &appPrefs, false);
  CHECK(rejectedDoh.contains("user_pref(\"network.trr.mode\", 5);"));
  CHECK(!rejectedDoh.contains("insecure.example"));

  // Enhanced Tracking Protection (Standard / Strict / Custom) + HTTPS-Only + GPC projection.
  {
    QSettings prefs(iniPath, QSettings::IniFormat);
    prefs.setValue(QStringLiteral("privacy/etpMode"), QStringLiteral("standard"));
    prefs.setValue(QStringLiteral("privacy/httpsOnlyMode"), QStringLiteral("pbm_only"));
    prefs.setValue(QStringLiteral("privacy/globalPrivacyControl"), true);
    prefs.sync();
  }
  const QJsonObject etpStd = GeckoHostProcess::livePreferencesFor(iniPath, &appPrefs, false);
  CHECK(etpStd.value(QStringLiteral("browser.contentblocking.category")).toString() == QLatin1String("standard"));
  CHECK(etpStd.value(QStringLiteral("privacy.trackingprotection.enabled")).toBool(true) == false);
  CHECK(etpStd.value(QStringLiteral("privacy.trackingprotection.pbmode.enabled")).toBool(false) == true);
  CHECK(etpStd.value(QStringLiteral("privacy.trackingprotection.cryptomining.enabled")).toBool(false) == true);
  CHECK(etpStd.value(QStringLiteral("privacy.trackingprotection.fingerprinting.enabled")).toBool(false) == true);
  CHECK(etpStd.value(QStringLiteral("privacy.bounceTrackingProtection.mode")).toInt() == 3);
  CHECK(etpStd.value(QStringLiteral("dom.security.https_only_mode")).toBool(true) == false);
  CHECK(etpStd.value(QStringLiteral("dom.security.https_only_mode_pbm")).toBool(false) == true);
  CHECK(etpStd.value(QStringLiteral("privacy.globalprivacycontrol.enabled")).toBool(false) == true);
  CHECK(etpStd.value(QStringLiteral("layout.css.font-visibility.standard")).toInt() == 2);
  CHECK(etpStd.value(QStringLiteral("layout.css.font-visibility.private")).toInt() == 1);
  CHECK(etpStd.value(QStringLiteral("webgl.enable-debug-renderer-info")).toBool(false) == true);
  CHECK(etpStd.value(QStringLiteral("privacy.baselineFingerprintingProtection")).toBool(false) == true);
  CHECK(etpStd.value(QStringLiteral("privacy.resistFingerprinting")).toBool(true) == false);
  CHECK(etpStd.value(QStringLiteral("privacy.resistFingerprinting.letterboxing")).toBool(true) == false);

  {
    QSettings prefs(iniPath, QSettings::IniFormat);
    prefs.setValue(QStringLiteral("privacy/etpMode"), QStringLiteral("strict"));
    prefs.setValue(QStringLiteral("privacy/httpsOnlyMode"), QStringLiteral("all"));
    prefs.setValue(QStringLiteral("privacy/globalPrivacyControl"), false);
    prefs.sync();
  }
  const QJsonObject etpStrict = GeckoHostProcess::livePreferencesFor(iniPath, &appPrefs, false);
  CHECK(etpStrict.value(QStringLiteral("browser.contentblocking.category")).toString() == QLatin1String("strict"));
  CHECK(etpStrict.value(QStringLiteral("privacy.trackingprotection.enabled")).toBool(false) == true);
  CHECK(etpStrict.value(QStringLiteral("privacy.trackingprotection.socialtracking.enabled")).toBool(false) == true);
  CHECK(etpStrict.value(QStringLiteral("privacy.trackingprotection.emailtracking.enabled")).toBool(false) == true);
  CHECK(etpStrict.value(QStringLiteral("privacy.annotate_channels.strict_list.enabled")).toBool(false) == true);
  CHECK(etpStrict.value(QStringLiteral("privacy.query_stripping.enabled")).toBool(false) == true);
  CHECK(etpStrict.value(QStringLiteral("privacy.bounceTrackingProtection.mode")).toInt() == 1);
  CHECK(etpStrict.value(QStringLiteral("network.http.referer.disallowCrossSiteRelaxingDefault")).toBool(false) == true);
  CHECK(etpStrict.value(QStringLiteral("dom.security.https_only_mode")).toBool(false) == true);
  CHECK(etpStrict.value(QStringLiteral("dom.security.https_only_mode_pbm")).toBool(false) == true);
  CHECK(etpStrict.value(QStringLiteral("privacy.globalprivacycontrol.enabled")).toBool(true) == false);
  CHECK(etpStrict.value(QStringLiteral("layout.css.font-visibility.standard")).toInt() == 1);
  CHECK(etpStrict.value(QStringLiteral("webgl.enable-debug-renderer-info")).toBool(false) == true);
  CHECK(etpStrict.value(QStringLiteral("privacy.resistFingerprinting")).toBool(true) == false);
  const QByteArray strictUserJs = GeckoHostProcess::buildUserJs(policy, iniPath, &appPrefs, false);
  CHECK(strictUserJs.contains("user_pref(\"browser.contentblocking.category\", \"strict\");"));
  CHECK(strictUserJs.contains("user_pref(\"privacy.bounceTrackingProtection.mode\", 1);"));
  CHECK(strictUserJs.contains("user_pref(\"dom.security.https_only_mode\", true);"));
  CHECK(strictUserJs.contains("user_pref(\"layout.css.font-visibility.standard\", 1);"));
  CHECK(strictUserJs.contains("user_pref(\"webgl.enable-debug-renderer-info\", true);"));

  {
    QSettings prefs(iniPath, QSettings::IniFormat);
    prefs.setValue(QStringLiteral("privacy/etpMode"), QStringLiteral("custom"));
    prefs.setValue(QStringLiteral("privacy/etpCustomTrackers"), QStringLiteral("off"));
    prefs.setValue(QStringLiteral("privacy/etpCustomCryptominers"), false);
    prefs.setValue(QStringLiteral("privacy/etpCustomKnownFingerprinters"), true);
    prefs.setValue(QStringLiteral("privacy/etpCustomSuspectedFingerprinters"), QStringLiteral("off"));
    prefs.setValue(QStringLiteral("privacy/resistFingerprinting"), true);
    prefs.sync();
  }
  const QJsonObject etpCustom = GeckoHostProcess::livePreferencesFor(iniPath, &appPrefs, false);
  CHECK(etpCustom.value(QStringLiteral("browser.contentblocking.category")).toString() == QLatin1String("custom"));
  CHECK(etpCustom.value(QStringLiteral("privacy.trackingprotection.enabled")).toBool(true) == false);
  CHECK(etpCustom.value(QStringLiteral("privacy.trackingprotection.pbmode.enabled")).toBool(true) == false);
  CHECK(etpCustom.value(QStringLiteral("privacy.trackingprotection.cryptomining.enabled")).toBool(true) == false);
  CHECK(etpCustom.value(QStringLiteral("privacy.trackingprotection.fingerprinting.enabled")).toBool(false) == true);
  CHECK(etpCustom.value(QStringLiteral("privacy.fingerprintingProtection.pbmode")).toBool(true) == false);
  CHECK(etpCustom.value(QStringLiteral("privacy.resistFingerprinting")).toBool(false) == true);
  CHECK(etpCustom.value(QStringLiteral("privacy.resistFingerprinting.letterboxing")).toBool(false) == true);
  CHECK(etpCustom.value(QStringLiteral("layout.css.font-visibility.standard")).toInt() == 1);
  CHECK(etpCustom.value(QStringLiteral("webgl.enable-debug-renderer-info")).toBool(false) == true);

  std::cout << "PASS Gecko user.js preference projection & proxy/DoH/ETP validation" << std::endl;
}

void checkPersistentProfile(const QString &base, const Paths &paths) {
  const QString profile = base + QStringLiteral("/kept-profile");
  const QString log = base + QStringLiteral("/host.log");
  GeckoSession::Config config = sessionConfig(paths);
  config.profileDirectory = profile;
  config.logFile = log;
  QString error;
  {
    GeckoSession session;
    if (!session.start(config, &error)) std::cout << error.toStdString() << std::endl;
    CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }));
    CHECK(modeOf(profile) == 0700 && modeOf(log) == 0600 && modeOf(profile + QStringLiteral("/user.js")) == 0600);
    QFile userJs(profile + QStringLiteral("/user.js"));
    CHECK(userJs.open(QIODevice::ReadOnly));
    const QByteArray content = userJs.readAll();
    CHECK(content.startsWith(GeckoHostProcess::kUserJsMarker) && content.contains("browser.policies.alternatePath"));
    QFile report(profile + QStringLiteral("/fake-host-report.json"));
    CHECK(waitUntil([&] { return report.exists(); }) && report.open(QIODevice::ReadOnly));
    CHECK(QJsonDocument::fromJson(report.readAll()).object().value("arguments").toArray().contains(profile));
    const QString run = session.runDirectory();
    CHECK(QFileInfo(run).isDir() && !run.startsWith(profile));
    result(session.shutdown());
    session.stopHost(3000);
    CHECK(!QFileInfo::exists(run) && QFileInfo(profile + QStringLiteral("/user.js")).isFile());
    CHECK(QDir(paths.runtimeRoot).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
  }
  // Reused at the next launch: nothing of it is removed.
  CHECK(writeFile(profile + QStringLiteral("/kept.txt"), "user data", kFileMode));
  {
    GeckoSession session;
    CHECK(session.start(config, &error));
    CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }));
    result(session.shutdown());
    session.stopHost(3000);
  }
  CHECK(QFileInfo(profile + QStringLiteral("/kept.txt")).isFile());

  // A user.js DaliNira did not write stays as it is; the launch is refused.
  QFile ours(profile + QStringLiteral("/user.js"));
  CHECK(ours.open(QIODevice::ReadOnly));
  const QByteArray oursContent = ours.readAll();
  ours.close();
  const QByteArray foreign = "user_pref(\"someone.else\", true);\n";
  CHECK(writeFile(profile + QStringLiteral("/user.js"), foreign, QFile::ReadOwner | QFile::WriteOwner));
  {
    GeckoSession session;
    CHECK(!session.start(config, &error) && error.contains(QStringLiteral("not written by DaliNira")));
    QFile kept(profile + QStringLiteral("/user.js"));
    CHECK(kept.open(QIODevice::ReadOnly) && kept.readAll() == foreign);
  }
  CHECK(writeFile(profile + QStringLiteral("/user.js"), oursContent, QFile::ReadOwner | QFile::WriteOwner));

  // A profile another Gecko holds (its lock on .parentlock) is not started.
  {
    QProcess holder;
    holder.setProgram(QCoreApplication::applicationFilePath());
    holder.setArguments({QStringLiteral("--hold-lock"), profile + QStringLiteral("/.parentlock")});
    holder.start();
    CHECK(holder.waitForStarted(5000) && holder.waitForReadyRead(5000) && holder.readLine().trimmed() == "locked");
    GeckoSession session;
    CHECK(!session.start(config, &error) && error.contains(QStringLiteral("in use")));
    holder.kill();
    holder.waitForFinished(5000);
  }
  // A profile others could read is refused.
  CHECK(::chmod(QFile::encodeName(profile).constData(), 0755) == 0);
  {
    GeckoSession session;
    CHECK(!session.start(config, &error) && error.contains(QStringLiteral("not a private directory")));
  }
  CHECK(::chmod(QFile::encodeName(profile).constData(), 0700) == 0);
  CHECK(QDir(paths.runtimeRoot).entryList(QDir::NoDotAndDotDot | QDir::AllEntries).isEmpty());
  std::cout << "PASS persistent profile" << std::endl;
}

// The host never outlives its parent: a helper process starts a session and
// is killed.
void checkOrphanPrevention(const QString &base, const Paths &paths) {
  const QString report = base + QStringLiteral("/orphan.txt");
  QProcess parent;
  parent.setProgram(QCoreApplication::applicationFilePath());
  parent.setArguments({QStringLiteral("--orphan-parent"), paths.gre, paths.runtimeRoot, paths.ipcRoot, report});
  parent.setProcessChannelMode(QProcess::ForwardedChannels);
  parent.start();
  CHECK(parent.waitForStarted(5000));
  CHECK(waitUntil([&] { return QFileInfo(report).size() > 0; }, 15000));
  QFile file(report);
  CHECK(file.open(QIODevice::ReadOnly));
  QList<qint64> tree;
  for (const QByteArray &pid : file.readAll().trimmed().split(' ')) tree.append(pid.toLongLong());
  CHECK(tree.size() >= 2);
  for (const qint64 pid : tree) CHECK(alive(pid));
  CHECK(::kill(static_cast<pid_t>(parent.processId()), SIGKILL) == 0);
  CHECK(parent.waitForFinished(5000));
  for (const qint64 pid : tree) CHECK(waitUntil([&] { return !alive(pid); }));
  std::cout << "PASS host and content die with a killed parent" << std::endl;
}

void checkPrivacyDataProtocol(const QString &base) {
  const QString tabId = QStringLiteral("tab-") + QString(32, QLatin1Char('a'));
  const auto validEvent = [&](const QString &session, qint64 seq) {
    return QJsonObject{{"type", "tracker-blocked"}, {"tabId", tabId}, {"site", "example.com"},
                       {"category", "trackers"}, {"count", 2}, {"sessionId", session}, {"sequence", seq}};
  };

  // Without privacy-data-v1 negotiation, tracker-blocked MUST terminate the session.
  {
    IpcFixture f(base + QStringLiteral("/no-feature"));
    f.server.setNetworkFilterEnabled(true);
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    hello.insert("features", QJsonArray{"privacy-controls-v1"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(f.server.supportsPrivacyControls() && !f.server.supportsPrivacyData());
    CHECK(!welcome.value("features").toArray().contains(QStringLiteral("privacy-data-v1")));
    client.send(validEvent(welcome.value("sessionId").toString(), 1));
    CHECK(f.closed("invalid tracker-blocked event"));
  }

  // With privacy-data-v1 negotiated, valid tracker-blocked passes; malformed events end the session.
  {
    IpcFixture f(base + QStringLiteral("/valid"));
    f.server.setNetworkFilterEnabled(true);
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    hello.insert("features", QJsonArray{"privacy-controls-v1", "privacy-data-v1"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    CHECK(f.server.supportsPrivacyData());
    CHECK(welcome.value("features").toArray().contains(QStringLiteral("privacy-data-v1")));
    int received = 0;
    QObject::connect(&f.server, &GeckoIpcServer::messageReceived, [&](const QJsonObject &m) {
      if (m.value("type") == QLatin1String("tracker-blocked")) ++received;
    });
    client.send(validEvent(welcome.value("sessionId").toString(), 1));
    CHECK(waitUntil([&] { return received == 1; }) && f.closedReason.isEmpty());
  }

  const auto expectInvalid = [&](const char *name, const std::function<void(QJsonObject &)> &mutate) {
    IpcFixture f(base + QStringLiteral("/bad-") + QString::fromLatin1(name));
    f.server.setNetworkFilterEnabled(true);
    IpcClient client(f.server.socketPath());
    QJsonObject hello = f.hello();
    hello.insert("features", QJsonArray{"privacy-controls-v1", "privacy-data-v1"});
    client.send(hello);
    const QJsonObject welcome = client.next();
    QJsonObject ev = validEvent(welcome.value("sessionId").toString(), 1);
    mutate(ev);
    client.send(ev);
    CHECK(f.closed("invalid tracker-blocked event"));
  };
  expectInvalid("category", [](QJsonObject &e) { e.insert("category", "ublock"); });
  expectInvalid("count-zero", [](QJsonObject &e) { e.insert("count", 0); });
  expectInvalid("count-huge", [](QJsonObject &e) { e.insert("count", 1001); });
  expectInvalid("full-url", [](QJsonObject &e) { e.insert("site", "https://example.com/secret"); });
  expectInvalid("extra-key", [](QJsonObject &e) { e.insert("extra", true); });
  std::cout << "PASS privacy-data-v1 IPC schema & strict validation" << std::endl;
}

// Isolated headless smoke test against the real validated Gecko 153.7.0 runtime
// in a 100% temporary profile (never touches any real user profile).
int runRealGeckoPrivacySmoke(const QString &base) {
  QStringList problems;
  const GeckoRuntimePaths devPaths = GeckoRuntime::developmentPaths();
  if (!GeckoRuntime::validate(devPaths, &problems).isValid()) {
    std::cout << "SKIP real Gecko privacy smoke: " << problems.join(QStringLiteral("; ")).toStdString() << std::endl;
    return 2;
  }
  GeckoSession session;
  GeckoSession::Config cfg;
  cfg.runtime = devPaths;
  cfg.runtimeRoot = makePrivateDirectory(base + QStringLiteral("/rt"));
  cfg.ipcRoot = makePrivateDirectory(base + QStringLiteral("/ipc"));
  cfg.profileDirectory = makePrivateDirectory(base + QStringLiteral("/prof"));
  cfg.logFile = base + QStringLiteral("/gecko-host.log");
  cfg.display = GeckoHostProcess::Display::Headless;
  cfg.networkFilter = true;
  cfg.multiWindow = true;
  QString error;
  if (!session.start(cfg, &error)) {
    std::cout << "[FAIL] real Gecko start: " << error.toStdString() << std::endl;
    return 1;
  }
  CHECK(waitUntil([&] { return session.state() == GeckoSession::State::Ready; }, 30000));
  CHECK(waitUntil([&] {
    return !session.views().isEmpty() && !session.views().first()->documentId().isEmpty();
  }, 15000));
  CHECK(session.supportsPrivacyControls() && session.supportsPrivacySiteOverrides() && session.supportsPrivacyData());

  // 1. Real QuotaManager + Cookies + cache2 measurement
  const QJsonObject usageReply = result(session.submit(QStringLiteral("get_site_data_usage"), {}, 20000));
  const QJsonObject usage = usageReply.value(QStringLiteral("data")).toObject();
  CHECK(usage.contains(QStringLiteral("totalSiteBytes")) && usage.contains(QStringLiteral("totalCookies")) &&
        usage.contains(QStringLiteral("cacheAvailable")) && usage.value(QStringLiteral("sites")).isArray());
  std::cout << "INFO real Gecko usage: quotaAvailable=" << usage.value("quotaAvailable").toBool()
            << " cacheAvailable=" << usage.value("cacheAvailable").toBool()
            << " cacheBytes=" << usage.value("cacheBytes").toInteger()
            << " totalSiteBytes=" << usage.value("totalSiteBytes").toInteger()
            << " totalCookies=" << usage.value("totalCookies").toInt() << std::endl;

  // 2. Real profile-wide clearing (time-range + all) via Services.clearData
  const QJsonObject clearRange = result(session.submit(
      QStringLiteral("clear_browsing_data"),
      {{"cookies", true}, {"siteData", true}, {"cache", true}, {"timeRange", "hour"}}, 30000));
  CHECK(clearRange.value(QStringLiteral("data")).toObject().value(QStringLiteral("cleared")).toBool());
  CHECK(clearRange.value(QStringLiteral("data")).toObject().value(QStringLiteral("failedFlags")).toInt(-1) == 0);
  CHECK(clearRange.value(QStringLiteral("data")).toObject().value(QStringLiteral("cacheClearedAll")).toBool());

  const QJsonObject clearAll = result(session.submit(
      QStringLiteral("clear_browsing_data"),
      {{"cookies", true}, {"siteData", false}, {"cache", true}, {"timeRange", "all"}}, 30000));
  CHECK(clearAll.value(QStringLiteral("data")).toObject().value(QStringLiteral("cleared")).toBool());
  CHECK(clearAll.value(QStringLiteral("data")).toObject().value(QStringLiteral("failedFlags")).toInt(-1) == 0);

  // 3. Real site-scoped clearing via Services.clearData.deleteDataFromSite
  const QJsonObject clearSite = result(session.submit(
      QStringLiteral("clear_site_data"),
      {{"site", "example.com"}, {"cookies", true}, {"siteData", true}, {"cache", false}}, 15000));
  CHECK(clearSite.value(QStringLiteral("data")).toObject().value(QStringLiteral("cleared")).toBool());
  CHECK(clearSite.value(QStringLiteral("data")).toObject().value(QStringLiteral("site")).toString() ==
        QLatin1String("example.com"));

  // 4. Invalid arguments rejected cleanly by the real host without crashing the session
  const QJsonObject badClear = result(
      session.submit(QStringLiteral("clear_browsing_data"),
                     {{"cookies", false}, {"siteData", false}, {"cache", false}, {"timeRange", "all"}}, 5000),
      QStringLiteral("rejected"));
  CHECK(badClear.value(QStringLiteral("code")).toString() == QLatin1String("invalid-argument"));

  // 5. Real Gecko 153.7.0 acceptance of tiered anti-fingerprinting overrides & live preferences
  const QJsonObject fpStdReply = result(session.submit(
      QStringLiteral("set_privacy_policy"),
      {{"fingerprinting", true}, {"exemptSites", QJsonArray{QStringLiteral("trusted.example.com")}},
       {"strictSites", QJsonArray{}}, {"cookieBlockSites", QJsonArray{}}, {"cookieAllowSites", QJsonArray{}},
       {"scriptBlockSites", QJsonArray{}}, {"scriptAllowSites", QJsonArray{}}, {"cookieDefaultSites", QJsonArray{}},
       {"trackingAllowSites", QJsonArray{}}, {"httpsExemptSites", QJsonArray{}}, {"fpProfile", "standard"},
       {"hideCookieNotices", true}, {"cookieNoticeExemptSites", QJsonArray{}}},
      10000));
  CHECK(fpStdReply.value(QStringLiteral("data")).toObject().value(QStringLiteral("fpProfile")).toString() ==
        QLatin1String("standard"));

  const QJsonObject fpStrictReply = result(session.submit(
      QStringLiteral("set_privacy_policy"),
      {{"fingerprinting", true}, {"exemptSites", QJsonArray{QStringLiteral("trusted.example.com")}},
       {"strictSites", QJsonArray{}}, {"cookieBlockSites", QJsonArray{}}, {"cookieAllowSites", QJsonArray{}},
       {"scriptBlockSites", QJsonArray{}}, {"scriptAllowSites", QJsonArray{}}, {"cookieDefaultSites", QJsonArray{}},
       {"trackingAllowSites", QJsonArray{}}, {"httpsExemptSites", QJsonArray{}}, {"fpProfile", "strict"},
       {"hideCookieNotices", true}, {"cookieNoticeExemptSites", QJsonArray{}}},
      10000));
  CHECK(fpStrictReply.value(QStringLiteral("data")).toObject().value(QStringLiteral("fpProfile")).toString() ==
        QLatin1String("strict"));

  const QJsonObject liveFpPrefs = result(session.submit(
      QStringLiteral("set_preferences"),
      {{"prefs", QJsonObject{
           {"layout.css.font-visibility.standard", 1},
           {"layout.css.font-visibility.private", 1},
           {"layout.css.font-visibility.trackingprotection", 1},
           {"webgl.enable-debug-renderer-info", false},
           {"privacy.baselineFingerprintingProtection", true},
           {"privacy.resistFingerprinting", false},
           {"privacy.resistFingerprinting.letterboxing", false},
       }}},
      10000));
  CHECK(liveFpPrefs.value(QStringLiteral("data")).toObject().value(QStringLiteral("applied")).toInt() == 7);

  result(session.shutdown(true, session.documentSnapshot()));
  const QJsonObject stopInfo = session.stopHost(10000);
  CHECK(stopInfo.value(QStringLiteral("leftoversKilled")).toArray().isEmpty());
  std::cout << "PASS real Gecko 153.7.0 headless privacy-data-v1 + anti-fingerprinting verification" << std::endl;
  return 0;
}

int orphanParent(const QStringList &args) {
  GeckoSession session;
  Paths paths{args.at(0), args.at(1), args.at(2)};
  startReady(session, paths);
  QStringList tree{QString::number(session.hostPid())};
  for (const auto &process : session.hostProcesses()) tree.append(QString::number(process.pid));
  QFile file(args.at(3));
  CHECK(file.open(QIODevice::WriteOnly));
  file.write(tree.join(QLatin1Char(' ')).toLatin1());
  file.close();
  for (;;) QThread::sleep(1);  // until killed
}

}  // namespace

// Bundled standard fonts: the decision, the fontconfig file and the host
// environment. Temp directories only; no host is launched.
void checkStandardFonts(const QString &base) {
  using Host = GeckoHostProcess;
  const auto writeFile = [](const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly));
    CHECK(f.write(data) == data.size());
  };
  const auto makeBundle = [&](const QString &root, bool withSecondFile) {
    const QString hash(64, QLatin1Char('0'));
    writeFile(root + QStringLiteral("/fonts/noto/A.ttf"), "a");
    QByteArray manifest = hash.toUtf8() + "  fonts/noto/A.ttf\n";
    if (withSecondFile) {
      writeFile(root + QStringLiteral("/fonts/liberation/B.ttf"), "b");
      manifest += hash.toUtf8() + "  fonts/liberation/B.ttf\n";
    }
    writeFile(root + QStringLiteral("/MANIFEST.sha256"), manifest);
    writeFile(root + QStringLiteral("/fonts.conf.in"),
              "<?xml version=\"1.0\"?>\n<fontconfig>\n<dir>@DALINIRA_STANDARD_FONTS_DIR@</dir>\n"
              "<cachedir>@DALINIRA_STANDARD_FONTS_CACHE@</cachedir>\n</fontconfig>\n");
  };
  const auto makeRun = [&](const QString &name) {
    return makePrivateDirectory(base + QLatin1Char('/') + name);
  };
  QProcessEnvironment system;
  system.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin"));
  system.insert(QStringLiteral("FONTCONFIG_FILE"), QStringLiteral("/home/u/fonts.conf"));
  system.insert(QStringLiteral("XDG_DATA_DIRS"), QStringLiteral("/home/u/share"));
  const QString root = base + QStringLiteral("/bundle");
  makeBundle(root, true);
  GeckoValidatedRuntime runtime;
  runtime.hostApplicationDirectory = QStringLiteral("/gre/app");
  using Inputs = dalinira::privacy::StandardFontsInputs;
  const auto in = [](bool rfp, const QString &etp, bool kati, bool siki) {
    Inputs i;
    i.resistFingerprinting = rfp;
    i.etpMode = etp;
    i.katiFonts = kati;
    i.sikiFonts = siki;
    return i;
  };
  const Inputs katiOn = in(true, QStringLiteral("standard"), true, false);

  // Off: nothing changes; today's inheritance of FONTCONFIG_FILE stays.
  {
    const QString run = makeRun(QStringLiteral("run-off"));
    const auto r = Host::prepareStandardFonts(root, run, in(true, QStringLiteral("strict"), false, true));
    CHECK(r.state == Host::StandardFontsState::Off);
    CHECK(r.confFile.isEmpty());
    CHECK(!QFileInfo::exists(run + QStringLiteral("/fontconfig")));
    Host::Config config;
    config.runtime = runtime;
    config.display = Host::Display::Headless;
    config.standardFontsRoot = root;
    config.standardFontsConfFile = r.confFile;
    QString error;
    const auto env = Host::environmentFor(system, config, run + QStringLiteral("/home"), &error);
    CHECK(env.value(QStringLiteral("FONTCONFIG_FILE")) == QLatin1String("/home/u/fonts.conf"));
    CHECK(!env.contains(QStringLiteral("XDG_DATA_DIRS")));
  }
  // Both switches on, but Standard ETP with Katı off: an unsupported mode.
  {
    const QString run = makeRun(QStringLiteral("run-notstrict"));
    const auto r = Host::prepareStandardFonts(root, run, in(false, QStringLiteral("standard"), true, true));
    CHECK(r.state == Host::StandardFontsState::UnavailableUnsupportedMode);
    CHECK(r.confFile.isEmpty());
    CHECK(!QFileInfo::exists(run + QStringLiteral("/fontconfig")));
  }
  // Active.
  {
    const QString run = makeRun(QStringLiteral("run-active"));
    const auto r = Host::prepareStandardFonts(root, run, katiOn);
    CHECK(r.state == Host::StandardFontsState::Active);
    CHECK(r.confFile == run + QStringLiteral("/fontconfig/fonts.conf"));
    struct stat st {};
    CHECK(::stat(QFile::encodeName(r.confFile).constData(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(::stat(QFile::encodeName(run + QStringLiteral("/fontconfig")).constData(), &st) == 0 &&
          (st.st_mode & 0777) == 0700);
    CHECK(::stat(QFile::encodeName(run + QStringLiteral("/fontconfig/cache")).constData(), &st) == 0 &&
          (st.st_mode & 0777) == 0700);
    QFile f(r.confFile);
    CHECK(f.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(f.readAll());
    CHECK(text.contains(QStringLiteral("<dir>%1/fonts</dir>").arg(root)));
    CHECK(text.contains(QStringLiteral("<cachedir>%1/fontconfig/cache</cachedir>").arg(run)));
    CHECK(!text.contains(QLatin1Char('@')));
    QXmlStreamReader xml(text);
    while (!xml.atEnd()) xml.readNext();
    CHECK(!xml.hasError());
    Host::Config config;
    config.runtime = runtime;
    config.display = Host::Display::Headless;
    config.standardFontsRoot = root;
    config.standardFontsConfFile = r.confFile;
    QString error;
    QProcessEnvironment withPath = system;
    withPath.insert(QStringLiteral("FONTCONFIG_PATH"), QStringLiteral("/etc/fonts"));
    const auto env = Host::environmentFor(withPath, config, run + QStringLiteral("/home"), &error);
    CHECK(env.value(QStringLiteral("FONTCONFIG_FILE")) == r.confFile);
    CHECK(env.value(QStringLiteral("XDG_DATA_DIRS")).startsWith(root + QLatin1Char(':')));
    CHECK(!env.contains(QStringLiteral("FONTCONFIG_PATH")));
  }
  // Missing manifest entry, missing template, relative root, empty root.
  {
    const QString broken = base + QStringLiteral("/bundle-broken");
    makeBundle(broken, true);
    CHECK(QFile::remove(broken + QStringLiteral("/fonts/liberation/B.ttf")));
    const QString run = makeRun(QStringLiteral("run-broken"));
    const auto r = Host::prepareStandardFonts(broken, run, katiOn);
    CHECK(r.state == Host::StandardFontsState::UnavailableBundleMissing);
    CHECK(r.confFile.isEmpty());
    CHECK(!QFileInfo::exists(run + QStringLiteral("/fontconfig/fonts.conf")));
    Host::Config config;
    config.runtime = runtime;
    config.display = Host::Display::Headless;
    config.standardFontsRoot = broken;
    config.standardFontsConfFile = r.confFile;
    QString error;
    const auto env = Host::environmentFor(QProcessEnvironment(), config, run + QStringLiteral("/home"), &error);
    CHECK(!env.contains(QStringLiteral("FONTCONFIG_FILE")));
    CHECK(!env.contains(QStringLiteral("XDG_DATA_DIRS")));
    const QString noTemplate = base + QStringLiteral("/bundle-notemplate");
    makeBundle(noTemplate, false);
    CHECK(QFile::remove(noTemplate + QStringLiteral("/fonts.conf.in")));
    CHECK(Host::prepareStandardFonts(noTemplate, makeRun(QStringLiteral("run-nt")), katiOn).state ==
          Host::StandardFontsState::UnavailableBundleMissing);
    CHECK(Host::prepareStandardFonts(QString(), makeRun(QStringLiteral("run-empty")), katiOn).state ==
          Host::StandardFontsState::UnavailableBundleMissing);
    CHECK(Host::prepareStandardFonts(QStringLiteral("bundle"), makeRun(QStringLiteral("run-rel")), katiOn).state ==
          Host::StandardFontsState::UnavailableBundleMissing);
  }
  // XML-special characters in the paths are escaped.
  {
    const QString odd = base + QStringLiteral("/b&u<n>\"d'le");
    makeBundle(odd, false);
    const QString run = makeRun(QStringLiteral("run-odd"));
    const auto r = Host::prepareStandardFonts(odd, run, katiOn);
    CHECK(r.state == Host::StandardFontsState::Active);
    QFile f(r.confFile);
    CHECK(f.open(QIODevice::ReadOnly));
    const QString text = QString::fromUtf8(f.readAll());
    CHECK(text.contains(QStringLiteral("b&amp;u&lt;n&gt;&quot;d&apos;le/fonts</dir>")));
    CHECK(!text.contains(QStringLiteral("b&u")));
    QXmlStreamReader xml(text);
    QString dirText;
    while (!xml.atEnd()) {
      if (xml.readNext() == QXmlStreamReader::StartElement && xml.name() == QLatin1String("dir"))
        dirText = xml.readElementText();
    }
    CHECK(!xml.hasError());
    CHECK(dirText == odd + QStringLiteral("/fonts"));
  }
  // The whole decision table: Katı (RFP) on/off x ETP standard/strict/custom x
  // Katı switch x Sıkı switch x bundle usable/broken -> state and host environment.
  {
    const QString broken = base + QStringLiteral("/bundle-table-broken");
    makeBundle(broken, true);
    CHECK(QFile::remove(broken + QStringLiteral("/fonts/liberation/B.ttf")));
    int rows = 0, activeRows = 0;
    for (const bool rfp : {false, true})
      for (const QString &etp : {QStringLiteral("standard"), QStringLiteral("strict"), QStringLiteral("custom")})
        for (const bool kati : {false, true})
          for (const bool siki : {false, true})
            for (const bool bundleOk : {true, false}) {
              // Expected, spelled out per mode.
              Host::StandardFontsState expected;
              if (rfp) {  // Katı governs, whatever the ETP mode and the Sıkı switch.
                expected = !kati ? Host::StandardFontsState::Off
                         : bundleOk ? Host::StandardFontsState::Active : Host::StandardFontsState::UnavailableBundleMissing;
              } else if (etp == QLatin1String("strict")) {  // Sıkı governs; the Katı switch is ignored.
                expected = !siki ? Host::StandardFontsState::Off
                         : bundleOk ? Host::StandardFontsState::Active : Host::StandardFontsState::UnavailableBundleMissing;
              } else {  // Standard / Custom without Katı: never applied.
                expected = Host::StandardFontsState::UnavailableUnsupportedMode;
              }
              const QString bundle = bundleOk ? root : broken;
              const QString run = makeRun(QStringLiteral("run-table-%1").arg(rows));
              const auto r = Host::prepareStandardFonts(bundle, run, in(rfp, etp, kati, siki));
              if (r.state != expected) {
                std::cerr << "decision row rfp=" << rfp << " etp=" << etp.toStdString() << " kati=" << kati
                          << " siki=" << siki << " bundleOk=" << bundleOk << ": got "
                          << Host::standardFontsStateName(r.state).toStdString() << std::endl;
              }
              CHECK(r.state == expected);
              CHECK(r.root == bundle);
              Host::Config config;
              config.runtime = runtime;
              config.display = Host::Display::Headless;
              config.standardFontsRoot = bundle;
              config.standardFontsConfFile = r.confFile;
              QString error;
              const auto env = Host::environmentFor(system, config, run + QStringLiteral("/home"), &error);
              if (expected == Host::StandardFontsState::Active) {
                ++activeRows;
                CHECK(r.confFile == run + QStringLiteral("/fontconfig/fonts.conf") && QFileInfo(r.confFile).isFile());
                CHECK(env.value(QStringLiteral("FONTCONFIG_FILE")) == r.confFile);
                CHECK(env.value(QStringLiteral("XDG_DATA_DIRS")) == bundle + QStringLiteral(":/usr/local/share:/usr/share"));
              } else {
                CHECK(r.confFile.isEmpty());
                CHECK(!QFileInfo::exists(run + QStringLiteral("/fontconfig/fonts.conf")));
                CHECK(env.value(QStringLiteral("FONTCONFIG_FILE")) == QLatin1String("/home/u/fonts.conf"));
                CHECK(!env.contains(QStringLiteral("XDG_DATA_DIRS")));
              }
              ++rows;
            }
    CHECK(rows == 48 && activeRows == 8);  // Katı: 3 ETP modes x Sıkı switch; Sıkı: Katı switch
  }
  // The inputs start() reads: defaults where a key was never stored, explicit
  // values (and the Phase-3 legacy key) kept, nothing written back.
  {
    namespace privacy = dalinira::privacy;
    CHECK(privacy::defaultEtpMode() == QLatin1String("strict"));
    const QString appIni = base + QStringLiteral("/inputs-app.ini");
    const QSettings appPrefs(appIni, QSettings::IniFormat);
    const auto writeIni = [&](const QString &name, const QList<QPair<QString, QVariant>> &values) {
      const QString path = base + QStringLiteral("/inputs-") + name + QStringLiteral(".ini");
      {
        QSettings prefs(path, QSettings::IniFormat);
        prefs.clear();
        // An unrelated key: the file exists, the privacy keys are absent.
        prefs.setValue(QStringLiteral("content/javascriptEnabled"), true);
        for (const auto &kv : values) prefs.setValue(kv.first, kv.second);
        prefs.sync();
      }
      return path;
    };
    const auto bytes = [](const QString &path) {
      QFile f(path);
      return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const auto decide = [&](const QString &ini, const QString &runName) {
      const QByteArray before = bytes(ini);
      const Inputs inputs = Host::standardFontsInputsFor(ini);
      const auto r = Host::prepareStandardFonts(root, makeRun(runName), inputs);
      const QJsonObject live = Host::livePreferencesFor(ini, &appPrefs, false);
      CHECK(live.value(QStringLiteral("browser.contentblocking.category")).toString() == inputs.etpMode);
      CHECK(live.value(QStringLiteral("privacy.resistFingerprinting")).toBool() == inputs.resistFingerprinting);
      CHECK(bytes(ini) == before);  // reading never stores a default
      return std::make_pair(inputs, r.state);
    };
    // Fresh profile: ETP strict, Katı off, Katı fonts on, Sıkı fonts off -> Off (Sıkı governs, switch off).
    {
      const auto [inputs, state] = decide(writeIni(QStringLiteral("fresh"), {}), QStringLiteral("run-in-fresh"));
      CHECK(inputs.etpMode == QLatin1String("strict") && !inputs.resistFingerprinting && inputs.katiFonts && !inputs.sikiFonts);
      CHECK(privacy::standardFontsMode(inputs) == privacy::StandardFontsMode::Siki);
      CHECK(state == Host::StandardFontsState::Off);
      const QJsonObject live = Host::livePreferencesFor(base + QStringLiteral("/inputs-fresh.ini"), &appPrefs, false);
      CHECK(live.value(QStringLiteral("privacy.trackingprotection.fingerprinting.enabled")).toBool());
      CHECK(live.value(QStringLiteral("privacy.fingerprintingProtection.pbmode")).toBool());
      CHECK(!live.value(QStringLiteral("privacy.resistFingerprinting.letterboxing")).toBool(true));
    }
    // Katı turned on for the first time (no font choice stored) -> Katı fonts on -> Active.
    {
      const auto [inputs, state] = decide(writeIni(QStringLiteral("kati-first"), {{privacy::resistFingerprintingKey(), true}}),
                                          QStringLiteral("run-in-kati-first"));
      CHECK(inputs.katiFonts && state == Host::StandardFontsState::Active);
    }
    // Legacy privacy/standardFonts=false: the user's explicit Katı choice stays off.
    {
      const QString ini = writeIni(QStringLiteral("legacy-off"), {{privacy::resistFingerprintingKey(), true},
                                                                  {privacy::legacyStandardFontsKey(), false}});
      const auto [inputs, state] = decide(ini, QStringLiteral("run-in-legacy-off"));
      CHECK(!inputs.katiFonts && state == Host::StandardFontsState::Off);
      const QSettings check(ini, QSettings::IniFormat);
      CHECK(check.value(privacy::legacyStandardFontsKey()).toBool() == false && !check.contains(privacy::standardFontsKatiKey()));
    }
    // Legacy true -> on; an explicit Katı key wins over the legacy one.
    {
      const auto [a, sa] = decide(writeIni(QStringLiteral("legacy-on"), {{privacy::resistFingerprintingKey(), true},
                                                                         {privacy::legacyStandardFontsKey(), true}}),
                                  QStringLiteral("run-in-legacy-on"));
      CHECK(a.katiFonts && sa == Host::StandardFontsState::Active);
      const auto [b, sb] = decide(writeIni(QStringLiteral("legacy-overridden"), {{privacy::resistFingerprintingKey(), true},
                                                                                 {privacy::legacyStandardFontsKey(), true},
                                                                                 {privacy::standardFontsKatiKey(), false}}),
                                  QStringLiteral("run-in-legacy-overridden"));
      CHECK(!b.katiFonts && sb == Host::StandardFontsState::Off);
    }
    // Explicit stored ETP modes are never replaced by the new default.
    {
      const auto [a, sa] = decide(writeIni(QStringLiteral("etp-standard"), {{privacy::etpModeKey(), QStringLiteral("standard")},
                                                                            {privacy::standardFontsSikiKey(), true}}),
                                  QStringLiteral("run-in-etp-standard"));
      CHECK(a.etpMode == QLatin1String("standard") && sa == Host::StandardFontsState::UnavailableUnsupportedMode);
      const auto [b, sb] = decide(writeIni(QStringLiteral("etp-custom"), {{privacy::etpModeKey(), QStringLiteral("custom")}}),
                                  QStringLiteral("run-in-etp-custom"));
      CHECK(b.etpMode == QLatin1String("custom") && sb == Host::StandardFontsState::UnavailableUnsupportedMode);
      const auto [c, sc] = decide(writeIni(QStringLiteral("siki-on"), {{privacy::standardFontsSikiKey(), true}}),
                                  QStringLiteral("run-in-siki-on"));
      CHECK(c.etpMode == QLatin1String("strict") && c.sikiFonts && sc == Host::StandardFontsState::Active);
      const auto [d, sd] = decide(writeIni(QStringLiteral("etp-bogus"), {{privacy::etpModeKey(), QStringLiteral("bogus")}}),
                                  QStringLiteral("run-in-etp-bogus"));
      CHECK(d.etpMode == privacy::defaultEtpMode() && sd == Host::StandardFontsState::Off);
      const auto [e, se] = decide(writeIni(QStringLiteral("kati-explicit-off"), {{privacy::resistFingerprintingKey(), true},
                                                                                 {privacy::standardFontsKatiKey(), false},
                                                                                 {privacy::standardFontsSikiKey(), true}}),
                                  QStringLiteral("run-in-kati-explicit-off"));
      CHECK(!e.katiFonts && e.sikiFonts && se == Host::StandardFontsState::Off);
    }
  }
  CHECK(Host::standardFontsStateName(Host::StandardFontsState::Active) == QLatin1String("active"));
  CHECK(Host::standardFontsStateName(Host::StandardFontsState::UnavailableUnsupportedMode) ==
        QLatin1String("unavailable-unsupported-mode"));
  std::cout << "PASS bundled standard fonts decision table (48 rows), defaults/migration, fontconfig file and environment"
            << std::endl;
}

int main(int argc, char *argv[]) {
  qputenv("QT_QPA_PLATFORM", "offscreen");
  QApplication app(argc, argv);
  const QStringList args = app.arguments().mid(1);
  if (args.size() == 5 && args.first() == QLatin1String("--orphan-parent")) return orphanParent(args.mid(1));
  if (args.size() == 2 && args.first() == QLatin1String("--hold-lock")) {
    // Holds a write lock on the file, as a running Gecko holds .parentlock.
    const int fd = ::open(QFile::encodeName(args.at(1)).constData(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    struct flock lock {};
    lock.l_type = F_WRLCK;
    lock.l_whence = SEEK_SET;
    if (fd < 0 || ::fcntl(fd, F_SETLKW, &lock) != 0) return 2;
    std::cout << "locked" << std::endl;
    for (;;) ::pause();
  }

  QTemporaryDir root(QDir::tempPath() + QStringLiteral("/gc-XXXXXX"));
  CHECK(root.isValid());
  const QString base = QFileInfo(root.path()).canonicalFilePath();
  if (args == QStringList{QStringLiteral("--web-app-navigation-protocol")}) {
    checkWebAppNavigationProtocol(base);
    return 0;
  }
  if (args == QStringList{QStringLiteral("--web-app-identity-protocol")}) {
    checkWebAppProtocol(makePrivateDirectory(base + QStringLiteral("/webapp-tests")));
    return 0;
  }
  if (args == QStringList{QStringLiteral("--extension-action-protocol")}) {
    checkExtensionActionProtocol(makePrivateDirectory(base + QStringLiteral("/extension-action")));
    std::cout << "PASS extension tab and browser action protocol" << std::endl;
    return 0;
  }
  if (args == QStringList{QStringLiteral("--translation-negotiation")}) {
    checkTranslationNegotiation(makePrivateDirectory(base + QStringLiteral("/negotiation")));
    return 0;
  }
  if (args == QStringList{QStringLiteral("--real-gecko-privacy-smoke")}) {
    return runRealGeckoPrivacySmoke(makePrivateDirectory(base + QStringLiteral("/rgp")));
  }
  if (args == QStringList{QStringLiteral("--software-display-environment")}) {
    checkLaunchEnvironment();
    std::cout << "PASS sealed software-X11 environment isolation; no host or engine launched" << std::endl;
    return 0;
  }
  Paths paths{makeFakeRuntime(base + QStringLiteral("/gre")), makePrivateDirectory(base + QStringLiteral("/runtime")),
              makePrivateDirectory(base + QStringLiteral("/ipc"))};
  std::cout << "=== GECKO ADAPTER ===" << std::endl;
  checkRuntimeValidation(base + QStringLiteral("/validation"));
  checkUserJsPreferences(makePrivateDirectory(base + QStringLiteral("/userjs-prefs")));
  checkLaunchEnvironment();
  checkStandardFonts(makePrivateDirectory(base + QStringLiteral("/standard-fonts")));
  checkIpcServer(makePrivateDirectory(base + QStringLiteral("/ipc-tests")));
  checkPrivacyDataProtocol(makePrivateDirectory(base + QStringLiteral("/privacy-data-tests")));
  checkCoreProtocol(makePrivateDirectory(base + QStringLiteral("/core-tests")));
  checkContextMenuProtocol(makePrivateDirectory(base + QStringLiteral("/menu-tests")));
  checkFullscreenProtocol(makePrivateDirectory(base + QStringLiteral("/fullscreen-tests")));
  checkWebAppProtocol(makePrivateDirectory(base + QStringLiteral("/webapp-tests")));
  checkMultiWindowProtocol(makePrivateDirectory(base + QStringLiteral("/window-tests")));
  checkTabMoveProtocol(makePrivateDirectory(base + QStringLiteral("/move-tests")));
  checkEmbedderWithoutXcb();
  checkFocusHandoffIntoEmbedded();
  checkFocusReturnToTopLevel();
  checkOverlayOrder();
  checkSessionRefusals(base, paths);
  checkSession(paths);
  checkShortcuts(paths);
  checkMultiWindowUnavailable(paths);
  checkPersistentProfile(base, paths);
  checkOrphanPrevention(base, paths);
  std::cout << "=== ALL GECKO ADAPTER TESTS PASSED ===" << std::endl;
  return 0;
}
