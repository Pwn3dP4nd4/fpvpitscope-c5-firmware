# ESP32-P4 side of the WTDKP4C5-S1: the USB bridge to the C5 (docs/p4-bridge.md) or, by configuration, the SDIO speed
# test (docs/sdio-speed-test.md).  A project of its own: the root one builds the SDR receivers.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
# TinyUSB overwrites unsent data while DTR is low, and hosts that keep DTR low so as not to reset a board are ours
idf_build_set_property(COMPILE_DEFINITIONS "CFG_TUD_CDC_TX_OVERWRITABLE_IF_NOT_CONNECTED=0" APPEND)
project(p4_sdio_test)
