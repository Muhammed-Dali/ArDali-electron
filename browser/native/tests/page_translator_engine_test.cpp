// PageTranslator on an EngineView engine, without any real engine or page:
// a stub answers (or cannot answer) the translation script. Pins that a
// translation the user asks for reports why it cannot start instead of
// silently doing nothing (Gecko runs no DaliNira page script today).

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <QApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <cassert>
#include <iostream>

#include "engine/engine_view.h"
#include "engine/engine_backend.h"
#include "i18n/i18n.h"
#include "translate/page_translator.h"
#include "translate/translate_service.h"

namespace {

// How the stub engine answers the detect() call.
enum class DetectAnswer { NoValue, Null, English, Empty };

class StubEngineView final : public dalinira::engine::EngineView {
 public:
  dalinira::engine::EngineType engineType() const override { return dalinira::engine::EngineType::Gecko; }
  QUrl url() const override { return QUrl(QStringLiteral("https://example.com/page")); }
  void runJavaScript(const QString &script, std::function<void(const QVariant &)> callback) override {
    ++scripts;
    if (!callback) return;
    if (script.contains(QStringLiteral("startObserving(")) || script.contains(QStringLiteral("restoreOriginal("))) {
      if (deferOperations) { pendingOperation = std::move(callback); return; }
      return callback(QStringLiteral(R"({"ok":true})"));
    }
    if (script.contains(QStringLiteral("runtime.reset()"))) return callback(QStringLiteral(R"({"ok":true})"));
    if (script.contains(QStringLiteral("extractNodes(")) && emptyNodes)
      return callback(QStringLiteral(R"({"nodes":[]})"));
    if (script.contains(QStringLiteral("extractNodes(")) && nodeCount > 0) {
      QString nodes;
      for (int i = 0; i < nodeCount; ++i)
        nodes += QStringLiteral("%1{\"id\":%2,\"text\":\"Line %2\",\"type\":\"\",\"attr\":\"\"}").arg(i ? "," : "").arg(i);
      return callback(QStringLiteral("{\"nodes\":[%1]}").arg(nodes));
    }
    if (!script.contains(QStringLiteral("detect()"))) return callback(QVariant());
    ++detects;
    if (deferDetect) { pendingDetect = std::move(callback); return; }
    switch (answer) {
      case DetectAnswer::NoValue: return callback(QVariant());  // the EngineView base: no page script
      case DetectAnswer::Null: return callback(QVariant::fromValue(nullptr));
      case DetectAnswer::Empty:
        return callback(QStringLiteral(R"({"htmlLang":"","metaLang":"","sampleText":""})"));
      case DetectAnswer::English:
        return callback(QStringLiteral(R"({"htmlLang":"en","metaLang":"","sampleText":")"
                                       R"(The quick brown fox jumps over the lazy dog near the river bank today."})"));
    }
  }
  DetectAnswer answer = DetectAnswer::NoValue;
  int scripts = 0;
  int detects = 0;
  bool emptyNodes = false;
  int nodeCount = 0;
  bool deferDetect = false;
  bool deferOperations = false;
  std::function<void(const QVariant &)> pendingDetect;
  std::function<void(const QVariant &)> pendingOperation;
};

class StubBackend final : public dalinira::engine::EngineBackend {
 public:
  dalinira::engine::EngineType engineType() const override { return dalinira::engine::EngineType::Gecko; }
  QString name() const override { return QStringLiteral("Stub"); }
  QString layoutEngine() const override { return {}; }
  QString jsEngine() const override { return {}; }
  bool supportsCapability(dalinira::engine::EngineCapability cap) const override {
    return cap == dalinira::engine::EngineCapability::Translation && translationSupported;
  }
  bool initialize(const dalinira::engine::EngineStorageManager &) override { return true; }
  dalinira::engine::EngineView *createView(QWidget *) override { return nullptr; }
  dalinira::engine::EngineProfile *profile() const override { return nullptr; }
  bool translationSupported = true;
};

struct Spy {
  int finishedFalse = 0;
  int finishedTrue = 0;
  QString error;
  QList<PageTranslator::State> states;
  void watch(PageTranslator *translator) {
    QObject::connect(translator, &PageTranslator::translationFinished, [this](bool ok, const QString &message) {
      (ok ? finishedTrue : finishedFalse)++;
      error = message;
    });
    QObject::connect(translator, &PageTranslator::stateChanged,
                     [this](PageTranslator::State state) { states.append(state); });
  }
};

}  // namespace

