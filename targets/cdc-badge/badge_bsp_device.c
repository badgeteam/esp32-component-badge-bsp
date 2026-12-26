// Board support package API: CDC badge implementation
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "bsp/device.h"
#include "esp_err.h"
#include "esp_log.h"

static char const* TAG = "BSP device";

static char const device_name[]         = "CDC badge";
static char const device_manufacturer[] = "RIAT Institute";

esp_err_t bsp_device_initialize_custom(void) {
    // TODO: configure the BQ25895 charger here, before anything else: limit the fast charge
    // current, set the minimum system voltage, disable the I2C watchdog and disable automatic
    // D+/D- detection. This needs a BQ25895 driver, which this target does not have yet.
    ESP_LOGW(TAG, "BQ25895 charger is not configured: charge current is NOT limited");
    return ESP_OK;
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
