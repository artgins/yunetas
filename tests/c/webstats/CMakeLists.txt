##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_webstats C)
get_filename_component(current_directory_name ${CMAKE_CURRENT_SOURCE_DIR} NAME)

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
    main_report_ready.c
    c_test_report_ready.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_webstats.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_log_reader.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/ip_literals.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/local_day.c
)
SET (YUNO_HDRS
    c_test_report_ready.h
)

##############################################
#   Binary
##############################################
set(binary "test_webstats_report_ready")
add_yuno_executable(${binary} ${YUNO_SRCS} ${YUNO_HDRS})

# the gclasses of webstats are its own sources
target_include_directories(${binary} PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src
)

if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()

target_link_libraries(${binary}
    ${MODULE_TEST}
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
add_test("${current_directory_name}/report_ready" ${binary})

##############################################
#   Source
##############################################
SET (YUNO_SRCS2
    main_schedule_slot.c
    c_test_schedule_slot.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_webstats.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_log_reader.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/ip_literals.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/local_day.c
)
SET (YUNO_HDRS2
    c_test_schedule_slot.h
)

##############################################
#   Binary
##############################################
set(binary "test_webstats_schedule_slot")
add_yuno_executable(${binary} ${YUNO_SRCS2} ${YUNO_HDRS2})

# the gclasses of webstats are its own sources
target_include_directories(${binary} PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src
)

if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()

target_link_libraries(${binary}
    ${MODULE_TEST}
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
add_test("${current_directory_name}/schedule_slot" ${binary})

##############################################
#   Source
##############################################
SET (YUNO_SRCS3
    main_missing_logs.c
    c_test_missing_logs.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_webstats.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_log_reader.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/ip_literals.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/local_day.c
)
SET (YUNO_HDRS3
    c_test_missing_logs.h
)

##############################################
#   Binary
##############################################
set(binary "test_webstats_missing_logs")
add_yuno_executable(${binary} ${YUNO_SRCS3} ${YUNO_HDRS3})

# the gclasses of webstats are its own sources
target_include_directories(${binary} PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src
)

if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()

target_link_libraries(${binary}
    ${MODULE_TEST}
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
add_test("${current_directory_name}/missing_logs" ${binary})

##############################################
#   Source
##############################################
SET (YUNO_SRCS4
    main_email_waits.c
    c_test_email_waits.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_webstats.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_log_reader.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/ip_literals.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/local_day.c
)
SET (YUNO_HDRS4
    c_test_email_waits.h
)

##############################################
#   Binary
##############################################
set(binary "test_webstats_email_waits")
add_yuno_executable(${binary} ${YUNO_SRCS4} ${YUNO_HDRS4})

# the gclasses of webstats are its own sources
target_include_directories(${binary} PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src
)

if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()

target_link_libraries(${binary}
    ${MODULE_TEST}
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
add_test("${current_directory_name}/email_waits" ${binary})

##############################################
#   Source
##############################################
SET (YUNO_SRCS5
    main_failed_bans.c
    c_test_failed_bans.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_webstats.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_log_reader.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/ip_literals.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/local_day.c
)
SET (YUNO_HDRS5
    c_test_failed_bans.h
)

##############################################
#   Binary
##############################################
set(binary "test_webstats_failed_bans")
add_yuno_executable(${binary} ${YUNO_SRCS5} ${YUNO_HDRS5})

# the gclasses of webstats are its own sources
target_include_directories(${binary} PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src
)

if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()

target_link_libraries(${binary}
    ${MODULE_TEST}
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
add_test("${current_directory_name}/failed_bans" ${binary})

##############################################
#   Source
##############################################
SET (YUNO_SRCS6
    main_attention.c
    c_test_attention.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_webstats.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_log_reader.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/ip_literals.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/local_day.c
)
SET (YUNO_HDRS6
    c_test_attention.h
    test_days.h
)

##############################################
#   Binary
##############################################
set(binary "test_webstats_attention")
add_yuno_executable(${binary} ${YUNO_SRCS6} ${YUNO_HDRS6})

# the gclasses of webstats are its own sources
target_include_directories(${binary} PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src
)

if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()

target_link_libraries(${binary}
    ${MODULE_TEST}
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
add_test("${current_directory_name}/attention" ${binary})
