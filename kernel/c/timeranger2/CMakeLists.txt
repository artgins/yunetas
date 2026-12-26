##############################################
#   CMake
##############################################
cmake_minimum_required(VERSION 3.11)
project(timeranger2 C)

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

##############################################
#   Source
##############################################
set (SRCS
    src/fs_watcher.c
    src/timeranger2.c
    src/tr2_cipher.c
    src/tr2_cipher.h
    src/tr2_copy.c
    src/tr2_copy.h
    src/tr2_journal.c
    src/tr2_note.c
    src/tr2_note.h
    src/tr2_secret.c
    src/tr2_secret.h
    src/tr2_ship.c
    src/tr2_ship_base.h
    src/tr2_replica_sender.c
    src/tr2_replica_keeper.c
    src/tr2_promotion.c
    src/tr2_compare.c
    src/tr2_listing.c
    src/tr2_stats.c
    src/tr2_sync.c
    src/tr2_sync.h
    src/tr2_zip.c
    src/tr2_zip.h
    src/tr_msg.c
    src/tr_msg2db.c
    src/tr_queue.c
    src/tr_treedb.c
    src/treedb_system_schema.c
)

set (HDRS
    src/fs_watcher.h
    src/timeranger2.h
    src/tr2_journal.h
    src/tr2_ship.h
    src/tr2_replica.h
    src/tr2_stats.h
    src/tr_msg.h
    src/tr_msg2db.h
    src/tr_queue.h
    src/tr_treedb.h
    src/treedb_system_schema.h
)


##############################################
#   Lib
##############################################
add_library(${PROJECT_NAME} ${SRCS} ${HDRS})

target_link_options(${PROJECT_NAME} PUBLIC LINKER:-Map=${PROJECT_NAME}.map)

##############################################
#   System install
##############################################
install(FILES ${HDRS} DESTINATION ${INC_DEST_DIR})

install(
    TARGETS ${PROJECT_NAME}
    PERMISSIONS
    OWNER_READ OWNER_WRITE
    GROUP_READ GROUP_WRITE
    WORLD_READ
    DESTINATION ${LIB_DEST_DIR}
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
