if(IDF_TARGET STREQUAL "esp32c3")
    set(profile "c3-usb-test-2026-11-16")
else()
    set(profile "esp32-monitor-2026-11-13")
endif()
get_filename_component(PRIVATE_CONFIG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../local/${profile}" ABSOLUTE)
set(OPENDDPM_PRIVATE_CONFIG_DIR "${PRIVATE_CONFIG_DIR}" CACHE PATH "Directory containing private controller_private.h")
include("${CMAKE_CURRENT_LIST_DIR}/../../shared/sources.cmake")
idf_component_register(SRCS "main.cpp" "homekit.cpp" "web.cpp" "wake.cpp" "indicator.cpp" ${OPENDDPM_MONITOR_SOURCES}
    INCLUDE_DIRS "." "../../shared" "../../protocol" "${OPENDDPM_PRIVATE_CONFIG_DIR}"
    REQUIRES homespan arduino bt nvs_flash esp_wifi esp_event esp_http_server json mdns esp_timer
    PRIV_REQUIRES mbedtls esp_driver_gptimer esp_driver_gpio hal esp_hw_support esp_rom soc)
if(OPENDDPM_C3_SCL_MIRROR)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE OPENDDPM_DIAG_SCL_MIRROR_GPIO=6)
endif()
if(OPENDDPM_C3_FRESH_STOP_ACCESS)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE OPENDDPM_DIAG_FRESH_STOP_ACCESS=1)
endif()
if(OPENDDPM_C3_VCP_STAGES)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE OPENDDPM_DIAG_VCP_STAGES=1)
endif()

# The same admission policy protects all monitor I/O, independent of Silent HDMI.
target_compile_definitions(${COMPONENT_LIB} PRIVATE OPENDDPM_SHARED_DDC_GUARD=1)
