##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(dba_postgres C)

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
#   NOT a static binary, also with CONFIG_FULLY_STATIC
#
#   The libpq.a of a distribution needs the archives of Kerberos, LDAP and
#   curl, and the distributions do not ship the ones of Kerberos. So libpq
#   is the shared one, with the OpenSSL of the distribution behind it. The
#   OpenSSL of the SDK is static in the yuno, and --exclude-libs keeps its
#   symbols inside: libpq must not find them.
#----------------------------------------#
set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,--exclude-libs,ALL")


##############################################
#   Source
##############################################
SET (YUNO_SRCS
    src/main.c
    src/c_dba_postgres.c
)
SET (YUNO_HDRS
    src/c_dba_postgres.h
)

##############################################
#   Compilation condition
##############################################
if(CONFIG_DBA_POSTGRES AND CONFIG_MODULE_POSTGRES)

##############################################
#   yuno
##############################################
add_yuno_executable(${PROJECT_NAME} ${YUNO_SRCS} ${YUNO_HDRS})

target_link_libraries(${PROJECT_NAME}
    ${YUNETAS_KERNEL_LIBS}
    ${YUNETAS_EXTERNAL_LIBS}
    ${YUNETAS_PCRE_LIBS}
    ${JWT_LIBS}
    ${OPENSSL_LIBS}
    ${MBEDTLS_LIBS}
    ${DEBUG_LIBS}
    ${MODULE_POSTGRES}  # libyunetas-module-postgres.a, by full path (it was a bare libyunetas-c_postgres.a, a name no build makes)
    pq          # the shared one: see above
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
    DESTINATION ${YUNOS_DEST_DIR}
)

##############################################
#   Compilation condition
##############################################
else()
    install(CODE "message(STATUS \"Nothing to install\")")
endif()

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
