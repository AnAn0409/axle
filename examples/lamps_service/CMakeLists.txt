cmake_minimum_required(VERSION 3.16)
project(lamps_service CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT TARGET axle)
  find_package(axle REQUIRED PATHS "${CMAKE_CURRENT_LIST_DIR}/../../lib/cmake/axle" NO_DEFAULT_PATH)
  set(AXLE_SHARED axle::axle_shared)
else()
  set(AXLE_SHARED axle_shared)
endif()

# Zero-maintenance: GLOB src/*.cpp (processors + generated routes + extend). Headers in
# include/. Adding a command -> edit the interface definition + regenerate; no CMake edit (CONFIGURE_DEPENDS).
file(GLOB SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")

# Host mode: MODULE loaded by the fixed axle_host binary (no main in the business).
add_library(lamps_plugin MODULE plugin_entry.cpp ${SOURCES})
target_include_directories(lamps_plugin PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(lamps_plugin PRIVATE ${AXLE_SHARED})
set_target_properties(lamps_plugin PROPERTIES PREFIX "" WINDOWS_EXPORT_ALL_SYMBOLS ON
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
