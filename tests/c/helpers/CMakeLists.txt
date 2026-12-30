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
    test_helpers
    test_rotatory
    test_audit_record
    test_dir_array_nomem
    test_dir_listing
    test_ip_literals
    test_local_day
    test_dir_read_error
    test_switchs
    test_watch_request
    test_node_sample
    test_store_path
    test_yuno_config_file
    test_json_scan
    test_json_config_file
    test_date_text
    test_spawn_copy
    test_replace_string
    test_replace_cli_vars
    test_sha256
    test_os_info
    test_exit_code
    test_log_udp_handler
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
    target_link_options(${binary} PUBLIC LINKER:-Map=${PROJECT_NAME}.map)

    add_test("${current_directory_name}/${test}" ${binary})

endforeach()

##############################################
#   The mains of the three test trees (tests/c, performance/c, stress/c)
#   end with test_exit_code(): no file left for the script to rewrite or
#   to review. It reads the sources, it builds and runs nothing.
##############################################
add_test(
    NAME "${current_directory_name}/test_mains_verdict"
    COMMAND python3 -I ${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/harden_test_mains.py
        --check ${CMAKE_CURRENT_SOURCE_DIR}/../../..
)

# test_helpers makes an entry disappear during a walk (see its test_rmrdir_entry_vanishes)
target_link_options(test_helpers PUBLIC LINKER:--wrap=lstat,--wrap=close)

# test_rotatory fakes the free space of one directory, the clocks (wall and monotonic) and a failing rename (see its header)
target_link_options(test_rotatory PUBLIC LINKER:--wrap=statvfs,--wrap=fstatvfs,--wrap=time,--wrap=clock_gettime,--wrap=rename)

# test_spawn_copy makes a pidfd_open() wait for the end of its process (see its header)
target_link_options(test_spawn_copy PUBLIC LINKER:--wrap=syscall)

# test_os_info gives get_os_info() an /etc/os-release of its own (see its header)
target_link_options(test_os_info PUBLIC LINKER:--wrap=fopen)

# test_date_text fakes the wall clock (approxidate() and the rest read now with time()) and counts tzset(), localtime_r() and gmtime_r() (see its header)
target_link_options(test_date_text PUBLIC LINKER:--wrap=time,--wrap=tzset,--wrap=localtime_r,--wrap=gmtime_r)

# test_dir_read_error fails the readdir(), opendir() or lstat() of one path (see its header)
target_link_options(test_dir_read_error PUBLIC LINKER:--wrap=opendir,--wrap=readdir,--wrap=lstat)

# test_audit_record tests the audit record builder of yuno_agent (its own source)
target_sources(test_audit_record PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/audit_record.c
)
target_include_directories(test_audit_record PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src
)

# test_watch_request tests what the agent takes from a watch-yuno-stats request (its own source)
target_sources(test_watch_request PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/watch_request.c
)
target_include_directories(test_watch_request PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src
)

# test_node_sample tests the node and process readings of watch-yuno-stats node=1 (its own source)
target_sources(test_node_sample PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/node_sample.c
)
target_include_directories(test_node_sample PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src
)

# test_store_path tests the paths of delete-store and check-store (its own source)
target_sources(test_store_path PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/store_path.c
)
target_include_directories(test_store_path PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src
)

# test_yuno_config_file tests the configuration files the agent writes for a yuno (its own source)
target_sources(test_yuno_config_file PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/yuno_config_file.c
)
target_include_directories(test_yuno_config_file PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src
)

# test_dir_listing tests the answer of the agent's dir-* commands (its own source)
target_sources(test_dir_listing PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/dir_listing.c
)
target_include_directories(test_dir_listing PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src
)

# test_ip_literals tests how webstats writes the addresses of its mail (its own source)
target_sources(test_ip_literals PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src/ip_literals.c
)
target_include_directories(test_ip_literals PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src
)

# test_local_day tests which day webstats reports (its own source)
target_sources(test_local_day PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src/local_day.c
)
target_include_directories(test_local_day PRIVATE
    ${YUNETAS_BASE}/yunos/c/webstats/src
)
