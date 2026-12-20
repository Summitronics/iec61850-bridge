cmake_minimum_required(VERSION 3.22)
project(iec61850d VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(IEC61850D_ANDROID_LIBNAME "Name the executable libiec61850d.so so an APK can carry it in jniLibs" OFF)
set(IEC61850D_PROTOCOL_VERSION "1.0")

include(cmake/Libiec61850.cmake)

add_executable(iec61850d
  src/main.c
  src/server.c
  src/assoc.c
  src/services.c
  src/values.c
  src/util.c
  third_party/cjson/cJSON.c)

target_include_directories(iec61850d PRIVATE src third_party/cjson ${LIBIEC61850_INCLUDE_DIRS})
target_compile_definitions(iec61850d PRIVATE
  _GNU_SOURCE
  IEC61850D_VERSION="${PROJECT_VERSION}"
  IEC61850D_PROTOCOL_VERSION="${IEC61850D_PROTOCOL_VERSION}"
  IEC61850D_LIBIEC61850_VERSION="${LIBIEC61850_VERSION}"
  IEC61850D_MBEDTLS_VERSION="${MBEDTLS_VERSION}")
target_compile_options(iec61850d PRIVATE -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(iec61850d PRIVATE iec61850)

if(ANDROID)
  # libIEC61850 links -lpthread -lrt on every Unix; bionic has both in libc and the NDK
  # ships neither, so satisfy the linker with empty archives.
  set(_stubs "${CMAKE_BINARY_DIR}/android-stubs")
  file(MAKE_DIRECTORY "${_stubs}")
  foreach(l rt pthread)
    if(NOT EXISTS "${_stubs}/lib${l}.a")
      execute_process(COMMAND "${CMAKE_AR}" rcs "${_stubs}/lib${l}.a")
    endif()
  endforeach()
  target_link_directories(iec61850d PRIVATE "${_stubs}")
  target_link_options(iec61850d PRIVATE -pie)
  target_link_libraries(iec61850d PRIVATE log)
endif()
if(IEC61850D_ANDROID_LIBNAME)
  set_target_properties(iec61850d PROPERTIES OUTPUT_NAME "libiec61850d.so")
endif()

install(TARGETS iec61850d RUNTIME DESTINATION bin)
