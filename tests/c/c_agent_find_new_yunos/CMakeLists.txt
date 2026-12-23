##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_c_agent_find_new_yunos C)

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
    src/c_test_find_new_yunos.c
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/find_new_yunos.c
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/node_ports.c
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/restart_plan.c
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src/yuno_config_file.c
)
SET (YUNO_HDRS
    src/c_test_find_new_yunos.h
)

##############################################
#   Binary
##############################################
add_yuno_executable(${PROJECT_NAME} ${YUNO_SRCS} ${YUNO_HDRS})

# find_new_yunos.c and the treedb schema of the agent are its own sources
target_include_directories(${PROJECT_NAME} PRIVATE
    ${YUNETAS_BASE}/yunos/c/yuno_agent/src
)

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
#   Test
##############################################
# In a network of its own: the agent does not give a port that a process
# of the node listens on, and the test expects the first ones of a range
add_test(
    NAME ${PROJECT_NAME}
    COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/run_test.sh $<TARGET_FILE:${PROJECT_NAME}>
)
