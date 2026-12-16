cmake_minimum_required(VERSION 3.16)
project(axle LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Sanitizers (CI): none|address|undefined|thread. TSan and ASan are mutually exclusive.
set(AXLE_SANITIZER "none" CACHE STRING "Sanitizer: none|address|undefined|thread")
if(AXLE_SANITIZER STREQUAL "address")
  add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address)
elseif(AXLE_SANITIZER STREQUAL "undefined")
  add_compile_options(-fsanitize=undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=undefined)
elseif(AXLE_SANITIZER STREQUAL "thread")
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
endif()

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(AXLE_BUILD_EXAMPLES "Build examples" ON)

find_package(Threads REQUIRED)
# Client transport (unary / stream / download+resume / SSE) is libcurl. On Linux
# the system package satisfies this; on Windows see tools/build_curl_zig.sh.
find_package(CURL REQUIRED)

# Vendored cpp-httplib (single header). SYSTEM include suppresses upstream warnings.
# TLS/mTLS is enabled via AXLE_WITH_TLS below (defines CPPHTTPLIB_OPENSSL_SUPPORT).
add_library(httplib INTERFACE)
target_include_directories(httplib SYSTEM INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cpp-httplib)
if(WIN32)
  target_link_libraries(httplib INTERFACE ws2_32)
endif()
option(AXLE_WITH_TLS "Enable TLS/mTLS via OpenSSL" OFF)
if(AXLE_WITH_TLS)
  find_package(OpenSSL 3.0 REQUIRED)  # vendored httplib v0.70 needs OpenSSL >=3.0
  target_compile_definitions(httplib INTERFACE CPPHTTPLIB_OPENSSL_SUPPORT)
  target_link_libraries(httplib INTERFACE OpenSSL::SSL OpenSSL::Crypto)
endif()

# Vendored nlohmann/json (single header).
add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json SYSTEM INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/nlohmann-json/single_include)

# Vendored fmt (header-only mode).
add_library(fmt INTERFACE)
target_include_directories(fmt SYSTEM INTERFACE
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fmt/include)
target_compile_definitions(fmt INTERFACE FMT_HEADER_ONLY)

# Axle framework: one object set -> static lib (library mode) + shared lib (plugin mode).
set(AXLE_SOURCES
  src/model/status.cpp
  src/model/ctx.cpp
  src/model/request.cpp
  src/model/response.cpp
  src/router/router.cpp
  src/codec/codec.cpp
  src/filter/filter.cpp
  src/model/sse_stream.cpp
  src/exec/executor.cpp
  src/exec/completion.cpp
  src/host/config.cpp
  src/host/log.cpp
  src/host/server.cpp
  src/client/client.cpp)

