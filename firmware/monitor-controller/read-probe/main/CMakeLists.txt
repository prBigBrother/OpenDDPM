idf_component_register(SRCS "read_probe.c" "../../shared/shared_bus.c" "../../protocol/ddc.c"
    INCLUDE_DIRS "." "../../shared" "../../protocol"
    REQUIRES esp_driver_gpio esp_driver_usb_serial_jtag esp_timer esp_psram esp_system
    PRIV_REQUIRES hal esp_hw_support esp_rom soc)
