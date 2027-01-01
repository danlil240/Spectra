cmake_minimum_required(VERSION 3.21)

# Read version from single source-of-truth
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/version.txt _ver_raw)
string(STRIP "${_ver_raw}" SPECTRA_VERSION)
set(SPECTRA_VERSION_STRING "${SPECTRA_VERSION}")

# C is needed too: ROS2 Lyrical packages export c_std_* compile features.
project(spectra VERSION ${SPECTRA_VERSION} LANGUAGES C CXX)

# PROJECT_IS_TOP_LEVEL is false when Spectra is consumed via add_subdirectory()
# or FetchContent.  Developer-only conveniences (tests, examples, ROS2/PX4
# adapters, compile_commands.json, icon generation) default off in that case.
set(SPECTRA_IS_TOP_LEVEL ${PROJECT_IS_TOP_LEVEL})

# If a previous configure auto-sourced a ROS2 workspace, restore its
# environment variables so CMake re-runs triggered by the build still work.
include(${CMAKE_CURRENT_BINARY_DIR}/src/adapters/ros2/spectra_ros_env.cmake OPTIONAL)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(SPECTRA_IS_TOP_LEVEL AND NOT DEFINED CMAKE_EXPORT_COMPILE_COMMANDS)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

# Opt-in: symlink compile_commands.json into the source tree for clangd/ccls.
# Off by default so a configure never writes into the source directory.
option(SPECTRA_LINK_COMPILE_COMMANDS
    "Symlink build/compile_commands.json into the source tree (top-level builds only)" OFF)
if(SPECTRA_IS_TOP_LEVEL AND SPECTRA_LINK_COMPILE_COMMANDS
   AND EXISTS "${CMAKE_CURRENT_BINARY_DIR}/compile_commands.json")
    file(CREATE_LINK
        "${CMAKE_CURRENT_BINARY_DIR}/compile_commands.json"
        "${CMAKE_CURRENT_SOURCE_DIR}/compile_commands.json"
        SYMBOLIC)
endif()

# Python is only needed for optional code generators (hicolor icons, Emscripten
# Vulkan stubs); it is not a hard build requirement.
find_package(Python3 COMPONENTS Interpreter QUIET)

# Hicolor icon theme PNGs (Linux desktop integration).  Generated from
# icons/spectra_icon.png with Pillow when available; otherwise the 1024px
# source icon is installed as-is (see the install section).
set(SPECTRA_GENERATE_ICONS "AUTO" CACHE STRING
    "Generate resized hicolor icons with Python+Pillow: AUTO | ON | OFF")
set_property(CACHE SPECTRA_GENERATE_ICONS PROPERTY STRINGS AUTO ON OFF)
set(_spectra_have_pillow FALSE)
if(NOT SPECTRA_GENERATE_ICONS STREQUAL "OFF" AND Python3_Interpreter_FOUND)
    execute_process(
        COMMAND ${Python3_EXECUTABLE} -c "import PIL"
        RESULT_VARIABLE _spectra_pil_result
        OUTPUT_QUIET ERROR_QUIET
    )
    if(_spectra_pil_result EQUAL 0)
        set(_spectra_have_pillow TRUE)
    endif()
endif()
if(SPECTRA_GENERATE_ICONS STREQUAL "ON" AND NOT _spectra_have_pillow)
    message(FATAL_ERROR "SPECTRA_GENERATE_ICONS=ON but Python3 with Pillow was not found")
endif()
set(SPECTRA_HICOLOR_ICON_SIZES 16 32 48 64 128 256 512)
set(SPECTRA_HICOLOR_ICON_OUTPUT_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated/icons/hicolor)
if(_spectra_have_pillow AND SPECTRA_IS_TOP_LEVEL)
    set(SPECTRA_HICOLOR_ICONS_GENERATED TRUE)
    add_custom_command(
        OUTPUT ${SPECTRA_HICOLOR_ICON_OUTPUT_DIR}/16x16/apps/spectra.png
        COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_hicolor_icons.py
            --input ${CMAKE_CURRENT_SOURCE_DIR}/icons/spectra_icon.png
            --output-dir ${SPECTRA_HICOLOR_ICON_OUTPUT_DIR}
            --name spectra.png
            --sizes ${SPECTRA_HICOLOR_ICON_SIZES}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/icons/spectra_icon.png
        COMMENT "Generating hicolor icon theme PNGs"
        VERBATIM
    )
    add_custom_target(spectra_hicolor_icons ALL
        DEPENDS ${SPECTRA_HICOLOR_ICON_OUTPUT_DIR}/16x16/apps/spectra.png)
else()
    set(SPECTRA_HICOLOR_ICONS_GENERATED FALSE)
    if(SPECTRA_IS_TOP_LEVEL AND NOT SPECTRA_GENERATE_ICONS STREQUAL "OFF")
        message(STATUS "Pillow not found: installing the source icon instead of resized hicolor icons")
    endif()
endif()

include(GNUInstallDirs)

# Build id of this build, for native plugins (generated/spectra/build_id.hpp).
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/SpectraBuildId.cmake)
set(SPECTRA_SOURCE_DIR_FOR_EXPORTS ${CMAKE_CURRENT_SOURCE_DIR})

# Generate version header.  generated/spectra/version.hpp is used by internal
# targets; generated/public/ holds only public generated headers and is part of
# spectra-core's build-tree include path (find_package from the build dir).
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.hpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/spectra/version.hpp
    @ONLY
)
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.hpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/public/spectra/version.hpp
    @ONLY
)

# Embed font data into C arrays (eliminates runtime file dependency)
include(cmake/EmbedAssets.cmake)
include(cmake/SpectraWindowsUtf8.cmake)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/generated/inter_font_embedded.hpp)
    message("Font file Inter-Regular.ttf already embedded, skipping font embedding")
else()
    embed_binary_file(
        INPUT  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/Inter-Regular.ttf
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/inter_font_embedded.hpp
        VARIABLE InterFont_ttf
    )
endif()
if(NOT EXISTS ${CMAKE_CURRENT_BINARY_DIR}/generated/inter_bold_font_embedded.hpp)
    embed_binary_file(
        INPUT  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/Inter-Bold.ttf
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/inter_bold_font_embedded.hpp
        VARIABLE InterBoldFont_ttf
    )
endif()

# Embed Spectra logo icon into C array for the start page and the window icon.
# They show it at 256 pixels at most: spectra_icon_256.png is spectra_icon.png in
# that size (made with cmake/generate_hicolor_icons.py).
embed_binary_file(
    INPUT  ${CMAKE_CURRENT_SOURCE_DIR}/icons/spectra_icon_256.png
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/spectra_icon_embedded.hpp
    VARIABLE SpectraIcon_png
)


# Built-in plot presets of PX4 logs (src/adapters/px4/logs/presets/*.json).  Editing
# one re-runs the configure step, which embeds it again.
foreach(_preset flight_overview attitude_tracking rate_tracking position_tracking
                vibration power gps_ekf_health failsafe_arming)
    set(_preset_json ${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/px4/logs/presets/${_preset}.json)
    string(REPLACE "_" ";" _words ${_preset})
    set(_var "Px4Preset")
    foreach(_w ${_words})
        string(SUBSTRING ${_w} 0 1 _first)
        string(SUBSTRING ${_w} 1 -1 _rest)
        string(TOUPPER ${_first} _first)
        string(APPEND _var "${_first}${_rest}")
    endforeach()
    embed_binary_file(
        INPUT    ${_preset_json}
        OUTPUT   ${CMAKE_CURRENT_BINARY_DIR}/generated/px4_preset_${_preset}.hpp
        VARIABLE ${_var}
    )
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_preset_json})
endforeach()

# The viewer of interactive HTML exports.  Browsers run it only when it has the
# hash that the page names, which they take of the text with Unix line ends.
set(_viewer_hashes "")
foreach(_part js css)
    set(_viewer ${CMAKE_CURRENT_BINARY_DIR}/generated/html_viewer.${_part})
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/src/io/html_viewer.${_part} ${_viewer}
                   @ONLY NEWLINE_STYLE UNIX)
    embed_binary_file(
        INPUT    ${_viewer}
        OUTPUT   ${CMAKE_CURRENT_BINARY_DIR}/generated/html_viewer_${_part}.hpp
        VARIABLE HtmlViewer_${_part}
    )
    file(SHA256 ${_viewer} _hash)
    string(APPEND _viewer_hashes
           "#include \"html_viewer_${_part}.hpp\"\n"
           "inline constexpr char HtmlViewer_${_part}_sha256[] = \"${_hash}\";\n")
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/html_viewer_embedded.hpp
     CONTENT "#pragma once\n\n${_viewer_hashes}" @ONLY)

# Static by default.  Declared here because ROS2 Lyrical's ament_cmake_ros_core
# otherwise defaults it to ON, and spectra-core does not link as a shared library.
if(SPECTRA_IS_TOP_LEVEL)
    option(BUILD_SHARED_LIBS "Build Spectra libraries as shared" OFF)
endif()

# Feature flags
option(SPECTRA_USE_GLFW    "Enable GLFW windowing adapter"       ON)
option(SPECTRA_USE_SDL3    "Enable SDL3 windowing adapter"        OFF)
option(SPECTRA_USE_IMGUI   "Enable Dear ImGui menu bar/settings" ON)
if(NOT EMSCRIPTEN AND NOT (SPECTRA_USE_IMGUI AND (SPECTRA_USE_GLFW OR SPECTRA_USE_SDL3)))
    message(FATAL_ERROR "Spectra needs SPECTRA_USE_IMGUI=ON and a windowing backend "
                        "(SPECTRA_USE_GLFW=ON or SPECTRA_USE_SDL3=ON); it does not compile without "
                        "them. To run without a window, set SPECTRA_HEADLESS=1. For the data model "
                        "alone, build only the target spectra-core.")
