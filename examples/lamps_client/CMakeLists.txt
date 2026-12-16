cmake_minimum_required(VERSION 3.16)
project(lamps_client CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT TARGET axle)
  find_package(axle REQUIRED PATHS "${CMAKE_CURRENT_LIST_DIR}/../../lib/cmake/axle" NO_DEFAULT_PATH)
  set(AXLE_LIB axle::axle)
else()
  set(AXLE_LIB axle)
endif()

# Client demo: an ordinary executable linking the static axle (the libcurl
# transport propagates transitively). Output next to axle_host for easy running.
add_executable(lamps_client client_demo.cpp)
target_link_libraries(lamps_client PRIVATE ${AXLE_LIB})
set_target_properties(lamps_client PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
