if(CONFIG_P4_APP_BRIDGE)
    set(app "bridge_main.c" "bridge.c" "usb_port.c" "picture.c" "jpeg_enc.c")
else()
    set(app "sdio_test.c" "link_check.c")
endif()
idf_component_register(SRCS "c5_link.c" ${app}
    PRIV_INCLUDE_DIRS "." "../../main/common"
    PRIV_REQUIRES esp_driver_gpio esp_driver_uart esp_driver_sdmmc sdmmc esp_timer esp_rom esp_hal_usb esp_driver_jpeg esp_driver_usb_serial_jtag)
