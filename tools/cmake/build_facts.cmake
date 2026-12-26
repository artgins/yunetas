################################################################################
#   build_facts.cmake
#
#   Every executable says how it was built: `<yuno> --print-role` and the
#   command print-role of C_YUNO have an object `build` with the compiler, the
#   build type, the glibc, the TLS backends, the debug options, and the commits
#   of the SDK and of the project.
#
#   The facts are taken when the executable is LINKED, by a PRE_LINK command
#   (link_build_facts.cmake) that compiles them to a small object. So:
#     - they are never those of the configure, that can be months older,
#     - a commit relinks nothing: an executable that is up to date keeps the
#       facts of its own link, which are the true ones.
#
#   The commit of the SDK is not the HEAD of its repository at the link, but
#   the one of the installed archives. `make install` of a library of the SDK
#   writes it in outputs/lib/yuneta_sdk_commit.stamp, which ships in the
#   packages: a node with no sources of the SDK builds its projects with it.
################################################################################

set(YUNETA_SDK_COMMIT_STAMP_FILE "${YUNETAS_BASE}/outputs/lib/yuneta_sdk_commit.stamp")

#--------------------------------------------------#
#   The commit of the repository of a directory, and whether it has changes
#   with no commit in its tracked files (TRUE/FALSE).
#   Out of a repository: "" and FALSE.
#--------------------------------------------------#
function(yuneta_commit_of directory out_commit out_dirty)
    set(${out_commit} "" PARENT_SCOPE)
    set(${out_dirty} FALSE PARENT_SCOPE)

    find_program(YUNETA_GIT git)
    if(NOT YUNETA_GIT)
        message(WARNING "Yuneta: no git here, the binaries will not say their commit")
        return()
    endif()

    execute_process(
        COMMAND ${CMAKE_COMMAND} -E env LC_ALL=C     # its error is read below
            ${YUNETA_GIT} -C "${directory}" rev-parse HEAD
        OUTPUT_VARIABLE _commit
        ERROR_VARIABLE _error
        RESULT_VARIABLE _rc
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )
    if(NOT _rc EQUAL 0)
        if(NOT _error MATCHES "not a git repository")
            message(WARNING "Yuneta: the commit of ${directory} is not known: ${_error}")
        endif()
        return()
    endif()

    execute_process(
        COMMAND ${YUNETA_GIT} -C "${directory}" status
            --porcelain --untracked-files=no --ignore-submodules=dirty
        OUTPUT_VARIABLE _changes
        ERROR_VARIABLE _error
        RESULT_VARIABLE _rc
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_STRIP_TRAILING_WHITESPACE
    )
    if(NOT _rc EQUAL 0)
        message(WARNING "Yuneta: the changes of ${directory} are not known: ${_error}")
        return()
    endif()

    set(${out_commit} "${_commit}" PARENT_SCOPE)
    if(NOT _changes STREQUAL "")
        set(${out_dirty} TRUE PARENT_SCOPE)
    endif()
endfunction()

#--------------------------------------------------#
#   Record the commit of the archives of the SDK: "<commit> clean|dirty"
#   Called by the install of each library of the SDK
#--------------------------------------------------#
function(yuneta_write_sdk_commit_stamp)
    yuneta_commit_of("${YUNETAS_BASE}" _commit _dirty)
    if(_dirty)
        set(_state "dirty")
    else()
        set(_state "clean")
    endif()
    file(WRITE "${YUNETA_SDK_COMMIT_STAMP_FILE}" "${_commit} ${_state}\n")
endfunction()

#--------------------------------------------------#
#   Give its build facts to each executable of this directory
#   project.cmake defers it to the end of the CMakeLists.txt that includes it
#--------------------------------------------------#
function(yuneta_add_build_facts)
    get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_target ${_targets})
        get_target_property(_type ${_target} TYPE)
        get_target_property(_done ${_target} YUNETA_BUILD_FACTS)
        if(NOT _type STREQUAL "EXECUTABLE" OR _done)
            continue()
        endif()
        set(_object "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${_target}.dir/yuneta_build_facts.o")
        add_custom_command(TARGET ${_target} PRE_LINK
            COMMAND ${CMAKE_COMMAND}
                "-DYUNETAS_BASE=${YUNETAS_BASE}"
                "-DC_COMPILER=${CMAKE_C_COMPILER}"
                "-DBUILD_TYPE=${CMAKE_BUILD_TYPE}"
                "-DPROJECT_DIR=${CMAKE_CURRENT_SOURCE_DIR}"
                "-DOBJECT=${_object}"
                -P "${YUNETAS_BASE}/tools/cmake/link_build_facts.cmake"
            VERBATIM
        )
        # An option, not a library: a library would be a file to build first
        target_link_options(${_target} PRIVATE "${_object}")
        set_target_properties(${_target} PROPERTIES YUNETA_BUILD_FACTS TRUE)
    endforeach()
endfunction()
