// Shared tab sleeping policy (TabPerformanceManager) through the engine-neutral
// lifecycle adapter. Engine mechanics (the Gecko host's freeze and discard)
// are covered by the Gecko tests; this test pins the policy: modes, timeout,
// protections, exceptions, manual actions and waking on activation.

#include <QApplication>
#include <QElapsedTimer>
#include <QSettings>
#include <QTemporaryDir>
#include <QProcess>
#include <QThread>
#include <QWidget>
#include <cassert>
#include <iostream>

#include "desktop_tabs/tab_manager.h"
#include "desktop_tabs/tab_lifecycle_adapter.h"
#include "desktop_tabs/tab_performance_manager.h"
#include "desktop_tabs/tab_resource_model.h"
#include "engine/engine_view.h"

#include <unistd.h>
#ifdef Q_OS_LINUX
#include <cerrno>
#include <sys/prctl.h>
#include <sys/wait.h>
#endif

using dalinira::PerformancePolicyMode;
using dalinira::ProtectedReason;
using dalinira::TabLifecycleState;
using dalinira::TabPerformanceManager;

namespace {

// Stands in for an engine: accepts Frozen/Discarded only off screen, like
// both real engines, and remembers what it was asked.
class FakeEngineView final : public dalinira::engine::EngineView {
 public:
  explicit FakeEngineView(const QUrl &url) : url_(url) {}
  QUrl url() const override { return url_; }
  QString title() const override { return QStringLiteral("Fake page"); }
  bool isLoading() const override { return loading; }
  void setEngineActive(bool active) override { active_ = active; }
  bool isEngineActive() const override { return active_; }
  TabLifecycleState lifecycleState() const override { return state_; }
  // lifecycleSupported = false: an engine without sleeping (Gecko today),
  // which refuses every other state like the EngineView base.
  bool supportsLifecycleState(TabLifecycleState state) const override {
    return lifecycleSupported || state == TabLifecycleState::Active;
  }
  bool setLifecycleState(TabLifecycleState state) override {
    if (state != TabLifecycleState::Active) ++sleepRequests;
    if (!lifecycleSupported) return state == TabLifecycleState::Active;
    if (state == TabLifecycleState::Frozen && refuseFrozen) {
      ++frozenRefusals;
      return false;
    }
    if (state != TabLifecycleState::Active && active_) return false;
    if (state == state_) return true;
    if (state_ == TabLifecycleState::Discarded && state == TabLifecycleState::Active) ++restores;
    if (state == TabLifecycleState::Discarded) ++discards;
    state_ = state;
    ++transitions;
    emit lifecycleStateChanged(state_);
    return true;
  }
  bool isAudible() const override { return audible; }
  struct PendingLifecycle {
    TabLifecycleState target;
    std::function<void(bool)> done;
    bool userInitiated = false;
    bool cancelled = false;
    bool completed = false;
  };
  bool requestLifecycleState(TabLifecycleState state, std::function<void(bool)> done, bool userInitiated = false) override {
    if (!asyncLifecycle) return EngineView::requestLifecycleState(state, std::move(done), userInitiated);
    requests.append({state, std::move(done), userInitiated});
    return true;
  }
  void cancelLifecycleTransition() override {
    ++cancellations;
    for (auto &request : requests)
      if (!request.completed) request.cancelled = true;
  }
  void confirmationPending(bool waiting) { emit lifecycleConfirmationPendingChanged(waiting); }
  void complete(int index, bool reached) {
    auto &request = requests[index];
    const auto done = request.done;
    if (!request.completed && !request.cancelled && reached) reached = setLifecycleState(request.target);
    request.completed = true;
    done(reached); // A cancelled request can still deliver a delayed reply.
  }
  bool requiresKnownUnsavedInputForDiscard() const override { return strictFormState; }
  void checkUnsavedInput(std::function<void(std::optional<bool>)> done) override {
    if (deferFormCheck) formChecks.append(std::move(done));
    else EngineView::checkUnsavedInput(std::move(done));
  }
  void navigate(const QUrl &next) {
    emit loadStarted();
    url_ = next;
    emit urlChanged(next);
    emit loadFinished(true);
  }
  bool hasOpenDialog() const override { return dialog; }
  void setAudible(bool value) {
    audible = value;
    emit audibleChanged(value);
  }

  // Answers the shared unsaved-input check as a page with (or without)
  // typed form values would.
  void runJavaScript(const QString &script, std::function<void(const QVariant &)> callback) override {
    if (script == QString::fromUtf8(dalinira::unsavedInputScript())) ++unsavedInputChecks;
    if (callback) callback(unknownInput ? QVariant() : QVariant(unsavedInput));
  }

  // The content process a real engine reports; none while discarded.
  qint64 contentProcessId() const override { return state_ == TabLifecycleState::Discarded ? 0 : processId; }

  bool loading = false;
  bool audible = false;
  bool dialog = false;
  int transitions = 0;
  int restores = 0;  // Discarded -> Active: a reload in a real engine
  int discards = 0;
  int unsavedInputChecks = 0;
  bool unsavedInput = false;
  bool unknownInput = false;
  bool strictFormState = false;
  bool deferFormCheck = false;
  bool asyncLifecycle = false;
  int cancellations = 0;
  QList<PendingLifecycle> requests;
  QList<std::function<void(std::optional<bool>)>> formChecks;
  qint64 processId = 0;
  bool lifecycleSupported = true;
  bool refuseFrozen = false;  // supported, but refused for now (as while shown)
  int sleepRequests = 0;      // every Frozen/Discarded request, granted or not
  int frozenRefusals = 0;

