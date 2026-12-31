##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_tr_treedb_files)

#-----------------------------------------------------#
#   Resolve YUNETAS_BASE
#-----------------------------------------------------#
if(DEFINED ENV{YUNETAS_BASE} AND IS_DIRECTORY "$ENV{YUNETAS_BASE}")
    set(YUNETAS_BASE "$ENV{YUNETAS_BASE}")
elseif(IS_DIRECTORY "/yuneta/development/yunetas")
    set(YUNETAS_BASE "/yuneta/development/yunetas")
elseif(IS_DIRECTORY "/yuneta/development")
    set(YUNETAS_BASE "/yuneta/development")
else()
    message(FATAL_ERROR
        "YUNETAS_BASE not found.\n"
        "Set the environment variable YUNETAS_BASE to a valid directory, "
        "or ensure /yuneta/development[/yunetas] exists.")
endif()

message(DEBUG "Using YUNETAS_BASE: ${YUNETAS_BASE}")

set(_yunetas_project_cmake "${YUNETAS_BASE}/tools/cmake/project.cmake")
if(NOT EXISTS "${_yunetas_project_cmake}")
    message(FATAL_ERROR "Missing: ${_yunetas_project_cmake}")
endif()

include("${_yunetas_project_cmake}")

#----------------------------------------#
#   Static binaries
#----------------------------------------#
if(CONFIG_FULLY_STATIC)
    set(CMAKE_EXE_LINKER_FLAGS "-static -Wl,-Bstatic")
    set(CMAKE_SHARED_LIBRARY_LINK_C_FLAGS "-static")
    set(CMAKE_FIND_LIBRARY_SUFFIXES ".a")
    set(BUILD_SHARED_LIBS OFF)
endif()

##############################################
#   The tests of this directory
##############################################
set(TESTS
    test_tr_treedb_files
    test_tr_treedb_files_encrypted
)

foreach(test ${TESTS})
    add_yuno_executable(${test} ${test}.c)

    if(CONFIG_FULLY_STATIC)
        set_target_properties(${test} PROPERTIES
            LINK_SEARCH_START_STATIC TRUE
            LINK_SEARCH_END_STATIC TRUE
        )
    endif()

    # Low-level test: only needs timeranger2, yev_loop, gobj (not root-linux)
    target_link_libraries(${test}
        ${LIB_DEST_DIR}/libtimeranger2.a
        ${LIB_DEST_DIR}/libyev_loop.a
        ${LIB_DEST_DIR}/libytls.a
        ${LIB_DEST_DIR}/libyunetas-gobj.a
        ${YUNETAS_EXTERNAL_LIBS}
        ${YUNETAS_PCRE_LIBS}
        ${JWT_LIBS}
        ${OPENSSL_LIBS}
        ${MBEDTLS_LIBS}
        ${DEBUG_LIBS}
    )

    if("${test}" STREQUAL "test_tr_treedb_files_encrypted")
        # The test sees each sync that the store asks, and fails one, and
        # each file that it deletes
        target_link_options(${test} PRIVATE "-Wl,--wrap=fsync,--wrap=unlink")
    endif()

    add_test(NAME ${test} COMMAND ${test})
endforeach()
