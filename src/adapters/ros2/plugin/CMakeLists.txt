# libspectra_ros.so: the main app's ROS 2 plugin.  It carries the ROS adapter
# core (spectra_ros_core_objects) and links ROS, but no Spectra library: its
# Spectra symbols resolve from the spectra executable that loads it.  The
# manifest beside it names the ROS distro it was built for, so the app loads it
# only with that distro sourced.

set(_ros_distro "$ENV{ROS_DISTRO}")
if(NOT _ros_distro)
    message(FATAL_ERROR
        "SPECTRA_BUILD_ROS_PLUGIN is ON but ROS_DISTRO is not set: source "
        "/opt/ros/<distro>/setup.bash before configuring, or pass "
        "-DSPECTRA_BUILD_ROS_PLUGIN=OFF.")
endif()

add_library(spectra_ros_plugin MODULE
    ros_plugin.cpp
    ros_plugin_window.cpp
    ros_plugin_window_state.cpp
    stb_image_impl.cpp
    ${CMAKE_SOURCE_DIR}/third_party/tinyfiledialogs.cpp
    $<TARGET_OBJECTS:spectra_ros_core_objects>
)
# The bag dialogs.  The executable keeps its tinyfiledialogs local, so the
# plugin carries its own, hidden.
set_source_files_properties(${CMAKE_SOURCE_DIR}/third_party/tinyfiledialogs.cpp
    TARGET_DIRECTORY spectra_ros_plugin
    PROPERTIES COMPILE_OPTIONS "-fvisibility=hidden")
spectra_native_plugin_usage(spectra_ros_plugin)
target_link_libraries(spectra_ros_plugin PRIVATE spectra_ros_deps)
target_include_directories(spectra_ros_plugin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${SPECTRA_ROS_PRIVATE_INCLUDES}
)
set_target_properties(spectra_ros_plugin PROPERTIES
    PREFIX "lib"
    OUTPUT_NAME spectra_ros
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/plugins
)

set(_ros_plugin_manifest ${CMAKE_BINARY_DIR}/plugins/spectra_ros.plugin.json)
file(CONFIGURE OUTPUT ${_ros_plugin_manifest}
    CONTENT "{
  \"name\": \"ROS 2\",
  \"kind\": \"native\",
  \"library\": \"libspectra_ros.so\",
  \"version\": \"@SPECTRA_VERSION@\",
  \"build_id\": \"@SPECTRA_BUILD_ID@\",
  \"requires_env\": {\"ROS_DISTRO\": \"@_ros_distro@\"},
  \"requires_hint\": \"ROS 2 @_ros_distro@: source /opt/ros/@_ros_distro@/setup.bash\",
  \"env_libraries\": {\"RMW_IMPLEMENTATION\": \"lib*.so\"},
  \"file_extensions\": [\"db3\", \"mcap\", \"spectra-ros-session\"],
  \"opens_directories\": true,
  \"opt_in\": true,
  \"description\": \"ROS 2 topics, TF, 3D scene, bags, parameters and services\"
}
"
    @ONLY)

# Part of the spectra-ros add-on package, not of spectra itself.
install(TARGETS spectra_ros_plugin
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/spectra/plugins COMPONENT ros)
install(FILES ${_ros_plugin_manifest}
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/spectra/plugins COMPONENT ros)

set(SPECTRA_ROS_PLUGIN_DIR ${CMAKE_BINARY_DIR}/plugins PARENT_SCOPE)
set(SPECTRA_ROS_PLUGIN_DISTRO ${_ros_distro} PARENT_SCOPE)
message(STATUS "ROS 2 plugin: libspectra_ros.so for ROS 2 ${_ros_distro}")
