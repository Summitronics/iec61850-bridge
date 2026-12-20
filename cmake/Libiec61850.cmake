# Builds libIEC61850 (with TLS through the pinned Mbed TLS) from the thirdparty submodule.
#
# libIEC61850 only compiles Mbed TLS from third_party/mbedtls/mbedtls-3.6.0 inside its
# own tree, and the submodules must stay pristine. So configure makes a build copy with
# thirdparty's scripts/prepare.sh (which also applies any patches) and links the pinned
# Mbed TLS into it at that path. Mbed TLS is then compiled with libIEC61850's own flags.

set(THIRDPARTY_DIR "${PROJECT_SOURCE_DIR}/third_party")
set(LIBIEC61850_COPY "${CMAKE_BINARY_DIR}/_deps/libiec61850")

foreach(pkg libiec61850 mbedtls cjson)
  if(NOT EXISTS "${THIRDPARTY_DIR}/${pkg}/CMakeLists.txt" AND NOT EXISTS "${THIRDPARTY_DIR}/${pkg}/cJSON.c")
    message(FATAL_ERROR "third_party/${pkg} is missing: run git submodule update --init --recursive --depth 1")
  endif()
endforeach()

# Re-copy only when the pinned commit or the patches change, so rebuilds stay incremental.
execute_process(
  COMMAND git -C "${THIRDPARTY_DIR}" rev-parse HEAD:libiec61850
  OUTPUT_VARIABLE _pin OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
file(GLOB _patches "${THIRDPARTY_DIR}/patches/libiec61850/*.patch")
set(_stamp "${_pin}")
foreach(p ${_patches})
  file(SHA256 "${p}" _h)
  string(APPEND _stamp " ${_h}")
endforeach()
set(_stamp_file "${CMAKE_BINARY_DIR}/_deps/libiec61850.stamp")
if(EXISTS "${_stamp_file}")
  file(READ "${_stamp_file}" _old_stamp)
endif()
if(_pin STREQUAL "" OR NOT _stamp STREQUAL "${_old_stamp}" OR NOT EXISTS "${LIBIEC61850_COPY}/CMakeLists.txt")
  message(STATUS "Preparing libIEC61850 build copy")
  execute_process(
    COMMAND "${THIRDPARTY_DIR}/scripts/prepare.sh" libiec61850 "${LIBIEC61850_COPY}"
    RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "third_party/scripts/prepare.sh libiec61850 failed")
  endif()
  file(MAKE_DIRECTORY "${LIBIEC61850_COPY}/third_party/mbedtls")
  file(CREATE_LINK "${THIRDPARTY_DIR}/mbedtls" "${LIBIEC61850_COPY}/third_party/mbedtls/mbedtls-3.6.0" SYMBOLIC)
  file(WRITE "${_stamp_file}" "${_stamp}")
endif()

set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_PYTHON_BINDINGS OFF CACHE BOOL "" FORCE)
set(CONFIG_IEC61850_SNTP_CLIENT OFF CACHE BOOL "" FORCE)
set(CONFIG_IEC61850_R_SMV OFF CACHE BOOL "" FORCE)
add_subdirectory("${LIBIEC61850_COPY}" "${CMAKE_BINARY_DIR}/libiec61850" EXCLUDE_FROM_ALL)

set(LIBIEC61850_INCLUDE_DIRS
  "${LIBIEC61850_COPY}/hal/inc"
  "${LIBIEC61850_COPY}/src/common/inc"
  "${LIBIEC61850_COPY}/src/goose"
  "${LIBIEC61850_COPY}/src/sampled_values"
  "${LIBIEC61850_COPY}/src/iec61850/inc"
  "${LIBIEC61850_COPY}/src/mms/inc"
  "${LIBIEC61850_COPY}/src/logging"
  "${CMAKE_BINARY_DIR}/libiec61850/config")

file(STRINGS "${LIBIEC61850_COPY}/src/common/inc/libiec61850_platform_includes.h" _v
  REGEX "#define LIBIEC61850_VERSION ")
string(REGEX MATCH "\"([^\"]+)\"" _v "${_v}")
set(LIBIEC61850_VERSION "${CMAKE_MATCH_1}")
file(STRINGS "${THIRDPARTY_DIR}/mbedtls/include/mbedtls/build_info.h" _m
  REGEX "#define MBEDTLS_VERSION_STRING ")
string(REGEX MATCH "\"([^\"]+)\"" _m "${_m}")
set(MBEDTLS_VERSION "${CMAKE_MATCH_1}")
