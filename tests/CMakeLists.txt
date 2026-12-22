# Tests — unit tests, golden image tests, benchmarks

include(FetchContent)

# Google Test — pinned FetchContent copy, or the system package with
# SPECTRA_USE_SYSTEM_GTEST=AUTO|ON (see cmake/SpectraDependencyOptions.cmake).
set(_spectra_gtest_system FALSE)
if(NOT SPECTRA_USE_SYSTEM_GTEST STREQUAL "OFF")
    if(SPECTRA_USE_SYSTEM_GTEST STREQUAL "ON")
        find_package(GTest 1.11 CONFIG REQUIRED)
    else()
        find_package(GTest 1.11 CONFIG QUIET)
    endif()
    if(GTest_FOUND AND TARGET GTest::gtest_main)
        set(_spectra_gtest_system TRUE)
        message(STATUS "GoogleTest: using system GTest ${GTest_VERSION}")
    endif()
endif()
if(NOT _spectra_gtest_system)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG        v1.14.0  # f8d7d77c06936315286eb55f8de22cd23c188571
        GIT_SHALLOW    TRUE
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
    # Our -Werror CXXFLAGS also reach GoogleTest's own sources; newer compilers
    # (e.g. Clang 21's -Wcharacter-conversion on Ubuntu 26.04) warn inside them.
    # Keep the warnings visible but never fail the build on third-party code.
    if(NOT MSVC)
        foreach(_gt gtest gtest_main gmock gmock_main)
            if(TARGET ${_gt})
                target_compile_options(${_gt} PRIVATE -Wno-error)
            endif()
        endforeach()
    endif()
endif()

# Treat Google Test headers as system includes so third-party warnings
# are not promoted to errors by -Werror.
foreach(_gt gtest gtest_main gmock gmock_main)
    if(TARGET ${_gt})
        get_target_property(_gt_inc ${_gt} INTERFACE_INCLUDE_DIRECTORIES)
        if(_gt_inc)
            set_target_properties(${_gt} PROPERTIES
                INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_gt_inc}")
        endif()
    endif()
endforeach()

# Google Benchmark (optional)
option(SPECTRA_BUILD_BENCHMARKS "Build performance benchmarks" OFF)
if(SPECTRA_BUILD_BENCHMARKS)
    set(_spectra_benchmark_system FALSE)
    if(NOT SPECTRA_USE_SYSTEM_BENCHMARK STREQUAL "OFF")
        if(SPECTRA_USE_SYSTEM_BENCHMARK STREQUAL "ON")
            find_package(benchmark 1.6 CONFIG REQUIRED)
        else()
            find_package(benchmark 1.6 CONFIG QUIET)
        endif()
        if(benchmark_FOUND AND TARGET benchmark::benchmark_main)
            set(_spectra_benchmark_system TRUE)
        endif()
    endif()
    if(NOT _spectra_benchmark_system)
        FetchContent_Declare(
            googlebenchmark
            GIT_REPOSITORY https://github.com/google/benchmark.git
            GIT_TAG        v1.8.3  # 344117638c8ff7e239044fd0fa7085839fc03021
            GIT_SHALLOW    TRUE
        )
        set(BENCHMARK_ENABLE_TESTING OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googlebenchmark)
    endif()
endif()

# Helper function
function(add_spectra_test subdir name)
    string(REPLACE "/" "_" target_name "${subdir}_${name}")
    add_executable(${target_name} ${subdir}/${name}.cpp)
    target_link_libraries(${target_name} PRIVATE spectra GTest::gtest_main)
    target_compile_features(${target_name} PRIVATE cxx_std_20)
    # Tests need access to internal src/ headers (e.g. core/transform.hpp)
    # and shared test utilities (tests/util/)
    target_include_directories(${target_name} PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/util
        ${CMAKE_BINARY_DIR}/generated
        ${CMAKE_BINARY_DIR}/generated/flatbuffers
    )
    target_include_directories(${target_name} SYSTEM PRIVATE
        ${SPECTRA_FLATBUFFERS_INCLUDE_DIRS}
    )
    # Propagate feature flags to tests for conditional compilation
    target_compile_definitions(${target_name} PRIVATE
        $<$<BOOL:${SPECTRA_USE_FFMPEG}>:SPECTRA_USE_FFMPEG>
        $<$<BOOL:${SPECTRA_USE_WEBGPU}>:SPECTRA_USE_WEBGPU>
        SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    add_test(NAME ${target_name} COMMAND ${target_name})
endfunction()

# Unit tests — guarded by if(EXISTS) so parallel agents don't break each other's builds.
# When adding a new test, just append the name to this list.
set(SPECTRA_UNIT_TESTS
    test_transform
    test_window_png_export
    test_window_png_export_gpu
    test_window_export_extent
    test_window_quit
    test_bugfix_app_topic
    test_bugfix_core_axes
    test_axes_limit_cache
    test_axis_scale
    test_float_scan
    test_crosshair_mapping
    test_series_probe
    test_log_overlays
    test_bugfix_core_series
    test_bugfix_core_stats
    test_bugfix_daemon_agent
    test_daemon_documents
    test_set_properties
    test_set_samples
    test_daemon_refusals
    test_get_document
    test_figure_ops
    test_figure_lookup
    test_live_objects
    test_window_ops
    test_ops_touches
    test_window_undo
    test_ui_bridge
    test_dual_mode
    test_publish_pacer
    test_bugfix_data
    test_bugfix_embed
    test_bugfix_io_misc
    test_bugfix_ipc_tlv
    test_bugfix_ipc_transport
    test_bugfix_logger_eventbus
    test_bugfix_math
    test_bugfix_render_draw
    test_bugfix_render_upload_text
    test_bugfix_vulkan
    test_bugfix_r2_app_loops
    test_bugfix_r2_ipc_chunk
    test_bugfix_r2_series
    test_bugfix_r2_plugin
    test_layout
    test_subplot_layout
    test_layout_hold
    test_easing
    test_ring_buffer
    test_input
    test_series_data
    test_scatter_marker_defaults
    test_stat_fill_style
    test_command_queue
    test_decimation
    test_plot_extras
    test_filters
    test_tick_generation
    test_axes_layout_fit
    test_axis_text_style
    test_axes_format_transport
    test_series_style_transport
    test_series_visibility
    test_ui_icons
    test_svg_export
    test_pdf_export
    test_draw_list
    test_annotations
    test_resize_layout
    test_layout_manager
    test_inspector
    test_animation_controller
    test_gesture_recognizer
    test_data_interaction
    test_transition_engine
    test_theme
    test_command_registry
    test_axes_context_menu
    test_inspector_undo
    test_undo_manager
    test_ops_undo
    test_undo_memory
    test_series_transform
    test_command_palette_registry
    test_welcome_actions
    test_launch_files
    test_shortcut_manager
    test_undo_redo
    test_workspace
    test_figure_serializer
    test_doc_state
    test_doc_import
    test_doc_node_ids
    test_ipc_document
    test_native_dialog_policy
    test_file_dialog
    test_clipboard_image
    test_region_select
    test_legend_interaction
    test_legend_colorbar
    test_image_series
    test_colormap_lut
    test_legend_bounds
    test_legend_font_size
    test_figure_manager
    test_inspector_stats
    test_series_statistics
    test_box_zoom_overlay
    test_canvas_overlay_layer
    test_submenu_placement
    test_undo_property
    test_workspace_v2
    test_timeline_editor
    test_remote_playback_clock
    test_qa_stats
    test_qa_settle
    test_recording_export
    test_theme_colorblind
    test_theme_change_callback
    test_palette_resolution
    test_palette_visibility
    test_window_agent_state
    test_multiproc_snapshot
    test_python_mpl_api
    test_figure_export_gpu
    test_format_letter_colors
    test_color_source_persistence
    test_settings_store
    test_json_key
    test_r2b_followups
    test_settings_appearance
    test_theme_toggle_commands
    test_view_commands_undo
    test_glass_persistence
    test_theme_registry
    test_sequential_palette
    test_marker_actions
    test_series_removal_wiring
    test_settings_layout
    test_phase2_integration
    test_split_view
    test_dock_system
    test_plot_style
    test_style_presets
    test_offscreen_export_gpu
    test_axis_link
    test_data_transform
    test_shared_cursor
    test_keyframe_interpolator
    test_camera_animator
    test_shortcut_config
    test_shell_panel
    test_shell_panel_registry
    test_shell_dock_slot
    test_file_open_handlers
    test_native_plugin_manifest
    test_app_native_plugin_host
    test_shell_menu_bar
    test_shell_nav_rail
    test_shell_app_shell
    test_ui_shell_fixes
    test_file_model
    test_interaction_fixes
    test_view_history
    test_live_measure
    test_ui_shell_welcome_gpu
    test_context_menu_input_gpu
    test_imgui_descriptor_pool_gpu
    test_in_flight_buffers_gpu
    test_plugin_api
    test_workspace_v3
    test_layout_bindings
    test_addon_settings
    test_phase3_integration
    test_math3d
    test_3d_pipelines
    test_camera
    test_3d_camera_views
    test_scatter3d_selection_gpu
    test_axes3d_fit
    test_axes3d_render_helpers
    test_axes3d_box
    test_3d_lighting
    test_cvd_preview_gpu
    test_shape3d_first_frame
    test_shape2d_first_frame
    # test_axes3d  # Not a proper GTEST file, uses plain functions with assert
    test_series3d
    test_depth_buffer
    test_3d_integration
    test_transparency
    test_mode_transition
    test_workspace_3d
    test_3d_regression
    test_shape3d_colors
    test_translucent_mesh_sort
    test_multi_window
    test_window_manager
    test_window_file_drop
    test_glfw_platform_policy
    test_window_ui_context_builder
    test_automation_dispatch
    test_automation_security
    test_automation_json
    test_automation_figure_handlers
    test_figure_registry
    test_event_bus
    test_ipc
    test_ipc_flatbuffers
    test_session_graph
    test_process_manager
    test_animation_tick_gate
    test_fps_badge
    test_easy_api
    test_plot_annotations
    test_knob_manager
    test_python_ipc
    test_cross_codec
    test_text_renderer
    test_text_fit
    test_label_layout
    test_mathtext
    test_overlay_text_fit
    test_font_fallback
    test_eigen_support
    test_csv_loader
    test_csv_plot
    test_ulog_reader
    test_log_readers
    test_log_browser_panel
    test_px4_log_file_view
    test_data_sidebar
    test_mavlink_live
    test_series_stats
    test_bar_layout
    test_double_precision_data
    test_gpu_command_list
    test_series_draws
    test_figure_decoration
    test_axes3d_draws
    test_plot_view
    test_series_clipboard
    test_series_ops
    test_y_axis_ops
    test_plot_kind
    test_dock_arrange
    test_clipboard_export
    test_series_reorder
    test_data_editor
    test_embed_surface
    test_easy_embed
    test_ultra_zoom_precision
    test_figure_view_model
    test_axes_view_model
    test_series_view_model
    test_plugin_transforms
    test_plugin_overlays
    test_plugin_version_negotiation
    test_plugin_export
    test_export_csv_plugin
    test_plugin_export_command
    test_plugin_data_source
    test_data_source_topics
    test_topic_bridges
    test_plugin_integration
    test_plugin_unload_cleanup
    test_plugin_concurrent
    test_series_anim_callback
    test_plugin_series_type
    test_custom_series_render
    test_custom_series_gpu
    test_plugin_guard
    test_plugin_diagnostics
    test_plugin_manifest
    test_column
    test_series_columns
    test_double_samples
    test_mapped_file
    test_minmax_levels
    test_chunked_series
    test_chunked_autoscale
    test_pending_series_data
    test_series_thread_safe
    test_accessibility
    test_workspace_autosave
    test_accessible_summary
    test_webgpu_backend
    test_render_unsupported_series
    test_expression_eval
    test_expression_engine
    test_expression_functions
    test_spectrum_figure
    test_px4_log_plots
    test_visual_correctness
    test_logger_defaults
    test_config_paths
    test_runtime_robustness
    test_app_init_failure
    test_export_viewport
    test_pixel_scale
    test_headless_export_text
    test_framebuffer_contrast
    test_colormap_alpha_gpu
    test_line_geometry
    test_line_rendering_gpu
    test_text_scaling
    test_window_defaults
    test_text_annotation_ipc
    test_text_annotation_persist
    test_window_placement
    test_tab_title_fit
    test_embed_annotations_c
)

# Mock transform plugin — shared library loaded by test_plugin_transforms
add_library(mock_transform_plugin SHARED unit/mock_transform_plugin.cpp)
target_include_directories(mock_transform_plugin PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)
target_compile_features(mock_transform_plugin PRIVATE cxx_std_20)
target_link_libraries(mock_transform_plugin PRIVATE spectra)
set_target_properties(mock_transform_plugin PROPERTIES PREFIX "")

# Mock overlay plugin — shared library loaded by test_plugin_overlays
add_library(mock_overlay_plugin SHARED unit/mock_overlay_plugin.cpp)
target_include_directories(mock_overlay_plugin PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_BINARY_DIR}/generated
)
target_compile_features(mock_overlay_plugin PRIVATE cxx_std_20)
if(WIN32)
    # Windows requires all symbols resolved at link time.
    # SPECTRA_PLUGIN_API (__declspec(dllexport)) ensures the entry points are
    # visible to GetProcAddress.
    target_link_libraries(mock_overlay_plugin PRIVATE spectra)
else()
    # On Unix, do NOT link spectra — the plugin resolves C ABI symbols from the
    # host at dlopen time.  Linking the static lib duplicates symbols, causing
    # macOS and ASan failures where the plugin's copy of OverlayRegistry methods
    # operates on the test's object with incompatible internal state.
    if(APPLE)
        target_link_options(mock_overlay_plugin PRIVATE -undefined dynamic_lookup)
    else()
        target_link_options(mock_overlay_plugin PRIVATE "LINKER:--allow-shlib-undefined")
    endif()
endif()
set_target_properties(mock_overlay_plugin PROPERTIES PREFIX "")

# Mock version-specific plugins for A3 version negotiation tests
foreach(_mock_ver v1_0 v1_1 v1_99)
    add_library(mock_plugin_${_mock_ver} SHARED unit/mock_plugin_${_mock_ver}.cpp)
    target_include_directories(mock_plugin_${_mock_ver} PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_BINARY_DIR}/generated
    )
    target_compile_features(mock_plugin_${_mock_ver} PRIVATE cxx_std_20)
    target_link_libraries(mock_plugin_${_mock_ver} PRIVATE spectra)
    set_target_properties(mock_plugin_${_mock_ver} PROPERTIES PREFIX "")
endforeach()

# Mock integration plugin — shared library loaded by test_plugin_integration
add_library(mock_integration_plugin SHARED unit/mock_integration_plugin.cpp)
target_include_directories(mock_integration_plugin PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)
target_compile_features(mock_integration_plugin PRIVATE cxx_std_20)
target_link_libraries(mock_integration_plugin PRIVATE spectra)
set_target_properties(mock_integration_plugin PROPERTIES PREFIX "")

