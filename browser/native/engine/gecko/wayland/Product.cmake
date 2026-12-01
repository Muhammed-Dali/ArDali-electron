# Product integration uses the existing transport without synthetic/test hooks.
find_package(Qt6 6.5 REQUIRED COMPONENTS WaylandCompositor WaylandCompositorPrivate WaylandClientPrivate)
pkg_check_modules(DNG_PRODUCT_WL_SERVER REQUIRED IMPORTED_TARGET wayland-server>=1.26)
pkg_check_modules(DNG_PRODUCT_WL_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(DNG_PRODUCT_XKB REQUIRED IMPORTED_TARGET xkbcommon)
pkg_get_variable(DNG_PRODUCT_PROTOCOLS wayland-protocols pkgdatadir)
find_program(DNG_PRODUCT_SCANNER wayland-scanner REQUIRED)
set(DNG_PRODUCT_GEN "${CMAKE_CURRENT_BINARY_DIR}/protocols")
file(MAKE_DIRECTORY "${DNG_PRODUCT_GEN}")
set(DNG_PRODUCT_GENERATED)
foreach(name IN ITEMS fractional-scale-v1 dng-frame-seal-v1 linux-dmabuf-v1 text-input-unstable-v3)
  if(name STREQUAL "fractional-scale-v1")
    set(xml "${DNG_PRODUCT_PROTOCOLS}/staging/fractional-scale/fractional-scale-v1.xml")
  elseif(name STREQUAL "text-input-unstable-v3")
    set(xml "${DNG_PRODUCT_PROTOCOLS}/unstable/text-input/text-input-unstable-v3.xml")
  elseif(name STREQUAL "linux-dmabuf-v1")
    set(xml "${DNG_PRODUCT_PROTOCOLS}/stable/linux-dmabuf/linux-dmabuf-v1.xml")
  else()
    set(xml "${CMAKE_CURRENT_SOURCE_DIR}/protocols/dng-frame-seal-v1.xml")
  endif()
  add_custom_command(
    OUTPUT "${DNG_PRODUCT_GEN}/${name}-server-protocol.h" "${DNG_PRODUCT_GEN}/${name}-protocol.c"
    COMMAND "${DNG_PRODUCT_SCANNER}" server-header "${xml}" "${DNG_PRODUCT_GEN}/${name}-server-protocol.h"
    COMMAND "${DNG_PRODUCT_SCANNER}" private-code "${xml}" "${DNG_PRODUCT_GEN}/${name}-protocol.c"
    DEPENDS "${xml}" VERBATIM)
  list(APPEND DNG_PRODUCT_GENERATED "${DNG_PRODUCT_GEN}/${name}-server-protocol.h" "${DNG_PRODUCT_GEN}/${name}-protocol.c")
endforeach()
add_library(dalinira-native-wayland STATIC
  gecko_wayland_dmabuf.cpp gecko_wayland_dmabuf.h
  gecko_wayland_acquire_fence.cpp gecko_wayland_acquire_fence.h
  gecko_wayland_dmabuf_importer.cpp gecko_wayland_dmabuf_importer.h
  gecko_wayland_clipboard.cpp gecko_wayland_clipboard.h
  gecko_wayland_text_input.cpp gecko_wayland_text_input.h
  gecko_wayland_dmabuf_readback.cpp gecko_wayland_dmabuf_readback.h
  gecko_wayland_applied_commit.cpp gecko_wayland_admission.cpp
  gecko_wayland_compositor.cpp gecko_wayland_fractional_scale.cpp
  gecko_wayland_linux_dmabuf.cpp gecko_wayland_linux_dmabuf.h
  gecko_wayland_qt_buffer_registry.cpp gecko_wayland_qt_buffer_registry.h
  gecko_wayland_frame.cpp gecko_wayland_keyboard.cpp
  gecko_wayland_page_window.cpp gecko_wayland_session_keyboard.cpp
  gecko_wayland_display_watchdog.cpp gecko_wayland_display_watchdog.h
  gecko_wayland_host_connection.cpp gecko_wayland_presentation_adapter.cpp
  gecko_wayland_subsurface_stacking.cpp gecko_wayland_subsurface_stacking.h
  ${DNG_PRODUCT_GENERATED})
target_include_directories(dalinira-native-wayland PRIVATE "${DNG_PRODUCT_GEN}")
target_link_libraries(dalinira-native-wayland PUBLIC dalinira-gecko-adapter Qt6::WaylandCompositor
  PRIVATE PkgConfig::DNG_PRODUCT_WL_SERVER PkgConfig::DNG_PRODUCT_WL_CLIENT PkgConfig::DNG_PRODUCT_XKB
          Qt6::WaylandCompositorPrivate   # gecko_wayland_qt_buffer_registry.cpp only
          Qt6::WaylandClientPrivate)      # gecko_wayland_subsurface_stacking.cpp only
target_compile_options(dalinira-native-wayland PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra>)
option(DALINIRA_NATIVE_WAYLAND_GPU "Build the native GPU device; does not enable transport/defaults" OFF)
if(DALINIRA_NATIVE_WAYLAND_GPU)
  pkg_check_modules(DNG_PRODUCT_GPU REQUIRED IMPORTED_TARGET gbm egl glesv2 libdrm)
  target_sources(dalinira-native-wayland PRIVATE gecko_wayland_gpu_device.cpp gecko_wayland_gpu_device.h
    gecko_wayland_gpu_image_lifecycle.cpp gecko_wayland_gpu_image_lifecycle.h
    gecko_wayland_gpu_import_device.cpp gecko_wayland_gpu_import_device.h
    gecko_wayland_gl_presenter.cpp gecko_wayland_gl_presenter.h)
  target_link_libraries(dalinira-native-wayland PRIVATE PkgConfig::DNG_PRODUCT_GPU)
  target_compile_definitions(dalinira-native-wayland PUBLIC DALINIRA_NATIVE_WAYLAND_GPU=1)
endif()
# Ninja re-runs this target's AUTOGEN step only for inputs in its depfile (the
# directory's list files and scanned headers). Toggling DALINIRA_NATIVE_WAYLAND_GPU
# adds/removes Q_OBJECT headers without touching any of them, which left
# mocs_compilation.cpp stale. file(CONFIGURE) rewrites this stamp only when its
# content changes, and include() makes it a list file of this directory, so it is
# an explicit AUTOGEN input and an ON<->OFF flip deterministically re-runs moc.
# (AUTOGEN_TARGET_DEPENDS files are only order-only inputs under Ninja.)
set(DNG_PRODUCT_AUTOGEN_STAMP "${CMAKE_CURRENT_BINARY_DIR}/dalinira-native-wayland-autogen-config.cmake")
file(CONFIGURE OUTPUT "${DNG_PRODUCT_AUTOGEN_STAMP}"
  CONTENT "# Generated; do not edit.\n# DALINIRA_NATIVE_WAYLAND_GPU=@DALINIRA_NATIVE_WAYLAND_GPU@\n" @ONLY)
include("${DNG_PRODUCT_AUTOGEN_STAMP}")
