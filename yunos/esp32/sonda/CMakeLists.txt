##############################################
#   sonda: a yuno for the ESP32 (ESP-IDF)
#   See README.md
##############################################
cmake_minimum_required(VERSION 3.22)

if(DEFINED ENV{YUNETAS_BASE})
    set(YUNETAS_BASE $ENV{YUNETAS_BASE})
else()
    set(YUNETAS_BASE "/yuneta/development/yunetas")
endif()

set(EXTRA_COMPONENT_DIRS
    ${YUNETAS_BASE}/kernel/c/root-esp32/components
    ${YUNETAS_BASE}/kernel/c/root-esp32/common_components
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp_sonda)
