#pragma once

#include <QByteArray>
#include <QString>


namespace dalinira::engine {

// Which display server the desktop session runs, and which Qt / GDK windowing
// backends DaliNira uses on it. Decided once, before QApplication exists,
// because Qt and GDK read QT_QPA_PLATFORM / GDK_BACKEND only at start-up.
//
// Gecko runs in DaliNira's separate host process, whose X11 window is
// embedded into a Qt window: Qt runs on xcb on native X11 sessions and through
// XWayland on Wayland sessions. Native Wayland is an explicit preview until
// security and real desktop acceptance pass; the default remains X11.
enum class DisplayServer { X11, Wayland, Unknown };

struct DisplayEnvironment {
  QByteArray sessionType;     // XDG_SESSION_TYPE
  QByteArray waylandDisplay;  // WAYLAND_DISPLAY
  QByteArray x11Display;      // DISPLAY
  QByteArray qpaPlatform;     // QT_QPA_PLATFORM as the user set it
  QByteArray gdkBackend;      // GDK_BACKEND as the user set it

  static DisplayEnvironment fromProcess();
  DisplayServer session() const;
};

struct DisplayPlan {
  QByteArray qpaPlatform;  // QT_QPA_PLATFORM to set; empty: keep the current value / Qt's choice
  QByteArray gdkBackend;   // GDK_BACKEND to set; empty: keep the current value
  bool engineSupported = true;  // false: the engine cannot show pages on this display
  QString note;            // why the plan overrides the user's or Qt's choice
  bool nativeWayland = false; // explicit preview only until desktop acceptance passes
};

DisplayPlan planDisplay(const DisplayEnvironment &environment, bool nativeWaylandPreview = false);
void applyDisplayPlan(const DisplayPlan &plan);

// Measured only after QGuiApplication initialization. Environment hints never
// establish a native connection or authorize a presentation backend.
enum class DisplayTransport { Unknown, Headless, X11, Wayland };
struct DisplayConnection {
  DisplayTransport transport = DisplayTransport::Unknown;
  bool connected = false;
  bool verifiedXWayland = false; // server advertises XWAYLAND, not a session hint
  QString platform;
};
struct DisplayCapabilities {
  bool presentation = false;
  bool tabReorder = true;
  bool liveTabTransfer = false;
  bool simultaneousSurfaces = false;
  QString reason;
};
DisplayConnection currentDisplayConnection();
DisplayCapabilities displayCapabilities(const DisplayConnection &connection);
bool qtUsesX11();
QString activeDisplayBackend();

}  // namespace dalinira::engine
