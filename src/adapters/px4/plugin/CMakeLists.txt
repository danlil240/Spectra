# libspectra_px4 (.so, .dll on Windows): the PX4 add-on as a loadable plugin of spectra and
# spectra-window.  It carries the objects of spectra_px4 and no Spectra
# library: its Spectra symbols resolve from the program that loads it.

add_library(spectra_px4_plugin MODULE
    px4_plugin_entry.cpp
    $<TARGET_OBJECTS:spectra_px4>
)
spectra_native_plugin_usage(spectra_px4_plugin)
if(WIN32)
    target_link_libraries(spectra_px4_plugin PRIVATE ws2_32)
endif()
set_target_properties(spectra_px4_plugin PROPERTIES
    PREFIX "lib"
    OUTPUT_NAME spectra_px4
    # $<1:...>: also with Visual Studio, beside the manifest.
    LIBRARY_OUTPUT_DIRECTORY $<1:${CMAKE_BINARY_DIR}/plugins>
)

set(_px4_plugin_manifest ${CMAKE_BINARY_DIR}/plugins/spectra_px4.plugin.json)
file(CONFIGURE OUTPUT ${_px4_plugin_manifest}
    CONTENT "{
  \"name\": \"PX4\",
  \"kind\": \"native\",
  \"library\": \"libspectra_px4@CMAKE_SHARED_MODULE_SUFFIX@\",
  \"version\": \"@SPECTRA_VERSION@\",
  \"build_id\": \"@SPECTRA_BUILD_ID@\",
  \"window_agent\": true,
  \"log_fields\": true,
  \"opt_in\": true,
  \"description\": \"PX4 flight logs (modes, events, parameters, presets) and live MAVLink\"
}
"
    @ONLY)

# Part of the spectra-px4 add-on package, not of spectra itself.
install(TARGETS spectra_px4_plugin
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}/spectra/plugins COMPONENT px4)
install(FILES ${_px4_plugin_manifest}
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/spectra/plugins COMPONENT px4)