# Mock plugin that registers every extension kind and never unregisters —
# loaded by test_plugin_unload_cleanup
add_library(mock_leaky_plugin SHARED unit/mock_leaky_plugin.cpp)
target_include_directories(mock_leaky_plugin PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)
target_compile_features(mock_leaky_plugin PRIVATE cxx_std_20)
if(WIN32)
    target_link_libraries(mock_leaky_plugin PRIVATE spectra)
else()
    # Same as mock_overlay_plugin: resolve the C ABI from the host at dlopen
    # time.  Linking the static lib duplicates globals (ASan odr-violation).
    if(APPLE)
        target_link_options(mock_leaky_plugin PRIVATE -undefined dynamic_lookup)
    else()
        target_link_options(mock_leaky_plugin PRIVATE "LINKER:--allow-shlib-undefined")
    endif()
endif()
set_target_properties(mock_leaky_plugin PROPERTIES PREFIX "")

# Tiny counting plug-in (custom series type + transform) for the whole-lifetime
# test: load -> use -> disable -> unload -> reload -> shutdown while loaded.
# CPU-only, so it also runs on the Windows CI job (as a .dll).
add_library(mock_lifecycle_plugin SHARED unit/mock_lifecycle_plugin.cpp)
target_include_directories(mock_lifecycle_plugin PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)
target_compile_features(mock_lifecycle_plugin PRIVATE cxx_std_20)
if(WIN32)
    target_link_libraries(mock_lifecycle_plugin PRIVATE spectra)
elseif(APPLE)
    target_link_options(mock_lifecycle_plugin PRIVATE -undefined dynamic_lookup)
else()
    target_link_options(mock_lifecycle_plugin PRIVATE "LINKER:--allow-shlib-undefined")
endif()
set_target_properties(mock_lifecycle_plugin PROPERTIES PREFIX "")

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_plugin_lifecycle.cpp)
    add_spectra_test(unit test_plugin_lifecycle)
    target_compile_definitions(unit_test_plugin_lifecycle PRIVATE
        SPECTRA_MOCK_LIFECYCLE_PLUGIN_PATH="$<TARGET_FILE:mock_lifecycle_plugin>"
    )
    target_link_libraries(unit_test_plugin_lifecycle PRIVATE ${CMAKE_DL_LIBS})
    add_dependencies(unit_test_plugin_lifecycle mock_lifecycle_plugin)
    if(NOT WIN32)
        # The plug-in resolves the C ABI from the test executable.
        target_link_options(unit_test_plugin_lifecycle PRIVATE -rdynamic)
    endif()
endif()

# C plugin (API 2.3) that adds a panel and a menu item: loaded by
# test_plugin_panels.  It reads IMGUI_VERSION_NUM from imgui.h only.
if(DEFINED imgui_SOURCE_DIR)
    add_library(mock_panel_plugin SHARED unit/mock_panel_plugin.cpp)
    target_include_directories(mock_panel_plugin PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_BINARY_DIR}/generated
    )
    target_include_directories(mock_panel_plugin SYSTEM PRIVATE ${imgui_SOURCE_DIR})
    target_compile_features(mock_panel_plugin PRIVATE cxx_std_20)
    if(WIN32)
        target_link_libraries(mock_panel_plugin PRIVATE spectra)
    elseif(APPLE)
        target_link_options(mock_panel_plugin PRIVATE -undefined dynamic_lookup)
    else()
        target_link_options(mock_panel_plugin PRIVATE "LINKER:--allow-shlib-undefined")
    endif()
    set_target_properties(mock_panel_plugin PROPERTIES PREFIX "")

    add_spectra_test(unit test_plugin_panels)
    target_include_directories(unit_test_plugin_panels SYSTEM PRIVATE ${imgui_SOURCE_DIR})
    target_compile_definitions(unit_test_plugin_panels PRIVATE
        SPECTRA_MOCK_PANEL_PLUGIN_PATH="$<TARGET_FILE:mock_panel_plugin>"
    )
    target_link_libraries(unit_test_plugin_panels PRIVATE ${CMAKE_DL_LIBS})
    add_dependencies(unit_test_plugin_panels mock_panel_plugin)
    if(TARGET panel_hello)
        target_compile_definitions(unit_test_plugin_panels PRIVATE
            SPECTRA_EXAMPLE_PLUGIN_PANEL_HELLO_PATH="$<TARGET_FILE:panel_hello>"
        )
        add_dependencies(unit_test_plugin_panels panel_hello)
    endif()
    if(NOT WIN32)
        # The plugin resolves the C ABI from the test executable.
        target_link_options(unit_test_plugin_panels PRIVATE -rdynamic)
    endif()
    if(UNIX AND NOT APPLE)
        # Its own hidden copy of the registry, unloadable (no GNU unique
        # symbols): what a plugin with a static Spectra runs on Windows.
        add_library(mock_own_ui_registry MODULE
            unit/mock_own_ui_registry.cpp
            ${CMAKE_SOURCE_DIR}/src/ui/workspace/plugin_ui_registry.cpp)
        spectra_native_plugin_usage(mock_own_ui_registry)
        set_target_properties(mock_own_ui_registry PROPERTIES
            PREFIX "lib" CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            target_compile_options(mock_own_ui_registry PRIVATE -fno-gnu-unique)
        endif()
        target_compile_definitions(unit_test_plugin_panels PRIVATE
            SPECTRA_MOCK_OWN_UI_REGISTRY_PATH="$<TARGET_FILE:mock_own_ui_registry>")
        add_dependencies(unit_test_plugin_panels mock_own_ui_registry)
    endif()
endif()

# Second, independent build of the same plug-in with non-colliding names
# ("MockLeakyPluginB", "LeakyShiftB" = +10, ...) — loaded next to
# mock_leaky_plugin by test_plugin_concurrent.
add_library(mock_leaky_plugin_b SHARED unit/mock_leaky_plugin.cpp)
target_include_directories(mock_leaky_plugin_b PRIVATE
    ${CMAKE_SOURCE_DIR}/src
    ${CMAKE_BINARY_DIR}/generated
)
target_compile_features(mock_leaky_plugin_b PRIVATE cxx_std_20)
target_compile_definitions(mock_leaky_plugin_b PRIVATE
    MOCK_LEAKY_TAG="B"
    MOCK_LEAKY_SHIFT=10.0f
)
if(WIN32)
    target_link_libraries(mock_leaky_plugin_b PRIVATE spectra)
else()
    if(APPLE)
        target_link_options(mock_leaky_plugin_b PRIVATE -undefined dynamic_lookup)
    else()
        target_link_options(mock_leaky_plugin_b PRIVATE "LINKER:--allow-shlib-undefined")
    endif()
endif()
set_target_properties(mock_leaky_plugin_b PROPERTIES PREFIX "")

# Tests that require a GPU/display (Vulkan + GLFW window)
set(SPECTRA_GPU_TESTS
    test_automation_figure_handlers
    test_bugfix_embed
    test_3d_pipelines
    test_depth_buffer
    test_3d_integration
    test_transparency
    test_mode_transition
    test_workspace_3d
    test_3d_regression
    test_shape3d_colors
    test_translucent_mesh_sort
    test_multi_window
    test_window_manager
    test_figure_registry
    test_easy_api
    test_phase2_integration
    test_phase3_integration
    test_text_renderer
    test_embed_surface
    test_easy_embed
    test_headless_export_text
    test_framebuffer_contrast
    test_colormap_alpha_gpu
    test_line_rendering_gpu
    test_text_scaling
    test_shape3d_first_frame
    test_shape2d_first_frame
    test_custom_series_gpu
    test_scatter3d_selection_gpu
    test_3d_lighting
    test_cvd_preview_gpu
    test_embed_annotations_c
    test_ui_shell_welcome_gpu
    test_context_menu_input_gpu
    test_imgui_descriptor_pool_gpu
    test_in_flight_buffers_gpu
    test_window_export_extent
    test_window_quit
    test_figure_export_gpu
    test_offscreen_export_gpu
    test_window_png_export_gpu
)

foreach(_test ${SPECTRA_UNIT_TESTS})
    # Eigen tests require SPECTRA_USE_EIGEN
    if(_test STREQUAL "test_eigen_support" AND NOT SPECTRA_USE_EIGEN)
        continue()
    endif()
    # The backend's message handlers on socket pairs (POSIX), built with spectra-backend.
    if(_test MATCHES "^test_(daemon_refusals|publish_pacer|get_document)$" AND (WIN32 OR NOT TARGET spectra-backend))
        continue()
    endif()
    # test_multi_window provides its own main() to avoid multi-VkInstance teardown
    # crash on NVIDIA — handled in the dedicated block below this loop.
    if(_test STREQUAL "test_multi_window")
        continue()
    endif()
    # The log browser panel, the data sidebar and the Export dialog back end are part of the ImGui UI.
    if(_test MATCHES "^test_(log_browser_panel|px4_log_file_view|data_sidebar|offscreen_export_gpu)$" AND NOT DEFINED imgui_SOURCE_DIR)
        continue()
    endif()
    # Tests of the PX4 add-on (spectra_px4), not of core Spectra.
    set(_px4_addon_test FALSE)
    if(_test MATCHES "^test_(mavlink_live|px4_log_plots|px4_log_file_view)$")
        if(NOT TARGET spectra_px4)
            continue()
        endif()
        set(_px4_addon_test TRUE)
    endif()
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/${_test}.cpp)
        add_spectra_test(unit ${_test})
        if(_px4_addon_test)
            target_link_libraries(unit_${_test} PRIVATE spectra_px4)
            set_tests_properties(unit_${_test} PROPERTIES LABELS "px4")
        endif()
        # MCAP fixtures are written with the vendored foxglove/mcap writer.
        if(_test MATCHES "^test_log_(readers|browser_panel)$" AND SPECTRA_USE_MCAP)
            target_include_directories(unit_${_test} SYSTEM PRIVATE
                ${SPECTRA_MCAP_INCLUDE_DIR} ${SPECTRA_MCAP_SYSTEM_INCLUDE_DIRS})
            target_compile_definitions(unit_${_test} PRIVATE ${SPECTRA_MCAP_DEFINITIONS})
        endif()
        # Tag GPU-dependent tests so they can be excluded with -LE gpu
        if(_test IN_LIST SPECTRA_GPU_TESTS)
            set_tests_properties(unit_${_test} PROPERTIES
                LABELS "gpu"
                RESOURCE_LOCK gpu)
        endif()
        # Decodes the exported PNGs.
        if(_test STREQUAL "test_offscreen_export_gpu")
            target_include_directories(unit_${_test} SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/third_party/stb)
        endif()
        # The backend's REQ_EXPORT_FIGURE renderer lives with spectra-backend, not the library.
        if(_test MATCHES "^test_(python_mpl_api|figure_export_gpu)$")
            target_sources(unit_${_test} PRIVATE ${CMAKE_SOURCE_DIR}/src/daemon/figure_export.cpp)
        endif()
        # The backend's message handlers (spectra-backend without its main()).
        if(_test MATCHES "^test_(daemon_refusals|publish_pacer|get_document)$")
            # Single-threaded socket tests: a send that blocks fails, never hangs CI.
            set_tests_properties(unit_${_test} PROPERTIES TIMEOUT 120)
            target_sources(unit_${_test} PRIVATE
                ${CMAKE_SOURCE_DIR}/src/daemon/daemon_server.cpp
                ${CMAKE_SOURCE_DIR}/src/daemon/agent_message_handler.cpp
                ${CMAKE_SOURCE_DIR}/src/daemon/python_message_handler.cpp
                ${CMAKE_SOURCE_DIR}/src/daemon/topic_message_handler.cpp
                ${CMAKE_SOURCE_DIR}/src/daemon/figure_export.cpp)
            target_include_directories(unit_${_test} PRIVATE
                ${CMAKE_BINARY_DIR}/generated ${CMAKE_BINARY_DIR}/generated/flatbuffers)
            target_include_directories(unit_${_test} SYSTEM PRIVATE ${SPECTRA_FLATBUFFERS_INCLUDE_DIRS})
            add_dependencies(unit_${_test} spectra_flatbuffers_gen)
        endif()
        # Link Eigen3 for Eigen-specific tests
        if(_test STREQUAL "test_eigen_support" AND SPECTRA_USE_EIGEN)
            target_link_libraries(unit_${_test} PRIVATE Eigen3::Eigen)
        endif()
        # Hover round trip drives DataInteraction (and legend_bounds draws the
        # interactive legend, crosshair_mapping the linked crosshair), which needs an
        # ImGui context; test_theme checks the ImGui palette apply_to_imgui() writes
        # during a theme transition; settings_layout drives the Settings modal;
        # font_fallback checks ImGui decodes code points above U+FFFF;
        # window_ops checks a data tip goes with a series a live op removes.
        if(_test MATCHES "^test_(crosshair_mapping|series_probe|log_overlays|log_browser_panel|px4_log_file_view|data_sidebar|double_precision_data|data_interaction|legend_bounds|canvas_overlay_layer|submenu_placement|legend_font_size|inspector|overlay_text_fit|settings_layout|theme|font_fallback|marker_actions|window_ops|ui_bridge)$" AND DEFINED imgui_SOURCE_DIR)
            target_include_directories(unit_${_test} SYSTEM PRIVATE ${imgui_SOURCE_DIR})
        endif()
        # UI shell follow-ups draw tooltip / status bar into a bare ImGui context.
        if(_test MATCHES "^test_(ui_shell_fixes|ui_shell_welcome_gpu|context_menu_input_gpu|imgui_descriptor_pool_gpu|shell_dock_slot)$" AND DEFINED imgui_SOURCE_DIR)
            target_include_directories(unit_${_test} SYSTEM PRIVATE ${imgui_SOURCE_DIR})
        endif()
        # The resize case drives the GLFW window directly; glfw is PRIVATE to
        # the spectra target, so link it here for GLFW/glfw3.h.
        if(_test STREQUAL "test_window_export_extent" AND SPECTRA_USE_GLFW
           AND DEFINED _spectra_glfw_link)
            target_link_libraries(unit_${_test} PRIVATE ${_spectra_glfw_link})
        endif()
        # CSV writer shared with the export_csv example plugin (header-only)
        if(_test STREQUAL "test_export_csv_plugin")
            target_include_directories(unit_${_test} PRIVATE
                ${CMAKE_SOURCE_DIR}/examples/plugins
                ${CMAKE_SOURCE_DIR}/src)
            if(TARGET export_csv AND NOT WIN32)
                target_compile_definitions(unit_${_test} PRIVATE
                    SPECTRA_EXPORT_CSV_PLUGIN_PATH="$<TARGET_FILE:export_csv>")
                target_link_libraries(unit_${_test} PRIVATE ${CMAKE_DL_LIBS})
                add_dependencies(unit_${_test} export_csv)
            endif()
        endif()
        # Pass mock plugin path to transform plugin tests
        if(_test STREQUAL "test_plugin_transforms")
            target_compile_definitions(unit_${_test} PRIVATE
                SPECTRA_MOCK_TRANSFORM_PLUGIN_PATH="$<TARGET_FILE:mock_transform_plugin>"
            )
            add_dependencies(unit_${_test} mock_transform_plugin)
        endif()
        # Pass mock overlay plugin path to overlay plugin tests
        if(_test STREQUAL "test_plugin_overlays")
            target_compile_definitions(unit_${_test} PRIVATE
                SPECTRA_MOCK_OVERLAY_PLUGIN_PATH="$<TARGET_FILE:mock_overlay_plugin>"
            )
            add_dependencies(unit_${_test} mock_overlay_plugin)
            # Export symbols so the dlopen'd plugin can resolve C ABI functions
            # from the test executable instead of carrying its own copy.
            if(NOT WIN32)
                target_link_options(unit_${_test} PRIVATE -rdynamic)
            endif()
        endif()
        # Pass mock version plugin paths to version negotiation tests
        if(_test STREQUAL "test_plugin_version_negotiation")
            target_compile_definitions(unit_${_test} PRIVATE
                SPECTRA_MOCK_PLUGIN_V1_0_PATH="$<TARGET_FILE:mock_plugin_v1_0>"
                SPECTRA_MOCK_PLUGIN_V1_1_PATH="$<TARGET_FILE:mock_plugin_v1_1>"
                SPECTRA_MOCK_PLUGIN_V1_99_PATH="$<TARGET_FILE:mock_plugin_v1_99>"
            )
            add_dependencies(unit_${_test} mock_plugin_v1_0 mock_plugin_v1_1 mock_plugin_v1_99)
        endif()
        if(_test STREQUAL "test_plugin_unload_cleanup")
            target_compile_definitions(unit_${_test} PRIVATE
                SPECTRA_MOCK_LEAKY_PLUGIN_PATH="$<TARGET_FILE:mock_leaky_plugin>"
            )
            target_link_libraries(unit_${_test} PRIVATE ${CMAKE_DL_LIBS})
            add_dependencies(unit_${_test} mock_leaky_plugin)
            # Export the host's C ABI symbols so the plug-in binds to the test's
            # copies instead of the static spectra copy linked into it.
            if(NOT WIN32)
                target_link_options(unit_${_test} PRIVATE -rdynamic)
            endif()
        endif()
        if(_test STREQUAL "test_plugin_concurrent")
            target_compile_definitions(unit_${_test} PRIVATE
                SPECTRA_MOCK_LEAKY_PLUGIN_PATH="$<TARGET_FILE:mock_leaky_plugin>"
                SPECTRA_MOCK_LEAKY_PLUGIN_B_PATH="$<TARGET_FILE:mock_leaky_plugin_b>"
            )
            target_link_libraries(unit_${_test} PRIVATE ${CMAKE_DL_LIBS})
            add_dependencies(unit_${_test} mock_leaky_plugin mock_leaky_plugin_b)
            if(NOT WIN32)
                target_link_options(unit_${_test} PRIVATE -rdynamic)
            endif()
        endif()
        if(_test STREQUAL "test_plugin_integration")
            target_compile_definitions(unit_${_test} PRIVATE
                SPECTRA_MOCK_INTEGRATION_PLUGIN_PATH="$<TARGET_FILE:mock_integration_plugin>"
            )
            add_dependencies(unit_${_test} mock_integration_plugin)
        endif()
        # WebGPU test: depend on WGSL shader generation (always available when
        # the wgsl source dir exists, regardless of SPECTRA_USE_WEBGPU).
        if(_test STREQUAL "test_webgpu_backend" AND TARGET spectra_wgsl_shaders)
            add_dependencies(unit_${_test} spectra_wgsl_shaders)
        endif()
        # Decodes the exported PNGs with the bundled stb_image (svg_export: parses
        # the embedded font subset with stb_truetype).
        if(_test MATCHES "^test_(headless_export_text|framebuffer_contrast|line_rendering_gpu|text_scaling|shape3d_first_frame|shape2d_first_frame|scatter3d_selection_gpu|window_export_extent|svg_export|pdf_export|image_series|colormap_alpha_gpu)$")
            target_include_directories(unit_${_test} SYSTEM PRIVATE
                ${CMAKE_SOURCE_DIR}/third_party/stb)
        endif()
        # Loads the series_heatmap example plugin into a headless App and
        # decodes the exported PNG with the bundled stb_image.
        if(_test STREQUAL "test_custom_series_gpu")
            target_include_directories(unit_${_test} SYSTEM PRIVATE
                ${CMAKE_SOURCE_DIR}/third_party/stb)
            if(TARGET series_heatmap)
                target_compile_definitions(unit_${_test} PRIVATE
                    SPECTRA_HEATMAP_PLUGIN_PATH="$<TARGET_FILE:series_heatmap>"
                )
                add_dependencies(unit_${_test} series_heatmap)
            endif()
            # Export symbols so the dlopen'd plugin can resolve C ABI functions
            # from the test executable instead of carrying its own copy.
            if(NOT WIN32)
                target_link_options(unit_${_test} PRIVATE -rdynamic)
            endif()
        endif()
    endif()
