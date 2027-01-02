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
    test_c_tranger
    test_c_tranger_replica
    test_c_tranger_feed_ids
    test_c_tranger_two_yunos
    test_c_tranger_command_records
    test_c_tranger_owner_handles
    test_c_tranger_cipher
    test_c_tranger_sync
    test_c_tranger_compress
    test_c_tranger_copy
    test_c_tranger_journal
    test_c_tranger_retention
    test_c_tranger_history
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
    target_link_options(${binary} PUBLIC LINKER:-Map=${binary}.map)
    if(test STREQUAL "test_c_tranger_sync")
        # The test counts each syncfs() and each fsync of the loop, and sees
        # the end of each sync
        target_link_options(${binary} PRIVATE
            "-Wl,--wrap=syncfs" "-Wl,--wrap=yev_start_event" "-Wl,--wrap=tranger2_start_sync"
        )
    endif()
    if(test STREQUAL "test_c_tranger_compress")
        # The test counts the slices of the compression, and makes them short
        target_link_options(${binary} PRIVATE "-Wl,--wrap=tranger2_compress_step" "-Wl,--wrap=start_msectimer")
    endif()
    if(test STREQUAL "test_c_tranger_retention")
        # The test makes each pass begin, counts the purges, and makes the slices short
        target_link_options(${binary} PRIVATE
            "-Wl,--wrap=set_timeout0" "-Wl,--wrap=tranger2_delete_key_files" "-Wl,--wrap=start_msectimer"
        )
    endif()
    if(test STREQUAL "test_c_tranger_history")
        # The test makes each pass begin, and sets the year of the clock
        target_link_options(${binary} PRIVATE
            "-Wl,--wrap=set_timeout0" "-Wl,--wrap=time_in_seconds"
        )
    endif()
    if(test STREQUAL "test_c_tranger_journal")
        # The test ends the wait of the next try when it wants, and its slices
        # can do one unit of work
        target_link_options(${binary} PRIVATE
            "-Wl,--wrap=set_timeout0" "-Wl,--wrap=tranger2_journal_step" "-Wl,--wrap=start_msectimer"
            "-Wl,--wrap=tranger2_open_journal")
    endif()
    if(test STREQUAL "test_c_tranger_copy")
        # The test makes the long waits of the timer short, and the slices too
        target_link_options(${binary} PRIVATE
            "-Wl,--wrap=set_timeout0" "-Wl,--wrap=tranger2_copy_step" "-Wl,--wrap=start_msectimer"
        )
    endif()

    add_test("${current_directory_name}/${test}" ${binary})

endforeach()
