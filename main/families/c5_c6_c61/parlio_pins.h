/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 pitscope-c5 contributors
 *
 * Default PARLIO data pads of the ESP32-C5 (see parlio_cap.h); PPINS changes them at run time. */
#pragma once
#include "sdkconfig.h"

#if CONFIG_ESP_SDR_BOARD_WTDKP4C5_S1
/* GPIO 0 (wake), 7 8 9 10 13 14 (SDIO) go to the ESP32-P4 inside the module.  On header J2: 2 4 13 15 17 19 18 16,
 * leave those pins unconnected. */
#define PARLIO_PINS_DEFAULT {1, 2, 3, 4, 5, 6, 23, 24}
#else
#define PARLIO_PINS_DEFAULT {0, 1, 3, 4, 5, 7, 10, 23}
#endif