 private:
  QUrl url_;
  bool active_ = false;
  TabLifecycleState state_ = TabLifecycleState::Active;
};

void pump(int ms) {
  QElapsedTimer timer;
  timer.start();
  while (timer.elapsed() < ms) QApplication::processEvents(QEventLoop::AllEvents, 10);
}

struct Tabs {
  QWidget window;
  TabManager manager;
  TabPerformanceManager *perf = manager.performanceManager();
  QList<FakeEngineView *> views;
  QList<TabManager::TabId> ids;

  Tabs() {
    // Each scenario starts from the defaults (settings persist between them).
    perf->setSleepMediaTabs(false);
    perf->setSiteAllowlist({});
    perf->setSleepAfterMs(0);
    perf->setDiscardEnabled(true);
    perf->memoryPressureMonitor()->setSimulatedPressureLevel(dalinira::MemoryPressureLevel::Normal);
  }

  TabManager::TabId add(const QString &url) {
    auto *view = new FakeEngineView(QUrl(url));
    view->setParent(&window);
    const auto id = manager.registerEngineTab(view, &window, false, QStringLiteral("Tab"), QUrl(url));
    views.append(view);
    ids.append(id);
    return id;
  }
  void activate(int index) {
    for (int i = 0; i < views.size(); ++i) views[i]->setEngineActive(i == index);
    manager.activate(ids[index]);
  }
  TabLifecycleState state(int index) const { return perf->metadata(ids[index]).lifecycleState; }
};

}  // namespace

