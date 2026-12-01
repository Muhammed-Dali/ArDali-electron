# Standalone prototype of DaliNira's native Wayland Gecko presentation path.
#
# The root build includes only Product.cmake when the explicit native preview
# is enabled. Standalone configuration builds the isolated harnesses below.
# Build the harnesses out of tree, e.g.
#
#   cmake -S browser/native/engine/gecko/wayland -B <scratch>/wayland-proto-build
#   cmake --build <scratch>/wayland-proto-build
#   browser/native/engine/gecko/wayland/tests/run-isolated.sh <scratch>/wayland-proto-build
#
# No add_test(): run synthetic suites only through tests/run-isolated.sh, which
# gives both processes a private runtime directory and HOME and never lets
# them reach the operator's display, Wayland or D-Bus session.
cmake_minimum_required(VERSION 3.21)
if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  include("${CMAKE_CURRENT_SOURCE_DIR}/Product.cmake")
  return()
endif()
project(DaliNiraGeckoWaylandPrototype LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Network WaylandCompositor Test)

# Pure owned-image composition: no compositor, socket, Gecko host or GPU.
add_executable(tst_gecko_wayland_frame tests/tst_gecko_wayland_frame.cpp gecko_wayland_frame.cpp)
target_include_directories(tst_gecko_wayland_frame PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(tst_gecko_wayland_frame PRIVATE Qt6::Gui Qt6::Test)
add_library(dng_wayland_dmabuf_admission STATIC gecko_wayland_dmabuf.cpp gecko_wayland_dmabuf.h
  gecko_wayland_acquire_fence.cpp gecko_wayland_acquire_fence.h)
target_link_libraries(dng_wayland_dmabuf_admission PUBLIC Qt6::Core)
target_include_directories(dng_wayland_dmabuf_admission PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(dng_wayland_dmabuf_admission PRIVATE -Wall -Wextra)
add_executable(tst_gecko_wayland_dmabuf tests/tst_gecko_wayland_dmabuf.cpp)
target_link_libraries(tst_gecko_wayland_dmabuf PRIVATE dng_wayland_dmabuf_admission Qt6::Test)
# Implicit-sync acquire fences; real dma-bufs from /dev/udmabuf (CPU memory:
# kernel fence plumbing only, not GPU evidence).
add_executable(tst_gecko_wayland_acquire_fence tests/tst_gecko_wayland_acquire_fence.cpp)
target_link_libraries(tst_gecko_wayland_acquire_fence PRIVATE dng_wayland_dmabuf_admission Qt6::Test)
# Interim CPU readback of linear GPU images (real udmabufs; not GPU evidence).
add_library(dng_wayland_dmabuf_readback STATIC gecko_wayland_dmabuf_readback.cpp gecko_wayland_dmabuf_readback.h)
target_link_libraries(dng_wayland_dmabuf_readback PUBLIC dng_wayland_dmabuf_admission Qt6::Gui)
target_compile_options(dng_wayland_dmabuf_readback PRIVATE -Wall -Wextra)
add_executable(tst_gecko_wayland_dmabuf_readback tests/tst_gecko_wayland_dmabuf_readback.cpp)
target_link_libraries(tst_gecko_wayland_dmabuf_readback PRIVATE dng_wayland_dmabuf_readback Qt6::Test)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DNG_GPU_DEVICE REQUIRED IMPORTED_TARGET gbm egl glesv2 libdrm)
add_library(dng_wayland_gpu_device STATIC gecko_wayland_gpu_device.cpp gecko_wayland_gpu_device.h
  gecko_wayland_gpu_image_lifecycle.cpp gecko_wayland_gpu_image_lifecycle.h)
target_link_libraries(dng_wayland_gpu_device PUBLIC dng_wayland_dmabuf_admission Qt6::Core PRIVATE PkgConfig::DNG_GPU_DEVICE)
target_compile_options(dng_wayland_gpu_device PRIVATE -Wall -Wextra)
add_executable(tst_gecko_wayland_gpu_device tests/tst_gecko_wayland_gpu_device.cpp)
target_link_libraries(tst_gecko_wayland_gpu_device PRIVATE dng_wayland_gpu_device Qt6::Test)
# GPU-image lifecycle rules (retirement, release, teardown, re-entrancy) with
# fake fences and leases: no EGL/GL device, no render node.
add_executable(tst_gecko_wayland_gpu_lifecycle tests/tst_gecko_wayland_gpu_lifecycle.cpp)
target_link_libraries(tst_gecko_wayland_gpu_lifecycle PRIVATE dng_wayland_gpu_device Qt6::Test)
# Commit-side import state machine (fake device and fences; no EGL/GL).
add_library(dng_wayland_dmabuf_importer STATIC gecko_wayland_dmabuf_importer.cpp gecko_wayland_dmabuf_importer.h)
target_link_libraries(dng_wayland_dmabuf_importer PUBLIC dng_wayland_dmabuf_admission Qt6::Core)
target_compile_options(dng_wayland_dmabuf_importer PRIVATE -Wall -Wextra)
add_executable(tst_gecko_wayland_dmabuf_importer tests/tst_gecko_wayland_dmabuf_importer.cpp)
# The importer over the real device (adapter only; no GPU in the test).
add_library(dng_wayland_gpu_import STATIC gecko_wayland_gpu_import_device.cpp gecko_wayland_gpu_import_device.h)
target_link_libraries(dng_wayland_gpu_import PUBLIC dng_wayland_dmabuf_importer dng_wayland_gpu_device)
target_compile_options(dng_wayland_gpu_import PRIVATE -Wall -Wextra)
target_link_libraries(tst_gecko_wayland_dmabuf_importer PRIVATE dng_wayland_gpu_import Qt6::Test)
set(DNG_NATIVE_GPU_SOURCE "" CACHE PATH "Operator-approved isolated Gecko source copy")
if(DNG_NATIVE_GPU_SOURCE)
  if(NOT EXISTS "${DNG_NATIVE_GPU_SOURCE}/widget/gtk/DngFrameSeal.h")
    message(FATAL_ERROR "isolated native frame-seal header missing")
  endif()
  add_executable(tst_gecko_native_frame_seal tests/tst_gecko_native_frame_seal.cpp)
  target_include_directories(tst_gecko_native_frame_seal PRIVATE "${DNG_NATIVE_GPU_SOURCE}/widget/gtk")
  target_link_libraries(tst_gecko_native_frame_seal PRIVATE Qt6::Test)
endif()

# Strict protocol model only. It is deliberately NOT linked to the product
# compositor or host adapter: neither currently supplies trusted native
# renderer/Qt-presentation observations. Synthetic model PASS is not runtime
# certification and cannot open the existing frame-readiness quarantine.
add_library(dng_trusted_frame_ledger STATIC gecko_trusted_frame_ledger.cpp gecko_trusted_frame_ledger.h)
target_include_directories(dng_trusted_frame_ledger PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dng_trusted_frame_ledger PUBLIC Qt6::Core)
target_compile_options(dng_trusted_frame_ledger PRIVATE -Wall -Wextra)
add_executable(tst_gecko_trusted_frame_ledger tests/tst_gecko_trusted_frame_ledger.cpp)
target_link_libraries(tst_gecko_trusted_frame_ledger PRIVATE dng_trusted_frame_ledger Qt6::Test)
find_package(PkgConfig REQUIRED)
# The endpoint is an absolute socket path handed to wl_display_add_socket()
# (through QWaylandCompositor::setSocketName); an older libwayland would put
# it under XDG_RUNTIME_DIR instead, and QtWaylandCompositor then calls
# qFatal(). The first libwayland release that accepts an absolute name could
# NOT be determined from the files installed here (wayland-server-core.h
# carries no documentation and no changelog is installed); 1.26.0 is the
# only version verified to do so (its socket-path error message joins
# runtime dir + separator + name, and the suite listens on an absolute
# path). The minimum is therefore the verified version, not a guess at the
# oldest working one: lower it only with that release identified.
pkg_check_modules(WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server>=1.26)
pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

set(FRACTIONAL_XML "${WAYLAND_PROTOCOLS_DIR}/staging/fractional-scale/fractional-scale-v1.xml")
set(XDG_SHELL_XML "${WAYLAND_PROTOCOLS_DIR}/stable/xdg-shell/xdg-shell.xml")
set(VIEWPORTER_XML "${WAYLAND_PROTOCOLS_DIR}/stable/viewporter/viewporter.xml")
set(SEAL_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocols/dng-frame-seal-v1.xml")
foreach(xml IN ITEMS "${FRACTIONAL_XML}" "${XDG_SHELL_XML}" "${VIEWPORTER_XML}")
  if(NOT EXISTS "${xml}")
    message(FATAL_ERROR "${xml} not found")
  endif()
endforeach()
set(GEN "${CMAKE_CURRENT_BINARY_DIR}/protocols")
file(MAKE_DIRECTORY "${GEN}")
add_custom_command(
  OUTPUT "${GEN}/fractional-scale-v1-server-protocol.h" "${GEN}/fractional-scale-v1-protocol.c"
  COMMAND "${WAYLAND_SCANNER}" server-header "${FRACTIONAL_XML}" "${GEN}/fractional-scale-v1-server-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" private-code "${FRACTIONAL_XML}" "${GEN}/fractional-scale-v1-protocol.c"
  DEPENDS "${FRACTIONAL_XML}"
  VERBATIM)
set(LINUX_DMABUF_XML "${WAYLAND_PROTOCOLS_DIR}/stable/linux-dmabuf/linux-dmabuf-v1.xml")
if(NOT EXISTS "${LINUX_DMABUF_XML}")
  message(FATAL_ERROR "${LINUX_DMABUF_XML} not found")
endif()
add_custom_command(
  OUTPUT "${GEN}/linux-dmabuf-v1-server-protocol.h" "${GEN}/linux-dmabuf-v1-client-protocol.h"
         "${GEN}/linux-dmabuf-v1-protocol.c"
  COMMAND "${WAYLAND_SCANNER}" server-header "${LINUX_DMABUF_XML}" "${GEN}/linux-dmabuf-v1-server-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" client-header "${LINUX_DMABUF_XML}" "${GEN}/linux-dmabuf-v1-client-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" private-code "${LINUX_DMABUF_XML}" "${GEN}/linux-dmabuf-v1-protocol.c"
  DEPENDS "${LINUX_DMABUF_XML}"
  VERBATIM)
set(TEXT_INPUT_XML "${WAYLAND_PROTOCOLS_DIR}/unstable/text-input/text-input-unstable-v3.xml")
add_custom_command(
  OUTPUT "${GEN}/text-input-unstable-v3-server-protocol.h" "${GEN}/text-input-unstable-v3-protocol.c"
  COMMAND "${WAYLAND_SCANNER}" server-header "${TEXT_INPUT_XML}" "${GEN}/text-input-unstable-v3-server-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" private-code "${TEXT_INPUT_XML}" "${GEN}/text-input-unstable-v3-protocol.c"
  DEPENDS "${TEXT_INPUT_XML}"
  VERBATIM)
# zwp_linux_dmabuf_v1 v4 server: admission/ownership only (no EGL import).
add_library(dng_wayland_linux_dmabuf STATIC gecko_wayland_linux_dmabuf.cpp gecko_wayland_linux_dmabuf.h
  "${GEN}/linux-dmabuf-v1-server-protocol.h" "${GEN}/linux-dmabuf-v1-protocol.c")
target_include_directories(dng_wayland_linux_dmabuf PUBLIC "${GEN}")
target_link_libraries(dng_wayland_linux_dmabuf PUBLIC dng_wayland_dmabuf_admission PkgConfig::WAYLAND_SERVER)
target_compile_options(dng_wayland_linux_dmabuf PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
# A real libwayland client on a socketpair in the same process: protocol
# behaviour only; memfds stand in for dma-bufs (not hardware evidence).
pkg_check_modules(WAYLAND_CLIENT_FOR_TESTS REQUIRED IMPORTED_TARGET wayland-client)
add_executable(tst_gecko_wayland_linux_dmabuf tests/tst_gecko_wayland_linux_dmabuf.cpp
  "${GEN}/linux-dmabuf-v1-client-protocol.h")
target_link_libraries(tst_gecko_wayland_linux_dmabuf PRIVATE dng_wayland_linux_dmabuf
  PkgConfig::WAYLAND_CLIENT_FOR_TESTS Qt6::Test)
add_custom_command(
  OUTPUT "${GEN}/dng-frame-seal-v1-server-protocol.h" "${GEN}/dng-frame-seal-v1-protocol.c"
  COMMAND "${WAYLAND_SCANNER}" server-header "${SEAL_XML}" "${GEN}/dng-frame-seal-v1-server-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" private-code "${SEAL_XML}" "${GEN}/dng-frame-seal-v1-protocol.c"
  DEPENDS "${SEAL_XML}"
  VERBATIM)

set(DNG_WL_SOURCES
  gecko_wayland_dmabuf.cpp
  gecko_wayland_dmabuf.h
  gecko_wayland_acquire_fence.cpp
  gecko_wayland_acquire_fence.h
  gecko_wayland_dmabuf_importer.cpp
  gecko_wayland_dmabuf_importer.h
  gecko_wayland_clipboard.cpp
  gecko_wayland_clipboard.h
  gecko_wayland_text_input.cpp
  gecko_wayland_text_input.h
  "${GEN}/text-input-unstable-v3-server-protocol.h"
  "${GEN}/text-input-unstable-v3-protocol.c"
  gecko_wayland_dmabuf_readback.cpp
  gecko_wayland_dmabuf_readback.h
  gecko_wayland_applied_commit.cpp
  gecko_wayland_applied_commit.h
  gecko_wayland_admission.cpp
  gecko_wayland_admission.h
  gecko_wayland_compositor.cpp
  gecko_wayland_compositor.h
  gecko_wayland_fractional_scale.cpp
  gecko_wayland_fractional_scale.h
  gecko_wayland_frame.cpp
  gecko_wayland_frame.h
  gecko_wayland_keyboard.cpp
  gecko_wayland_keyboard.h
  gecko_wayland_page_window.cpp
  gecko_wayland_page_window.h
  gecko_wayland_session_keyboard.cpp
  gecko_wayland_session_keyboard.h
  "${GEN}/fractional-scale-v1-server-protocol.h"
  "${GEN}/fractional-scale-v1-protocol.c"
  "${GEN}/dng-frame-seal-v1-server-protocol.h"
  "${GEN}/dng-frame-seal-v1-protocol.c"
  # zwp_linux_dmabuf_v1: created only with Options::dmabuf (default off).
  gecko_wayland_linux_dmabuf.cpp
  gecko_wayland_linux_dmabuf.h
  # The only Qt private API use (operator decision 2026-11-17): dmabuf
  # wl_buffers are registered with Qt's buffer table (see the header).
  gecko_wayland_qt_buffer_registry.cpp
  gecko_wayland_qt_buffer_registry.h
  "${GEN}/linux-dmabuf-v1-server-protocol.h"
  "${GEN}/linux-dmabuf-v1-protocol.c")
# The seat keyboard (gecko_wayland_keyboard.cpp) compiles and serializes the
# keymap and keeps the modifier state with xkbcommon. No other Qt private API
# in the libraries (Qt6::GuiPrivate is linked by the test suite only); the
# one exception is gecko_wayland_qt_buffer_registry.cpp
# (Qt6::WaylandCompositorPrivate, exact Qt version checked at runtime).
pkg_check_modules(XKBCOMMON REQUIRED IMPORTED_TARGET xkbcommon)
# The session keyboard (gecko_wayland_session_keyboard.cpp) is a wl_keyboard
# of Qt's own client connection: libwayland-client, like Qt's QPA plugin.
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
find_package(Qt6 REQUIRED COMPONENTS GuiPrivate WaylandCompositorPrivate)

# Two builds of the same sources:
#   dng_gecko_wayland            product-style: no test hooks at all
#   dng_gecko_wayland_testhooks  DNG_WL_TEST_HOOKS (PUBLIC), for the suite only
foreach(lib IN ITEMS dng_gecko_wayland dng_gecko_wayland_testhooks)
  add_library(${lib} STATIC ${DNG_WL_SOURCES})
  target_include_directories(${lib} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${GEN}")
  target_link_libraries(${lib} PUBLIC Qt6::Gui Qt6::Widgets Qt6::WaylandCompositor PkgConfig::WAYLAND_SERVER
                               PRIVATE PkgConfig::XKBCOMMON PkgConfig::WAYLAND_CLIENT
                                       Qt6::WaylandCompositorPrivate)
  target_compile_options(${lib} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
endforeach()
target_compile_definitions(dng_gecko_wayland_testhooks PUBLIC DNG_WL_TEST_HOOKS)

# Build-time proof that the product-style library carries no test hook (and
# that the check itself sees them in the test build).
add_custom_target(dng_wl_check_no_test_hooks ALL
  COMMAND "${CMAKE_COMMAND}" -DNM=${CMAKE_NM}
          -DPRODUCT=$<TARGET_FILE:dng_gecko_wayland>
          -DTESTHOOKS=$<TARGET_FILE:dng_gecko_wayland_testhooks>
          -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_no_test_hooks.cmake"
  DEPENDS dng_gecko_wayland dng_gecko_wayland_testhooks
  VERBATIM)

# Test clients and the suite. dng_wayland_raw_client is a plain libwayland
# client for protocol sequences a toolkit never sends on its own (attach
# without commit, destroying a committed buffer, viewport values, several
# toplevels or connections); it is benign: it never truncates or shrinks a
# pool and never tries to fault the compositor.
add_executable(dng_wayland_test_client tests/wayland_test_client.cpp)
target_link_libraries(dng_wayland_test_client PRIVATE Qt6::Gui)
target_compile_options(dng_wayland_test_client PRIVATE -Wall -Wextra)

set(CLIENT_GEN "${CMAKE_CURRENT_BINARY_DIR}/client-protocols")
file(MAKE_DIRECTORY "${CLIENT_GEN}")
set(PRESENTATION_XML "${WAYLAND_PROTOCOLS_DIR}/stable/presentation-time/presentation-time.xml")
add_custom_command(
  OUTPUT "${CLIENT_GEN}/presentation-time-client-protocol.h" "${CLIENT_GEN}/presentation-time-server-protocol.h"
         "${CLIENT_GEN}/presentation-time-protocol.c"
  COMMAND "${WAYLAND_SCANNER}" client-header "${PRESENTATION_XML}" "${CLIENT_GEN}/presentation-time-client-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" server-header "${PRESENTATION_XML}" "${CLIENT_GEN}/presentation-time-server-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" private-code "${PRESENTATION_XML}" "${CLIENT_GEN}/presentation-time-protocol.c"
  DEPENDS "${PRESENTATION_XML}" VERBATIM)
add_library(dng_wayland_shm_presenter STATIC gecko_wayland_shm_presenter.cpp gecko_wayland_shm_presenter.h
  "${CLIENT_GEN}/presentation-time-protocol.c" "${CLIENT_GEN}/presentation-time-client-protocol.h"
  "${CLIENT_GEN}/presentation-time-server-protocol.h")
target_include_directories(dng_wayland_shm_presenter PRIVATE "${CLIENT_GEN}")
target_link_libraries(dng_wayland_shm_presenter PUBLIC dng_trusted_frame_ledger Qt6::Gui
  PRIVATE Qt6::GuiPrivate PkgConfig::WAYLAND_CLIENT)
target_compile_options(dng_wayland_shm_presenter PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra>)
add_executable(tst_gecko_wayland_presenter tests/tst_gecko_wayland_presenter.cpp)
target_include_directories(tst_gecko_wayland_presenter PRIVATE "${CLIENT_GEN}")
target_link_libraries(tst_gecko_wayland_presenter PRIVATE dng_wayland_shm_presenter Qt6::Widgets Qt6::Test
  Qt6::WaylandCompositor PkgConfig::WAYLAND_SERVER)
set(CLIENT_PROTOCOL_SOURCES)
foreach(pair IN ITEMS "xdg-shell|${XDG_SHELL_XML}" "viewporter|${VIEWPORTER_XML}"
                      "fractional-scale-v1|${FRACTIONAL_XML}" "dng-frame-seal-v1|${SEAL_XML}"
                      "linux-dmabuf-v1|${LINUX_DMABUF_XML}" "text-input-unstable-v3|${TEXT_INPUT_XML}")
  string(REPLACE "|" ";" pair "${pair}")
  list(GET pair 0 name)
  list(GET pair 1 xml)
  add_custom_command(
    OUTPUT "${CLIENT_GEN}/${name}-client-protocol.h" "${CLIENT_GEN}/${name}-protocol.c"
    COMMAND "${WAYLAND_SCANNER}" client-header "${xml}" "${CLIENT_GEN}/${name}-client-protocol.h"
    COMMAND "${WAYLAND_SCANNER}" private-code "${xml}" "${CLIENT_GEN}/${name}-protocol.c"
    DEPENDS "${xml}"
    VERBATIM)
  list(APPEND CLIENT_PROTOCOL_SOURCES "${CLIENT_GEN}/${name}-client-protocol.h" "${CLIENT_GEN}/${name}-protocol.c")
endforeach()
add_executable(dng_wayland_raw_client tests/wayland_raw_client.c ${CLIENT_PROTOCOL_SOURCES})
target_include_directories(dng_wayland_raw_client PRIVATE "${CLIENT_GEN}")
target_link_libraries(dng_wayland_raw_client PRIVATE PkgConfig::WAYLAND_CLIENT)
target_compile_options(dng_wayland_raw_client PRIVATE -Wall -Wextra)
set_source_files_properties(${CLIENT_PROTOCOL_SOURCES} PROPERTIES COMPILE_OPTIONS "-w")

add_executable(tst_gecko_wayland_compositor tests/tst_gecko_wayland_compositor.cpp)
# Qt6::GuiPrivate for the suite only: QWindowSystemInterface key events with
# native scan codes (what a real keyboard produces; QTest's have none).
target_link_libraries(tst_gecko_wayland_compositor PRIVATE dng_gecko_wayland_testhooks Qt6::Test Qt6::GuiPrivate PkgConfig::XKBCOMMON)
target_compile_options(tst_gecko_wayland_compositor PRIVATE -Wall -Wextra)
target_compile_definitions(tst_gecko_wayland_compositor PRIVATE
  DNG_WL_TEST_CLIENT="$<TARGET_FILE:dng_wayland_test_client>"
  DNG_WL_RAW_CLIENT="$<TARGET_FILE:dng_wayland_raw_client>")
add_dependencies(tst_gecko_wayland_compositor dng_wayland_test_client dng_wayland_raw_client)
# Options::dmabuf wiring with an in-process client on the pre-connected fd
# (memfd stand-ins: not GPU, import or presentation evidence).
add_executable(tst_gecko_wayland_compositor_dmabuf tests/tst_gecko_wayland_compositor_dmabuf.cpp
  "${GEN}/linux-dmabuf-v1-client-protocol.h")
target_include_directories(tst_gecko_wayland_compositor_dmabuf PRIVATE "${GEN}")
target_link_libraries(tst_gecko_wayland_compositor_dmabuf PRIVATE dng_gecko_wayland_testhooks dng_wayland_gpu_device Qt6::Test
  PkgConfig::WAYLAND_CLIENT)
target_compile_options(tst_gecko_wayland_compositor_dmabuf PRIVATE -Wall -Wextra)

# GTK3 is the Gecko toolkit; keep this compatibility fixture in the
# standalone prototype only. Nothing is added to the product build.
pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0 gtk+-wayland-3.0)
add_executable(dng_wayland_gtk_client tests/wayland_gtk_client.c)
set_target_properties(dng_wayland_gtk_client PROPERTIES AUTOMOC OFF)
target_link_libraries(dng_wayland_gtk_client PRIVATE PkgConfig::GTK3 PkgConfig::WAYLAND_CLIENT)
target_compile_options(dng_wayland_gtk_client PRIVATE -Wall -Wextra)
target_compile_definitions(tst_gecko_wayland_compositor PRIVATE
  DNG_WL_GTK_CLIENT="$<TARGET_FILE:dng_wayland_gtk_client>")
add_dependencies(tst_gecko_wayland_compositor dng_wayland_gtk_client)

# Phase 2b integration seam, still standalone. Reuse the real launcher,
# authenticated IPC and session implementation; no fake transport APIs.
set(DNG_NATIVE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
set(DNG_WL_HOST_SOURCES
  gecko_wayland_host_connection.cpp gecko_wayland_host_connection.h
  gecko_wayland_presentation_adapter.cpp gecko_wayland_presentation_adapter.h
  gecko_wayland_subsurface_stacking.cpp gecko_wayland_subsurface_stacking.h
  ../gecko_native_display_transport.h ../gecko_presentation_backend.h
  ../gecko_host_process.cpp ../gecko_host_process.h
  ../gecko_runtime.cpp ../gecko_runtime.h
  ../gecko_ipc_server.cpp ../gecko_ipc_server.h
  ../gecko_session.cpp ../gecko_session.h)
add_library(dng_gecko_wayland_host STATIC ${DNG_WL_HOST_SOURCES})
target_compile_features(dng_gecko_wayland_host PUBLIC cxx_std_20)
target_include_directories(dng_gecko_wayland_host PUBLIC "${DNG_NATIVE_ROOT}")
find_package(Qt6 REQUIRED COMPONENTS WaylandClientPrivate)
target_link_libraries(dng_gecko_wayland_host PUBLIC dng_gecko_wayland dng_wayland_gpu_import Qt6::Network
                                             PRIVATE Qt6::WaylandClientPrivate)
target_compile_definitions(dng_gecko_wayland_host PUBLIC DALINIRA_NATIVE_WAYLAND_GPU=1)
target_compile_options(dng_gecko_wayland_host PRIVATE -Wall -Wextra)
add_executable(dng_wayland_synthetic_host tests/wayland_synthetic_host.cpp
  "${CLIENT_GEN}/dng-frame-seal-v1-client-protocol.h" "${CLIENT_GEN}/dng-frame-seal-v1-protocol.c")
target_include_directories(dng_wayland_synthetic_host PRIVATE "${CLIENT_GEN}")
target_link_libraries(dng_wayland_synthetic_host PRIVATE Qt6::Gui Qt6::Network Qt6::GuiPrivate PkgConfig::WAYLAND_CLIENT)
add_executable(tst_gecko_wayland_host tests/tst_gecko_wayland_host.cpp)
target_link_libraries(tst_gecko_wayland_host PRIVATE dng_gecko_wayland_host Qt6::Test)
target_compile_definitions(tst_gecko_wayland_host PRIVATE
  DNG_SYNTHETIC_HOST="$<TARGET_FILE:dng_wayland_synthetic_host>"
  DNG_HOST_APP="${DNG_NATIVE_ROOT}/../resources/gecko-host")
add_dependencies(tst_gecko_wayland_host dng_wayland_synthetic_host)

# Built for review only. Not registered as a test; needs two explicit gates
# and the sealed supervisor, after separate real-engine authorization.
add_executable(dng_wayland_real_probe tests/wayland_real_probe.cpp)
target_link_libraries(dng_wayland_real_probe PRIVATE dng_gecko_wayland_host Qt6::Test)
target_compile_definitions(dng_wayland_real_probe PRIVATE DNG_SYNTHETIC_HOST="$<TARGET_FILE:dng_wayland_synthetic_host>")
add_dependencies(dng_wayland_real_probe dng_wayland_synthetic_host)

# Diagnostic only: separate test-hook library, never linked into the product
# style probe. Requires a third explicit real-run gate in the sealed supervisor.
add_library(dng_gecko_wayland_host_audit STATIC EXCLUDE_FROM_ALL ${DNG_WL_HOST_SOURCES})
target_compile_features(dng_gecko_wayland_host_audit PUBLIC cxx_std_20)
target_include_directories(dng_gecko_wayland_host_audit PUBLIC "${DNG_NATIVE_ROOT}")
target_link_libraries(dng_gecko_wayland_host_audit PUBLIC dng_gecko_wayland_testhooks dng_wayland_gpu_import Qt6::Network)
target_compile_definitions(dng_gecko_wayland_host_audit PUBLIC DALINIRA_NATIVE_WAYLAND_GPU=1)
add_executable(dng_wayland_shm_audit_probe EXCLUDE_FROM_ALL tests/wayland_real_probe.cpp)
target_link_libraries(dng_wayland_shm_audit_probe PRIVATE dng_gecko_wayland_host_audit Qt6::Test)
target_compile_definitions(dng_wayland_shm_audit_probe PRIVATE DNG_SNAPSHOT_AUDIT_PROBE
  DNG_SYNTHETIC_HOST="$<TARGET_FILE:dng_wayland_synthetic_host>")
add_dependencies(dng_wayland_shm_audit_probe dng_wayland_synthetic_host)
