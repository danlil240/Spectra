# A minimal downstream project, exactly as the README shows: no C++ standard
# and no Spectra-specific definitions set by the consumer.  Configured and
# built by the CTest "package_consumer" against the build-tree package
# (-Dspectra_DIR=<build dir>).
cmake_minimum_required(VERSION 3.20)
project(spectra_consumer CXX)

find_package(spectra CONFIG REQUIRED)

add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE spectra::spectra)

# -DSPECTRA_CONSUMER_INSTALLED_PACKAGE=ON when spectra_DIR is an installed
# package: also checks that no internal build definition reaches consumers.
option(SPECTRA_CONSUMER_INSTALLED_PACKAGE "spectra_DIR points to an installed package" OFF)
if(SPECTRA_CONSUMER_INSTALLED_PACKAGE)
    target_compile_definitions(consumer PRIVATE SPECTRA_CONSUMER_INSTALLED_PACKAGE)
endif()
