#include "engine/display_platform.h"

#include <QGuiApplication>
#include <QList>
#include <QLibrary>

namespace dalinira::engine {

namespace {

// QT_QPA_PLATFORM may list fallbacks ("wayland;xcb"); Qt uses the first one
// that loads, and DaliNira plans for the first.
QByteArray firstPlatform(const QByteArray &value, char separator = ';') {
  const QList<QByteArray> entries = value.split(separator);
  return entries.isEmpty() ? QByteArray() : entries.first().trimmed().toLower();
}

void addNote(DisplayPlan &plan, const QString &note) {
  plan.note = plan.note.isEmpty() ? note : plan.note + QLatin1Char(' ') + note;
}

}  // namespace

DisplayEnvironment DisplayEnvironment::fromProcess() {
  DisplayEnvironment environment;
  environment.sessionType = qgetenv("XDG_SESSION_TYPE").trimmed().toLower();
  environment.waylandDisplay = qgetenv("WAYLAND_DISPLAY");
  environment.x11Display = qgetenv("DISPLAY");
  environment.qpaPlatform = qgetenv("QT_QPA_PLATFORM");
  environment.gdkBackend = qgetenv("GDK_BACKEND");
  return environment;
}

DisplayServer DisplayEnvironment::session() const {
  if (sessionType == "wayland") return DisplayServer::Wayland;
  if (sessionType == "x11") return DisplayServer::X11;
  if (!waylandDisplay.isEmpty()) return DisplayServer::Wayland;
  if (!x11Display.isEmpty()) return DisplayServer::X11;
  return DisplayServer::Unknown;
}

DisplayPlan planDisplay(const DisplayEnvironment &environment, bool nativeWaylandPreview) {
  DisplayPlan plan;
  const QByteArray requested = firstPlatform(environment.qpaPlatform);
  if (requested == "offscreen" || requested == "minimal") return plan;  // headless tooling
  if (nativeWaylandPreview && environment.session() == DisplayServer::Wayland && requested != "xcb") {
    if (!environment.waylandDisplay.isEmpty()) {
      // QPA tries xcb if the Wayland plugin or connection cannot initialize.
      // The caller must still select Gecko's transport from the actual Qt display.
      plan.qpaPlatform = environment.x11Display.isEmpty() ? "wayland" : "wayland;xcb";
      plan.gdkBackend = "wayland";
      plan.nativeWayland = true;
      return plan;
    }
    if (environment.x11Display.isEmpty()) {
      plan.engineSupported = false;
      addNote(plan, QStringLiteral("Neither a Wayland display nor an X11 fallback is available."));
      return plan;
    }
    addNote(plan, QStringLiteral("WAYLAND_DISPLAY is unavailable; using the X11 fallback."));
  }
  if (environment.x11Display.isEmpty()) {
    plan.engineSupported = false;
    addNote(plan, environment.session() == DisplayServer::Wayland
        ? QStringLiteral("Native Wayland preview is not selected and no X11 compatibility display is available.")
        : QStringLiteral("Gecko needs an X11 display; none is available."));
    return plan;
  }
  if (environment.session() == DisplayServer::Wayland && plan.note.isEmpty()) {
    addNote(plan, requested == "xcb"
        ? QStringLiteral("Qt xcb was requested; using X11 transport in the Wayland session.")
        : QStringLiteral("Using X11 transport in the Wayland session to retain Gecko GPU acceleration. "
                         "The native Wayland preview uses software rendering."));
  }
  if (requested != "xcb") {
    plan.qpaPlatform = "xcb";
    if (!requested.isEmpty())
      addNote(plan, QStringLiteral("Gecko pages are embedded through X11; using xcb instead of QT_QPA_PLATFORM=%1.")
                        .arg(QString::fromLatin1(environment.qpaPlatform)));
  }
  // Qt's GTK dialogs on the same X server (the host chooses its own backend).
  if (firstPlatform(environment.gdkBackend, ',') != "x11") {
    plan.gdkBackend = "x11";
    if (!environment.gdkBackend.isEmpty())
      addNote(plan, QStringLiteral("Using GDK_BACKEND=x11 to match Qt's X11 transport."));
  }
  return plan;
}

void applyDisplayPlan(const DisplayPlan &plan) {
  if (!plan.qpaPlatform.isEmpty()) qputenv("QT_QPA_PLATFORM", plan.qpaPlatform);
  if (!plan.gdkBackend.isEmpty()) qputenv("GDK_BACKEND", plan.gdkBackend);
}

DisplayConnection currentDisplayConnection() {
  DisplayConnection result;
  if (!qGuiApp) return result;
  result.platform = QGuiApplication::platformName();
  if (result.platform == QLatin1String("offscreen") || result.platform == QLatin1String("minimal")) {
    result.transport = DisplayTransport::Headless;
    return result;
  }
#if defined(QT_FEATURE_wayland) && QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
#if QT_CONFIG(wayland)
  if (result.platform.startsWith(QLatin1String("wayland"))) {
    auto *native = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>();
    if (native && native->display()) { result.transport = DisplayTransport::Wayland; result.connected = true; }
    return result;
  }
#endif
#endif
#if QT_CONFIG(xcb)
  if (result.platform == QLatin1String("xcb")) {
    auto *native = qGuiApp->nativeInterface<QNativeInterface::QX11Application>();
    if (native && native->connection() && native->display()) {
      result.transport = DisplayTransport::X11;
      result.connected = true;
      // Query only Qt's existing display. Never open another display based on
      // DISPLAY/WAYLAND_DISPLAY. Older XWayland may omit this extension; false
      // means unverified server kind, not proof of a native Xorg session.
      using Query = int (*)(decltype(native->display()), const char *, int *, int *, int *);
      const auto query = reinterpret_cast<Query>(QLibrary::resolve(QStringLiteral("libX11.so.6"), "XQueryExtension"));
      int opcode=0,event=0,error=0;
      result.verifiedXWayland = query && query(native->display(), "XWAYLAND", &opcode, &event, &error);
    }
  }
#endif
  return result;
}

DisplayCapabilities displayCapabilities(const DisplayConnection &connection) {
  DisplayCapabilities caps;
  if (!connection.connected) {
    caps.reason = QStringLiteral("No native display connection; headless operation is not presentation support.");
    return caps;
  }
  if (connection.transport == DisplayTransport::X11) {
    caps.presentation = true;
  } else if (connection.transport == DisplayTransport::Wayland) {
    caps.reason = QStringLiteral("Native Wayland Gecko presentation requires an authenticated compositor/surface "
                                 "transport; X11 embedding cannot be used on this connection.");
  }
  if (!caps.presentation && caps.reason.isEmpty()) caps.reason = QStringLiteral("Unsupported display connection.");
  return caps;
}

bool qtUsesX11() {
  const auto connection = currentDisplayConnection();
  return connection.connected && connection.transport == DisplayTransport::X11;
}

QString activeDisplayBackend() {
  const auto connection = currentDisplayConnection();
  if (connection.transport == DisplayTransport::Wayland) return QStringLiteral("wayland");
  if (connection.transport == DisplayTransport::X11)
    return connection.verifiedXWayland ? QStringLiteral("xwayland") : QStringLiteral("x11-server-unverified");
  return connection.platform.isEmpty() ? QStringLiteral("unknown") : connection.platform;
}

}  // namespace dalinira::engine
