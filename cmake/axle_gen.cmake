# SPDX-License-Identifier: Apache-2.0
# Thin CMake wrapper around axle-gen. Standalone CLI is the source of truth (debuggable);
# this just wires regeneration into the build. The generator only writes *.gen.* — never
# plugin_entry / CMakeLists / your processor bodies.
#
#   include(<sdk-or-repo>/cmake/axle_gen.cmake)
#   axle_generate(TARGET my_svc CONTRACT light.openapi.json OUT ${CMAKE_CURRENT_BINARY_DIR}/gen NAME light)
#
# Requires the user-owned skeleton (include/<name>_context.h, include/*_processor.h,
# src/*_processor.cpp) to exist (first-gen via `axle_gen.py ... --init`); a missing handler
# surfaces as a compile error in the gen table. Headers land in OUT/include, sources in OUT/src.
function(axle_generate)
  cmake_parse_arguments(ARG "" "TARGET;CONTRACT;OUT;NAME" "" ${ARGN})
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  get_filename_component(_contract "${ARG_CONTRACT}" ABSOLUTE)
  set(_tool "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../tools/axle_gen.py")
  set(_routes "${ARG_OUT}/src/${ARG_NAME}_routes.gen.cpp")
  set(_routes_h "${ARG_OUT}/include/${ARG_NAME}_routes.gen.h")
  set(_dto "${ARG_OUT}/include/${ARG_NAME}_dto.gen.h")
  add_custom_command(
    OUTPUT "${_routes}" "${_routes_h}" "${_dto}"
    COMMAND "${Python3_EXECUTABLE}" "${_tool}" "${_contract}" --name "${ARG_NAME}" --out "${ARG_OUT}"
    DEPENDS "${_contract}" "${_tool}"
    COMMENT "axle-gen ${ARG_NAME} (regenerate gen files)"
    VERBATIM)
  target_sources(${ARG_TARGET} PRIVATE "${_routes}")
  target_include_directories(${ARG_TARGET} PRIVATE "${ARG_OUT}/include")
endfunction()
