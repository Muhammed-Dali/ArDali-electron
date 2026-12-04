cmake_minimum_required(VERSION 3.20)
project(DaliNiraBrowser VERSION 9.0.1 LANGUAGES CXX)

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
  set(CMAKE_INSTALL_PREFIX "/usr" CACHE PATH "Default install prefix" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# One form-state algorithm for Gecko's fixed actor (and the shared tests).
set(DALINIRA_UNSAVED_INPUT_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/browser/native/desktop_tabs/unsaved_input.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DALINIRA_UNSAVED_INPUT_SOURCE}")
file(READ "${DALINIRA_UNSAVED_INPUT_SOURCE}" DALINIRA_UNSAVED_INPUT_SCRIPT)
configure_file(browser/native/desktop_tabs/unsaved_input_script.h.in
  "${CMAKE_CURRENT_BINARY_DIR}/generated/unsaved_input_script.h" @ONLY)
set_source_files_properties(browser/native/engine/engine_view.cpp PROPERTIES
  INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/generated")
# One reader-mode extraction, packaged into Gecko's fixed actor.
set(DALINIRA_READER_ARTICLE_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/browser/native/core/resources/reader_article.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DALINIRA_READER_ARTICLE_SOURCE}")
file(READ "${DALINIRA_READER_ARTICLE_SOURCE}" DALINIRA_READER_ARTICLE_SCRIPT)
string(STRIP "${DALINIRA_READER_ARTICLE_SCRIPT}" DALINIRA_READER_ARTICLE_SCRIPT)
configure_file(browser/native/core/reader_article_script.h.in
  "${CMAKE_CURRENT_BINARY_DIR}/generated/reader_article_script.h" @ONLY)
set(DALINIRA_AUDIO_RUNTIME_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/browser/native/audio/resources/audio_effects_runtime.js.in")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DALINIRA_AUDIO_RUNTIME_SOURCE}")
file(READ "${DALINIRA_AUDIO_RUNTIME_SOURCE}" DALINIRA_AUDIO_RUNTIME)
configure_file(browser/native/audio/audio_effects_runtime.h.in
  "${CMAKE_CURRENT_BINARY_DIR}/generated/audio_effects_runtime.h" @ONLY)
set_source_files_properties(browser/native/audio/web_audio_effects_controller.cpp PROPERTIES
  INCLUDE_DIRECTORIES "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(DALINIRA_AUDIO_PROBE_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/resources/audio_graph_probe.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DALINIRA_AUDIO_PROBE_SOURCE}")
file(READ "${DALINIRA_AUDIO_PROBE_SOURCE}" DALINIRA_AUDIO_PROBE)
configure_file(browser/native/tests/audio_graph_probe.h.in
  "${CMAKE_CURRENT_BINARY_DIR}/generated/audio_graph_probe.h" @ONLY)

option(DALINIRA_BUILD_TESTS "Build DaliNira's test executables and register its tests" ON)
option(DALINIRA_ENABLE_ASAN "Enable AddressSanitizer for developer builds" OFF)
option(DALINIRA_ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer for developer builds" OFF)
if(DALINIRA_ENABLE_ASAN OR DALINIRA_ENABLE_UBSAN)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    message(FATAL_ERROR "DaliNira sanitizer options currently support GCC and Clang only")
  endif()
  set(DALINIRA_SANITIZER_FLAGS)
  if(DALINIRA_ENABLE_ASAN)
    list(APPEND DALINIRA_SANITIZER_FLAGS -fsanitize=address)
  endif()
  if(DALINIRA_ENABLE_UBSAN)
    list(APPEND DALINIRA_SANITIZER_FLAGS -fsanitize=undefined)
  endif()
  add_compile_options(${DALINIRA_SANITIZER_FLAGS} -fno-omit-frame-pointer)
  add_link_options(${DALINIRA_SANITIZER_FLAGS})
endif()

# DaliNira runs Mozilla Gecko only, in its own host process (the Gecko
# adapter below). No Chromium (QtWebEngine) or WebKitGTK is built or linked.
find_package(Qt6 6.4 REQUIRED COMPONENTS
  Core
  Gui
  Widgets
  PrintSupport
  Network
  Svg
  Concurrent
  DBus
)
find_package(SQLite3 REQUIRED)
# FindSQLite3 names its target SQLite3::SQLite3 since CMake 4.1 and
# SQLite::SQLite3 before (Debian 12: 3.25, Ubuntu 24.04: 3.28).
if(NOT TARGET SQLite3::SQLite3 AND TARGET SQLite::SQLite3)
  add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
endif()
find_package(OpenSSL REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PSL REQUIRED IMPORTED_TARGET libpsl)
link_libraries(PkgConfig::PSL)
pkg_check_modules(LIBSECRET IMPORTED_TARGET libsecret-1)
if(LIBSECRET_FOUND)
  add_compile_definitions(DALINIRA_HAS_LIBSECRET=1)
  link_libraries(PkgConfig::LIBSECRET)
endif()
find_program(NODE_EXECUTABLE node REQUIRED)

include_directories(
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/core
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/desktop_tabs
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/newtab
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/audio
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/pulse
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/passwords
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/eq
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/settings
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/session
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/downloads
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/translate
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/i18n
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/engine
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/onboarding
)

# -------------------------------------------------------------
# DALI Lang Web Audio DSP & Policy generation
# -------------------------------------------------------------
set(DALI_WEB_OUTPUT_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/browser/dali/web-output-audiophile.dl)
set(DALI_WEB_OUTPUT_MODULE ${CMAKE_CURRENT_BINARY_DIR}/dali/web-output-audiophile.generated.js)
set(DALI_WEB_EQ32_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/browser/dali/web-equalizer-32.dl)
set(DALI_WEB_EQ32_MODULE ${CMAKE_CURRENT_BINARY_DIR}/dali/web-equalizer-32.generated.js)
set(DALI_WEB_COMPRESSOR_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/browser/dali/web-dynamic-compressor.dl)
set(DALI_WEB_COMPRESSOR_MODULE ${CMAKE_CURRENT_BINARY_DIR}/dali/web-dynamic-compressor.generated.js)
set(DALI_WEB_LIMITER_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/browser/dali/web-limiter.dl)
set(DALI_WEB_LIMITER_MODULE ${CMAKE_CURRENT_BINARY_DIR}/dali/web-limiter.generated.js)
set(DALI_WEB_BASS_ENHANCER_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/browser/dali/web-bass-enhancer.dl)
set(DALI_WEB_BASS_ENHANCER_MODULE ${CMAKE_CURRENT_BINARY_DIR}/dali/web-bass-enhancer.generated.js)
set(DALI_WEB_AUTO_GAIN_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/browser/dali/web-auto-gain.dl)
set(DALI_WEB_AUTO_GAIN_MODULE ${CMAKE_CURRENT_BINARY_DIR}/dali/web-auto-gain.generated.js)

add_custom_command(
  OUTPUT ${DALI_WEB_OUTPUT_MODULE} ${DALI_WEB_EQ32_MODULE} ${DALI_WEB_COMPRESSOR_MODULE} ${DALI_WEB_LIMITER_MODULE} ${DALI_WEB_BASS_ENHANCER_MODULE} ${DALI_WEB_AUTO_GAIN_MODULE}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/dali
  COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/scripts/compile-dali-preset.js ${DALI_WEB_OUTPUT_SOURCE} ${DALI_WEB_OUTPUT_MODULE}
  COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/scripts/compile-dali-preset.js ${DALI_WEB_EQ32_SOURCE} ${DALI_WEB_EQ32_MODULE}
  COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/scripts/compile-dali-preset.js ${DALI_WEB_COMPRESSOR_SOURCE} ${DALI_WEB_COMPRESSOR_MODULE}
  COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/scripts/compile-dali-preset.js ${DALI_WEB_LIMITER_SOURCE} ${DALI_WEB_LIMITER_MODULE}
  COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/scripts/compile-dali-preset.js ${DALI_WEB_BASS_ENHANCER_SOURCE} ${DALI_WEB_BASS_ENHANCER_MODULE}
  COMMAND ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/scripts/compile-dali-preset.js ${DALI_WEB_AUTO_GAIN_SOURCE} ${DALI_WEB_AUTO_GAIN_MODULE}
  DEPENDS
    ${DALI_WEB_OUTPUT_SOURCE}
    ${DALI_WEB_EQ32_SOURCE}
    ${DALI_WEB_COMPRESSOR_SOURCE}
    ${DALI_WEB_LIMITER_SOURCE}
    ${DALI_WEB_BASS_ENHANCER_SOURCE}
    ${DALI_WEB_AUTO_GAIN_SOURCE}
    ${CMAKE_CURRENT_SOURCE_DIR}/browser/scripts/compile-dali-preset.js
    ${CMAKE_CURRENT_SOURCE_DIR}/dali-lang/src/index.js
    ${CMAKE_CURRENT_SOURCE_DIR}/dali-lang/src/compiler-web-audio.js
  VERBATIM
)
add_custom_target(dalinira-web-output-dali DEPENDS ${DALI_WEB_OUTPUT_MODULE} ${DALI_WEB_EQ32_MODULE} ${DALI_WEB_COMPRESSOR_MODULE} ${DALI_WEB_LIMITER_MODULE} ${DALI_WEB_BASS_ENHANCER_MODULE} ${DALI_WEB_AUTO_GAIN_MODULE})

set(DALI_MANIFEST ${CMAKE_CURRENT_SOURCE_DIR}/browser/dali/browser.dali)
set(DALI_POLICY_GENERATOR ${CMAKE_CURRENT_SOURCE_DIR}/browser/scripts/generate-browser-policy.js)
set(DALI_POLICY_JSON ${CMAKE_CURRENT_BINARY_DIR}/browser_policy.json)

file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/assets/new-tab)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/assets/new-tab/icons)
# configure_file (unlike file(COPY)) re-copies a catalog whenever it changes,
# so tests that read build/i18n never see stale translations.
foreach(I18N_FILE languages.json translations/tr.json translations/en.json
                  translations/ar.json translations/fr.json)
  configure_file(${CMAKE_CURRENT_SOURCE_DIR}/i18n/${I18N_FILE}
                 ${CMAKE_CURRENT_BINARY_DIR}/i18n/${I18N_FILE} COPYONLY)
endforeach()

foreach(NTP_ASSET dalinira-flow-blue.png google.ico duckduckgo.ico startpage.ico mojeek.ico)
  configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/new-tab/${NTP_ASSET}
    ${CMAKE_CURRENT_BINARY_DIR}/assets/new-tab/${NTP_ASSET}
    COPYONLY
  )
endforeach()
foreach(NTP_ICON appearance.svg settings.svg search.svg grid.svg clock.svg cards.svg close.svg)
  configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/browser-icons/${NTP_ICON}
    ${CMAKE_CURRENT_BINARY_DIR}/assets/new-tab/icons/${NTP_ICON}
    COPYONLY
  )
endforeach()
configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-128.png
  ${CMAKE_CURRENT_BINARY_DIR}/assets/new-tab/dalinira-browser.png
  COPYONLY
)

add_custom_command(
  OUTPUT ${DALI_POLICY_JSON}
  COMMAND ${NODE_EXECUTABLE} ${DALI_POLICY_GENERATOR} ${DALI_MANIFEST} ${DALI_POLICY_JSON}
  DEPENDS ${DALI_MANIFEST} ${DALI_POLICY_GENERATOR} ${CMAKE_CURRENT_SOURCE_DIR}/dali-lang/src/index.js
  VERBATIM
)
add_custom_target(dalinira-browser-policy DEPENDS ${DALI_POLICY_JSON})

# -------------------------------------------------------------
# Source list
# -------------------------------------------------------------
set(CORE_SOURCES
  browser/native/core/application_identity.cpp
  browser/native/core/single_instance.cpp
  browser/native/core/web_app_installer.cpp
  browser/native/core/default_browser_integration.cpp
  browser/native/core/browser_profile_service.cpp
  browser/native/core/browser_permission_policy.cpp
  browser/native/core/site_permission_prompt_bubble.cpp
  browser/native/core/site_controls_bubble.cpp
  browser/native/core/bookmark_bar_reorder.cpp
  browser/native/core/performance_diagnostics.cpp
  browser/native/core/browser_policy.cpp
  browser/native/core/security_utils.cpp
  browser/native/core/browser_icons.cpp
  browser/native/core/search_engine_definition.cpp
  browser/native/core/search_suggestion_service.cpp
  browser/native/core/domain_normalizer.cpp
  browser/native/core/history_candidate_provider.cpp
  browser/native/core/bookmark_candidate_provider.cpp
  browser/native/core/frequent_sites_candidate_provider.cpp
   browser/native/core/composite_navigation_candidate_provider.cpp
  browser/native/core/address_input_resolver.cpp
  browser/native/core/adult_content_protection.cpp
  browser/native/core/keyboard_shortcut_service.cpp
  browser/native/core/engine_settings_scope.cpp
  browser/native/core/retired_engine_migration.cpp
)

set(NEWTAB_SOURCES
  browser/native/newtab/new_tab_asset_resolver.cpp
  browser/native/newtab/new_tab_html.cpp
  browser/native/newtab/new_tab_scheme.cpp
  browser/native/newtab/new_tab_background_store.cpp
)

set(DESKTOP_TABS_SOURCES
  browser/native/desktop_tabs/tab_manager.cpp
  browser/native/desktop_tabs/tab_performance_manager.cpp
  browser/native/desktop_tabs/tab_lifecycle_adapter.cpp
  browser/native/desktop_tabs/tab_resource_model.cpp
  browser/native/desktop_tabs/system_memory_pressure_monitor.cpp
  browser/native/desktop_tabs/tab_throbber.cpp
  browser/native/desktop_tabs/tab_hover_card.cpp
  browser/native/desktop_tabs/tab_appearance.cpp
  browser/native/desktop_tabs/tab_layout_model.cpp
  browser/native/desktop_tabs/tab_strip_animator.cpp
  browser/native/desktop_tabs/tab_strip_widget.cpp
  browser/native/desktop_tabs/tab_search_popup.cpp
  browser/native/desktop_tabs/find_bar_widget.cpp
  browser/native/desktop_tabs/tab_group_model.cpp
  browser/native/desktop_tabs/tab_group_popup.cpp
  browser/native/desktop_tabs/tab_group_launcher_popup.cpp
  browser/native/desktop_tabs/tab_drag_session.cpp
  browser/native/desktop_tabs/tab_window_registry.cpp
  browser/native/desktop_tabs/detached_tab_window_controller.cpp
  browser/native/desktop_tabs/tab_drag_controller.cpp
  browser/native/desktop_tabs/platform/tab_drag_platform.cpp
)

set(SESSION_SOURCES
  browser/native/session/session_store.cpp
)

set(SETTINGS_SOURCES
  browser/native/settings/feedback_links.cpp
  browser/native/settings/settings_page.cpp
  browser/native/settings/settings_appearance_preview.cpp
  browser/native/settings/settings_content_section.cpp
  browser/native/settings/settings_performance_section.cpp
  browser/native/settings/settings_privacy_section.cpp
  browser/native/settings/settings_languages_section.cpp
  browser/native/settings/settings_shortcuts_section.cpp
  browser/native/webapp/web_app_quick_launcher_settings.cpp
)

set(ONBOARDING_SOURCES
  browser/native/onboarding/browser_data_importer.cpp
  browser/native/onboarding/import_step.cpp
  browser/native/onboarding/layout_step.cpp
  browser/native/onboarding/search_privacy_step.cpp
  browser/native/onboarding/ready_step.cpp
  browser/native/onboarding/onboarding_manager.cpp
  browser/native/onboarding/onboarding_step.cpp
  browser/native/onboarding/onboarding_view.cpp
  browser/native/onboarding/welcome_step.cpp
  browser/native/onboarding/aurora_wave_background.cpp
  browser/native/onboarding/onboarding_window.cpp
)

set(AUDIO_SOURCES
  browser/native/audio/audio_platform_policy.cpp
  browser/native/audio/web_audio_effects_controller.cpp
  browser/native/audio/audio_effects_page.cpp
  browser/native/audio/audio_device_manager.cpp
  browser/native/audio/audio_capture_service.cpp
)

set(EQ_SOURCES
  browser/native/eq/eq_preset_repository.cpp
  browser/native/eq/eq_preset_page.cpp
)

set(SITE_PROTECTION_SOURCES
  browser/native/core/site_protection_service.cpp
  browser/native/core/site_protection_settings.cpp
  browser/native/core/tracker_stats_store.cpp
)

set(PASSWORDS_SOURCES
  browser/native/passwords/device_keyring.cpp
  browser/native/passwords/credential_vault.cpp
  browser/native/passwords/credential_vault_manager.cpp
  browser/native/passwords/vault_unlock_dialog.cpp
  browser/native/passwords/vault_backup_dialog.cpp
  browser/native/passwords/password_manager_page.cpp
  browser/native/passwords/lang_password_popup.cpp
  browser/native/passwords/lang_password_page.cpp
)

set(PULSE_SOURCES
  browser/native/pulse/song_finder_settings.cpp
  browser/native/pulse/song_fingerprint.cpp
  browser/native/pulse/song_recognition_service.cpp
  browser/native/pulse/big_listen_button.cpp
  browser/native/pulse/song_finder_page.cpp
  browser/native/pulse/song_finder_settings_page.cpp
  browser/native/pulse/pulse_toolbar_button.cpp
)

set(DOWNLOADS_SOURCES
  browser/native/downloads/media_download_service.cpp
  browser/native/downloads/media_download_page.cpp
  browser/native/downloads/local_media_routing.cpp
  browser/native/downloads/local_media_delivery.cpp
  browser/native/downloads/local_media_player_page.cpp
  browser/native/downloads/general_download_manager.cpp
  browser/native/downloads/download_ui_model.cpp
  browser/native/downloads/download_toolbar_ui.cpp
  browser/native/downloads/yt_dlp_update_manager.cpp
  browser/native/downloads/media_platform_registry.cpp
  browser/native/downloads/media_page_url_resolver.cpp
  browser/native/downloads/download_desktop_actions.cpp
)

set(TRANSLATE_SOURCES
  browser/native/translate/translate_service.cpp
  browser/native/translate/translation_secret_store.cpp
  browser/native/translate/providers/libretranslate_provider.cpp
  browser/native/translate/providers/deepl_provider.cpp
  browser/native/translate/providers/google_cloud_provider.cpp
  browser/native/translate/providers/google_gtx_provider.cpp
  browser/native/translate/language_detector.cpp
  browser/native/translate/page_translator.cpp
  browser/native/translate/translate_bubble_popup.cpp
)

set(I18N_SOURCES
  browser/native/i18n/language_manager.cpp
)

set(WINDOW_SOURCES
  browser/native/browser_window.cpp
  browser/native/window/caption_button.cpp
  browser/native/bookmarks/bookmark_editor.cpp
  browser/native/bookmarks/bookmark_visuals.cpp
  browser/native/bookmarks/bookmarks_library.cpp
  browser/native/browser_window_menus.cpp
  browser/native/browser_window_page_actions.cpp
  browser/native/browser_window_quick_access.cpp
  browser/native/browser_window_shortcuts.cpp
  browser/native/browser_window_web_app_launcher.cpp
  browser/native/webapp/web_app_quick_launcher.cpp
  browser/native/webapp/web_app_panel_host.cpp
  browser/native/layout/bookmark_bar_controller.cpp
  browser/native/layout/browser_layout.cpp
  browser/native/layout/theme_catalog.cpp
  browser/native/layout/browser_layout_controller.cpp
  browser/native/layout/browser_side_panel.cpp
  browser/native/layout/side_panel_quick_access_widget.cpp
  browser/native/layout/side_panel_bookmarks_widget.cpp
  browser/native/layout/browser_side_panel_controller.cpp
  browser/native/layout/navigation_controls_controller.cpp
)

set(ENGINE_SOURCES
  browser/native/engine/engine_backend.cpp
  browser/native/engine/engine_view.cpp
  browser/native/engine/engine_profile.cpp
  browser/native/engine/engine_storage_manager.cpp
  browser/native/engine/display_platform.cpp
)

# The Gecko engine: a separate Gecko host process (the adapter library:
# launcher, authenticated IPC, session, X11 embedder) and its backend in the
# browser. It is always built; the Gecko runtime (the GRE) comes from
# DALINIRA_GECKO_DEVELOPMENT_RUNTIME for development or is installed beside the
# browser (lib/dalinira-browser/gecko, DALINIRA_GECKO_RUNTIME_PACKAGE).
# Test builds only: the Gecko host package keeps its test hooks (the network
# filter's diagnostics, the blocker's test page cases). Off: they are removed
# from the package (tools/package_gecko_host.py), as for any release.
option(DALINIRA_GECKO_TEST_HOOKS "Package the Gecko host's test hooks (testing builds only)" OFF)
# Original Mozilla-signed uBlock Origin XPI bundled with the Gecko host
# (browser/resources/gecko-host/distribution/extensions/uBlock0@raymondhill.net.xpi)
set(DALINIRA_GECKO_DEVELOPMENT_RUNTIME "" CACHE PATH
    "Development Gecko runtime (a Nightly objdir's dist/bin) for the Gecko host tests")
# A packaged Gecko runtime (the GRE directory a package installs as
# lib/dalinira-browser/gecko). Empty: packages hold the host application only.
set(DALINIRA_GECKO_RUNTIME_PACKAGE "" CACHE PATH
    "Gecko runtime (GRE) directory to install as lib/dalinira-browser/gecko")
set(DALINIRA_TOR_RUNTIME_PACKAGE "" CACHE PATH
    "Verified C Tor directory to stage beside the browser and install with it")