int main(int argc, char *argv[]) {
  qputenv("QT_QPA_PLATFORM", QByteArray("offscreen"));
  QApplication app(argc, argv);
  QTemporaryDir settingsRoot;
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsRoot.path());
  TranslateService service;

  {
    std::cout << "[1] Invalid script result with unknown capability: extraction error, not unsupported..." << std::endl;
    StubEngineView view;
    auto *translator = new PageTranslator(&view, &service);
    Spy spy;
    spy.watch(translator);
    translator->translatePage(QStringLiteral("tr"));
    assert(view.detects == 1 && "detection is attempted first");
    assert(spy.finishedFalse == 1 && spy.finishedTrue == 0);
    assert(translator->state() == PageTranslator::State::Error);
    assert(spy.states == QList<PageTranslator::State>{PageTranslator::State::Error});
    assert(!spy.error.isEmpty() && spy.error == translator->lastError());
    assert(spy.error == I18n::text(QStringLiteral("translate.extract_failed")));
    std::cout << "[PASS]" << std::endl;

    std::cout << "[2] The failed request does not linger: a later detection does not start it..." << std::endl;
    view.answer = DetectAnswer::English;
    translator->detectLanguage();
    assert(translator->state() == PageTranslator::State::Detected && translator->sourceLanguage() == QStringLiteral("en"));
    assert(spy.finishedFalse == 1 && spy.finishedTrue == 0 && "no extra result for the old request");
    assert(!spy.states.contains(PageTranslator::State::Translating) && "the cleared request is not replayed");
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[3] Automatic detection without page script stays silent..." << std::endl;
    StubEngineView view;
    auto *translator = new PageTranslator(&view, &service);
    Spy spy;
    spy.watch(translator);
    translator->detectLanguage();
    assert(view.detects == 1);
    assert(translator->state() == PageTranslator::State::Idle);
    assert(spy.finishedFalse == 0 && spy.finishedTrue == 0 && spy.states.isEmpty());
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[4] A page whose translation script answers null: the extraction error..." << std::endl;
    StubEngineView view;
    view.answer = DetectAnswer::Null;
    auto *translator = new PageTranslator(&view, &service);
    Spy spy;
    spy.watch(translator);
    translator->translatePage(QStringLiteral("tr"));
    assert(spy.finishedFalse == 1 && translator->state() == PageTranslator::State::Error);
    assert(spy.error == I18n::text(QStringLiteral("translate.extract_failed")));
    std::cout << "[PASS]" << std::endl;
  }

  auto ownedBackend = std::make_unique<StubBackend>();
  auto *backend = ownedBackend.get();
  dalinira::engine::EngineBackend::registerBackend(dalinira::engine::EngineType::Gecko, std::move(ownedBackend));
  for (const bool supported : {true, false}) {
    std::cout << "[5] Actual Gecko invalid QVariant shape: capability determines the error (" << supported << ")..." << std::endl;
    backend->translationSupported = supported;
    StubEngineView view;
    auto *translator = new PageTranslator(&view, &service);
    Spy spy;
    spy.watch(translator);
    translator->translatePage(QStringLiteral("tr"));
    assert(spy.finishedFalse == 1 && spy.finishedTrue == 0);
    assert(spy.states == QList<PageTranslator::State>{PageTranslator::State::Error});
    assert(spy.error == I18n::text(supported ? QStringLiteral("translate.extract_failed")
                                           : QStringLiteral("translate.unavailable_engine")));
    view.answer = DetectAnswer::English;
    translator->detectLanguage();
    assert(translator->state() == PageTranslator::State::Detected);
    assert(!spy.states.contains(PageTranslator::State::Translating));
    assert(spy.finishedFalse == 1 && "failed manual request was cleared");
    std::cout << "[PASS]" << std::endl;
  }
  backend->translationSupported = true;

  {
    std::cout << "[6] Empty detection stays silent; a successful extraction with no nodes succeeds..." << std::endl;
    StubEngineView view;
    auto *translator = new PageTranslator(&view, &service);
    Spy spy;
    spy.watch(translator);
    view.answer = DetectAnswer::Empty;
    translator->detectLanguage();
    assert(translator->state() == PageTranslator::State::Idle && spy.states.isEmpty());
    assert(spy.finishedFalse == 0 && spy.finishedTrue == 0);
    view.answer = DetectAnswer::English;
    translator->detectLanguage();
    view.emptyNodes = true;
    translator->translatePage(QStringLiteral("tr"));
    assert(translator->state() == PageTranslator::State::Translated);
    assert(spy.finishedTrue == 1 && spy.finishedFalse == 0 && spy.error.isEmpty());
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[7] Duplicate invalid replies report once; stale replies after reset do nothing..." << std::endl;
    StubEngineView view;
    view.deferDetect = true;
    auto *translator = new PageTranslator(&view, &service);
    Spy spy;
    spy.watch(translator);
    translator->translatePage(QStringLiteral("tr"));
    auto reply = std::move(view.pendingDetect);
    reply(QVariant());
    reply(QVariant());
    assert(spy.finishedFalse == 1 && spy.states.size() == 1);
    translator->reset();
    translator->translatePage(QStringLiteral("tr"));
    reply = std::move(view.pendingDetect);
    translator->reset();
    const auto states = spy.states;
    reply(QVariant());
    assert(translator->state() == PageTranslator::State::Idle && spy.states == states && spy.finishedFalse == 1);
    translator->translatePage(QStringLiteral("tr"));
    reply = std::move(view.pendingDetect);
    delete translator;
    reply(QVariant());
    assert(spy.finishedFalse == 1);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[8] An error receiver may destroy the translator safely..." << std::endl;
    StubEngineView view;
    auto *translator = new PageTranslator(&view, &service);
    QPointer<PageTranslator> guard(translator);
    int errors = 0;
    QObject::connect(translator, &PageTranslator::translationFinished, [translator, &errors](bool ok, const QString &) {
      assert(!ok);
      ++errors;
      delete translator;
    });
    translator->translatePage(QStringLiteral("tr"));
    assert(!guard && errors == 1);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[9] Translation and restore wait for runtime acknowledgements; failures surface..." << std::endl;
    StubEngineView view;
    view.answer = DetectAnswer::English;
    view.emptyNodes = true;
    view.deferOperations = true;
    PageTranslator translator(&view, &service);
    Spy spy; spy.watch(&translator);
    translator.translatePage(QStringLiteral("tr"));
    assert(translator.state() == PageTranslator::State::Translating && spy.finishedTrue == 0 && view.pendingOperation);
    auto acknowledge = std::move(view.pendingOperation);
    acknowledge(QStringLiteral(R"({"ok":true})"));
    assert(translator.state() == PageTranslator::State::Translated && spy.finishedTrue == 1);
    translator.restoreOriginal();
    assert(translator.state() == PageTranslator::State::Translated && view.pendingOperation);
    acknowledge = std::move(view.pendingOperation);
    acknowledge(QVariant{});
    assert(translator.state() == PageTranslator::State::Error && spy.finishedFalse == 1 && spy.finishedTrue == 1);
    assert(spy.error == I18n::text(QStringLiteral("translate.apply_failed")));
    translator.translatePage(QStringLiteral("tr"));
    assert(translator.state() == PageTranslator::State::Translating && view.pendingOperation);
    acknowledge = std::move(view.pendingOperation);
    translator.reset();
    const auto states = spy.states;
    acknowledge(QStringLiteral(R"({"ok":true})"));
    assert(translator.state() == PageTranslator::State::Idle && spy.states == states && spy.finishedTrue == 1);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[10] A large page whose batches all fail: one error, bounded retries, no re-entrancy crash..." << std::endl;
    StubEngineView view;
    view.answer = DetectAnswer::English;
    view.nodeCount = 1000;  // 25 batches of 40
    PageTranslator translator(&view, &service);
    Spy spy; spy.watch(&translator);
    translator.detectLanguage();
    assert(translator.state() == PageTranslator::State::Detected);
    service.setEnabled(false);  // every batch now fails synchronously
    translator.translatePage(QStringLiteral("tr"));
    assert(translator.state() == PageTranslator::State::Error);
    assert(spy.finishedFalse == 1 && spy.finishedTrue == 0);
    assert(spy.error == I18n::text(QStringLiteral("translate.disabled_in_settings")));
    service.setEnabled(true);
    std::cout << "[PASS]" << std::endl;
  }

  dalinira::engine::EngineBackend::shutdown();
  std::cout << "=== PAGE TRANSLATOR (ENGINE VIEW) TESTS PASSED ===" << std::endl;
  return 0;
}
