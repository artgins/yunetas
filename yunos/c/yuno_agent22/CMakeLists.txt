##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(yuneta_agent22 C)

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
    src/c_agent22.c
)
SET (YUNO_HDRS
    src/c_agent22.h
)

#----------------------------------------#
#   The job of build-package, a script
#   that the binary carries. ONE target
#   makes the headers: with the command
#   in the sources of both executables, a
#   parallel make ran it twice at once,
#   and one run deleted the other's .tmp
#----------------------------------------#
set(BUILD_PACKAGE_JOB_H "${CMAKE_CURRENT_BINARY_DIR}/build_package_job.h")
add_custom_command(
    OUTPUT "${BUILD_PACKAGE_JOB_H}"
    COMMAND "${CMAKE_COMMAND}"
        "-DIN=${CMAKE_CURRENT_SOURCE_DIR}/src/build_package_job.sh"
        "-DOUT=${BUILD_PACKAGE_JOB_H}"
        "-DNAME=build_package_job_sh"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_text.cmake"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/build_package_job.sh"
        "${CMAKE_CURRENT_SOURCE_DIR}/embed_text.cmake"
    COMMENT "Embedding build_package_job.sh"
)
#----------------------------------------#
#   The job of check-projects, the same way
#----------------------------------------#
set(CHECK_PROJECTS_JOB_H "${CMAKE_CURRENT_BINARY_DIR}/check_projects_job.h")
add_custom_command(
    OUTPUT "${CHECK_PROJECTS_JOB_H}"
    COMMAND "${CMAKE_COMMAND}"
        "-DIN=${CMAKE_CURRENT_SOURCE_DIR}/src/check_projects_job.py"
        "-DOUT=${CHECK_PROJECTS_JOB_H}"
        "-DNAME=check_projects_job_py"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_text.cmake"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/check_projects_job.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/embed_text.cmake"
    COMMENT "Embedding check_projects_job.py"
)
#----------------------------------------#
#   The job of build-projects and test-sdk
#----------------------------------------#
set(SOURCE_NODE_JOB_H "${CMAKE_CURRENT_BINARY_DIR}/source_node_job.h")
add_custom_command(
    OUTPUT "${SOURCE_NODE_JOB_H}"
    COMMAND "${CMAKE_COMMAND}"
        "-DIN=${CMAKE_CURRENT_SOURCE_DIR}/src/source_node_job.py"
        "-DOUT=${SOURCE_NODE_JOB_H}"
        "-DNAME=source_node_job_py"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_text.cmake"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/source_node_job.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/embed_text.cmake"
    COMMENT "Embedding source_node_job.py"
)
add_custom_target(agent22_jobs_headers DEPENDS
    "${BUILD_PACKAGE_JOB_H}" "${CHECK_PROJECTS_JOB_H}" "${SOURCE_NODE_JOB_H}"
)

##############################################
#   yuno
##############################################
add_yuno_executable(${PROJECT_NAME} ${YUNO_SRCS} ${YUNO_HDRS})
add_dependencies(${PROJECT_NAME} agent22_jobs_headers)
target_include_directories(${PROJECT_NAME} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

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
#   yuno agent44
##############################################
SET (YUNO44_SRCS
    src/main44.c
    src/c_agent22.c
)
SET (YUNO44_HDRS
)
add_yuno_executable("yuneta_agent44" ${YUNO44_SRCS} ${YUNO44_HDRS})
add_dependencies("yuneta_agent44" agent22_jobs_headers)
target_include_directories("yuneta_agent44" PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

if(CONFIG_FULLY_STATIC)
    set_target_properties("yuneta_agent44" PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()

target_link_libraries("yuneta_agent44"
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
    DESTINATION "/yuneta/agent"
)

install(
    TARGETS "yuneta_agent44"
    PERMISSIONS
    OWNER_READ OWNER_WRITE OWNER_EXECUTE
    GROUP_READ GROUP_WRITE GROUP_EXECUTE
    WORLD_READ WORLD_EXECUTE
    DESTINATION "/yuneta/agent"
)

# compile in Release mode :
#
#     cmake -DCMAKE_BUILD_TYPE=Release ..
#
# compile in Release mode optimized but adding debug symbols, useful for profiling :
#
#     cmake -DCMAKE_BUILD_TYPE=RelWithDebInfo ..
#
# compile with NO optimization and adding debug symbols :
#
#     cmake -DCMAKE_BUILD_TYPE=Debug ..
#
#
