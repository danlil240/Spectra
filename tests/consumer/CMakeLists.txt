# A minimal downstream project, exactly as the README shows: no C++ standard
# and no Spectra-specific definitions set by the consumer.  Configured and
# built by the CTest "package_consumer" against the build-tree package
# (-Dspectra_DIR=<build dir>).
cmake_minimum_required(VERSION 3.20)
project(spectra_consumer CXX)

find_package(spectra CONFIG REQUIRED)

add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE spectra::spectra)

# A plugin, as docs/plugin_developer_guide.md shows it.
add_library(consumer_plugin SHARED plugin.cpp)
set_target_properties(consumer_plugin PROPERTIES PREFIX "")
target_compile_features(consumer_plugin PRIVATE cxx_std_20)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_include_directories(consumer_plugin PRIVATE
        $<TARGET_PROPERTY:spectra::spectra,INTERFACE_INCLUDE_DIRECTORIES>)
else()
    target_link_libraries(consumer_plugin PRIVATE spectra::spectra)
endif()

# -DSPECTRA_CONSUMER_INSTALLED_PACKAGE=ON when spectra_DIR is an installed
# package: also checks that no internal build definition reaches consumers.
option(SPECTRA_CONSUMER_INSTALLED_PACKAGE "spectra_DIR points to an installed package" OFF)
if(SPECTRA_CONSUMER_INSTALLED_PACKAGE)
    target_compile_definitions(consumer PRIVATE SPECTRA_CONSUMER_INSTALLED_PACKAGE)
endif()
