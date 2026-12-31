##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_c_mqtt C)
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
SET(SRCS
    test1
    acl
    malformed
    queued_in
    client_queues
    out_flight
    wrong_ack
    gate_prot
    gate_acks
    client_pubrec
    closed_in_send
    packet_edges
    will_acl
    gate_limits
    client_noqueue
    client_drop
    client_last_bytes
    broker_no_db
    gate_cut
    gate_flood
    gate_answers
    broker_takeover
    broker_no_play
    broker_answers
    broker_stop_drain
    gate_reader
    broker_sessions
    broker_session_subs
    broker_stop_dropped
    broker_treedb_src
    empty_property
    truncated_utf8
    queue_limits
    qos0_not_read
    publish_oversize
    retained
    retained_limit
    sub_acl
    acl_live
    session_paths
    queue_watchers
    broker_restart
)

##############################################
#   Tests
##############################################
foreach(test ${SRCS})
    set(binary "test_mqtt_${test}")
    add_yuno_executable(${binary} "main_${test}.c" "c_${test}.c" c_fake_transport.c test_work_dir.c)

    if(CONFIG_FULLY_STATIC)
        set_target_properties(${binary} PROPERTIES
            LINK_SEARCH_START_STATIC TRUE
            LINK_SEARCH_END_STATIC TRUE
        )
    endif()

    target_link_libraries(${binary}
        ${MODULE_MQTT}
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

# The same broker that does not play, with a database that cannot be opened
add_test("${current_directory_name}/broker_db_not_open" test_mqtt_broker_no_db not_open)

# Alone under ctest -j: its phases are 0.2 to 0.4 s apart and it asserts what
# the broker has done, and not yet done, at each one (timeout_payload of 1 s)
set_tests_properties("${current_directory_name}/session_paths" PROPERTIES RUN_SERIAL TRUE)

# Alone under ctest -j: it checks what the second run of the broker has done,
# and not yet done, 2 to 8 s of wall clock after its start
set_tests_properties("${current_directory_name}/broker_restart" PROPERTIES RUN_SERIAL TRUE)
