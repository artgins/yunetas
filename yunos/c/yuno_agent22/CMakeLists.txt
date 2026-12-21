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
#   makes the header: with the command in
#   the sources of both executables, a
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
add_custom_target(build_package_job_header DEPENDS "${BUILD_PACKAGE_JOB_H}")

##############################################
#   yuno
##############################################
add_yuno_executable(${PROJECT_NAME} ${YUNO_SRCS} ${YUNO_HDRS})
add_dependencies(${PROJECT_NAME} build_package_job_header)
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
add_dependencies("yuneta_agent44" build_package_job_header)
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

#   /usr/libexec/yuneta/install-package (templates/install-package) is the
#   root half of install-package of agent22 and of `yunetas
#   install-stored-package`. A package installs it. A node that builds from
#   source gets it with packages/install-yuneta-package-installer.sh, and a
#   `git pull` does not update it: say it when it is not this tree's, and
#   when it is missing on a node that takes a package (the mark
#   allow-package-over-source; without it a source node takes none).
install(CODE "set(_yuneta_install_package \"${YUNETAS_BASE}/packages/templates/install-package\")")
install(CODE [[
    set(_installed "/usr/libexec/yuneta/install-package")
    if(EXISTS "${_installed}")
        execute_process(
            COMMAND "${CMAKE_COMMAND}" -E compare_files "${_installed}" "${_yuneta_install_package}"
            RESULT_VARIABLE _same_rc
        )
        if(NOT _same_rc EQUAL 0)
            message(WARNING "${_installed} is not this tree's. From this checkout, as root: packages/install-yuneta-package-installer.sh (-n: what it would do)")
        endif()
    elseif(EXISTS "/etc/yuneta/allow-package-over-source")
        message(WARNING "${_installed} is missing, and this node takes a package (/etc/yuneta/allow-package-over-source): 'yunetas install-stored-package' cannot install one. From this checkout, as root: packages/install-yuneta-package-installer.sh (-n: what it would do)")
    endif()
]])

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
