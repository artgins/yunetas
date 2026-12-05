##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_c_tcp_start_fails C)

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
#   Source
##############################################
SET (YUNO_SRCS
    src/main.c
    src/c_test_tcp_start_fails.c
)
SET (YUNO_HDRS
    src/c_test_tcp_start_fails.h
)

##############################################
#   Binary
##############################################
#   test_c_tcp_start_fails: the new method of C_TCP_S
#   test_c_tcp_start_fails_legacy: the same sources, a server with child_tree_filter
foreach(binary ${PROJECT_NAME} ${PROJECT_NAME}_legacy)
    add_yuno_executable(${binary} ${YUNO_SRCS} ${YUNO_HDRS})

    if(binary STREQUAL "${PROJECT_NAME}_legacy")
        target_compile_definitions(${binary} PRIVATE
            LEGACY_METHOD
            SERVER_PORT=24332
            TEST_APP_NAME="${PROJECT_NAME}_legacy"
        )
    endif()

    if(CONFIG_FULLY_STATIC)
        set_target_properties(${binary} PROPERTIES
            LINK_SEARCH_START_STATIC TRUE
            LINK_SEARCH_END_STATIC TRUE
        )
    endif()

    #   The test makes yev_start_event() fail on demand
    target_link_options(${binary} PRIVATE "-Wl,--wrap=yev_start_event")

    target_link_libraries(${binary}
        ${YUNETAS_KERNEL_LIBS}
        ${YUNETAS_EXTERNAL_LIBS}
        ${YUNETAS_PCRE_LIBS}
        ${JWT_LIBS}
        ${OPENSSL_LIBS}
        ${MBEDTLS_LIBS}
        ${DEBUG_LIBS}
    )

    ##############################################
    #   Test
    ##############################################
    add_test(NAME ${binary} COMMAND ${binary})
    # Alone under ctest -j: its steps wait for the retry of the server (1 s)
    # and for the reconnection of a client, each with a deadline of the wall
    # clock
    set_tests_properties(${binary} PROPERTIES RUN_SERIAL TRUE)
endforeach()
