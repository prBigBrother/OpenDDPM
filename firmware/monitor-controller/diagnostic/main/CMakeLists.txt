idf_component_register(SRCS "passive_ddc.c" INCLUDE_DIRS "."
    REQUIRES esp_driver_gpio esp_driver_pcnt esp_timer esp_psram esp_system spi_flash)
