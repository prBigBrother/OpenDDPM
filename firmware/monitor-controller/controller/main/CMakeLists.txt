get_filename_component(PRIVATE_CONFIG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../local/esp32-monitor-2026-11-13" ABSOLUTE)
set(OPENDDPM_PRIVATE_CONFIG_DIR "${PRIVATE_CONFIG_DIR}" CACHE PATH "Directory containing private controller_private.h")
include("${CMAKE_CURRENT_LIST_DIR}/../../shared/sources.cmake")
idf_component_register(SRCS "main.cpp" "commissioning.cpp" "web.cpp" "matter_presets.cpp" "wake.cpp" ${OPENDDPM_MONITOR_SOURCES}
    INCLUDE_DIRS "." "../../shared" "../../protocol" "${OPENDDPM_PRIVATE_CONFIG_DIR}"
    REQUIRES bt esp_matter nvs_flash esp_wifi esp_event esp_http_server json mdns esp_timer
    PRIV_REQUIRES mbedtls esp_driver_gptimer esp_driver_gpio hal esp_hw_support esp_rom soc)
