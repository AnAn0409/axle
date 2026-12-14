# Axle SDK package config (prebuilt SDK tarball).
# Usage: find_package(axle REQUIRED PATHS <sdk>/lib/cmake/axle NO_DEFAULT_PATH)
#        target_link_libraries(app PRIVATE axle::axle)          # static, library mode
#        target_link_libraries(my_plugin PRIVATE axle::axle_shared)  # plugin mode
get_filename_component(AXLE_SDK_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(AXLE_INCLUDE_DIR "${AXLE_SDK_ROOT}/include")

include(CMakeFindDependencyMacro)
find_dependency(Threads)
# The static libaxle.a embeds the libcurl-backed client, so a consumer's final
# link needs libcurl. The public headers are curl-free (pimpl), so consumers do
# not need curl headers for their own code — only the link dependency.
find_dependency(CURL)

if(NOT TARGET axle::axle)
  add_library(axle::axle STATIC IMPORTED)
  set_target_properties(axle::axle PROPERTIES
    IMPORTED_LOCATION "${AXLE_SDK_ROOT}/lib/libaxle.a"
    INTERFACE_INCLUDE_DIRECTORIES "${AXLE_INCLUDE_DIR}"
    INTERFACE_LINK_LIBRARIES "Threads::Threads;CURL::libcurl")
endif()

if(NOT TARGET axle::axle_shared)
  add_library(axle::axle_shared SHARED IMPORTED)
  set_target_properties(axle::axle_shared PROPERTIES
    IMPORTED_LOCATION "${AXLE_SDK_ROOT}/lib/libaxle_shared.so"
    INTERFACE_INCLUDE_DIRECTORIES "${AXLE_INCLUDE_DIR}")
endif()

# platform adapters (systemd). Static; links the static axle (library mode).
if(NOT TARGET axle::axle_adapters)
  add_library(axle::axle_adapters STATIC IMPORTED)
  set_target_properties(axle::axle_adapters PROPERTIES
    IMPORTED_LOCATION "${AXLE_SDK_ROOT}/lib/libaxle_adapters.a"
    INTERFACE_INCLUDE_DIRECTORIES "${AXLE_INCLUDE_DIR}"
    INTERFACE_LINK_LIBRARIES "axle::axle")
endif()

set(axle_FOUND TRUE)