int runPolicyChecks(int argc, char *argv[]) {
  QApplication app(argc, argv);
  QTemporaryDir settingsRoot;
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsRoot.path());
  app.setOrganizationName(QStringLiteral("DaliNiraTest"));
  app.setApplicationName(QStringLiteral("TabSleepPolicyTest"));
  std::cout << "=== SHARED TAB SLEEPING POLICY ===" << std::endl;

  {
    std::cout << "[1] Engine tabs are tracked through the lifecycle adapter..." << std::endl;
    Tabs tabs;
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.activate(0);
    QString reason;
    assert(tabs.manager.validate(&reason));
    assert(tabs.perf->trackedWebTabs().size() == 2);
    assert(tabs.manager.record(tabs.ids[1])->lifecycle);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[2] Balanced: light sleep at the timeout, full sleep only after long inactivity..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Balanced);
    tabs.perf->setSleepAfterMs(300);
    tabs.perf->setBalancedFullSleepAfterMs(1500);
    assert(tabs.perf->backgroundFreezeDelayMs() == 300 && tabs.perf->fullSleepDelayMs() == 1500);
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.activate(0);
    tabs.activate(1);  // tab 0 goes to the background
    pump(100);
    assert(tabs.state(0) == TabLifecycleState::Active && "nothing happens before the timeout");
    pump(450);
    assert(tabs.state(0) == TabLifecycleState::Frozen && tabs.views[0]->lifecycleState() == TabLifecycleState::Frozen);
    assert(tabs.views[0]->unsavedInputChecks == 1 && "checked for unsaved input before light sleep");
    assert(tabs.views[0]->discards == 0 && tabs.perf->sleepingTabs().isEmpty());
    assert(tabs.state(1) == TabLifecycleState::Active && "the active tab never sleeps automatically");
    pump(1300);
    assert(tabs.state(0) == TabLifecycleState::Discarded && "long inactivity escalates to full sleep");
    assert(tabs.views[0]->lifecycleState() == TabLifecycleState::Discarded && "the engine really slept it");
    assert(tabs.perf->sleepingTabs() == QList<TabManager::TabId>{tabs.ids[0]});
    // Waking on activation.
    tabs.activate(0);
    assert(tabs.state(0) == TabLifecycleState::Active && tabs.views[0]->restores == 1);
    assert(tabs.views[0]->lifecycleState() == TabLifecycleState::Active);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[3] Off: nothing is frozen or slept automatically, manual sleep still works..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.perf->setSleepAfterMs(100);
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.activate(0);
    tabs.activate(1);
    pump(400);
    assert(tabs.state(0) == TabLifecycleState::Active && tabs.views[0]->transitions == 0);
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    assert(tabs.state(0) == TabLifecycleState::Discarded);
    assert(tabs.perf->metadata(tabs.ids[0]).sleptManually);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[4] Manual sleep never takes the active tab, internal pages or protected tabs..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.add(QStringLiteral("dalinira://newtab/"));
    tabs.add(QStringLiteral("https://dialog.example/"));
    tabs.add(QStringLiteral("https://permission.example/"));
    tabs.add(QStringLiteral("https://download.example/"));
    tabs.add(QStringLiteral("https://loading.example/"));
    tabs.activate(0);
    assert(!tabs.perf->sleepTab(tabs.ids[0]) && "active tab");
    assert(!tabs.perf->sleepTab(tabs.ids[1]) && "internal New Tab page");
    tabs.views[2]->dialog = true;
    tabs.perf->setPageDialogActive(tabs.ids[2], true);
    assert(!tabs.perf->sleepTab(tabs.ids[2]) && "open page dialog");
    tabs.perf->setPermissionPromptActive(tabs.ids[3], true);
    assert(!tabs.perf->sleepTab(tabs.ids[3]) && "permission prompt");
    tabs.perf->setBrowserDownloadActive(tabs.ids[4], true);
    assert(!tabs.perf->sleepTab(tabs.ids[4]) && "page save in progress");
    tabs.views[5]->loading = true;
    assert(!tabs.perf->sleepTab(tabs.ids[5]) && "loading page");
    tabs.perf->setPermissionPromptActive(tabs.ids[3], false);
    assert(tabs.perf->sleepTab(tabs.ids[3]) && "sleepable once the prompt is answered");
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[5] Media tabs are protected unless the user allows sleeping them..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::MemorySaver);
    tabs.perf->setSleepAfterMs(200);
    tabs.perf->setSleepMediaTabs(false);
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.add(QStringLiteral("https://music.example/"));
    tabs.views[1]->setAudible(true);
    tabs.activate(1);
    tabs.activate(0);
    pump(600);
    assert(tabs.state(1) == TabLifecycleState::Active && "a playing tab keeps playing");
    assert(tabs.perf->protectedReasons(tabs.ids[1]).testFlag(ProtectedReason::RecentlyAudible));
    tabs.perf->setSleepMediaTabs(true);
    pump(600);
    assert(tabs.state(1) == TabLifecycleState::Discarded && "allowed by the user");
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[6] Never-sleep sites and pinned tabs stay awake..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::MemorySaver);
    tabs.perf->setSleepAfterMs(200);
    tabs.perf->setSiteAllowlist({QStringLiteral("music.example")});
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.add(QStringLiteral("https://www.music.example/player"));
    tabs.add(QStringLiteral("https://pinned.example/"));
    tabs.add(QStringLiteral("https://plain.example/"));
    tabs.perf->setTabPinned(tabs.ids[2], true);
    tabs.activate(1);
    tabs.activate(2);
    tabs.activate(3);
    tabs.activate(0);
    pump(700);
    assert(tabs.state(1) == TabLifecycleState::Active && "never-sleep site (subdomains included): neither stage");
    assert(tabs.state(2) == TabLifecycleState::Active && "pinned tabs never sleep automatically");
    assert(tabs.state(3) == TabLifecycleState::Discarded);
    assert(tabs.perf->sleepTab(tabs.ids[2]) && "a pinned tab can still be slept manually");
    tabs.perf->setSiteAllowlist({});
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[7] Sleep all other tabs keeps the current tab and protected tabs awake..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Balanced);
    tabs.perf->setSleepAfterMs(60 * 60 * 1000);
    tabs.add(QStringLiteral("https://current.example/"));
    tabs.add(QStringLiteral("https://one.example/"));
    tabs.add(QStringLiteral("https://two.example/"));
    tabs.add(QStringLiteral("https://pinned.example/"));
    tabs.add(QStringLiteral("https://radio.example/"));
    tabs.perf->setTabPinned(tabs.ids[3], true);
    tabs.views[4]->setAudible(true);
    tabs.activate(0);
    const int slept = tabs.perf->sleepOtherTabs(&tabs.window, tabs.ids[0]);
    assert(slept == 2);
    assert(tabs.state(0) == TabLifecycleState::Active);
    assert(tabs.state(1) == TabLifecycleState::Discarded && tabs.state(2) == TabLifecycleState::Discarded);
    assert(tabs.state(3) != TabLifecycleState::Discarded && tabs.state(4) != TabLifecycleState::Discarded);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[8] Memory pressure: Aggressive sleeps background tabs at once..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::MemorySaver);
    tabs.perf->setSleepAfterMs(60 * 60 * 1000);
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.activate(1);
    tabs.activate(0);
    pump(200);
    assert(tabs.state(1) != TabLifecycleState::Discarded);
    tabs.perf->memoryPressureMonitor()->setSimulatedPressureLevel(dalinira::MemoryPressureLevel::Moderate);
    pump(300);
    assert(tabs.state(1) == TabLifecycleState::Discarded);
    assert(tabs.state(0) == TabLifecycleState::Active);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[9] Wake: Sleep and Wake follow the lifecycle; waking restores the same tab once..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);  // only explicit actions
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.activate(1);
    tabs.activate(0);
    // Awake background tab: Sleep available, Wake not.
    assert(tabs.perf->canSleepNow(tabs.ids[1]) && !tabs.perf->canWakeNow(tabs.ids[1]));
    // The tab on screen: neither.
    assert(!tabs.perf->canSleepNow(tabs.ids[0]) && !tabs.perf->canWakeNow(tabs.ids[0]));
    assert(!tabs.perf->wakeTab(tabs.ids[0]) && "an awake tab is not woken again");

    assert(tabs.perf->sleepTab(tabs.ids[1]));
    assert(tabs.state(1) == TabLifecycleState::Discarded);
    // Sleeping tab: Wake available, Sleep not.
    assert(!tabs.perf->canSleepNow(tabs.ids[1]) && tabs.perf->canWakeNow(tabs.ids[1]));

    const int records = tabs.manager.recordCount();
    const int transitions = tabs.views[1]->transitions;
    assert(tabs.perf->wakeTab(tabs.ids[1]));  // at once, not after the timeout
    assert(tabs.state(1) == TabLifecycleState::Active);
    assert(tabs.views[1]->lifecycleState() == TabLifecycleState::Active);
    assert(tabs.views[1]->transitions == transitions + 1 && "one restore, through the adapter");
    assert(tabs.manager.recordCount() == records && tabs.manager.record(tabs.ids[1]) && "the same tab, no new one");
    assert(tabs.perf->canSleepNow(tabs.ids[1]) && !tabs.perf->canWakeNow(tabs.ids[1]));
    assert(!tabs.perf->wakeTab(tabs.ids[1]) && tabs.views[1]->transitions == transitions + 1 &&
           "waking an awake tab does nothing");

    // Activating a sleeping tab wakes it through the same path.
    assert(tabs.perf->sleepTab(tabs.ids[1]));
    const int beforeActivation = tabs.views[1]->transitions;
    tabs.activate(1);
    assert(tabs.state(1) == TabLifecycleState::Active && tabs.views[1]->transitions == beforeActivation + 1);
    assert(tabs.manager.recordCount() == records);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[10] Every tab's page feeds the resource model inputs..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://a.example/"));  // shown
    tabs.add(QStringLiteral("https://b.example/"));  // in the background
    tabs.views[0]->processId = 4242;
    tabs.views[1]->processId = 4343;
    tabs.activate(0);
    const QVector<dalinira::TabResourceInput> inputs = dalinira::TabResourceModel::inputs(tabs.manager);
    assert(inputs.size() == 2);
    for (const dalinira::TabResourceInput &input : inputs) {
      if (input.id == tabs.ids[0]) {
        assert(input.processId == 4242 && input.visible && input.lifecycle == TabLifecycleState::Active);
      } else {
        assert(input.id == tabs.ids[1] && !input.visible && input.lifecycle == TabLifecycleState::Active);
        assert(input.processId == 4343);
      }
    }
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[11] Sleeping records the tab's memory first, then shows it released..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.add(QStringLiteral("https://c.example/"));
    tabs.views[1]->processId = getpid();  // real processes for the real /proc reader
    // Read only a second test-owned process. A contained worker deliberately
    // cannot inspect its uncontained supervisor's /proc memory accounting.
    QProcess memoryPeer;
    memoryPeer.start(QStringLiteral("/usr/bin/sleep"), {QStringLiteral("30")});
    assert(memoryPeer.waitForStarted(1000));
    tabs.views[2]->processId = memoryPeer.processId();
    tabs.activate(2);
    tabs.activate(1);
    tabs.activate(0);
    const dalinira::TabResourceSnapshot awake = tabs.manager.resourceSnapshot(tabs.ids[1]);
    assert(awake.activity == dalinira::TabActivity::Background);
    assert(awake.memory == dalinira::TabMemoryAttribution::Dedicated && awake.tabMemoryBytes > 0);
    // Tab 2 is never looked at before it sleeps: the memory saver's pre-sleep
    // signal alone lets the model record its figure.
    assert(tabs.perf->sleepTab(tabs.ids[2]));
    const dalinira::TabResourceSnapshot asleep = tabs.manager.resourceSnapshot(tabs.ids[2]);
    assert(asleep.activity == dalinira::TabActivity::Sleeping);
    assert(asleep.memory == dalinira::TabMemoryAttribution::Released && asleep.tabMemoryBytes == 0);
    assert(asleep.memoryBeforeSleepBytes > 0);
    assert(tabs.perf->wakeTab(tabs.ids[2]));
    const dalinira::TabResourceSnapshot woke = tabs.manager.resourceSnapshot(tabs.ids[2]);
    assert(woke.activity == dalinira::TabActivity::Background && woke.memory == dalinira::TabMemoryAttribution::Dedicated);
    memoryPeer.terminate();
    assert(memoryPeer.waitForFinished(5000));
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[12] Balanced: memory pressure escalates a light-sleeping tab to full sleep..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Balanced);
    tabs.perf->setSleepAfterMs(300);  // long inactivity threshold stays at its 30-minute default
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.activate(1);
    tabs.activate(0);
    pump(600);
    assert(tabs.state(1) == TabLifecycleState::Frozen);
    assert(tabs.perf->fullSleepDelayMs() == 30 * 60 * 1000);
    tabs.perf->memoryPressureMonitor()->setSimulatedPressureLevel(dalinira::MemoryPressureLevel::Moderate);
    assert(tabs.perf->fullSleepDelayMs() == 300);
    pump(300);
    assert(tabs.state(1) == TabLifecycleState::Discarded && tabs.state(0) == TabLifecycleState::Active);
    tabs.perf->memoryPressureMonitor()->setSimulatedPressureLevel(dalinira::MemoryPressureLevel::Normal);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[13] Unsaved input: light sleep keeps it; no automatic full sleep; manual sleep still works..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Balanced);
    tabs.perf->setSleepAfterMs(300);
    tabs.perf->setBalancedFullSleepAfterMs(700);
    tabs.add(QStringLiteral("https://form.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.views[0]->unsavedInput = true;  // a half-filled registration form
    tabs.activate(0);
    tabs.activate(1);
    pump(550);
    assert(tabs.state(0) == TabLifecycleState::Frozen && "light sleep preserves the typed input");
    assert(tabs.perf->protectedReasons(tabs.ids[0]).testFlag(ProtectedReason::FormOrEditState));
    pump(900);
    assert(tabs.state(0) == TabLifecycleState::Frozen && "long inactivity does not discard unsaved input");
    tabs.perf->memoryPressureMonitor()->setSimulatedPressureLevel(dalinira::MemoryPressureLevel::Critical);
    pump(300);
    assert(tabs.state(0) == TabLifecycleState::Frozen && "nor does memory pressure");
    tabs.perf->memoryPressureMonitor()->setSimulatedPressureLevel(dalinira::MemoryPressureLevel::Normal);
    tabs.perf->setPolicyMode(PerformancePolicyMode::MemorySaver);
    tabs.perf->setSleepAfterMs(300);
    pump(300);
    assert(tabs.state(0) == TabLifecycleState::Frozen && "nor does Aggressive");
    // Waking a light-sleeping tab: no reload, and it is checked again next time.
    tabs.activate(0);
    assert(tabs.state(0) == TabLifecycleState::Active && tabs.views[0]->restores == 0 && tabs.views[0]->discards == 0);
    assert(!tabs.perf->protectedReasons(tabs.ids[0]).testFlag(ProtectedReason::FormOrEditState));
    // The user submitted the form; next time in the background it may fully sleep.
    tabs.views[0]->unsavedInput = false;
    tabs.activate(1);
    pump(700);
    assert(tabs.state(0) == TabLifecycleState::Discarded && tabs.views[0]->unsavedInputChecks == 2);
    // Manual sleep is the user's explicit choice: full sleep even with unsaved input.
    tabs.activate(0);
    tabs.views[0]->unsavedInput = true;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.activate(1);
    assert(tabs.perf->sleepTab(tabs.ids[0]) && tabs.state(0) == TabLifecycleState::Discarded);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[14] Aggressive: full sleep at the (shorter) timeout..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::MemorySaver);
    assert(tabs.perf->effectiveSleepDelayMs() == 30 * 1000 && "Aggressive's default timeout is shorter");
    tabs.perf->setSleepAfterMs(300);
    assert(tabs.perf->fullSleepDelayMs() == 300);
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.activate(1);
    tabs.activate(0);
    pump(150);
    assert(tabs.state(1) == TabLifecycleState::Active);
    pump(450);
    assert(tabs.state(1) == TabLifecycleState::Discarded && tabs.views[1]->discards == 1);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[15] Wake from light sleep: in place, no reload; menu state follows both sleep stages..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Balanced);
    tabs.perf->setSleepAfterMs(200);
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.activate(0);
    tabs.activate(1);
    pump(450);
    assert(tabs.state(0) == TabLifecycleState::Frozen);
    // Light sleep: Wake available, and full Sleep too (the user may free the memory).
    assert(tabs.perf->canWakeNow(tabs.ids[0]) && tabs.perf->canSleepNow(tabs.ids[0]));
    const int records = tabs.manager.recordCount();
    assert(tabs.perf->wakeTab(tabs.ids[0]));
    assert(tabs.state(0) == TabLifecycleState::Active && tabs.views[0]->restores == 0 && "no reload");
    assert(tabs.manager.recordCount() == records);
    assert(!tabs.perf->canWakeNow(tabs.ids[0]) && !tabs.perf->wakeTab(tabs.ids[0]));
    // Manual Sleep from light sleep goes straight to full sleep.
    pump(450);
    assert(tabs.state(0) == TabLifecycleState::Frozen);
    assert(tabs.perf->sleepTab(tabs.ids[0]) && tabs.state(0) == TabLifecycleState::Discarded);
    assert(tabs.perf->metadata(tabs.ids[0]).sleptManually);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[16] Light sleep the engine refuses is not recorded, and is retried after a backoff..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Balanced);
    tabs.perf->setSleepAfterMs(200);
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.views[0]->refuseFrozen = true;
    tabs.activate(0);
    tabs.activate(1);
    int frozenSignals = 0;
    int stateSignals = 0;
    QObject::connect(tabs.perf, &TabPerformanceManager::tabFrozen, [&](TabManager::TabId) { ++frozenSignals; });
    QObject::connect(tabs.perf, &TabPerformanceManager::tabLifecycleStateChanged,
                     [&](TabManager::TabId, TabLifecycleState) { ++stateSignals; });
    const quint64 checksBefore = tabs.perf->deadlineCheckCount();
    pump(700);
    assert(tabs.views[0]->frozenRefusals >= 1 && "the engine was asked");
    assert(tabs.state(0) == TabLifecycleState::Active && "a refused freeze is not recorded");
    assert(tabs.perf->metadata(tabs.ids[0]).freezeCount == 0 && !tabs.perf->metadata(tabs.ids[0]).frozenByDaliNira);
    assert(frozenSignals == 0 && stateSignals == 0 && "nothing announces a state the engine did not reach");
    assert(!tabs.perf->isTabFrozen(tabs.ids[0]));
    // Without the backoff the due tab would be re-dispatched every millisecond.
    assert(tabs.views[0]->frozenRefusals <= 2 && tabs.perf->deadlineCheckCount() - checksBefore < 10);
    // Once the engine accepts, the retry after the backoff freezes it.
    tabs.views[0]->refuseFrozen = false;
    pump(1300);
    assert(tabs.state(0) == TabLifecycleState::Frozen && tabs.views[0]->lifecycleState() == TabLifecycleState::Frozen);
    assert(tabs.perf->metadata(tabs.ids[0]).freezeCount == 1 && frozenSignals == 1);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[17] An engine without sleeping is never asked, offered or reported as sleeping..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::MemorySaver);
    tabs.perf->setSleepAfterMs(100);
    tabs.add(QStringLiteral("https://a.example/"));
    tabs.add(QStringLiteral("https://b.example/"));
    tabs.add(QStringLiteral("https://c.example/"));
    for (FakeEngineView *view : tabs.views) view->lifecycleSupported = false;
    int sleepSignals = 0;
    QObject::connect(tabs.perf, &TabPerformanceManager::tabFrozen, [&](TabManager::TabId) { ++sleepSignals; });
    QObject::connect(tabs.perf, &TabPerformanceManager::tabDiscarded, [&](TabManager::TabId) { ++sleepSignals; });
    QObject::connect(tabs.perf, &TabPerformanceManager::tabAboutToSleep, [&](TabManager::TabId) { ++sleepSignals; });
    tabs.activate(0);
    tabs.activate(1);
    tabs.activate(2);
    tabs.perf->memoryPressureMonitor()->setSimulatedPressureLevel(dalinira::MemoryPressureLevel::Moderate);
    const quint64 checksBefore = tabs.perf->deadlineCheckCount();
    pump(600);
    for (int i = 0; i < 2; ++i) {
      assert(tabs.state(i) == TabLifecycleState::Active);
      assert(tabs.views[i]->sleepRequests == 0 && "the automatic policy never attempts it");
      assert(tabs.views[i]->unsavedInputChecks == 0 && "nor checks the page for it");
      assert(!tabs.perf->canSleepNow(tabs.ids[i]) && "the Sleep menu item is disabled");
      assert(!tabs.perf->sleepTab(tabs.ids[i]));
    }
    assert(tabs.perf->sleepOtherTabs(&tabs.window, tabs.ids[2]) == 0);
    assert(tabs.views[0]->sleepRequests == 0 && tabs.views[1]->sleepRequests == 0);
    assert(sleepSignals == 0 && tabs.perf->sleepingTabs().isEmpty());
    assert(tabs.perf->deadlineCheckCount() - checksBefore < 3 && "no deadline is scheduled for it");
    std::cout << "[PASS]" << std::endl;
  }


  {
    std::cout << "[18] IPC transitions publish state, flags and statistics only after completion..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://async.example/"));
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.activate(1);
    auto *view = tabs.views[0];
    view->asyncLifecycle = true;
    int slept = 0, restored = 0, failed = 0;
    QObject::connect(tabs.perf, &TabPerformanceManager::tabDiscarded, [&](auto) { ++slept; });
    QObject::connect(tabs.perf, &TabPerformanceManager::tabRestored, [&](auto) { ++restored; });
    QObject::connect(tabs.perf, &TabPerformanceManager::tabLifecycleTransitionFailed, [&](auto, auto) { ++failed; });
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    assert(tabs.state(0) == TabLifecycleState::Active && slept == 0);
    assert(tabs.perf->metadata(tabs.ids[0]).discardCount == 0 && !tabs.perf->metadata(tabs.ids[0]).sleptManually);
    assert(!tabs.perf->sleepTab(tabs.ids[0]) && view->requests.size() == 1);
    assert(view->requests[0].userInitiated && "manual sleep intent must reach the engine preflight");
    view->complete(0, true);
    assert(tabs.state(0) == TabLifecycleState::Discarded && slept == 1);
    assert(tabs.perf->metadata(tabs.ids[0]).discardCount == 1 && tabs.perf->metadata(tabs.ids[0]).sleptManually);
    assert(tabs.perf->wakeTab(tabs.ids[0]));
    assert(tabs.state(0) == TabLifecycleState::Discarded && restored == 0);
    assert(!tabs.perf->wakeTab(tabs.ids[0]) && view->requests.size() == 2);
    view->complete(1, false);
    assert(tabs.state(0) == TabLifecycleState::Discarded && restored == 0 && failed == 1);
    assert(tabs.perf->wakeTab(tabs.ids[0]));
    tabs.activate(0);
    assert(tabs.state(0) == TabLifecycleState::Discarded && view->requests.size() == 3 && restored == 0);
    view->complete(2, true);
    assert(tabs.state(0) == TabLifecycleState::Active && restored == 1);
    assert(tabs.perf->metadata(tabs.ids[0]).restoreCount == 1);
    view->complete(0, true); // duplicate reply to an old request
    assert(tabs.state(0) == TabLifecycleState::Active && slept == 1 && restored == 1);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[19] Refusal and timeout leave state unchanged and invalidate late replies..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://async.example/"));
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.activate(1);
    auto *view = tabs.views[0];
    view->asyncLifecycle = true;
    int failed = 0;
    QObject::connect(tabs.perf, &TabPerformanceManager::tabLifecycleTransitionFailed, [&](auto, auto) { ++failed; });
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    view->complete(0, false);
    assert(tabs.state(0) == TabLifecycleState::Active && failed == 1);
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    pump(TabPerformanceManager::kLifecycleTransitionTimeoutMs + 100);
    assert(view->cancellations == 1 && failed == 2 && tabs.state(0) == TabLifecycleState::Active);
    view->complete(1, true);
    assert(tabs.state(0) == TabLifecycleState::Active && tabs.perf->metadata(tabs.ids[0]).discardCount == 0 && failed == 2);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[20] Navigation, activation, transfer and close cancel pending source transitions..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://async.example/"));
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.activate(1);
    auto *view = tabs.views[0];
    view->asyncLifecycle = true;
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    view->navigate(QUrl(QStringLiteral("https://async.example/next")));
    view->complete(0, true);
    assert(tabs.state(0) == TabLifecycleState::Active && view->cancellations == 1);
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    tabs.activate(0);
    view->complete(1, true);
    assert(tabs.state(0) == TabLifecycleState::Active && view->cancellations == 2);
    tabs.activate(1);
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    QWidget otherOwner;
    assert(tabs.manager.transfer(tabs.ids[0], &otherOwner, false));
    view->complete(2, true);
    assert(tabs.state(0) == TabLifecycleState::Active && view->cancellations == 3);
    assert(tabs.manager.transfer(tabs.ids[0], &tabs.window, false));
    tabs.activate(1); // A transfer selects the moved tab; background it again.
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    assert(tabs.manager.remove(tabs.ids[0]));
    view->complete(3, true);
    assert(!tabs.perf->trackedWebTabs().contains(tabs.ids[0]) && view->cancellations == 4);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[shutdown] Destroy a page with an outstanding lifecycle request..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://shutdown.example/"));
    tabs.add(QStringLiteral("https://foreground.example/"));
    tabs.activate(1);
    auto *view = tabs.views[0];
    view->asyncLifecycle = true;
    const auto id = tabs.ids[0];
    assert(tabs.perf->sleepTab(id));
    delete view;
    tabs.views[0] = nullptr;
    assert(!tabs.manager.record(id));
    assert(!tabs.perf->trackedWebTabs().contains(id));
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[21] IPC discard requires a known current form result; cancellation also covers preflight..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://forms.example/"));
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.activate(1);
    auto *view = tabs.views[0];
    view->asyncLifecycle = true;
    view->strictFormState = true;
    view->unknownInput = true;
    assert(!tabs.perf->sleepTab(tabs.ids[0]));
    assert(view->requests.isEmpty() && view->discards == 0 && !tabs.perf->isTabFormDirty(tabs.ids[0]));
    view->unknownInput = false;
    view->deferFormCheck = true;
    assert(tabs.perf->sleepTab(tabs.ids[0]) && view->requests.isEmpty());
    tabs.activate(0);
    view->formChecks[0](false);
    assert(view->requests.isEmpty() && tabs.state(0) == TabLifecycleState::Active);
    tabs.activate(1);
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    view->formChecks[1](false);
    assert(view->requests.size() == 1 && tabs.state(0) == TabLifecycleState::Active);
    view->complete(0, true);
    assert(tabs.state(0) == TabLifecycleState::Discarded && view->discards == 1);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[22] Unknown IPC form checks block automatic discard without a timer loop..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::MemorySaver);
    tabs.perf->setSleepAfterMs(30);
    tabs.add(QStringLiteral("https://forms.example/"));
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.views[0]->strictFormState = true;
    tabs.views[0]->unknownInput = true;
    tabs.activate(1);
    pump(200);
    assert(tabs.views[0]->discards == 0 && tabs.state(0) == TabLifecycleState::Frozen);
    const auto checked = tabs.views[0]->unsavedInputChecks;
    const auto deadlines = tabs.perf->deadlineCheckCount();
    pump(100);
    assert(tabs.views[0]->unsavedInputChecks == checked && tabs.perf->deadlineCheckCount() <= deadlines + 1);
    std::cout << "[PASS]" << std::endl;
  }


  {
    std::cout << "[23] Automatic IPC stages wait for their acknowledgments without deadline polling..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::MemorySaver);
    tabs.perf->setSleepAfterMs(30);
    tabs.add(QStringLiteral("https://async.example/"));
    tabs.add(QStringLiteral("https://active.example/"));
    auto *view = tabs.views[0];
    view->asyncLifecycle = true;
    tabs.activate(1);
    pump(100);
    assert(view->requests.size() == 1 && view->requests[0].target == TabLifecycleState::Frozen);
    assert(tabs.state(0) == TabLifecycleState::Active && tabs.perf->metadata(tabs.ids[0]).freezeCount == 0);
    const auto deadlines = tabs.perf->deadlineCheckCount();
    pump(100);
    assert(view->requests.size() == 1 && tabs.perf->deadlineCheckCount() <= deadlines + 1);
    view->complete(0, true);
    pump(30);
    assert(tabs.state(0) == TabLifecycleState::Frozen && view->requests.size() == 2);
    assert(view->requests[1].target == TabLifecycleState::Discarded && tabs.perf->metadata(tabs.ids[0]).discardCount == 0);
    assert(!view->requests[0].userInitiated && !view->requests[1].userInitiated &&
           "automatic freeze/discard must never acquire permission to prompt");
    view->complete(1, true);
    assert(tabs.state(0) == TabLifecycleState::Discarded && tabs.perf->metadata(tabs.ids[0]).discardCount == 1);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[24] A newly protected page cancels an IPC transition before it applies..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://async.example/"));
    tabs.add(QStringLiteral("https://active.example/"));
    auto *view = tabs.views[0];
    view->asyncLifecycle = true;
    tabs.activate(1);
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    tabs.perf->setPageDialogActive(tabs.ids[0], true);
    view->complete(0, true);
    assert(view->cancellations == 1 && tabs.state(0) == TabLifecycleState::Active);
    assert(tabs.perf->metadata(tabs.ids[0]).discardCount == 0);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[25] Explicit confirmation pauses only its native deadline; activation still cancels..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://confirm.example/"));
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.activate(1);
    auto *view = tabs.views[0];
    view->asyncLifecycle = true;
    int failed = 0;
    QObject::connect(tabs.perf, &TabPerformanceManager::tabLifecycleTransitionFailed, [&](auto, auto) { ++failed; });
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    view->confirmationPending(true);
    pump(TabPerformanceManager::kLifecycleTransitionTimeoutMs + 100);
    assert(view->cancellations == 0 && failed == 0 && tabs.state(0) == TabLifecycleState::Active);
    view->confirmationPending(false);
    view->complete(0, true);
    assert(tabs.state(0) == TabLifecycleState::Discarded && tabs.perf->metadata(tabs.ids[0]).discardCount == 1);
    assert(tabs.perf->wakeTab(tabs.ids[0]));
    view->complete(1, true);
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    view->confirmationPending(true);
    tabs.activate(0);
    view->confirmationPending(false);
    view->complete(2, true);
    assert(view->cancellations == 1 && tabs.state(0) == TabLifecycleState::Active && failed == 0);
    assert(tabs.perf->metadata(tabs.ids[0]).discardCount == 1);
    std::cout << "[PASS]" << std::endl;
  }

  {
    std::cout << "[26] Native work after confirmation still times out and rejects a late completion..." << std::endl;
    Tabs tabs;
    tabs.perf->setPolicyMode(PerformancePolicyMode::Off);
    tabs.add(QStringLiteral("https://confirm.example/"));
    tabs.add(QStringLiteral("https://active.example/"));
    tabs.activate(1);
    auto *view = tabs.views[0];
    view->asyncLifecycle = true;
    int failed = 0;
    QObject::connect(tabs.perf, &TabPerformanceManager::tabLifecycleTransitionFailed, [&](auto, auto) { ++failed; });
    assert(tabs.perf->sleepTab(tabs.ids[0]));
    view->confirmationPending(true);
    view->confirmationPending(false);
    pump(TabPerformanceManager::kLifecycleTransitionTimeoutMs + 100);
    assert(view->cancellations == 1 && failed == 1 && tabs.state(0) == TabLifecycleState::Active);
    view->complete(0, true);
    assert(tabs.state(0) == TabLifecycleState::Active && tabs.perf->metadata(tabs.ids[0]).discardCount == 0);
    std::cout << "[PASS]" << std::endl;
  }

  std::cout << "=== ALL SHARED TAB SLEEPING POLICY TESTS PASSED ===" << std::endl;
  return 0;
}