endforeach()

# Shipped example plug-ins (examples/plugins/) loaded through the real PluginManager.
# Only available when the examples are built; needs no GPU.
if(TARGET transform_smooth AND TARGET overlay_crosshair AND TARGET export_csv
   AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_example_plugins.cpp)
    add_spectra_test(unit test_example_plugins)
    target_compile_definitions(unit_test_example_plugins PRIVATE
        SPECTRA_EXAMPLE_PLUGIN_TRANSFORM_SMOOTH_PATH="$<TARGET_FILE:transform_smooth>"
        SPECTRA_EXAMPLE_PLUGIN_OVERLAY_CROSSHAIR_PATH="$<TARGET_FILE:overlay_crosshair>"
        SPECTRA_EXAMPLE_PLUGIN_EXPORT_CSV_PATH="$<TARGET_FILE:export_csv>"
    )
    add_dependencies(unit_test_example_plugins transform_smooth overlay_crosshair export_csv)
    # The heatmap series plug-in needs glslang for its shaders; optional here.
    if(TARGET series_heatmap)
        target_compile_definitions(unit_test_example_plugins PRIVATE
            SPECTRA_EXAMPLE_PLUGIN_SERIES_HEATMAP_PATH="$<TARGET_FILE:series_heatmap>"
        )
        add_dependencies(unit_test_example_plugins series_heatmap)
    endif()
    # Export the host's C ABI symbols so the plug-ins bind to the test's copies
    # instead of the static spectra copy linked into each plug-in.  Windows has
    # no equivalent (each DLL keeps its own copy); the fixture destroys the
    # registries before unloading so the plug-in's std::function code is still
    # mapped when it runs.
    if(NOT WIN32)
        target_link_options(unit_test_example_plugins PRIVATE -rdynamic)
    endif()
endif()

# Real App teardown (headless and windowed) with the shipped example plug-ins
# and the mock that registers commands/undo left loaded (QA S3-P03).
if(TARGET series_heatmap AND TARGET transform_smooth AND TARGET overlay_crosshair
   AND TARGET export_csv AND TARGET mock_leaky_plugin AND NOT WIN32
   AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_plugin_app_shutdown.cpp)
    add_spectra_test(unit test_plugin_app_shutdown)
    set_tests_properties(unit_test_plugin_app_shutdown PROPERTIES
        LABELS "gpu"
        RESOURCE_LOCK gpu)
    target_compile_definitions(unit_test_plugin_app_shutdown PRIVATE
        SPECTRA_HEATMAP_PLUGIN_PATH="$<TARGET_FILE:series_heatmap>"
        SPECTRA_TRANSFORM_SMOOTH_PLUGIN_PATH="$<TARGET_FILE:transform_smooth>"
        SPECTRA_OVERLAY_CROSSHAIR_PLUGIN_PATH="$<TARGET_FILE:overlay_crosshair>"
        SPECTRA_EXPORT_CSV_PLUGIN_PATH="$<TARGET_FILE:export_csv>"
        SPECTRA_MOCK_LEAKY_PLUGIN_PATH="$<TARGET_FILE:mock_leaky_plugin>"
    )
    add_dependencies(unit_test_plugin_app_shutdown
        series_heatmap transform_smooth overlay_crosshair export_csv mock_leaky_plugin)
    # The plug-ins bind to the test executable's copy of the C ABI.
    target_link_options(unit_test_plugin_app_shutdown PRIVATE -rdynamic)
endif()

# test_multi_window uses a custom main() to avoid multi-VkInstance teardown crash on NVIDIA.
# (Same root cause as the 3D golden test SIGSEGV: the driver crashes when multiple
# VkInstance objects are destroyed sequentially in one process.)
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_multi_window.cpp)
    add_executable(unit_test_multi_window unit/test_multi_window.cpp)
    target_link_libraries(unit_test_multi_window PRIVATE spectra GTest::gtest)
    target_compile_features(unit_test_multi_window PRIVATE cxx_std_20)
    target_include_directories(unit_test_multi_window PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/util
        ${CMAKE_BINARY_DIR}/generated
        ${CMAKE_BINARY_DIR}/generated/flatbuffers
    )
    target_include_directories(unit_test_multi_window SYSTEM PRIVATE
        ${SPECTRA_FLATBUFFERS_INCLUDE_DIRS}
    )
    target_compile_definitions(unit_test_multi_window PRIVATE
        $<$<BOOL:${SPECTRA_USE_FFMPEG}>:SPECTRA_USE_FFMPEG>
        $<$<BOOL:${SPECTRA_USE_WEBGPU}>:SPECTRA_USE_WEBGPU>
        SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    add_test(NAME unit_test_multi_window COMMAND unit_test_multi_window)
    set_tests_properties(unit_test_multi_window PROPERTIES
        LABELS "gpu"
        RESOURCE_LOCK gpu)
endif()

# Windowed UI state (timeline playback, figure detach): runs under xvfb-run when
# available so the windowed cases get an X display; they skip without one.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_windowed_ui_state.cpp AND SPECTRA_USE_IMGUI)
    add_spectra_test(unit test_windowed_ui_state)
    # The automation click case reads the open popup from the ImGui context.
    if(DEFINED imgui_SOURCE_DIR)
        target_include_directories(unit_test_windowed_ui_state SYSTEM PRIVATE ${imgui_SOURCE_DIR})
    endif()
    find_program(SPECTRA_XVFB_RUN xvfb-run)
    if(SPECTRA_XVFB_RUN AND NOT WIN32)
        add_test(NAME unit_test_windowed_ui_state_xvfb
            COMMAND ${SPECTRA_XVFB_RUN} -a $<TARGET_FILE:unit_test_windowed_ui_state>)
        set_tests_properties(unit_test_windowed_ui_state_xvfb PROPERTIES
            LABELS "gpu"
            RESOURCE_LOCK gpu)
    endif()
    set_tests_properties(unit_test_windowed_ui_state PROPERTIES
        LABELS "gpu"
        RESOURCE_LOCK gpu)
endif()

# OS file drop through the GLFW drop callback of a real window (CSV opens as
# data).  Needs a display + Vulkan: xvfb-run when available; skips otherwise.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_window_file_drop_glfw.cpp AND SPECTRA_USE_IMGUI
   AND SPECTRA_USE_GLFW AND DEFINED _spectra_glfw_link)
    add_spectra_test(unit test_window_file_drop_glfw)
    target_link_libraries(unit_test_window_file_drop_glfw PRIVATE ${_spectra_glfw_link})
    if(DEFINED imgui_SOURCE_DIR)
        target_include_directories(unit_test_window_file_drop_glfw SYSTEM PRIVATE
            ${imgui_SOURCE_DIR})
    endif()
    find_program(SPECTRA_XVFB_RUN xvfb-run)
    if(SPECTRA_XVFB_RUN AND NOT WIN32)
        add_test(NAME unit_test_window_file_drop_glfw_xvfb
            COMMAND ${SPECTRA_XVFB_RUN} -a $<TARGET_FILE:unit_test_window_file_drop_glfw>)
        set_tests_properties(unit_test_window_file_drop_glfw_xvfb PROPERTIES
            LABELS "gpu"
            RESOURCE_LOCK gpu)
    endif()
    set_tests_properties(unit_test_window_file_drop_glfw PROPERTIES
        LABELS "gpu"
        RESOURCE_LOCK gpu)
endif()

# Large text on the X11 clipboard (INCR), read back the way Tk does.  Needs an
# X display: xvfb-run when available; skips otherwise.
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_x11_clipboard.cpp AND SPECTRA_USE_GLFW
   AND DEFINED _spectra_glfw_link AND UNIX AND NOT APPLE AND NOT EMSCRIPTEN)
    find_package(X11 QUIET)
    add_spectra_test(unit test_x11_clipboard)
    target_link_libraries(unit_test_x11_clipboard PRIVATE ${_spectra_glfw_link})
    if(X11_FOUND)
        target_link_libraries(unit_test_x11_clipboard PRIVATE X11::X11)
        target_compile_definitions(unit_test_x11_clipboard PRIVATE SPECTRA_TEST_HAS_X11)
    endif()
    # The CLIPBOARD selection is shared by everything on the display, and
    # parallel `xvfb-run -a` can race for one display number: run these alone,
    # like the other windowed tests.
    set_tests_properties(unit_test_x11_clipboard PROPERTIES RESOURCE_LOCK gpu TIMEOUT 120)
    find_program(SPECTRA_XVFB_RUN xvfb-run)
    if(SPECTRA_XVFB_RUN)
        add_test(NAME unit_test_x11_clipboard_xvfb
            COMMAND ${SPECTRA_XVFB_RUN} -a $<TARGET_FILE:unit_test_x11_clipboard>)
        set_tests_properties(unit_test_x11_clipboard_xvfb PROPERTIES
            RESOURCE_LOCK gpu
            TIMEOUT 120)
    endif()
endif()

# Same, through SDL3's SDL_EVENT_DROP_FILE (SDL3 builds only).
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_window_file_drop_sdl3.cpp AND SPECTRA_USE_IMGUI
   AND SPECTRA_USE_SDL3 AND DEFINED SPECTRA_SDL3_TARGET)
    add_spectra_test(unit test_window_file_drop_sdl3)
    target_link_libraries(unit_test_window_file_drop_sdl3 PRIVATE ${SPECTRA_SDL3_TARGET})
    if(DEFINED imgui_SOURCE_DIR)
        target_include_directories(unit_test_window_file_drop_sdl3 SYSTEM PRIVATE
            ${imgui_SOURCE_DIR})
    endif()
    find_program(SPECTRA_XVFB_RUN xvfb-run)
    if(SPECTRA_XVFB_RUN AND NOT WIN32)
        add_test(NAME unit_test_window_file_drop_sdl3_xvfb
            COMMAND ${SPECTRA_XVFB_RUN} -a $<TARGET_FILE:unit_test_window_file_drop_sdl3>)
        set_tests_properties(unit_test_window_file_drop_sdl3_xvfb PROPERTIES
            LABELS "gpu"
            RESOURCE_LOCK gpu)
    endif()
    set_tests_properties(unit_test_window_file_drop_sdl3 PROPERTIES
        LABELS "gpu"
        RESOURCE_LOCK gpu)
