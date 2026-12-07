cmake_minimum_required(VERSION 3.22)
project(MapExplorationSync LANGUAGES CXX)

find_package(CabbirdSDK 1 CONFIG REQUIRED)
# Cabbird maps plugin DLLs manually and requires the dynamic CRT (/MD).
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

set(plugin_manifest "${CMAKE_CURRENT_SOURCE_DIR}/plugins/MapExplorationSync/manifest.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${plugin_manifest}")
file(READ "${plugin_manifest}" plugin_manifest_json)
foreach(field IN ITEMS id name author version)
    string(JSON PLUGIN_${field} GET "${plugin_manifest_json}" ${field})
    string(REPLACE "\\" "\\\\" PLUGIN_${field} "${PLUGIN_${field}}")
    string(REPLACE "\"" "\\\"" PLUGIN_${field} "${PLUGIN_${field}}")
endforeach()
configure_file(cmake/plugin_metadata.hpp.in generated/plugin_metadata.hpp @ONLY)

cabbird_add_plugin(MapExplorationSync
    SOURCES plugins/MapExplorationSync/plugin.cpp
    MANIFEST "${plugin_manifest}"
    PACKAGE_NAME MapExplorationSync
    OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/packages/MapExplorationSync")
target_compile_features(MapExplorationSync PRIVATE cxx_std_20)
target_include_directories(MapExplorationSync PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/plugins/MapExplorationSync"
    "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(MapExplorationSync PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX)
target_link_libraries(MapExplorationSync PRIVATE winhttp version)
if(MSVC)
    target_compile_options(MapExplorationSync PRIVATE /utf-8 /W4)
else()
    target_compile_options(MapExplorationSync PRIVATE -Wall -Wextra)
endif()
