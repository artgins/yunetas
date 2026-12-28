################################################################################
#   install_shared_tree.cmake
#
#   install_shared_tree(<directory> <destination>): install what is IN a
#   directory of the sources into a directory of /yuneta that can belong to
#   another user.
#
#   The .deb and the .rpm give every directory of /yuneta to the user yuneta,
#   with the write permission of its group, and a developer builds with their
#   own user, a member of that group. install(DIRECTORY) sets the permissions
#   of each directory that it finds, and only the owner of a directory can do
#   that: "file INSTALL cannot set permissions on ...: Operation not
#   permitted", in the middle of `yunetas build`. The same occurs with a file
#   of another user that has the time of the one to install.
#
#   So here a directory that exists keeps its owner and its mode, and each
#   file is removed first and written again, which needs only the write
#   permission of the group on its directory. A file that the sources do not
#   have is left as it is.
#
#   Copyright (c) 2026, ArtGins.
#   All Rights Reserved.
################################################################################
function(install_shared_tree SOURCE_DIR DESTINATION_DIR)
    get_filename_component(_source "${SOURCE_DIR}" ABSOLUTE)
    install(CODE "
set(_tree_source \"${_source}\")
set(_tree_destination \"${DESTINATION_DIR}\")")
    install(CODE [[
file(GLOB_RECURSE _tree_files RELATIVE "${_tree_source}" "${_tree_source}/*")
foreach(_tree_file IN LISTS _tree_files)
    get_filename_component(_tree_dir "${_tree_destination}/${_tree_file}" DIRECTORY)
    file(MAKE_DIRECTORY "${_tree_dir}")
    file(REMOVE "${_tree_destination}/${_tree_file}")
    file(INSTALL
        DESTINATION "${_tree_dir}"
        TYPE FILE
        USE_SOURCE_PERMISSIONS
        FILES "${_tree_source}/${_tree_file}"
    )
endforeach()]])
endfunction()