endif()

# Qt embed demo smoke tests: launch each demo under an X display (xvfb-run when
# DISPLAY is unset) and check it survives its first frames.
foreach(qt_demo qt_embed_demo qt_multi_canvas_demo)
    if(TARGET ${qt_demo})
        add_test(NAME smoke_${qt_demo}
            COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/smoke/qt_demo_smoke.sh $<TARGET_FILE:${qt_demo}>)
        set_tests_properties(smoke_${qt_demo} PROPERTIES
            LABELS "gpu;qt"
            RESOURCE_LOCK gpu
            SKIP_RETURN_CODE 77
            TIMEOUT 60)
    endif()
endforeach()

# Qt palette from the Spectra theme: pure colour conversion, no display needed.
if(TARGET spectra_qt_adapter)
    add_executable(unit_test_qt_theme unit/test_qt_theme.cpp)
    target_link_libraries(unit_test_qt_theme PRIVATE spectra_qt_adapter GTest::gtest_main)
    target_compile_features(unit_test_qt_theme PRIVATE cxx_std_20)
    target_include_directories(unit_test_qt_theme PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_BINARY_DIR}/generated
    )
    add_test(NAME unit_test_qt_theme COMMAND unit_test_qt_theme)
    set_tests_properties(unit_test_qt_theme PROPERTIES LABELS "qt")
endif()

# QtRuntime startup theme: needs an X display with Vulkan (xvfb-run + lavapipe).
if(TARGET spectra_qt_adapter)
    add_executable(unit_test_qt_runtime_theme unit/test_qt_runtime_theme.cpp)
    target_link_libraries(unit_test_qt_runtime_theme PRIVATE spectra_qt_adapter GTest::gtest)
    target_compile_features(unit_test_qt_runtime_theme PRIVATE cxx_std_20)
    target_include_directories(unit_test_qt_runtime_theme PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_BINARY_DIR}/generated
    )
    # Run under xvfb-run when available so the test works without a display; the binary
    # exits 77 (skip) when no display can be found.
    find_program(SPECTRA_XVFB_RUN xvfb-run)
    if(SPECTRA_XVFB_RUN)
        add_test(NAME unit_test_qt_runtime_theme
            COMMAND ${SPECTRA_XVFB_RUN} -a $<TARGET_FILE:unit_test_qt_runtime_theme>)
    else()
        add_test(NAME unit_test_qt_runtime_theme COMMAND unit_test_qt_runtime_theme)
    endif()
    set_tests_properties(unit_test_qt_runtime_theme PROPERTIES
        LABELS "gpu;qt"
        RESOURCE_LOCK gpu
        SKIP_RETURN_CODE 77
        ENVIRONMENT "QT_QPA_PLATFORM=xcb")
endif()

# QtRuntime HiDPI (QT_SCALE_FACTOR=2): logical layout vs framebuffer size.  Same needs as above.
if(TARGET spectra_qt_adapter)
    add_executable(unit_test_qt_runtime_hidpi unit/test_qt_runtime_hidpi.cpp)
    target_link_libraries(unit_test_qt_runtime_hidpi PRIVATE spectra_qt_adapter GTest::gtest)
    target_compile_features(unit_test_qt_runtime_hidpi PRIVATE cxx_std_20)
    target_include_directories(unit_test_qt_runtime_hidpi PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_BINARY_DIR}/generated
    )
    find_program(SPECTRA_XVFB_RUN xvfb-run)
    if(SPECTRA_XVFB_RUN)
        add_test(NAME unit_test_qt_runtime_hidpi
            COMMAND ${SPECTRA_XVFB_RUN} -a $<TARGET_FILE:unit_test_qt_runtime_hidpi>)
    else()
        add_test(NAME unit_test_qt_runtime_hidpi COMMAND unit_test_qt_runtime_hidpi)
    endif()
    set_tests_properties(unit_test_qt_runtime_hidpi PROPERTIES
        LABELS "gpu;qt"
        RESOURCE_LOCK gpu
        SKIP_RETURN_CODE 77
        ENVIRONMENT "QT_QPA_PLATFORM=xcb")
endif()

# Golden image tests (require Vulkan — headless via lavapipe in CI)
option(SPECTRA_BUILD_GOLDEN_TESTS "Build golden image regression tests" ON)
if(SPECTRA_BUILD_GOLDEN_TESTS)
    add_executable(golden_image_tests golden/golden_test.cpp)
    target_link_libraries(golden_image_tests PRIVATE spectra GTest::gtest_main)
    target_compile_features(golden_image_tests PRIVATE cxx_std_20)
    target_include_directories(golden_image_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/golden
    )
    add_test(NAME golden_image_tests COMMAND golden_image_tests)

    # Label golden tests so CI can run them separately
    set_tests_properties(golden_image_tests PROPERTIES
        LABELS "golden;gpu"
        RESOURCE_LOCK gpu)

    # Phase 2 golden image tests
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/golden/golden_test_phase2.cpp)
        add_executable(golden_image_tests_phase2 golden/golden_test_phase2.cpp)
        target_link_libraries(golden_image_tests_phase2 PRIVATE spectra GTest::gtest_main)
        target_compile_features(golden_image_tests_phase2 PRIVATE cxx_std_20)
        target_include_directories(golden_image_tests_phase2 PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/golden
        )
        add_test(NAME golden_image_tests_phase2 COMMAND golden_image_tests_phase2)
        set_tests_properties(golden_image_tests_phase2 PROPERTIES
            LABELS "golden;gpu"
            RESOURCE_LOCK gpu)
    endif()

    # Phase 3 golden image tests
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/golden/golden_test_phase3.cpp)
        add_executable(golden_image_tests_phase3 golden/golden_test_phase3.cpp)
        target_link_libraries(golden_image_tests_phase3 PRIVATE spectra GTest::gtest_main)
        target_compile_features(golden_image_tests_phase3 PRIVATE cxx_std_20)
        target_include_directories(golden_image_tests_phase3 PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/golden
        )
        add_test(NAME golden_image_tests_phase3 COMMAND golden_image_tests_phase3)
        set_tests_properties(golden_image_tests_phase3 PROPERTIES
            LABELS "golden;gpu"
            RESOURCE_LOCK gpu)
    endif()

    # 3D Phase 3 golden image tests
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/golden/golden_test_3d_phase3.cpp)
        add_executable(golden_image_tests_3d_phase3 golden/golden_test_3d_phase3.cpp)
        target_link_libraries(golden_image_tests_3d_phase3 PRIVATE spectra GTest::gtest)
        target_compile_features(golden_image_tests_3d_phase3 PRIVATE cxx_std_20)
        target_include_directories(golden_image_tests_3d_phase3 PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/golden
        )
        add_test(NAME golden_image_tests_3d_phase3 COMMAND golden_image_tests_3d_phase3)
        set_tests_properties(golden_image_tests_3d_phase3 PROPERTIES
            LABELS "golden;gpu"
            RESOURCE_LOCK gpu)
    endif()

    # 3D golden image tests
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/golden/golden_test_3d.cpp)
        add_executable(golden_image_tests_3d golden/golden_test_3d.cpp)
        target_link_libraries(golden_image_tests_3d PRIVATE spectra GTest::gtest)
        target_compile_features(golden_image_tests_3d PRIVATE cxx_std_20)
        target_include_directories(golden_image_tests_3d PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/golden
        )
        add_test(NAME golden_image_tests_3d COMMAND golden_image_tests_3d)
        set_tests_properties(golden_image_tests_3d PROPERTIES
            LABELS "golden;gpu"
            RESOURCE_LOCK gpu)
    endif()

    # Image / heatmap / contour golden tests, once per theme (one App per binary)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/golden/golden_test_image.cpp)
        foreach(_golden_theme light dark)
            set(_golden_target golden_image_tests_image_${_golden_theme})
            add_executable(${_golden_target} golden/golden_test_image.cpp)
            target_link_libraries(${_golden_target} PRIVATE spectra GTest::gtest)
            target_compile_features(${_golden_target} PRIVATE cxx_std_20)
            target_compile_definitions(${_golden_target} PRIVATE
                SPECTRA_GOLDEN_THEME="${_golden_theme}")
            target_include_directories(${_golden_target} PRIVATE
                ${CMAKE_SOURCE_DIR}/src
                ${CMAKE_CURRENT_SOURCE_DIR}/golden
            )
            add_test(NAME ${_golden_target} COMMAND ${_golden_target})
            set_tests_properties(${_golden_target} PROPERTIES
                LABELS "golden;gpu"
                RESOURCE_LOCK gpu)
        endforeach()
    endif()

    # Resolve baselines against the source tree with absolute paths. Relying on
    # __FILE__ broke under ctest: with ccache's base_dir __FILE__ is relative to the
    # build dir, ctest runs the binaries from build/tests, so no baseline was found
    # and every scene was skipped. Missing baselines now fail (image_diff.hpp).
    foreach(_golden_target
            golden_image_tests golden_image_tests_phase2 golden_image_tests_phase3
            golden_image_tests_3d_phase3 golden_image_tests_3d
            golden_image_tests_image_light golden_image_tests_image_dark)
        if(TARGET ${_golden_target})
            target_compile_definitions(${_golden_target} PRIVATE
                SPECTRA_GOLDEN_BASELINE_DIR_DEFAULT="${CMAKE_CURRENT_SOURCE_DIR}/golden/baseline"
                SPECTRA_GOLDEN_OUTPUT_DIR_DEFAULT="${CMAKE_CURRENT_SOURCE_DIR}/golden/output")
        endif()
    endforeach()
endif()

