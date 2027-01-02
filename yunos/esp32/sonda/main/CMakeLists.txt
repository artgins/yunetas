if(CONFIG_SONDA_CA_CERT)
    set(certs ca.pem)
endif()

idf_component_register(
    SRCS
        app_main.c
        c_sonda.c
    INCLUDE_DIRS .
    REQUIRES esp_jansson esp_gobj esp_yuneta esp_c_prot ads111x
    EMBED_TXTFILES ${certs}
)
