# ESP32-P4 side of the WTDKP4C5-S1: SDIO speed test (docs/sdio-speed-test.md).
# A project of its own: the root one builds the SDR receivers.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(p4_sdio_test)
