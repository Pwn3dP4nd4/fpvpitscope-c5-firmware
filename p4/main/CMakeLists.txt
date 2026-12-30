idf_component_register(SRCS "sdio_test.c" "c5_link.c" "link_check.c"
    PRIV_INCLUDE_DIRS "." "../../main/common"
    PRIV_REQUIRES esp_driver_gpio esp_driver_uart esp_driver_sdmmc sdmmc esp_timer esp_rom esp_hal_usb)