int main(int argc, char *argv[]) {
#ifdef Q_OS_LINUX
  assert(::prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) == 0);
  // Helper processes can live until process teardown, beyond QApplication.
  // Run the checks in one owned child; this parent has no engine context and
  // keeps its exiting descendants inside the supervised lifetime.
  const pid_t worker = ::fork();
  assert(worker >= 0);
  if (worker == 0) return runPolicyChecks(argc, argv);
  QElapsedTimer execution;
  execution.start();
  int workerStatus = 0;
  bool finished = false;
  while (execution.elapsed() < 75000) {
    const auto waited = ::waitpid(worker, &workerStatus, WNOHANG);
    if (waited == worker) { finished = true; break; }
    if (waited < 0 && errno != EINTR) break;
    QThread::msleep(10);
  }
  assert(finished && "owned policy child exceeded its bounded execution time");
  const int result = WIFEXITED(workerStatus) ? WEXITSTATUS(workerStatus) : 1;
  // Reap only this private worker's exiting children. Never signal or select
  // unrelated processes by name/PID.
  QElapsedTimer cleanup;
  cleanup.start();
  bool complete = false;
  while (cleanup.elapsed() < 5000) {
    int status = 0;
    const pid_t child = ::waitpid(-1, &status, WNOHANG);
    if (child > 0) { std::cout << "Reaped owned helper " << child << std::endl; continue; }
    if (child < 0 && errno == ECHILD) { complete = true; break; }
    if (child < 0 && errno == EINTR) continue;
    QThread::msleep(10);
  }
  assert(complete && "test-owned helpers did not stop after QApplication teardown");
  return result;
#else
  return runPolicyChecks(argc, argv);
#endif
}
