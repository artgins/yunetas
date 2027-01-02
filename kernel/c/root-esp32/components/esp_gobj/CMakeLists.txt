#-----------------------------------------------------#
#   Get yunetas base path:
#   - defined in environment variable YUNETAS_BASE
#   - else default "/yuneta/development/yunetas"
#-----------------------------------------------------#
if(DEFINED ENV{YUNETAS_BASE})
    set(YUNETAS_BASE $ENV{YUNETAS_BASE})
else()
    set(YUNETAS_BASE "/yuneta/development/yunetas")
endif()
include("${YUNETAS_BASE}/tools/cmake/project.cmake")

#------------------------------------------------------#
#           Source
#------------------------------------------------------#
set(srcs
    src/command_parser.c
    src/dl_list.c
    src/gbmem.c
    src/gbuffer.c
    src/g_ev_kernel.c
    src/glogger.c
    src/gobj.c
    src/g_st_kernel.c
    src/helpers.c
    src/json_config.c
    src/json_replace_vars_with_regex.c
    src/json_scan.c
    src/kwid.c
    src/llhttp.c
    src/llhttp_api.c
    src/llhttp_http.c
    src/log_udp_handler.c
    src/replace_string.c
    src/rotatory.c
    src/stats_parser.c
#    src/testing.c
)

set(include
    src
)

set(requires
    esp_event
    esp_jansson
)

#------------------------------------------------------#
#   The two headers that the SDK generates
#   Only them: the other headers of outputs/include are
#   installed copies, and an old one hides the source
#------------------------------------------------------#
set(generated_include "${CMAKE_BINARY_DIR}/yuneta_include")
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(header yuneta_config.h yuneta_version.h)
        configure_file("${INC_DEST_DIR}/${header}" "${generated_include}/${header}" COPYONLY)
    endforeach()
endif()

#------------------------------------------------------#
#           Register
#------------------------------------------------------#
idf_component_register(
    SRCS ${srcs}
    REQUIRES ${requires}
    INCLUDE_DIRS ${include} ${generated_include}
)

#set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -DHAVE_CONFIG_H=1")
#target_compile_options(${COMPONENT_LIB} PRIVATE "-Wno-format-truncation")
