##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_archive_shipping C)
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
    main_test1.c
    c_test1.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_archive_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_copy_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_replica_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_archive_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_tester.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_replica_keeper.c
)
SET (YUNO_HDRS
    c_test1.h
    test_pki.h
)

##############################################
#   Binary
##############################################
set(binary "test_archive_shipping")
add_yuno_executable(${binary} ${YUNO_SRCS} ${YUNO_HDRS})

# the gclasses of the two yunos are their own sources
target_include_directories(${binary} PRIVATE
    ${YUNETAS_BASE}/yunos/c/archive_sender/src
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src
)

if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()

target_link_libraries(${binary}
    ${MODULE_TEST}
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
add_test("${current_directory_name}/test1" ${binary})

# A batch comes while the archive is scanned, in __wrap_opendir()
target_link_options(${binary} PRIVATE "-Wl,--wrap=opendir")

##############################################
#   Binary 2: the keeper against a fake sender
##############################################
set(binary2 "test_archive_shipping2")
add_yuno_executable(${binary2}
    main_test2.c
    c_test2.c
    c_test2.h
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_archive_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_tester.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_replica_keeper.c
)
target_include_directories(${binary2} PRIVATE
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src
)
if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary2} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()
target_link_libraries(${binary2}
    ${MODULE_TEST}
    ${YUNETAS_KERNEL_LIBS}
    ${YUNETAS_EXTERNAL_LIBS}
    ${YUNETAS_PCRE_LIBS}
    ${JWT_LIBS}
    ${OPENSSL_LIBS}
    ${MBEDTLS_LIBS}
    ${DEBUG_LIBS}
)
# its slices of work end after one read, in __wrap_test_msectimer()
target_link_options(${binary2} PRIVATE "-Wl,--wrap=test_msectimer")
add_test("${current_directory_name}/test2" ${binary2})

##############################################
#   Binary 3: the copies, from copy_sender to copy_keeper
##############################################
set(binary3 "test_archive_shipping3")
add_yuno_executable(${binary3}
    main_test3.c
    c_test3.c
    c_test3.h
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_archive_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_copy_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_replica_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_archive_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_tester.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_replica_keeper.c
)
target_include_directories(${binary3} PRIVATE
    ${YUNETAS_BASE}/yunos/c/archive_sender/src
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src
)
if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary3} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()
target_link_libraries(${binary3}
    ${MODULE_TEST}
    ${YUNETAS_KERNEL_LIBS}
    ${YUNETAS_EXTERNAL_LIBS}
    ${YUNETAS_PCRE_LIBS}
    ${JWT_LIBS}
    ${OPENSSL_LIBS}
    ${MBEDTLS_LIBS}
    ${DEBUG_LIBS}
)
# the test moves the clock to a little before the time of a directory
target_link_options(${binary3} PRIVATE "-Wl,--wrap=time_in_seconds")
# It runs the tr2restore of THIS checkout
if(TARGET tr2restore)
    add_dependencies(${binary3} tr2restore)
    target_compile_definitions(${binary3} PRIVATE TR2RESTORE_BIN="$<TARGET_FILE:tr2restore>")
else()
    target_compile_definitions(${binary3} PRIVATE
        TR2RESTORE_BIN="${YUNETAS_BASE}/utils/c/tr2restore/build/tr2restore")
endif()
add_test("${current_directory_name}/test3" ${binary3})

##############################################
#   Binary 4: each side of the copies, against one written by hand
##############################################
set(binary4 "test_archive_shipping4")
add_yuno_executable(${binary4}
    main_test4.c
    c_test4.c
    c_test4.h
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_archive_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_copy_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_replica_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_archive_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_tester.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_replica_keeper.c
)
target_include_directories(${binary4} PRIVATE
    ${YUNETAS_BASE}/yunos/c/archive_sender/src
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src
)
if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary4} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()
target_link_libraries(${binary4}
    ${MODULE_TEST}
    ${YUNETAS_KERNEL_LIBS}
    ${YUNETAS_EXTERNAL_LIBS}
    ${YUNETAS_PCRE_LIBS}
    ${JWT_LIBS}
    ${OPENSSL_LIBS}
    ${MBEDTLS_LIBS}
    ${DEBUG_LIBS}
)
# the clocks and the long waits of the two gclasses are the ones of the test, and a disk that is full
target_link_options(${binary4} PRIVATE "-Wl,--wrap=time_in_milliseconds_monotonic,--wrap=start_msectimer,--wrap=mkdir,--wrap=opendir")
add_test("${current_directory_name}/test4" ${binary4})

