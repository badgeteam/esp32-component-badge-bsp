// Board support package: CDC badge internal power functions
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

#pragma once

#include "esp_err.h"

/// @brief Initialize the BQ25895 charger and write its configuration (charge current and
/// voltage, minimum system voltage, watchdog disabled, input source detection disabled).
/// Must run before anything else that can take time, see badge_bsp_power.c.
esp_err_t cdc_badge_charger_initialize(void);