add_library(axle_objs OBJECT ${AXLE_SOURCES})
target_include_directories(axle_objs PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_include_directories(axle_objs PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(axle_objs PUBLIC nlohmann_json Threads::Threads PRIVATE httplib fmt CURL::libcurl)
target_compile_options(axle_objs PRIVATE -Wall -Wextra)
set_target_properties(axle_objs PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(axle STATIC $<TARGET_OBJECTS:axle_objs>)
target_include_directories(axle PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(axle PUBLIC nlohmann_json Threads::Threads PRIVATE httplib fmt CURL::libcurl)

# Shared lib: host + business plugins link this single copy (plugin mode).
add_library(axle_shared SHARED $<TARGET_OBJECTS:axle_objs>)
target_include_directories(axle_shared PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(axle_shared PUBLIC nlohmann_json Threads::Threads PRIVATE httplib fmt CURL::libcurl)
set_target_properties(axle_shared PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)

if(AXLE_BUILD_EXAMPLES)
  # Reference interface-definition demo (host mode: lamps_plugin MODULE loaded by axle_host).
  add_subdirectory(examples/lamps_service)
  # Client demo: exercises axle::Client against the lamps service (both planes).
  add_subdirectory(examples/lamps_client)
endif()

# Plugin mode: generic host bin loads business .so plugins.
# compile the systemd adapter TU directly into the host (NOT link axle_adapters,
# which statically links axle): the host uses axle_shared, and plugins link that same
# shared copy — pulling a second static axle into the host would clash ABI with plugins.
add_executable(axle_host src/host/main.cpp adapters/systemd/systemd_agent.cpp)
target_include_directories(axle_host PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/adapters)
target_link_libraries(axle_host PRIVATE axle_shared)
# SDK: axle_host in bin/ finds libaxle_shared.so in ../lib (RPATH, no LD_LIBRARY_PATH).
set_target_properties(axle_host PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
if(UNIX AND NOT APPLE)
  target_link_libraries(axle_host PRIVATE dl)
endif()
if(AXLE_BUILD_EXAMPLES)
  add_executable(axle_test_plugin tests/unit/test_plugin.cpp)
  target_link_libraries(axle_test_plugin PRIVATE axle_shared)
  if(UNIX AND NOT APPLE)
    target_link_libraries(axle_test_plugin PRIVATE dl)
  endif()
  add_test(NAME plugin COMMAND axle_test_plugin $<TARGET_FILE:lamps_plugin>)
endif()

enable_testing()
add_executable(axle_tests tests/unit/test_core.cpp)
target_link_libraries(axle_tests PRIVATE axle)
add_test(NAME core COMMAND axle_tests)

# Platform adapters: null + systemd (hand-written sd_notify).
add_library(axle_adapters STATIC adapters/systemd/systemd_agent.cpp)
target_include_directories(axle_adapters PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR}/adapters)
target_link_libraries(axle_adapters PUBLIC axle)
add_executable(axle_test_platform tests/unit/test_platform.cpp)
target_link_libraries(axle_test_platform PRIVATE axle_adapters)
add_test(NAME platform COMMAND axle_test_platform)

add_executable(axle_test_client tests/unit/test_client.cpp)
target_link_libraries(axle_test_client PRIVATE axle)
add_test(NAME client COMMAND axle_test_client)

# Streaming: server-side file download + Range/206 (uses httplib::Client directly).
add_executable(axle_test_stream tests/unit/test_stream.cpp)
target_link_libraries(axle_test_stream PRIVATE axle httplib Threads::Threads)
add_test(NAME stream COMMAND axle_test_stream)

add_executable(axle_test_fault tests/unit/test_fault.cpp)
target_link_libraries(axle_test_fault PRIVATE axle)
add_test(NAME fault COMMAND axle_test_fault)

add_executable(axle_test_boundary tests/unit/test_boundary.cpp)
target_link_libraries(axle_test_boundary PRIVATE axle)
add_test(NAME boundary COMMAND axle_test_boundary)

# Host CLI + plugin fail-fast: invokes the real axle_host binary.
add_executable(axle_test_host tests/unit/test_host.cpp)
target_link_libraries(axle_test_host PRIVATE axle)
add_test(NAME host_cli COMMAND axle_test_host $<TARGET_FILE:axle_host>)

# Interface-definition demo tests (lamps_service: one processor per command, sync/async/sse + shared context).
if(AXLE_BUILD_EXAMPLES)
  add_executable(axle_test_lamps_service tests/unit/test_lamps_service.cpp
    examples/lamps_service/src/lamps_id_processor.cpp
    examples/lamps_service/src/lamps_query_processor.cpp
    examples/lamps_service/src/lamps_open_processor.cpp
    examples/lamps_service/src/lamps_close_processor.cpp
    examples/lamps_service/src/lamps_brightness_processor.cpp
    examples/lamps_service/src/lamps_selftest_processor.cpp
    examples/lamps_service/src/lamps_events_processor.cpp
    examples/lamps_service/src/lamps_routes.gen.cpp
    examples/lamps_service/src/lamps_extend.cpp)
  target_include_directories(axle_test_lamps_service PRIVATE examples/lamps_service/include)
  target_link_libraries(axle_test_lamps_service PRIVATE axle httplib Threads::Threads)
  add_test(NAME lamps_service COMMAND axle_test_lamps_service)
endif()

# systemd test fixture: /stall plugin for the generic host (watchdog restart).
if(UNIX AND NOT APPLE)
  add_library(stall_plugin MODULE tests/fixtures/stall_plugin.cpp)
  target_link_libraries(stall_plugin PRIVATE axle_shared)
  set_target_properties(stall_plugin PROPERTIES PREFIX "")
endif()

# Soak + fault-injection (uses httplib client).
add_executable(axle_soak tests/soak/soak.cpp)
target_link_libraries(axle_soak PRIVATE axle httplib Threads::Threads)
add_test(NAME soak COMMAND axle_soak)

# unique per-test port base so `ctest -j` runs don't collide.
function(axle_test_port target base)
  if(TARGET ${target})
    target_compile_definitions(${target} PRIVATE AXLE_TEST_PORT_BASE=${base})
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  endif()
endfunction()
axle_test_port(axle_tests 18100)
axle_test_port(axle_test_client 18200)
axle_test_port(axle_test_fault 18300)
axle_test_port(axle_test_boundary 18400)
axle_test_port(axle_test_plugin 18500)
axle_test_port(axle_test_platform 18600)
axle_test_port(axle_test_lamps_service 18700)
axle_test_port(axle_test_host 18800)
axle_test_port(axle_soak 18900)
axle_test_port(axle_test_stream 18950)

# --- SDK install (prebuilt package; see tools/package_sdk.sh) ---
include(GNUInstallDirs)
install(TARGETS axle axle_shared axle_host axle_adapters
  ARCHIVE DESTINATION lib LIBRARY DESTINATION lib RUNTIME DESTINATION bin)
install(DIRECTORY include/axle DESTINATION include)
# ship the systemd adapter header as <systemd/systemd_agent.h> for SDK users.
install(DIRECTORY adapters/systemd DESTINATION include)
install(FILES third_party/cpp-httplib/httplib.h DESTINATION include)
install(DIRECTORY third_party/nlohmann-json/single_include/nlohmann DESTINATION include)
install(DIRECTORY third_party/fmt/include/fmt DESTINATION include)
install(FILES cmake/axleConfig.cmake DESTINATION lib/cmake/axle)