endif()
option(SPECTRA_USE_QT      "Enable Qt adapter scaffolding"        OFF)
option(SPECTRA_USE_FFMPEG  "Enable video export via ffmpeg pipe"  ON)
option(SPECTRA_USE_EIGEN   "Enable Eigen vector adapters"         ON)
option(SPECTRA_USE_MCAP    "Open MCAP logs in the log browser (fetches foxglove/mcap)" ON)
# Developer/integration features default to ON only for top-level builds so
# that add_subdirectory()/FetchContent consumers get just the library.
# Off unless asked for: a sourced ROS (or /opt/ros) must not change a normal build.
option(SPECTRA_USE_ROS2    "Build the ROS 2 add-on (needs ROS 2 on this machine)"  OFF)
option(SPECTRA_ROS2_BAG    "Enable rosbag2 support (requires rosbag2 packages)"    ON)
# The main app's ROS 2 plugin (lib/spectra/plugins/libspectra_ros.so), loaded
# when ROS 2 is sourced.  Linux only: it resolves Spectra from the executable.
if(SPECTRA_USE_ROS2 AND UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
    set(_spectra_ros_plugin_default ON)
else()
    set(_spectra_ros_plugin_default OFF)
endif()
option(SPECTRA_BUILD_ROS_PLUGIN "Build the main app's ROS 2 plugin (needs SPECTRA_USE_ROS2, Linux)"
       ${_spectra_ros_plugin_default})
option(SPECTRA_USE_PX4     "Build the spectra-px4 flight-log viewer (needs the PX4 add-on library)" ${SPECTRA_IS_TOP_LEVEL})
# The PX4 add-on library (spectra_px4: ULog flight modes, events, params and
# presets; live MAVLink) as a plugin of the Spectra apps.  Core Spectra holds no
# PX4 code: with this and SPECTRA_USE_PX4 off, none is built.
if(EMSCRIPTEN)
    set(_spectra_px4_plugin_default OFF)   # no sockets for MAVLink
else()
    set(_spectra_px4_plugin_default ON)
endif()
option(SPECTRA_PX4_PLUGIN "Build the PX4 add-on as a plugin of the Spectra apps"
       ${_spectra_px4_plugin_default})
# It is a library the apps load (plugins/libspectra_px4, package spectra-px4).
# In Python wheels, which have no add-on package, it is linked into them.
if(NOT EMSCRIPTEN AND NOT SPECTRA_PYTHON_WHEEL)
    set(_spectra_px4_loadable_default ON)
else()
    set(_spectra_px4_loadable_default OFF)
endif()
option(SPECTRA_PX4_PLUGIN_LOADABLE
       "Build the PX4 plugin as a library the apps load instead of linking it in"
       ${_spectra_px4_loadable_default})
# Linux: spectra, spectra-backend and spectra-window share one private library
# (lib/spectra/libspectra_runtime.so) instead of each holding all of Spectra.
# The Python wheel has a shared runtime of its own (spectra_wheel).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT SPECTRA_PYTHON_WHEEL AND NOT BUILD_SHARED_LIBS)
    set(_spectra_shared_runtime_default ON)
else()
    set(_spectra_shared_runtime_default OFF)
endif()
option(SPECTRA_SHARED_RUNTIME
       "Put the code of the Spectra programs into one library they share (Linux)"
       ${_spectra_shared_runtime_default})
if(SPECTRA_SHARED_RUNTIME AND (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"
                               OR SPECTRA_PYTHON_WHEEL OR BUILD_SHARED_LIBS))
    message(FATAL_ERROR "SPECTRA_SHARED_RUNTIME=ON is for Linux builds with static Spectra "
                        "libraries that are not Python wheels")
endif()
option(SPECTRA_USE_WEBGPU  "Enable WebGPU/wasm rendering backend (requires Dawn or wgpu-native)" OFF)
option(SPECTRA_BUILD_EXAMPLES "Build example programs"            ${SPECTRA_IS_TOP_LEVEL})
option(SPECTRA_BUILD_QT_EXAMPLE "Build the Qt6 embed example"     OFF)
option(SPECTRA_BUILD_TESTS    "Build unit tests and benchmarks"   ${SPECTRA_IS_TOP_LEVEL})
# The multiproc runtime spawns spectra-backend/spectra-window, so the apps are
# built by default even for subproject consumers.
option(SPECTRA_BUILD_APPS     "Build spectra, spectra-backend and spectra-window executables" ON)
# wasm builds produce a web page, not an installable package (the browser GLFW
# shim is an interface target that cannot be exported).
if(EMSCRIPTEN)
    set(_spectra_install_default OFF)
else()
    set(_spectra_install_default ON)
endif()
option(SPECTRA_INSTALL        "Generate install rules and the spectra CMake package" ${_spectra_install_default})
option(SPECTRA_PYTHON_WHEEL  "Install the Python wheel runtime and programs" OFF)

if(SPECTRA_PYTHON_WHEEL AND WIN32)
    # python.exe does not ship msvcp140.dll, and a PC may not have it.
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# SPECTRA_USE_SYSTEM_<DEP> switches (system package vs. pinned FetchContent copy)
include(cmake/SpectraDependencyOptions.cmake)

# Linux wheel builds: keep code generation on portable x86_64 ISA.
if(SPECTRA_PYTHON_WHEEL
   AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_compile_options(-march=x86-64 -mtune=generic)
    message(STATUS "SPECTRA_PYTHON_WHEEL: forcing portable x86_64 ISA (-march=x86-64 -mtune=generic)")
endif()

# GCC 15 turns {c - h, c + h} into a wrong fused multiply-add where the CPU it
# builds for has one (-march=x86-64-v3, the default of Ubuntu's amd64v3 GCC).
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 15
   AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:-ffp-contract=off>")
endif()

# MSVC reads sources in the system code page unless told otherwise, which
# mangles UTF-8 literals in the UI ("Zoom 0.59\u00d7" rendered a box).
if(MSVC)
    add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>")
endif()

# Runtime mode: inproc (single-process, all windows in one process)
#               multiproc (future: each window in its own process via IPC)
set(SPECTRA_RUNTIME_MODE "multiproc" CACHE STRING "Runtime mode: inproc | multiproc")
set_property(CACHE SPECTRA_RUNTIME_MODE PROPERTY STRINGS "inproc" "multiproc")

# Vulkan present mode:
#   FIFO      — VSync, stable frame pacing, guaranteed by spec (default)
#   MAILBOX   — Low-latency + tear-free if available, may over-queue on resize
#   IMMEDIATE — No VSync, tearing possible, shows max FPS
set(SPECTRA_PRESENT_MODE "FIFO" CACHE STRING "Vulkan present mode: FIFO | MAILBOX | IMMEDIATE")
set_property(CACHE SPECTRA_PRESENT_MODE PROPERTY STRINGS "FIFO" "MAILBOX" "IMMEDIATE")

# Skip network update checks when FetchContent source dirs already exist (all
# dependencies are pinned to tags, so there is nothing to update).  Only a
# default for top-level builds, never FORCEd, so users and parent projects
# keep control of FetchContent's behaviour.
if(SPECTRA_IS_TOP_LEVEL AND NOT DEFINED FETCHCONTENT_UPDATES_DISCONNECTED)
    set(FETCHCONTENT_UPDATES_DISCONNECTED ON CACHE BOOL
        "Do not re-check pinned FetchContent dependencies on every configure")
endif()

message(STATUS "SPECTRA_RUNTIME_MODE: ${SPECTRA_RUNTIME_MODE}")
message(STATUS "SPECTRA_PRESENT_MODE: ${SPECTRA_PRESENT_MODE}")

# Find Vulkan SDK
if(EMSCRIPTEN)
    # Browser builds render through WebGPU only.  App code still references the
    # Vulkan backend types, so compile against the Vulkan headers; the Vulkan
    # entry points resolve to generated stubs (see vulkan_stubs.cpp below).
    if(NOT SPECTRA_USE_WEBGPU)
        message(FATAL_ERROR "Emscripten builds require -DSPECTRA_USE_WEBGPU=ON")
    endif()
    include(FetchContent)
    FetchContent_Declare(
        vulkan_headers
        GIT_REPOSITORY https://github.com/KhronosGroup/Vulkan-Headers.git
        GIT_TAG        v1.3.275
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(vulkan_headers)
    add_library(Vulkan::Vulkan INTERFACE IMPORTED)
    target_link_libraries(Vulkan::Vulkan INTERFACE Vulkan::Headers)
    set(Vulkan_INCLUDE_DIR "${vulkan_headers_SOURCE_DIR}/include")
else()
    find_package(Vulkan REQUIRED)
endif()

# Shader compilation (GLSL -> SPIR-V)
include(cmake/CompileShaders.cmake)

# WGSL shader embedding — always generated when the wgsl source dir exists.
# This allows the WebGPU shader tests to run even when SPECTRA_USE_WEBGPU=OFF
# (e.g. in CI without Dawn), because the embedded sources are plain strings.
set(WGSL_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/gpu/shaders/wgsl)
set(WGSL_HEADER     ${CMAKE_CURRENT_BINARY_DIR}/generated/shader_wgsl.hpp)
if(EXISTS ${WGSL_SOURCE_DIR})
    file(GLOB _wgsl_inputs CONFIGURE_DEPENDS "${WGSL_SOURCE_DIR}/*.wgsl")
    if(_wgsl_inputs)
        add_custom_command(
            OUTPUT  ${WGSL_HEADER}
            COMMAND ${CMAKE_COMMAND}
                -DWGSL_SOURCE_DIR=${WGSL_SOURCE_DIR}
                -DOUTPUT_HEADER=${WGSL_HEADER}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedWGSLShaders.cmake
            DEPENDS ${_wgsl_inputs}
            COMMENT "Embedding WGSL shader sources into shader_wgsl.hpp"
            VERBATIM
        )
        add_custom_target(spectra_wgsl_shaders DEPENDS ${WGSL_HEADER})
    endif()
endif()

# FlatBuffers schema compilation (IPC protocol v2)
include(cmake/CompileFlatBuffers.cmake)

# Collect source files
file(GLOB_RECURSE SPECTRA_CORE_SOURCES   src/core/*.cpp)
file(GLOB_RECURSE SPECTRA_RENDER_SOURCES src/render/*.cpp)
file(GLOB_RECURSE SPECTRA_PLATFORM_SOURCES src/platform/*.cpp)
file(GLOB_RECURSE SPECTRA_ANIM_SOURCES   src/anim/*.cpp)
file(GLOB_RECURSE SPECTRA_IO_SOURCES     src/io/*.cpp)
file(GLOB_RECURSE SPECTRA_DATA_SOURCES  src/data/*.cpp)
file(GLOB_RECURSE SPECTRA_MATH_SOURCES  src/math/*.cpp)
file(GLOB_RECURSE SPECTRA_DRAW_SOURCES  src/draw/*.cpp)
file(GLOB_RECURSE SPECTRA_DOC_SOURCES   src/doc/*.cpp)
file(GLOB_RECURSE SPECTRA_IPC_SOURCES   src/ipc/*.cpp)
file(GLOB SPECTRA_DAEMON_SOURCES
    src/daemon/session_graph.cpp
    src/daemon/heartbeat_monitor.cpp
    src/daemon/process_manager.cpp
    src/daemon/figure_store.cpp
    src/daemon/window_feed.cpp
    src/daemon/topic_registry.cpp
    src/daemon/daemon_server.cpp
    src/daemon/python_message_handler.cpp
    src/daemon/topic_message_handler.cpp
    src/daemon/figure_export.cpp
    src/daemon/local_client.cpp
    src/agent/socket_watcher.cpp
    src/agent/window_ops.cpp
    src/agent/window_replica.cpp
    src/agent/window_undo.cpp
    src/daemon/bridges/field_path.cpp
    src/daemon/bridges/text_message.cpp
    src/daemon/bridges/topic_ingest.cpp
    src/daemon/bridges/udp_json_bridge.cpp
)

# UI sources (non-ImGui) — guarded so a missing optional file doesn't break the build.
# app.cpp is always present; others are included only if they exist on disk.
file(GLOB SPECTRA_UI_SOURCES src/ui/app/app.cpp src/ui/app/app_inproc.cpp src/ui/app/app_multiproc.cpp src/ui/app/app_step.cpp)
foreach(_ui_src
    src/app/inproc_topic_server.cpp
    src/ui/app/file_open_handlers.cpp
    src/ui/app/app_native_plugin_host.cpp
    src/ui/app/launch_files.cpp
    src/ui/app/stdin_spool.cpp
    src/ui/app/window_ui_context_builder.cpp
    src/ui/app/window_manager_bootstrap.cpp
    src/ui/app/window_ui_context_runtime.cpp
    src/ui/app/window_png_export.cpp
    src/ui/app/offscreen_png_queue.cpp
    src/ui/app/render_to_file.cpp
    src/ui/input/input.cpp
    src/ui/input/input_pan_zoom.cpp
    src/ui/input/input_select.cpp
    src/ui/input/input_measure.cpp
    src/ui/input/input_annotate.cpp
    src/ui/input/input_fit_y.cpp
    src/ui/input/view_history.cpp
    src/ui/layout/layout_manager.cpp
    src/ui/figures/tab_bar.cpp
    src/ui/animation/animation_controller.cpp
    src/ui/input/gesture_recognizer.cpp
    src/ui/figures/figure_manager.cpp
    src/ui/figures/spectrum_figure.cpp
    src/ui/viewmodel/figure_view_model.cpp
    src/ui/viewmodel/axes_view_model.cpp
    src/ui/viewmodel/series_view_model.cpp
    src/ui/animation/timeline_editor.cpp
    src/ui/animation/recording_export.cpp
    src/ui/docking/split_view.cpp
    src/ui/docking/dock_system.cpp
    src/ui/docking/dock_arrange.cpp
    src/ui/panel/panel_detach_controller.cpp
    src/ui/shell/panel.cpp
    src/ui/shell/dock_slot.cpp
    src/ui/shell/panel_docking.cpp
    src/ui/shell/docking_text.cpp
    src/ui/shell/panel_registry.cpp
    src/ui/shell/menu_bar.cpp
    src/ui/shell/app_menu_skeleton.cpp
    src/ui/shell/nav_rail.cpp
    src/ui/shell/status_bar.cpp
    src/ui/shell/canvas_host.cpp
    src/ui/shell/app_shell.cpp
    src/ui/shell/spectra_app_shell.cpp
    src/ui/shell/shell_style.cpp
    src/ui/data/axis_link.cpp
    src/ui/data/axis_link_state.cpp
    src/ui/animation/mode_transition.cpp
    src/ui/animation/dimension_transition.cpp
    src/ui/window/window_manager.cpp
    src/ui/window/window_glfw_callbacks.cpp
    src/ui/window/window_panel_input.cpp
    src/ui/window/window_lifecycle.cpp
    src/ui/window/window_figure_ops.cpp
    src/ui/app/window_runtime.cpp
    src/ui/app/session_runtime.cpp
    src/ui/figures/figure_registry.cpp
    src/ui/data/array_table.cpp
    src/ui/data/csv_loader.cpp
    src/ui/data/csv_plot.cpp
    src/ui/data/csv_runs.cpp
    src/ui/data/csv_watch.cpp
    src/ui/data/csv_x_formula.cpp
    src/ui/data/csv_picker_model.cpp
    src/ui/data/mat_reader.cpp
    src/ui/data/npy_reader.cpp
    src/ui/data/table_file.cpp
    src/ui/data/xlsx_reader.cpp
    src/ui/data/data_table.cpp
    src/ui/data/series_statistics.cpp
    src/ui/data/time_align.cpp
    src/ui/data/time_axis.cpp
    src/ui/data/xy_plot.cpp
    src/ui/figures/subplot_ops.cpp
    src/ui/data/clipboard_export.cpp
    src/ui/data/html_table_export.cpp
    src/ui/accessibility/sonification.cpp
    src/ui/accessibility/accessible_summary.cpp
    src/ui/native_dialog_policy.cpp
    src/ui/dialogs/file_dialog.cpp
    src/ui/ui_interaction_log.cpp
    src/ui/workspace/figure_serializer.cpp
    src/ui/workspace/binding_resolver.cpp
    src/ui/workspace/csv_follow.cpp
    src/ui/commands/transform_steps.cpp
    src/ui/commands/filter_transform.cpp
    src/ui/commands/series_fit.cpp
    src/ui/commands/series_clipboard.cpp
    src/ui/commands/computed_series.cpp
    src/ui/commands/series_ops.cpp
    src/ui/commands/time_shift.cpp
    src/ui/commands/y_axis_ops.cpp
    src/ui/commands/plot_kind.cpp
    src/ui/commands/dimension_ops.cpp
    src/ui/overlay/data_editor.cpp
    src/ui/overlay/custom_transform_dialog.cpp
    src/ui/overlay/plot_overlay_dialog.cpp
    src/ui/plot/plot_annotations.cpp
    src/ui/overlay/overlay_registry.cpp
    src/ui/overlay/series_probe.cpp
    src/ui/overlay/axes3d_pick.cpp
    src/ui/overlay/nearest_search.cpp
    src/ui/overlay/measure_math.cpp
    src/ui/overlay/time_cursors.cpp
    src/ui/overlay/limit_monitor.cpp
    src/ui/overlay/formula_series.cpp
    src/ui/overlay/event_search.cpp
    src/ui/overlay/marked_events.cpp
    src/ui/overlay/offview_hint.cpp
    src/adapters/data_source_registry.cpp
    src/adapters/data_source_topics.cpp
    src/embed/embed_surface.cpp
    src/embed/spectra_embed_c.cpp
    src/ui/automation/automation_server.cpp
    src/ui/automation/automation_dispatch.cpp
    src/ui/automation/automation_security.cpp
    src/ui/automation/mcp_server.cpp
    src/ui/automation/handlers/handlers_command.cpp
    src/ui/automation/handlers/handlers_input.cpp
    src/ui/automation/handlers/handlers_figure.cpp
    src/ui/automation/handlers/handlers_capture.cpp
    src/ui/automation/handlers/handlers_window.cpp
    src/ui/automation/handlers/handlers_utility.cpp
    src/ui/automation/handlers/handlers_fuzz.cpp
)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_ui_src})
        list(APPEND SPECTRA_UI_SOURCES ${_ui_src})
    endif()
endforeach()

# Foxglove MCAP C++ library (header-only, MIT) for the MCAP LogReader in
# src/io/logs/.  Chunk compression (zstd, lz4: what `ros2 bag record` and the
# Foxglove tools write by default) is read when the system libraries are
# found (apt: libzstd-dev liblz4-dev); without one, that codec is compiled out
# and a file that uses it is reported with a hint to convert it.
if(SPECTRA_USE_MCAP)
    include(FetchContent)
    FetchContent_Declare(
        mcap
        GIT_REPOSITORY https://github.com/foxglove/mcap.git
        GIT_TAG        releases/cpp/v2.1.2  # a7eeff1383cc95a29dd9c5cac94104d277b5414e
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(mcap)
    set(SPECTRA_MCAP_INCLUDE_DIR ${mcap_SOURCE_DIR}/cpp/mcap/include)
    set(SPECTRA_MCAP_DEFINITIONS SPECTRA_HAS_MCAP MCAP_PUBLIC=)
    # Plain library paths (not imported targets), so the exported spectra-core
    # target does not name a target its consumers would have to find.
    set(SPECTRA_MCAP_LIBRARIES)
    set(SPECTRA_MCAP_SYSTEM_INCLUDE_DIRS)
    set(_spectra_mcap_codecs)
    find_path(SPECTRA_ZSTD_INCLUDE_DIR zstd.h)
    find_library(SPECTRA_ZSTD_LIBRARY NAMES zstd)
    if(SPECTRA_ZSTD_INCLUDE_DIR AND SPECTRA_ZSTD_LIBRARY)
        list(APPEND SPECTRA_MCAP_LIBRARIES ${SPECTRA_ZSTD_LIBRARY})
        list(APPEND SPECTRA_MCAP_SYSTEM_INCLUDE_DIRS ${SPECTRA_ZSTD_INCLUDE_DIR})
        list(APPEND SPECTRA_MCAP_DEFINITIONS SPECTRA_MCAP_HAS_ZSTD)
        list(APPEND _spectra_mcap_codecs zstd)
    else()
        list(APPEND SPECTRA_MCAP_DEFINITIONS MCAP_COMPRESSION_NO_ZSTD)
    endif()
    find_path(SPECTRA_LZ4_INCLUDE_DIR lz4frame.h)
    find_library(SPECTRA_LZ4_LIBRARY NAMES lz4)
    if(SPECTRA_LZ4_INCLUDE_DIR AND SPECTRA_LZ4_LIBRARY)
        list(APPEND SPECTRA_MCAP_LIBRARIES ${SPECTRA_LZ4_LIBRARY})
        list(APPEND SPECTRA_MCAP_SYSTEM_INCLUDE_DIRS ${SPECTRA_LZ4_INCLUDE_DIR})
        list(APPEND SPECTRA_MCAP_DEFINITIONS SPECTRA_MCAP_HAS_LZ4)
        list(APPEND _spectra_mcap_codecs lz4)
    else()
        list(APPEND SPECTRA_MCAP_DEFINITIONS MCAP_COMPRESSION_NO_LZ4)
    endif()
    list(REMOVE_DUPLICATES SPECTRA_MCAP_SYSTEM_INCLUDE_DIRS)
    if(_spectra_mcap_codecs)
        string(REPLACE ";" ", " _spectra_mcap_codecs_text "${_spectra_mcap_codecs}")
        message(STATUS "MCAP log reader: ON (foxglove/mcap v2.1.2, chunk compression: ${_spectra_mcap_codecs_text})")
    else()
        message(STATUS "MCAP log reader: ON (foxglove/mcap v2.1.2, uncompressed chunks only; "
                       "install libzstd-dev and liblz4-dev to read compressed files)")
    endif()
endif()

# ─── spectra-core: headless data model library (no Vulkan, no GLFW, no ImGui) ─
# This is a real static/shared library containing the core data model, math,
# data processing, I/O export, animation, and knob manager.  It has zero GPU
# dependencies, making it suitable for headless Python consumers, CI pipelines,
# and embedding scenarios that don't need rendering.

add_library(spectra-core
    ${SPECTRA_CORE_SOURCES}
    ${SPECTRA_ANIM_SOURCES}
    ${SPECTRA_IO_SOURCES}
    ${SPECTRA_DATA_SOURCES}
    ${SPECTRA_MATH_SOURCES}
    ${SPECTRA_DRAW_SOURCES}
    ${SPECTRA_DOC_SOURCES}
    src/ui/overlay/knob_manager.cpp
    src/ui/camera/camera.cpp
)

set_target_properties(spectra-core PROPERTIES
    VERSION   ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    POSITION_INDEPENDENT_CODE ON
)

target_include_directories(spectra-core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/generated/public>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_include_directories(spectra-core PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/generated
    ${CMAKE_CURRENT_BINARY_DIR}/generated/flatbuffers   # document state (src/doc)
)
target_include_directories(spectra-core SYSTEM PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party   # nlohmann/json (MCAP json messages)
    ${SPECTRA_FLATBUFFERS_INCLUDE_DIRS}
)
add_dependencies(spectra-core spectra_flatbuffers_gen)
if(SPECTRA_USE_MCAP)
    target_include_directories(spectra-core SYSTEM PRIVATE
        ${SPECTRA_MCAP_INCLUDE_DIR} ${SPECTRA_MCAP_SYSTEM_INCLUDE_DIRS})
    target_compile_definitions(spectra-core PRIVATE ${SPECTRA_MCAP_DEFINITIONS})
    if(SPECTRA_MCAP_LIBRARIES)
        target_link_libraries(spectra-core PRIVATE ${SPECTRA_MCAP_LIBRARIES})
    endif()
endif()

# The public headers need C++20 (std::span, concepts): consumers get it from
# the target instead of having to set CMAKE_CXX_STANDARD themselves.
target_compile_features(spectra-core PUBLIC cxx_std_20)

target_compile_definitions(spectra-core PUBLIC
    $<$<BOOL:${SPECTRA_USE_FFMPEG}>:SPECTRA_USE_FFMPEG>
    SPECTRA_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
    SPECTRA_VERSION_MINOR=${PROJECT_VERSION_MINOR}
    SPECTRA_VERSION_PATCH=${PROJECT_VERSION_PATCH}
    SPECTRA_VERSION_STRING="${SPECTRA_VERSION_STRING}"
)

# Windows toolchains require _USE_MATH_DEFINES to expose M_PI, M_E etc. from <cmath>.
if(WIN32)
    target_compile_definitions(spectra-core PUBLIC _USE_MATH_DEFINES)
endif()

# Suppress warnings in third-party headers (stb_image.h tc16 array — GCC only)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(spectra-core PRIVATE -Wno-error=maybe-uninitialized)
endif()

# ─── spectra: full GPU-accelerated library (rendering + UI + IPC) ─────────────
# Links spectra-core and adds Vulkan rendering, platform windowing, IPC,
# daemon support, and the full ImGui-based UI stack.

add_library(spectra
    ${SPECTRA_RENDER_SOURCES}
    ${SPECTRA_PLATFORM_SOURCES}
    third_party/tinyfiledialogs.cpp
    ${SPECTRA_IPC_SOURCES}
    ${SPECTRA_DAEMON_SOURCES}
    ${SPECTRA_UI_SOURCES}
)

set_target_properties(spectra PROPERTIES
    VERSION   ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
    POSITION_INDEPENDENT_CODE ON
)

# Public include dirs come transitively from spectra-core.
target_include_directories(spectra PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_BINARY_DIR}/generated
    ${CMAKE_CURRENT_BINARY_DIR}/generated/flatbuffers
)
target_include_directories(spectra SYSTEM PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vma
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party   # nlohmann/json (JSON datagrams)
    ${SPECTRA_FLATBUFFERS_INCLUDE_DIRS}
)

# Suppress warnings in third-party headers (stb_image.h tc16 array — GCC only)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(spectra PRIVATE -Wno-error=maybe-uninitialized)
endif()

if(WIN32)
    target_link_libraries(spectra-core PRIVATE winmm)   # a finer clock for short waits
endif()
target_link_libraries(spectra PUBLIC spectra-core Vulkan::Vulkan)
# dlopen: fontconfig is loaded at run time for fallback-font lookup (font_fallback.cpp).
target_link_libraries(spectra PRIVATE ${CMAKE_DL_LIBS})
if(WIN32)
    target_link_libraries(spectra PRIVATE ws2_32)   # sockets (src/ipc)
elseif(APPLE)
    target_link_libraries(spectra PRIVATE "-framework CoreFoundation")   # reduced_motion.cpp
endif()

target_compile_definitions(spectra PUBLIC
    SPECTRA_RUNTIME_MODE_${SPECTRA_RUNTIME_MODE}
)
message("SPECTRA_VERSION_STRING: ${SPECTRA_VERSION_STRING}")
target_compile_definitions(spectra PRIVATE
    $<$<BOOL:${SPECTRA_USE_EIGEN}>:SPECTRA_USE_EIGEN>
)
target_compile_definitions(spectra PRIVATE SPECTRA_PRESENT_MODE_${SPECTRA_PRESENT_MODE})

# Emscripten: browsers have no Vulkan, so resolve the Vulkan backend's entry
# points with generated stubs that fail cleanly at init.
if(EMSCRIPTEN)
    if(NOT Python3_Interpreter_FOUND)
        message(FATAL_ERROR "Emscripten builds need Python 3 to generate Vulkan stubs")
    endif()
    set(_spectra_vk_stubs ${CMAKE_CURRENT_BINARY_DIR}/generated/vulkan_stubs.cpp)
    add_custom_command(
        OUTPUT  ${_spectra_vk_stubs}
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_vulkan_stubs.py
                ${Vulkan_INCLUDE_DIR}/vulkan/vulkan_core.h ${_spectra_vk_stubs}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_vulkan_stubs.py
                ${Vulkan_INCLUDE_DIR}/vulkan/vulkan_core.h
        COMMENT "Generating Vulkan entry-point stubs for Emscripten"
    )
    target_sources(spectra PRIVATE ${_spectra_vk_stubs})

    # Browsers have no system fonts for the text fallback chain, so embed a
    # small DejaVu Sans subset (Greek, arrows, math and other symbols) into
    # every page that links Spectra.  font_fallback.cpp looks for it here.
    target_link_options(spectra PUBLIC
        "SHELL:--embed-file ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts/DejaVuSans-Symbols.ttf@/spectra/fonts/DejaVuSans-Symbols.ttf"
    )
endif()

# Ensure shaders are compiled before the library
if(TARGET spectra_shaders)
    add_dependencies(spectra spectra_shaders)
endif()

# Ensure FlatBuffers schemas are generated before the library
add_dependencies(spectra spectra_flatbuffers_gen)

# GLFW adapter (optional)
if(SPECTRA_USE_GLFW AND EMSCRIPTEN)
    # Emscripten ships its own browser GLFW implementation.
    add_library(glfw INTERFACE)
    target_link_options(glfw INTERFACE "SHELL:-s USE_GLFW=3")
    set(_spectra_glfw_link glfw)
    target_sources(spectra PRIVATE src/ui/window/glfw_adapter.cpp)
    target_link_libraries(spectra PRIVATE glfw)
    target_compile_definitions(spectra PUBLIC SPECTRA_USE_GLFW)
elseif(SPECTRA_USE_GLFW)
    # Prefer a system GLFW (>= 3.3; 3.4-only features are compile-time
    # guarded) unless SPECTRA_USE_SYSTEM_GLFW=OFF forces the bundled copy.
    set(SPECTRA_GLFW_FROM_SYSTEM OFF)
    if(NOT SPECTRA_USE_SYSTEM_GLFW STREQUAL "OFF")
        if(SPECTRA_USE_SYSTEM_GLFW STREQUAL "ON")
            find_package(glfw3 3.3 CONFIG REQUIRED)
        else()
            find_package(glfw3 3.3 CONFIG QUIET)
        endif()
        if(glfw3_FOUND AND TARGET glfw)
            set(SPECTRA_GLFW_FROM_SYSTEM ON)
        endif()
    endif()

    if(SPECTRA_GLFW_FROM_SYSTEM)
        message(STATUS "GLFW: using system glfw3 ${glfw3_VERSION} (${glfw3_DIR})")
        set(_spectra_glfw_link glfw)
    else()
        message(STATUS "GLFW: building bundled GLFW 3.4 (FetchContent)")
        include(FetchContent)
        # Only the code for Wayland is changed.  A system GLFW and a folder given with
        # FETCHCONTENT_SOURCE_DIR_GLFW are used as they are.
        set(_spectra_glfw_patch "")
        if(UNIX AND NOT APPLE)
            set(_spectra_glfw_patch PATCH_COMMAND ${CMAKE_COMMAND}
                -DPATCH=${CMAKE_CURRENT_SOURCE_DIR}/third_party/patches/glfw-3.4-wayland-pointer-lost.patch
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/PatchSource.cmake)
        endif()
        FetchContent_Declare(
            glfw
            GIT_REPOSITORY https://github.com/glfw/glfw.git
            GIT_TAG        3.4  # 7b6aead9fb88b3623e3b3725ebb42670cbe4c579
            GIT_SHALLOW    TRUE
            ${_spectra_glfw_patch}
        )
        set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        # Don't install GLFW's own headers/libs into the system prefix — they
        # conflict with libglfw3-dev on the user's machine when the spectra .deb
        # is installed.  The install and export of the glfw target is handled in
        # the Install targets section.
        set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(glfw)
        # Bundle the GLFW static library in the spectra install so consumers
        # don't need system GLFW.  $<BUILD_INTERFACE:> scopes the build-tree
        # target; $<INSTALL_INTERFACE:> provides the exported name (spectra::glfw)
        # for the installed package.
        set(_spectra_glfw_link "$<BUILD_INTERFACE:glfw>;$<INSTALL_INTERFACE:spectra::glfw>")
    endif()

    target_sources(spectra PRIVATE src/ui/window/glfw_adapter.cpp)
    # GLFW is linked PRIVATE (no public header includes glfw3.h), but the
    # static library has unresolved GLFW symbols.  $<INSTALL_INTERFACE:spectra::glfw>
    # in the PRIVATE interface ensures the exported target carries the GLFW
    # dependency for consumers.
    target_link_libraries(spectra PRIVATE ${_spectra_glfw_link})
    target_compile_definitions(spectra PUBLIC SPECTRA_USE_GLFW)
    if(WIN32)
        target_sources(spectra PRIVATE src/platform/window_system/win32_glfw_hook.cpp)
        target_link_libraries(spectra PRIVATE comctl32 dwmapi)
    endif()
endif()

# SDL3 adapter (optional, mutually exclusive with GLFW)
if(SPECTRA_USE_GLFW AND SPECTRA_USE_SDL3)
    message(FATAL_ERROR "SPECTRA_USE_GLFW and SPECTRA_USE_SDL3 are mutually exclusive. "
                        "Enable only one windowing backend at a time.")
endif()

if(SPECTRA_USE_SDL3)
    set(SDL3_FOUND FALSE)
    if(SPECTRA_USE_SYSTEM_SDL3 STREQUAL "ON")
        find_package(SDL3 3.2 CONFIG REQUIRED)
    elseif(SPECTRA_USE_SYSTEM_SDL3 STREQUAL "AUTO")
        find_package(SDL3 3.2 CONFIG QUIET)
    endif()
    set(SPECTRA_SDL3_FROM_SYSTEM ${SDL3_FOUND})
    if(SDL3_FOUND AND TARGET SDL3::SDL3-static)
        set(SPECTRA_SDL3_TARGET SDL3::SDL3-static)
    elseif(SDL3_FOUND)
        # Distro packages usually ship only the shared library.
        set(SPECTRA_SDL3_TARGET SDL3::SDL3)
    else()
        set(SPECTRA_SDL3_TARGET SDL3::SDL3-static)
    endif()
    if(NOT SDL3_FOUND)
        include(FetchContent)
        # Fetched over git (pinned tag) rather than a release tarball; some
        # proxies block github.com release downloads but allow git.
        FetchContent_Declare(
            SDL3
            GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
            GIT_TAG        release-3.2.0  # 535d80badefc83c5c527ec5748f2a20d6a9310fe
            GIT_SHALLOW    TRUE
        )
        set(SDL_SHARED  OFF CACHE BOOL "" FORCE)
        set(SDL_STATIC  ON  CACHE BOOL "" FORCE)
        set(SDL_TESTS   OFF CACHE BOOL "" FORCE)
        set(SDL_VULKAN  ON  CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(SDL3)
        # Build SDL3 static lib with -fPIC so it can be linked into shared libraries
        # (e.g. libspectra_embed.so, Python extension modules, Qt adapters).
        if(TARGET SDL3-static)
            set_target_properties(SDL3-static PROPERTIES POSITION_INDEPENDENT_CODE ON)
        endif()
    endif()

    target_sources(spectra PRIVATE
        src/ui/window/sdl3_adapter.cpp
        src/ui/window/window_sdl3_events.cpp
        src/platform/window_system/sdl3_surface_host.cpp
    )
    # Link PRIVATE: SDL3 is an implementation detail; don't export to downstream consumers.
    target_link_libraries(spectra PRIVATE ${SPECTRA_SDL3_TARGET})
    target_include_directories(spectra PRIVATE
        $<TARGET_PROPERTY:${SPECTRA_SDL3_TARGET},INTERFACE_INCLUDE_DIRECTORIES>
    )
    target_compile_definitions(spectra PUBLIC SPECTRA_USE_SDL3)

    # FetchContent produces real (non-IMPORTED) targets. CMake requires every target in
    # the dependency chain of an exported target to also be in the export set.
    # SDL3-static links SDL3_Headers (interface). We add both so the export validates.
    # IMPORTED targets from find_package don't have this restriction.
    if(NOT SDL3_FOUND)
        set(_sdl3_export_targets SDL3-static)
        foreach(_t SDL3_Headers SDL3main)
            if(TARGET ${_t})
                list(APPEND _sdl3_export_targets ${_t})
            endif()
        endforeach()
        install(TARGETS ${_sdl3_export_targets} EXPORT spectraTargets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT dev
        )
    endif()
endif()

# Qt adapter (optional)
if(SPECTRA_USE_QT)
    find_package(Qt6 COMPONENTS Gui REQUIRED)

    add_library(spectra_qt_adapter
        src/adapters/qt/qt_runtime.cpp
        src/adapters/qt/qt_surface_host.cpp
        src/adapters/qt/qt_theme.cpp
    )
    add_library(Spectra::qt_adapter ALIAS spectra_qt_adapter)
    target_link_libraries(spectra_qt_adapter PUBLIC spectra Qt6::Gui)
    target_compile_features(spectra_qt_adapter PRIVATE cxx_std_20)
    target_include_directories(spectra_qt_adapter
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/qt>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_BINARY_DIR}/generated
    )
    target_compile_definitions(spectra_qt_adapter PUBLIC SPECTRA_USE_QT)
endif()

# Dear ImGui (optional — requires GLFW or SDL3)
if(SPECTRA_USE_IMGUI AND (SPECTRA_USE_GLFW OR SPECTRA_USE_SDL3))
    include(FetchContent)
    # Fetched over git rather than as a release archive: some proxies block
    # github.com/.../archive downloads but allow git. For offline builds, point
    # FETCHCONTENT_SOURCE_DIR_IMGUI at a local checkout of the same tag.
    # v1.92.6-docking = commit 2a1b69f05748ad909f03acf4533447cac1331611
    FetchContent_Declare(
        imgui
        GIT_REPOSITORY https://github.com/ocornut/imgui.git
        GIT_TAG        v1.92.6-docking
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(imgui)
    set(_spectra_imgui_header ${imgui_SOURCE_DIR}/imgui.h)

    # ImGui core (always present when ImGui is enabled)
    if(SPECTRA_USE_GLFW)
        set(_imgui_window_backend_src src/ui/imgui/imgui_glfw_backend.cpp)
    elseif(SPECTRA_USE_SDL3)
        set(_imgui_window_backend_src src/ui/imgui/imgui_sdl3_backend.cpp)
    endif()
    target_sources(spectra PRIVATE
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_demo.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${_imgui_window_backend_src}
        ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp
        src/ui/imgui/imgui_integration.cpp
        src/ui/imgui/platform_windows.cpp
        src/ui/imgui/platform_windows_native.cpp
        src/ui/imgui/imgui_command_bar.cpp
        src/ui/imgui/imgui_panels.cpp
        src/ui/imgui/imgui_pane_tabs.cpp
        src/ui/imgui/imgui_animation.cpp
        src/ui/imgui/imgui_selection.cpp
        src/ui/imgui/imgui_plot_types.cpp
        src/ui/imgui/imgui_dialogs.cpp
        src/ui/imgui/imgui_dimension.cpp
        src/ui/imgui/imgui_preview.cpp
        src/ui/imgui/imgui_file_model.cpp
    )

    # GCC 14 warns on an upstream ImGui backend memset pattern; keep -Werror for
    # project code while relaxing this one third-party source file.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        set_source_files_properties(
            ${imgui_SOURCE_DIR}/backends/imgui_impl_vulkan.cpp
            PROPERTIES COMPILE_OPTIONS "-Wno-error=class-memaccess"
        )
    endif()

    # ImGui-dependent UI sources — guarded so a missing optional file doesn't break the build.
    # When adding a new .cpp that depends on ImGui, add an if(EXISTS) block here.
    foreach(_imgui_src
        src/ui/theme/theme.cpp
        src/ui/theme/theme_api.cpp
        src/ui/theme/icons.cpp
        src/ui/imgui/dialog.cpp
        src/ui/imgui/field_focus.cpp
        src/ui/imgui/widgets.cpp
        src/ui/overlay/inspector.cpp
        src/ui/overlay/inspector_fields.cpp
        src/ui/overlay/statistics_panel.cpp
        src/ui/overlay/tooltip.cpp
        src/ui/overlay/crosshair.cpp
        src/ui/overlay/compare_readout.cpp
        src/ui/overlay/cursor_overlay.cpp
        src/ui/overlay/cursor_panel.cpp
        src/ui/overlay/limits_panel.cpp
        src/ui/overlay/preview_plot.cpp
        src/ui/overlay/filter_dialog.cpp
        src/ui/overlay/fit_dialog.cpp
        src/ui/overlay/events_panel.cpp
        src/ui/overlay/table_panel.cpp
        src/ui/overlay/time_shift_finder.cpp
        src/ui/overlay/time_shift_panel.cpp
        src/ui/overlay/data_marker.cpp
        src/ui/overlay/marker_actions.cpp
        src/ui/overlay/marker_table.cpp
        src/ui/overlay/annotation.cpp
        src/ui/overlay/data_interaction.cpp
        src/ui/input/region_select.cpp
        src/ui/overlay/legend_interaction.cpp
        src/ui/input/box_zoom_overlay.cpp
        src/ui/overlay/canvas_overlay_layer.cpp
        src/ui/overlay/submenu_placement.cpp
        src/ui/commands/command_palette.cpp
        src/ui/commands/command_registry.cpp
        src/ui/commands/palette_field.cpp
        src/ui/commands/palette_signal.cpp
        src/ui/imgui/axes_context_menu_model.cpp
        src/ui/commands/welcome_actions.cpp
        src/ui/commands/shortcut_manager.cpp
        src/ui/commands/undo_manager.cpp
        src/ui/commands/ops_undo.cpp
        src/ui/commands/doc_edit.cpp
        src/ui/commands/series_transform.cpp
        src/ui/commands/series_combine.cpp
        src/ui/commands/transform_commands.cpp
        src/ui/workspace/workspace.cpp
        src/ui/workspace/addon_settings.cpp
        src/ui/workspace/workspace_autosave.cpp
        src/ui/workspace/workspace_document.cpp
        src/ui/workspace/document_tracker.cpp
        src/ui/workspace/view_state.cpp
        src/ui/workspace/document_session.cpp
        src/ui/overlay/toast_queue.cpp
        src/ui/workspace/csv_match.cpp
        src/ui/workspace/layout.cpp
        src/ui/workspace/layout_session.cpp
        src/ui/commands/shortcut_config.cpp
        src/ui/workspace/plugin_api.cpp
        src/ui/workspace/plugin_manifest.cpp
        src/ui/workspace/plugin_ui_registry.cpp
        src/ui/workspace/host_build_id.cpp
        src/ui/workspace/native_library.cpp
        src/ui/workspace/native_plugin_manifest.cpp
        src/ui/workspace/native_plugin_loader.cpp
        src/ui/workspace/builtin_native_plugins.cpp
        src/ui/app/window_host.cpp
        src/ui/app/csv_follow_host.cpp
        src/ui/app/window_memory.cpp
        src/ui/app/update_check.cpp
        src/ui/figures/tab_drag_controller.cpp
        src/ui/app/register_commands.cpp
        src/ui/app/commands/command_descriptor.cpp
        src/ui/app/commands/commands_view.cpp
        src/ui/app/commands/commands_edit.cpp
        src/ui/app/commands/commands_file.cpp
        src/ui/app/commands/commands_figure.cpp
        src/ui/app/commands/commands_series.cpp
        src/ui/app/commands/commands_animation.cpp
        src/ui/app/commands/commands_panel.cpp
        src/ui/app/commands/commands_theme.cpp
        src/ui/app/commands/commands_tools.cpp
        src/ui/app/commands/commands_plot.cpp
        src/ui/app/commands/commands_data.cpp
        src/ui/app/commands/command_availability.cpp
        src/ui/app/commands/commands_app.cpp
        src/ui/app/commands/plugin_export_commands.cpp
        src/ui/app/commands/commands_style.cpp
        src/ui/app/commands/commands_axes_style.cpp
        src/ui/app/commands/commands_axes.cpp
        src/ui/app/offscreen_export.cpp
        src/ui/app/export_layout.cpp
        src/ui/overlay/export_options_dialog.cpp
        src/ui/overlay/csv_export_dialog.cpp
        src/ui/topics/topics_panel.cpp
        src/ui/topics/topic_window.cpp
        src/ui/logs/log_browser_panel.cpp
        src/ui/logs/log_plots.cpp
        src/ui/data_sidebar/data_sidebar_model.cpp
        src/ui/data_sidebar/builtin_providers.cpp
        src/ui/data_sidebar/palette_signals.cpp
        src/ui/data_sidebar/data_sidebar.cpp
        src/ui/settings/settings_store.cpp
        src/ui/settings/settings_fields.cpp
        src/ui/settings/settings_panel.cpp
    )
        if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_imgui_src})
            target_sources(spectra PRIVATE ${_imgui_src})
        endif() 
    endforeach()
    target_include_directories(spectra PRIVATE
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
    )
    if(SPECTRA_USE_SDL3)
        target_include_directories(spectra PRIVATE
            $<TARGET_PROPERTY:${SPECTRA_SDL3_TARGET},INTERFACE_INCLUDE_DIRECTORIES>
        )
    endif()
    # 32-bit ImWchar: code points above U+FFFF (emoji, maths alphanumerics,
    # CJK extension B) are decoded instead of shown as U+FFFD.  PUBLIC so every
    # translation unit that includes imgui.h agrees on sizeof(ImWchar).
    # No public header depends on them, so they are build-tree only: targets of
    # this project (app, tests, adapters) get them, installed-package consumers
    # do not.
    target_compile_definitions(spectra PUBLIC
        $<BUILD_INTERFACE:SPECTRA_USE_IMGUI>
        $<BUILD_INTERFACE:IMGUI_USE_WCHAR32>)
endif()

# ROS2 adapter (optional) — all ROS2 build logic lives in src/adapters/ros2/CMakeLists.txt
add_subdirectory(src/adapters/ros2)
# Humble ${std_msgs_TARGETS} genexes reference fastcdr at generate time when tests
# link spectra_ros2_adapter. find_package in the subdirectory alone is not always
# visible to add_subdirectory(tests); re-find in parent scope when ROS2 is enabled.
if(SPECTRA_USE_ROS2)
    find_package(fastcdr REQUIRED)
    find_package(fastrtps QUIET)
endif()
# Eigen adapter (optional)
if(SPECTRA_USE_EIGEN)
    find_package(Eigen3 QUIET)
    if(NOT Eigen3_FOUND)
        message(STATUS "Eigen3 not found — disabling Eigen adapters (SPECTRA_USE_EIGEN=OFF)")
        set(SPECTRA_USE_EIGEN OFF)
    else()
        # Only spectra/eigen.hpp and eigen_easy.hpp need Eigen.  In-tree
        # targets get it here; for installed-package consumers
        # spectraConfig.cmake adds Eigen3::Eigen when it is found on their
        # machine and does not fail when it is not.
        target_link_libraries(spectra PUBLIC $<BUILD_INTERFACE:Eigen3::Eigen>)
        target_compile_definitions(spectra PUBLIC $<BUILD_INTERFACE:SPECTRA_USE_EIGEN>)
    endif()
endif()

# ─── WebGPU backend (optional) ───────────────────────────────────────────────
# Implements the Backend interface using the WebGPU C API.  Supports native
# builds with Google Dawn and Emscripten/wasm browser targets.
#
# Usage:
#   Native (Dawn):     cmake -DSPECTRA_USE_WEBGPU=ON -Ddawn_DIR=<dawn_install>/lib/cmake/dawn
#   Emscripten/wasm:   emcmake cmake -DSPECTRA_USE_WEBGPU=ON
#
# The WebGPU backend sources are conditionally compiled into the main spectra
# library when this option is ON.  No extra library target is created — the
# backend is selected at runtime by the application.
#
# WGSL shader embedding is always generated (unconditionally, above) so the
# shader content tests can run even when SPECTRA_USE_WEBGPU=OFF.
if(SPECTRA_USE_WEBGPU)
    # ── WebGPU / Dawn dependency ─────────────────────────────────────────────
    if(NOT EMSCRIPTEN)
        # Native build: require Dawn (Google's WebGPU implementation).
        # Users must set dawn_DIR or DAWN_INSTALL_DIR.
        find_package(Dawn QUIET)
        if(NOT Dawn_FOUND)
            # Try finding via pkg-config as fallback.
            find_package(PkgConfig QUIET)
            if(PkgConfig_FOUND)
                pkg_check_modules(DAWN QUIET dawn webgpu_dawn)
            endif()
        endif()

        if(Dawn_FOUND OR DAWN_FOUND)
            message(STATUS "WebGPU backend enabled (Dawn found)")
        else()
            message(STATUS
                "Dawn not found — WebGPU backend enabled but you must link "
                "webgpu_dawn manually (set Dawn_DIR or DAWN_INSTALL_DIR).")
        endif()
    else()
        message(STATUS "WebGPU backend enabled (Emscripten target)")
    endif()

    # ── Add WebGPU sources to the spectra library ────────────────────────────
    target_sources(spectra PRIVATE
        src/render/webgpu/wgpu_backend.cpp
    )
    target_compile_definitions(spectra PUBLIC SPECTRA_USE_WEBGPU)

    # Ensure WGSL shaders are generated before building the backend.
    if(TARGET spectra_wgsl_shaders)
        add_dependencies(spectra spectra_wgsl_shaders)
    endif()

    # Link Dawn when found natively.
    if(NOT EMSCRIPTEN)
        if(TARGET dawn::webgpu_dawn)
            target_link_libraries(spectra PUBLIC dawn::webgpu_dawn)
        elseif(TARGET webgpu_dawn)
            target_link_libraries(spectra PUBLIC webgpu_dawn)
        elseif(DAWN_LIBRARIES)
            target_link_libraries(spectra PUBLIC ${DAWN_LIBRARIES})
            if(DAWN_INCLUDE_DIRS)
                target_include_directories(spectra PUBLIC ${DAWN_INCLUDE_DIRS})
            endif()
        endif()
    else()
        # Emscripten 4.0.10+ replaced -sUSE_WEBGPU with the emdawnwebgpu port,
        # which tracks the current webgpu.h (WGPUStringView, callback infos).
        target_link_options(spectra PUBLIC "--use-port=emdawnwebgpu")
        target_compile_options(spectra PUBLIC "--use-port=emdawnwebgpu")
        # The backend blocks on adapter/device/map callbacks; ASYNCIFY lets
        # those waits yield to the browser event loop.
        target_link_options(spectra PUBLIC "SHELL:-s ASYNCIFY=1" "SHELL:-s ALLOW_MEMORY_GROWTH=1")
    endif()

    message(STATUS "SPECTRA_USE_WEBGPU: ON (inproc mode only; IPC/multiproc not supported on wasm)")
endif()

# PX4 add-on library — everything PX4: the ULog flight-log view of the Log
# Browser (flight modes, events, params,
# presets, CSV export), live MAVLink (links, decoder, panel, data sidebar
# source) and the plugin that attaches them to a window.  Core Spectra only
# offers the extension points (ui/workspace/native_plugin.hpp).  No external
# dependencies beyond sockets.
if((SPECTRA_PX4_PLUGIN OR SPECTRA_USE_PX4) AND NOT EMSCRIPTEN)
    file(GLOB _spectra_px4_sources CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/px4/logs/*.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/px4/mavlink/*.cpp)
    add_library(spectra_px4 STATIC
        ${_spectra_px4_sources}
        src/adapters/px4/ui/px4_log_plots.cpp
        src/adapters/px4/ui/px4_layout_loader.cpp
        src/adapters/px4/ui/px4_ulog_binding.cpp
        src/adapters/px4/ui/mavlink_live.cpp
        src/adapters/px4/ui/mavlink_panel.cpp
        src/adapters/px4/ui/mavlink_provider.cpp
        src/adapters/px4/px4_launch.cpp
        src/adapters/px4/px4_plugin.cpp
    )
    if(SPECTRA_USE_IMGUI AND (SPECTRA_USE_GLFW OR SPECTRA_USE_SDL3) AND DEFINED imgui_SOURCE_DIR)
        target_sources(spectra_px4 PRIVATE
            src/adapters/px4/ui/ulog_file_panel.cpp
            src/adapters/px4/ui/px4_log_view.cpp
            src/adapters/px4/ui/px4_log_file_view.cpp
        )
        target_include_directories(spectra_px4 PRIVATE
            ${imgui_SOURCE_DIR}
            ${imgui_SOURCE_DIR}/backends
        )
    endif()
    target_link_libraries(spectra_px4 PUBLIC spectra)
    target_compile_features(spectra_px4 PRIVATE cxx_std_20)
    target_include_directories(spectra_px4 PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party   # nlohmann/json (session files)
        ${CMAKE_CURRENT_BINARY_DIR}/generated
    )
    # The Linux wheel runtime takes these objects into its shared library.
    set_target_properties(spectra_px4 PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_compile_definitions(spectra_px4 PUBLIC SPECTRA_HAS_MAVLINK)
    if(WIN32)
        target_link_libraries(spectra_px4 PRIVATE ws2_32)
    endif()
endif()

# spectra-px4, the PX4 viewer (optional).
if(SPECTRA_USE_PX4 AND TARGET spectra_px4)
    # spectra-px4: the app started for the PX4 add-on.  Where the add-on is a
    # library that spectra loads, a small program that starts spectra.
    if(SPECTRA_BUILD_APPS AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/px4/main.cpp)
        add_executable(spectra-px4
            src/adapters/px4/main.cpp
        )
        target_link_libraries(spectra-px4 PRIVATE spectra_px4)
        if(SPECTRA_PX4_PLUGIN AND SPECTRA_PX4_PLUGIN_LOADABLE
           AND (SPECTRA_USE_GLFW OR SPECTRA_USE_SDL3))
            target_compile_definitions(spectra-px4 PRIVATE SPECTRA_PX4_START_SPECTRA)
            add_dependencies(spectra-px4 spectra-app spectra_px4_plugin)
        endif()
        target_compile_features(spectra-px4 PRIVATE cxx_std_20)
        spectra_windows_utf8(spectra-px4)
        target_include_directories(spectra-px4 PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_BINARY_DIR}/generated
        )
    endif()

    message(STATUS "spectra-px4 enabled")
endif()

# ─── Convenience INTERFACE targets ────────────────────────────────────────────
# spectra-core is now a real library (defined above).  These remaining
# INTERFACE targets are thin aliases for backward compatibility.

add_library(spectra-ipc INTERFACE)
target_link_libraries(spectra-ipc INTERFACE spectra)

add_library(spectra-render INTERFACE)
target_link_libraries(spectra-render INTERFACE spectra)

# ─── Shared library for embedding (Python ctypes, C FFI) ────────────────────
# Build with: cmake -DSPECTRA_BUILD_EMBED_SHARED=ON ..
option(SPECTRA_BUILD_EMBED_SHARED "Build libspectra_embed shared library for FFI" OFF)
set(_app_runtime spectra)
if(SPECTRA_PYTHON_WHEEL AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND SPECTRA_BUILD_EMBED_SHARED)
    if(BUILD_SHARED_LIBS)
        message(FATAL_ERROR "The Linux wheel runtime requires static Spectra archives")
    endif()
    # Both archives are PIC. Include the full plugin API and the existing C FFI.
    set(_wheel_objects $<TARGET_OBJECTS:spectra> $<TARGET_OBJECTS:spectra-core>)
    if(SPECTRA_PX4_PLUGIN AND TARGET spectra_px4)
        # The PX4 built-in plugin lives in the runtime the programs share.
        list(APPEND _wheel_objects $<TARGET_OBJECTS:spectra_px4>)
    endif()
    add_library(spectra_wheel SHARED ${_wheel_objects})
    target_link_libraries(spectra_wheel PRIVATE spectra)
    target_include_directories(spectra_wheel INTERFACE
        $<TARGET_PROPERTY:spectra,INTERFACE_INCLUDE_DIRECTORIES>)
    target_compile_definitions(spectra_wheel INTERFACE
        $<TARGET_PROPERTY:spectra,INTERFACE_COMPILE_DEFINITIONS>)
    set(_wheel_map "${CMAKE_CURRENT_SOURCE_DIR}/cmake/spectra_app_exports.map")
    target_link_options(spectra_wheel PRIVATE "LINKER:-z,defs" "LINKER:--version-script=${_wheel_map}")
    set_property(TARGET spectra_wheel APPEND PROPERTY LINK_DEPENDS "${_wheel_map}")
    install(TARGETS spectra_wheel LIBRARY DESTINATION spectra/_lib COMPONENT python_wheel)
    set(_app_runtime spectra_wheel)
elseif(SPECTRA_BUILD_EMBED_SHARED)
    add_library(spectra_embed SHARED
        src/embed/embed_surface.cpp
        src/embed/spectra_embed_c.cpp
    )
    target_link_libraries(spectra_embed PRIVATE spectra)
    target_compile_features(spectra_embed PRIVATE cxx_std_20)
    # spectra_embed_c.h carries no __declspec(dllexport); without this the
    # Windows DLL exports nothing and ctypes cannot find spectra_embed_create.
    set_target_properties(spectra_embed PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    if(SPECTRA_PYTHON_WHEEL AND MSVC)
        # The C++ runtime is linked in, but the C runtime stays the one Windows
        # ships and Python uses: they share the environment and the signal
        # handlers (Ctrl+C).
        target_link_options(spectra_embed PRIVATE
            "$<$<NOT:$<CONFIG:Debug>>:/NODEFAULTLIB:libucrt.lib;/DEFAULTLIB:ucrt.lib>")
    endif()
    # Consumers of the C FFI only need include/spectra/spectra_embed_c.h.
    target_include_directories(spectra_embed INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )
    target_include_directories(spectra_embed PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}/generated
        ${CMAKE_CURRENT_BINARY_DIR}/generated/flatbuffers   # document state (src/doc)
    )
    # The C API sets properties through the document state (src/doc).
    target_include_directories(spectra_embed SYSTEM PRIVATE ${SPECTRA_FLATBUFFERS_INCLUDE_DIRS})
    add_dependencies(spectra_embed spectra_flatbuffers_gen)
    # When ImGui is enabled, the embed surface uses it for full UI rendering.
    # Forward ImGui include paths so embed_surface.cpp can find imgui headers.
    if(SPECTRA_USE_IMGUI AND (SPECTRA_USE_GLFW OR SPECTRA_USE_SDL3) AND DEFINED imgui_SOURCE_DIR)
        target_include_directories(spectra_embed PRIVATE
            ${imgui_SOURCE_DIR}
            ${imgui_SOURCE_DIR}/backends
        )
    endif()
    set_target_properties(spectra_embed PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        OUTPUT_NAME spectra_embed
    )
endif()

# The PX4 add-on as a built-in plugin of the Spectra apps (spectra,
# spectra-window): each registers it at start (SPECTRA_WITH_PX4_PLUGIN).  The
# Linux wheel runtime already holds its objects.  Not when it is a library the
# apps load (SPECTRA_PX4_PLUGIN_LOADABLE).
set(_app_px4_plugin "")
if(SPECTRA_PX4_PLUGIN AND TARGET spectra_px4)
    if(NOT _app_runtime STREQUAL "spectra_wheel")
        set(_app_px4_plugin spectra_px4)
    endif()
endif()
function(spectra_link_px4_plugin _target)
    if(SPECTRA_PX4_PLUGIN AND TARGET spectra_px4 AND NOT SPECTRA_PX4_PLUGIN_LOADABLE)
        target_link_libraries(${_target} PRIVATE ${_app_px4_plugin})
        target_compile_definitions(${_target} PRIVATE SPECTRA_WITH_PX4_PLUGIN)
    endif()
endfunction()

spectra_write_build_id("${_spectra_imgui_header}")
# nlohmann/json for native plugin manifests.
set_source_files_properties(src/ui/workspace/native_plugin_manifest.cpp
    PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# The programs with a shared runtime: libspectra_runtime.so holds all of Spectra
# and the code of the programs, which are stubs that call it.  Native plugins
# resolve their Spectra symbols from the library, as they otherwise do from the
# executable (spectra_export_host_symbols).  Only the multi-process runtime has
# more than one program.
set(SPECTRA_HOST_TARGET spectra-app)   # what exports Spectra to native plugins
if(SPECTRA_SHARED_RUNTIME AND SPECTRA_BUILD_APPS AND SPECTRA_RUNTIME_MODE STREQUAL "multiproc"
   AND (SPECTRA_USE_GLFW OR SPECTRA_USE_SDL3))
    set(SPECTRA_HOST_TARGET spectra_runtime)
    add_library(spectra_runtime SHARED
        $<TARGET_OBJECTS:spectra>
        $<TARGET_OBJECTS:spectra-core>
        src/daemon/agent_message_handler.cpp
    )
    target_link_libraries(spectra_runtime PRIVATE spectra)
    spectra_link_px4_plugin(spectra_runtime)
    target_compile_features(spectra_runtime PRIVATE cxx_std_20)
    target_compile_definitions(spectra_runtime PRIVATE SPECTRA_AGENT_LOADS_PLUGINS)
    target_include_directories(spectra_runtime PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}/generated
        ${CMAKE_CURRENT_BINARY_DIR}/generated/flatbuffers   # document state (src/doc)
        ${imgui_SOURCE_DIR}
        ${imgui_SOURCE_DIR}/backends
    )
    target_include_directories(spectra_runtime SYSTEM PRIVATE ${SPECTRA_FLATBUFFERS_INCLUDE_DIRS})
    add_dependencies(spectra_runtime spectra_flatbuffers_gen)
    if(SPECTRA_USE_GLFW AND DEFINED _spectra_glfw_link)
        target_link_libraries(spectra_runtime PRIVATE ${_spectra_glfw_link})
    endif()
    if(SPECTRA_USE_SDL3)
        target_include_directories(spectra_runtime PRIVATE
            $<TARGET_PROPERTY:${SPECTRA_SDL3_TARGET},INTERFACE_INCLUDE_DIRECTORIES>)
    endif()
    # -Bsymbolic-functions: calls inside the library stay direct, as in a program.
    set(_spectra_runtime_map "${CMAKE_CURRENT_SOURCE_DIR}/cmake/spectra_app_exports.map")
    target_link_options(spectra_runtime PRIVATE
        "LINKER:-Bsymbolic-functions" "LINKER:--version-script=${_spectra_runtime_map}")
    set_property(TARGET spectra_runtime APPEND PROPERTY LINK_DEPENDS "${_spectra_runtime_map}")

    file(RELATIVE_PATH _spectra_runtime_rel
        "/prefix/${CMAKE_INSTALL_BINDIR}" "/prefix/${CMAKE_INSTALL_LIBDIR}/spectra")
    function(spectra_add_runtime_program _target _source _entry)
        set_source_files_properties(${_source} PROPERTIES
            COMPILE_DEFINITIONS "SPECTRA_PROGRAM_ENTRY=${_entry}")
        target_sources(spectra_runtime PRIVATE ${_source})
        add_executable(${_target} src/app/program_stub.c)
        target_compile_definitions(${_target} PRIVATE SPECTRA_PROGRAM_ENTRY=${_entry})
        target_link_libraries(${_target} PRIVATE spectra_runtime)
        # Linked as C++, so that CMAKE_CXX_FLAGS="-fsanitize=..." alone still does.
        set_target_properties(${_target} PROPERTIES
            LINKER_LANGUAGE CXX
            INSTALL_RPATH "$ORIGIN/${_spectra_runtime_rel}")
    endfunction()
    spectra_add_runtime_program(spectra-app src/app/main.cpp spectra_app_main)
    set_target_properties(spectra-app PROPERTIES OUTPUT_NAME spectra)
    spectra_add_runtime_program(spectra-backend src/daemon/main.cpp spectra_backend_main)
    spectra_add_runtime_program(spectra-window src/agent/main.cpp spectra_window_main)
endif()

# spectra — main application executable (welcome screen, no initial figure)
# Not in the Windows wheel, where nothing is shared and each program adds its full size.
if(SPECTRA_BUILD_APPS AND (SPECTRA_USE_GLFW OR SPECTRA_USE_SDL3)
   AND NOT (SPECTRA_PYTHON_WHEEL AND WIN32)
   AND NOT TARGET spectra_runtime
   AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/app/main.cpp)
    add_executable(spectra-app src/app/main.cpp)
    target_link_libraries(spectra-app PRIVATE ${_app_runtime})
    spectra_link_px4_plugin(spectra-app)
    # Keep GLFW inside the private runtime for Linux wheels.
    if(SPECTRA_USE_GLFW AND DEFINED _spectra_glfw_link AND NOT TARGET spectra_wheel)
        target_link_libraries(spectra-app PRIVATE ${_spectra_glfw_link})
    endif()
    target_compile_features(spectra-app PRIVATE cxx_std_20)
    target_include_directories(spectra-app PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_BINARY_DIR}/generated
    )
    set_target_properties(spectra-app PROPERTIES OUTPUT_NAME spectra)
    spectra_windows_utf8(spectra-app)
    # Linux wheels export the plugin API from the private runtime instead.
    if(NOT TARGET spectra_wheel AND NOT (SPECTRA_PYTHON_WHEEL AND (APPLE OR WIN32)))
        spectra_export_host_symbols(spectra-app)
    endif()
endif()

# The main app's ROS 2 plugin: after spectra-app (it needs the build id and the
# exported executable), before tests/.
if(SPECTRA_BUILD_ROS_PLUGIN AND TARGET spectra_ros_core_objects AND TARGET spectra-app)
    add_subdirectory(src/adapters/ros2/plugin)
    if(TARGET spectra-ros)
        add_dependencies(spectra-ros spectra-app spectra_ros_plugin)   # what it starts
    endif()
endif()

# The PX4 plugin of spectra and spectra-window.
if(SPECTRA_PX4_PLUGIN AND SPECTRA_PX4_PLUGIN_LOADABLE AND TARGET spectra_px4 AND TARGET spectra-app)
    add_subdirectory(src/adapters/px4/plugin)
endif()

# Multi-process daemon + window agent binaries
if(SPECTRA_BUILD_APPS AND SPECTRA_RUNTIME_MODE STREQUAL "multiproc" AND NOT TARGET spectra_runtime)
    # spectra-backend daemon
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/daemon/main.cpp)
        add_executable(spectra-backend
            src/daemon/main.cpp
            src/daemon/agent_message_handler.cpp
        )
        target_link_libraries(spectra-backend PRIVATE ${_app_runtime})
        target_compile_features(spectra-backend PRIVATE cxx_std_20)
        spectra_windows_utf8(spectra-backend)
        target_include_directories(spectra-backend PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_BINARY_DIR}/generated
            ${CMAKE_CURRENT_BINARY_DIR}/generated/flatbuffers   # document state (src/doc)
        )
        # The model sets properties through the document state (src/doc).
        target_include_directories(spectra-backend SYSTEM PRIVATE ${SPECTRA_FLATBUFFERS_INCLUDE_DIRS})
        add_dependencies(spectra-backend spectra_flatbuffers_gen)
    endif()

    # spectra-window agent — uses the SAME UI stack as inproc
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/src/agent/main.cpp)
        add_executable(spectra-window
            src/agent/main.cpp
        )
        target_link_libraries(spectra-window PRIVATE ${_app_runtime})
        spectra_link_px4_plugin(spectra-window)
        # It loads the native plugins whose manifest says "window_agent".
        if(NOT EMSCRIPTEN AND NOT SPECTRA_PYTHON_WHEEL)
            spectra_export_host_symbols(spectra-window)
            target_compile_definitions(spectra-window PRIVATE SPECTRA_AGENT_LOADS_PLUGINS)
        endif()
        # The window agent uses GlfwAdapter, so it needs no second GLFW copy.
        if(SPECTRA_USE_GLFW AND DEFINED _spectra_glfw_link AND NOT TARGET spectra_wheel)
            target_link_libraries(spectra-window PRIVATE ${_spectra_glfw_link})
        endif()
        target_compile_features(spectra-window PRIVATE cxx_std_20)
        spectra_windows_utf8(spectra-window)
        target_include_directories(spectra-window PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
            ${CMAKE_CURRENT_BINARY_DIR}/generated
        )
        if(SPECTRA_USE_IMGUI)
            target_include_directories(spectra-window PRIVATE
                ${imgui_SOURCE_DIR}
                ${imgui_SOURCE_DIR}/backends
            )
            if(SPECTRA_USE_SDL3)
                target_include_directories(spectra-window PRIVATE
                    $<TARGET_PROPERTY:${SPECTRA_SDL3_TARGET},INTERFACE_INCLUDE_DIRECTORIES>
                )
            endif()
        endif()
    endif()
endif()

# ─── Install targets ─────────────────────────────────────────────────────────
include(CMakePackageConfigHelpers)

set(SPECTRA_CMAKE_PACKAGE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/spectra)

# Every target that is part of the spectra:: package.
set(_spectra_export_targets spectra-core spectra)
if(TARGET spectra_embed)
    list(APPEND _spectra_export_targets spectra_embed)
endif()
# When GLFW was built from FetchContent it is a real target in this project and
# must be part of the export set (consumers see it as spectra::glfw).  A system
# GLFW is an imported target and is re-found by spectraConfig.cmake instead.
if(SPECTRA_USE_GLFW AND NOT EMSCRIPTEN AND NOT SPECTRA_GLFW_FROM_SYSTEM AND TARGET glfw)
    set(_spectra_bundled_glfw TRUE)
else()
    set(_spectra_bundled_glfw FALSE)
endif()

if(SPECTRA_INSTALL)

# What only C++ programs that use the library need (static libraries, headers,
# CMake and pkg-config files) is the "dev" install component: a package of its
# own as .deb and .rpm (spectra-dev, spectra-devel; cmake/CPackFlavors.cmake.in).
install(TARGETS ${_spectra_export_targets} EXPORT spectraTargets
    ARCHIVE  DESTINATION ${CMAKE_INSTALL_LIBDIR} COMPONENT dev
    LIBRARY  DESTINATION ${CMAKE_INSTALL_LIBDIR} NAMELINK_COMPONENT dev
    RUNTIME  DESTINATION ${CMAKE_INSTALL_BINDIR}
)

if(_spectra_bundled_glfw)
    install(TARGETS glfw EXPORT spectraTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/spectra COMPONENT dev
    )
endif()

# Public headers (C++ *.hpp and the C FFI header spectra_embed_c.h).  The
# Eigen adapter headers are only usable when Spectra was built with Eigen.
set(_spectra_header_excludes)
if(NOT SPECTRA_USE_EIGEN)
    list(APPEND _spectra_header_excludes
        PATTERN "eigen.hpp" EXCLUDE
        PATTERN "eigen_easy.hpp" EXCLUDE)
endif()
install(DIRECTORY include/spectra/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/spectra
    COMPONENT dev
    FILES_MATCHING
        PATTERN "*.hpp"
        PATTERN "*.h"
        ${_spectra_header_excludes}
)

# Generated version header
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/generated/public/spectra/version.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/spectra
    COMPONENT dev
)

# The library the programs share, private to them and to native plugins.
if(TARGET spectra_runtime)
    install(TARGETS spectra_runtime LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/spectra)
endif()

# Main application binary (inproc mode)
if(TARGET spectra-app)
    install(TARGETS spectra-app RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# Multiproc binaries
if(SPECTRA_RUNTIME_MODE STREQUAL "multiproc" AND NOT SPECTRA_PYTHON_WHEEL)
    if(TARGET spectra-backend)
        install(TARGETS spectra-backend RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()
    if(TARGET spectra-window)
        install(TARGETS spectra-window RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    endif()
endif()

# Microsoft's Visual C++ runtime, which a PC may not have, beside the programs.
# It stays a DLL (/MD): the static libraries of spectra-dev come from the same
# build and must match what C++ programs use by default.
set(_spectra_vc_runtime)
if(MSVC AND SPECTRA_IS_TOP_LEVEL AND NOT SPECTRA_PYTHON_WHEEL)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP ON)   # only list them
    include(InstallRequiredSystemLibraries)
    set(_spectra_vc_runtime ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
endif()
if(_spectra_vc_runtime)
    install(PROGRAMS ${_spectra_vc_runtime} DESTINATION ${CMAKE_INSTALL_BINDIR})
endif()

# ROS 2 and PX4 are add-ons: their files go into the "ros" and "px4" install
# components, which become separate packages (spectra-ros, spectra-px4; see
# cmake/CPackFlavors.cmake.in). A plain `cmake --install` still installs them.

# ROS2 adapter deployment (only when built with SPECTRA_USE_ROS2=ON).  The
# programs link ROS, whose libraries are found only in a sourced shell: they go
# to lib/spectra/ros, and bin gets a launcher that sources ROS when needed.
foreach(SPECTRA_ROS_PROGRAM spectra-ros spectra-ros-analyze)
    if(NOT TARGET ${SPECTRA_ROS_PROGRAM})
        continue()
    endif()
    install(TARGETS ${SPECTRA_ROS_PROGRAM}
        RUNTIME DESTINATION ${CMAKE_INSTALL_LIBDIR}/spectra/ros COMPONENT ros)
    file(RELATIVE_PATH SPECTRA_ROS_REL_LIBEXEC
        "/prefix/${CMAKE_INSTALL_BINDIR}" "/prefix/${CMAKE_INSTALL_LIBDIR}/spectra/ros")
    configure_file(packaging/ros/launcher.sh.in
        ${CMAKE_BINARY_DIR}/ros-launchers/${SPECTRA_ROS_PROGRAM} @ONLY)
    install(PROGRAMS ${CMAKE_BINARY_DIR}/ros-launchers/${SPECTRA_ROS_PROGRAM}
        DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT ros)
endforeach()
if(TARGET spectra-ros)
    install(DIRECTORY sessions/presets/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/spectra/ros/sessions/presets
        COMPONENT ros
        FILES_MATCHING PATTERN "*.spectra-ros-session"
    )
    install(DIRECTORY examples/ros2_launch/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/spectra/ros/launch
        COMPONENT ros
        FILES_MATCHING PATTERN "*.launch.py"
    )
    install(FILES icons/spectra-ros.desktop
        DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
        COMPONENT ros
    )
    install(FILES icons/spectra_icon.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/pixmaps
        RENAME spectra-ros.png
        COMPONENT ros
    )
endif()

# spectra-px4 (only when built with SPECTRA_USE_PX4=ON)
if(TARGET spectra-px4)
    install(TARGETS spectra-px4 RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT px4)
    # The add-on is installed into a folder of its own.
    if(_spectra_vc_runtime)
        install(PROGRAMS ${_spectra_vc_runtime}
            DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT px4)
    endif()
    # Its own menu entry and icon name, so the add-on does not share files
    # with the spectra package.
    if(UNIX AND NOT APPLE)
        install(FILES icons/spectra-px4.desktop
            DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
            COMPONENT px4
        )
        install(FILES icons/spectra_icon.png
            DESTINATION ${CMAKE_INSTALL_DATADIR}/pixmaps
            RENAME spectra-px4.png
            COMPONENT px4
        )
    endif()
endif()

endif() # SPECTRA_INSTALL

# Keep the programs adjacent for daemon and window discovery.
# Only the python_wheel component is included by scikit-build-core.
if(SPECTRA_PYTHON_WHEEL)
    foreach(_spectra_wheel_bin spectra-app spectra-backend spectra-window)
        if(TARGET ${_spectra_wheel_bin})
            if(TARGET spectra_wheel)
                set_target_properties(${_spectra_wheel_bin} PROPERTIES INSTALL_RPATH "$ORIGIN/../_lib")
            endif()
            install(TARGETS ${_spectra_wheel_bin}
                RUNTIME DESTINATION spectra/_bin
                COMPONENT python_wheel
            )
        endif()
    endforeach()
    # Separate embed target only in configurations without the private runtime.
    if(TARGET spectra_embed)
        # COMPONENT binds per artifact kind, so repeat it for each.
        install(TARGETS spectra_embed
            LIBRARY DESTINATION spectra/_lib COMPONENT python_wheel
            RUNTIME DESTINATION spectra/_lib COMPONENT python_wheel
        )
    endif()
    # Redistribution notices for the bundled binaries (ImGui, GLFW, FlatBuffers, fonts).
    install(FILES LICENSE THIRD_PARTY_NOTICES.md
        DESTINATION spectra/licenses
        COMPONENT python_wheel
    )
    install(DIRECTORY licenses/
        DESTINATION spectra/licenses
        COMPONENT python_wheel
    )
endif()

if(SPECTRA_INSTALL)

# Data assets (fonts, icons)
install(FILES
    third_party/Inter-Regular.ttf
    third_party/Inter-Bold.ttf
    DESTINATION ${CMAKE_INSTALL_DATADIR}/spectra/fonts
)
if(SPECTRA_HICOLOR_ICONS_GENERATED)
    install(DIRECTORY ${SPECTRA_HICOLOR_ICON_OUTPUT_DIR}/
        DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor
        FILES_MATCHING PATTERN "spectra.png"
    )
else()
    # No Pillow: fall back to the committed full-size icon (desktop
    # environments also look up Icon=spectra in share/pixmaps/).
    install(FILES icons/spectra_icon.png
        DESTINATION ${CMAKE_INSTALL_DATADIR}/pixmaps
        RENAME spectra.png
    )
endif()
install(FILES icons/spectra.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
)
install(FILES packaging/linux/spectra-mime.xml
    DESTINATION ${CMAKE_INSTALL_DATADIR}/mime/packages
    RENAME spectra.xml
)

# Man pages
install(FILES docs/man/spectra.1 docs/man/spectra-backend.1
    DESTINATION ${CMAKE_INSTALL_MANDIR}/man1
)

# Shell completions
install(FILES packaging/completions/spectra-backend.bash
    DESTINATION ${CMAKE_INSTALL_DATADIR}/bash-completion/completions
    RENAME spectra-backend
)
install(FILES packaging/completions/spectra-backend.zsh
    DESTINATION ${CMAKE_INSTALL_DATADIR}/zsh/site-functions
    RENAME _spectra-backend
)
install(FILES packaging/completions/spectra-backend.fish
    DESTINATION ${CMAKE_INSTALL_DATADIR}/fish/vendor_completions.d
    RENAME spectra-backend.fish
)

# License, third-party notices and the full third-party license texts.  They
# land in every install and therefore in every CPack package (.deb/.rpm/.tgz).
install(FILES LICENSE THIRD_PARTY_NOTICES.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
)
install(DIRECTORY licenses/
    DESTINATION ${CMAKE_INSTALL_DOCDIR}/licenses
)
# On Windows the C++ library is an archive that nothing else comes with.
if(WIN32)
    install(FILES LICENSE THIRD_PARTY_NOTICES.md
        DESTINATION ${CMAKE_INSTALL_DOCDIR} COMPONENT dev
    )
    install(DIRECTORY licenses/
        DESTINATION ${CMAKE_INSTALL_DOCDIR}/licenses COMPONENT dev
    )
endif()

# CMake package config (find_package(spectra) support)
install(EXPORT spectraTargets
    FILE spectraTargets.cmake
    NAMESPACE spectra::
    DESTINATION ${SPECTRA_CMAKE_PACKAGE_DIR}
    COMPONENT dev
)

# Build-tree package: find_package(spectra) also works with
# -Dspectra_DIR=<build dir>, without an install step.
# Skipped with a bundled (FetchContent) SDL3: SDL writes its own build-tree
# export files (SDL3headersTargets.cmake, ...), and exporting SDL3_Headers here
# as well puts it in two build-tree export sets, which CMake rejects at
# generate time.  The installed package is unaffected.
if(SPECTRA_USE_SDL3 AND NOT SPECTRA_SDL3_FROM_SYSTEM)
    message(STATUS "Bundled SDL3: build-tree spectraTargets.cmake export disabled "
                   "(use the installed package)")
else()
    export(EXPORT spectraTargets
        FILE ${CMAKE_CURRENT_BINARY_DIR}/spectraTargets.cmake
        NAMESPACE spectra::
    )
endif()

endif() # SPECTRA_INSTALL

# Values substituted into spectraConfig.cmake so it only looks for the
# dependencies this particular build actually used.
set(SPECTRA_CONFIG_USE_EIGEN ${SPECTRA_USE_EIGEN})
set(SPECTRA_CONFIG_SYSTEM_GLFW OFF)
if(SPECTRA_USE_GLFW AND SPECTRA_GLFW_FROM_SYSTEM)
    set(SPECTRA_CONFIG_SYSTEM_GLFW ON)
endif()
set(SPECTRA_CONFIG_SYSTEM_SDL3 OFF)
if(SPECTRA_USE_SDL3 AND SPECTRA_SDL3_FROM_SYSTEM)
    set(SPECTRA_CONFIG_SYSTEM_SDL3 ON)
endif()

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/spectraConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/spectraConfig.cmake
    INSTALL_DESTINATION ${SPECTRA_CMAKE_PACKAGE_DIR}
)

# While the major version is 0, minor releases may break the API.
if(PROJECT_VERSION_MAJOR EQUAL 0)
    set(_spectra_version_compat SameMinorVersion)
else()
    set(_spectra_version_compat SameMajorVersion)
endif()
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/spectraConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY ${_spectra_version_compat}
)

if(SPECTRA_INSTALL)
    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/spectraConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/spectraConfigVersion.cmake
        DESTINATION ${SPECTRA_CMAKE_PACKAGE_DIR}
        COMPONENT dev
    )
endif()

# pkg-config file (for builds without CMake):
#   c++ main.cpp $(pkg-config --cflags --libs spectra)
set(SPECTRA_PC_REQUIRES "vulkan")
set(SPECTRA_PC_CFLAGS " -DSPECTRA_RUNTIME_MODE_${SPECTRA_RUNTIME_MODE}")
set(SPECTRA_PC_LIBS "")
set(SPECTRA_PC_LIBS_PRIVATE "")
if(SPECTRA_USE_FFMPEG)
    string(APPEND SPECTRA_PC_CFLAGS " -DSPECTRA_USE_FFMPEG")
endif()
if(SPECTRA_USE_GLFW AND NOT EMSCRIPTEN)
    string(APPEND SPECTRA_PC_CFLAGS " -DSPECTRA_USE_GLFW")
    if(SPECTRA_GLFW_FROM_SYSTEM)
        string(APPEND SPECTRA_PC_REQUIRES " glfw3")
    else()
        string(APPEND SPECTRA_PC_LIBS_PRIVATE " -L\${libdir}/spectra -lglfw3")
    endif()
endif()
if(SPECTRA_USE_SDL3)
    string(APPEND SPECTRA_PC_CFLAGS " -DSPECTRA_USE_SDL3")
    if(SPECTRA_SDL3_FROM_SYSTEM)
        string(APPEND SPECTRA_PC_REQUIRES " sdl3")
    endif()
endif()
if(SPECTRA_USE_MCAP AND SPECTRA_ZSTD_LIBRARY AND SPECTRA_ZSTD_INCLUDE_DIR)
    string(APPEND SPECTRA_PC_LIBS_PRIVATE " -lzstd")
endif()
if(SPECTRA_USE_MCAP AND SPECTRA_LZ4_LIBRARY AND SPECTRA_LZ4_INCLUDE_DIR)
    string(APPEND SPECTRA_PC_LIBS_PRIVATE " -llz4")
endif()
if(UNIX)
    string(APPEND SPECTRA_PC_LIBS_PRIVATE " -lpthread -ldl -lm")
endif()
if(NOT BUILD_SHARED_LIBS)
    # Static libraries: everything they depend on has to be on the link line.
    string(APPEND SPECTRA_PC_LIBS "${SPECTRA_PC_LIBS_PRIVATE}")
    set(SPECTRA_PC_LIBS_PRIVATE "")
endif()
# Relative to the file: CPack and `cmake --install --prefix` install to another
# prefix than the one that was configured.
file(RELATIVE_PATH SPECTRA_PC_PREFIX "/prefix/${CMAKE_INSTALL_LIBDIR}/pkgconfig" "/prefix")
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/cmake/spectra.pc.in
               ${CMAKE_CURRENT_BINARY_DIR}/spectra.pc @ONLY)
if(SPECTRA_INSTALL)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/spectra.pc
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig COMPONENT dev)
endif()

# Namespaced aliases so add_subdirectory()/FetchContent consumers can use the
# same target names as find_package(spectra) consumers.
add_library(spectra::spectra ALIAS spectra)
add_library(spectra::spectra-core ALIAS spectra-core)
if(TARGET spectra_embed)
    add_library(spectra::spectra_embed ALIAS spectra_embed)
endif()

# ─── CPack ───────────────────────────────────────────────────────────────────
set(CPACK_PACKAGE_NAME "spectra")
set(CPACK_PACKAGE_VENDOR "spectra-plot")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "GPU-accelerated scientific plotting library")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_CONTACT "danlil240")
set(CPACK_RESOURCE_FILE_LICENSE ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE)
set(CPACK_RESOURCE_FILE_README  ${CMAKE_CURRENT_SOURCE_DIR}/README.md)

# Debian
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_SECTION "science")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
# dpkg-shlibdeps looks here for the library the programs share, which no
# package names.
if(TARGET spectra_runtime)
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS_PRIVATE_DIRS ${CMAKE_CURRENT_BINARY_DIR})
endif()
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libvulkan1 (>= 1.3.204.0)")
# gzip, the default of CPack, makes the packages about half as large again.
set(CPACK_DEBIAN_COMPRESSION_TYPE "xz")
set(CPACK_RPM_COMPRESSION_TYPE "xz")
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(CPACK_STRIP_FILES ON)   # not the static libraries: CMake leaves them alone
endif()

# What spectra-dev needs: the development packages of the libraries that
# spectraConfig.cmake looks for and libspectra.a links.  SHLIBDEPS does not scan
# static libraries.  With the bundled GLFW (SPECTRA_USE_SYSTEM_GLFW=OFF,
# recommended for release packages) the GLFW symbols of libspectra.a are in the
# installed spectra::glfw archive.
set(_spectra_dev_deps "libvulkan-dev")
set(_spectra_dev_recommends)
set(SPECTRA_RPM_DEV_REQUIRES "vulkan-loader-devel")
if(SPECTRA_CONFIG_SYSTEM_GLFW)
    list(APPEND _spectra_dev_deps "libglfw3-dev")
    string(APPEND SPECTRA_RPM_DEV_REQUIRES ", glfw-devel")
endif()
if(SPECTRA_USE_EIGEN)
    list(APPEND _spectra_dev_recommends "libeigen3-dev")
endif()
# libspectra-core.a reads compressed MCAP chunks through the system zstd/lz4.
if(SPECTRA_USE_MCAP AND SPECTRA_ZSTD_LIBRARY AND SPECTRA_ZSTD_INCLUDE_DIR)
    list(APPEND _spectra_dev_deps "libzstd-dev")
    string(APPEND SPECTRA_RPM_DEV_REQUIRES ", libzstd-devel")
endif()
if(SPECTRA_USE_MCAP AND SPECTRA_LZ4_LIBRARY AND SPECTRA_LZ4_INCLUDE_DIR)
    list(APPEND _spectra_dev_deps "liblz4-dev")
    string(APPEND SPECTRA_RPM_DEV_REQUIRES ", lz4-devel")
endif()
# Read by cmake/CPackFlavors.cmake.in.
string(REPLACE ";" ", " SPECTRA_DEB_DEV_DEPENDS "${_spectra_dev_deps}")
string(REPLACE ";" ", " SPECTRA_DEB_DEV_RECOMMENDS "${_spectra_dev_recommends}")
if(SPECTRA_PKG_DISTRO_CODENAME)
    set(CPACK_DEBIAN_PACKAGE_RELEASE "1~${SPECTRA_PKG_DISTRO_CODENAME}")
endif()

# RPM
set(CPACK_RPM_PACKAGE_REQUIRES "vulkan-loader >= 1.2")
set(CPACK_RPM_PACKAGE_GROUP "Applications/Science")
set(CPACK_RPM_PACKAGE_LICENSE "MIT")
set(CPACK_RPM_FILE_NAME RPM-DEFAULT)

# Windows installer basics; cmake/CPackFlavors.cmake.in sets the names, Start
# menu entries and file associations of each package (Spectra or an add-on).
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Spectra")
set(CPACK_NSIS_URL_INFO_ABOUT "https://github.com/danlil240/Spectra")
set(CPACK_NSIS_ENABLE_UNINSTALL_BEFORE_INSTALL ON)

# `cpack` builds the Spectra package; `cpack -D SPECTRA_CPACK_FLAVOR=px4` (or
# ros) builds that add-on from the same build tree.
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/cmake/CPackFlavors.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/CPackFlavors.cmake @ONLY)
set(CPACK_PROJECT_CONFIG_FILE ${CMAKE_CURRENT_BINARY_DIR}/CPackFlavors.cmake)

# Only a top-level build owns packaging; a parent project keeps its own CPack.
if(SPECTRA_IS_TOP_LEVEL)
    include(CPack)
endif()

# ─── Packaging manifests (Homebrew / Scoop / AUR / Doxyfile version) ────────
# Regenerates packaging/* and docs/Doxyfile's PROJECT_NUMBER from version.txt
# (see tools/update_packaging.sh; the release job passes the SHA256 values).
if(SPECTRA_IS_TOP_LEVEL)
    add_custom_target(spectra_update_packaging
        COMMAND ${CMAKE_COMMAND} -DSPECTRA_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/UpdatePackaging.cmake
        COMMENT "Updating packaging manifests from version.txt"
        VERBATIM
    )
endif()

# ─── Examples ────────────────────────────────────────────────────────────────
if(SPECTRA_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

# ─── Tests ───────────────────────────────────────────────────────────────────
if(SPECTRA_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    # Packaging manifests (Homebrew/Scoop/AUR/Doxyfile) must track version.txt.
    add_test(NAME packaging_manifests_match_version
        COMMAND ${CMAKE_COMMAND} -DSPECTRA_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
                -DSPECTRA_CHECK=ON -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/UpdatePackaging.cmake)
    set_tests_properties(packaging_manifests_match_version PROPERTIES LABELS "packaging")
endif()
