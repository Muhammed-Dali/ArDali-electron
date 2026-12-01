#include "gecko_wayland_display_watchdog.h"

#include <QGuiApplication>

#include <cerrno>
#include <cstring>
#include <poll.h>
#include <wayland-client-core.h>

namespace dalinira::engine::wayland {

WaylandReconnectPolicyResult disableUnsafeQtWaylandReconnect() {
  WaylandReconnectPolicyResult res;
  if (qEnvironmentVariableIsSet("QT_WAYLAND_RECONNECT")) {
    res.wasSet = true;
    res.previousValue = qEnvironmentVariable("QT_WAYLAND_RECONNECT");
    res.unsetApplied = qunsetenv("QT_WAYLAND_RECONNECT");
  }
  return res;
}

WaylandDisplayWatchdog::WaylandDisplayWatchdog(QObject *parent) : QObject(parent) {}

WaylandDisplayWatchdog::~WaylandDisplayWatchdog() {
  stop();
}

bool WaylandDisplayWatchdog::attachToQtWayland() {
  stop();
  if (!qGuiApp || !QGuiApplication::platformName().startsWith(QLatin1String("wayland"))) {
    return false;
  }
  auto *wlApp = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
  if (!wlApp || !wlApp->display()) {
    return false;
  }

  wl_display *initialDisplay = wlApp->display();
  const int initialFd = wl_display_get_fd(initialDisplay);
  if (initialFd < 0) {
    return false;
  }

  probe_.displayAlive = []() -> bool {
    if (!qGuiApp) return false;
    auto *wl = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    return wl && wl->display() != nullptr;
  };
  probe_.displayError = []() -> int {
    if (!qGuiApp) return EPIPE;
    auto *wl = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (!wl || !wl->display()) return EPIPE;
    return wl_display_get_error(wl->display());
  };
  probe_.pollEvents = []() -> short {
    if (!qGuiApp) return POLLHUP;
    auto *wl = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (!wl || !wl->display()) return POLLHUP;
    const int fd = wl_display_get_fd(wl->display());
    if (fd < 0) return POLLNVAL;
    struct pollfd pfd {};
    pfd.fd = fd;
    pfd.events = POLLERR | POLLHUP;
    const int rc = ::poll(&pfd, 1, 0);
    if (rc < 0) {
      return errno == EINTR ? short(0) : short(POLLERR);
    }
    return rc > 0 ? pfd.revents : short(0);
  };

  readNotifier_ = std::make_unique<QSocketNotifier>(initialFd, QSocketNotifier::Read, this);
  exceptionNotifier_ = std::make_unique<QSocketNotifier>(initialFd, QSocketNotifier::Exception, this);
  connect(readNotifier_.get(), &QSocketNotifier::activated, this, [this] { checkNow(); });
  connect(exceptionNotifier_.get(), &QSocketNotifier::activated, this, [this] { checkNow(); });
  connect(qGuiApp, &QGuiApplication::screenRemoved, this, [this](QScreen *) { onScreenRemoved(); });
  return true;
}

void WaylandDisplayWatchdog::attachProbe(Probe probe) {
  stop();
  probe_ = std::move(probe);
}

void WaylandDisplayWatchdog::stop() {
  if (readNotifier_) {
    readNotifier_->setEnabled(false);
    readNotifier_.reset();
  }
  if (exceptionNotifier_) {
    exceptionNotifier_->setEnabled(false);
    exceptionNotifier_.reset();
  }
}

bool WaylandDisplayWatchdog::checkNow() {
  if (lost_.load(std::memory_order_acquire)) return true;
  if (checking_) return false;
  checking_ = true;

  QString reason;
  if (probe_.displayAlive && !probe_.displayAlive()) {
    reason = QStringLiteral("Wayland display handle became null");
  } else if (probe_.displayError) {
    const int err = probe_.displayError();
    if (err != 0) {
      reason = QStringLiteral("wl_display_get_error=%1 (%2)")
                   .arg(err)
                   .arg(QString::fromLocal8Bit(std::strerror(err)));
    }
  }
  if (reason.isEmpty() && probe_.pollEvents) {
    const short rev = probe_.pollEvents();
    if ((rev & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
      reason = QStringLiteral("Wayland display fd hangup/error (revents=0x%1)")
                   .arg(static_cast<unsigned int>(rev), 0, 16);
    }
  }

  checking_ = false;
  if (!reason.isEmpty()) {
    latchLoss(reason);
    return true;
  }
  return false;
}

void WaylandDisplayWatchdog::onScreenRemoved() {
  // Monitor unplug / screen change alone is NEVER treated as a compositor crash:
  // we only fire displayLost if the authoritative wl_display error or socket
  // hangup check confirms the Wayland connection actually broke.
  checkNow();
}

void WaylandDisplayWatchdog::latchLoss(const QString &reason) {
  bool expected = false;
  if (!lost_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
    return;
  }
  lossReason_ = reason;
  stop();
  emit displayLost(reason);
}

WaylandFailClosedShutdownCoordinator::WaylandFailClosedShutdownCoordinator(
    WaylandFailClosedShutdownHooks hooks)
    : hooks_(std::move(hooks)) {}

bool WaylandFailClosedShutdownCoordinator::trigger(const QString &reason) {
  bool expected = false;
  if (!triggered_.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
    return false;
  }
  if (hooks_.markDisplayLost) hooks_.markDisplayLost(reason);
  if (hooks_.saveNormalSessions) hooks_.saveNormalSessions();
  if (hooks_.disableTorSessions) hooks_.disableTorSessions();
  if (hooks_.shutdownGeckoAndTransport) hooks_.shutdownGeckoAndTransport();
  if (hooks_.requestAppExit) hooks_.requestAppExit(1);
  return true;
}

}  // namespace dalinira::engine::wayland