# Kept for scripts and caches that still pass it; Gecko is always built.
set(DALINIRA_ENABLE_GECKO ON CACHE INTERNAL "Gecko is DaliNira's only engine" FORCE)
add_compile_definitions(DALINIRA_BUILD_GECKO=1)
  set(GECKO_BACKEND_SOURCES
    browser/native/newtab/gecko_new_tab_controller.cpp
    browser/native/newtab/gecko_new_tab_controller.h
    browser/native/engine/gecko/gecko_backend.cpp
    browser/native/engine/gecko/gecko_backend.h
    browser/native/engine/gecko/gecko_engine_view.cpp
    browser/native/engine/gecko/gecko_engine_view.h
    browser/native/engine/gecko/gecko_presentation_surface.cpp
    browser/native/engine/gecko/gecko_presentation_surface.h
    browser/native/engine/gecko/gecko_shortcut_router.cpp
    browser/native/engine/gecko/gecko_shortcut_router.h
    browser/native/engine/x11_top_level_geometry.cpp
    browser/native/engine/x11_top_level_geometry.h)
  pkg_check_modules(DALINIRA_GECKO_XCB REQUIRED IMPORTED_TARGET xcb xcb-res)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  # CMake < 3.29 (Debian 12: 3.25, Ubuntu 24.04: 3.28) does not implement the
  # TEST_LAUNCHER target property; wrap executable-target add_test() invocations
  # with scripts/isolated-test-run.py so every test still runs under Landlock.
  if(CMAKE_VERSION VERSION_LESS "3.29")
    function(add_test)
      set(_args ${ARGN})
      list(FIND _args "COMMAND" _cmd_idx)
      if(_cmd_idx GREATER_EQUAL 0)
        math(EXPR _bin_idx "${_cmd_idx} + 1")
        list(LENGTH _args _len)
        if(_bin_idx LESS _len)
          list(GET _args ${_bin_idx} _bin)
          if(TARGET "${_bin}")
            get_target_property(_type "${_bin}" TYPE)
            if(_type STREQUAL "EXECUTABLE")
              list(REMOVE_AT _args ${_bin_idx})
              list(INSERT _args ${_bin_idx} "${Python3_EXECUTABLE}" "-I" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/isolated-test-run.py" "$<TARGET_FILE:${_bin}>")
            endif()
          endif()
        endif()
      endif()
      _add_test(${_args})
    endfunction()
  endif()
  set(DALINIRA_GECKO_HOST_APP_DIR "${CMAKE_CURRENT_BINARY_DIR}/gecko-host")
  file(GLOB_RECURSE GECKO_HOST_INPUTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/gecko-host/*")
  add_custom_command(OUTPUT "${DALINIRA_GECKO_HOST_APP_DIR}/omni.ja"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/package_gecko_host.py"
      "${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/gecko-host" "${DALINIRA_GECKO_HOST_APP_DIR}"
      "${DALINIRA_UNSAVED_INPUT_SOURCE}"
      "${CMAKE_CURRENT_BINARY_DIR}/dali"
      "${DALINIRA_READER_ARTICLE_SOURCE}"
      "test-hooks=$<IF:$<BOOL:${DALINIRA_GECKO_TEST_HOOKS}>,on,off>"
    DEPENDS ${GECKO_HOST_INPUTS} "${CMAKE_CURRENT_SOURCE_DIR}/tools/package_gecko_host.py"
      "${CMAKE_CURRENT_SOURCE_DIR}/browser/native/translate/resources/translate_engine.js"
      "${DALINIRA_AUDIO_RUNTIME_SOURCE}" "${CMAKE_CURRENT_SOURCE_DIR}/browser/native/audio/audio_platform_policy.cpp"
      "${DALINIRA_AUDIO_PROBE_SOURCE}"
      ${DALI_WEB_OUTPUT_MODULE} ${DALI_WEB_EQ32_MODULE} ${DALI_WEB_COMPRESSOR_MODULE}
      ${DALI_WEB_LIMITER_MODULE} ${DALI_WEB_BASS_ENHANCER_MODULE} ${DALI_WEB_AUTO_GAIN_MODULE}
      "${DALINIRA_UNSAVED_INPUT_SOURCE}" "${DALINIRA_READER_ARTICLE_SOURCE}" VERBATIM)
  add_custom_target(dalinira-gecko-host-package DEPENDS "${DALINIRA_GECKO_HOST_APP_DIR}/omni.ja")
  add_dependencies(dalinira-gecko-host-package dalinira-web-output-dali)
  # A package built without test hooks (as a release is) holds none of them.
  # Under the same Landlock runner as every other test (DALINIRA_TEST_LANDLOCK
  # is defined further down, with the test infrastructure).
  if(DALINIRA_BUILD_TESTS)
  add_test(NAME browser-gecko-host-package-no-test-hooks
    COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/scripts/isolated-test-run.py"
      "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_gecko_host_package.py" --package
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/package_gecko_host.py" "${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/gecko-host"
      "${CMAKE_CURRENT_BINARY_DIR}/gecko-host-no-test-hooks" "${DALINIRA_UNSAVED_INPUT_SOURCE}"
      "${CMAKE_CURRENT_BINARY_DIR}/dali" "${DALINIRA_READER_ARTICLE_SOURCE}")
  set_tests_properties(browser-gecko-host-package-no-test-hooks PROPERTIES TIMEOUT 60 LABELS "gecko;security")
  endif()
  add_library(dalinira-gecko-adapter STATIC
    browser/native/engine/gecko/gecko_presentation_backend.h
    browser/native/engine/gecko/gecko_runtime.cpp
    browser/native/engine/gecko/gecko_runtime.h
    browser/native/engine/gecko/gecko_host_process.cpp
    browser/native/engine/gecko/gecko_host_process.h
    browser/native/engine/gecko/gecko_ipc_server.cpp
    browser/native/engine/gecko/gecko_ipc_server.h
    browser/native/engine/gecko/gecko_session.cpp
    browser/native/engine/gecko/gecko_session.h
    browser/native/engine/gecko/gecko_x11_embedder.cpp
    browser/native/engine/gecko/gecko_x11_embedder.h)
  add_dependencies(dalinira-gecko-adapter dalinira-gecko-host-package)
  # Only what the adapter uses: not the directory-wide libraries.
  set_property(TARGET dalinira-gecko-adapter PROPERTY LINK_LIBRARIES "")
  target_link_libraries(dalinira-gecko-adapter PUBLIC Qt6::Core Qt6::Network Qt6::Widgets PkgConfig::DALINIRA_GECKO_XCB)
  if(DALINIRA_GECKO_DEVELOPMENT_RUNTIME)
    target_compile_definitions(dalinira-gecko-adapter PRIVATE
      DALINIRA_GECKO_HOST_APP_DIR="${DALINIRA_GECKO_HOST_APP_DIR}"
      DALINIRA_GECKO_DEVELOPMENT_RUNTIME="${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}")
  endif()
  target_compile_options(dalinira-gecko-adapter PRIVATE -Wall -Wextra)

if(DALINIRA_BUILD_TESTS)
  # Speaks the host side of the protocol for the adapter tests; started from
  # a test runtime exactly as Gecko's `firefox` is.
  add_executable(dalinira-gecko-fake-host browser/native/tests/gecko_fake_host.cpp)
  set_property(TARGET dalinira-gecko-fake-host PROPERTY LINK_LIBRARIES "")
  target_link_libraries(dalinira-gecko-fake-host PRIVATE Qt6::Core Qt6::Network)

  add_executable(dalinira-browser-gecko-adapter-test browser/native/tests/gecko_adapter_test.cpp)
  set_property(TARGET dalinira-browser-gecko-adapter-test PROPERTY LINK_LIBRARIES "")
  target_link_libraries(dalinira-browser-gecko-adapter-test PRIVATE dalinira-gecko-adapter)
  target_compile_definitions(dalinira-browser-gecko-adapter-test PRIVATE
    DALINIRA_GECKO_HOST_APP_DIR="${DALINIRA_GECKO_HOST_APP_DIR}"
    DALINIRA_GECKO_FAKE_HOST="$<TARGET_FILE:dalinira-gecko-fake-host>")
  add_dependencies(dalinira-browser-gecko-adapter-test dalinira-gecko-fake-host)
  add_test(NAME browser-gecko-adapter COMMAND dalinira-browser-gecko-adapter-test)
  set_tests_properties(browser-gecko-adapter PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
  add_test(NAME browser-gecko-web-app-navigation-protocol
    COMMAND dalinira-browser-gecko-adapter-test --web-app-navigation-protocol)
  set_tests_properties(browser-gecko-web-app-navigation-protocol PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS "gecko" TIMEOUT 20)
  add_test(NAME browser-gecko-web-app-identity-protocol
    COMMAND dalinira-browser-gecko-adapter-test --web-app-identity-protocol)
  set_tests_properties(browser-gecko-web-app-identity-protocol PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS "gecko" TIMEOUT 20)
  add_test(NAME browser-gecko-software-display-environment
    COMMAND dalinira-browser-gecko-adapter-test --software-display-environment)
  set_tests_properties(browser-gecko-software-display-environment PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20 LABELS "gecko;security")
  add_test(NAME browser-gecko-translation-negotiation
    COMMAND dalinira-browser-gecko-adapter-test --translation-negotiation)
  set_tests_properties(browser-gecko-translation-negotiation PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)

  # The real Gecko host, headless (no display, no GPU), on
  # DALINIRA_GECKO_DEVELOPMENT_RUNTIME. Opt-in: DALINIRA_GECKO_HOST_TESTS=1.
  add_executable(dalinira-browser-gecko-host-test browser/native/tests/gecko_host_test.cpp)
  set_property(TARGET dalinira-browser-gecko-host-test PROPERTY LINK_LIBRARIES "")
  target_link_libraries(dalinira-browser-gecko-host-test PRIVATE dalinira-gecko-adapter)
  add_test(NAME browser-gecko-host COMMAND dalinira-browser-gecko-host-test)
  set_tests_properties(browser-gecko-host PROPERTIES
    LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 300 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  # M3-B8 Phase 1c: move_tab between display windows on the real host.
  add_test(NAME browser-gecko-tabmove-headless COMMAND dalinira-browser-gecko-host-test --tab-move)
  set_tests_properties(browser-gecko-tabmove-headless PROPERTIES
    LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 300 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

set(BROWSER_SOURCES
  ${CORE_SOURCES}
  ${NEWTAB_SOURCES}
  ${DESKTOP_TABS_SOURCES}
  ${SESSION_SOURCES}
  ${SETTINGS_SOURCES}
  ${AUDIO_SOURCES}
  ${EQ_SOURCES}
  ${SITE_PROTECTION_SOURCES}
  ${PASSWORDS_SOURCES}
  ${PULSE_SOURCES}
  ${DOWNLOADS_SOURCES}
  ${TRANSLATE_SOURCES}
  ${I18N_SOURCES}
  ${WINDOW_SOURCES}
  ${ENGINE_SOURCES}
  ${GECKO_BACKEND_SOURCES}
  ${ONBOARDING_SOURCES}
  browser/native/main.cpp
  browser/native/tor/tor_r8_live_verifier.cpp
)

set(DALINIRA_ADULT_DOMAINS_MANAGED_SOURCE
  "${CMAKE_CURRENT_BINARY_DIR}/upstream_porn_blocklist_production.txt")
set(DALINIRA_ADULT_DOMAINS_SOURCE
  "${DALINIRA_ADULT_DOMAINS_MANAGED_SOURCE}"
  CACHE FILEPATH "Production domain text used to build adult_domains.bin")
set(DALINIRA_ADULT_DOMAINS_SNAPSHOT
  "${CMAKE_CURRENT_BINARY_DIR}/generated/privacy/adult_domains.bin")
set(DALINIRA_ADULT_DOMAINS_UPSTREAM_COMMIT
  "ee3bdbaddf49c756cf3340bb2e6a9dee5282d1c6")
set(DALINIRA_ADULT_DOMAINS_UPSTREAM_URL
  "https://raw.githubusercontent.com/blocklistproject/Lists/${DALINIRA_ADULT_DOMAINS_UPSTREAM_COMMIT}/alt-version/porn-nl.txt")
set(DALINIRA_ADULT_DOMAINS_UPSTREAM_SHA256
  "5e876678921406025032ac6fa9908cfce98216f6af0f7c0cd8e74a334b232dd4")
set(DALINIRA_ADULT_DOMAINS_FETCH_SCRIPT
  "${CMAKE_CURRENT_SOURCE_DIR}/browser/cmake/fetch_adult_domains.cmake")

add_executable(dalinira-adult-domain-snapshot-generator
  browser/native/core/adult_content_protection.cpp
  browser/native/tools/adult_domain_snapshot_generator.cpp)
target_link_libraries(dalinira-adult-domain-snapshot-generator PRIVATE Qt6::Core Qt6::Network)
target_include_directories(dalinira-adult-domain-snapshot-generator PRIVATE browser/native)

if(DALINIRA_ADULT_DOMAINS_SOURCE STREQUAL DALINIRA_ADULT_DOMAINS_MANAGED_SOURCE)
  add_custom_target(dalinira-adult-domains-source
    COMMAND ${CMAKE_COMMAND}
      -DDALINIRA_ADULT_DOMAINS_OUTPUT=${DALINIRA_ADULT_DOMAINS_SOURCE}
      -DDALINIRA_ADULT_DOMAINS_URL=${DALINIRA_ADULT_DOMAINS_UPSTREAM_URL}
      -DDALINIRA_ADULT_DOMAINS_SHA256=${DALINIRA_ADULT_DOMAINS_UPSTREAM_SHA256}
      -P ${DALINIRA_ADULT_DOMAINS_FETCH_SCRIPT}
    BYPRODUCTS ${DALINIRA_ADULT_DOMAINS_SOURCE}
    DEPENDS ${DALINIRA_ADULT_DOMAINS_FETCH_SCRIPT}
    COMMENT "Obtaining pinned Adult Protection production source"
    VERBATIM)
else()
  if(NOT EXISTS "${DALINIRA_ADULT_DOMAINS_SOURCE}")
    message(FATAL_ERROR
      "Custom Adult Protection production source does not exist: ${DALINIRA_ADULT_DOMAINS_SOURCE}")
  endif()
  add_custom_target(dalinira-adult-domains-source)
endif()

add_custom_command(
  OUTPUT ${DALINIRA_ADULT_DOMAINS_SNAPSHOT}
  COMMAND ${CMAKE_COMMAND} -E make_directory
    ${CMAKE_CURRENT_BINARY_DIR}/generated/privacy
  COMMAND $<TARGET_FILE:dalinira-adult-domain-snapshot-generator>
    ${DALINIRA_ADULT_DOMAINS_SOURCE}
    ${DALINIRA_ADULT_DOMAINS_SNAPSHOT}
  DEPENDS
    dalinira-adult-domain-snapshot-generator
    ${DALINIRA_ADULT_DOMAINS_SOURCE}
  COMMENT "Generating and validating Adult Protection domain snapshot"
  VERBATIM)
add_custom_target(dalinira-adult-domain-snapshot
  DEPENDS ${DALINIRA_ADULT_DOMAINS_SNAPSHOT})
add_dependencies(dalinira-adult-domain-snapshot
  dalinira-adult-domains-source)

add_executable(dalinira-browser ${BROWSER_SOURCES})
# Native Wayland transport (nested compositor). AUTO builds it when its
# dependencies are present (Qt >= 6.5 WaylandCompositor, wayland-server >= 1.26,
# wayland-client, xkbcommon, wayland-scanner) and otherwise builds X11 only;
# ON requires them. At run time the X11 transport is the default (XWayland on
# Wayland sessions); DALINIRA_NATIVE_WAYLAND=1 opts in to native Wayland.
set(DALINIRA_NATIVE_WAYLAND_PREVIEW AUTO CACHE STRING "Native Wayland transport: AUTO, ON or OFF")
set_property(CACHE DALINIRA_NATIVE_WAYLAND_PREVIEW PROPERTY STRINGS AUTO ON OFF)
string(TOUPPER "${DALINIRA_NATIVE_WAYLAND_PREVIEW}" _dalinira_wayland_mode)
set(DALINIRA_NATIVE_WAYLAND_ENABLED OFF)
if(_dalinira_wayland_mode STREQUAL "AUTO")
  find_package(Qt6 6.5 QUIET COMPONENTS WaylandCompositor WaylandCompositorPrivate WaylandClientPrivate)
  find_package(PkgConfig QUIET)
  set(_DALINIRA_WAYLAND_PROTOCOLS_OK FALSE)
  if(PkgConfig_FOUND)
    pkg_check_modules(_DALINIRA_WAYLAND_PROBE QUIET wayland-server>=1.26 wayland-client xkbcommon wayland-protocols)
    if(_DALINIRA_WAYLAND_PROBE_FOUND)
      pkg_get_variable(_DALINIRA_WL_PROTOCOLS_DIR wayland-protocols pkgdatadir)
      if(_DALINIRA_WL_PROTOCOLS_DIR
         AND EXISTS "${_DALINIRA_WL_PROTOCOLS_DIR}/staging/fractional-scale/fractional-scale-v1.xml"
         AND EXISTS "${_DALINIRA_WL_PROTOCOLS_DIR}/unstable/text-input/text-input-unstable-v3.xml"
         AND EXISTS "${_DALINIRA_WL_PROTOCOLS_DIR}/stable/linux-dmabuf/linux-dmabuf-v1.xml")
        set(_DALINIRA_WAYLAND_PROTOCOLS_OK TRUE)
      endif()
    endif()
  endif()
  find_program(_DALINIRA_WAYLAND_SCANNER wayland-scanner)
  if(Qt6WaylandCompositor_FOUND AND Qt6WaylandCompositorPrivate_FOUND AND Qt6WaylandClientPrivate_FOUND
     AND _DALINIRA_WAYLAND_PROBE_FOUND AND _DALINIRA_WAYLAND_PROTOCOLS_OK AND _DALINIRA_WAYLAND_SCANNER)
    set(DALINIRA_NATIVE_WAYLAND_ENABLED ON)
  else()
    message(STATUS "Native Wayland transport not built (dependencies missing): X11 transport only")
  endif()
elseif(_dalinira_wayland_mode MATCHES "^(ON|1|TRUE|YES)$")
  set(DALINIRA_NATIVE_WAYLAND_ENABLED ON)
elseif(NOT _dalinira_wayland_mode MATCHES "^(OFF|0|FALSE|NO)$")
  message(FATAL_ERROR "DALINIRA_NATIVE_WAYLAND_PREVIEW must be AUTO, ON or OFF")
endif()
message(STATUS "Native Wayland transport: ${DALINIRA_NATIVE_WAYLAND_ENABLED} (${_dalinira_wayland_mode})")
if(DALINIRA_NATIVE_WAYLAND_ENABLED)
  enable_language(C)
  add_subdirectory(browser/native/engine/gecko/wayland)
  target_link_libraries(dalinira-browser PRIVATE dalinira-native-wayland)
  target_compile_definitions(dalinira-browser PRIVATE DALINIRA_NATIVE_WAYLAND_PREVIEW=1)
  if(TARGET dalinira-browser-gecko-host-test)
    target_link_libraries(dalinira-browser-gecko-host-test PRIVATE dalinira-native-wayland)
    target_compile_definitions(dalinira-browser-gecko-host-test PRIVATE DALINIRA_NATIVE_WAYLAND_PREVIEW=1)
  endif()
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(dalinira-browser PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

qt_add_resources(dalinira-browser "app_icons"
  PREFIX "/"
  BASE browser
  FILES
    browser/assets/icons/dalinira-browser-16.png
    browser/assets/icons/dalinira-browser-24.png
    browser/assets/icons/dalinira-browser-32.png
    browser/assets/icons/dalinira-browser-48.png
    browser/assets/icons/dalinira-browser-64.png
    browser/assets/icons/dalinira-browser-128.png
    browser/assets/icons/dalinira-browser-256.png
    browser/assets/icons/dalinira-browser-512.png
)

qt_add_resources(dalinira-browser "app_icons_alias"
  PREFIX "/icons"
  BASE browser/assets/icons
  FILES
    browser/assets/icons/dalinira-browser-16.png
    browser/assets/icons/dalinira-browser-24.png
    browser/assets/icons/dalinira-browser-32.png
    browser/assets/icons/dalinira-browser-48.png
    browser/assets/icons/dalinira-browser-64.png
    browser/assets/icons/dalinira-browser-512.png
    browser/assets/icons/dalinira-browser-256.png
    browser/assets/icons/dalinira-browser-128.png
)

qt_add_resources(dalinira-browser "side_widget_icons"
  PREFIX "/side-widget-icons"
  BASE browser/assets/side-widget-icons
  FILES
    browser/assets/side-widget-icons/lang-password.png
    browser/assets/side-widget-icons/pulse.svg
    browser/assets/side-widget-icons/sound-effects.svg
    browser/assets/side-widget-icons/eq-presets.svg
)

set(DALINIRA_AUDIO_EFFECTS_ICONS
  browser/assets/audio-effects-icons/output.svg
  browser/assets/audio-effects-icons/eq32.svg
  browser/assets/audio-effects-icons/reverb.svg
  browser/assets/audio-effects-icons/compressor.svg
  browser/assets/audio-effects-icons/limiter.svg
  browser/assets/audio-effects-icons/bassboost.svg
  browser/assets/audio-effects-icons/autogain.svg
)
qt_add_resources(dalinira-browser "audio_effects_icons"
  PREFIX "/audio-effects-icons" BASE browser/assets/audio-effects-icons
  FILES ${DALINIRA_AUDIO_EFFECTS_ICONS}
)

qt_add_resources(dalinira-browser "browser_icons"
  PREFIX "/browser-icons"
  BASE browser/assets/browser-icons
  FILES
    browser/assets/browser-icons/startup.svg
    browser/assets/browser-icons/home.svg
    browser/assets/browser-icons/gecko/firefox.png
    browser/assets/browser-icons/appearance.svg
    browser/assets/browser-icons/performance.svg
    browser/assets/browser-icons/content.svg
    browser/assets/browser-icons/privacy.svg
    browser/assets/browser-icons/search.svg
    browser/assets/browser-icons/password.svg
    browser/assets/browser-icons/bookmark.svg
    browser/assets/browser-icons/bookmark-filled.svg
    browser/assets/browser-icons/bookmark-add.svg
    browser/assets/browser-icons/bookmark-edit.svg
    browser/assets/browser-icons/bookmarks-library.svg
    browser/assets/browser-icons/bookmarks-toolbar.svg
    browser/assets/browser-icons/bookmarks-menu.svg
    browser/assets/browser-icons/bookmarks-other.svg
    browser/assets/browser-icons/tags.svg
    browser/assets/browser-icons/folder-open.svg
    browser/assets/browser-icons/bookmarks-import.svg
    browser/assets/browser-icons/bookmarks-export.svg
    browser/assets/browser-icons/bookmarks-backup.svg
    browser/assets/browser-icons/bookmarks-organize.svg
    browser/assets/browser-icons/website.svg
    browser/assets/browser-icons/pause.svg
    browser/assets/browser-icons/download.svg
    browser/assets/browser-icons/web-app-install.svg
    browser/assets/browser-icons/web-app-open.svg
    browser/assets/browser-icons/language.svg
    browser/assets/browser-icons/accessibility.svg
    browser/assets/browser-icons/settings.svg
    browser/assets/browser-icons/reset.svg
    browser/assets/browser-icons/gears.svg
    browser/assets/browser-icons/eye-slash.svg
    browser/assets/browser-icons/bolt.svg
    browser/assets/browser-icons/eyedropper.svg
    browser/assets/browser-icons/sun.svg
    browser/assets/browser-icons/moon.svg
    browser/assets/browser-icons/laptop.svg
    browser/assets/browser-icons/pulse.svg
    browser/assets/browser-icons/info.svg
    browser/assets/browser-icons/new-tab.svg
    browser/assets/browser-icons/window.svg
    browser/assets/browser-icons/incognito.svg
    browser/assets/browser-icons/history.svg
    browser/assets/browser-icons/zoom.svg
    browser/assets/browser-icons/print.svg
    browser/assets/browser-icons/save.svg
    browser/assets/browser-icons/tools.svg
    browser/assets/browser-icons/help.svg
    browser/assets/browser-icons/exit.svg
    browser/assets/browser-icons/folder.svg
    browser/assets/browser-icons/brush.svg
    browser/assets/browser-icons/trash.svg
    browser/assets/browser-icons/grid.svg
    browser/assets/browser-icons/clock.svg
    browser/assets/browser-icons/cards.svg
    browser/assets/browser-icons/video.svg
    browser/assets/browser-icons/music.svg
    browser/assets/browser-icons/play.svg
    browser/assets/browser-icons/clipboard.svg
    browser/assets/browser-icons/more.svg
    browser/assets/browser-icons/close.svg
    browser/assets/browser-icons/audio.svg
    browser/assets/browser-icons/memory.svg
    browser/assets/browser-icons/location.svg
    browser/assets/browser-icons/camera.svg
    browser/assets/browser-icons/microphone.svg
    browser/assets/browser-icons/notification.svg
    browser/assets/browser-icons/cookie.svg
    browser/assets/browser-icons/javascript.svg
    browser/assets/browser-icons/image.svg
    browser/assets/browser-icons/popup.svg
    browser/assets/browser-icons/chevron-right.svg
    browser/assets/browser-icons/chevron-up.svg
    browser/assets/browser-icons/find-in-page.svg
    browser/assets/browser-icons/mail.svg
    browser/assets/browser-icons/keyboard.svg
    browser/assets/browser-icons/chevron-down.svg
    browser/assets/browser-icons/fonts.svg
    browser/assets/browser-icons/mouse.svg
    browser/assets/browser-icons/pdf.svg
    browser/assets/browser-icons/location-slash.svg
    browser/assets/browser-icons/camera-slash.svg
    browser/assets/browser-icons/microphone-slash.svg
    browser/assets/browser-icons/notification-slash.svg
    browser/assets/browser-icons/arrow-left.svg
    browser/assets/browser-icons/javascript-slash.svg
    browser/assets/browser-icons/image-slash.svg
    browser/assets/browser-icons/popup-slash.svg
    browser/assets/browser-icons/protected-content.svg
    browser/assets/browser-icons/insecure-content.svg
    browser/assets/browser-icons/site-data.svg
    browser/assets/browser-icons/js-optimize.svg
    browser/assets/browser-icons/fullscreen.svg
    browser/assets/browser-icons/tune.svg
    browser/assets/browser-icons/tor-network.svg
    browser/assets/browser-icons/ublock.svg
)

qt_add_resources(dalinira-browser "gecko_engine_icon"
  PREFIX "/browser-icons" BASE browser/assets/browser-icons
  FILES browser/assets/browser-icons/gecko/firefox.png)

qt_add_resources(dalinira-browser "search_engine_icons"
  PREFIX "/search-engines"
  BASE browser/assets/new-tab
  FILES
    browser/assets/new-tab/google.ico
    browser/assets/new-tab/duckduckgo.ico
    browser/assets/new-tab/startpage.ico
    browser/assets/new-tab/mojeek.ico
)

qt_add_resources(dalinira-browser "new_tab_asset_fallbacks"
  PREFIX "/new-tab"
  BASE browser/assets/new-tab
  FILES
    browser/assets/new-tab/dalinira-flow-blue.png
)

qt_add_resources(dalinira-browser "translate_scripts"
  PREFIX "/translate"
  BASE browser/native/translate/resources
  FILES
    browser/native/translate/resources/translate_engine.js
)

qt_add_resources(dalinira-browser "i18n_resources"
  PREFIX "/i18n"
  BASE i18n
  FILES
    i18n/languages.json
    i18n/translations/en.json
    i18n/translations/tr.json
    i18n/translations/ar.json
    i18n/translations/fr.json
)

set_source_files_properties(${DALINIRA_ADULT_DOMAINS_SNAPSHOT} PROPERTIES
  GENERATED TRUE
  QT_RESOURCE_ALIAS adult_domains.bin)
qt_add_resources(dalinira-browser "privacy_resources"
  PREFIX "/privacy"
  FILES
    ${DALINIRA_ADULT_DOMAINS_SNAPSHOT}
    browser/resources/privacy/adult_allowlist.txt
)

# Shared static i18n library for standalone libraries/tests (e.g. dalinira-tor-core).
add_library(dalinira-i18n STATIC
  browser/native/i18n/language_manager.cpp
)
set_property(TARGET dalinira-i18n PROPERTY LINK_LIBRARIES "")
target_include_directories(dalinira-i18n PUBLIC browser/native)
target_link_libraries(dalinira-i18n PUBLIC Qt6::Core Qt6::Gui)

# Tor F2-F6 core & UI libraries (OFF by default at runtime; zero Tor processes unless explicitly enabled).
add_library(dalinira-tor-core STATIC
  browser/native/tor/torrc_writer.cpp
  browser/native/tor/tor_control_client.cpp
  browser/native/tor/tor_process.cpp
  browser/native/tor/tor_session_manager.cpp
  browser/native/tor/tor_gecko_profile.cpp
  browser/native/tor/tor_ipc_guard.cpp
  browser/native/tor/tor_network_jail.cpp
  browser/native/tor/tor_gecko_controller.cpp
  browser/native/tor/tor_binary_locator.cpp
  browser/native/tor/tor_browser_service.cpp
)
target_include_directories(dalinira-tor-core PUBLIC browser/native)
target_link_libraries(dalinira-tor-core PUBLIC Qt6::Core Qt6::Network dalinira-i18n)
set(_tor_manifest_sha256 "")
if(DALINIRA_TOR_RUNTIME_PACKAGE)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  execute_process(COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/tools/package_tor_runtime.py"
                  verify "${DALINIRA_TOR_RUNTIME_PACKAGE}" COMMAND_ERROR_IS_FATAL ANY)
  set(_tor_manifest "${DALINIRA_TOR_RUNTIME_PACKAGE}/tor-manifest.json")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_tor_manifest}" "${CMAKE_CURRENT_SOURCE_DIR}/packaging/tor/source-release.json")
  file(SHA256 "${_tor_manifest}" _tor_manifest_sha256)
  file(COPY "${DALINIRA_TOR_RUNTIME_PACKAGE}/" DESTINATION "${CMAKE_CURRENT_BINARY_DIR}/tor")
endif()
target_compile_definitions(dalinira-tor-core PRIVATE DALINIRA_TOR_MANIFEST_SHA256="${_tor_manifest_sha256}")

add_library(dalinira-tor-ui STATIC
  browser/native/tor/tor_ui_widgets.cpp
  browser/native/tor/tor_new_tab_page.cpp
)
target_include_directories(dalinira-tor-ui PUBLIC browser/native)
target_link_libraries(dalinira-tor-ui PUBLIC dalinira-tor-core Qt6::Widgets)

add_library(dalinira-tor-gecko STATIC
  browser/native/tor/tor_jailed_gecko_host.cpp
  browser/native/tor/tor_jailed_gecko_host.h
)
set_property(TARGET dalinira-tor-gecko PROPERTY LINK_LIBRARIES "")
target_include_directories(dalinira-tor-gecko PUBLIC browser/native)
target_link_libraries(dalinira-tor-gecko PUBLIC dalinira-tor-core dalinira-gecko-adapter)
target_compile_options(dalinira-tor-gecko PRIVATE -Wall -Wextra)

target_link_libraries(dalinira-browser PRIVATE
  Qt6::Core
  Qt6::Gui
  Qt6::Widgets
  Qt6::PrintSupport
  Qt6::Network
  Qt6::Svg
  Qt6::Concurrent
  Qt6::DBus
  OpenSSL::Crypto
  SQLite3::SQLite3
  dalinira-gecko-adapter
  dalinira-tor-gecko
  dalinira-tor-ui
)
if(TARGET PkgConfig::DALINIRA_GECKO_XCB)
  set_source_files_properties(browser/native/webapp/web_app_quick_launcher.cpp
    PROPERTIES COMPILE_DEFINITIONS DALINIRA_QUICK_LAUNCHER_XCB=1)
endif()

target_compile_definitions(dalinira-browser PRIVATE
  DALINIRA_BROWSER_POLICY_PATH="${DALI_POLICY_JSON}"
  DALINIRA_BROWSER_VERSION="${PROJECT_VERSION}"
  DALINIRA_WEB_OUTPUT_DALI_MODULE_RELATIVE_PATH="dali/web-output-audiophile.generated.js"
  DALINIRA_WEB_EQ32_DALI_MODULE_RELATIVE_PATH="dali/web-equalizer-32.generated.js"
  DALINIRA_WEB_COMPRESSOR_DALI_MODULE_RELATIVE_PATH="dali/web-dynamic-compressor.generated.js"
  DALINIRA_WEB_LIMITER_DALI_MODULE_RELATIVE_PATH="dali/web-limiter.generated.js"
  DALINIRA_WEB_BASS_ENHANCER_DALI_MODULE_RELATIVE_PATH="dali/web-bass-enhancer.generated.js"
  DALINIRA_WEB_AUTO_GAIN_DALI_MODULE_RELATIVE_PATH="dali/web-auto-gain.generated.js"
)

add_custom_target(dalinira-eq-presets-runtime ALL
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/eq-presets
    ${CMAKE_CURRENT_BINARY_DIR}/eq-presets
  VERBATIM
)

# Optional standard font set (not read by any runtime code yet).
add_custom_target(dalinira-standard-fonts-runtime ALL
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/fonts-standard
    ${CMAKE_CURRENT_BINARY_DIR}/fonts-standard
  VERBATIM
)

add_custom_target(dalinira-privacy-resources-runtime ALL
  COMMAND ${CMAKE_COMMAND} -E make_directory
    ${CMAKE_CURRENT_BINARY_DIR}/resources/privacy
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${DALINIRA_ADULT_DOMAINS_SNAPSHOT}
    ${CMAKE_CURRENT_BINARY_DIR}/resources/privacy/adult_domains.bin
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    ${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/privacy/adult_allowlist.txt
    ${CMAKE_CURRENT_BINARY_DIR}/resources/privacy/adult_allowlist.txt
  DEPENDS dalinira-adult-domain-snapshot
  VERBATIM
)

add_dependencies(dalinira-browser
  dalinira-browser-policy
  dalinira-gecko-host-package
  dalinira-web-output-dali
  dalinira-eq-presets-runtime
  dalinira-standard-fonts-runtime
  dalinira-privacy-resources-runtime
  dalinira-adult-domain-snapshot
)

set_target_properties(dalinira-browser PROPERTIES
  OUTPUT_NAME "dalinira-browser"
)

# DaliNira's proxy decision (core/proxy_policy) evaluates PAC scripts in a
# separate restricted process (a PAC is untrusted input; Qt's JS engine has no
# memory limit of its own). QJSEngine (Qt Qml), not a browser engine.
find_package(Qt6 REQUIRED COMPONENTS Qml)
pkg_check_modules(DALINIRA_GIO IMPORTED_TARGET gio-2.0)
add_executable(dalinira-pac-sandbox browser/native/core/pac_sandbox_main.cpp)
set_property(TARGET dalinira-pac-sandbox PROPERTY LINK_LIBRARIES "")
target_link_libraries(dalinira-pac-sandbox PRIVATE Qt6::Core Qt6::Qml)

# -------------------------------------------------------------
# Unit Tests
# -------------------------------------------------------------
# Every test runs under scripts/isolated-test-run.py, so Python is needed for
# the build's tests (and the Gecko host package above).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(DALINIRA_BUILD_TESTS)
enable_testing()
# Tests that are not a test executable or a GUI-gate command run through the
# same Landlock runner (see the test isolation block at the end of the file).
# Every test runs under scripts/isolated-test-run.py: Python is a test
# requirement in every configuration (not only with Gecko), found before any
# test command or isolation wrapper is built from it.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(DALINIRA_TEST_LANDLOCK ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/scripts/isolated-test-run.py)
# The Gecko host's own scripts.
  add_test(NAME browser-gecko-navigation-confirmation-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_navigation_prompt_test.mjs)
  add_test(NAME browser-gecko-startup-visibility-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_startup_visibility_test.mjs)
  set_tests_properties(browser-gecko-startup-visibility-unit PROPERTIES LABELS "gecko;unit;startup" TIMEOUT 15)
  add_test(NAME browser-gecko-resource-loading-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_resource_loading_test.mjs)
  add_test(NAME browser-gecko-resource-loading-production-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_resource_loading_test.mjs --production)
  add_test(NAME browser-gecko-site-cookie-default-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_site_cookie_default_test.mjs)
  set_tests_properties(browser-gecko-site-cookie-default-unit PROPERTIES LABELS "gecko;unit;privacy" TIMEOUT 15)
  add_test(NAME browser-gecko-compatibility-fixture-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_compatibility_fixture_test.mjs)
  set_tests_properties(browser-gecko-resource-loading-unit browser-gecko-resource-loading-production-unit browser-gecko-compatibility-fixture-unit
    PROPERTIES LABELS "gecko;unit;privacy" TIMEOUT 20)
  add_test(NAME browser-gecko-beforeunload-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_beforeunload_test.mjs)
  set_tests_properties(browser-gecko-beforeunload-unit PROPERTIES LABELS "gecko;unit;security" TIMEOUT 15)
  add_test(NAME browser-gecko-audio-boundary-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_audio_boundary_test.mjs)
  add_test(NAME browser-gecko-letterbox-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_letterbox_test.mjs)
  add_test(NAME browser-gecko-privacy-data-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_privacy_data_test.mjs)
  add_test(NAME browser-gecko-webapp-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_webapp_test.mjs)
  add_test(NAME browser-gecko-password-policy-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_password_policy_test.mjs)
  add_test(NAME browser-gecko-password-boundary-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_password_boundary_test.mjs)
  add_test(NAME browser-gecko-login-capture-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_login_capture_test.mjs)
  add_test(NAME browser-gecko-release-gate-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_gecko_release.py)
  add_test(NAME browser-gecko-runtime-extraction-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/tools/test_extract_gecko_runtime.py)
  add_test(NAME browser-standard-fonts-bundle
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_standard_fonts_bundle.py
      ${CMAKE_CURRENT_BINARY_DIR}/fonts-standard)
  set_tests_properties(browser-standard-fonts-bundle PROPERTIES LABELS "unit" TIMEOUT 60)
  add_test(NAME gui-resource-monitor-unit
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_gui_test_monitor.py)
  set_tests_properties(browser-gecko-password-policy-unit browser-gecko-password-boundary-unit
    browser-gecko-login-capture-unit browser-gecko-release-gate-unit browser-gecko-runtime-extraction-unit gui-resource-monitor-unit
    PROPERTIES LABELS "unit;security" TIMEOUT 30)

# Tests that open real windows run through this gate (see DALINIRA_GUI_TESTS
# below): under a plain `ctest` they report "Skipped" instead of opening
# windows on the developer's desktop. scripts/safe-gui-test.sh and CI (on a
# virtual display) enable them with DALINIRA_GUI_TESTS=1.
set(DALINIRA_GUI_GATE ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-test-gate.sh)

add_executable(dalinira-browser-policy-test
  browser/native/tests/browser_policy_test.cpp
  browser/native/core/browser_policy.cpp
)
target_link_libraries(dalinira-browser-policy-test PRIVATE Qt6::Widgets)
target_compile_definitions(dalinira-browser-policy-test PRIVATE DALINIRA_BROWSER_POLICY_PATH="${DALI_POLICY_JSON}")
add_dependencies(dalinira-browser-policy-test dalinira-browser-policy)
add_test(NAME browser-policy-test COMMAND dalinira-browser-policy-test)

add_executable(dalinira-browser-security-utils-test
  browser/native/tests/security_utils_test.cpp
  browser/native/core/security_utils.cpp
)
target_link_libraries(dalinira-browser-security-utils-test PRIVATE Qt6::Core)
add_test(NAME browser-security-utils COMMAND dalinira-browser-security-utils-test)

add_executable(dalinira-browser-feedback-system-test
  browser/native/tests/feedback_system_test.cpp
  browser/native/settings/feedback_links.cpp
)
target_link_libraries(dalinira-browser-feedback-system-test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
target_compile_definitions(dalinira-browser-feedback-system-test PRIVATE
  DALINIRA_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME browser-feedback-system COMMAND dalinira-browser-feedback-system-test)

add_executable(dalinira-browser-eq-preset-repository-test
  browser/native/tests/eq_preset_repository_test.cpp
  browser/native/eq/eq_preset_repository.cpp
)
target_link_libraries(dalinira-browser-eq-preset-repository-test PRIVATE Qt6::Core)
add_dependencies(dalinira-browser-eq-preset-repository-test dalinira-eq-presets-runtime)
add_test(NAME browser-eq-preset-repository COMMAND dalinira-browser-eq-preset-repository-test)

add_executable(dalinira-browser-web-audio-effects-test
  browser/native/tests/web_audio_effects_controller_test.cpp
  browser/native/audio/audio_platform_policy.cpp
  browser/native/audio/web_audio_effects_controller.cpp
  browser/native/engine/engine_view.cpp
  browser/native/audio/audio_effects_page.cpp
  browser/native/eq/eq_preset_repository.cpp
  browser/native/eq/eq_preset_page.cpp
)
target_link_libraries(dalinira-browser-web-audio-effects-test PRIVATE
  Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg
)
target_compile_definitions(dalinira-browser-web-audio-effects-test PRIVATE
  DALINIRA_WEB_OUTPUT_DALI_MODULE_RELATIVE_PATH="dali/web-output-audiophile.generated.js"
  DALINIRA_WEB_EQ32_DALI_MODULE_RELATIVE_PATH="dali/web-equalizer-32.generated.js"
  DALINIRA_WEB_COMPRESSOR_DALI_MODULE_RELATIVE_PATH="dali/web-dynamic-compressor.generated.js"
  DALINIRA_WEB_LIMITER_DALI_MODULE_RELATIVE_PATH="dali/web-limiter.generated.js"
  DALINIRA_WEB_BASS_ENHANCER_DALI_MODULE_RELATIVE_PATH="dali/web-bass-enhancer.generated.js"
  DALINIRA_WEB_AUTO_GAIN_DALI_MODULE_RELATIVE_PATH="dali/web-auto-gain.generated.js"
)
qt_add_resources(dalinira-browser-web-audio-effects-test "web_audio_effects_icons"
  PREFIX "/audio-effects-icons" BASE browser/assets/audio-effects-icons
  FILES ${DALINIRA_AUDIO_EFFECTS_ICONS}
)
add_dependencies(dalinira-browser-web-audio-effects-test dalinira-web-output-dali dalinira-eq-presets-runtime)
add_test(NAME browser-web-audio-effects COMMAND dalinira-browser-web-audio-effects-test)
set_tests_properties(browser-web-audio-effects PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
  TIMEOUT 60
)

# The shared Web Audio effects engine without pages or engine processes.
add_executable(dalinira-browser-web-audio-engine-unit-test
  browser/native/tests/web_audio_engine_unit_test.cpp
  browser/native/audio/audio_platform_policy.cpp
  browser/native/audio/web_audio_effects_controller.cpp
  browser/native/engine/engine_view.cpp
)
target_link_libraries(dalinira-browser-web-audio-engine-unit-test PRIVATE
  Qt6::Core Qt6::Gui Qt6::Widgets
)
target_compile_definitions(dalinira-browser-web-audio-engine-unit-test PRIVATE
  DALINIRA_WEB_OUTPUT_DALI_MODULE_RELATIVE_PATH="dali/web-output-audiophile.generated.js"
  DALINIRA_WEB_EQ32_DALI_MODULE_RELATIVE_PATH="dali/web-equalizer-32.generated.js"
  DALINIRA_WEB_COMPRESSOR_DALI_MODULE_RELATIVE_PATH="dali/web-dynamic-compressor.generated.js"
  DALINIRA_WEB_LIMITER_DALI_MODULE_RELATIVE_PATH="dali/web-limiter.generated.js"
  DALINIRA_WEB_BASS_ENHANCER_DALI_MODULE_RELATIVE_PATH="dali/web-bass-enhancer.generated.js"
  DALINIRA_WEB_AUTO_GAIN_DALI_MODULE_RELATIVE_PATH="dali/web-auto-gain.generated.js"
)
add_dependencies(dalinira-browser-web-audio-engine-unit-test dalinira-web-output-dali)
add_test(NAME browser-web-audio-engine-unit COMMAND dalinira-browser-web-audio-engine-unit-test)
set_tests_properties(browser-web-audio-engine-unit PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Validate a staged Gecko-only package without launching a browser.
  add_test(NAME browser-installed-package-layout
    COMMAND ${DALINIRA_TEST_LANDLOCK} ${CMAKE_COMMAND}
      -DDALINIRA_BUILD_DIR=${CMAKE_CURRENT_BINARY_DIR}
      -DDALINIRA_INSTALL_BINDIR=${CMAKE_INSTALL_BINDIR}
      -DDALINIRA_EXPECT_GECKO_RUNTIME=$<BOOL:${DALINIRA_GECKO_RUNTIME_PACKAGE}>
      -DDALINIRA_EXPECT_TOR_RUNTIME=$<BOOL:${DALINIRA_TOR_RUNTIME_PACKAGE}>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/browser/cmake/verify_install_layout.cmake
  )
  set_tests_properties(browser-installed-package-layout PROPERTIES TIMEOUT 90)

add_executable(dalinira-browser-credential-vault-test
  browser/native/tests/credential_vault_test.cpp
  browser/native/passwords/device_keyring.cpp
  browser/native/passwords/credential_vault.cpp
  browser/native/passwords/credential_vault_manager.cpp
)
target_link_libraries(dalinira-browser-credential-vault-test PRIVATE Qt6::Widgets Qt6::DBus OpenSSL::Crypto)
add_test(NAME browser-credential-vault-test COMMAND dalinira-browser-credential-vault-test)

add_executable(dalinira-site-protection-test
  browser/native/tests/site_protection_test.cpp
  ${SITE_PROTECTION_SOURCES})
target_link_libraries(dalinira-site-protection-test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME browser-site-protection COMMAND dalinira-site-protection-test)

add_executable(dalinira-password-manager-page-test
  browser/native/tests/password_manager_page_test.cpp
  browser/native/passwords/password_manager_page.cpp
  browser/native/passwords/vault_backup_dialog.cpp
  browser/native/passwords/device_keyring.cpp
  browser/native/passwords/credential_vault.cpp
  browser/native/passwords/credential_vault_manager.cpp
)
target_link_libraries(dalinira-password-manager-page-test PRIVATE Qt6::Widgets Qt6::Concurrent Qt6::DBus OpenSSL::Crypto)
add_test(NAME browser-password-manager-page-test COMMAND dalinira-password-manager-page-test)
set_tests_properties(browser-password-manager-page-test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(dalinira-browser-song-finder-test
  browser/native/tests/song_finder_test.cpp
  browser/native/pulse/song_finder_settings.cpp
  browser/native/audio/audio_device_manager.cpp
  browser/native/pulse/song_fingerprint.cpp
  browser/native/audio/audio_capture_service.cpp
  browser/native/pulse/song_recognition_service.cpp
  browser/native/core/security_utils.cpp
)
target_link_libraries(dalinira-browser-song-finder-test PRIVATE Qt6::Core Qt6::Network Qt6::Concurrent)
add_test(NAME browser-song-finder COMMAND dalinira-browser-song-finder-test)

add_executable(dalinira-browser-media-download-service-test
  browser/native/tests/media_download_service_test.cpp
  browser/native/downloads/media_download_service.cpp
  browser/native/downloads/local_media_routing.cpp
  browser/native/downloads/yt_dlp_update_manager.cpp
  browser/native/core/adult_content_protection.cpp
  browser/native/core/security_utils.cpp
)
target_link_libraries(dalinira-browser-media-download-service-test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME browser-media-download-service COMMAND dalinira-browser-media-download-service-test)

add_executable(dalinira-browser-general-download-manager-test
  browser/native/tests/general_download_manager_test.cpp
  browser/native/downloads/general_download_manager.cpp
  browser/native/core/security_utils.cpp
)
target_link_libraries(dalinira-browser-general-download-manager-test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME browser-general-download-manager COMMAND dalinira-browser-general-download-manager-test)

add_executable(dalinira-browser-new-tab-asset-resolver-test
  browser/native/tests/new_tab_asset_resolver_test.cpp
  browser/native/newtab/new_tab_asset_resolver.cpp
)
target_link_libraries(dalinira-browser-new-tab-asset-resolver-test PRIVATE Qt6::Core)
add_test(NAME browser-new-tab-asset-resolver COMMAND dalinira-browser-new-tab-asset-resolver-test)

add_executable(dalinira-browser-download-ui-model-test
  browser/native/tests/download_ui_model_test.cpp
)
target_link_libraries(dalinira-browser-download-ui-model-test PRIVATE Qt6::Core)
add_test(NAME browser-download-ui-model COMMAND dalinira-browser-download-ui-model-test)

add_executable(dalinira-browser-local-media-routing-test
  browser/native/tests/local_media_routing_test.cpp
  browser/native/downloads/local_media_routing.cpp)
target_link_libraries(dalinira-browser-local-media-routing-test PRIVATE Qt6::Core)
add_test(NAME browser-local-media-routing COMMAND dalinira-browser-local-media-routing-test)

add_executable(dalinira-font-visibility-support-test
  browser/native/tests/font_visibility_support_test.cpp)
target_include_directories(dalinira-font-visibility-support-test PRIVATE browser/native)
target_link_libraries(dalinira-font-visibility-support-test PRIVATE Qt6::Core)
add_test(NAME browser-font-visibility-support COMMAND dalinira-font-visibility-support-test)

add_executable(dalinira-proxy-policy-test
  browser/native/tests/proxy_policy_test.cpp
  browser/native/core/proxy_policy.cpp
  browser/native/core/gio_proxy_resolver.cpp)
target_include_directories(dalinira-proxy-policy-test PRIVATE browser/native)
target_link_libraries(dalinira-proxy-policy-test PRIVATE Qt6::Core Qt6::Network)
add_dependencies(dalinira-proxy-policy-test dalinira-pac-sandbox)
if(DALINIRA_GIO_FOUND)
  target_link_libraries(dalinira-proxy-policy-test PRIVATE PkgConfig::DALINIRA_GIO)
  target_compile_definitions(dalinira-proxy-policy-test PRIVATE DALINIRA_HAS_GIO=1)
endif()
if(DALINIRA_GIO_FOUND)
endif()

add_test(NAME browser-proxy-policy COMMAND dalinira-proxy-policy-test)
set_tests_properties(browser-proxy-policy PROPERTIES TIMEOUT 120 LABELS "privacy" ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(dalinira-browser-application-identity-test
  browser/native/tests/application_identity_test.cpp
  browser/native/core/application_identity.cpp)
target_compile_definitions(dalinira-browser-application-identity-test PRIVATE
  DALINIRA_DESKTOP_FILE="${CMAKE_CURRENT_BINARY_DIR}/packaging/dalinira.desktop"
  DALINIRA_BUILD_DESKTOP_FILE="${CMAKE_CURRENT_BINARY_DIR}/dalinira.desktop"
  DALINIRA_BUILD_DESKTOP_ICON="${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-128.png")
target_link_libraries(dalinira-browser-application-identity-test PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets)
add_test(NAME browser-application-identity COMMAND dalinira-browser-application-identity-test)
set_tests_properties(browser-application-identity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The keyboard shortcut registry and its persistence, without any window.
add_executable(dalinira-browser-keyboard-shortcut-service-test
  browser/native/tests/keyboard_shortcut_service_test.cpp
  browser/native/core/keyboard_shortcut_service.cpp)
target_compile_definitions(dalinira-browser-keyboard-shortcut-service-test PRIVATE
  DALINIRA_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dalinira-browser-keyboard-shortcut-service-test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME browser-keyboard-shortcut-service COMMAND dalinira-browser-keyboard-shortcut-service-test)
set_tests_properties(browser-keyboard-shortcut-service PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

add_executable(dalinira-browser-media-platform-registry-test
  browser/native/tests/media_platform_registry_test.cpp
  browser/native/downloads/media_platform_registry.cpp
)
target_link_libraries(dalinira-browser-media-platform-registry-test PRIVATE Qt6::Core)
add_test(NAME browser-media-platform-registry COMMAND dalinira-browser-media-platform-registry-test)

add_executable(dalinira-browser-desktop-tab-system-test
  browser/native/tests/desktop_tab_system_test.cpp
  browser/native/desktop_tabs/tab_appearance.cpp
  browser/native/desktop_tabs/tab_layout_model.cpp
  browser/native/desktop_tabs/tab_strip_animator.cpp
  browser/native/desktop_tabs/tab_strip_widget.cpp
  browser/native/desktop_tabs/tab_group_model.cpp
  browser/native/desktop_tabs/tab_drag_session.cpp
  browser/native/desktop_tabs/tab_window_registry.cpp
  browser/native/desktop_tabs/detached_tab_window_controller.cpp
  browser/native/desktop_tabs/tab_drag_controller.cpp
  browser/native/desktop_tabs/platform/tab_drag_platform.cpp
)
target_link_libraries(dalinira-browser-desktop-tab-system-test PRIVATE Qt6::Widgets Qt6::Gui)
add_test(NAME browser-desktop-tab-system COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-desktop-tab-system-test>)
set_tests_properties(browser-desktop-tab-system PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=xcb")

add_executable(dalinira-browser-tab-drag-controller-test
  browser/native/tests/tab_drag_controller_test.cpp
  browser/native/desktop_tabs/tab_appearance.cpp
  browser/native/desktop_tabs/tab_layout_model.cpp
  browser/native/desktop_tabs/tab_strip_animator.cpp
  browser/native/desktop_tabs/tab_strip_widget.cpp
  browser/native/desktop_tabs/tab_group_model.cpp
  browser/native/desktop_tabs/tab_drag_session.cpp
  browser/native/desktop_tabs/tab_window_registry.cpp
  browser/native/desktop_tabs/detached_tab_window_controller.cpp
  browser/native/desktop_tabs/tab_drag_controller.cpp
  browser/native/desktop_tabs/platform/tab_drag_platform.cpp
)
target_link_libraries(dalinira-browser-tab-drag-controller-test PRIVATE Qt6::Widgets Qt6::Gui)
add_test(NAME browser-tab-drag-controller COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-tab-drag-controller-test>)
set_tests_properties(browser-tab-drag-controller PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=xcb")

add_executable(dalinira-browser-critical-tab-drag-scenario-test
  browser/native/tests/critical_tab_drag_scenario_test.cpp
  browser/native/desktop_tabs/tab_appearance.cpp
  browser/native/desktop_tabs/tab_layout_model.cpp
  browser/native/desktop_tabs/tab_strip_animator.cpp
  browser/native/desktop_tabs/tab_strip_widget.cpp
  browser/native/desktop_tabs/tab_group_model.cpp
  browser/native/desktop_tabs/tab_drag_session.cpp
  browser/native/desktop_tabs/tab_window_registry.cpp
  browser/native/desktop_tabs/detached_tab_window_controller.cpp
  browser/native/desktop_tabs/tab_drag_controller.cpp
  browser/native/desktop_tabs/platform/tab_drag_platform.cpp
)
target_link_libraries(dalinira-browser-critical-tab-drag-scenario-test PRIVATE Qt6::Widgets Qt6::Gui)
add_test(NAME browser-critical-tab-drag-scenario COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-critical-tab-drag-scenario-test>)

add_executable(dalinira-browser-runtime-feature-integration-test
  ${I18N_SOURCES}
  browser/native/tests/runtime_feature_integration_test.cpp
  browser/native/audio/audio_platform_policy.cpp
  browser/native/audio/web_audio_effects_controller.cpp
  browser/native/engine/engine_view.cpp
  browser/native/pulse/song_recognition_service.cpp
  browser/native/pulse/song_finder_settings.cpp
  browser/native/audio/audio_capture_service.cpp
  browser/native/audio/audio_device_manager.cpp
  browser/native/pulse/song_fingerprint.cpp
  browser/native/newtab/new_tab_scheme.cpp
  browser/native/newtab/new_tab_asset_resolver.cpp
  browser/native/newtab/new_tab_html.cpp
  browser/native/layout/browser_layout.cpp
  browser/native/core/security_utils.cpp
  browser/native/core/adult_content_protection.cpp
  browser/native/core/search_engine_definition.cpp
  browser/native/core/browser_icons.cpp
  browser/native/core/search_suggestion_service.cpp
  browser/native/core/address_input_resolver.cpp
  browser/native/downloads/media_download_service.cpp
  browser/native/downloads/local_media_routing.cpp
  browser/native/downloads/yt_dlp_update_manager.cpp
)
target_link_libraries(dalinira-browser-runtime-feature-integration-test PRIVATE Qt6::Widgets Qt6::Network Qt6::Concurrent Qt6::Svg)
target_compile_definitions(dalinira-browser-runtime-feature-integration-test PRIVATE
  DALINIRA_WEB_OUTPUT_DALI_MODULE_RELATIVE_PATH="dali/web-output-audiophile.generated.js"
  DALINIRA_WEB_EQ32_DALI_MODULE_RELATIVE_PATH="dali/web-equalizer-32.generated.js"
  DALINIRA_WEB_COMPRESSOR_DALI_MODULE_RELATIVE_PATH="dali/web-dynamic-compressor.generated.js"
  DALINIRA_WEB_LIMITER_DALI_MODULE_RELATIVE_PATH="dali/web-limiter.generated.js"
  DALINIRA_WEB_BASS_ENHANCER_DALI_MODULE_RELATIVE_PATH="dali/web-bass-enhancer.generated.js"
  DALINIRA_WEB_AUTO_GAIN_DALI_MODULE_RELATIVE_PATH="dali/web-auto-gain.generated.js"
)
add_test(NAME browser-runtime-feature-integration COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-runtime-feature-integration-test>)

add_executable(dalinira-browser-phase2a-policy-test
  browser/native/tests/phase2a_policy_test.cpp
  browser/native/audio/audio_platform_policy.cpp
  browser/native/audio/audio_device_manager.cpp
  browser/native/core/browser_permission_policy.cpp
  browser/native/core/security_utils.cpp
)
target_link_libraries(dalinira-browser-phase2a-policy-test PRIVATE Qt6::Core)
add_test(NAME browser-phase2a-policy COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-phase2a-policy-test>)

add_executable(dalinira-browser-tab-scheduler-retry-test
  browser/native/tests/tab_scheduler_retry_test.cpp
  browser/native/desktop_tabs/tab_manager.cpp
  browser/native/desktop_tabs/tab_performance_manager.cpp
  browser/native/desktop_tabs/tab_lifecycle_adapter.cpp
  browser/native/desktop_tabs/tab_resource_model.cpp
  browser/native/engine/engine_view.cpp
  browser/native/desktop_tabs/system_memory_pressure_monitor.cpp
)
target_link_libraries(dalinira-browser-tab-scheduler-retry-test PRIVATE Qt6::Widgets)
add_test(NAME browser-tab-scheduler-retry COMMAND dalinira-browser-tab-scheduler-retry-test)
set_tests_properties(browser-tab-scheduler-retry PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(dalinira-browser-tab-hover-card-test
  browser/native/tests/tab_hover_card_test.cpp
  browser/native/desktop_tabs/tab_hover_card.cpp
  browser/native/desktop_tabs/tab_resource_model.cpp
  browser/native/desktop_tabs/tab_manager.cpp
  browser/native/desktop_tabs/tab_performance_manager.cpp
  browser/native/desktop_tabs/tab_lifecycle_adapter.cpp
  browser/native/desktop_tabs/system_memory_pressure_monitor.cpp
  browser/native/engine/engine_view.cpp
  ${I18N_SOURCES}
  browser/native/core/browser_icons.cpp
  browser/native/core/search_engine_definition.cpp
  browser/native/core/search_suggestion_service.cpp
  browser/native/core/address_input_resolver.cpp
)
target_link_libraries(dalinira-browser-tab-hover-card-test PRIVATE Qt6::Widgets Qt6::Svg)
add_test(NAME browser-tab-hover-card COMMAND dalinira-browser-tab-hover-card-test)
set_tests_properties(browser-tab-hover-card PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(dalinira-browser-address-input-resolver-test
  browser/native/core/search_engine_definition.cpp
  browser/native/tests/address_input_resolver_test.cpp
  browser/native/core/address_input_resolver.cpp
)
target_link_libraries(dalinira-browser-address-input-resolver-test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME browser-address-input-resolver COMMAND dalinira-browser-address-input-resolver-test)

# One DaliNira per data directory: later launches hand their pages over.
add_executable(dalinira-browser-single-instance-test
  browser/native/tests/single_instance_test.cpp
  browser/native/core/single_instance.cpp
)
target_link_libraries(dalinira-browser-single-instance-test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME browser-single-instance COMMAND dalinira-browser-single-instance-test)

# Installed web apps: app record, launcher icon and .desktop launcher.
add_executable(dalinira-browser-web-app-installer-test
  browser/native/tests/web_app_installer_test.cpp
  browser/native/core/web_app_installer.cpp
)
target_link_libraries(dalinira-browser-web-app-installer-test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME browser-web-app-installer COMMAND dalinira-browser-web-app-installer-test)
set_tests_properties(browser-web-app-installer PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(dalinira-browser-omnibox-navigation-integration-test
  browser/native/core/search_engine_definition.cpp
  browser/native/tests/omnibox_navigation_integration_test.cpp
  browser/native/core/address_input_resolver.cpp
)
target_compile_definitions(dalinira-browser-omnibox-navigation-integration-test PRIVATE DALINIRA_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(dalinira-browser-omnibox-navigation-integration-test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME browser-omnibox-navigation-integration COMMAND dalinira-browser-omnibox-navigation-integration-test)

add_executable(dalinira-browser-smart-omnibox-phase2-test
  browser/native/core/search_engine_definition.cpp
  browser/native/tests/smart_omnibox_phase2_test.cpp
  browser/native/core/address_input_resolver.cpp
  browser/native/core/domain_normalizer.cpp
  browser/native/core/history_candidate_provider.cpp
  browser/native/core/bookmark_candidate_provider.cpp
  browser/native/core/frequent_sites_candidate_provider.cpp
  browser/native/core/composite_navigation_candidate_provider.cpp
)
target_link_libraries(dalinira-browser-smart-omnibox-phase2-test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME browser-smart-omnibox-phase2 COMMAND dalinira-browser-smart-omnibox-phase2-test)

add_executable(smart_omnibox_phase2_1_test
  ${I18N_SOURCES}
  browser/native/tests/smart_omnibox_phase2_1_test.cpp
  browser/native/core/browser_profile_service.cpp
  browser/native/engine/engine_backend.cpp
  browser/native/onboarding/onboarding_manager.cpp
  browser/native/downloads/general_download_manager.cpp
  browser/native/core/search_engine_definition.cpp
  browser/native/core/search_suggestion_service.cpp
  browser/native/core/address_input_resolver.cpp
  browser/native/core/browser_policy.cpp
  browser/native/core/security_utils.cpp
  browser/native/core/adult_content_protection.cpp
  browser/native/newtab/new_tab_html.cpp
  browser/native/layout/browser_layout.cpp
  browser/native/newtab/new_tab_asset_resolver.cpp
  browser/native/newtab/new_tab_scheme.cpp
  browser/native/newtab/new_tab_background_store.cpp
  browser/native/core/browser_icons.cpp
  browser/native/passwords/device_keyring.cpp
  browser/native/passwords/credential_vault.cpp
  browser/native/passwords/credential_vault_manager.cpp
  browser/native/translate/translate_service.cpp
  browser/native/translate/translation_secret_store.cpp
  browser/native/translate/providers/libretranslate_provider.cpp
  browser/native/translate/providers/deepl_provider.cpp
  browser/native/translate/providers/google_cloud_provider.cpp
  browser/native/translate/providers/google_gtx_provider.cpp
  ${SITE_PROTECTION_SOURCES}
)
target_link_libraries(smart_omnibox_phase2_1_test PRIVATE
  Qt6::Core
  Qt6::Gui
  Qt6::Widgets

  Qt6::Network
  Qt6::Concurrent
  Qt6::DBus
  Qt6::Svg
  OpenSSL::Crypto
  dalinira-tor-core  # browser_profile_service.cpp: Tor Qt service guard
)
add_test(NAME browser-newtab-shortcuts-storage COMMAND smart_omnibox_phase2_1_test --newtab-shortcuts-storage)
add_test(NAME browser-newtab-shortcuts COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:smart_omnibox_phase2_1_test> --newtab-shortcuts)
set_tests_properties(browser-newtab-shortcuts PROPERTIES LABELS "gui" TIMEOUT 60 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
add_test(NAME smart_omnibox_phase2_1_test COMMAND smart_omnibox_phase2_1_test)
set_tests_properties(smart_omnibox_phase2_1_test PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(dalinira-phase22d-test
  ${I18N_SOURCES}
  browser/native/tests/phase22d_test.cpp
  browser/native/newtab/new_tab_html.cpp
  browser/native/layout/browser_layout.cpp
  browser/native/core/search_engine_definition.cpp
  browser/native/core/search_suggestion_service.cpp
  browser/native/core/address_input_resolver.cpp
  browser/native/core/browser_icons.cpp
  browser/native/core/adult_content_protection.cpp
  browser/native/core/security_utils.cpp
)
target_link_libraries(dalinira-phase22d-test PRIVATE Qt6::Core Qt6::Widgets Qt6::Network Qt6::Concurrent Qt6::Svg)
qt_add_resources(dalinira-phase22d-test "phase22d_test_side_widget_icons"
  PREFIX "/side-widget-icons"
  BASE browser/assets/side-widget-icons
  FILES
    browser/assets/side-widget-icons/lang-password.png
)
add_test(NAME dalinira-phase22d COMMAND dalinira-phase22d-test)
set_tests_properties(dalinira-phase22d PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

# Release verification must execute assertions in the existing standalone tests.
get_property(DALINIRA_TEST_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(DALINIRA_TEST_TARGET IN LISTS DALINIRA_TEST_TARGETS)
  if(DALINIRA_TEST_TARGET MATCHES "[-_]test$")
    target_compile_options(${DALINIRA_TEST_TARGET} PRIVATE -UNDEBUG)
  endif()
endforeach()

# The application's sources (all but main.cpp, resources included), compiled
# once for every test that runs real browser code: the tests link the same
# objects instead of compiling ~150 units each. Test-specific definitions stay
# on the test driver; the application objects use the production definitions.
# Link the object target itself so later-added usage requirements (notably the
# optional GIO proxy resolver) also reach all consumers.
get_target_property(DALINIRA_BROWSER_FULL_SOURCES dalinira-browser SOURCES)
list(REMOVE_ITEM DALINIRA_BROWSER_FULL_SOURCES browser/native/main.cpp
     browser/native/tor/tor_r8_live_verifier.cpp)
get_target_property(DALINIRA_BROWSER_FULL_LIBS dalinira-browser LINK_LIBRARIES)
get_target_property(DALINIRA_BROWSER_FULL_DEFS dalinira-browser COMPILE_DEFINITIONS)
add_library(dalinira-browser-test-objects OBJECT ${DALINIRA_BROWSER_FULL_SOURCES})
target_link_libraries(dalinira-browser-test-objects PUBLIC ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-test-objects PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(dalinira-browser-test-objects PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()
add_dependencies(dalinira-browser-test-objects dalinira-browser-policy dalinira-web-output-dali
  dalinira-adult-domain-snapshot dalinira-eq-presets-runtime dalinira-privacy-resources-runtime)
# CMake includes these objects through target_link_libraries, exactly once.
set(DALINIRA_BROWSER_FULL_SOURCES)
set(DALINIRA_BROWSER_FULL_LIBS dalinira-browser-test-objects)

# No runtime: drive the native loading UI with a recording backend.
add_executable(dalinira-browser-startup-window-lifecycle-test browser/native/tests/startup_window_lifecycle_test.cpp)
target_link_libraries(dalinira-browser-startup-window-lifecycle-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-startup-window-lifecycle COMMAND dalinira-browser-startup-window-lifecycle-test)
set_tests_properties(browser-startup-window-lifecycle PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
add_executable(dalinira-browser-window-frame-geometry-test browser/native/tests/window_frame_geometry_test.cpp)
target_link_libraries(dalinira-browser-window-frame-geometry-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-window-frame-geometry COMMAND dalinira-browser-window-frame-geometry-test)
set_tests_properties(browser-window-frame-geometry PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
add_executable(dalinira-browser-chrome-design-screenshot-test browser/native/tests/chrome_design_screenshot_test.cpp)
target_link_libraries(dalinira-browser-chrome-design-screenshot-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
target_compile_definitions(dalinira-browser-chrome-design-screenshot-test PRIVATE
  DALINIRA_CHROME_DESIGN_DEFAULT_OUT="${CMAKE_BINARY_DIR}/test-logs/chrome-design/after")
add_executable(dalinira-browser-tab-strip-scroll-test browser/native/tests/tab_strip_scroll_test.cpp)
target_link_libraries(dalinira-browser-tab-strip-scroll-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-tab-strip-scroll COMMAND dalinira-browser-tab-strip-scroll-test)
set_tests_properties(browser-tab-strip-scroll PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
add_test(NAME browser-chrome-design-screenshots COMMAND dalinira-browser-chrome-design-screenshot-test)
# The registered test always enforces the design assertions (record-only mode is for direct runs).
set_tests_properties(browser-chrome-design-screenshots PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;DALINIRA_CHROME_DESIGN_ASSERT=1" TIMEOUT 600)
add_executable(dalinira-browser-gecko-startup-window-test browser/native/tests/gecko_startup_window_test.cpp)
target_link_libraries(dalinira-browser-gecko-startup-window-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-gecko-startup-size-report
  COMMAND ${DALINIRA_TEST_LANDLOCK} ${Python3_EXECUTABLE} -I
    ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_startup_size_report_test.py)
set_tests_properties(browser-gecko-startup-size-report PROPERTIES LABELS "gecko;unit;startup" TIMEOUT 15)
add_test(NAME browser-gecko-startup-window-sealed
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_startup_window_sealed.py
    $<TARGET_FILE:dalinira-browser-gecko-startup-window-test> ${CMAKE_BINARY_DIR}/test-logs/startup-window-sealed)
add_test(NAME browser-gecko-startup-x11-fixture-sealed
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_startup_window_sealed.py
    $<TARGET_FILE:dalinira-browser-gecko-startup-window-test> ${CMAKE_BINARY_DIR}/test-logs/startup-x11-fixture-sealed --x11-fixture)
set_tests_properties(browser-gecko-startup-window-sealed browser-gecko-startup-x11-fixture-sealed
  PROPERTIES LABELS "gecko;startup" SKIP_RETURN_CODE 77 TIMEOUT 300)
# X11 window timeline for the sealed startup measurement and the passive
# desktop observer (no Qt). xcb-damage only adds first-paint detection: without
# it the tool is built without that, never failing configure.
pkg_check_modules(DALINIRA_TIMELINE_XCB REQUIRED IMPORTED_TARGET xcb xcb-res)
pkg_check_modules(DALINIRA_TIMELINE_DAMAGE QUIET IMPORTED_TARGET xcb-damage)
add_executable(dalinira-x11-window-timeline browser/native/tests/x11_window_timeline.cpp)
set_property(TARGET dalinira-x11-window-timeline PROPERTY LINK_LIBRARIES "")
target_link_libraries(dalinira-x11-window-timeline PRIVATE PkgConfig::DALINIRA_TIMELINE_XCB)
if(DALINIRA_TIMELINE_DAMAGE_FOUND)
  target_link_libraries(dalinira-x11-window-timeline PRIVATE PkgConfig::DALINIRA_TIMELINE_DAMAGE)
  target_compile_definitions(dalinira-x11-window-timeline PRIVATE DALINIRA_TIMELINE_DAMAGE=1)
else()
  message(STATUS "xcb-damage not found: dalinira-x11-window-timeline is built without first-paint detection")
  target_compile_definitions(dalinira-x11-window-timeline PRIVATE DALINIRA_TIMELINE_DAMAGE=0)
endif()
add_dependencies(dalinira-browser-gecko-startup-window-test dalinira-x11-window-timeline)
# The passive observer never writes another application's window identity.
add_test(NAME browser-x11-observer-redaction-sealed
  COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_startup_window_sealed.py
    $<TARGET_FILE:dalinira-x11-window-timeline> ${CMAKE_BINARY_DIR}/test-logs/x11-observer-redaction-sealed --observer-fixture)
set_tests_properties(browser-x11-observer-redaction-sealed PROPERTIES LABELS "startup;engine-free;privacy" SKIP_RETURN_CODE 77 TIMEOUT 120)
# A private window's downloads follow the normal profile's folder/ask setting, read only.
add_executable(dalinira-browser-private-download-settings-test browser/native/tests/private_download_settings_test.cpp)
target_link_libraries(dalinira-browser-private-download-settings-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-private-download-settings-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
add_test(NAME browser-private-download-settings COMMAND dalinira-browser-private-download-settings-test)
set_tests_properties(browser-private-download-settings PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30 LABELS "privacy")
add_executable(dalinira-browser-loading-ui-test browser/native/tests/loading_ui_test.cpp)
target_link_libraries(dalinira-browser-loading-ui-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-loading-ui COMMAND dalinira-browser-loading-ui-test)
set_tests_properties(browser-loading-ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

add_executable(dalinira-browser-sidebar-chrome-test browser/native/tests/sidebar_chrome_test.cpp)
target_link_libraries(dalinira-browser-sidebar-chrome-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-sidebar-chrome COMMAND dalinira-browser-sidebar-chrome-test)
set_tests_properties(browser-sidebar-chrome PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
add_executable(dalinira-browser-side-panel-controller-test browser/native/tests/side_panel_controller_test.cpp)
target_link_libraries(dalinira-browser-side-panel-controller-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-side-panel-controller COMMAND dalinira-browser-side-panel-controller-test)
set_tests_properties(browser-side-panel-controller PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
add_executable(dalinira-browser-sidebar-quick-access-test browser/native/tests/sidebar_quick_access_test.cpp)
target_link_libraries(dalinira-browser-sidebar-quick-access-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-sidebar-quick-access COMMAND dalinira-browser-sidebar-quick-access-test)
set_tests_properties(browser-sidebar-quick-access PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;GSETTINGS_BACKEND=memory" TIMEOUT 30)

add_executable(dalinira-browser-layout-bookmark-defaults-test browser/native/tests/layout_bookmark_defaults_test.cpp)
target_link_libraries(dalinira-browser-layout-bookmark-defaults-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-layout-bookmark-defaults COMMAND dalinira-browser-layout-bookmark-defaults-test)
set_tests_properties(browser-layout-bookmark-defaults PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;GSETTINGS_BACKEND=memory" TIMEOUT 120)

add_executable(dalinira-browser-sidebar-bookmarks-test browser/native/tests/sidebar_bookmarks_test.cpp)
target_link_libraries(dalinira-browser-sidebar-bookmarks-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-sidebar-bookmarks COMMAND dalinira-browser-sidebar-bookmarks-test)
set_tests_properties(browser-sidebar-bookmarks PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;GSETTINGS_BACKEND=memory" TIMEOUT 60)

add_executable(dalinira-browser-bookmarks-acceptance-test browser/native/tests/bookmarks_acceptance_test.cpp)
target_link_libraries(dalinira-browser-bookmarks-acceptance-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
add_test(NAME browser-bookmarks-acceptance COMMAND dalinira-browser-bookmarks-acceptance-test)
set_tests_properties(browser-bookmarks-acceptance PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;GSETTINGS_BACKEND=memory" TIMEOUT 60)
add_test(NAME browser-bookmarks-favicon-http COMMAND dalinira-browser-bookmarks-acceptance-test --favicon-http)
set_tests_properties(browser-bookmarks-favicon-http PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;GSETTINGS_BACKEND=memory" TIMEOUT 30)


find_program(DALINIRA_XVFB_RUN xvfb-run)
if(DALINIRA_XVFB_RUN)
  add_executable(dalinira-browser-sidebar-native-surface-test browser/native/tests/sidebar_native_surface_test.cpp)
  target_link_libraries(dalinira-browser-sidebar-native-surface-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
  add_test(NAME browser-sidebar-native-surface COMMAND ${DALINIRA_TEST_LANDLOCK} ${DALINIRA_XVFB_RUN} -a
    -e "${CMAKE_BINARY_DIR}/sidebar-xvfb.log" -s "-screen 0 1200x900x24 -nolisten tcp"
    $<TARGET_FILE:dalinira-browser-sidebar-native-surface-test>)
  set_tests_properties(browser-sidebar-native-surface PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=xcb" SKIP_RETURN_CODE 77 TIMEOUT 30)
  add_test(NAME browser-bookmarks-acceptance-x11 COMMAND ${DALINIRA_TEST_LANDLOCK} ${DALINIRA_XVFB_RUN} -a
    -e "${CMAKE_BINARY_DIR}/bookmarks-xvfb.log" -s "-screen 0 1280x900x24 -nolisten tcp"
    $<TARGET_FILE:dalinira-browser-bookmarks-acceptance-test>)
  set_tests_properties(browser-bookmarks-acceptance-x11 PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=xcb;GSETTINGS_BACKEND=memory;DALINIRA_NO_DESKTOP_LAUNCH=1" TIMEOUT 60)
  foreach(scale IN ITEMS 1.5 2)
    add_test(NAME browser-bookmarks-icons-x11-${scale} COMMAND ${DALINIRA_TEST_LANDLOCK} ${DALINIRA_XVFB_RUN} -a
      -e "${CMAKE_BINARY_DIR}/bookmarks-icons-${scale}-xvfb.log" -s "-screen 0 2560x1800x24 -nolisten tcp"
      $<TARGET_FILE:dalinira-browser-bookmarks-acceptance-test>)
    set_tests_properties(browser-bookmarks-icons-x11-${scale} PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=xcb;QT_SCALE_FACTOR=${scale};GSETTINGS_BACKEND=memory;DALINIRA_NO_DESKTOP_LAUNCH=1" TIMEOUT 60)
  endforeach()


endif()

# Exercise the actual native window and privileged New Tab bridge as well as
# the downloader's independent unit fixtures.
add_executable(dalinira-phase22d-integration-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/phase22d_integration_test.cpp)
target_link_libraries(dalinira-phase22d-integration-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-phase22d-integration-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
target_compile_options(dalinira-phase22d-integration-test PRIVATE -UNDEBUG)
add_dependencies(dalinira-phase22d-integration-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME dalinira-phase22d-integration COMMAND dalinira-phase22d-integration-test)
set(DALINIRA_PHASE22D_TEST_TIMEOUT 120 CACHE STRING "Phase22d integration test timeout in seconds")
set_tests_properties(dalinira-phase22d-integration PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT ${DALINIRA_PHASE22D_TEST_TIMEOUT})
add_executable(dalinira-browser-site-permission-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/site_permission_system_test.cpp)
target_link_libraries(dalinira-browser-site-permission-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-site-permission-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
target_compile_options(dalinira-browser-site-permission-test PRIVATE -UNDEBUG)
add_dependencies(dalinira-browser-site-permission-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-site-permission COMMAND dalinira-browser-site-permission-test)
set_tests_properties(browser-site-permission PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

add_executable(dalinira-browser-context-menu-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/tab_and_link_context_menu_test.cpp)
target_link_libraries(dalinira-browser-context-menu-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-context-menu-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
target_compile_options(dalinira-browser-context-menu-test PRIVATE -UNDEBUG)
add_dependencies(dalinira-browser-context-menu-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-context-menu COMMAND dalinira-browser-context-menu-test)
set_tests_properties(browser-context-menu PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

add_executable(dalinira-adult-content-protection-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/adult_content_protection_test.cpp)
target_link_libraries(dalinira-adult-content-protection-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-adult-content-protection-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
target_compile_options(dalinira-adult-content-protection-test PRIVATE -UNDEBUG)
add_dependencies(dalinira-adult-content-protection-test dalinira-browser-policy dalinira-web-output-dali dalinira-privacy-resources-runtime)
add_test(NAME adult-content-protection-test COMMAND dalinira-adult-content-protection-test)
set_tests_properties(adult-content-protection-test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

add_executable(dalinira-adult-content-benchmark
  browser/native/core/adult_content_protection.cpp
  browser/native/tests/adult_content_benchmark.cpp)
target_link_libraries(dalinira-adult-content-benchmark PRIVATE Qt6::Core Qt6::Network)
target_include_directories(dalinira-adult-content-benchmark PRIVATE browser/native)

add_executable(dalinira-adult-content-benchmark-release
  browser/native/core/adult_content_protection.cpp
  browser/native/tests/adult_content_benchmark.cpp)
target_link_libraries(dalinira-adult-content-benchmark-release PRIVATE Qt6::Core Qt6::Network)
target_include_directories(dalinira-adult-content-benchmark-release PRIVATE browser/native)
target_compile_options(dalinira-adult-content-benchmark-release PRIVATE -O3 -DNDEBUG)


add_executable(dalinira-browser-step5-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/step5_essential_features_test.cpp)
target_link_libraries(dalinira-browser-step5-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-step5-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
target_compile_options(dalinira-browser-step5-test PRIVATE -UNDEBUG)
add_dependencies(dalinira-browser-step5-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-step5-essential-features COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-step5-test>)
# The test opens three tabs at once (bookmark middle-click and open in new
# tab); the GUI monitor's web-process budget allows for them.
set_tests_properties(browser-step5-essential-features PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=xcb;DALINIRA_GUI_MAX_WEB_PROCESSES=4" TIMEOUT 120)
add_test(NAME browser-secure-dns-configuration
  COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-step5-test> --secure-dns-only)
set_tests_properties(browser-secure-dns-configuration PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=xcb"
  TIMEOUT 60)

set_tests_properties(smart_omnibox_phase2_1_test PROPERTIES TIMEOUT 90)

# Tab Sleep/Wake menu and hover-card memory (GUI tier).
add_executable(dalinira-browser-tab-memory-ux-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/tab_memory_ux_test.cpp)
target_link_libraries(dalinira-browser-tab-memory-ux-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-tab-memory-ux-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
add_dependencies(dalinira-browser-tab-memory-ux-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-tab-memory-ux COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-tab-memory-ux-test>)
set_tests_properties(browser-tab-memory-ux PROPERTIES
  # Two tabs: their content processes, plus a site's service worker or a
  # cross-site swap overlapping briefly (safe-gui-test.sh reads this budget).
  ENVIRONMENT "QT_QPA_PLATFORM=xcb;GDK_BACKEND=x11;DALINIRA_GUI_MAX_WEB_PROCESSES=4"
  TIMEOUT 240)

# Engine-scoped settings: each engine's own language, theme, audio, privacy
# and blocker settings across switches and restarts. Settings files only.
add_executable(dalinira-browser-engine-settings-scope-test
  browser/native/tests/engine_settings_scope_test.cpp
  browser/native/core/engine_settings_scope.cpp)
target_include_directories(dalinira-browser-engine-settings-scope-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/browser/native)
target_link_libraries(dalinira-browser-engine-settings-scope-test PRIVATE Qt6::Core)
add_test(NAME browser-engine-settings-scope COMMAND dalinira-browser-engine-settings-scope-test)
set_tests_properties(browser-engine-settings-scope PROPERTIES TIMEOUT 30)

# The experimental Gecko engine in the real BrowserWindow, off screen, with
# the fake Gecko host: tabs, navigation, guarded close, crash, exit.
  add_executable(dalinira-browser-gecko-window-test
    ${DALINIRA_BROWSER_FULL_SOURCES}
    browser/native/tests/gecko_browser_window_test.cpp
    browser/native/tests/developer_engine_picker_gui.cpp)
  target_link_libraries(dalinira-browser-gecko-window-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
  if(DALINIRA_NATIVE_WAYLAND_ENABLED)
    target_link_libraries(dalinira-browser-gecko-window-test PRIVATE dalinira-native-wayland)
    target_compile_definitions(dalinira-browser-gecko-window-test PRIVATE DALINIRA_NATIVE_WAYLAND_PREVIEW=1)
  endif()
  if(DALINIRA_BROWSER_FULL_DEFS)
    target_compile_definitions(dalinira-browser-gecko-window-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
  endif()
  target_compile_definitions(dalinira-browser-gecko-window-test PRIVATE
    DALINIRA_GECKO_HOST_APP_DIR="${DALINIRA_GECKO_HOST_APP_DIR}"
    DALINIRA_GECKO_FAKE_HOST="$<TARGET_FILE:dalinira-gecko-fake-host>"
    DALINIRA_FILE_ISOLATION_MEDIA="${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/fixtures/media/vp9_opus_4s.webm")
  add_dependencies(dalinira-browser-gecko-window-test dalinira-gecko-fake-host dalinira-browser-policy dalinira-web-output-dali)
  add_test(NAME browser-gecko-window COMMAND dalinira-browser-gecko-window-test)
  add_test(NAME browser-gecko-web-app-navigation
    COMMAND dalinira-browser-gecko-window-test --web-app-navigation)
  set_tests_properties(browser-gecko-web-app-navigation PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS "gecko" TIMEOUT 60)
  add_test(NAME browser-gecko-web-app-management
    COMMAND dalinira-browser-gecko-window-test --web-app-management)
  set_tests_properties(browser-gecko-web-app-management PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS "gecko" TIMEOUT 60)
  add_test(NAME browser-gecko-web-app-prompt
    COMMAND dalinira-browser-gecko-window-test --web-app-prompt)
  set_tests_properties(browser-gecko-web-app-prompt PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS "gecko" TIMEOUT 60)
  # The shared Gecko runtime fixture supervisor retains its containment checks.
  set(DALINIRA_PICKER_SUPERVISOR ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/developer_picker_gui_supervisor.py)
  add_test(NAME browser-gecko-developer-picker-harness-selftest
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --self-test
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh)
  set_tests_properties(browser-gecko-developer-picker-harness-selftest PROPERTIES LABELS "gecko" TIMEOUT 300)
  # The Gecko phase's one page: a test-owned SOCKS5 fixture on a private Unix
  # socket. Both checks run under the phase's no-network containment, without
  # a display: the fixture's protocol, refusals, limits, cleanup and
  # inheritance; and the real Gecko host, headless, loading it through the
  # socket (opt-in: DALINIRA_GECKO_HOST_TESTS=1).
  # Real native widgets, offscreen; no runtime or engine-switch restart.
  add_test(NAME browser-gecko-settings-offscreen-check
    COMMAND dalinira-browser-gecko-window-test --gecko-settings-offscreen-check)
  set_tests_properties(browser-gecko-settings-offscreen-check PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS "gecko" TIMEOUT 60 SKIP_RETURN_CODE 77)
  foreach(socks_check socks-selftest socks-gecko-headless)
    add_test(NAME browser-gecko-developer-picker-${socks_check}
      COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check ${socks_check}
        --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
        --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
        --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
        --evidence-dir ${CMAKE_BINARY_DIR}/test-logs)
    set_tests_properties(browser-gecko-developer-picker-${socks_check} PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 240)
  endforeach()
  # M3-B8 Gecko New Tab parity (favicons, search animation, search
  # suggestions) on the real host, headless, under the same containment.
  add_test(NAME browser-local-media-delivery
    COMMAND dalinira-browser-gecko-window-test --picker-socks-media-delivery)
  add_test(NAME browser-settings-opening
    COMMAND dalinira-browser-gecko-window-test --picker-socks-settings-opening)
  set_tests_properties(browser-local-media-delivery browser-settings-opening PROPERTIES TIMEOUT 30)
  add_test(NAME browser-gecko-newtab-parity-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check newtab-parity
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 240)
  set_tests_properties(browser-gecko-newtab-parity-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 300)
  add_test(NAME browser-gecko-provider-restart-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check newtab-parity
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 60)
  set_tests_properties(browser-gecko-provider-restart-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 300
    ENVIRONMENT "DALINIRA_NEWTAB_PROVIDER_RESTART=1")
  # context-menu-v1 on the real host (headless, no network): right-clicks in a
  # fixture page open the window's native menus.
  add_test(NAME browser-gecko-context-menu-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check context-menu
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 240)
  set_tests_properties(browser-gecko-context-menu-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 300)
  add_test(NAME browser-gecko-page-operations-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check page-operations
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 90)
  set_tests_properties(browser-gecko-page-operations-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 150)
  add_test(NAME browser-gecko-translation-data-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check translation-data
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 90)
  set_tests_properties(browser-gecko-translation-data-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 150)
  add_test(NAME browser-gecko-audio-probe-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check audio-probe
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 90)
  set_tests_properties(browser-gecko-audio-probe-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 150)
  add_test(NAME browser-gecko-audio-operations-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check audio-operations
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 90)
  set_tests_properties(browser-gecko-audio-operations-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 150)
  # Live media through the shared controller on the real host: measured graph
  # output for preamp/EQ/bypass/compressor, page volume/mute, element
  # replacement and navigation (headless, no network, no audio device).
  add_test(NAME browser-gecko-audio-live-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check audio-live
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 120)
  set_tests_properties(browser-gecko-audio-live-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 200)
  # page-tools-v1 on the real host: reader mode, page picture, print to PDF,
  # Save link as, view source and refusals (headless, no network).
  add_test(NAME browser-gecko-page-tools-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check page-tools
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 150)
  set_tests_properties(browser-gecko-page-tools-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 220)
  # Toolbar Back/Forward/Reload and the site button on the real host (headless).
  add_test(NAME browser-gecko-navigation-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check navigation
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 150)
  set_tests_properties(browser-gecko-navigation-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 220)
  # private-windows-v1 on the real host: private display windows, cookie
  # isolation both ways, private downloads, refused moves (headless).
  add_test(NAME browser-gecko-private-windows-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check private-windows
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 150)
  set_tests_properties(browser-gecko-private-windows-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 220)
  add_test(NAME browser-gecko-translation-production-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check translation-production
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 90)
  set_tests_properties(browser-gecko-translation-production-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 150)
  add_test(NAME browser-gecko-lifecycle-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check lifecycle
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 90)
  set_tests_properties(browser-gecko-lifecycle-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 150)
  add_test(NAME browser-gecko-lifecycle-races-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check lifecycle-races
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 90)
  set_tests_properties(browser-gecko-lifecycle-races-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 150)
  add_test(NAME browser-gecko-lifecycle-production-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check lifecycle-production
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 60)
  set_tests_properties(browser-gecko-lifecycle-production-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 100)
  # The bundled standard fonts (Katı + privacy/standardFonts) on the real host:
  # six serial DaliNira starts (state, host environ, font set, metrics, missing
  # glyphs, web font, letterboxing, content sandbox, restart, cleanup) under two
  # inherited fontconfig environments (headless, no network).
  add_test(NAME browser-gecko-standard-fonts-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check standard-fonts
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 120)
  set_tests_properties(browser-gecko-standard-fonts-contained PROPERTIES LABELS "gecko;privacy" SKIP_RETURN_CODE 77 TIMEOUT 900)
  # Privacy & Security "Restore defaults" on the real host: non-default
  # preferences, the reset through the page's button while the host runs, then
  # a restart recording what the host runs with (two serial starts, headless,
  # no network).
  add_test(NAME browser-gecko-privacy-reset-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check privacy-reset
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 120)
  set_tests_properties(browser-gecko-privacy-reset-contained PROPERTIES LABELS "gecko;privacy" SKIP_RETURN_CODE 77 TIMEOUT 400)
  add_test(NAME browser-gecko-context-menu-x11
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-test-gate.sh
      ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check context-menu-x11
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 120)
  set_tests_properties(browser-gecko-context-menu-x11 PROPERTIES LABELS "gui;gecko" RUN_SERIAL TRUE SKIP_RETURN_CODE 77 TIMEOUT 150)
  add_test(NAME browser-gecko-context-menu-hidpi-x11
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-test-gate.sh
      ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check context-menu-x11
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 120)
  set_tests_properties(browser-gecko-context-menu-hidpi-x11 PROPERTIES LABELS "gui;gecko" RUN_SERIAL TRUE
    SKIP_RETURN_CODE 77 TIMEOUT 150 ENVIRONMENT "DALINIRA_GECKO_MENU_SCALE=1.5")
  # Gecko page tools driven by real X11 mouse and keyboard input through the
  # window's menus, dialogs and shortcuts (background tab, Save link as,
  # reader, capture, save/print PDF, tab mute, view source, cookie setting).
  add_test(NAME browser-gecko-page-tools-x11
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-test-gate.sh
      ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check page-tools-x11
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 180)
  set_tests_properties(browser-gecko-page-tools-x11 PROPERTIES LABELS "gui;gecko" RUN_SERIAL TRUE SKIP_RETURN_CODE 77 TIMEOUT 220)
  # The navigation check with real pointer clicks on the toolbar (XTEST).
  add_test(NAME browser-gecko-navigation-live
    COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-gecko-window-test> --picker-socks-navigation-live)
  add_test(NAME browser-gecko-audio-live-network
    COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-gecko-window-test> --picker-socks-audio-live-network)
  set_tests_properties(browser-gecko-audio-live-network PROPERTIES TIMEOUT 240 LABELS "gui;gecko;live;audio"
    SKIP_RETURN_CODE 77 ENVIRONMENT "QT_QPA_PLATFORM=xcb")
  add_test(NAME browser-gecko-navigation-x11
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-test-gate.sh
      ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check navigation-x11
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 180)
  set_tests_properties(browser-gecko-navigation-x11 PROPERTIES LABELS "gui;gecko" RUN_SERIAL TRUE SKIP_RETURN_CODE 77 TIMEOUT 220)
  # The native New Tab load path (BrowserWindow → GeckoNewTabController →
  # GeckoSession → host) with Gecko New Tab settings restored from disk.
  add_test(NAME browser-gecko-newtab-load-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check newtab-load
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs)
  set_tests_properties(browser-gecko-newtab-load-contained PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 240)
  add_test(NAME browser-gecko-first-presentation-sealed
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_first_presentation_sealed.py
      $<TARGET_FILE:dalinira-browser-gecko-window-test> ${CMAKE_BINARY_DIR}/test-logs/first-presentation-sealed)
  set_tests_properties(browser-gecko-first-presentation-sealed PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 170)
  set_tests_properties(browser-gecko-window PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
  # M3-B8: the page's keyboard after a late surface attach (fake host, fake presentation).
  # The fake host needs trusted private ancestry too. This namespace runner
  # allows only the two reviewed engine-free modes and never opts into Gecko.
  add_test(NAME browser-gecko-focus-handoff
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_fake_lifecycle_sealed.py
      $<TARGET_FILE:dalinira-browser-gecko-window-test> --focus-handoff ${CMAKE_BINARY_DIR}/test-logs/startup-readiness-sealed)
  add_test(NAME browser-gecko-startup-cancellation-sealed
    COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_fake_lifecycle_sealed.py
      $<TARGET_FILE:dalinira-browser-gecko-window-test> --startup-cancellation ${CMAKE_BINARY_DIR}/test-logs/startup-cancellation-sealed)
  set_tests_properties(browser-gecko-focus-handoff browser-gecko-startup-cancellation-sealed
    PROPERTIES LABELS "gecko;startup;engine-free" TIMEOUT 300)
  if(NOT "$ENV{DALINIRA_REQUIRE_SEALED_TESTS}" STREQUAL "1")
    set_tests_properties(browser-gecko-focus-handoff browser-gecko-startup-cancellation-sealed
      PROPERTIES SKIP_RETURN_CODE 77)
  endif()
  set_tests_properties(browser-gecko-focus-handoff PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

  add_test(NAME browser-gecko-newtab-headless COMMAND dalinira-browser-gecko-window-test --real-newtab)
  set_tests_properties(browser-gecko-newtab-headless PROPERTIES SKIP_RETURN_CODE 77 LABELS "gecko" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120)
  add_test(NAME browser-gecko-core-headless COMMAND dalinira-browser-gecko-window-test --real-core)
  set_tests_properties(browser-gecko-core-headless PROPERTIES SKIP_RETURN_CODE 77 LABELS "gecko" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
  add_test(NAME browser-gecko-network-resilience-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check network-resilience
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 120)
  set_tests_properties(browser-gecko-network-resilience-contained PROPERTIES LABELS "gecko;privacy" SKIP_RETURN_CODE 77 TIMEOUT 160)
  add_test(NAME browser-gecko-multiwindow-headless COMMAND dalinira-browser-gecko-window-test --real-multiwindow)
  set_tests_properties(browser-gecko-multiwindow-headless PROPERTIES SKIP_RETURN_CODE 77 LABELS "gecko" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
  add_test(NAME browser-gecko-transfer-headless COMMAND dalinira-browser-gecko-window-test --real-transfer)
  set_tests_properties(browser-gecko-transfer-headless PROPERTIES SKIP_RETURN_CODE 77 LABELS "gecko" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 240)
  add_test(NAME browser-gecko-drag-headless COMMAND dalinira-browser-gecko-window-test --real-drag)
  set_tests_properties(browser-gecko-drag-headless PROPERTIES SKIP_RETURN_CODE 77 LABELS "gecko" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 300)
  # A configured proxy is never bypassed (pinned = production prefs); each
  # control turns one pin back off and must see that escape; direct = no proxy.
  foreach(proxy_variant pinned control-bypass control-failover direct)
    add_test(NAME browser-gecko-proxy-${proxy_variant}-headless COMMAND dalinira-browser-gecko-window-test --proxy-containment ${proxy_variant})
    set_tests_properties(browser-gecko-proxy-${proxy_variant}-headless PROPERTIES SKIP_RETURN_CODE 77 LABELS "gecko" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
  endforeach()
  # Security baseline (Phase A): Gecko's system proxy (environment, KDE), PAC,
  # WebRTC and adult-content blocking, with the same isolation. Exit 3 = only
  # recorded known failures (shown as Failed); see security_baseline.h.
  foreach(baseline_variant system-env-http system-env-socks5 system-env-https-scheme system-env-no-proxy system-kde-only pac-direct pac-unreachable webrtc)
    add_test(NAME browser-gecko-security-baseline-${baseline_variant}-headless COMMAND dalinira-browser-gecko-window-test --proxy-containment ${baseline_variant})
    set_tests_properties(browser-gecko-security-baseline-${baseline_variant}-headless PROPERTIES SKIP_RETURN_CODE 77 LABELS "gecko;security-baseline" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 180)
  endforeach()
  add_test(NAME browser-gecko-security-baseline-adult-headless COMMAND dalinira-browser-gecko-window-test --adult-content)
  set_tests_properties(browser-gecko-security-baseline-adult-headless PROPERTIES SKIP_RETURN_CODE 77 LABELS "gecko;security-baseline" ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 300)
  add_test(NAME browser-gecko-newtab-security
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check newtab-security
      --worker $<TARGET_FILE:dalinira-browser-gecko-window-test>
      --host-app ${DALINIRA_GECKO_HOST_APP_DIR} --gre ${DALINIRA_GECKO_DEVELOPMENT_RUNTIME}
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 240)
  set_tests_properties(browser-gecko-newtab-security PROPERTIES LABELS "gecko" SKIP_RETURN_CODE 77 TIMEOUT 300)
  add_test(NAME browser-gecko-newtab-x11 COMMAND ${DALINIRA_TEST_LANDLOCK} "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/gecko_newtab_gui_fixture.py" "$<TARGET_FILE:dalinira-browser-gecko-window-test>")
  set_tests_properties(browser-gecko-newtab-x11 PROPERTIES LABELS "gui" RUN_SERIAL TRUE SKIP_RETURN_CODE 77 TIMEOUT 120
    ENVIRONMENT "QT_QPA_PLATFORM=xcb;GDK_BACKEND=x11;DALINIRA_GUI_MAX_WEB_PROCESSES=4")

  # GUI tier (scripts/safe-gui-test.sh): the real Gecko host's window embedded
  # in the browser window on the real X11 display.
  add_executable(dalinira-browser-gecko-x11-embedding-test
    ${DALINIRA_BROWSER_FULL_SOURCES}
    browser/native/tests/gecko_x11_embedding_test.cpp)
  target_link_libraries(dalinira-browser-gecko-x11-embedding-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
  if(DALINIRA_BROWSER_FULL_DEFS)
    target_compile_definitions(dalinira-browser-gecko-x11-embedding-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
  endif()
  add_dependencies(dalinira-browser-gecko-x11-embedding-test dalinira-browser-policy dalinira-web-output-dali)
  add_test(NAME browser-gecko-x11-embedding
    COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-gecko-x11-embedding-test>)
  set_tests_properties(browser-gecko-x11-embedding PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=xcb;GDK_BACKEND=x11" TIMEOUT 240)
  # Same unchanged M3-B6 native assertions, with complete private output capture.
  add_test(NAME browser-gecko-overlays-x11 COMMAND ${DALINIRA_TEST_LANDLOCK} "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/gecko_blocker_gui_fixture.py"
    "$<TARGET_FILE:dalinira-browser-gecko-x11-embedding-test>" overlays)
  set_tests_properties(browser-gecko-overlays-x11 PROPERTIES LABELS "gui" RUN_SERIAL TRUE
    SKIP_RETURN_CODE 77 TIMEOUT 240 ENVIRONMENT "QT_QPA_PLATFORM=xcb;GDK_BACKEND=x11")
  # The bookmarks bar modes with Gecko pages, contained: Landlock denies every
  # TCP/UDP socket (the developer picker's Gecko-phase containment, no user
  # namespace: the runtime's ownership checks need real owners), private
  # storage, local file pages.
  add_executable(dalinira-browser-gecko-bookmark-bar-test
    ${DALINIRA_BROWSER_FULL_SOURCES}
    browser/native/tests/gecko_bookmark_bar_test.cpp)
  target_link_libraries(dalinira-browser-gecko-bookmark-bar-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
  if(DALINIRA_BROWSER_FULL_DEFS)
    target_compile_definitions(dalinira-browser-gecko-bookmark-bar-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
  endif()
  add_dependencies(dalinira-browser-gecko-bookmark-bar-test dalinira-browser-policy dalinira-web-output-dali)
  add_test(NAME browser-gecko-bookmark-bar-x11
    COMMAND ${DALINIRA_GUI_GATE} ${Python3_EXECUTABLE} -I
      ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/gecko_bookmark_bar_contained.py
      $<TARGET_FILE:dalinira-browser-gecko-bookmark-bar-test>)
  set_tests_properties(browser-gecko-bookmark-bar-x11 PROPERTIES LABELS "gui;gecko" RUN_SERIAL TRUE
    SKIP_RETURN_CODE 77 TIMEOUT 240)
  # M3-B8 Phase 1b: two browser windows, each with its own embedded display window.
  add_test(NAME browser-gecko-multiwindow-x11 COMMAND ${DALINIRA_TEST_LANDLOCK} "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/gecko_blocker_gui_fixture.py"
    "$<TARGET_FILE:dalinira-browser-gecko-x11-embedding-test>" multiwindow)
  set_tests_properties(browser-gecko-multiwindow-x11 PROPERTIES LABELS "gui" RUN_SERIAL TRUE
    SKIP_RETURN_CODE 77 TIMEOUT 240 ENVIRONMENT "QT_QPA_PLATFORM=xcb;GDK_BACKEND=x11")


# Security regression baseline (Phase A): records current behaviour against
# the secure one. Exit 3 = only recorded known failures (shown as Failed, never
# as a pass); 1 = an unexpected result. Every case runs inside
# security_netns_run.sh: no route off the machine, private HOME.
add_executable(dalinira-browser-security-baseline-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/security_baseline_test.cpp)
target_link_libraries(dalinira-browser-security-baseline-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-security-baseline-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
add_dependencies(dalinira-browser-security-baseline-test dalinira-browser-policy dalinira-web-output-dali)
target_compile_definitions(dalinira-browser-security-baseline-test PRIVATE
  DALINIRA_SECURITY_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
set(DALINIRA_SECURITY_NETNS ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/security_netns_run.sh)
foreach(security_case adult-store qt-services ytdlp-proxy proxy-qt proxy-gio)
  string(REPLACE "proxy-" "proxy;" security_args "--${security_case}")
  add_test(NAME browser-security-baseline-${security_case}
    COMMAND sh ${DALINIRA_SECURITY_NETNS} $<TARGET_FILE:dalinira-browser-security-baseline-test> ${security_args})
  set_tests_properties(browser-security-baseline-${security_case} PROPERTIES
    LABELS "security-baseline" SKIP_RETURN_CODE 77 TIMEOUT 900)
endforeach()
# Security regression gate (scripts/security_regression_gate.py): the same
# baselines, compared with the reviewed, versioned record of findings
# (browser/native/tests/security_known_findings.json). It fails on any new
# finding, regression, coverage change, evidence change or fixed-but-recorded
# finding; passing it is not a security pass (the recorded vulnerabilities
# stay unresolved, and the baselines above still report them). OFF by default:
# turning it on in CI or packaging is a separate release-gating decision.
option(DALINIRA_SECURITY_REGRESSION_GATE "Register the security regression gate tests (label security-regression)" OFF)
if(DALINIRA_SECURITY_REGRESSION_GATE)
  set(DALINIRA_SECURITY_GATE ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/scripts/security_regression_gate.py)
  set(DALINIRA_SECURITY_FINDINGS ${CMAKE_CURRENT_SOURCE_DIR}/browser/native/tests/security_known_findings.json)
  add_test(NAME browser-security-regression-gate-selftest COMMAND ${DALINIRA_TEST_LANDLOCK} ${DALINIRA_SECURITY_GATE} --self-test)
  set_tests_properties(browser-security-regression-gate-selftest PROPERTIES LABELS "security-regression" TIMEOUT 60)
  foreach(security_case adult-store qt-services ytdlp-proxy proxy-qt proxy-gio)
    string(REPLACE "proxy-" "proxy;" security_args "--${security_case}")
    add_test(NAME browser-security-regression-${security_case}
      COMMAND ${DALINIRA_SECURITY_GATE} --manifest ${DALINIRA_SECURITY_FINDINGS} --mode ${security_case}
        -- sh ${DALINIRA_SECURITY_NETNS} $<TARGET_FILE:dalinira-browser-security-baseline-test> ${security_args})
    set_tests_properties(browser-security-regression-${security_case} PROPERTIES
      LABELS "security-regression" SKIP_RETURN_CODE 77 TIMEOUT 900)
  endforeach()
endif()

# Windowing / input compatibility on X11, XWayland and native Wayland. The
# display plan logic runs in the default tier; the GUI tier runs once with Qt
# on xcb and once on wayland (on Wayland sessions the embedded Gecko host still
# runs through XWayland).
add_executable(dalinira-browser-window-platform-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/window_platform_test.cpp)
target_link_libraries(dalinira-browser-window-platform-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-window-platform-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
add_dependencies(dalinira-browser-window-platform-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-window-platform COMMAND dalinira-browser-window-platform-test --logic)
set_tests_properties(browser-window-platform PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
foreach(DALINIRA_QPA xcb wayland)
  add_test(NAME browser-window-platform-${DALINIRA_QPA}
    COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-window-platform-test> --gui)
  set_tests_properties(browser-window-platform-${DALINIRA_QPA} PROPERTIES
    # One window at a time, with up to three tabs.
    ENVIRONMENT "QT_QPA_PLATFORM=${DALINIRA_QPA};DALINIRA_GUI_MAX_WEB_PROCESSES=4"
    TIMEOUT 300)
endforeach()


add_executable(dalinira-language-manager-test
  ${I18N_SOURCES}
  browser/native/tests/language_manager_test.cpp
)
qt_add_resources(dalinira-language-manager-test "i18n_resources_test"
  PREFIX "/i18n"
  BASE i18n
  FILES
    i18n/languages.json
    i18n/translations/en.json
    i18n/translations/tr.json
    i18n/translations/ar.json
    i18n/translations/fr.json
)
target_link_libraries(dalinira-language-manager-test PRIVATE
  Qt6::Core
  Qt6::Gui
  Qt6::Widgets
)
target_compile_options(dalinira-language-manager-test PRIVATE -UNDEBUG)
add_test(NAME language-manager-test COMMAND dalinira-language-manager-test)
set_tests_properties(language-manager-test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

# Standalone regression programs which predate CTest registration. Keep each
# executable independent so a failure identifies the affected subsystem.
add_executable(dalinira-browser-new-tab-background-store-test
  browser/native/tests/new_tab_background_store_test.cpp
  browser/native/newtab/new_tab_background_store.cpp)
target_link_libraries(dalinira-browser-new-tab-background-store-test PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME browser-new-tab-background-store COMMAND dalinira-browser-new-tab-background-store-test)

add_executable(dalinira-browser-tab-throbber-test
  browser/native/tests/tab_throbber_test.cpp
  browser/native/desktop_tabs/tab_throbber.cpp)
target_link_libraries(dalinira-browser-tab-throbber-test PRIVATE Qt6::Widgets)
add_test(NAME browser-tab-throbber COMMAND dalinira-browser-tab-throbber-test)
set_tests_properties(browser-tab-throbber PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(dalinira-browser-tab-manager-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/tab_manager_test.cpp)
target_link_libraries(dalinira-browser-tab-manager-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-tab-manager-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
add_dependencies(dalinira-browser-tab-manager-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-tab-manager COMMAND dalinira-browser-tab-manager-test)
set_tests_properties(browser-tab-manager PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(dalinira-browser-internal-tab-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/internal_tab_test.cpp)
target_link_libraries(dalinira-browser-internal-tab-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-internal-tab-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
add_dependencies(dalinira-browser-internal-tab-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-internal-tab COMMAND dalinira-browser-internal-tab-test)
set_tests_properties(browser-internal-tab PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(dalinira-browser-onboarding-test
  browser/native/tests/onboarding_test.cpp
  browser/native/onboarding/browser_data_importer.cpp
  browser/native/onboarding/import_step.cpp
  browser/native/onboarding/layout_step.cpp
  browser/native/onboarding/search_privacy_step.cpp
  browser/native/onboarding/ready_step.cpp
  browser/native/onboarding/onboarding_manager.cpp
  browser/native/onboarding/onboarding_step.cpp
  browser/native/onboarding/onboarding_view.cpp
  browser/native/onboarding/welcome_step.cpp
  browser/native/onboarding/aurora_wave_background.cpp
  browser/native/onboarding/onboarding_window.cpp
  browser/native/layout/browser_layout.cpp
  browser/native/layout/theme_catalog.cpp
  browser/native/layout/browser_layout_controller.cpp
  browser/native/layout/browser_side_panel.cpp
  browser/native/layout/side_panel_quick_access_widget.cpp
  browser/native/layout/side_panel_bookmarks_widget.cpp
  browser/native/core/application_identity.cpp
  browser/native/core/browser_icons.cpp
  browser/native/core/search_engine_definition.cpp
  browser/native/i18n/language_manager.cpp)
target_link_libraries(dalinira-browser-onboarding-test PRIVATE Qt6::Widgets Qt6::Svg SQLite3::SQLite3)
target_compile_definitions(dalinira-browser-onboarding-test PRIVATE DALINIRA_BROWSER_VERSION="${PROJECT_VERSION}")
add_test(NAME browser-onboarding COMMAND dalinira-browser-onboarding-test)
set_tests_properties(browser-onboarding PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# The auto-hiding side tab panel's states, without a web engine.
add_executable(dalinira-browser-side-panel-auto-hide-test
  browser/native/tests/side_panel_auto_hide_test.cpp
  browser/native/layout/browser_layout.cpp
  browser/native/layout/theme_catalog.cpp
  browser/native/layout/browser_layout_controller.cpp
  browser/native/layout/browser_side_panel.cpp
  browser/native/layout/side_panel_quick_access_widget.cpp
  browser/native/layout/side_panel_bookmarks_widget.cpp
  browser/native/core/browser_icons.cpp
  browser/native/core/search_engine_definition.cpp
  browser/native/i18n/language_manager.cpp)
target_link_libraries(dalinira-browser-side-panel-auto-hide-test PRIVATE Qt6::Widgets Qt6::Svg)
add_test(NAME browser-side-panel-auto-hide COMMAND dalinira-browser-side-panel-auto-hide-test)
set_tests_properties(browser-side-panel-auto-hide PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# The web app window's quick-access button and its preferences, without a
# web engine.
add_executable(dalinira-browser-web-app-quick-launcher-test
  browser/native/tests/web_app_quick_launcher_test.cpp
  browser/native/webapp/web_app_quick_launcher.cpp
  browser/native/webapp/web_app_quick_launcher_settings.cpp)
target_link_libraries(dalinira-browser-web-app-quick-launcher-test PRIVATE Qt6::Widgets)
if(TARGET PkgConfig::DALINIRA_GECKO_XCB)
  target_link_libraries(dalinira-browser-web-app-quick-launcher-test PRIVATE PkgConfig::DALINIRA_GECKO_XCB)
  target_compile_definitions(dalinira-browser-web-app-quick-launcher-test PRIVATE DALINIRA_QUICK_LAUNCHER_XCB=1)
endif()
add_test(NAME browser-web-app-quick-launcher COMMAND dalinira-browser-web-app-quick-launcher-test)
set_tests_properties(browser-web-app-quick-launcher PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# The web app window's feature panel (navigation stack over the page area,
# the page never hidden), without a web engine.
add_executable(dalinira-browser-web-app-panel-host-test
  browser/native/tests/web_app_panel_host_test.cpp
  browser/native/webapp/web_app_panel_host.cpp
  browser/native/i18n/language_manager.cpp)
target_link_libraries(dalinira-browser-web-app-panel-host-test PRIVATE Qt6::Widgets)
add_test(NAME browser-web-app-panel-host COMMAND dalinira-browser-web-app-panel-host-test)
set_tests_properties(browser-web-app-panel-host PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

# Bookmarks bar visibility modes and the floating auto-hide bar, without a
# web engine: the mode, docking and pointer logic is the window layer's.
add_executable(dalinira-browser-bookmark-bar-modes-test
  browser/native/tests/bookmark_bar_modes_test.cpp
  browser/native/layout/bookmark_bar_controller.cpp
  browser/native/layout/browser_layout.cpp)
target_link_libraries(dalinira-browser-bookmark-bar-modes-test PRIVATE Qt6::Widgets)
target_compile_options(dalinira-browser-bookmark-bar-modes-test PRIVATE -UNDEBUG)
add_test(NAME browser-bookmark-bar-modes COMMAND dalinira-browser-bookmark-bar-modes-test)
set_tests_properties(browser-bookmark-bar-modes PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)

add_executable(dalinira-browser-tab-performance-manager-test
  browser/native/tests/tab_performance_manager_test.cpp
  browser/native/desktop_tabs/tab_manager.cpp
  browser/native/desktop_tabs/tab_performance_manager.cpp
  browser/native/desktop_tabs/tab_lifecycle_adapter.cpp
  browser/native/desktop_tabs/tab_resource_model.cpp
  browser/native/engine/engine_view.cpp
  browser/native/desktop_tabs/system_memory_pressure_monitor.cpp)
target_link_libraries(dalinira-browser-tab-performance-manager-test PRIVATE Qt6::Widgets)
add_test(NAME browser-tab-performance-manager COMMAND dalinira-browser-tab-performance-manager-test)
set_tests_properties(browser-tab-performance-manager PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

# The shared tab sleeping policy both engines follow (engine-neutral, no GUI).
add_executable(dalinira-browser-tab-sleep-policy-test
  browser/native/tests/tab_sleep_policy_test.cpp
  browser/native/desktop_tabs/tab_manager.cpp
  browser/native/desktop_tabs/tab_performance_manager.cpp
  browser/native/desktop_tabs/tab_lifecycle_adapter.cpp
  browser/native/desktop_tabs/tab_resource_model.cpp
  browser/native/engine/engine_view.cpp
  browser/native/desktop_tabs/system_memory_pressure_monitor.cpp)
target_link_libraries(dalinira-browser-tab-sleep-policy-test PRIVATE Qt6::Widgets)
add_test(NAME browser-tab-sleep-policy COMMAND dalinira-browser-tab-sleep-policy-test)
set_tests_properties(browser-tab-sleep-policy PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  add_test(NAME browser-tab-sleep-policy-contained
    COMMAND ${Python3_EXECUTABLE} -I ${DALINIRA_PICKER_SUPERVISOR} --contained-check tab-sleep-policy
      --worker $<TARGET_FILE:dalinira-browser-tab-sleep-policy-test>
      --netns-exec ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-netns-exec.sh
      --evidence-dir ${CMAKE_BINARY_DIR}/test-logs --gecko-timeout 60)
  set_tests_properties(browser-tab-sleep-policy-contained PROPERTIES TIMEOUT 90)


# PageTranslator on an EngineView engine through a stub (no engine, no GUI).
add_executable(dalinira-browser-page-translator-engine-test
  browser/native/tests/page_translator_engine_test.cpp
  browser/native/engine/engine_backend.cpp
  browser/native/engine/engine_view.cpp
  browser/native/translate/page_translator.cpp
  browser/native/translate/translate_service.cpp
  browser/native/translate/translation_secret_store.cpp
  browser/native/translate/language_detector.cpp
  browser/native/translate/providers/libretranslate_provider.cpp
  browser/native/translate/providers/deepl_provider.cpp
  browser/native/translate/providers/google_cloud_provider.cpp
  browser/native/translate/providers/google_gtx_provider.cpp
  browser/native/passwords/device_keyring.cpp
  browser/native/passwords/credential_vault.cpp
  browser/native/passwords/credential_vault_manager.cpp
  browser/native/core/security_utils.cpp
  ${I18N_SOURCES})
target_link_libraries(dalinira-browser-page-translator-engine-test PRIVATE
  Qt6::Widgets Qt6::Network Qt6::Concurrent Qt6::DBus OpenSSL::Crypto)
add_test(NAME browser-page-translator-engine COMMAND dalinira-browser-page-translator-engine-test)
set_tests_properties(browser-page-translator-engine PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

# The translate bubble is a WM-unmanaged overlay (headless window-flag check).
add_executable(dalinira-browser-translate-bubble-flags-test
  browser/native/tests/translate_bubble_flags_test.cpp
  browser/native/translate/translate_bubble_popup.cpp
  browser/native/engine/engine_backend.cpp
  browser/native/engine/engine_view.cpp
  browser/native/translate/page_translator.cpp
  browser/native/translate/translate_service.cpp
  browser/native/translate/translation_secret_store.cpp
  browser/native/translate/language_detector.cpp
  browser/native/translate/providers/libretranslate_provider.cpp
  browser/native/translate/providers/deepl_provider.cpp
  browser/native/translate/providers/google_cloud_provider.cpp
  browser/native/translate/providers/google_gtx_provider.cpp
  browser/native/passwords/device_keyring.cpp
  browser/native/passwords/credential_vault.cpp
  browser/native/passwords/credential_vault_manager.cpp
  browser/native/core/security_utils.cpp
  ${I18N_SOURCES})
target_link_libraries(dalinira-browser-translate-bubble-flags-test PRIVATE
  Qt6::Widgets Qt6::Network Qt6::Concurrent Qt6::DBus OpenSSL::Crypto)
add_test(NAME browser-translate-bubble-flags COMMAND dalinira-browser-translate-bubble-flags-test)
set_tests_properties(browser-translate-bubble-flags PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

add_executable(dalinira-browser-translate-service-test
  browser/native/tests/translate_service_test.cpp
  browser/native/translate/translate_service.cpp
  browser/native/translate/translation_secret_store.cpp
  browser/native/translate/language_detector.cpp
  browser/native/translate/providers/libretranslate_provider.cpp
  browser/native/translate/providers/deepl_provider.cpp
  browser/native/translate/providers/google_cloud_provider.cpp
  browser/native/translate/providers/google_gtx_provider.cpp
  browser/native/passwords/device_keyring.cpp
  browser/native/passwords/credential_vault.cpp
  browser/native/passwords/credential_vault_manager.cpp
  browser/native/core/security_utils.cpp)
target_link_libraries(dalinira-browser-translate-service-test PRIVATE
  Qt6::Core Qt6::Network Qt6::Concurrent Qt6::DBus OpenSSL::Crypto)
add_test(NAME browser-translate-service COMMAND dalinira-browser-translate-service-test)

add_executable(dalinira-browser-yt-dlp-fixture-v1 browser/native/tests/yt_dlp_version_fixture.cpp)
target_compile_definitions(dalinira-browser-yt-dlp-fixture-v1 PRIVATE DALINIRA_YTDLP_FIXTURE_VERSION="2099.01.01")
add_executable(dalinira-browser-yt-dlp-fixture-v2 browser/native/tests/yt_dlp_version_fixture.cpp)
target_compile_definitions(dalinira-browser-yt-dlp-fixture-v2 PRIVATE DALINIRA_YTDLP_FIXTURE_VERSION="2099.02.02")
add_executable(dalinira-browser-yt-dlp-update-manager-test
  browser/native/tests/yt_dlp_update_manager_test.cpp
  browser/native/downloads/yt_dlp_update_manager.cpp
  browser/native/downloads/media_download_service.cpp
  browser/native/downloads/local_media_routing.cpp
  browser/native/core/adult_content_protection.cpp
  browser/native/core/security_utils.cpp)
target_link_libraries(dalinira-browser-yt-dlp-update-manager-test PRIVATE Qt6::Core Qt6::Network)
add_test(NAME browser-yt-dlp-update-manager COMMAND dalinira-browser-yt-dlp-update-manager-test
  $<TARGET_FILE:dalinira-browser-yt-dlp-fixture-v1>
  $<TARGET_FILE:dalinira-browser-yt-dlp-fixture-v2>)
add_dependencies(dalinira-browser-yt-dlp-update-manager-test
  dalinira-browser-yt-dlp-fixture-v1 dalinira-browser-yt-dlp-fixture-v2)
set_tests_properties(browser-yt-dlp-update-manager PROPERTIES TIMEOUT 90)

add_executable(dalinira-browser-adaptive-audio-dsp-test
  browser/native/tests/adaptive_audio_dsp_test.cpp
  browser/native/audio/audio_platform_policy.cpp
  browser/native/audio/web_audio_effects_controller.cpp
  browser/native/audio/audio_effects_page.cpp
  browser/native/eq/eq_preset_repository.cpp
  browser/native/eq/eq_preset_page.cpp
  browser/native/desktop_tabs/tab_manager.cpp
  browser/native/desktop_tabs/tab_performance_manager.cpp
  browser/native/desktop_tabs/tab_lifecycle_adapter.cpp
  browser/native/desktop_tabs/tab_resource_model.cpp
  browser/native/engine/engine_view.cpp
  browser/native/desktop_tabs/system_memory_pressure_monitor.cpp)
target_link_libraries(dalinira-browser-adaptive-audio-dsp-test PRIVATE
  Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg)
target_compile_definitions(dalinira-browser-adaptive-audio-dsp-test PRIVATE
  DALINIRA_WEB_OUTPUT_DALI_MODULE_RELATIVE_PATH="dali/web-output-audiophile.generated.js"
  DALINIRA_WEB_EQ32_DALI_MODULE_RELATIVE_PATH="dali/web-equalizer-32.generated.js"
  DALINIRA_WEB_COMPRESSOR_DALI_MODULE_RELATIVE_PATH="dali/web-dynamic-compressor.generated.js"
  DALINIRA_WEB_LIMITER_DALI_MODULE_RELATIVE_PATH="dali/web-limiter.generated.js"
  DALINIRA_WEB_BASS_ENHANCER_DALI_MODULE_RELATIVE_PATH="dali/web-bass-enhancer.generated.js"
  DALINIRA_WEB_AUTO_GAIN_DALI_MODULE_RELATIVE_PATH="dali/web-auto-gain.generated.js")
qt_add_resources(dalinira-browser-adaptive-audio-dsp-test "adaptive_audio_effects_icons"
  PREFIX "/audio-effects-icons" BASE browser/assets/audio-effects-icons
  FILES ${DALINIRA_AUDIO_EFFECTS_ICONS}
)
add_dependencies(dalinira-browser-adaptive-audio-dsp-test dalinira-web-output-dali dalinira-eq-presets-runtime)
add_test(NAME browser-adaptive-audio-dsp COMMAND dalinira-browser-adaptive-audio-dsp-test)
set_tests_properties(browser-adaptive-audio-dsp PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# These two UI tests intentionally use the application source set because the
# Settings and profile objects coordinate multiple subsystem hooks.
add_executable(dalinira-browser-performance-settings-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/performance_settings_test.cpp)
target_link_libraries(dalinira-browser-performance-settings-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-performance-settings-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
add_dependencies(dalinira-browser-performance-settings-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-performance-settings COMMAND dalinira-browser-performance-settings-test)
set_tests_properties(browser-performance-settings PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

add_executable(dalinira-browser-tab-audible-fullscreen-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/tab_audible_and_fullscreen_test.cpp)
target_link_libraries(dalinira-browser-tab-audible-fullscreen-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-tab-audible-fullscreen-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
add_dependencies(dalinira-browser-tab-audible-fullscreen-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-tab-audible-fullscreen COMMAND dalinira-browser-tab-audible-fullscreen-test)
set_tests_properties(browser-tab-audible-fullscreen PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

# Tests that open real windows on the desktop display (GUI tier). They run
# through ${DALINIRA_GUI_GATE}, so a plain `ctest` skips them; run them with
# scripts/safe-gui-test.sh (one at a time, resource monitor, crash/GPU-error
# checks, no core dumps). Gecko GUI tests use the desktop's validated GPU
# selection. Window-manager stress, fullscreen and live sites are a further
# opt-in tier (safe-gui-test.sh --manual / --live).
foreach(DALINIRA_GUI_TEST browser-critical-tab-drag-scenario browser-runtime-feature-integration browser-phase2a-policy)
  set_tests_properties(${DALINIRA_GUI_TEST} PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=xcb")
endforeach()
set(DALINIRA_GUI_TESTS
  browser-desktop-tab-system browser-tab-drag-controller browser-critical-tab-drag-scenario
  browser-runtime-feature-integration browser-phase2a-policy browser-step5-essential-features
  browser-tab-memory-ux
   browser-window-platform-xcb browser-window-platform-wayland
  browser-secure-dns-configuration
  )
  list(APPEND DALINIRA_GUI_TESTS browser-gecko-x11-embedding)
set_tests_properties(${DALINIRA_GUI_TESTS} PROPERTIES RUN_SERIAL TRUE SKIP_RETURN_CODE 77)

# X11 map check used by scripts/safe-gui-test.sh before any GUI test.
pkg_check_modules(DALINIRA_XLIB x11)
if(DALINIRA_XLIB_FOUND)
  add_executable(dalinira-x11-map-probe browser/native/tools/x11_map_probe.cpp)
  target_include_directories(dalinira-x11-map-probe PRIVATE ${DALINIRA_XLIB_INCLUDE_DIRS})
  set_property(TARGET dalinira-x11-map-probe PROPERTY LINK_LIBRARIES ${DALINIRA_XLIB_LIBRARIES})
  set_target_properties(dalinira-x11-map-probe PROPERTIES AUTOMOC OFF)
endif()

# Keep assertions enabled in Release and apply the same conservative warning
# coverage used by the application to all DaliNira-owned test executables.
get_property(DALINIRA_ALL_TEST_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(DALINIRA_TEST_TARGET IN LISTS DALINIRA_ALL_TEST_TARGETS)
  if(DALINIRA_TEST_TARGET MATCHES "[-_]test$")
    target_compile_options(${DALINIRA_TEST_TARGET} PRIVATE -UNDEBUG)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
      target_compile_options(${DALINIRA_TEST_TARGET} PRIVATE -Wall -Wextra -Wno-unused-parameter)
    endif()
  endif()
endforeach()

set_tests_properties(
  browser-credential-vault-test
  browser-password-manager-page-test browser-security-utils
  PROPERTIES LABELS "security;passwords")
set_tests_properties(
  browser-web-audio-effects browser-adaptive-audio-dsp
  PROPERTIES LABELS "audio;gecko")
set_tests_properties(
  browser-runtime-feature-integration dalinira-phase22d-integration
  browser-site-permission browser-context-menu browser-step5-essential-features
   browser-tab-audible-fullscreen
  PROPERTIES LABELS "integration;gecko")

# Appended last: other blocks above set these tests' LABELS.
set_property(TEST ${DALINIRA_GUI_TESTS} APPEND PROPERTY LABELS gui)

# Localization: one shared catalog for both engines.
# Stand-alone tests whose sources now show catalog strings link the manager.
foreach(DALINIRA_I18N_TARGET
    dalinira-browser-eq-preset-repository-test dalinira-browser-web-audio-effects-test
    dalinira-browser-web-audio-engine-unit-test
    dalinira-browser-credential-vault-test dalinira-browser-song-finder-test
     dalinira-browser-media-download-service-test
    dalinira-password-manager-page-test dalinira-browser-general-download-manager-test
    dalinira-browser-phase2a-policy-test dalinira-browser-address-input-resolver-test
    dalinira-browser-omnibox-navigation-integration-test dalinira-browser-smart-omnibox-phase2-test
    dalinira-browser-new-tab-background-store-test
    dalinira-browser-translate-service-test dalinira-browser-yt-dlp-update-manager-test
    dalinira-browser-adaptive-audio-dsp-test )
  target_sources(${DALINIRA_I18N_TARGET} PRIVATE ${I18N_SOURCES})
  target_link_libraries(${DALINIRA_I18N_TARGET} PRIVATE Qt6::Gui)
endforeach()

add_executable(dalinira-browser-localization-ui-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/localization_ui_test.cpp)
target_link_libraries(dalinira-browser-localization-ui-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-localization-ui-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
target_compile_options(dalinira-browser-localization-ui-test PRIVATE -UNDEBUG)
add_dependencies(dalinira-browser-localization-ui-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-localization-ui COMMAND dalinira-browser-localization-ui-test)
set_tests_properties(browser-localization-ui PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
  TIMEOUT 180)

add_executable(dalinira-browser-home-startup-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/home_startup_settings_test.cpp)
target_link_libraries(dalinira-browser-home-startup-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-home-startup-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
target_compile_options(dalinira-browser-home-startup-test PRIVATE -UNDEBUG)
add_dependencies(dalinira-browser-home-startup-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-home-startup COMMAND dalinira-browser-home-startup-test)
set_tests_properties(browser-home-startup PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
  TIMEOUT 180)

# One controlled GUI validation per engine (gated like the other GUI tests;
# run through scripts/safe-gui-test.sh).
add_executable(dalinira-browser-localization-gui-test
  ${DALINIRA_BROWSER_FULL_SOURCES}
  browser/native/tests/localization_gui_test.cpp)
target_link_libraries(dalinira-browser-localization-gui-test PRIVATE ${DALINIRA_BROWSER_FULL_LIBS})
if(DALINIRA_BROWSER_FULL_DEFS)
  target_compile_definitions(dalinira-browser-localization-gui-test PRIVATE ${DALINIRA_BROWSER_FULL_DEFS})
endif()
add_dependencies(dalinira-browser-localization-gui-test dalinira-browser-policy dalinira-web-output-dali)
add_test(NAME browser-localization-gui
         COMMAND ${DALINIRA_GUI_GATE} $<TARGET_FILE:dalinira-browser-localization-gui-test>)
set_tests_properties(browser-localization-gui PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=xcb"
  TIMEOUT 240 RUN_SERIAL TRUE SKIP_RETURN_CODE 77 LABELS gui)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME i18n-audit
           COMMAND ${DALINIRA_TEST_LANDLOCK} ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/i18n_audit.py)
  add_test(NAME i18n-audit-selftest
           COMMAND ${DALINIRA_TEST_LANDLOCK} ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/i18n_audit_selftest.py)
endif()

# Legacy tests assert the Turkish source wording. Pin their UI language so the
# result does not depend on the machine locale; language tests manage it.
get_property(DALINIRA_ALL_TESTS DIRECTORY PROPERTY TESTS)
foreach(DALINIRA_TEST ${DALINIRA_ALL_TESTS})
  if(NOT DALINIRA_TEST MATCHES "^(language-manager-test|browser-localization-.*|i18n-audit.*)$")
    set_property(TEST ${DALINIRA_TEST} APPEND PROPERTY ENVIRONMENT "DALINIRA_UI_LANGUAGE=tr")
  endif()
endforeach()

endif()  # DALINIRA_BUILD_TESTS

# -------------------------------------------------------------
# Installation Rules
# -------------------------------------------------------------
include(GNUInstallDirs)

set(DALINIRA_RUNTIME_INSTALL_DIR "lib/dalinira-browser")

# Test hooks expose diagnostic commands and must not enter a staged release.
# This precedes all ordinary install copies, including the application binary.
if(DALINIRA_GECKO_TEST_HOOKS)
  install(CODE [[message(FATAL_ERROR
    "Test-hook builds cannot be installed or packaged. Configure with "
    "DALINIRA_GECKO_TEST_HOOKS=OFF.")]])
endif()

install(TARGETS dalinira-browser
  RUNTIME DESTINATION ${DALINIRA_RUNTIME_INSTALL_DIR}
)

if(DALINIRA_TOR_RUNTIME_PACKAGE)
  install(DIRECTORY "${DALINIRA_TOR_RUNTIME_PACKAGE}/"
          DESTINATION ${DALINIRA_RUNTIME_INSTALL_DIR}/tor
          COMPONENT TorRuntime USE_SOURCE_PERMISSIONS)
endif()

if(NOT DALINIRA_GECKO_TEST_HOOKS)
  # Built by dalinira-gecko-host-package with test-hooks=off: the DaliNira
  # Gecko Host application the runtime runs.
  install(DIRECTORY "${DALINIRA_GECKO_HOST_APP_DIR}/"
    DESTINATION ${DALINIRA_RUNTIME_INSTALL_DIR}/gecko-host
    COMPONENT GeckoHost
    FILE_PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ
    DIRECTORY_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
  )
endif()

# The Web Audio engine is compiled from the checked-in .dl sources.  Keep the
# generated modules beside the installed executable: WebAudioEffectsController
# deliberately loads these trusted modules from disk before injecting them into
# supported media pages.  Omitting this directory made development builds work
# while distro/AUR installs silently had no DSP engine.
install(FILES
  ${DALI_WEB_OUTPUT_MODULE}
  ${DALI_WEB_EQ32_MODULE}
  ${DALI_WEB_COMPRESSOR_MODULE}
  ${DALI_WEB_LIMITER_MODULE}
  ${DALI_WEB_BASS_ENHANCER_MODULE}
  ${DALI_WEB_AUTO_GAIN_MODULE}
  DESTINATION ${DALINIRA_RUNTIME_INSTALL_DIR}/dali
)

# The policy follows the same executable-relative lookup used by main.cpp.
install(FILES ${DALI_POLICY_JSON}
  DESTINATION ${DALINIRA_RUNTIME_INSTALL_DIR}
)

install(FILES
  ${DALINIRA_ADULT_DOMAINS_SNAPSHOT}
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/privacy/adult_allowlist.txt
  DESTINATION ${DALINIRA_RUNTIME_INSTALL_DIR}/resources/privacy
)

install(DIRECTORY i18n
  DESTINATION ${CMAKE_INSTALL_DATADIR}/dalinira-browser
)

# Runtime images and SVG controls served by dalinira://newtab.
install(DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/assets/new-tab/
  DESTINATION ${CMAKE_INSTALL_DATADIR}/dalinira-browser/new-tab
)

# The Gecko runtime (the GRE: firefox, libxul, plugin-container, omni.ja, ...)
# beside the browser, where GeckoRuntime::developmentPaths() finds it
# (lib/dalinira-browser/gecko). It must pass GeckoRuntime::validate()
# (dalinira-browser --check-gecko-runtime) on the installed system.
if(DALINIRA_GECKO_RUNTIME_PACKAGE)
  if(NOT EXISTS "${DALINIRA_GECKO_RUNTIME_PACKAGE}/firefox" OR
     NOT EXISTS "${DALINIRA_GECKO_RUNTIME_PACKAGE}/libxul.so")
    message(FATAL_ERROR "DALINIRA_GECKO_RUNTIME_PACKAGE (${DALINIRA_GECKO_RUNTIME_PACKAGE}) "
                        "is not a Gecko runtime directory (no firefox / libxul.so)")
  endif()
  install(DIRECTORY "${DALINIRA_GECKO_RUNTIME_PACKAGE}/"
    DESTINATION ${DALINIRA_RUNTIME_INSTALL_DIR}/gecko
    COMPONENT GeckoRuntime
    USE_SOURCE_PERMISSIONS
    PATTERN "DALI-NIRA-CANDIDATE-INFO.json" EXCLUDE
  )
endif()

# Beside dalinira-browser: PacEvaluator starts it from the application directory.
install(TARGETS dalinira-pac-sandbox
  RUNTIME DESTINATION ${DALINIRA_RUNTIME_INSTALL_DIR}
)

configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/linux/dalinira-browser.in
  ${CMAKE_CURRENT_BINARY_DIR}/dalinira-browser-launcher
  @ONLY
)
install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/dalinira-browser-launcher
  DESTINATION bin
  RENAME dalinira-browser
)

# Installed launchers resolve the icon installed into hicolor. The build-tree
# preview must resolve our current artwork directly, independent of an older
# installed application or desktop icon-theme cache.
configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/linux/dalinira.desktop.in
  ${CMAKE_CURRENT_BINARY_DIR}/packaging/dalinira.desktop
  @ONLY
)
file(READ "${CMAKE_CURRENT_BINARY_DIR}/packaging/dalinira.desktop" DALINIRA_BUILD_DESKTOP_ENTRY)
string(REPLACE "Icon=dalinira\n"
  "Icon=${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-128.png\n"
  DALINIRA_BUILD_DESKTOP_ENTRY "${DALINIRA_BUILD_DESKTOP_ENTRY}")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/dalinira.desktop" CONTENT "${DALINIRA_BUILD_DESKTOP_ENTRY}")

install(FILES ${CMAKE_CURRENT_BINARY_DIR}/packaging/dalinira.desktop
  DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
)

# Application icons
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-16.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/16x16/apps RENAME dalinira.png)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-24.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/24x24/apps RENAME dalinira.png)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-32.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/32x32/apps RENAME dalinira.png)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-48.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/48x48/apps RENAME dalinira.png)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-64.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/64x64/apps RENAME dalinira.png)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-128.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/128x128/apps RENAME dalinira.png)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-256.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps RENAME dalinira.png)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser-512.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/512x512/apps RENAME dalinira.png)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/dalinira-browser.png
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/1024x1024/apps RENAME dalinira.png)

# Lang Password vault backups (.dlvault): MIME type + file icon for file managers.
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/linux/dalinira-vault.xml
  DESTINATION ${CMAKE_INSTALL_DATADIR}/mime/packages)
install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/browser/assets/icons/application-x-dalinira-vault.svg
  DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/mimetypes)

# Optional standard font set, beside the Gecko host.
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/fonts-standard
  DESTINATION ${DALINIRA_RUNTIME_INSTALL_DIR}
  FILE_PERMISSIONS OWNER_READ OWNER_WRITE GROUP_READ WORLD_READ
  DIRECTORY_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
)

# AutoEQ presets
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/browser/resources/eq-presets
  DESTINATION ${CMAKE_INSTALL_DATADIR}/dalinira-browser
)

# Native .deb / .rpm packages, with the runtime (GStreamer media plugins) as
# package dependencies.
include(${CMAKE_CURRENT_SOURCE_DIR}/packaging/linux/cpack.cmake)

if(DALINIRA_BUILD_TESTS)
# M3-B8 actual-connection/capability checks: no engine or display server launch.
add_executable(dalinira-display-connection-test browser/native/tests/display_connection_test.cpp browser/native/engine/display_platform.cpp)
target_include_directories(dalinira-display-connection-test PRIVATE browser/native)
target_link_libraries(dalinira-display-connection-test PRIVATE Qt6::Widgets)
add_test(NAME browser-display-connection COMMAND dalinira-display-connection-test)
set_tests_properties(browser-display-connection PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
add_test(NAME browser-gecko-display-startup-default
  COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-test-gate.sh $<TARGET_FILE:dalinira-browser> --check-display-transport)
set_tests_properties(browser-gecko-display-startup-default PROPERTIES
  LABELS "gui;gecko" TIMEOUT 45 RUN_SERIAL TRUE SKIP_RETURN_CODE 77
  ENVIRONMENT "DALINIRA_NATIVE_WAYLAND=0;DALINIRA_GUI_MAX_WEB_PROCESSES=4")
if(DALINIRA_NATIVE_WAYLAND_ENABLED)
  add_test(NAME browser-gecko-display-startup-wayland
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-test-gate.sh $<TARGET_FILE:dalinira-browser> --check-display-transport)
  set_tests_properties(browser-gecko-display-startup-wayland PROPERTIES
    LABELS "gui;gecko" TIMEOUT 45 RUN_SERIAL TRUE SKIP_RETURN_CODE 77
    ENVIRONMENT "DALINIRA_NATIVE_WAYLAND=1;DALINIRA_GUI_MAX_WEB_PROCESSES=4")
  add_test(NAME browser-gecko-display-startup-fallback
    COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/gui-test-gate.sh $<TARGET_FILE:dalinira-browser> --check-display-transport)
  set_tests_properties(browser-gecko-display-startup-fallback PROPERTIES
    LABELS "gui;gecko" TIMEOUT 45 RUN_SERIAL TRUE SKIP_RETURN_CODE 77
    ENVIRONMENT "DALINIRA_NATIVE_WAYLAND=1;WAYLAND_DISPLAY=dalinira-missing-wayland-test;DALINIRA_GUI_MAX_WEB_PROCESSES=4")
endif()

# Tor F2-F6 unit & integration tests (offline fake daemon + offscreen Qt widgets).
add_executable(dalinira-tor-fake-daemon
  browser/native/tests/tor_fake_daemon.cpp
)
target_link_libraries(dalinira-tor-fake-daemon PRIVATE dalinira-tor-core)

add_executable(dalinira-tor-core-test
  browser/native/tests/tor_core_test.cpp
)
target_link_libraries(dalinira-tor-core-test PRIVATE dalinira-tor-core)
add_dependencies(dalinira-tor-core-test dalinira-tor-fake-daemon)
add_test(NAME browser-tor-core
  COMMAND dalinira-tor-core-test $<TARGET_FILE:dalinira-tor-fake-daemon>)
set_tests_properties(browser-tor-core PROPERTIES TIMEOUT 60)

add_executable(dalinira-tor-f3-isolation-test
  browser/native/tests/tor_f3_isolation_test.cpp
)
target_link_libraries(dalinira-tor-f3-isolation-test PRIVATE dalinira-tor-core)
add_dependencies(dalinira-tor-f3-isolation-test dalinira-tor-fake-daemon)
add_test(NAME browser-tor-f3-isolation
  COMMAND dalinira-tor-f3-isolation-test $<TARGET_FILE:dalinira-tor-fake-daemon>)
set_tests_properties(browser-tor-f3-isolation PROPERTIES TIMEOUT 90)

add_executable(dalinira-tor-f4-anonymity-test
  browser/native/tests/tor_f4_anonymity_test.cpp
)
target_link_libraries(dalinira-tor-f4-anonymity-test PRIVATE dalinira-tor-core)
add_dependencies(dalinira-tor-f4-anonymity-test dalinira-tor-fake-daemon)
add_test(NAME browser-tor-f4-anonymity
  COMMAND dalinira-tor-f4-anonymity-test $<TARGET_FILE:dalinira-tor-fake-daemon>)
set_tests_properties(browser-tor-f4-anonymity PROPERTIES TIMEOUT 90)

add_executable(dalinira-tor-f5-isolation-test
  browser/native/tests/tor_f5_circuit_isolation_test.cpp
)
target_link_libraries(dalinira-tor-f5-isolation-test PRIVATE dalinira-tor-core)
add_dependencies(dalinira-tor-f5-isolation-test dalinira-tor-fake-daemon)
add_test(NAME browser-tor-f5-isolation
  COMMAND dalinira-tor-f5-isolation-test $<TARGET_FILE:dalinira-tor-fake-daemon>)
set_tests_properties(browser-tor-f5-isolation PROPERTIES TIMEOUT 90)

add_executable(dalinira-tor-f6-integration-test
  browser/native/tests/tor_f6_integration_test.cpp
  browser/native/desktop_tabs/tab_appearance.cpp
  browser/native/desktop_tabs/tab_layout_model.cpp
  browser/native/desktop_tabs/tab_strip_animator.cpp
  browser/native/desktop_tabs/tab_strip_widget.cpp
  browser/native/desktop_tabs/tab_group_model.cpp
  browser/native/desktop_tabs/tab_drag_session.cpp
  browser/native/desktop_tabs/tab_window_registry.cpp
  browser/native/desktop_tabs/detached_tab_window_controller.cpp
  browser/native/desktop_tabs/tab_drag_controller.cpp
  browser/native/desktop_tabs/platform/tab_drag_platform.cpp
)
target_link_libraries(dalinira-tor-f6-integration-test PRIVATE dalinira-tor-ui Qt6::Widgets Qt6::Gui)
add_dependencies(dalinira-tor-f6-integration-test dalinira-tor-fake-daemon)
add_test(NAME browser-tor-f6-integration
  COMMAND dalinira-tor-f6-integration-test $<TARGET_FILE:dalinira-tor-fake-daemon>)
set_tests_properties(browser-tor-f6-integration PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)
if(DALINIRA_TOR_RUNTIME_PACKAGE)
  # The bundled release C Tor itself, offline (DisableNetwork 1, own network
  # namespace): SAFECOOKIE, active seccomp Sandbox 1, private sockets,
  # tamper and missing-library refusal, process cleanup.
  add_test(NAME browser-tor-official-offline
    COMMAND dalinira-tor-f6-integration-test --official-offline ${CMAKE_CURRENT_BINARY_DIR})
  set_tests_properties(browser-tor-official-offline PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 120 LABELS "tor;security")
  # r9a: user namespaces refused by the kernel (seccomp, as in containers) -> Tor mode refuses.
  add_test(NAME browser-tor-isolation-unavailable
    COMMAND dalinira-tor-f6-integration-test --isolation-blocked ${CMAKE_CURRENT_BINARY_DIR})
  set_tests_properties(browser-tor-isolation-unavailable PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60 LABELS "tor;security")
endif()

# The Tor control popup opens without a Wayland grab and closes on its own (headless).
add_executable(dalinira-tor-control-popup-window-test
  browser/native/tests/tor_control_popup_window_test.cpp
)
target_link_libraries(dalinira-tor-control-popup-window-test PRIVATE dalinira-tor-ui Qt6::Widgets Qt6::Gui)
target_compile_options(dalinira-tor-control-popup-window-test PRIVATE -UNDEBUG)  # asserts are the test
add_test(NAME browser-tor-control-popup-window
  COMMAND dalinira-tor-control-popup-window-test)
set_tests_properties(browser-tor-control-popup-window PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)

# Tor Gecko tab T1: jailed headless GeckoSession (real bwrap + kernel netns,
# offline fake Gecko host and offline fake Tor daemon; zero real Tor traffic).
add_executable(dalinira-tor-jailed-gecko-session-test
  browser/native/tests/tor_jailed_gecko_session_test.cpp
)
set_property(TARGET dalinira-tor-jailed-gecko-session-test PROPERTY LINK_LIBRARIES "")
target_link_libraries(dalinira-tor-jailed-gecko-session-test PRIVATE dalinira-tor-gecko)
target_compile_definitions(dalinira-tor-jailed-gecko-session-test PRIVATE
  DALINIRA_GECKO_HOST_APP_DIR="${DALINIRA_GECKO_HOST_APP_DIR}"
  DALINIRA_GECKO_FAKE_HOST="$<TARGET_FILE:dalinira-gecko-fake-host>"
)
target_compile_options(dalinira-tor-jailed-gecko-session-test PRIVATE -Wall -Wextra)
add_dependencies(dalinira-tor-jailed-gecko-session-test
  dalinira-gecko-fake-host
  dalinira-tor-fake-daemon
)
add_test(NAME browser-tor-jailed-gecko-session
  COMMAND dalinira-tor-jailed-gecko-session-test $<TARGET_FILE:dalinira-tor-fake-daemon>)
set_tests_properties(browser-tor-jailed-gecko-session PROPERTIES
  ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS "gecko;tor;security" TIMEOUT 90)

# Only when the native Wayland transport is actually built (AUTO without its
# dependencies builds X11 only, and these tests link dalinira-native-wayland).
if(DALINIRA_NATIVE_WAYLAND_ENABLED)
  add_executable(dalinira-wayland-disconnect-lifecycle-test
    browser/native/tests/wayland_disconnect_lifecycle_test.cpp
  )
  if(NOT DALINIRA_NATIVE_WAYLAND_GPU)
    pkg_check_modules(DNG_TEST_EGL IMPORTED_TARGET egl glesv2)
    if(DNG_TEST_EGL_FOUND)
      target_sources(dalinira-wayland-disconnect-lifecycle-test PRIVATE
        browser/native/engine/gecko/wayland/gecko_wayland_gl_presenter.cpp
      )
      target_compile_definitions(dalinira-wayland-disconnect-lifecycle-test PRIVATE DALINIRA_NATIVE_WAYLAND_GPU=1)
      target_link_libraries(dalinira-wayland-disconnect-lifecycle-test PRIVATE PkgConfig::DNG_TEST_EGL)
    endif()
  endif()
  target_link_libraries(dalinira-wayland-disconnect-lifecycle-test PRIVATE
    dalinira-native-wayland
    dalinira-tor-core
    Qt6::Widgets
    Qt6::Gui
  )
  add_dependencies(dalinira-wayland-disconnect-lifecycle-test dalinira-tor-fake-daemon)
  add_test(NAME browser-wayland-disconnect-lifecycle
    COMMAND dalinira-wayland-disconnect-lifecycle-test $<TARGET_FILE:dalinira-tor-fake-daemon>)
  set_tests_properties(browser-wayland-disconnect-lifecycle PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)

  # Tor Gecko tab T2: independent Tor nested Wayland compositor, JailedHost
  # admission policy, SHM Frame Seal v1 certification, clipboard/GPU isolation.
  pkg_check_modules(DNG_TOR_WL_TEST_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
  pkg_get_variable(DNG_TOR_WL_TEST_PROTOCOLS wayland-protocols pkgdatadir)
  find_program(DNG_TOR_WL_TEST_SCANNER wayland-scanner REQUIRED)
  set(DNG_TOR_WL_TEST_GEN "${CMAKE_BINARY_DIR}/tor-wl-test-protocols")
  file(MAKE_DIRECTORY "${DNG_TOR_WL_TEST_GEN}")
  add_custom_command(
    OUTPUT "${DNG_TOR_WL_TEST_GEN}/xdg-shell-client-protocol.h"
           "${DNG_TOR_WL_TEST_GEN}/xdg-shell-client-protocol.c"
    COMMAND "${DNG_TOR_WL_TEST_SCANNER}" client-header
            "${DNG_TOR_WL_TEST_PROTOCOLS}/stable/xdg-shell/xdg-shell.xml"
            "${DNG_TOR_WL_TEST_GEN}/xdg-shell-client-protocol.h"
    COMMAND "${DNG_TOR_WL_TEST_SCANNER}" private-code
            "${DNG_TOR_WL_TEST_PROTOCOLS}/stable/xdg-shell/xdg-shell.xml"
            "${DNG_TOR_WL_TEST_GEN}/xdg-shell-client-protocol.c"
    DEPENDS "${DNG_TOR_WL_TEST_PROTOCOLS}/stable/xdg-shell/xdg-shell.xml" VERBATIM)
  add_custom_command(
    OUTPUT "${DNG_TOR_WL_TEST_GEN}/dng-frame-seal-v1-client-protocol.h"
           "${DNG_TOR_WL_TEST_GEN}/dng-frame-seal-v1-client-protocol.c"
    COMMAND "${DNG_TOR_WL_TEST_SCANNER}" client-header
            "${CMAKE_CURRENT_SOURCE_DIR}/browser/native/engine/gecko/wayland/protocols/dng-frame-seal-v1.xml"
            "${DNG_TOR_WL_TEST_GEN}/dng-frame-seal-v1-client-protocol.h"
    COMMAND "${DNG_TOR_WL_TEST_SCANNER}" private-code
            "${CMAKE_CURRENT_SOURCE_DIR}/browser/native/engine/gecko/wayland/protocols/dng-frame-seal-v1.xml"
            "${DNG_TOR_WL_TEST_GEN}/dng-frame-seal-v1-client-protocol.c"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/browser/native/engine/gecko/wayland/protocols/dng-frame-seal-v1.xml" VERBATIM)
  add_executable(dalinira-tor-wayland-compositor-test
    browser/native/tests/tor_wayland_compositor_test.cpp
    "${DNG_TOR_WL_TEST_GEN}/xdg-shell-client-protocol.c"
    "${DNG_TOR_WL_TEST_GEN}/dng-frame-seal-v1-client-protocol.c"
  )
  set_property(TARGET dalinira-tor-wayland-compositor-test PROPERTY LINK_LIBRARIES "")
  target_include_directories(dalinira-tor-wayland-compositor-test PRIVATE "${DNG_TOR_WL_TEST_GEN}")
  target_link_libraries(dalinira-tor-wayland-compositor-test PRIVATE
    dalinira-native-wayland
    dalinira-tor-gecko
    Qt6::Widgets
    Qt6::Gui
    PkgConfig::DNG_TOR_WL_TEST_CLIENT
  )
  target_compile_definitions(dalinira-tor-wayland-compositor-test PRIVATE
    DALINIRA_GECKO_HOST_APP_DIR="${DALINIRA_GECKO_HOST_APP_DIR}"
  )
  target_compile_options(dalinira-tor-wayland-compositor-test PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra>)
  add_test(NAME browser-tor-wayland-compositor
    COMMAND dalinira-tor-wayland-compositor-test)
  set_tests_properties(browser-tor-wayland-compositor PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen" LABELS "gecko;tor;wayland;security" TIMEOUT 90)
endif()

# Test isolation: no test sees the user's own data. Every registered test runs
# with a private HOME and XDG_{CONFIG,DATA,CACHE,STATE}_HOME under
# <build>/test-isolation/<test>/, recreated by the setup fixture on every run
# and removed afterwards. The cleanup fixture also checks that the user's real
# DaliNira data did not change; a canary and a coverage test keep it that way.
# This must stay the last block: it applies to every test added above.
set(DALINIRA_TEST_ISOLATION_ROOT "${CMAKE_BINARY_DIR}/test-isolation" CACHE PATH
  "Private HOME directories used by DaliNira test isolation fixtures")
set(DALINIRA_TEST_ISOLATION ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_isolation.py)
add_test(NAME test-isolation-setup
  COMMAND ${DALINIRA_TEST_ISOLATION} setup ${DALINIRA_TEST_ISOLATION_ROOT} ${CMAKE_BINARY_DIR}/test-isolation-tests.txt)
add_test(NAME test-isolation-verify COMMAND ${DALINIRA_TEST_ISOLATION} verify ${DALINIRA_TEST_ISOLATION_ROOT})
add_test(NAME test-isolation-canary COMMAND ${DALINIRA_TEST_ISOLATION} check-env)
add_test(NAME test-isolation-coverage COMMAND ${DALINIRA_TEST_ISOLATION} coverage ${CMAKE_BINARY_DIR})
add_test(NAME test-isolation-selftest COMMAND ${DALINIRA_TEST_ISOLATION} selftest)
set_tests_properties(test-isolation-setup PROPERTIES FIXTURES_SETUP dalinira-isolated-home TIMEOUT 120)
set_tests_properties(test-isolation-verify PROPERTIES FIXTURES_CLEANUP dalinira-isolated-home TIMEOUT 120
  SKIP_RETURN_CODE 77)
set_tests_properties(test-isolation-canary test-isolation-coverage test-isolation-selftest PROPERTIES TIMEOUT 60)
# Test executables run under Landlock (scripts/isolated-test-run.py): beneath
# the user's home only this repository and the Gecko development runtime are
# reachable. GUI tests get the same through scripts/gui-test-gate.sh; tests
# that build their own namespace sandbox contain themselves.
if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.29")
  get_property(DALINIRA_ALL_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(target IN LISTS DALINIRA_ALL_TARGETS)
    get_target_property(type ${target} TYPE)
    if(type STREQUAL "EXECUTABLE")
      set_property(TARGET ${target} PROPERTY TEST_LAUNCHER
        ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/scripts/isolated-test-run.py)
    endif()
  endforeach()
endif()
get_property(DALINIRA_ALL_TESTS DIRECTORY PROPERTY TESTS)
string(REPLACE ";" "\n" DALINIRA_ALL_TESTS_LINES "${DALINIRA_ALL_TESTS}")
file(WRITE ${CMAKE_BINARY_DIR}/test-isolation-tests.txt "${DALINIRA_ALL_TESTS_LINES}\n")
foreach(test IN LISTS DALINIRA_ALL_TESTS)
  set(private ${DALINIRA_TEST_ISOLATION_ROOT}/${test})
  set_property(TEST ${test} APPEND PROPERTY ENVIRONMENT_MODIFICATION
    "HOME=set:${private}/home" "XDG_CONFIG_HOME=set:${private}/config" "XDG_DATA_HOME=set:${private}/data"
    "XDG_CACHE_HOME=set:${private}/cache" "XDG_STATE_HOME=set:${private}/state"
    "DALINIRA_TEST_ISOLATION_ROOT=set:${private}"
    # One plugin registry for all tests (plugin paths only): a fresh cache
    # would rescan GStreamer's plugins, probing every GPU, for each test.
    "GST_REGISTRY_1_0=set:${CMAKE_BINARY_DIR}/test-shared-cache/gstreamer-registry.bin")
  if(NOT test STREQUAL "test-isolation-setup" AND NOT test STREQUAL "test-isolation-verify")
    set_property(TEST ${test} APPEND PROPERTY FIXTURES_REQUIRED dalinira-isolated-home)
  endif()

endforeach()
# Without the Gecko host's test hooks (the default, as for a release) its
# test commands are not packaged: the tests that drive a real Gecko host
# through them cannot run and are disabled (reported "Not Run (Disabled)").
if(NOT DALINIRA_GECKO_TEST_HOOKS)
  set(DALINIRA_GECKO_HOST_FREE_TESTS browser-gecko-adapter browser-gecko-software-display-environment browser-gecko-translation-negotiation
    browser-gecko-startup-visibility-unit browser-gecko-site-cookie-default-unit
    browser-gecko-focus-handoff browser-gecko-startup-cancellation-sealed browser-gecko-startup-x11-fixture-sealed
    browser-gecko-navigation-confirmation-unit browser-gecko-audio-boundary-unit browser-gecko-host-package-no-test-hooks
    browser-gecko-password-policy-unit browser-gecko-password-boundary-unit browser-gecko-login-capture-unit
    browser-gecko-release-gate-unit browser-gecko-letterbox-unit browser-gecko-privacy-data-unit browser-gecko-webapp-unit
    browser-gecko-runtime-extraction-unit
    browser-gecko-window browser-gecko-web-app-management browser-gecko-web-app-prompt browser-gecko-web-app-identity-protocol
    browser-gecko-web-app-navigation browser-gecko-web-app-navigation-protocol
    browser-gecko-settings-offscreen-check browser-gecko-developer-picker-harness-selftest
    browser-tor-jailed-gecko-session browser-tor-wayland-compositor)
  set(DALINIRA_GECKO_DISABLED_TESTS 0)
  foreach(test IN LISTS DALINIRA_ALL_TESTS)
    if(test MATCHES "gecko|bookmark-bar" AND
       NOT test IN_LIST DALINIRA_GECKO_HOST_FREE_TESTS)
      set_tests_properties(${test} PROPERTIES DISABLED TRUE)
      math(EXPR DALINIRA_GECKO_DISABLED_TESTS "${DALINIRA_GECKO_DISABLED_TESTS} + 1")
    endif()
  endforeach()
  message(STATUS "Gecko test hooks off: ${DALINIRA_GECKO_DISABLED_TESTS} real-host Gecko tests disabled "
                 "(configure with -DDALINIRA_GECKO_TEST_HOOKS=ON to run them)")
endif()
endif()  # DALINIRA_BUILD_TESTS

# DaliNira's proxy decision (core/proxy_policy.cpp) for every target that
# builds one of its network clients (found here, after all targets exist, so a
# new test target that compiles a client cannot miss it). LINK_LIBRARIES is
# appended directly: targets use both target_link_libraries signatures.
set(DALINIRA_PROXY_POLICY_CLIENTS
  browser/native/browser_window.cpp
  browser/native/core/search_suggestion_service.cpp
  browser/native/core/browser_profile_service.cpp
  browser/native/downloads/local_media_player_page.cpp
  browser/native/downloads/yt_dlp_update_manager.cpp
  browser/native/downloads/media_download_page.cpp
  browser/native/downloads/media_download_service.cpp
  browser/native/downloads/general_download_manager.cpp
  browser/native/pulse/song_recognition_service.cpp
  browser/native/pulse/song_finder_page.cpp
  browser/native/pulse/pulse_toolbar_button.cpp
  browser/native/newtab/new_tab_scheme.cpp
  browser/native/translate/translate_service.cpp)
get_property(DALINIRA_ALL_BUILD_TARGETS DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(target IN LISTS DALINIRA_ALL_BUILD_TARGETS)
  get_target_property(target_type ${target} TYPE)
  if(NOT target_type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY)$")
    continue()
  endif()
  get_target_property(target_sources ${target} SOURCES)
  if(NOT target_sources OR "browser/native/core/proxy_policy.cpp" IN_LIST target_sources)
    continue()
  endif()
  set(uses_policy OFF)
  foreach(client IN LISTS DALINIRA_PROXY_POLICY_CLIENTS)
    if(client IN_LIST target_sources OR "${CMAKE_CURRENT_SOURCE_DIR}/${client}" IN_LIST target_sources)
      set(uses_policy ON)
      break()
    endif()
  endforeach()
  if(uses_policy)
    target_sources(${target} PRIVATE browser/native/core/proxy_policy.cpp
      browser/native/core/gio_proxy_resolver.cpp)
    set_property(TARGET ${target} APPEND PROPERTY LINK_LIBRARIES Qt6::Network)
    if(NOT target STREQUAL "dalinira-pac-sandbox")
      add_dependencies(${target} dalinira-pac-sandbox)
    endif()
    if(DALINIRA_GIO_FOUND)
      set_property(TARGET ${target} APPEND PROPERTY LINK_LIBRARIES PkgConfig::DALINIRA_GIO)
      if(target_type STREQUAL "OBJECT_LIBRARY")
        set_property(TARGET ${target} APPEND PROPERTY INTERFACE_LINK_LIBRARIES PkgConfig::DALINIRA_GIO)
        set_property(TARGET ${target} APPEND PROPERTY INTERFACE_COMPILE_DEFINITIONS DALINIRA_HAS_GIO=1)
      endif()
      set_property(TARGET ${target} APPEND PROPERTY COMPILE_DEFINITIONS DALINIRA_HAS_GIO=1)
    endif()
  endif()
endforeach()
