##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(test_timeranger2 C)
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
    test_tranger_startup
    test_topic_pkey_integer
    test_topic_pkey_integer_iterator
    test_topic_pkey_integer_iterator2
    test_topic_pkey_integer_iterator3
    test_topic_pkey_integer_iterator4
    test_topic_pkey_integer_iterator5
    test_topic_pkey_integer_iterator6
    test_delete_instance
    test_delete_key_propagation
    test_delete_topic
    test_delete_key_files
    test_delete_key_files_follower
    test_archive_key_files
    test_purge_replica_reads
    test_date_bound_units
    test_rt_disk_multi_feed
    test_rt_disk_overflow
    test_fs_watcher_overflow
    test_rt_disk_watcher_gone
    test_rt_disk_unwatched_key
    test_rt_disk_emfile
    test_out_of_order_append
    test_pkey_path_traversal
    test_topic_path_traversal
    test_fields_of_disk
    test_read_never_exits
    test_iterator_index
    test_late_record
    test_stop_reopen
    test_append_md_contract
    test_rt_mem_callback_changes_lists
    test_str2system_flag
    test_tm_order
    test_lost_lock
    test_topic_var_replace
    test_key_reborn_pages
    test_open_list_history
    test_unreadable_at_open
    test_uncommitted_append
    test_append_records
    test_compress
    test_torn_md2_tail
    test_rows_without_content
    test_md2_read_error
    test_md2_short_write
    test_nul_escape_record
    test_torn_tail_check_fails
    test_testing
    test_cmp_file_ids
    test_dir_identity
    test_unlistable_dirs
    test_unlisted_relist_once
    test_tr2check
    test_append_record_text
    test_path_too_long
    test_rt_disk_id_in_use
    test_rt_disk_feed_at_open
    test_rt_disk_written_before_feed
    test_fd_cache_limit
    test_cipher_records
    test_min_sdk
    test_sync
    test_start_sync
    test_store_copy
    test_ship_copy
    test_store_journal
    test_store_replica
    test_replica_promotion
    test_stats_history
    test_cipher_groups
    test_cipher_core_dump
    test_cipher_replica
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
    if(test STREQUAL "test_md2_read_error")
        # The test fails the read of one md2 file in its own __wrap_pread()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=pread")
    endif()
    if(test STREQUAL "test_stats_history")
        # The test has the time of the waits, and counts the writes that are
        # tried
        target_link_options(${binary} PRIVATE
            "-Wl,--wrap=test_msectimer,--wrap=start_msectimer,--wrap=tranger2_append_record")
    endif()
    if(test STREQUAL "test_md2_short_write")
        # The test writes a md2 row short and fails its cut back, in its own
        # __wrap_write() and __wrap_ftruncate()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=write,--wrap=ftruncate")
    endif()
    if(test STREQUAL "test_compress")
        # The test sees the order in which a wipe reaches the disk, and fails
        # one of its steps
        target_link_options(${binary} PRIVATE "-Wl,--wrap=fdatasync,--wrap=rename")
    endif()
    if(test STREQUAL "test_cmp_file_ids")
        # A unit test: it #includes timeranger2.c to reach a PRIVATE function
        target_include_directories(${binary} PRIVATE
            ${YUNETAS_BASE}/kernel/c/timeranger2/src
        )
    endif()
    if(test STREQUAL "test_dir_identity")
        # A unit test: it #includes timeranger2.c to reach a PRIVATE
        # function, and fails statx() in its own __wrap_statx()
        target_include_directories(${binary} PRIVATE
            ${YUNETAS_BASE}/kernel/c/timeranger2/src
        )
        target_link_options(${binary} PRIVATE "-Wl,--wrap=statx")
    endif()
    if(test STREQUAL "test_path_too_long")
        # A unit test: it #includes timeranger2.c to reach the PRIVATE
        # functions that build a path from a topic's directory
        target_include_directories(${binary} PRIVATE
            ${YUNETAS_BASE}/kernel/c/timeranger2/src
        )
    endif()
    if(test STREQUAL "test_unlisted_relist_once")
        # The test fails the readdir() of one key directory in its own
        # __wrap_opendir() and __wrap_readdir()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=opendir,--wrap=readdir,--wrap=closedir")
    endif()
    if(test STREQUAL "test_delete_key_propagation")
        # The test fails a stat(), an opendir() and a readdir() of one path in
        # its own __wrap_stat(), __wrap_opendir() and __wrap_readdir(), and
        # holds the master's delete signals in __wrap_rmdir(), and reads the
        # delete sequence when a key leaves keys/ in __wrap_rename()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=stat,--wrap=opendir,--wrap=readdir,--wrap=rmdir,--wrap=rename")
    endif()
    if(test STREQUAL "test_rt_disk_unwatched_key")
        # The test fails the watch of one key directory (ENOSPC) in its own
        # __wrap_inotify_add_watch()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=inotify_add_watch")
    endif()
    if(test STREQUAL "test_fs_watcher_overflow")
        # The test fails FIONREAD once in its own __wrap_ioctl(), and the
        # watch of one directory (ENOSPC) in __wrap_inotify_add_watch()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=ioctl,--wrap=inotify_add_watch")
    endif()
    if(test STREQUAL "test_purge_replica_reads")
        # The test fails the read of one base of a key in its own
        # __wrap_fopen(), and purges a key on the master just before the
        # replica opens one of its md2 files in __wrap_open()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=open,--wrap=fopen")
    endif()
    if(test STREQUAL "test_start_sync")
        # The test sees each fsync that the store asks, and fails one, in its
        # own __wrap_yev_start_event()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=yev_start_event")
    endif()
    if(test STREQUAL "test_store_journal")
        # Each step of the walk does one unit of work with the test's own
        # __wrap_test_msectimer(). __wrap_write() is a disk that is full, and the
        # controls of the test drop one kind of what the store says
        target_link_options(${binary} PRIVATE "-Wl,--wrap=test_msectimer,--wrap=write,--wrap=newfile,--wrap=fsync,--wrap=rmrdir,--wrap=tr2_journal_note_changed,--wrap=tr2_journal_note_replaced,--wrap=tr2_journal_note_renamed,--wrap=tr2_journal_note_opened,--wrap=tr2_journal_note_rewritten")
    endif()
    if(test STREQUAL "test_store_replica")
        # As in test_store_journal: slices of one unit, and the controls. The
        # power cuts of the test look at what goes to the disk in __wrap_syncfs().
        # __wrap_fopen() writes in the journal between two reads of the sender
        target_link_options(${binary} PRIVATE "-Wl,--wrap=test_msectimer,--wrap=fopen,--wrap=syncfs,--wrap=statvfs,--wrap=tr2_journal_note_changed,--wrap=tr2_journal_note_replaced,--wrap=tr2_journal_note_renamed,--wrap=tr2_journal_note_opened")
    endif()
    if(test STREQUAL "test_replica_promotion")
        # The test copies its directory before each call that changes the disk, and
        # makes each one fail. __wrap_lstat() and __wrap_readdir() are a disk that cannot be looked at
        target_link_options(${binary} PRIVATE "-Wl,--wrap=rename,--wrap=unlink,--wrap=fsync,--wrap=mkdir,--wrap=lstat,--wrap=readdir,--wrap=time_in_milliseconds_monotonic")
    endif()
    if(test STREQUAL "test_ship_copy")
        # The test has slices of one unit in its own __wrap_test_msectimer(), a
        # disk that fails in __wrap_syncfs() or is full in __wrap_statvfs(), and
        # it looks at what goes to the disk in __wrap_tr2_sync_touch()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=test_msectimer,--wrap=syncfs,--wrap=statvfs,--wrap=tr2_sync_touch")
    endif()
    if(test STREQUAL "test_store_copy")
        # Each step of the copy does one unit of work with the test's own
        # __wrap_test_msectimer(), and the control of the test drops what the
        # store says of its removals in __wrap_tr2_copy_note_replaced().
        # __wrap_syncfs() is a disk that fails, and __wrap_readdir() gives a
        # name twice. The two of tr2_sync say what the filesystem and the
        # kernel of the machine are
        target_link_options(${binary} PRIVATE "-Wl,--wrap=test_msectimer,--wrap=tr2_copy_note_replaced,--wrap=syncfs,--wrap=readdir")
        target_link_options(${binary} PRIVATE "-Wl,--wrap=tr2_sync_keeps_order_of_names,--wrap=tr2_sync_seconds_of_kernel,--wrap=tr2_sync_touch")
        # It runs the tr2restore of THIS checkout, as test_tr2check (below)
        if(TARGET tr2restore)
            add_dependencies(${binary} tr2restore)
            target_compile_definitions(${binary} PRIVATE TR2RESTORE_BIN="$<TARGET_FILE:tr2restore>")
        else()
            target_compile_definitions(${binary} PRIVATE
                TR2RESTORE_BIN="${YUNETAS_BASE}/utils/c/tr2restore/build/tr2restore")
        endif()
    endif()
    if(test STREQUAL "test_torn_tail_check_fails")
        # The test fails the open of a content file in its own __wrap_open()
        target_link_options(${binary} PRIVATE "-Wl,--wrap=open")
    endif()

    if(test STREQUAL "test_tr2check")
        # The test runs the tr2check tool of THIS checkout: the one built in
        # this tree when there is one (ENABLE_SDK), else the one of its module
        # build dir, which `yunetas build` and the first step of `yunetas test`
        # build. Not /yuneta/bin/tr2check: that is machine-wide, the last one
        # installed, and a worktree run (an A/B against the last tag, the
        # release suite of a node) would test somebody else's
        if(TARGET tr2check)
            add_dependencies(${binary} tr2check)
            target_compile_definitions(${binary} PRIVATE TR2CHECK_BIN="$<TARGET_FILE:tr2check>")
        else()
            target_compile_definitions(${binary} PRIVATE
                TR2CHECK_BIN="${YUNETAS_BASE}/utils/c/tr2check/build/tr2check")
        endif()
    endif()

    if(test STREQUAL "test_date_bound_units")
        # The test runs the tr2search, tr2list and tr2keys tools of THIS checkout, as
        # test_tr2check runs its tr2check (see there)
        foreach(tool tr2search tr2list tr2keys)
            string(TOUPPER "${tool}" TOOL)
            if(TARGET ${tool})
                add_dependencies(${binary} ${tool})
                target_compile_definitions(${binary} PRIVATE ${TOOL}_BIN="$<TARGET_FILE:${tool}>")
            else()
                target_compile_definitions(${binary} PRIVATE
                    ${TOOL}_BIN="${YUNETAS_BASE}/utils/c/${tool}/build/${tool}")
            endif()
        endforeach()
    endif()

    add_test("${current_directory_name}/${test}" ${binary})

