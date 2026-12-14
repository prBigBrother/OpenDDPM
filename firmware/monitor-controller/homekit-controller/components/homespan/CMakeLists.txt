get_filename_component(HOMESPAN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../local/homekit-controller-vendor/HomeSpan-2.1.8/src" ABSOLUTE)
file(GLOB HOMESPAN_SOURCES "${HOMESPAN_DIR}/*.cpp" "${HOMESPAN_DIR}/src/extras/*.cpp")
idf_component_register(SRCS ${HOMESPAN_SOURCES} INCLUDE_DIRS "${HOMESPAN_DIR}" REQUIRES esp_wifi esp_event esp_netif lwip libsodium arduino mdns mbedtls nvs_flash esp_timer app_update)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-error)
