if(CONFIG_P4_APP_BRIDGE)
    set(app "bridge_main.c" "bridge.c" "usb_port.c" "picture.c" "jpeg_enc.c" "h264_enc.c" "h264_rate.c" "video.c" "video_draw.c" "draw_pool.c" "raw_video.c")
    set(shared "../../main/families/c5_c6_c61")            # demod_dsp.h: the line logic of the C5
else()
    set(app "sdio_test.c" "link_check.c")
endif()
idf_component_register(SRCS "c5_link.c" ${app}
    LDFRAGMENTS "linker.lf"
    PRIV_INCLUDE_DIRS "." "../../main/common" ${shared}
    PRIV_REQUIRES esp_mm esp_driver_dma esp_driver_gpio esp_driver_uart esp_driver_sdmmc sdmmc esp_timer esp_psram esp_rom esp_hal_usb esp_driver_jpeg esp_driver_usb_serial_jtag)
