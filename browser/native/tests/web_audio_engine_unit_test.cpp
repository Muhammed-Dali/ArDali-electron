// Unit tests of the shared Web Audio effects engine (WebAudioEffectsController)
// without pages or engine processes: DALI module validation and load-once
// cache, the cached page runtime, engine-neutral pages (a fake EngineView, as
// Gecko tabs register), effects-off and runtime enable, coalescing of
// parameter bursts, and bounded per-page work whatever the tab count.

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>
#include <iostream>

#include "audio/web_audio_effects_controller.h"
#include "engine/engine_view.h"

#define CHECK(condition)                                                                    \
  do {                                                                                      \
    if (!(condition)) {                                                                     \
      std::cout << "[FAIL] " << __FILE__ << ":" << __LINE__ << ": " #condition << std::endl; \
      std::_Exit(1);                                                                        \
    }                                                                                       \
  } while (0)

namespace {

// A tab page of an engine: records the scripts it receives and
// answers like a page whose DALI graph is live.
class FakeEngineView final : public dalinira::engine::EngineView {
 public:
  explicit FakeEngineView(const QUrl &url) : url_(url) {}
  QUrl url() const override { return url_; }
  dalinira::engine::EngineType engineType() const override { return type; }
  dalinira::engine::EngineType type = dalinira::engine::EngineType::Gecko;
  void runJavaScript(const QString &script, std::function<void(const QVariant &)> callback) override {
    scripts.append(script);
    if (callback) callback(QVariantMap{{QStringLiteral("ok"), true}, {QStringLiteral("moduleLoaded"), true},
                                       {QStringLiteral("enabled"), true}, {QStringLiteral("mediaCount"), 1}});
  }
  void requestAudioOperation(dalinira::engine::AudioOperation operation, const QJsonObject &arguments,
                             const QString &referenceScript, std::function<void(const QVariant &)> callback) override {
    operations.append({operation, arguments});
    EngineView::requestAudioOperation(operation, arguments, referenceScript, std::move(callback));
  }
  void configureAudioBootstrap(const QJsonObject &config, const QUrl &localPlayer) override {
    Q_UNUSED(config);
    bootstrapLocalPlayer = localPlayer;
  }
  QList<QPair<dalinira::engine::AudioOperation, QJsonObject>> operations;
  QUrl bootstrapLocalPlayer;
  void refreshDocumentScripts() override { ++refreshes; }
  int runtimeDeliveries() const {
    int count = 0;
    for (const QString &script : scripts) count += script.contains(QStringLiteral("daliniraDaliBootstrap")) ? 1 : 0;
    return count;
  }
  QStringList scripts;
  int refreshes = 0;

 private:
  QUrl url_;
};

void pump(int ms) {
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 10);
}

QByteArray readModule(const char *name) {
  QFile file(QCoreApplication::applicationDirPath() + QStringLiteral("/dali/") + QString::fromLatin1(name));
  CHECK(file.open(QIODevice::ReadOnly));
  return file.readAll();
}

const QUrl kMediaPage(QStringLiteral("https://www.youtube.com/watch?v=fixture"));
const QUrl kOtherPage(QStringLiteral("https://example.org/"));

