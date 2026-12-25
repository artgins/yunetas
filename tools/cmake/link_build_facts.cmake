################################################################################
#   link_build_facts.cmake
#
#   Compile the build facts of an executable, just before its link
#   (see build_facts.cmake):
#
#       cmake -DYUNETAS_BASE=<sdk> -DC_COMPILER=<cc> -DBUILD_TYPE=<type>
#             -DPROJECT_DIR=<sources of the executable> -DOBJECT=<file.o>
#             -P link_build_facts.cmake
#
#   The compiler and the glibc are said by the compiler itself: they are its
#   macros in the object that it makes here.
################################################################################
include("${CMAKE_CURRENT_LIST_DIR}/build_facts.cmake")

#--------------------------------------------------#
#   The options of the SDK, as its archives were compiled
#--------------------------------------------------#
set(_config "${YUNETAS_BASE}/outputs/include/yuneta_config.h")
file(STRINGS "${_config}" _defines REGEX "^#define CONFIG_[A-Z0-9_]+ 1$")

set(_tls "")
set(_debug "")
foreach(_define ${_defines})
    string(REGEX REPLACE "^#define (CONFIG_[A-Z0-9_]+) 1$" "\\1" _name "${_define}")
    if(_name STREQUAL "CONFIG_HAVE_OPENSSL")
        list(APPEND _tls "\\\"openssl\\\"")
    elseif(_name STREQUAL "CONFIG_HAVE_MBEDTLS")
        list(APPEND _tls "\\\"mbedtls\\\"")
    elseif(_name MATCHES "^CONFIG_DEBUG_")
        list(APPEND _debug "\\\"${_name}\\\"")
    endif()
endforeach()
string(REPLACE ";" "," _tls "${_tls}")
string(REPLACE ";" "," _debug "${_debug}")

#--------------------------------------------------#
#   The commits
#--------------------------------------------------#
set(_sdk_commit "")
set(_sdk_dirty "false")
if(EXISTS "${YUNETA_SDK_COMMIT_STAMP_FILE}")
    file(READ "${YUNETA_SDK_COMMIT_STAMP_FILE}" _stamp)
    if(_stamp MATCHES "^([0-9a-f]+) (clean|dirty)")
        set(_sdk_commit "${CMAKE_MATCH_1}")
        if(CMAKE_MATCH_2 STREQUAL "dirty")
            set(_sdk_dirty "true")
        endif()
    endif()
endif()

yuneta_commit_of("${PROJECT_DIR}" _project_commit _dirty)
if(_dirty)
    set(_project_dirty "true")
else()
    set(_project_dirty "false")
endif()

#--------------------------------------------------#
#   The object
#--------------------------------------------------#
string(REGEX REPLACE "\\.o$" ".c" _source "${OBJECT}")
file(WRITE "${_source}" "\
/*  Written by link_build_facts.cmake at the link. DO NOT EDIT  */
#include <features.h>

#define TEXT_(x) #x
#define TEXT(x) TEXT_(x)

#if defined(__clang__)
#define COMPILER \"clang \" __clang_version__
#else
#define COMPILER \"gcc \" __VERSION__
#endif

#ifdef __GLIBC__
#define GLIBC TEXT(__GLIBC__) \".\" TEXT(__GLIBC_MINOR__)
#else
#define GLIBC \"\"
#endif

extern const char yuneta_build_facts_text[];
const char yuneta_build_facts_text[] =
    \"{\\\"compiler\\\":\\\"\" COMPILER \"\\\",\"
    \"\\\"build_type\\\":\\\"${BUILD_TYPE}\\\",\"
    \"\\\"glibc\\\":\\\"\" GLIBC \"\\\",\"
    \"\\\"tls\\\":[${_tls}],\"
    \"\\\"debug\\\":[${_debug}],\"
    \"\\\"sdk_commit\\\":\\\"${_sdk_commit}\\\",\"
    \"\\\"sdk_dirty\\\":${_sdk_dirty},\"
    \"\\\"project_commit\\\":\\\"${_project_commit}\\\",\"
    \"\\\"project_dirty\\\":${_project_dirty}}\";
")

execute_process(
    COMMAND ${C_COMPILER} -c "${_source}" -o "${OBJECT}"
    RESULT_VARIABLE _rc
    ERROR_VARIABLE _error
)
if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "Yuneta: the build facts do not compile: ${_error}")
endif()
