#include <QApplication>
#include <iostream>
#include "engine/display_platform.h"
using namespace dalinira::engine;
#define CHECK(x) do { if(!(x)){std::cerr<<"FAIL line "<<__LINE__<<std::endl;return 1;} } while(false)
int main(int argc,char **argv) {
  CHECK(currentDisplayConnection().transport==DisplayTransport::Unknown);
  QApplication app(argc,argv);
  const auto actual=currentDisplayConnection();
  CHECK(actual.transport==DisplayTransport::Headless && !actual.connected);
  qputenv("DISPLAY",":99999");qputenv("WAYLAND_DISPLAY","not-a-real-connection");qputenv("XDG_SESSION_TYPE","wayland");qputenv("QT_QPA_PLATFORM","wayland");
  CHECK(currentDisplayConnection().transport==DisplayTransport::Headless);
  CHECK(!qtUsesX11());CHECK(activeDisplayBackend()==QLatin1String("offscreen"));
  CHECK(!displayCapabilities(actual).presentation);
  CHECK(!displayCapabilities({DisplayTransport::Wayland,false,false,"wayland"}).presentation);
  CHECK(!displayCapabilities({DisplayTransport::Unknown,true,false,"unknown"}).presentation);
  CHECK(displayCapabilities({DisplayTransport::X11,true,false,"xcb"}).presentation);
  CHECK(displayCapabilities({DisplayTransport::X11,true,true,"xcb"}).presentation);
  const auto native=displayCapabilities({DisplayTransport::Wayland,true,false,"wayland"});
  CHECK(!native.presentation);
  CHECK(!native.reason.isEmpty());
  const auto gecko=displayCapabilities({DisplayTransport::X11,true,true,"xcb"});
  CHECK(gecko.tabReorder && !gecko.liveTabTransfer && !gecko.simultaneousSurfaces);
  // Native Wayland presentation is not installed. The compatibility plan
  // must say so even when the user did not explicitly request a QPA plugin.
  DisplayEnvironment explicitX11{"x11","stale-wayland",":0",{}, {}};
  CHECK(explicitX11.session()==DisplayServer::X11);
  CHECK(planDisplay(explicitX11).qpaPlatform=="xcb");
  auto fallback=planDisplay({"wayland","wayland-1",":0",{}, {}});
  CHECK(fallback.engineSupported && fallback.qpaPlatform=="xcb" && !fallback.note.isEmpty());
  auto mixed=planDisplay({"wayland","wayland-1",":0","xcb","wayland"});
  CHECK(mixed.engineSupported && mixed.gdkBackend=="x11");
  auto unsupported=planDisplay({"wayland","wayland-1",{},"wayland",{}});
  CHECK(!unsupported.engineSupported && !unsupported.note.isEmpty());
  const auto preview=planDisplay({"wayland","wayland-1",{},"wayland",{}},true);
  CHECK(preview.engineSupported && preview.nativeWayland && preview.qpaPlatform=="wayland" && preview.gdkBackend=="wayland");
  CHECK(!planDisplay({"wayland","wayland-1",":0","xcb",{}},true).nativeWayland);
  CHECK(!planDisplay(explicitX11,true).nativeWayland);
  CHECK(!planDisplay({"wayland",{},{},{},{}},true).engineSupported);
  auto withFallback=planDisplay({"wayland","wayland-1",":0",{},{}},true);
  CHECK(withFallback.nativeWayland && withFallback.qpaPlatform=="wayland;xcb");
  auto missingWayland=planDisplay({"wayland",{},":0",{},{}},true);
  CHECK(missingWayland.engineSupported && !missingWayland.nativeWayland && missingWayland.qpaPlatform=="xcb");
  for (const QByteArray platform : {QByteArray("offscreen"),QByteArray("minimal")}) {
    auto tooling=planDisplay({"wayland","wayland-1",{},platform,{}});
    CHECK(tooling.engineSupported && tooling.qpaPlatform.isEmpty());
  }
  std::cout<<"PASS actual Qt connection ignores spoofed environment; Gecko display capability matrix fails closed"<<std::endl;
}
