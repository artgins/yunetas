##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
get_filename_component(current_directory_name ${CMAKE_CURRENT_SOURCE_DIR} NAME)

#-----------------------------------------------------#
#   Resolve YUNETAS_BASE
#   Get yunetas base path:
#   - defined in environment variable YUNETAS_BASE
#   - else default "/yuneta/development/yunetas"
#   - else default "/yuneta/development"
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

# Ensure the expected cmake file exists
set(_yunetas_project_cmake "${YUNETAS_BASE}/tools/cmake/project.cmake")
if(NOT EXISTS "${_yunetas_project_cmake}")
  message(FATAL_ERROR "Missing: ${_yunetas_project_cmake}")
endif()

include("${_yunetas_project_cmake}")

#----------------------------------------#
#   Static binaries
#   To compile as static,
#   also using gcc, set next:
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
set(SRCS
    test_yevent_listen1
    test_yevent_listen2
    test_yevent_listen3
    test_yevent_listen4
    test_yevent_connect1
    test_yevent_connect2
    test_yevent_traffic1
    test_yevent_traffic2
    test_yevent_traffic3
    test_yevent_traffic4
    test_yevent_traffic5
    test_yevent_traffic6

    test_yevent_udp_traffic1
    test_yevent_udp_zerocopy
    test_yevent_udp_ipv6
    test_yevent_udp_other_user
    test_yevent_stop_in_flight
    test_yevent_fsync
    test_yevent_loop_end_drain
    test_yevent_connect_src_url

    test_yevent_timer_once1
    test_yevent_timer_once2
    test_yevent_timer_rearm
    test_yevent_timer_periodic1

    test_yevent_sq_full
    test_yevent_sq_retry
    test_yevent_sq_nomem
    test_yevent_stop_nomem
    test_yevent_kept_after_post
    test_yevent_close_fd_kept
    test_yevent_stop_stale_sqe
    test_yevent_small_ring
)

##############################################
#   Tests
##############################################
foreach(test ${SRCS})
    set(binary "${test}")
    add_yuno_executable(${binary} "${test}.c")

    if(CONFIG_FULLY_STATIC)
        set_target_properties(${binary} PROPERTIES
            LINK_SEARCH_START_STATIC TRUE
            LINK_SEARCH_END_STATIC TRUE
        )
    endif()

    target_link_libraries(${binary}
        ${YUNETAS_KERNEL_LIBS}
        ${YUNETAS_EXTERNAL_LIBS}
        ${YUNETAS_PCRE_LIBS}
        ${JWT_LIBS}
        ${OPENSSL_LIBS}
        ${MBEDTLS_LIBS}
        ${DEBUG_LIBS}
    )
    add_test("${current_directory_name}/${test}" ${binary})

endforeach()

#   These tests make io_uring_submit() fail on demand
target_link_options(test_yevent_sq_retry PRIVATE "-Wl,--wrap=io_uring_submit")
target_link_options(test_yevent_sq_nomem PRIVATE "-Wl,--wrap=io_uring_submit")
target_link_options(test_yevent_stop_nomem PRIVATE "-Wl,--wrap=io_uring_submit")

#   This test is a machine with no contiguous memory for the ring
target_link_options(test_yevent_small_ring PRIVATE
    "-Wl,--wrap=io_uring_queue_init_params,--wrap=nanosleep"
)

# Alone under ctest -j: it asserts a time window of the wall clock, and a
# stall of the machine under the load of the tests running at once breaks it
set_tests_properties(
    "${current_directory_name}/test_yevent_timer_once1"
    "${current_directory_name}/test_yevent_timer_once2"
    "${current_directory_name}/test_yevent_timer_rearm"
    "${current_directory_name}/test_yevent_timer_periodic1"
    "${current_directory_name}/test_yevent_kept_after_post"
    PROPERTIES RUN_SERIAL TRUE
)