##############################################
#   Binary 5: the live replicas, from replica_sender to replica_keeper
##############################################
set(binary5 "test_archive_shipping5")
add_yuno_executable(${binary5}
    main_test5.c
    c_test5.c
    c_test5.h
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_archive_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_copy_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_replica_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_archive_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_tester.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_replica_keeper.c
)
target_include_directories(${binary5} PRIVATE
    ${YUNETAS_BASE}/yunos/c/archive_sender/src
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src
)
if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary5} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()
target_link_libraries(${binary5}
    ${MODULE_TEST}
    ${YUNETAS_KERNEL_LIBS}
    ${YUNETAS_EXTERNAL_LIBS}
    ${YUNETAS_PCRE_LIBS}
    ${JWT_LIBS}
    ${OPENSSL_LIBS}
    ${MBEDTLS_LIBS}
    ${DEBUG_LIBS}
)
# the test moves the clock of the alerts
target_link_options(${binary5} PRIVATE "-Wl,--wrap=time_in_seconds")
add_test("${current_directory_name}/test5" ${binary5})

##############################################
#   Binary 6: the promotion of the live replicas, and the way back
##############################################
set(binary6 "test_archive_shipping6")
add_yuno_executable(${binary6}
    main_test6.c
    c_test6.c
    c_test6.h
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_archive_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_copy_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_replica_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_archive_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_tester.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_replica_keeper.c
)
target_include_directories(${binary6} PRIVATE
    ${YUNETAS_BASE}/yunos/c/archive_sender/src
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src
)
if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary6} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()
target_link_libraries(${binary6}
    ${MODULE_TEST}
    ${YUNETAS_KERNEL_LIBS}
    ${YUNETAS_EXTERNAL_LIBS}
    ${YUNETAS_PCRE_LIBS}
    ${JWT_LIBS}
    ${OPENSSL_LIBS}
    ${MBEDTLS_LIBS}
    ${DEBUG_LIBS}
)
# the test moves the clock of the alerts, and some renames of a promotion fail
target_link_options(${binary6} PRIVATE "-Wl,--wrap=time_in_seconds,--wrap=rename,--wrap=unlink")
add_test("${current_directory_name}/test6" ${binary6})

##############################################
#   Binary 7: the check of the bytes of the live replicas
##############################################
set(binary7 "test_archive_shipping7")
add_yuno_executable(${binary7}
    main_test7.c
    c_test7.c
    c_test7.h
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_archive_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_copy_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_sender/src/c_replica_sender.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_archive_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_keeper.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_copy_tester.c
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src/c_replica_keeper.c
)
target_include_directories(${binary7} PRIVATE
    ${YUNETAS_BASE}/yunos/c/archive_sender/src
    ${YUNETAS_BASE}/yunos/c/archive_keeper/src
)
if(CONFIG_FULLY_STATIC)
    set_target_properties(${binary7} PROPERTIES
        LINK_SEARCH_START_STATIC TRUE
        LINK_SEARCH_END_STATIC TRUE
    )
endif()
target_link_libraries(${binary7}
    ${MODULE_TEST}
    ${YUNETAS_KERNEL_LIBS}
    ${YUNETAS_EXTERNAL_LIBS}
    ${YUNETAS_PCRE_LIBS}
    ${JWT_LIBS}
    ${OPENSSL_LIBS}
    ${MBEDTLS_LIBS}
    ${DEBUG_LIBS}
)
# the test moves the clock of the alerts
target_link_options(${binary7} PRIVATE "-Wl,--wrap=time_in_seconds")
add_test("${current_directory_name}/test7" ${binary7})
