##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_stores_keys_file C)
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
    test_stores_keys_file.c
    ../c_mqtt/test_work_dir.c
    ../c_task_manager/src/c_test_task_worker.c
    ${YUNETAS_BASE}/yunos/c/emailsender/src/c_emailsender.c
    ${YUNETAS_BASE}/yunos/c/emailsender/src/c_smtp_session.c
    ${YUNETAS_BASE}/yunos/c/emailsender/src/mime_encoder.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_webstats.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/c_log_reader.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/ip_literals.c
    ${YUNETAS_BASE}/yunos/c/webstats/src/local_day.c
    ${YUNETAS_BASE}/yunos/c/program_runner/src/c_program_runner.c
)

##############################################
#   Binary
##############################################
set(binary "test_stores_keys_file")
add_yuno_executable(${binary} ${YUNO_SRCS})

# the gclasses of the yunos are their own sources
target_include_directories(${binary} PRIVATE
    ../c_mqtt
    ../c_task_manager/src
    ${YUNETAS_BASE}/yunos/c/emailsender/src
    ${YUNETAS_BASE}/yunos/c/webstats/src
    ${YUNETAS_BASE}/yunos/c/program_runner/src
)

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

##############################################
#   Test
##############################################
foreach(service authz tasks emailsender mqtt_broker webstats program_runner)
    add_test("${current_directory_name}/${service}" ${binary} ${service})
    set_tests_properties("${current_directory_name}/${service}" PROPERTIES TIMEOUT 90)
endforeach()
