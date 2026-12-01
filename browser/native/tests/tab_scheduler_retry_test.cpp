#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_performance_manager.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QThread>
#include "engine/engine_view.h"
#include <cassert>
#include <functional>

namespace {
// A background tab's engine page: loading until told otherwise, and able to
// sleep (Frozen) once loaded and off screen.
class LoadingEngineView final : public dalinira::engine::EngineView {
 public:
  explicit LoadingEngineView(const QUrl &url) : url_(url) {}
  QUrl url() const override { return url_; }
  bool isLoading() const override { return loading; }
  void setEngineActive(bool active) override { active_ = active; }
  bool isEngineActive() const override { return active_; }
  dalinira::TabLifecycleState lifecycleState() const override { return state_; }
  bool supportsLifecycleState(dalinira::TabLifecycleState) const override { return true; }
  bool setLifecycleState(dalinira::TabLifecycleState state) override {
    if (state != dalinira::TabLifecycleState::Active && (active_ || loading)) return false;
    if (state_ == state) return true;
    state_ = state;
    emit lifecycleStateChanged(state_);
    return true;
  }
  void startLoad() { loading = true; emit loadStarted(); }
  void finishLoad() { loading = false; emit loadFinished(true); }
  bool loading = false;

 private:
  QUrl url_;
  bool active_ = false;
  dalinira::TabLifecycleState state_ = dalinira::TabLifecycleState::Active;
};

bool processUntil(const std::function<bool()> &condition, int timeoutMs) {
  QElapsedTimer elapsed;
  elapsed.start();
  while (!condition() && elapsed.elapsed() < timeoutMs) {
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    QThread::msleep(5);
  }
  return condition();
}
}  // namespace

int main(int argc, char *argv[]) {
  qputenv("QT_QPA_PLATFORM", QByteArray("offscreen"));
  QApplication app(argc, argv);

  TabManager manager;
  auto *performance = manager.performanceManager();
  QObject owner;
  auto *active = new LoadingEngineView(QUrl(QStringLiteral("https://example.com/active")));
  auto *background = new LoadingEngineView(QUrl(QStringLiteral("https://example.com/background")));
  active->setEngineActive(true);
  // Registered with their documents' URLs, as the original fixture's views
  // had loaded them before registration (an empty URL is an internal page).
  const auto activeId = manager.registerEngineTab(active, &owner, false, QStringLiteral("Active"), active->url());
  const auto backgroundId = manager.registerEngineTab(background, &owner, false, QStringLiteral("Background"), background->url());
  manager.activate(activeId);
  performance->setDiscardEnabled(false);
  performance->setBackgroundFreezeDelayMs(0);

  // A new document is temporarily ineligible because it is loading, while
  // its lifecycle deadline is already overdue.
  background->startLoad();
  QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  assert(background->isLoading());
  // The page becomes eligible (its recommendation drops) while still loading.
  emit background->lifecycleStateChanged(dalinira::TabLifecycleState::Active);
  const int scheduledDelay = performance->scheduledDeadlineDelayMs();
  assert(scheduledDelay > 0);
  assert(scheduledDelay <= dalinira::TabPerformanceManager::kMinimumDeadlineRetryMs + 200);

  // Once the page may sleep, one pass asks it about unsaved input and one
  // more (after the answer) freezes it: never more than that, however long
  // loading took.
  const quint64 checksBefore = performance->deadlineCheckCount();
  QElapsedTimer shortWindow;
  shortWindow.start();
  while (shortWindow.elapsed() < 150) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
  assert(performance->deadlineCheckCount() <= checksBefore + 2);

  // Once loading settles, the bounded retry performs the original transition.
  background->finishLoad();
  assert(processUntil([&] { return performance->isTabFrozen(backgroundId); }, 4000));
  assert(performance->deadlineCheckCount() <= checksBefore + 4);

  manager.remove(backgroundId);
  manager.remove(activeId);
  delete background;
  delete active;
  return 0;
}
