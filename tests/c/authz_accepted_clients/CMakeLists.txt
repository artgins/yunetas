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
#   Tests
#   The list set (test_authz_accepted_clients), not set (_any), a text
#   (_text) and a wrong type (_wrong), each with its own store
##############################################
foreach(binary
    test_authz_accepted_clients
    test_authz_accepted_clients_any
    test_authz_accepted_clients_text
    test_authz_accepted_clients_wrong
)
    add_yuno_executable(${binary} test_authz_accepted_clients.c)

    if(binary STREQUAL "test_authz_accepted_clients_any")
        target_compile_definitions(${binary} PRIVATE ANY_CLIENT)
    elseif(binary STREQUAL "test_authz_accepted_clients_text")
        target_compile_definitions(${binary} PRIVATE ONE_CLIENT)
    elseif(binary STREQUAL "test_authz_accepted_clients_wrong")
        target_compile_definitions(${binary} PRIVATE WRONG_CLIENTS)
    endif()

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

    add_test("${current_directory_name}/${binary}" ${binary})
    # one .c names the four stores (#ifdef): the checker sees all in each
    set_tests_properties("${current_directory_name}/${binary}" PROPERTIES
        TIMEOUT 60 RESOURCE_LOCK authz_accepted_clients_store)
endforeach()
