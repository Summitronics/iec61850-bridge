# Sets IEC61850D_BUILD_VERSION, the SemVer string a build reports.
#
# IEC61850D_RELEASE_VERSION (the VERSION file) is the last released version. A build of exactly
# the commit tagged v<that version> reports it unchanged. Any other commit reports a version
# that sorts after the last release and before the next one, with N commits since the tag:
#   after 0.1.0        -> 0.1.1-dev.N+g<sha>
#   after 0.2.0-rc.1   -> 0.2.0-rc.1.dev.N+g<sha>
# Uncommitted changes add ".dirty" to the build metadata. Without git (a source tarball) the
# release version is used as is.

set(IEC61850D_BUILD_VERSION "${IEC61850D_RELEASE_VERSION}")
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${PROJECT_SOURCE_DIR}/.git")
  macro(_iec61850d_git out)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${PROJECT_SOURCE_DIR}" ${ARGN}
      OUTPUT_VARIABLE ${out} RESULT_VARIABLE ${out}_rc OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  endmacro()

  set(_tag "v${IEC61850D_RELEASE_VERSION}")
  _iec61850d_git(_sha rev-parse --short=7 HEAD)
  _iec61850d_git(_head rev-parse HEAD)
  _iec61850d_git(_tagged rev-parse -q --verify "refs/tags/${_tag}^{commit}")
  _iec61850d_git(_dirty status --porcelain --untracked-files=no --ignore-submodules=dirty)

  if(_sha_rc EQUAL 0)
    set(_meta "")
    if(NOT (_tagged_rc EQUAL 0 AND _tagged STREQUAL _head))
      if(_tagged_rc EQUAL 0)
        _iec61850d_git(_count rev-list --count "${_tag}..HEAD")
      else()
        _iec61850d_git(_count rev-list --count HEAD)
      endif()
      if(IEC61850D_PRERELEASE)
        set(IEC61850D_BUILD_VERSION "${IEC61850D_RELEASE_VERSION}.dev.${_count}")
      else()
        math(EXPR _next_patch "${PROJECT_VERSION_PATCH} + 1")
        set(IEC61850D_BUILD_VERSION
          "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${_next_patch}-dev.${_count}")
      endif()
      set(_meta "g${_sha}")
    endif()
    if(_dirty)
      if(_meta)
        string(APPEND _meta ".dirty")
      else()
        set(_meta "dirty")
      endif()
    endif()
    if(_meta)
      string(APPEND IEC61850D_BUILD_VERSION "+${_meta}")
    endif()
  endif()

  # Reconfigure after commits, checkouts and tags so the version stays current.
  foreach(_f logs/HEAD packed-refs)
    if(EXISTS "${PROJECT_SOURCE_DIR}/.git/${_f}")
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/.git/${_f}")
    endif()
  endforeach()
endif()
message(STATUS "iec61850d version: ${IEC61850D_BUILD_VERSION}")
