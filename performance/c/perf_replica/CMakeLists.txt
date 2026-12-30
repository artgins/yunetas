##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(perf_replica C)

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
SET (YUNO_SRCS
    src/main.c
    src/c_perf_replica.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_replica_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_archive_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_tester.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_replica_keeper.c
)
SET (YUNO_HDRS
    src/c_perf_replica.h
)

##############################################
#   yuno
##############################################
add_yuno_executable(${PROJECT_NAME} ${YUNO_SRCS} ${YUNO_HDRS})
target_include_directories(${PROJECT_NAME} PRIVATE
    ${YUNETAS_BASE}/yunos/c/archive_sender/src
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src
)
# main.c reads the answers of the keeper in the report of the sender
target_link_options(${PROJECT_NAME} PRIVATE "-Wl,--wrap=tr2_replica_sender_report")

if(CONFIG_FULLY_STATIC)
    set_target_properties(${PROJECT_NAME} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()

target_link_libraries(${PROJECT_NAME}
    ${YUNETAS_KERNEL_LIBS}
    ${YUNETAS_EXTERNAL_LIBS}
    ${YUNETAS_PCRE_LIBS}
    ${JWT_LIBS}
    ${OPENSSL_LIBS}
    ${MBEDTLS_LIBS}
    ${DEBUG_LIBS}
)

##############################################
#   Installation
##############################################
install(
    TARGETS ${PROJECT_NAME}
    PERMISSIONS
    OWNER_READ OWNER_WRITE OWNER_EXECUTE
    GROUP_READ GROUP_WRITE GROUP_EXECUTE
    WORLD_READ WORLD_EXECUTE
    DESTINATION ${BIN_DEST_DIR}
)

# ctest runs it small: it checks that the benchmark runs and that the replica
# is the store. The figures of a release come from a run with the default sizes.
add_test(NAME ${PROJECT_NAME} COMMAND
    ${CMAKE_CURRENT_SOURCE_DIR}/perf_replica.py --program=$<TARGET_FILE:${PROJECT_NAME}>
    --keys=500 --rate=500 --warm-up=3 --seconds=5)
# A benchmark runs alone under ctest -j: its figures and the time windows
# of the tests would skew each other
set_tests_properties(${PROJECT_NAME} PROPERTIES RUN_SERIAL TRUE)