# Benchmarks
if(SPECTRA_BUILD_BENCHMARKS)
    function(add_spectra_bench name)
        add_executable(${name} bench/${name}.cpp)
        target_link_libraries(${name} PRIVATE spectra benchmark::benchmark benchmark::benchmark_main)
        target_compile_features(${name} PRIVATE cxx_std_20)
        target_include_directories(${name} PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
    endfunction()

    add_spectra_bench(bench_decimation)
    add_spectra_bench(bench_render)
    add_spectra_bench(bench_frame_flow)
    add_spectra_bench(bench_ui)
    add_spectra_bench(bench_vector_export)

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/bench/bench_phase2.cpp)
        add_spectra_bench(bench_phase2)
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/bench/bench_phase3.cpp)
        add_spectra_bench(bench_phase3)
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/bench/bench_3d.cpp)
        add_spectra_bench(bench_3d)
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/bench/bench_3d_phase3.cpp)
        add_spectra_bench(bench_3d_phase3)
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/bench/bench_multi_window.cpp)
        add_spectra_bench(bench_multi_window)
    endif()

    add_spectra_bench(bench_startup)
    add_spectra_bench(bench_ipc_codec)
    add_spectra_bench(bench_window_bridge)

    if(SPECTRA_USE_ROS2 AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/bench/bench_ros3d.cpp)
        add_executable(bench_ros3d bench/bench_ros3d.cpp)
        target_link_libraries(bench_ros3d PRIVATE
            spectra_ros2_adapter
            benchmark::benchmark
            benchmark::benchmark_main
        )
        target_compile_features(bench_ros3d PRIVATE cxx_std_20)
        target_include_directories(bench_ros3d PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(bench_ros3d PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
    endif()
endif()

# ROS2 adapter tests — only built when SPECTRA_USE_ROS2 is ON and a ROS2
# workspace is sourced.  Each test links against spectra_ros2_adapter instead
# of the bare spectra library and supplies its own main() to register the
# shared RclcppEnvironment.
if(SPECTRA_USE_ROS2)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros2_bridge.cpp)
        add_executable(unit_test_ros2_bridge
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros2_bridge.cpp
        )
        target_link_libraries(unit_test_ros2_bridge PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_ros2_bridge PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros2_bridge PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_ros2_bridge PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_ros2_bridge COMMAND unit_test_ros2_bridge)
        set_tests_properties(unit_test_ros2_bridge PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_discovery.cpp)
        add_executable(unit_test_topic_discovery
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_discovery.cpp
        )
        target_link_libraries(unit_test_topic_discovery PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_topic_discovery PRIVATE cxx_std_20)
        target_include_directories(unit_test_topic_discovery PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_topic_discovery PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_topic_discovery COMMAND unit_test_topic_discovery)
        set_tests_properties(unit_test_topic_discovery PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_session_merge.cpp)
        add_executable(unit_test_ros_session_merge
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_session_merge.cpp
        )
        target_link_libraries(unit_test_ros_session_merge PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_session_merge PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_session_merge PRIVATE
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_ros_session_merge COMMAND unit_test_ros_session_merge)
        set_tests_properties(unit_test_ros_session_merge PROPERTIES LABELS "ros2")
    endif()

    if(SPECTRA_ROS2_BAG AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_bag_analyze.cpp)
        add_executable(unit_test_ros_bag_analyze
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_bag_analyze.cpp
        )
        target_link_libraries(unit_test_ros_bag_analyze PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_bag_analyze PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_bag_analyze PRIVATE
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        target_compile_definitions(unit_test_ros_bag_analyze PRIVATE SPECTRA_ROS2_BAG)
        add_test(NAME unit_test_ros_bag_analyze COMMAND unit_test_ros_bag_analyze)
        set_tests_properties(unit_test_ros_bag_analyze PROPERTIES LABELS "ros2")
        if(TARGET spectra-ros-analyze)
            # The usage line names the command, not the binary behind the wrapper.
            add_test(NAME cli_ros_analyze_usage_names_the_command
                COMMAND $<TARGET_FILE:spectra-ros-analyze> --help)
            set_tests_properties(cli_ros_analyze_usage_names_the_command PROPERTIES
                LABELS "ros2"
                PASS_REGULAR_EXPRESSION "Usage: spectra-ros-analyze --bag")
        endif()
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_time_clock.cpp)
        add_executable(unit_test_ros_time_clock
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_time_clock.cpp
        )
        target_link_libraries(unit_test_ros_time_clock PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_time_clock PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_time_clock PRIVATE
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_ros_time_clock COMMAND unit_test_ros_time_clock)
        set_tests_properties(unit_test_ros_time_clock PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_message_introspector.cpp)
        add_executable(unit_test_message_introspector
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_message_introspector.cpp
        )
        target_link_libraries(unit_test_message_introspector PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_message_introspector PRIVATE cxx_std_20)
        target_include_directories(unit_test_message_introspector PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_message_introspector PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_message_introspector COMMAND unit_test_message_introspector)
        set_tests_properties(unit_test_message_introspector PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_cdr_field_decoder.cpp)
        add_executable(unit_test_cdr_field_decoder
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_cdr_field_decoder.cpp
        )
        target_link_libraries(unit_test_cdr_field_decoder PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_cdr_field_decoder PRIVATE cxx_std_20)
        target_include_directories(unit_test_cdr_field_decoder PRIVATE
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_cdr_field_decoder COMMAND unit_test_cdr_field_decoder)
        set_tests_properties(unit_test_cdr_field_decoder PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_subscription_hub.cpp)
        add_executable(unit_test_topic_subscription_hub
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_subscription_hub.cpp
        )
        target_link_libraries(unit_test_topic_subscription_hub PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_topic_subscription_hub PRIVATE cxx_std_20)
        target_include_directories(unit_test_topic_subscription_hub PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_topic_subscription_hub COMMAND unit_test_topic_subscription_hub)
        set_tests_properties(unit_test_topic_subscription_hub PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_monitor_policy.cpp)
        add_executable(unit_test_topic_monitor_policy
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_monitor_policy.cpp
        )
        target_link_libraries(unit_test_topic_monitor_policy PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_topic_monitor_policy PRIVATE cxx_std_20)
        target_include_directories(unit_test_topic_monitor_policy PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_topic_monitor_policy COMMAND unit_test_topic_monitor_policy)
        set_tests_properties(unit_test_topic_monitor_policy PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_generic_subscriber.cpp)
        add_executable(unit_test_generic_subscriber
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_generic_subscriber.cpp
        )
        target_link_libraries(unit_test_generic_subscriber PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_generic_subscriber PRIVATE cxx_std_20)
        target_include_directories(unit_test_generic_subscriber PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_generic_subscriber PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_generic_subscriber COMMAND unit_test_generic_subscriber)
        set_tests_properties(unit_test_generic_subscriber PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_list_panel.cpp)
        add_executable(unit_test_topic_list_panel
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_list_panel.cpp
        )
        target_link_libraries(unit_test_topic_list_panel PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_topic_list_panel PRIVATE cxx_std_20)
        target_include_directories(unit_test_topic_list_panel PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_topic_list_panel PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        # The tests that draw the panel need imgui.h.
        if(SPECTRA_USE_IMGUI AND DEFINED imgui_SOURCE_DIR)
            target_include_directories(unit_test_topic_list_panel SYSTEM PRIVATE ${imgui_SOURCE_DIR})
        endif()
        add_test(NAME unit_test_topic_list_panel COMMAND unit_test_topic_list_panel)
        set_tests_properties(unit_test_topic_list_panel PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_echo_panel.cpp)
        add_executable(unit_test_topic_echo_panel
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_echo_panel.cpp
        )
        target_link_libraries(unit_test_topic_echo_panel PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_topic_echo_panel PRIVATE cxx_std_20)
        target_include_directories(unit_test_topic_echo_panel PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_topic_echo_panel PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_topic_echo_panel COMMAND unit_test_topic_echo_panel)
        set_tests_properties(unit_test_topic_echo_panel PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_stats_overlay.cpp)
        add_executable(unit_test_topic_stats_overlay
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_topic_stats_overlay.cpp
        )
        target_link_libraries(unit_test_topic_stats_overlay PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_topic_stats_overlay PRIVATE cxx_std_20)
        target_include_directories(unit_test_topic_stats_overlay PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_topic_stats_overlay PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_topic_stats_overlay COMMAND unit_test_topic_stats_overlay)
        set_tests_properties(unit_test_topic_stats_overlay PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_plot_manager.cpp)
        add_executable(unit_test_ros_plot_manager
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_plot_manager.cpp
        )
        target_link_libraries(unit_test_ros_plot_manager PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_ros_plot_manager PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_plot_manager PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_ros_plot_manager PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_ros_plot_manager COMMAND unit_test_ros_plot_manager)
        set_tests_properties(unit_test_ros_plot_manager PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_phase_a_integration.cpp)
        add_executable(unit_test_phase_a_integration
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_phase_a_integration.cpp
        )
        target_link_libraries(unit_test_phase_a_integration PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_phase_a_integration PRIVATE cxx_std_20)
        target_include_directories(unit_test_phase_a_integration PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_phase_a_integration PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_phase_a_integration COMMAND unit_test_phase_a_integration)
        set_tests_properties(unit_test_phase_a_integration PROPERTIES LABELS "ros2")
    endif()

    # FieldDragDrop tests — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_field_drag_drop.cpp)
        add_executable(unit_test_field_drag_drop
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_field_drag_drop.cpp
        )
        target_link_libraries(unit_test_field_drag_drop PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_field_drag_drop PRIVATE cxx_std_20)
        target_include_directories(unit_test_field_drag_drop PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_field_drag_drop PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_field_drag_drop COMMAND unit_test_field_drag_drop)
        set_tests_properties(unit_test_field_drag_drop PROPERTIES LABELS "ros2")
    endif()

    # BagReader tests — gated behind SPECTRA_ROS2_BAG; stub tests run without it.
    # Full tests use custom main() with RclcppEnvironment; stub tests use GTest::gtest_main.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_reader.cpp)
        add_executable(unit_test_bag_reader
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_reader.cpp
        )
        if(SPECTRA_ROS2_BAG)
            target_link_libraries(unit_test_bag_reader PRIVATE
                spectra_ros2_adapter
                GTest::gtest
            )
        else()
            target_link_libraries(unit_test_bag_reader PRIVATE
                spectra_ros2_adapter
                GTest::gtest_main
            )
        endif()
        target_compile_features(unit_test_bag_reader PRIVATE cxx_std_20)
        target_include_directories(unit_test_bag_reader PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_bag_reader PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
            $<$<BOOL:${SPECTRA_ROS2_BAG}>:SPECTRA_ROS2_BAG>
        )
        add_test(NAME unit_test_bag_reader COMMAND unit_test_bag_reader)
        set_tests_properties(unit_test_bag_reader PROPERTIES LABELS "ros2")
    endif()

    # BagRecorder tests — gated behind SPECTRA_ROS2_BAG; stub tests run without it.
    # Full tests use custom main() with RclcppEnvironment; stub tests use GTest::gtest_main.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_recorder.cpp)
        add_executable(unit_test_bag_recorder
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_recorder.cpp
        )
        if(SPECTRA_ROS2_BAG)
            target_link_libraries(unit_test_bag_recorder PRIVATE
                spectra_ros2_adapter
                GTest::gtest
            )
        else()
            target_link_libraries(unit_test_bag_recorder PRIVATE
                spectra_ros2_adapter
                GTest::gtest_main
            )
        endif()
        target_compile_features(unit_test_bag_recorder PRIVATE cxx_std_20)
        target_include_directories(unit_test_bag_recorder PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_bag_recorder PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
            $<$<BOOL:${SPECTRA_ROS2_BAG}>:SPECTRA_ROS2_BAG>
        )
        add_test(NAME unit_test_bag_recorder COMMAND unit_test_bag_recorder)
        set_tests_properties(unit_test_bag_recorder PROPERTIES LABELS "ros2")
    endif()

    # TfTreePanel tests (F2) — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_tf_tree_panel.cpp)
        add_executable(unit_test_tf_tree_panel
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_tf_tree_panel.cpp
        )
        target_link_libraries(unit_test_tf_tree_panel PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_tf_tree_panel PRIVATE cxx_std_20)
        target_include_directories(unit_test_tf_tree_panel PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_tf_tree_panel PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_tf_tree_panel COMMAND unit_test_tf_tree_panel)
        set_tests_properties(unit_test_tf_tree_panel PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_tf_buffer.cpp)
        add_executable(unit_test_tf_buffer
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_tf_buffer.cpp
        )
        target_link_libraries(unit_test_tf_buffer PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_tf_buffer PRIVATE cxx_std_20)
        target_include_directories(unit_test_tf_buffer PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_tf_buffer PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_tf_buffer COMMAND unit_test_tf_buffer)
        set_tests_properties(unit_test_tf_buffer PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_urdf_parser.cpp)
        add_executable(unit_test_urdf_parser
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_urdf_parser.cpp
        )
        target_link_libraries(unit_test_urdf_parser PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_urdf_parser PRIVATE cxx_std_20)
        target_include_directories(unit_test_urdf_parser PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_urdf_parser PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_urdf_parser COMMAND unit_test_urdf_parser)
        set_tests_properties(unit_test_urdf_parser PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_robot_model_display.cpp)
        add_executable(unit_test_robot_model_display
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_robot_model_display.cpp
        )
        target_link_libraries(unit_test_robot_model_display PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_robot_model_display PRIVATE cxx_std_20)
        target_include_directories(unit_test_robot_model_display PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_robot_model_display PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_robot_model_display COMMAND unit_test_robot_model_display)
        set_tests_properties(unit_test_robot_model_display PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_display_registry.cpp)
        add_executable(unit_test_display_registry
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_display_registry.cpp
        )
        target_link_libraries(unit_test_display_registry PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_display_registry PRIVATE cxx_std_20)
        target_include_directories(unit_test_display_registry PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_display_registry PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_display_registry COMMAND unit_test_display_registry)
        set_tests_properties(unit_test_display_registry PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_package_resolver.cpp)
        add_executable(unit_test_ros_package_resolver
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_package_resolver.cpp
        )
        target_link_libraries(unit_test_ros_package_resolver PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_package_resolver PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_package_resolver PRIVATE
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_ros_package_resolver COMMAND unit_test_ros_package_resolver)
        set_tests_properties(unit_test_ros_package_resolver PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_measure_tool.cpp)
        add_executable(unit_test_measure_tool
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_measure_tool.cpp
        )
        target_link_libraries(unit_test_measure_tool PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_measure_tool PRIVATE cxx_std_20)
        target_include_directories(unit_test_measure_tool PRIVATE
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_measure_tool COMMAND unit_test_measure_tool)
        set_tests_properties(unit_test_measure_tool PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_scene_manager.cpp)
        add_executable(unit_test_scene_manager
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_scene_manager.cpp
        )
        target_link_libraries(unit_test_scene_manager PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_scene_manager PRIVATE cxx_std_20)
        target_include_directories(unit_test_scene_manager PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_scene_manager PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_scene_manager COMMAND unit_test_scene_manager)
        set_tests_properties(unit_test_scene_manager PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_scene_viewport.cpp)
        add_executable(unit_test_scene_viewport
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_scene_viewport.cpp
        )
        target_link_libraries(unit_test_scene_viewport PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_scene_viewport PRIVATE cxx_std_20)
        target_include_directories(unit_test_scene_viewport PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_scene_viewport PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        # The ImGui canvas-coverage tests need imgui.h, which spectra and
        # spectra_ros2_adapter only use privately.
        if(SPECTRA_USE_IMGUI AND DEFINED imgui_SOURCE_DIR)
            target_include_directories(unit_test_scene_viewport SYSTEM PRIVATE ${imgui_SOURCE_DIR})
        endif()
        add_test(NAME unit_test_scene_viewport COMMAND unit_test_scene_viewport)
        set_tests_properties(unit_test_scene_viewport PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_scene_renderer.cpp)
        add_executable(unit_test_scene_renderer
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_scene_renderer.cpp
        )
        target_link_libraries(unit_test_scene_renderer PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_scene_renderer PRIVATE cxx_std_20)
        target_include_directories(unit_test_scene_renderer PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_scene_renderer PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_scene_renderer COMMAND unit_test_scene_renderer)
        set_tests_properties(unit_test_scene_renderer PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_frame_pose.cpp)
        add_executable(unit_test_frame_pose
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_frame_pose.cpp
        )
        target_link_libraries(unit_test_frame_pose PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_frame_pose PRIVATE cxx_std_20)
        target_include_directories(unit_test_frame_pose PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_frame_pose PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_frame_pose COMMAND unit_test_frame_pose)
        set_tests_properties(unit_test_frame_pose PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_mesh_loader.cpp)
        add_executable(unit_test_mesh_loader
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_mesh_loader.cpp
        )
        target_link_libraries(unit_test_mesh_loader PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_mesh_loader PRIVATE cxx_std_20)
        target_include_directories(unit_test_mesh_loader PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_mesh_loader PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_mesh_loader COMMAND unit_test_mesh_loader)
        set_tests_properties(unit_test_mesh_loader PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_message_displays.cpp)
        add_executable(unit_test_message_displays
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_message_displays.cpp
        )
        target_link_libraries(unit_test_message_displays PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_message_displays PRIVATE cxx_std_20)
        target_include_directories(unit_test_message_displays PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_message_displays PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_message_displays COMMAND unit_test_message_displays)
        set_tests_properties(unit_test_message_displays PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_marker_display.cpp)
        add_executable(unit_test_marker_display
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_marker_display.cpp
        )
        target_link_libraries(unit_test_marker_display PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_marker_display PRIVATE cxx_std_20)
        target_include_directories(unit_test_marker_display PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_marker_display PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_marker_display COMMAND unit_test_marker_display)
        set_tests_properties(unit_test_marker_display PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_pointcloud_display.cpp)
        add_executable(unit_test_pointcloud_display
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_pointcloud_display.cpp
        )
        target_link_libraries(unit_test_pointcloud_display PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_pointcloud_display PRIVATE cxx_std_20)
        target_include_directories(unit_test_pointcloud_display PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_pointcloud_display PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_pointcloud_display COMMAND unit_test_pointcloud_display)
        set_tests_properties(unit_test_pointcloud_display PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_laserscan_display.cpp)
        add_executable(unit_test_laserscan_display
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_laserscan_display.cpp
        )
        target_link_libraries(unit_test_laserscan_display PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_laserscan_display PRIVATE cxx_std_20)
        target_include_directories(unit_test_laserscan_display PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_laserscan_display PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_laserscan_display COMMAND unit_test_laserscan_display)
        set_tests_properties(unit_test_laserscan_display PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_image_display.cpp)
        add_executable(unit_test_image_display
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_image_display.cpp
        )
        target_link_libraries(unit_test_image_display PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_image_display PRIVATE cxx_std_20)
        target_include_directories(unit_test_image_display PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
            ${CMAKE_SOURCE_DIR}/third_party/stb
        )
        target_compile_definitions(unit_test_image_display PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_image_display COMMAND unit_test_image_display)
        set_tests_properties(unit_test_image_display PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_path_pose_display.cpp)
        add_executable(unit_test_path_pose_display
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_path_pose_display.cpp
        )
        target_link_libraries(unit_test_path_pose_display PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_path_pose_display PRIVATE cxx_std_20)
        target_include_directories(unit_test_path_pose_display PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_path_pose_display PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_path_pose_display COMMAND unit_test_path_pose_display)
        set_tests_properties(unit_test_path_pose_display PROPERTIES LABELS "ros2")
    endif()

    # NodeGraphPanel tests — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_node_graph_panel.cpp)
        add_executable(unit_test_node_graph_panel
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_node_graph_panel.cpp
        )
        target_link_libraries(unit_test_node_graph_panel PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_node_graph_panel PRIVATE cxx_std_20)
        target_include_directories(unit_test_node_graph_panel PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_node_graph_panel PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_node_graph_panel COMMAND unit_test_node_graph_panel)
        set_tests_properties(unit_test_node_graph_panel PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_subplot_manager.cpp)
        add_executable(unit_test_subplot_manager
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_subplot_manager.cpp
        )
        target_link_libraries(unit_test_subplot_manager PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_subplot_manager PRIVATE cxx_std_20)
        target_include_directories(unit_test_subplot_manager PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_subplot_manager PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_subplot_manager COMMAND unit_test_subplot_manager)
        set_tests_properties(unit_test_subplot_manager PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_live_series.cpp)
        add_executable(unit_test_live_series
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_live_series.cpp
        )
        target_link_libraries(unit_test_live_series PRIVATE
            spectra
            GTest::gtest_main
        )
        target_compile_features(unit_test_live_series PRIVATE cxx_std_20)
        target_include_directories(unit_test_live_series PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_live_series COMMAND unit_test_live_series)
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_plot_series_pruning.cpp)
        add_executable(unit_test_plot_series_pruning
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_plot_series_pruning.cpp
        )
        target_link_libraries(unit_test_plot_series_pruning PRIVATE
            spectra
            GTest::gtest_main
        )
        target_compile_features(unit_test_plot_series_pruning PRIVATE cxx_std_20)
        target_include_directories(unit_test_plot_series_pruning PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_plot_series_pruning COMMAND unit_test_plot_series_pruning)
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_plot_area_visibility.cpp)
        add_executable(unit_test_plot_area_visibility
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_plot_area_visibility.cpp
        )
        target_link_libraries(unit_test_plot_area_visibility PRIVATE
            GTest::gtest_main
        )
        target_compile_features(unit_test_plot_area_visibility PRIVATE cxx_std_20)
        target_include_directories(unit_test_plot_area_visibility PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_plot_area_visibility COMMAND unit_test_plot_area_visibility)
    endif()

    # Plot panel and topic monitor helpers (slot layout, loading state, Y auto-fit rule, topic
    # table columns, header-stamp latency) - pure C++ logic, no ROS2 runtime needed.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_plot_panel_helpers.cpp)
        add_executable(unit_test_ros_plot_panel_helpers
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_plot_panel_helpers.cpp
        )
        target_link_libraries(unit_test_ros_plot_panel_helpers PRIVATE
            spectra
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_plot_panel_helpers PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_plot_panel_helpers PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        add_test(NAME unit_test_ros_plot_panel_helpers COMMAND unit_test_ros_plot_panel_helpers)
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_bag_mode_helpers.cpp)
        add_executable(unit_test_ros_bag_mode_helpers
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_bag_mode_helpers.cpp
        )
        target_link_libraries(unit_test_ros_bag_mode_helpers PRIVATE
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_bag_mode_helpers PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_bag_mode_helpers PRIVATE
            ${CMAKE_SOURCE_DIR}/src
        )
        add_test(NAME unit_test_ros_bag_mode_helpers COMMAND unit_test_ros_bag_mode_helpers)
    endif()

    # field_path: pure C++ logic, no ROS2 runtime needed.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_field_path.cpp)
        add_executable(unit_test_field_path
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_field_path.cpp
        )
        target_link_libraries(unit_test_field_path PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_field_path PRIVATE cxx_std_20)
        target_include_directories(unit_test_field_path PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        add_test(NAME unit_test_field_path COMMAND unit_test_field_path)
        set_tests_properties(unit_test_field_path PROPERTIES LABELS "ros2")
    endif()

    # expression_series: pure C++ logic, no ROS2 runtime needed.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_expression_series.cpp)
        add_executable(unit_test_expression_series
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_expression_series.cpp
        )
        target_link_libraries(unit_test_expression_series PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_expression_series PRIVATE cxx_std_20)
        target_include_directories(unit_test_expression_series PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        add_test(NAME unit_test_expression_series COMMAND unit_test_expression_series)
        set_tests_properties(unit_test_expression_series PROPERTIES LABELS "ros2")
    endif()

    # introspector_arrays: indexed field accessors on real messages, no running node needed.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_introspector_arrays.cpp)
        add_executable(unit_test_introspector_arrays
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_introspector_arrays.cpp
        )
        target_link_libraries(unit_test_introspector_arrays PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_introspector_arrays PRIVATE cxx_std_20)
        target_include_directories(unit_test_introspector_arrays PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        add_test(NAME unit_test_introspector_arrays COMMAND unit_test_introspector_arrays)
        set_tests_properties(unit_test_introspector_arrays PROPERTIES LABELS "ros2")
    endif()

    # Phase C integration test — C1 (RosPlotManager), C2 (auto-scroll),
    # C4 (SubplotManager) end-to-end: 3 topics, 100 frames, scroll, pruning, linked axes.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_phase_c_integration.cpp)
        add_executable(unit_test_phase_c_integration
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_phase_c_integration.cpp
        )
        target_link_libraries(unit_test_phase_c_integration PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_phase_c_integration PRIVATE cxx_std_20)
        target_include_directories(unit_test_phase_c_integration PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_phase_c_integration PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_phase_c_integration COMMAND unit_test_phase_c_integration)
        set_tests_properties(unit_test_phase_c_integration PROPERTIES LABELS "ros2")
    endif()

    # RosCsvExport tests — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_csv_export.cpp)
        add_executable(unit_test_ros_csv_export
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_csv_export.cpp
        )
        target_link_libraries(unit_test_ros_csv_export PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_csv_export PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_csv_export PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_ros_csv_export PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_ros_csv_export COMMAND unit_test_ros_csv_export)
        set_tests_properties(unit_test_ros_csv_export PROPERTIES LABELS "ros2")
    endif()

    # BagInfoPanel tests (D4) — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_info_panel.cpp)
        add_executable(unit_test_bag_info_panel
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_info_panel.cpp
        )
        target_link_libraries(unit_test_bag_info_panel PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_bag_info_panel PRIVATE cxx_std_20)
        target_include_directories(unit_test_bag_info_panel PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_bag_info_panel PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
            $<$<BOOL:${SPECTRA_ROS2_BAG}>:SPECTRA_ROS2_BAG>
        )
        add_test(NAME unit_test_bag_info_panel COMMAND unit_test_bag_info_panel)
        set_tests_properties(unit_test_bag_info_panel PROPERTIES LABELS "ros2")
    endif()

    # RosClipboardExport tests (E2) — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_clipboard_export.cpp)
        add_executable(unit_test_ros_clipboard_export
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_clipboard_export.cpp
        )
        target_link_libraries(unit_test_ros_clipboard_export PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_clipboard_export PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_clipboard_export PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_ros_clipboard_export PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_ros_clipboard_export COMMAND unit_test_ros_clipboard_export)
        set_tests_properties(unit_test_ros_clipboard_export PROPERTIES LABELS "ros2")
    endif()

    # RosAppShell tests (G1) — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_app_shell.cpp)
        add_executable(unit_test_ros_app_shell
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_app_shell.cpp
        )
        target_link_libraries(unit_test_ros_app_shell PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_app_shell PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_app_shell PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_ros_app_shell PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_ros_app_shell COMMAND unit_test_ros_app_shell)
        set_tests_properties(unit_test_ros_app_shell PROPERTIES LABELS "ros2")
    endif()

    # RosCore (ROS state shared by windows) and RosPanels (one window's panels).
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_core.cpp)
        add_executable(unit_test_ros_core
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_core.cpp
        )
        target_link_libraries(unit_test_ros_core PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_core PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_core PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        add_test(NAME unit_test_ros_core COMMAND unit_test_ros_core)
        set_tests_properties(unit_test_ros_core PROPERTIES LABELS "ros2")
    endif()

    # The ROS add-on's start options, panel layouts and status text.
    add_executable(unit_test_ros_start_config
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_start_config.cpp
    )
    target_link_libraries(unit_test_ros_start_config PRIVATE
        spectra_ros2_adapter
        GTest::gtest_main
    )
    target_compile_features(unit_test_ros_start_config PRIVATE cxx_std_20)
    target_include_directories(unit_test_ros_start_config PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/adapters/ros2
    )
    target_compile_definitions(unit_test_ros_start_config PRIVATE
        SPECTRA_TEST_ROS_LAUNCH_DIR="${CMAKE_SOURCE_DIR}/examples/ros2_launch")
    add_test(NAME unit_test_ros_start_config COMMAND unit_test_ros_start_config)
    set_tests_properties(unit_test_ros_start_config PROPERTIES LABELS "ros2")

    # The video of the window.
    add_executable(unit_test_ros_video_recording
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_video_recording.cpp
    )
    target_link_libraries(unit_test_ros_video_recording PRIVATE
        spectra_ros2_adapter
        GTest::gtest_main
    )
    target_compile_features(unit_test_ros_video_recording PRIVATE cxx_std_20)
    target_include_directories(unit_test_ros_video_recording PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/adapters/ros2
    )
    add_test(NAME unit_test_ros_video_recording COMMAND unit_test_ros_video_recording)
    set_tests_properties(unit_test_ros_video_recording PROPERTIES LABELS "ros2")

    # What the ROS add-on stores of its plots and settings.
    add_executable(unit_test_ros_saved_state
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_saved_state.cpp
    )
    target_link_libraries(unit_test_ros_saved_state PRIVATE
        spectra_ros2_adapter
        GTest::gtest_main
    )
    target_compile_features(unit_test_ros_saved_state PRIVATE cxx_std_20)
    target_include_directories(unit_test_ros_saved_state PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/adapters/ros2
    )
    add_test(NAME unit_test_ros_saved_state COMMAND unit_test_ros_saved_state)
    set_tests_properties(unit_test_ros_saved_state PROPERTIES LABELS "ros2")

    # The main app's live ROS plots and the Data sidebar's "ROS 2 topics".
    add_executable(unit_test_ros_topic_provider
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_topic_provider.cpp
    )
    target_link_libraries(unit_test_ros_topic_provider PRIVATE
        spectra_ros2_adapter
        GTest::gtest
    )
    target_compile_features(unit_test_ros_topic_provider PRIVATE cxx_std_20)
    target_include_directories(unit_test_ros_topic_provider PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        ${CMAKE_CURRENT_SOURCE_DIR}/util
    )
    # The test that draws a panel needs imgui.h.
    if(SPECTRA_USE_IMGUI AND DEFINED imgui_SOURCE_DIR)
        target_include_directories(unit_test_ros_topic_provider SYSTEM PRIVATE ${imgui_SOURCE_DIR})
    endif()
    add_test(NAME unit_test_ros_topic_provider COMMAND unit_test_ros_topic_provider)
    set_tests_properties(unit_test_ros_topic_provider PROPERTIES LABELS "ros2")

    # ROS 2 bags in the main app's Log Browser (the ROS plugin's reader).
    if(SPECTRA_ROS2_BAG)
        add_executable(unit_test_ros_bag_log_reader
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_bag_log_reader.cpp
        )
        target_link_libraries(unit_test_ros_bag_log_reader PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_ros_bag_log_reader PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_bag_log_reader PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        add_test(NAME unit_test_ros_bag_log_reader COMMAND unit_test_ros_bag_log_reader)
        set_tests_properties(unit_test_ros_bag_log_reader PROPERTIES LABELS "ros2")

        # ROS fields plotted from the open bag in the main app.
        add_executable(unit_test_ros_bag_plots
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_bag_plots.cpp
        )
        target_link_libraries(unit_test_ros_bag_plots PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_ros_bag_plots PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_bag_plots PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        add_test(NAME unit_test_ros_bag_plots COMMAND unit_test_ros_bag_plots)
        set_tests_properties(unit_test_ros_bag_plots PROPERTIES LABELS "ros2")
    endif()

    # BagPlayer tests (D2) — state machine / logic tests run without SPECTRA_ROS2_BAG;
    # full injection + activity-band tests require SPECTRA_ROS2_BAG=ON.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_player.cpp)
        add_executable(unit_test_bag_player
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_player.cpp
        )
        if(SPECTRA_ROS2_BAG)
            target_link_libraries(unit_test_bag_player PRIVATE
                spectra_ros2_adapter
                GTest::gtest
            )
        else()
            target_link_libraries(unit_test_bag_player PRIVATE
                spectra_ros2_adapter
                GTest::gtest_main
            )
        endif()
        target_compile_features(unit_test_bag_player PRIVATE cxx_std_20)
        target_include_directories(unit_test_bag_player PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_bag_player PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
            $<$<BOOL:${SPECTRA_ROS2_BAG}>:SPECTRA_ROS2_BAG>
        )
        add_test(NAME unit_test_bag_player COMMAND unit_test_bag_player)
        set_tests_properties(unit_test_bag_player PROPERTIES LABELS "ros2")
    endif()

    # BagDisplaySync: incremental sync, topic filter, one read on open.
    if(SPECTRA_ROS2_BAG AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_display_sync.cpp)
        add_executable(unit_test_bag_display_sync
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_display_sync.cpp
        )
        target_link_libraries(unit_test_bag_display_sync PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_bag_display_sync PRIVATE cxx_std_20)
        target_include_directories(unit_test_bag_display_sync PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        target_compile_definitions(unit_test_bag_display_sync PRIVATE
            SPECTRA_ROS2_BAG
        )
        add_test(NAME unit_test_bag_display_sync COMMAND unit_test_bag_display_sync)
        set_tests_properties(unit_test_bag_display_sync PROPERTIES LABELS "ros2")
    endif()

    # BagSeriesLoader, SubplotManager bag mode and the playhead mapping.
    if(SPECTRA_ROS2_BAG AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_series_loader.cpp)
        add_executable(unit_test_bag_series_loader
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_bag_series_loader.cpp
        )
        target_link_libraries(unit_test_bag_series_loader PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_bag_series_loader PRIVATE cxx_std_20)
        target_include_directories(unit_test_bag_series_loader PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
        )
        target_compile_definitions(unit_test_bag_series_loader PRIVATE
            SPECTRA_ROS2_BAG
        )
        add_test(NAME unit_test_bag_series_loader COMMAND unit_test_bag_series_loader)
        set_tests_properties(unit_test_bag_series_loader PROPERTIES LABELS "ros2")
    endif()

    # RosScreenshotExport tests (E3) — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    # Writes real PNG files to /tmp to validate stb_image_write integration.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_screenshot_export.cpp)
        add_executable(unit_test_ros_screenshot_export
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_screenshot_export.cpp
        )
        target_link_libraries(unit_test_ros_screenshot_export PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_screenshot_export PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_screenshot_export PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_ros_screenshot_export PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_ros_screenshot_export COMMAND unit_test_ros_screenshot_export)
        set_tests_properties(unit_test_ros_screenshot_export PROPERTIES LABELS "ros2")
    endif()

    # ParamEditorPanel tests (F3) — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_param_editor_panel.cpp)
        add_executable(unit_test_param_editor_panel
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_param_editor_panel.cpp
        )
        target_link_libraries(unit_test_param_editor_panel PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_param_editor_panel PRIVATE cxx_std_20)
        target_include_directories(unit_test_param_editor_panel PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_param_editor_panel PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_param_editor_panel COMMAND unit_test_param_editor_panel)
        set_tests_properties(unit_test_param_editor_panel PROPERTIES LABELS "ros2")
    endif()

    # H1: Discovery + Introspection unit tests — requires ROS2 runtime for
    # graph queries; uses custom main() with shared RclcppEnvironment.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_discovery_introspection.cpp)
        add_executable(unit_test_discovery_introspection
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_discovery_introspection.cpp
        )
        target_link_libraries(unit_test_discovery_introspection PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_discovery_introspection PRIVATE cxx_std_20)
        target_include_directories(unit_test_discovery_introspection PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_discovery_introspection PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_discovery_introspection
                 COMMAND unit_test_discovery_introspection)
        set_tests_properties(unit_test_discovery_introspection
                             PROPERTIES LABELS "ros2")
    endif()

    # ServiceCaller + ServiceCallerPanel tests (F4) — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_service_caller.cpp)
        add_executable(unit_test_service_caller
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_service_caller.cpp
        )
        target_link_libraries(unit_test_service_caller PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_service_caller PRIVATE cxx_std_20)
        target_include_directories(unit_test_service_caller PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_service_caller PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_service_caller COMMAND unit_test_service_caller)
        set_tests_properties(unit_test_service_caller PROPERTIES LABELS "ros2")
    endif()

    # ServiceCaller real calls (rclcpp::GenericClient, ROS 2 Jazzy+) against an in-process
    # server, plus the introspection codec.  Needs rclcpp::init: custom main().
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_service_caller_call.cpp)
        add_executable(unit_test_service_caller_call
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_service_caller_call.cpp
        )
        target_link_libraries(unit_test_service_caller_call PRIVATE
            spectra_ros2_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_service_caller_call PRIVATE cxx_std_20)
        target_include_directories(unit_test_service_caller_call PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_service_caller_call PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_service_caller_call COMMAND unit_test_service_caller_call)
        set_tests_properties(unit_test_service_caller_call PROPERTIES LABELS "ros2")
    endif()

    # RosSession tests (G3) — pure C++ logic, no ROS2 runtime needed.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_session.cpp)
        add_executable(unit_test_ros_session
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_session.cpp
        )
        target_link_libraries(unit_test_ros_session PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_session PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_session PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_ros_session PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_ros_session COMMAND unit_test_ros_session)
        set_tests_properties(unit_test_ros_session PROPERTIES LABELS "ros2")
    endif()

    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_session_panels.cpp)
        add_executable(unit_test_ros_session_panels
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_ros_session_panels.cpp
        )
        target_link_libraries(unit_test_ros_session_panels PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_ros_session_panels PRIVATE cxx_std_20)
        target_include_directories(unit_test_ros_session_panels PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        add_test(NAME unit_test_ros_session_panels COMMAND unit_test_ros_session_panels)
        set_tests_properties(unit_test_ros_session_panels PROPERTIES LABELS "ros2")
    endif()

    # LogViewerPanel + RosLogViewer tests (F5) — pure C++ logic, no ROS2 runtime.
    # Uses gtest_main (no custom main) since no RclcppEnvironment is required.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_log_viewer.cpp)
        add_executable(unit_test_log_viewer
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_log_viewer.cpp
        )
        target_link_libraries(unit_test_log_viewer PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_log_viewer PRIVATE cxx_std_20)
        target_include_directories(unit_test_log_viewer PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_log_viewer PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_log_viewer COMMAND unit_test_log_viewer)
        set_tests_properties(unit_test_log_viewer PROPERTIES LABELS "ros2")
    endif()

    # DiagnosticsPanel tests (F6) — pure C++ logic, no ROS2 runtime needed.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_diagnostics_panel.cpp)
        add_executable(unit_test_diagnostics_panel
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_diagnostics_panel.cpp
        )
        target_link_libraries(unit_test_diagnostics_panel PRIVATE
            spectra_ros2_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_diagnostics_panel PRIVATE cxx_std_20)
        target_include_directories(unit_test_diagnostics_panel PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_diagnostics_panel PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_diagnostics_panel COMMAND unit_test_diagnostics_panel)
        set_tests_properties(unit_test_diagnostics_panel PROPERTIES LABELS "ros2")
    endif()

    # ROS2 runtime tests share the process-global DDS graph and flake under parallel ctest.
    set(SPECTRA_ROS2_DDS_RUNTIME_TESTS
        unit_test_ros2_bridge
        unit_test_topic_discovery
        unit_test_message_introspector
        unit_test_generic_subscriber
        unit_test_topic_subscription_hub
        unit_test_topic_echo_panel
        unit_test_ros_plot_manager
        unit_test_phase_a_integration
        unit_test_bag_reader
        unit_test_bag_recorder
        unit_test_service_caller_call
        unit_test_node_graph_panel
        unit_test_subplot_manager
        unit_test_phase_c_integration
        unit_test_ros_clipboard_export
        unit_test_bag_player
        unit_test_bag_display_sync
        unit_test_bag_series_loader
        unit_test_discovery_introspection
        unit_test_log_viewer
        unit_test_ros_core
        unit_test_ros_topic_provider
        unit_test_ros_bag_plots
    )
    foreach(_ros2_runtime_test IN LISTS SPECTRA_ROS2_DDS_RUNTIME_TESTS)
        if(TEST ${_ros2_runtime_test})
            set_tests_properties(${_ros2_runtime_test} PROPERTIES RESOURCE_LOCK ros2_dds)
        endif()
    endforeach()

endif()

# PX4 / ULog adapter tests — only built when SPECTRA_USE_PX4 is ON.
# Pure C++ — no PX4 hardware, no MAVLink network, no ImGui context needed.
if(SPECTRA_USE_PX4)
    # PX4 panel helpers — Parameters sorting and stable live-row widget IDs.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_panel_helpers.cpp)
        add_executable(unit_test_px4_panel_helpers
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_panel_helpers.cpp
        )
        target_link_libraries(unit_test_px4_panel_helpers PRIVATE
            spectra_px4_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_px4_panel_helpers PRIVATE cxx_std_20)
        target_include_directories(unit_test_px4_panel_helpers PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
        )
        add_test(NAME unit_test_px4_panel_helpers COMMAND unit_test_px4_panel_helpers)
        set_tests_properties(unit_test_px4_panel_helpers PROPERTIES LABELS "px4")
    endif()

    # Px4PlotManager tests — field management and data extraction.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_plot_manager.cpp)
        add_executable(unit_test_px4_plot_manager
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_plot_manager.cpp
        )
        target_link_libraries(unit_test_px4_plot_manager PRIVATE
            spectra_px4_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_px4_plot_manager PRIVATE cxx_std_20)
        target_include_directories(unit_test_px4_plot_manager PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_px4_plot_manager PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_px4_plot_manager COMMAND unit_test_px4_plot_manager)
        set_tests_properties(unit_test_px4_plot_manager PROPERTIES LABELS "px4")
    endif()

    # Px4Bridge tests — state machine and telemetry channel ring buffer.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_bridge.cpp)
        add_executable(unit_test_px4_bridge
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_bridge.cpp
        )
        target_link_libraries(unit_test_px4_bridge PRIVATE
            spectra_px4_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_px4_bridge PRIVATE cxx_std_20)
        target_include_directories(unit_test_px4_bridge PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_px4_bridge PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_px4_bridge COMMAND unit_test_px4_bridge)
        set_tests_properties(unit_test_px4_bridge PROPERTIES LABELS "px4")
    endif()

    # MAVLink table and frames; UDP, TCP and serial links over loopback.
    foreach(_mavlink_test IN ITEMS mavlink_codec mavlink_transport)
        add_executable(unit_test_${_mavlink_test}
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_${_mavlink_test}.cpp
        )
        target_link_libraries(unit_test_${_mavlink_test} PRIVATE
            spectra_px4_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_${_mavlink_test} PRIVATE cxx_std_20)
        target_include_directories(unit_test_${_mavlink_test} PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        if(WIN32)
            target_link_libraries(unit_test_${_mavlink_test} PRIVATE ws2_32)
        endif()
        add_test(NAME unit_test_${_mavlink_test} COMMAND unit_test_${_mavlink_test})
        set_tests_properties(unit_test_${_mavlink_test} PROPERTIES LABELS "px4")
    endforeach()

    # Px4AppShell tests — argument parsing and offline ULog open flow.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_app_shell.cpp)
        add_executable(unit_test_px4_app_shell
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_app_shell.cpp
        )
        target_link_libraries(unit_test_px4_app_shell PRIVATE
            spectra_px4_adapter
            GTest::gtest
        )
        target_compile_features(unit_test_px4_app_shell PRIVATE cxx_std_20)
        target_include_directories(unit_test_px4_app_shell PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        target_compile_definitions(unit_test_px4_app_shell PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        )
        add_test(NAME unit_test_px4_app_shell COMMAND unit_test_px4_app_shell)
        set_tests_properties(unit_test_px4_app_shell PROPERTIES LABELS "px4")
    endif()

    # Px4Session � session file, restore / autosave and layout presets.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_session.cpp)
        add_executable(unit_test_px4_session
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_session.cpp
        )
        target_link_libraries(unit_test_px4_session PRIVATE
            spectra_px4_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_px4_session PRIVATE cxx_std_20)
        target_include_directories(unit_test_px4_session PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
        )
        add_test(NAME unit_test_px4_session COMMAND unit_test_px4_session)
        set_tests_properties(unit_test_px4_session PROPERTIES LABELS "px4")
    endif()

    # Built-in presets (JSON data, any_of alternatives, twin axes) and the
    # ulog:// binding resolver.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_presets.cpp)
        add_executable(unit_test_px4_presets
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_presets.cpp
        )
        target_link_libraries(unit_test_px4_presets PRIVATE
            spectra_px4_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_px4_presets PRIVATE cxx_std_20)
        target_include_directories(unit_test_px4_presets PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
        )
        add_test(NAME unit_test_px4_presets COMMAND unit_test_px4_presets)
        set_tests_properties(unit_test_px4_presets PROPERTIES LABELS "px4")
    endif()

    # Derived signals and user formulas - quaternion to Euler, resampling,
    # tracking error, formulas, and their use through the plot manager, the
    # Attitude Tracking preset, the session file and Px4AppShell::add_formula.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_derived.cpp)
        add_executable(unit_test_px4_derived
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_derived.cpp
        )
        target_link_libraries(unit_test_px4_derived PRIVATE
            spectra_px4_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_px4_derived PRIVATE cxx_std_20)
        target_include_directories(unit_test_px4_derived PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        add_test(NAME unit_test_px4_derived COMMAND unit_test_px4_derived)
        set_tests_properties(unit_test_px4_derived PROPERTIES LABELS "px4")
    endif()

    # Spectrum and Trajectory subplot kinds - the pure data step and kind names.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_plot_kinds.cpp)
        add_executable(unit_test_px4_plot_kinds
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_plot_kinds.cpp
        )
        target_link_libraries(unit_test_px4_plot_kinds PRIVATE
            spectra_px4_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_px4_plot_kinds PRIVATE cxx_std_20)
        target_include_directories(unit_test_px4_plot_kinds PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
            ${CMAKE_CURRENT_SOURCE_DIR}/util
        )
        add_test(NAME unit_test_px4_plot_kinds COMMAND unit_test_px4_plot_kinds)
        set_tests_properties(unit_test_px4_plot_kinds PROPERTIES LABELS "px4")
    endif()

    # Px4Timeline - flight-mode spans and events of a loaded ULog.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_timeline.cpp)
        add_executable(unit_test_px4_timeline
            ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_px4_timeline.cpp
        )
        target_link_libraries(unit_test_px4_timeline PRIVATE
            spectra_px4_adapter
            GTest::gtest_main
        )
        target_compile_features(unit_test_px4_timeline PRIVATE cxx_std_20)
        target_include_directories(unit_test_px4_timeline PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/px4
        )
        add_test(NAME unit_test_px4_timeline COMMAND unit_test_px4_timeline)
        set_tests_properties(unit_test_px4_timeline PROPERTIES LABELS "px4")
    endif()

    # Parameters table model + .params export, headless CSV export and its
    # command-line parsing, and the one-call PSD helpers.
    foreach(_px4_tool_test test_px4_param_tools test_px4_csv_export)
        if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/${_px4_tool_test}.cpp)
            add_executable(unit_${_px4_tool_test} ${CMAKE_CURRENT_SOURCE_DIR}/unit/${_px4_tool_test}.cpp)
            target_link_libraries(unit_${_px4_tool_test} PRIVATE spectra_px4_adapter GTest::gtest_main)
            target_compile_features(unit_${_px4_tool_test} PRIVATE cxx_std_20)
            target_include_directories(unit_${_px4_tool_test} PRIVATE
                ${CMAKE_SOURCE_DIR}/src
                ${CMAKE_SOURCE_DIR}/src/adapters/px4
            )
            add_test(NAME unit_${_px4_tool_test} COMMAND unit_${_px4_tool_test})
            set_tests_properties(unit_${_px4_tool_test} PROPERTIES LABELS "px4")
        endif()
    endforeach()

    # PX4 viewer on the committed ULog fixture (tests/data/ulog): click-to-sort
    # of the Parameters table through Dear ImGui (no display) and ULog file
    # drops routed through the WindowManager's shared drop dispatch.
    if(SPECTRA_USE_IMGUI AND DEFINED imgui_SOURCE_DIR)
        foreach(_px4_test test_px4_ulog_sorting test_px4_file_drop)
            if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/${_px4_test}.cpp)
                add_executable(unit_${_px4_test} ${CMAKE_CURRENT_SOURCE_DIR}/unit/${_px4_test}.cpp)
                target_link_libraries(unit_${_px4_test} PRIVATE spectra_px4_adapter GTest::gtest_main)
                target_compile_features(unit_${_px4_test} PRIVATE cxx_std_20)
                target_include_directories(unit_${_px4_test} PRIVATE
                    ${CMAKE_SOURCE_DIR}/src
                    ${CMAKE_SOURCE_DIR}/src/adapters/px4
                    ${CMAKE_BINARY_DIR}/generated
                    ${imgui_SOURCE_DIR}
                    ${imgui_SOURCE_DIR}/backends
                )
                target_compile_definitions(unit_${_px4_test} PRIVATE
                    SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
                )
                add_test(NAME unit_${_px4_test} COMMAND unit_${_px4_test})
                set_tests_properties(unit_${_px4_test} PROPERTIES LABELS "px4")
            endif()
        endforeach()
    endif()
endif()

# QA Agents (interactive/manual harnesses; the design review and soak are CTest tests)
option(SPECTRA_BUILD_QA_AGENT "Build QA stress testing agent" OFF)
if(SPECTRA_BUILD_QA_AGENT)
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/qa/qa_agent.cpp)
        add_executable(spectra_qa_agent qa/qa_agent.cpp)
        target_link_libraries(spectra_qa_agent PRIVATE spectra)
        # glfw is PRIVATE to the spectra library target, so its include
        # directories don't propagate here — link directly so the GLFW/glfw3.h
        # include in qa_agent.cpp resolves with the bundled (FetchContent) GLFW.
        if(SPECTRA_USE_GLFW AND DEFINED _spectra_glfw_link)
            target_link_libraries(spectra_qa_agent PRIVATE ${_spectra_glfw_link})
        endif()
        target_compile_features(spectra_qa_agent PRIVATE cxx_std_20)
        target_include_directories(spectra_qa_agent PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_CURRENT_SOURCE_DIR}/util
            ${imgui_SOURCE_DIR}
            ${imgui_SOURCE_DIR}/backends
        )
        target_compile_definitions(spectra_qa_agent PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
            $<$<BOOL:${SPECTRA_USE_FFMPEG}>:SPECTRA_USE_FFMPEG>
            $<$<BOOL:${SPECTRA_USE_IMGUI}>:SPECTRA_USE_IMGUI>
        )

        # Design review: 65 named captures, each proved by semantic assertions
        # (menu open, hover/crosshair, panels closed, UI scale...).  Runs under
        # Xvfb + lavapipe with an isolated SPECTRA_CONFIG_DIR; fails on any failed
        # assertion.
        if(SPECTRA_USE_GLFW AND SPECTRA_USE_IMGUI AND NOT WIN32)
            add_test(NAME qa_design_review
                COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/qa/run_design_review.sh
                        $<TARGET_FILE:spectra_qa_agent>
                        ${CMAKE_CURRENT_BINARY_DIR}/qa_design_review)
            set_tests_properties(qa_design_review PROPERTIES
                LABELS "gpu;qa"
                RESOURCE_LOCK gpu
                SKIP_RETURN_CODE 77
                TIMEOUT 900)

            # Soak: 3 scenarios x 12 iterations in one process each; fails when
            # the RSS (0.5 MB/iter) or in-use heap (0.05 MB/iter) slope after
            # 2 warm-up iterations keeps growing.  See qa/run_soak.sh.
            add_test(NAME qa_soak
                COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/qa/run_soak.sh
                        $<TARGET_FILE:spectra_qa_agent>
                        ${CMAKE_CURRENT_BINARY_DIR}/qa_soak)
            set_tests_properties(qa_soak PROPERTIES
                LABELS "gpu;qa"
                RESOURCE_LOCK gpu
                SKIP_RETURN_CODE 77
                TIMEOUT 300)
        endif()
    endif()

    if(SPECTRA_USE_ROS2 AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/qa/ros_qa_agent.cpp)
        add_executable(spectra_ros_qa_agent qa/ros_qa_agent.cpp)
        target_link_libraries(spectra_ros_qa_agent PRIVATE spectra_ros2_adapter)
        target_compile_features(spectra_ros_qa_agent PRIVATE cxx_std_20)
        target_include_directories(spectra_ros_qa_agent PRIVATE
            ${CMAKE_SOURCE_DIR}/src
            ${CMAKE_SOURCE_DIR}/src/adapters/ros2
            ${CMAKE_CURRENT_SOURCE_DIR}/util
            ${imgui_SOURCE_DIR}
            ${imgui_SOURCE_DIR}/backends
        )
        target_compile_definitions(spectra_ros_qa_agent PRIVATE
            SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
            $<$<BOOL:${SPECTRA_USE_FFMPEG}>:SPECTRA_USE_FFMPEG>
            $<$<BOOL:${SPECTRA_USE_IMGUI}>:SPECTRA_USE_IMGUI>
        )
    endif()
endif()

# Shipped crosshair overlay example drawn into a real ImGui draw list.
if(TARGET overlay_crosshair AND DEFINED imgui_SOURCE_DIR AND NOT WIN32
   AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_example_overlay_crosshair.cpp)
    add_spectra_test(unit test_example_overlay_crosshair)
    target_include_directories(unit_test_example_overlay_crosshair SYSTEM PRIVATE
        ${imgui_SOURCE_DIR})
    target_compile_definitions(unit_test_example_overlay_crosshair PRIVATE
        SPECTRA_EXAMPLE_OVERLAY_CROSSHAIR_PATH="$<TARGET_FILE:overlay_crosshair>")
    add_dependencies(unit_test_example_overlay_crosshair overlay_crosshair)
    # Export the host's C ABI + ImGui symbols so the plug-in binds to the test's
    # copies (and its ImGui context) instead of the static copy linked into it.
    target_link_options(unit_test_example_overlay_crosshair PRIVATE -rdynamic)
endif()

# format_project.sh (`make check-format`) must fail on misformatted files and on a
# missing / wrong-version clang-format. CPU only; skips without clang-format 18.
# Not registered on native Windows, where `bash` may resolve to the WSL launcher.
if(NOT WIN32)
    find_program(SPECTRA_BASH bash)
    if(SPECTRA_BASH)
        add_test(NAME format_gate
            COMMAND ${SPECTRA_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/format_gate_test.sh
                    ${CMAKE_SOURCE_DIR}/format_project.sh ${CMAKE_SOURCE_DIR}/.clang-format)
        set_tests_properties(format_gate PROPERTIES
            LABELS "format"
            SKIP_RETURN_CODE 77
            TIMEOUT 60)
        add_test(NAME ros_launcher
            COMMAND ${SPECTRA_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/ros_launcher_test.sh
                    ${CMAKE_SOURCE_DIR}/packaging/ros/launcher.sh.in)
        set_tests_properties(ros_launcher PROPERTIES LABELS "packaging" TIMEOUT 60)
        if(TARGET spectra-ros)
            add_test(NAME ros_start_program
                COMMAND ${SPECTRA_BASH} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/ros_start_program_test.sh
                        $<TARGET_FILE:spectra-ros>)
            set_tests_properties(ros_start_program PROPERTIES LABELS "ros2" TIMEOUT 60)
        endif()
    endif()
endif()

# find_package(spectra) from a downstream project: configure and build
# tests/consumer against the build-tree package.  Catches usage requirements
# missing from the exported targets (C++ standard, include dirs, link deps).
# (No build-tree package exists with a bundled SDL3, see the top-level file.)
if(SPECTRA_INSTALL AND NOT (SPECTRA_USE_SDL3 AND NOT SPECTRA_SDL3_FROM_SYSTEM))
    # The consumer is its own CMake project: hand it this build's toolchain
    # settings (sanitizer flags among them, or its link against the
    # instrumented libspectra fails) and, for multi-config generators, the
    # configuration under test (the default, Debug, may not have been built).
    set(_consumer_options
        -Dspectra_DIR=${CMAKE_BINARY_DIR}
        -DCMAKE_BUILD_TYPE=$<CONFIG>
        -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
        "-DCMAKE_CXX_FLAGS=${CMAKE_CXX_FLAGS}"
        "-DCMAKE_EXE_LINKER_FLAGS=${CMAKE_EXE_LINKER_FLAGS}")
    if(CMAKE_MSVC_RUNTIME_LIBRARY)
        list(APPEND _consumer_options
             "-DCMAKE_MSVC_RUNTIME_LIBRARY=${CMAKE_MSVC_RUNTIME_LIBRARY}")
    endif()
    set(_consumer_generator --build-generator ${CMAKE_GENERATOR})
    if(CMAKE_GENERATOR_PLATFORM)
        list(APPEND _consumer_generator --build-generator-platform ${CMAKE_GENERATOR_PLATFORM})
    endif()
    if(CMAKE_GENERATOR_TOOLSET)
        list(APPEND _consumer_generator --build-generator-toolset ${CMAKE_GENERATOR_TOOLSET})
    endif()
    add_test(NAME package_consumer
        COMMAND ${CMAKE_CTEST_COMMAND}
            --build-and-test ${CMAKE_CURRENT_SOURCE_DIR}/consumer
                             ${CMAKE_CURRENT_BINARY_DIR}/consumer_build
            ${_consumer_generator}
            --build-project spectra_consumer
            --build-config $<CONFIG>
            --build-noclean
            --build-options ${_consumer_options}
            --test-command consumer)
    set_tests_properties(package_consumer PROPERTIES TIMEOUT 600 LABELS "package")
endif()

# Manual (interactive, not run by CTest) test programs
add_subdirectory(manual)

# The spectra executable exports Spectra's symbols for native plugins, and
# nothing of the third-party code compiled into it.
if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN AND TARGET spectra-app)
    add_test(NAME app_exports_clean
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/unit/check_app_exports.sh $<TARGET_FILE:spectra-app>)
    set_tests_properties(app_exports_clean PROPERTIES LABELS "packaging")
endif()

# Native plugin loader: mock same-build plugins (no Spectra library linked;
# they resolve Spectra from the test executable, which exports it like the
# spectra executable does).  Linux only.
if(UNIX AND NOT APPLE AND NOT EMSCRIPTEN AND SPECTRA_USE_IMGUI AND DEFINED imgui_SOURCE_DIR)
    set(_native_dir ${CMAKE_CURRENT_BINARY_DIR}/native_plugins)
    foreach(_mock mock_native_plugin mock_native_plugin_bad mock_native_other
                  mock_native_throw mock_native_throw_create)
        if(_mock STREQUAL "mock_native_other")
            add_library(${_mock} MODULE unit/mock_native_plugin.cpp)
        elseif(_mock MATCHES "^mock_native_throw")
            add_library(${_mock} MODULE unit/mock_native_plugin_throw.cpp)
            if(_mock STREQUAL "mock_native_throw_create")
                target_compile_definitions(${_mock} PRIVATE MOCK_THROW_IN_CREATE)
            endif()
        else()
            add_library(${_mock} MODULE unit/${_mock}.cpp)
        endif()
        spectra_native_plugin_usage(${_mock})
        set_target_properties(${_mock} PROPERTIES PREFIX "lib" LIBRARY_OUTPUT_DIRECTORY ${_native_dir})
    endforeach()
    foreach(_m IN ITEMS "mock|mock_native_plugin" "mock_bad|mock_native_plugin_bad" "mock_other|mock_native_other"
            "mock_throw|mock_native_throw" "mock_throw_create|mock_native_throw_create")
        string(REPLACE "|" ";" _m "${_m}")
        list(GET _m 0 _file)
        list(GET _m 1 _lib)
        file(CONFIGURE OUTPUT ${_native_dir}/${_file}.plugin.json
            CONTENT "{\"name\": \"${_file}\", \"kind\": \"native\", \"library\": \"lib${_lib}.so\", \"version\": \"1.0\", \"build_id\": \"${SPECTRA_BUILD_ID}\"}
")
    endforeach()

    add_spectra_test(unit test_native_plugin_loader)
    target_link_libraries(unit_test_native_plugin_loader PRIVATE ${CMAKE_DL_LIBS})
    target_include_directories(unit_test_native_plugin_loader SYSTEM PRIVATE ${imgui_SOURCE_DIR})
    target_compile_definitions(unit_test_native_plugin_loader PRIVATE
        SPECTRA_TEST_NATIVE_PLUGIN_DIR="${_native_dir}")
    spectra_export_host_symbols(unit_test_native_plugin_loader)
    if(CMAKE_EXE_LINKER_FLAGS MATCHES "static-libstdc")
        # The executable carries its own C++ runtime (release builds): an
        # exception thrown in a plugin cannot be caught in it.
        target_compile_definitions(unit_test_native_plugin_loader PRIVATE
            SPECTRA_TEST_STATIC_CXX_RUNTIME)
    endif()
    add_dependencies(unit_test_native_plugin_loader
        mock_native_plugin mock_native_plugin_bad mock_native_other
        mock_native_throw mock_native_throw_create)
endif()

# The PX4 plugin of spectra and spectra-window, loaded from its manifest into a
# test executable that exports Spectra like they do and links no PX4 code.
if(TARGET spectra_px4_plugin)
    add_spectra_test(unit test_px4_plugin)
    target_link_libraries(unit_test_px4_plugin PRIVATE ${CMAKE_DL_LIBS})
    target_include_directories(unit_test_px4_plugin SYSTEM PRIVATE ${imgui_SOURCE_DIR})
    target_compile_definitions(unit_test_px4_plugin PRIVATE
        SPECTRA_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        SPECTRA_TEST_PX4_PLUGIN_DIR="${CMAKE_BINARY_DIR}/plugins")
    spectra_export_host_symbols(unit_test_px4_plugin)
    add_dependencies(unit_test_px4_plugin spectra_px4_plugin)
    add_test(NAME px4_plugin_no_spectra_copy
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/unit/check_plugin_no_spectra_copy.sh
                $<TARGET_FILE:spectra-app> $<TARGET_FILE:spectra_px4_plugin>)
    set_tests_properties(unit_test_px4_plugin px4_plugin_no_spectra_copy PROPERTIES LABELS "px4")
endif()

# The main app's ROS 2 plugin, loaded from its manifest as the app loads it.
# The test executable exports Spectra like the app and links rclcpp (to probe
# the ROS graph) but no ROS adapter code.
if(TARGET spectra_ros_plugin AND TARGET spectra-app)
    find_package(rclcpp REQUIRED)
    add_executable(unit_test_ros_plugin unit/test_ros_plugin.cpp)
    target_link_libraries(unit_test_ros_plugin PRIVATE
        spectra GTest::gtest rclcpp::rclcpp ${CMAKE_DL_LIBS})
    target_compile_features(unit_test_ros_plugin PRIVATE cxx_std_20)
    target_include_directories(unit_test_ros_plugin PRIVATE
        ${CMAKE_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/util
        ${CMAKE_BINARY_DIR}/generated)
    target_include_directories(unit_test_ros_plugin SYSTEM PRIVATE ${imgui_SOURCE_DIR})
    target_compile_definitions(unit_test_ros_plugin PRIVATE
        SPECTRA_TEST_ROS_PLUGIN_DIR="${SPECTRA_ROS_PLUGIN_DIR}"
        SPECTRA_TEST_ROS_DISTRO="${SPECTRA_ROS_PLUGIN_DISTRO}"
        SPECTRA_TEST_ROS_PRESET_DIR="${CMAKE_SOURCE_DIR}/sessions/presets")
    if(SPECTRA_ROS2_BAG)
        # The bag tests write a bag (ROS libraries only, no adapter code).
        target_link_libraries(unit_test_ros_plugin PRIVATE spectra_ros_deps)
    endif()
    spectra_export_host_symbols(unit_test_ros_plugin)
    add_dependencies(unit_test_ros_plugin spectra_ros_plugin)
    add_test(NAME unit_test_ros_plugin COMMAND unit_test_ros_plugin)
    set_tests_properties(unit_test_ros_plugin PROPERTIES LABELS "ros2" RESOURCE_LOCK ros2_dds)

    add_test(NAME ros_plugin_no_spectra_copy
        COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/unit/check_plugin_no_spectra_copy.sh
                $<TARGET_FILE:spectra-app> $<TARGET_FILE:spectra_ros_plugin>)
    set_tests_properties(ros_plugin_no_spectra_copy PROPERTIES LABELS "ros2")
endif()