endforeach()

#   The check of the bytes of a replica, in a directory of its own
add_test("${current_directory_name}/test_store_replica_check" test_store_replica check)
add_test("${current_directory_name}/test_store_replica_directed" test_store_replica directed)

##############################################
#   What the tests share, for ctest -j
##############################################
#   test_topic_pkey_integer fills tr_topic_pkey_integer, the iterators read
#   it (each opens it as master: one at a time) and _iterator6 appends to
#   it, so it goes last. RUN_SERIAL: their times are the trend the release
#   checklist reads, which other tests running at once would skew.
set_tests_properties("${current_directory_name}/test_topic_pkey_integer" PROPERTIES
    FIXTURES_SETUP tr_topic_pkey_integer
    RESOURCE_LOCK tr_topic_pkey_integer
    RUN_SERIAL TRUE
)
set(PKEY_INTEGER_READERS
    test_topic_pkey_integer_iterator
    test_topic_pkey_integer_iterator2
    test_topic_pkey_integer_iterator3
    test_topic_pkey_integer_iterator4
    test_topic_pkey_integer_iterator5
)
set(PKEY_INTEGER_READER_TESTS "")
foreach(test ${PKEY_INTEGER_READERS})
    set_tests_properties("${current_directory_name}/${test}" PROPERTIES
        FIXTURES_REQUIRED tr_topic_pkey_integer
        RESOURCE_LOCK tr_topic_pkey_integer
        RUN_SERIAL TRUE
    )
    list(APPEND PKEY_INTEGER_READER_TESTS "${current_directory_name}/${test}")
