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
    src/msg_ievent.c
    src/istream.c
    src/ghttp_parser.c
    src/c_prot_http_cl.c
    src/c_ievent_cli.c
    src/c_prot_tcp4h.c
    src/c_ota.c
)

set(include
    src
)

if(CONFIG_YUNETA_MODBUS_MASTER)
    list(APPEND srcs "${YUNETAS_BASE}/modules/c/modbus/src/c_prot_modbus_m.c")
    list(APPEND include "${YUNETAS_BASE}/modules/c/modbus/src")
endif()

set(requires
    esp_yuneta
    app_update
)

#------------------------------------------------------#
#           Register
#------------------------------------------------------#
idf_component_register(
    SRCS ${srcs}
    REQUIRES ${requires}
    INCLUDE_DIRS ${include} ${INC_DEST_DIR}
)

#set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -DHAVE_CONFIG_H=1")
#target_compile_options(${COMPONENT_LIB} PRIVATE "-Wno-format-truncation")