void checkModuleValidation() {
  const char *modules[] = {"web-output-audiophile.generated.js", "web-equalizer-32.generated.js",
                           "web-dynamic-compressor.generated.js", "web-limiter.generated.js",
                           "web-bass-enhancer.generated.js", "web-auto-gain.generated.js"};
  for (const char *name : modules) {
    QString error;
    CHECK(WebAudioEffectsController::validateDaliModule(readModule(name), &error) && error.isEmpty());
  }
  const QByteArray valid = readModule("web-limiter.generated.js");
  QString error;
  CHECK(!WebAudioEffectsController::validateDaliModule(QByteArray(), &error) && !error.isEmpty());
  CHECK(!WebAudioEffectsController::validateDaliModule(valid.left(valid.size() * 7 / 10), &error));  // truncated
  CHECK(error.contains(QStringLiteral("truncated")));
  CHECK(!WebAudioEffectsController::validateDaliModule(valid + QByteArray(1, '\0'), &error));        // binary
  CHECK(!WebAudioEffectsController::validateDaliModule(QByteArray("\xff\xfe\x00garbage", 10), &error));
  QByteArray badUtf8 = valid;
  badUtf8.insert(200, "\xc3\x28");
  CHECK(!WebAudioEffectsController::validateDaliModule(badUtf8, &error) && error.contains(QStringLiteral("UTF-8")));
  CHECK(!WebAudioEffectsController::validateDaliModule("module.exports = { buildGraph: x };", &error));  // foreign
  QByteArray otherVersion = valid;
  otherVersion.replace("dali-lang compiler (v0)", "dali-lang compiler (v9)");
  CHECK(!WebAudioEffectsController::validateDaliModule(otherVersion, &error) && error.contains(QStringLiteral("version")));
  QByteArray noExports = valid;
  noExports.replace("module.exports = {", "const unused = {");
  CHECK(!WebAudioEffectsController::validateDaliModule(noExports, &error));
  QByteArray huge = valid;
  huge.append(QByteArray(WebAudioEffectsController::kMaxDaliModuleBytes, ' '));
  CHECK(!WebAudioEffectsController::validateDaliModule(huge, &error) && error.contains(QStringLiteral("large")));
  std::cout << "[PASS] DALI modules: valid compiled .dl presets accepted; empty/truncated/binary/non-UTF-8/"
               "foreign/other-version/oversized rejected" << std::endl;
}

}  // namespace

