# Gecko-only native Debian/Ubuntu and Fedora packages.
# The dedicated, validated Gecko runtime must be supplied explicitly. Building
# a development application without bundling a runtime remains supported.
set(DALINIRA_PACKAGE_DISTRO "" CACHE STRING
    "Distribution the cpack package targets: debian12, ubuntu2404 or fedora")
if(NOT DALINIRA_PACKAGE_DISTRO STREQUAL "" AND NOT DALINIRA_GECKO_RUNTIME_PACKAGE)
  message(FATAL_ERROR "Distribution packages require DALINIRA_GECKO_RUNTIME_PACKAGE")
endif()
if(NOT DALINIRA_PACKAGE_DISTRO STREQUAL "" AND NOT DALINIRA_TOR_RUNTIME_PACKAGE)
  message(FATAL_ERROR "Distribution packages require a verified DALINIRA_TOR_RUNTIME_PACKAGE")
endif()
if(NOT DALINIRA_PACKAGE_DISTRO STREQUAL "")
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tools/check_gecko_release.py"
                  "${DALINIRA_GECKO_RUNTIME_PACKAGE}" RESULT_VARIABLE _gecko_release_result)
  if(NOT _gecko_release_result EQUAL 0)
    message(FATAL_ERROR "Gecko production release input was rejected")
  endif()
endif()

set(CPACK_PACKAGE_NAME "dalinira-browser")
set(CPACK_PACKAGE_VENDOR "Muhammed Dali")
set(CPACK_PACKAGE_CONTACT "Muhammed Dali <dali.nira.12.1453kerinyoli@gmail.com>")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Native Qt/C++ desktop browser with integrated privacy and media tools")
set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/Muhammed-Dali/DaliNira-Browser")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
set(CPACK_PACKAGING_INSTALL_PREFIX "${CMAKE_INSTALL_PREFIX}")
# Disable CPack's own stripping. Fedora's rpmbuild applies separate policies.
set(CPACK_STRIP_FILES OFF)

# ELF dependencies are detected by the native package tools. Gecko owns its
# media pipeline; ffmpeg also supports DaliNira's download/conversion tools.
# ---- Debian 12 and Ubuntu 24.04 (identical package names) ----
set(CPACK_DEBIAN_PACKAGE_SECTION "web")
set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "amd64")
# File name set per distribution below.
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_GENERATE_SHLIBS OFF)
string(REGEX REPLACE "^/" "" _dalinira_prefix_rel "${CMAKE_INSTALL_PREFIX}")
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS_PRIVATE_DIRS "${_dalinira_prefix_rel}/lib/dalinira-browser/gecko")
set(CPACK_DEBIAN_PACKAGE_DEPENDS "qt6-image-formats-plugins, qt6-wayland, libxcb-cursor0, libegl1, libgl1, ffmpeg, bubblewrap, zlib1g")
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "libpulse0")

# ---- Fedora ----
set(CPACK_RPM_PACKAGE_LICENSE "GPL-3.0-only")
set(CPACK_RPM_PACKAGE_GROUP "Applications/Internet")
set(CPACK_RPM_PACKAGE_ARCHITECTURE "x86_64")
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)
set(CPACK_RPM_PACKAGE_AUTOREQ ON)
# The dedicated Gecko libraries under /usr/lib/dalinira-browser/gecko/ are
# private to DaliNira: do not export global RPM Provides for them, and filter
# ONLY those exact bundled private Gecko libraries out of auto-generated
# Requires while keeping full AUTOREQ for all system libraries (GTK3, Qt6,
# Wayland, X11, XCB, EGL, OpenGL, OpenSSL, SQLite, ALSA, DBus, etc.).
# POSIX ERE character classes avoid backslash unescaping in CPackConfig.cmake.
set(CPACK_RPM_PACKAGE_AUTOPROV OFF)
set(CPACK_RPM_SPEC_MORE_DEFINE
    "%global __requires_exclude ^(libclearkey|libfreeblpriv3|libgkcodecs|liblgpllibs|libmozavcodec|libmozavutil|libmozgtk|libmozinference|libmozsandbox|libmozsqlite3|libmozwayland|libnspr4|libnss3|libnssutil3|libplc4|libplds4|libsmime3|libsoftokn3|libssl3|libxul)[.]so([(][^)]*[)])?[(]64bit[)]$")
set(CPACK_RPM_PACKAGE_REQUIRES "qt6-qtimageformats, qt6-qtwayland, xcb-util-cursor, libglvnd-egl, libglvnd-glx, /usr/bin/ffmpeg, /usr/bin/bwrap")
set(CPACK_RPM_PACKAGE_RECOMMENDS "pulseaudio-libs")
set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
    /usr/share/applications /usr/share/icons /usr/share/icons/hicolor
    /usr/share/icons/hicolor/scalable /usr/share/icons/hicolor/scalable/mimetypes
    /usr/share/mime /usr/share/mime/packages)

if(DALINIRA_PACKAGE_DISTRO MATCHES "^(debian12|ubuntu2404)$")
  # Package version 9.0.0-1~debian12 ("~" sorts before a distribution's own
  # 9.0.0-1). The file name avoids "~", which GitHub release assets rename:
  # dalinira-browser_9.0.0-1.debian12_amd64.deb
  set(CPACK_DEBIAN_PACKAGE_RELEASE "1~${DALINIRA_PACKAGE_DISTRO}")
  set(CPACK_DEBIAN_FILE_NAME "${CPACK_PACKAGE_NAME}_${CPACK_PACKAGE_VERSION}-1.${DALINIRA_PACKAGE_DISTRO}_amd64.deb")
elseif(DALINIRA_PACKAGE_DISTRO STREQUAL "fedora")
  set(CPACK_RPM_PACKAGE_RELEASE "1")
  set(CPACK_RPM_PACKAGE_RELEASE_DIST ON)  # adds %{?dist}, e.g. .fc43
  # Fedora strips debug data from Tor and rewrites already-stripped Gecko ELFs.
  # Keep both BRP passes for everything outside the verified runtime trees.
  configure_file("${CMAKE_CURRENT_LIST_DIR}/rpm-strip.sh.in"
                 "${CMAKE_CURRENT_BINARY_DIR}/dalinira-rpm-strip" @ONLY
                 FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                                  GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
  string(APPEND CPACK_RPM_SPEC_MORE_DEFINE
         "\n%global __brp_strip /usr/lib/rpm/brp-strip ${CMAKE_CURRENT_BINARY_DIR}/dalinira-rpm-strip"
         "\n%global __brp_strip_comment_note /usr/lib/rpm/brp-strip-comment-note ${CMAKE_CURRENT_BINARY_DIR}/dalinira-rpm-strip %{__objdump}")
elseif(NOT DALINIRA_PACKAGE_DISTRO STREQUAL "")
  message(FATAL_ERROR "DALINIRA_PACKAGE_DISTRO must be debian12, ubuntu2404 or fedora")
else()
  set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
endif()

include(CPack)