endforeach()
set_tests_properties("${current_directory_name}/test_topic_pkey_integer_iterator6" PROPERTIES
    FIXTURES_REQUIRED tr_topic_pkey_integer
    RESOURCE_LOCK tr_topic_pkey_integer
    DEPENDS "${PKEY_INTEGER_READER_TESTS}"
    RUN_SERIAL TRUE
)

#   tr_delete_instance is tr_treedb_delete_instance's database too
set_tests_properties("${current_directory_name}/test_delete_instance" PROPERTIES
    RESOURCE_LOCK tr_delete_instance
)

#   Both flood the per-user inotify queue
set_tests_properties(
    "${current_directory_name}/test_fs_watcher_overflow"
    "${current_directory_name}/test_rt_disk_overflow"
    PROPERTIES RESOURCE_LOCK inotify_flood
)

#   Built with ASan it says so and is skipped (see its main())
set_tests_properties("${current_directory_name}/test_cipher_core_dump"
    PROPERTIES SKIP_RETURN_CODE 77)

#   Alone under ctest -j: it asserts the watcher's cost per directory on a
#   big tree against a small one (at most 6 times), and other tests loading
#   the machine at the same time inflate the big pass only. On a staging node at
#   -j8 it measured 48 us against 713 (31 s alone, 86 s in the suite)
set_tests_properties("${current_directory_name}/test_fs_watcher_overflow"
    PROPERTIES RUN_SERIAL TRUE)

#
#   Alone under ctest -j: it compares two timed batches (1000 and 2000
#   lists, the second under 2.7 times the first), and a load that hits only
#   one of them changes the ratio
#
set_tests_properties("${current_directory_name}/test_rt_disk_multi_feed"
    PROPERTIES RUN_SERIAL TRUE)
