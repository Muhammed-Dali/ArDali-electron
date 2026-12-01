#pragma once

#include <QObject>
#include <QSocketNotifier>
#include <QString>

#include <atomic>
#include <functional>
#include <memory>

namespace dalinira::engine::wayland {

// Verified statically against Qt 6.12.1 libQt6WaylandClient.so:
//   QWaylandDisplay::QWaylandDisplay sets mReconnect = qEnvironmentVariableIsSet("QT_WAYLAND_RECONNECT")
//   (presence check, NOT integer value check; setting "0" still enables reconnect!).
//   When enabled and an embedded child QWindow (QWaylandSubSurface) is live,
//   QWaylandDisplay::reconnect() dereferences a null proxy on placeholder screen
//   (SIGSEGV at +0x8). When unset, QWaylandDisplay::checkWaylandError() calls _exit(-1),
//   skipping Gecko/Tor/session teardown unless WaylandDisplayWatchdog intercepts first.
struct WaylandReconnectPolicyResult {
  bool wasSet = false;
  QString previousValue;
  bool unsetApplied = false;
};

// Unconditionally unsets QT_WAYLAND_RECONNECT before QApplication creation in
// Native Wayland mode so inherited desktop variables (e.g. KDE Plasma's
// QT_WAYLAND_RECONNECT=1) or unsafe user overrides cannot trigger Qt 6.12's
// crashing subsurface reconnect path.
WaylandReconnectPolicyResult disableUnsafeQtWaylandReconnect();

// Detects real outer Wayland compositor disconnection using authoritative
// libwayland-client error & socket state (wl_display_get_error / POLLERR|POLLHUP|POLLNVAL),
// NEVER treating screenRemoved / monitor unplug alone as a disconnect.
//
// Guarantees:
//   - displayLost(reason) is emitted at most once (reentrancy-safe, idempotent).
//   - Healthy monitor unplug / screen switch emits ZERO disconnect signals.
//   - Injectable Probe allows deterministic offline unit testing without
//     crashing any compositor or spawning virtual displays.
class WaylandDisplayWatchdog final : public QObject {
  Q_OBJECT

 public:
  struct Probe {
    // Returns false iff the wl_display pointer itself is gone/null.
    std::function<bool()> displayAlive;
    // Returns wl_display_get_error(display) (0 = healthy, non-zero errno/protocol error).
    std::function<int()> displayError;
    // Returns non-blocking poll() revents on wl_display_get_fd(display) (POLLERR/POLLHUP/POLLNVAL).
    std::function<short()> pollEvents;
  };

  explicit WaylandDisplayWatchdog(QObject *parent = nullptr);
  ~WaylandDisplayWatchdog() override;

  // Production binding to Qt's live QWaylandApplication display + fd notifiers.
  // Returns false when Qt is not running on a live Wayland display.
  bool attachToQtWayland();

  // Deterministic test binding with injectable libwayland probe callbacks.
  void attachProbe(Probe probe);

  // Detaches notifiers without emitting displayLost. Safe to call repeatedly.
  void stop();

  // Evaluates the real Wayland connection state right now.
  // Returns true iff a real Wayland connection loss was detected (or already latched).
  bool checkNow();

  // Connected to QGuiApplication::screenRemoved: verifies whether the underlying
  // Wayland display actually broke. Normal monitor unplug leaves wl_display healthy
  // and does NOT emit displayLost.
  void onScreenRemoved();

  bool isDisplayLost() const noexcept { return lost_.load(std::memory_order_acquire); }
  QString lossReason() const { return lossReason_; }

 signals:
  void displayLost(const QString &reason);

 private:
  void latchLoss(const QString &reason);

  Probe probe_;
  std::unique_ptr<QSocketNotifier> readNotifier_;
  std::unique_ptr<QSocketNotifier> exceptionNotifier_;
  std::atomic<bool> lost_{false};
  bool checking_ = false;
  QString lossReason_;
};

// Reentrancy-safe fail-closed shutdown coordinator executed when the outer
// Wayland display is lost. Keeps each step explicit and testable offline:
//   1. Mark outer display lost (stop all further Wayland/EGL/subsurface calls)
//   2. Save normal browser sessions (Tor tabs strictly excluded by SessionStore)
//   3. Disable Tor sessions (stop C Tor + jailed Tor Gecko + wipe ephemeral dirs)
//   4. Shut down Gecko host + private Wayland compositor + GPU device
//   5. Exit cleanly (bounded fail-closed fallback if event loop wedges)
struct WaylandFailClosedShutdownHooks {
  std::function<void(const QString &reason)> markDisplayLost;
  std::function<void()> saveNormalSessions;
  std::function<void()> disableTorSessions;
  std::function<void()> shutdownGeckoAndTransport;
  std::function<void(int exitCode)> requestAppExit;
};

class WaylandFailClosedShutdownCoordinator final {
 public:
  explicit WaylandFailClosedShutdownCoordinator(WaylandFailClosedShutdownHooks hooks);

  // Executes the ordered shutdown sequence at most once (idempotent & reentrancy-safe).
  // Returns true on the first invocation that performed shutdown, false if already triggered.
  bool trigger(const QString &reason);
  bool wasTriggered() const noexcept { return triggered_.load(std::memory_order_acquire); }

 private:
  WaylandFailClosedShutdownHooks hooks_;
  std::atomic<bool> triggered_{false};
};

}  // namespace dalinira::engine::wayland
