#include "tab_lifecycle_adapter.h"

#include <QVariant>

#include "engine/engine_view.h"

namespace dalinira {


namespace {

class EngineViewLifecycleAdapter final : public TabLifecycleAdapter {
 public:
  EngineViewLifecycleAdapter(engine::EngineView *view, QObject *parent)
      : TabLifecycleAdapter(parent), view_(view) {
    // QPointer<EngineView> cannot safely be dereferenced from destroyed():
    // the most-derived view and QWidget are already torn down. Register this
    // before TabManager's destroyed handler can cancel a pending transition.
    connect(view, &QObject::destroyed, this, [this] { view_.clear(); });
    connect(view, &engine::EngineView::lifecycleStateChanged, this, &TabLifecycleAdapter::lifecycleStateChanged);
    connect(view, &engine::EngineView::lifecycleConfirmationPendingChanged, this, &TabLifecycleAdapter::lifecycleConfirmationPendingChanged);
    connect(view, &engine::EngineView::audibleChanged, this, &TabLifecycleAdapter::audibleChanged);
    connect(view, &engine::EngineView::dialogStateChanged, this, &TabLifecycleAdapter::dialogStateChanged);
    connect(view, &engine::EngineView::loadStarted, this, &TabLifecycleAdapter::loadStarted);
    connect(view, &engine::EngineView::loadFinished, this, &TabLifecycleAdapter::loadFinished);
    connect(view, &engine::EngineView::urlChanged, this, &TabLifecycleAdapter::urlChanged);
  }

  TabLifecycleState lifecycleState() const override {
    return view_ ? view_->lifecycleState() : TabLifecycleState::Active;
  }
  // No engine-side recommendation: only a page on screen must stay active.
  TabLifecycleState recommendedState() const override {
    return view_ && view_->isEngineActive() ? TabLifecycleState::Active : TabLifecycleState::Discarded;
  }
  bool setLifecycleState(TabLifecycleState state) override { return view_ && view_->setLifecycleState(state); }
  bool requestLifecycleState(TabLifecycleState state, std::function<void(bool)> done, bool userInitiated = false) override {
    if (!view_) { done(false); return false; }
    return view_->requestLifecycleState(state, std::move(done), userInitiated);
  }
  void cancelLifecycleTransition() override { if (view_) view_->cancelLifecycleTransition(); }
  bool requiresKnownUnsavedInputForDiscard() const override {
    return view_ && view_->requiresKnownUnsavedInputForDiscard();
  }
  bool supportsLifecycleState(TabLifecycleState state) const override {
    return view_ && view_->supportsLifecycleState(state);
  }
  bool isLoading() const override { return view_ && view_->isLoading(); }
  bool isAudible() const override { return view_ && view_->isAudible(); }
  bool hasOpenDialog() const override { return view_ && view_->hasOpenDialog(); }
  QUrl url() const override { return view_ ? view_->url() : QUrl(); }
  qint64 rendererProcessId() const override { return view_ ? view_->contentProcessId() : 0; }
  void checkUnsavedInput(std::function<void(std::optional<bool>)> done) override {
    if (!view_) return done(std::nullopt);
    view_->checkUnsavedInput(std::move(done));
  }

 private:
  QPointer<engine::EngineView> view_;
};

}  // namespace

TabLifecycleAdapter *createEngineViewLifecycleAdapter(engine::EngineView *view, QObject *parent) {
  return view ? new EngineViewLifecycleAdapter(view, parent) : nullptr;
}

} // namespace dalinira