int main(int argc, char *argv[]) {
  QApplication app(argc, argv);
  QTemporaryDir directory;
  CHECK(directory.isValid());
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
  QCoreApplication::setOrganizationName(QStringLiteral("DaliNiraTest"));
  QCoreApplication::setApplicationName(QStringLiteral("WebAudioEngineUnit"));
  if (app.arguments().contains(QStringLiteral("--runtime-contract"))) {
    WebAudioEffectsController controller(nullptr, false);
    const auto hash = [](const QString &script) { return QString::fromLatin1(QCryptographicHash::hash(script.toUtf8(), QCryptographicHash::Sha256).toHex()); };
    QJsonArray contract;
    const auto record = [&] {
      const auto script = controller.injectionScript();
      CHECK(script.size() > 40000);
      contract.append(QJsonObject{{"runtime", hash(script)}, {"parameters", hash(controller.parameterUpdateScript())},
        {"band", hash(controller.equalizerBandUpdateScript(3))}, {"length", script.size()}});
    };
    record();
    controller.setEnabled(true); controller.setPreampDb(9.25); controller.setEqualizerBand(3, -7.5);
    controller.setBassDb(4.5); controller.setMidDb(-2.0); controller.setTrebleDb(3.0);
    controller.setStereoExpanderPercent(140); controller.setBalance(-25);
    record();
    controller.setReverbEnabled(true); controller.setCompressorEnabled(true); controller.setLimiterEnabled(true);
    controller.setBassEnhancerEnabled(true); controller.setAutoGainEnabled(true);
    controller.setLimiterGainDb(5); controller.setAutoGainTargetDbfs(-18);
    record();
    std::cout << QJsonDocument(contract).toJson(QJsonDocument::Compact).constData() << std::endl;
    return 0;
  }
  std::cout << "=== WEB AUDIO EFFECTS ENGINE (UNIT) ===" << std::endl;

  checkModuleValidation();

  {
    WebAudioEffectsController controller(nullptr, false);
    controller.setLimiterGainDb(7);
    CHECK(controller.audioConfiguration().value("limiter").toObject().value("gainDb").toDouble() == 7);
    CHECK(controller.audioConfiguration(true).value("limiter") == controller.audioConfiguration().value("limiter"));
    std::cout << "[PASS] limiter gain included in every live update as well as bootstrap" << std::endl;
  }

  {
    // Effects off (the default): pages receive nothing at all.
    WebAudioEffectsController controller(nullptr, false);
    CHECK(!controller.enabled());
    FakeEngineView page(kMediaPage);
    controller.registerEngineView(&page, kMediaPage);
    controller.applyToEngineView(&page);
    emit page.loadFinished(true);
    CHECK(page.scripts.isEmpty() && controller.diagnostics().scriptsSent == 0);

    // Enabled at runtime: the open page gets the runtime once, immediately.
    controller.setEnabled(true);
    CHECK(page.runtimeDeliveries() == 1);
    CHECK(page.refreshes == 1);  // its next documents get it at document start
    pump(1200);                  // recovery passes: small parameter scripts only
    CHECK(page.runtimeDeliveries() == 1);
    CHECK(controller.activeGraphViewCount() == 1);

    // A loaded document gets the parameter update.
    page.scripts.clear();
    emit page.loadFinished(true);
    CHECK(page.scripts.size() == 1 && page.scripts.front() == controller.parameterUpdateScript());

    // A page that starts playing sound gets its parameters from the browser
    // again (that may start the page's AudioContext).
    page.scripts.clear();
    emit page.audibleChanged(true);
    CHECK(page.scripts.size() == 1 && page.scripts.front() == controller.parameterUpdateScript());
    emit page.audibleChanged(false);
    CHECK(page.scripts.size() == 1);

    // Disabled at runtime: live graphs are bypassed at once.
    page.scripts.clear();
    controller.setEnabled(false);
    CHECK(page.scripts.size() == 1 && page.scripts.front().contains(QStringLiteral("const enabled = false")));
    std::cout << "[PASS] effects off sends nothing; runtime enable/disable applies immediately" << std::endl;
  }

  {
    // Modules are read once; the runtime is built once per configuration.
    WebAudioEffectsController controller(nullptr, false);
    controller.setEnabled(true);
    controller.resetDiagnostics();
    for (int i = 0; i < 5; ++i) controller.injectionScript();
    CHECK(controller.diagnostics().injectionBuilds <= 1);
    CHECK(controller.diagnostics().moduleLoads <= 6);
    const quint64 loads = controller.diagnostics().moduleLoads;
    controller.setBassDb(3.0);
    for (int i = 0; i < 5; ++i) controller.injectionScript();
    CHECK(controller.diagnostics().injectionBuilds <= 2);
    CHECK(controller.diagnostics().moduleLoads == loads);  // no re-read

    // Bursts: 25 slider steps reach each page as one coalesced update.
    FakeEngineView page(kMediaPage);
    controller.registerEngineView(&page, kMediaPage);
    controller.applyToEngineView(&page);
    pump(1000);  // the enable recovery passes (90/300/850 ms) are over
    page.scripts.clear();
    for (int i = 0; i < 25; ++i) controller.setBassDb(-6.0 + i * 0.5);
    pump(400);
    CHECK(page.scripts.size() == 1);
    std::cout << "[PASS] modules read once, runtime built once per configuration, parameter bursts coalesced" << std::endl;

    // A band change in the same apply window as another setting (preamp)
    // must not take the one-band path and drop that setting.
    page.operations.clear();
    controller.setPreampDb(6.0);
    controller.setEqualizerBand(5, 3.0);
    pump(400);
    bool fullUpdate = false;
    for (const auto &operation : std::as_const(page.operations)) {
      if (operation.first != dalinira::engine::AudioOperation::Parameters) continue;
      fullUpdate = operation.second.value(QStringLiteral("outputPreampDb")).toDouble() == 6.0 &&
                   operation.second.value(QStringLiteral("bands")).toArray().at(5).toDouble() == 3.0;
    }
    CHECK(fullUpdate);
    // A band alone still takes the one-band path.
    page.operations.clear();
    controller.setEqualizerBand(6, 2.0);
    pump(400);
    CHECK(page.operations.size() == 1 && page.operations.first().first == dalinira::engine::AudioOperation::EqualizerBand);
    std::cout << "[PASS] a band change never drops another setting changed in the same window" << std::endl;
  }

  {
    // Tab count: per-page work stays constant and pages leave cleanly.
    WebAudioEffectsController controller(nullptr, false);
    controller.setEnabled(true);
    const auto workFor = [&controller](int tabs) {
      controller.resetDiagnostics();
      QList<FakeEngineView *> pages;
      for (int i = 0; i < tabs; ++i) {
        auto *page = new FakeEngineView(kMediaPage);
        controller.registerEngineView(page, kMediaPage);
        emit page->loadFinished(true);
        pages.append(page);
      }
      CHECK(controller.registeredPageCount() == tabs);
      controller.setBassDb(double(tabs % 7));
      pump(200);
      const quint64 scripts = controller.diagnostics().scriptsSent;
      for (int i = 0; i < tabs; ++i) {
        if (i % 2) controller.unregisterEngineView(pages[i]);
        delete pages[i];  // the other half leave by destruction
      }
      QApplication::processEvents();
      CHECK(controller.registeredPageCount() == 0);
      return scripts;
    };
    const quint64 one = workFor(1);
    const quint64 ten = workFor(10);
    const quint64 fifty = workFor(50);
    std::cout << "  scripts sent: 1 tab=" << one << " 10 tabs=" << ten << " 50 tabs=" << fifty << std::endl;
    CHECK(ten <= one * 10 && fifty <= one * 50);  // linear in pages, nothing per event per page
    CHECK(controller.diagnostics().injectionBuilds <= 1);  // one runtime build shared by all pages
    std::cout << "[PASS] 1/10/50 pages: constant work per page, one shared runtime, no leaked pages" << std::endl;
  }

  {
    // An unavailable optional module leaves the rest of the engine working;
    // an unavailable core module disables delivery without crashing.
    WebAudioEffectsController controller(nullptr, false);
    controller.modules_[WebAudioEffectsController::CompressorModule].relativePath = "dali/missing-compressor.js";
    FakeEngineView page(kMediaPage);
    controller.registerEngineView(&page, kMediaPage);
    controller.setEnabled(true);
    CHECK(page.runtimeDeliveries() == 1);
    CHECK(controller.diagnostics().moduleRejects == 1);

    WebAudioEffectsController broken(nullptr, false);
    broken.modules_[WebAudioEffectsController::OutputModule].relativePath = "dali/missing-output.js";
    FakeEngineView other(kMediaPage);
    broken.registerEngineView(&other, kMediaPage);
    broken.setEnabled(true);  // bootstrap attempt: refused, not crashed
    CHECK(other.runtimeDeliveries() == 0 && broken.diagnostics().bootstrapsSent == 0);
    CHECK(broken.diagnostics().moduleRejects == 1);
    std::cout << "[PASS] missing optional module: engine still runs; missing core module: no delivery, no crash"
              << std::endl;
  }

  {
    // No renderer, AudioContext or playback: check document-scoped delivery.
    WebAudioEffectsController controller(nullptr, false);
    const QUrl local(QStringLiteral("http://127.0.0.1:12345/0123456789abcdef0123456789abcdef/player"));
    FakeEngineView player(local);
    controller.setEnabled(true);
    controller.registerEngineView(&player, local);
    controller.applyToEngineView(&player);
    CHECK(player.bootstrapLocalPlayer.isEmpty() && player.scripts.isEmpty());
    controller.unregisterEngineView(&player);
    player.setProperty("dalinira-trusted-local-media", true);
    controller.registerEngineView(&player, local);
    controller.applyToEngineView(&player);
    CHECK(player.bootstrapLocalPlayer.isEmpty() && player.scripts.isEmpty());
    controller.unregisterEngineView(&player);
    player.setProperty("dalinira-local-media-url", local);
    controller.registerEngineView(&player, local);
    controller.applyToEngineView(&player);
    CHECK(player.bootstrapLocalPlayer == local);
    const QString localScript = controller.injectionScript(player.bootstrapLocalPlayer);
    CHECK(localScript.contains(local.toString()));
    CHECK(localScript.contains(QStringLiteral("String(location.href) === nativeLocalPlayer")));
    CHECK(controller.injectionScript().contains(QStringLiteral("const nativeLocalPlayer = null;")));
    for (const QString &url : {QStringLiteral("file:///tmp/media-player/evil.html"),
                              local.toString() + QStringLiteral("?other=1"),
                              QStringLiteral("http://127.0.0.1:12345/other")}) {
      FakeEngineView foreign{QUrl(url)};
      foreign.setProperty("dalinira-trusted-local-media", true);
      foreign.setProperty("dalinira-local-media-url", QUrl(url));
      controller.registerEngineView(&foreign, QUrl(url));
      controller.applyToEngineView(&foreign);
      CHECK(foreign.bootstrapLocalPlayer.isEmpty() && foreign.scripts.isEmpty());
    }
    std::cout << "[PASS] exact native local-player grant; other loopback documents refused (no playback)" << std::endl;
  }

  std::cout << "=== ALL WEB AUDIO EFFECTS ENGINE UNIT TESTS PASSED ===" << std::endl;
  return 0;
}
