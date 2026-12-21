cmake_minimum_required(VERSION 3.22)
# The VERSION file holds the last released SemVer; it changes only in release commits (README).
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" IEC61850D_RELEASE_VERSION LIMIT_COUNT 1)
if(NOT IEC61850D_RELEASE_VERSION MATCHES "^(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)(-[0-9A-Za-z.-]+)?$")
  message(FATAL_ERROR "VERSION is not a SemVer release version: '${IEC61850D_RELEASE_VERSION}'")
endif()
set(_core "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}")
set(IEC61850D_PRERELEASE "${CMAKE_MATCH_4}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
project(iec61850d VERSION ${_core} LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(IEC61850D_ANDROID_LIBNAME "Name the executable libiec61850d.so so an APK can carry it in jniLibs" OFF)
# SemVer of the protocol (protocol/README.md); changes in the commit that changes the protocol.
set(IEC61850D_PROTOCOL_VERSION "1.1.0")

include(cmake/Version.cmake)
include(cmake/Libiec61850.cmake)

add_executable(iec61850d
  src/main.c
  src/server.c
  src/assoc.c
  src/services.c
  src/values.c
  src/util.c
  src/network.c
  src/goose_capture.c
  third_party/cjson/cJSON.c)

target_include_directories(iec61850d PRIVATE src third_party/cjson ${LIBIEC61850_INCLUDE_DIRS})
target_compile_definitions(iec61850d PRIVATE
  _GNU_SOURCE
  IEC61850D_VERSION="${IEC61850D_BUILD_VERSION}"
  IEC61850D_PROTOCOL_VERSION="${IEC61850D_PROTOCOL_VERSION}"
  IEC61850D_LIBIEC61850_VERSION="${LIBIEC61850_VERSION}"
  IEC61850D_MBEDTLS_VERSION="${MBEDTLS_VERSION}")
target_compile_options(iec61850d PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(iec61850d PRIVATE iec61850)

if(ANDROID)
  # network.c binds the sockets libIEC61850 opens to an association's network.
  target_link_options(iec61850d PRIVATE "-Wl,--wrap=socket")
  target_link_libraries(iec61850d PRIVATE android)
  # libIEC61850 links -lpthread -lrt on every Unix; bionic has both in libc and the NDK
  # ships neither, so satisfy the linker with empty archives.
  set(_stubs "${CMAKE_BINARY_DIR}/android-stubs")
  file(MAKE_DIRECTORY "${_stubs}")
  foreach(l rt pthread)
    if(NOT EXISTS "${_stubs}/lib${l}.a")
      execute_process(COMMAND "${CMAKE_AR}" rcs "${_stubs}/lib${l}.a")
    endif()
  endforeach()
endif()
if(IEC61850D_ANDROID_LIBNAME)
  set_target_properties(iec61850d PROPERTIES OUTPUT_NAME "libiec61850d.so")
endif()

# The demo IED embeds demo/substation.cfg, which demo/gen-config.sh derives from the sample SCD.
set(_demo_cfg "${CMAKE_CURRENT_SOURCE_DIR}/demo/substation.cfg")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_demo_cfg}")
file(READ "${_demo_cfg}" _demo_hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _demo_hex "${_demo_hex}")
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/demo_model.h"
  CONTENT "/* Generated from demo/substation.cfg. */\nstatic const unsigned char demo_model_cfg[] = {@_demo_hex@};\n"
  @ONLY)

add_executable(iec61850-demo-ied src/demo/demo_ied.c)
target_include_directories(iec61850-demo-ied PRIVATE "${CMAKE_BINARY_DIR}/generated" ${LIBIEC61850_INCLUDE_DIRS})
target_compile_definitions(iec61850-demo-ied PRIVATE
  _GNU_SOURCE
  IEC61850D_VERSION="${IEC61850D_BUILD_VERSION}"
  IEC61850D_LIBIEC61850_VERSION="${LIBIEC61850_VERSION}")
target_compile_options(iec61850-demo-ied PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(iec61850-demo-ied PRIVATE iec61850 m)

if(ANDROID)
  foreach(t iec61850d iec61850-demo-ied)
    target_link_directories(${t} PRIVATE "${_stubs}")
    target_link_options(${t} PRIVATE -pie)
    target_link_libraries(${t} PRIVATE log)
  endforeach()
endif()
if(IEC61850D_ANDROID_LIBNAME)
  set_target_properties(iec61850-demo-ied PROPERTIES OUTPUT_NAME "libiec61850-demo-ied.so")
endif()

# A GOOSE publisher for the capture tests; Linux hosts only.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
  add_executable(iec61850-goose-pub tools/goose-pub/goose_pub.c)
  target_include_directories(iec61850-goose-pub PRIVATE ${LIBIEC61850_INCLUDE_DIRS} "${LIBIEC61850_COPY}/src/r_session")
  target_compile_options(iec61850-goose-pub PRIVATE -Wall -Wextra)
  target_link_libraries(iec61850-goose-pub PRIVATE iec61850 m)
endif()

install(TARGETS iec61850d iec61850-demo-ied RUNTIME DESTINATION bin)
