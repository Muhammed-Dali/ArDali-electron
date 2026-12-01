#pragma once

// Native UI fixture: records navigation and emits view signals without a
// browser runtime, page scripts, network requests or a personal profile.
#include "engine/engine_backend.h"
#include "engine/engine_profile.h"
#include "engine/engine_view.h"
#include <QSet>
#include <memory>

namespace dalinira::test {
class RecordingView final : public engine::EngineView {
 public:
  explicit RecordingView(QWidget *parent = nullptr) : EngineView(parent) {}
  QUrl url() const override { return url_; }
  void load(const QUrl &url) override {
    navigations.append(url);
    url_ = url;
    emit urlChanged(url);
  }
  QList<QUrl> navigations;
 private:
  QUrl url_;
};

class RecordingBackend final : public engine::EngineBackend {
 public:
  RecordingBackend() : profile_(engine::EngineType::Gecko, QString{}) {}
  engine::EngineType engineType() const override { return engine::EngineType::Gecko; }
  QString name() const override { return QStringLiteral("Recording UI fixture"); }
  QString layoutEngine() const override { return QStringLiteral("No runtime"); }
  QString jsEngine() const override { return QStringLiteral("No runtime"); }
  bool supportsCapability(engine::EngineCapability capability) const override {
    return capabilities.contains(capability);
  }
  bool initialize(const engine::EngineStorageManager &) override { return true; }
  engine::EngineView *createView(QWidget *parent = nullptr) override { return new RecordingView(parent); }
  engine::EngineProfile *profile() const override { return &profile_; }
  QSet<engine::EngineCapability> capabilities{engine::EngineCapability::Navigation,
                                            engine::EngineCapability::PrivateProfile};
 private:
  mutable engine::EngineProfile profile_;
};

class ScopedRecordingBackend {
 public:
  ScopedRecordingBackend() {
    engine::EngineBackend::registerBackend(engine::EngineType::Gecko, std::make_unique<RecordingBackend>());
    engine::EngineBackend::setSelectedEngineType(engine::EngineType::Gecko);
  }
  ~ScopedRecordingBackend() { engine::EngineBackend::shutdown(); }
  ScopedRecordingBackend(const ScopedRecordingBackend &) = delete;
  ScopedRecordingBackend &operator=(const ScopedRecordingBackend &) = delete;
};
}  // namespace dalinira::test
