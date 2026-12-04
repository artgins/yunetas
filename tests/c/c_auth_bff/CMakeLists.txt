##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_c_auth_bff C)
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
#   Shared sources used by every test binary
##############################################
SET(SHARED_SRCS
    c_mock_keycloak.c
    test_helpers.c
)

##############################################
#   Tests — one binary per { main_<name>.c, c_<name>.c } pair
##############################################
SET(TESTS
    test1_login
    test2_kc_401
    test3_callback
    test4_refresh
    test5_logout
    test6_invalid_body
    test7_slow_login
    test8_queue_full
    test9_browser_cancel
    test10_kc_silence
    test11_cancel_retry
    test12_stale_reply
    test13_refresh_expired
    test14_method_not_allowed
    test15_missing_body
    test16_unknown_endpoint
    test18_discovery_failure
    test19_logout_no_cookie
    test20_discovery_timeout
    test21_big_token
    test22_discovery_unreachable
    test23_cookie_no_host
    test24_no_refresh_token
    test25_untrusted_input
    test26_same_origin
    test27_rfc850_year
    test28_logout_idp_cut
    test29_tls_origin
    test30_logout_bound
    test31_no_idp
    test32_idp_failover
    test33_idp_tls_names
    test34_idp_silent
    test35_late_discovery
    test36_early_hints
    test37_login_brake
    test38_long_claim
)

foreach(test ${TESTS})
    set(binary "test_auth_bff_${test}")
    add_yuno_executable(${binary}
        "main_${test}.c"
        "c_${test}.c"
        ${SHARED_SRCS}
    )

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

    if(test STREQUAL "test27_rfc850_year")
        # The clock of this test is its own: see c_test27_rfc850_year.c
        set_property(TARGET ${binary} APPEND_STRING PROPERTY LINK_FLAGS " -Wl,--wrap=gmtime_r")
    endif()

    if(test STREQUAL "test37_login_brake")
        # Its waits are wall clock: see c_test37_login_brake.c
        set_tests_properties("${current_directory_name}/${test}" PROPERTIES RUN_SERIAL TRUE)
    endif()

endforeach()
