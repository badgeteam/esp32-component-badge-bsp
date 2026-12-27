// Board support package API: CDC badge implementation
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "bsp/device.h"
#include "cdc_badge_power.h"
#include "esp_err.h"
#include "esp_log.h"

static char const* TAG = "BSP device";

static char const device_name[]         = "CDC badge";
static char const device_manufacturer[] = "RIAT Institute";

esp_err_t bsp_device_initialize_custom(void) {
    // The charger first: until it is configured it charges the battery with 2048 mA
    esp_err_t res = cdc_badge_charger_initialize();
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "BQ25895 charger is not configured: charge current is NOT limited");
    }
    return res;
}

esp_err_t bsp_device_get_name(char* output, uint8_t buffer_length) {
    if (output == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(output, device_name, buffer_length);
    return ESP_OK;
}

esp_err_t bsp_device_get_manufacturer(char* output, uint8_t buffer_length) {
    if (output == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    strlcpy(output, device_manufacturer, buffer_length);
    return ESP_OK;
}
