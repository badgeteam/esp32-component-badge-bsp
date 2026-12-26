// Board support package API: CDC badge implementation
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

#include <stdbool.h>
#include <stdint.h>
#include "bsp/sao.h"
#include "cdc_badge_hardware.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_err.h"

static char const* TAG = "BSP SAO";

// The SAO port shares its I2C bus with the Raspberry Pi header (pins 3 and 5)
static i2c_master_bus_handle_t sao_i2c_bus_handle = NULL;

static i2c_master_bus_config_t const sao_i2c_bus_config = {
    .clk_source                   = I2C_CLK_SRC_DEFAULT,
    .i2c_port                     = BSP_EXT_I2C_BUS,
    .scl_io_num                   = BSP_EXT_I2C_SCL_PIN,
    .sda_io_num                   = BSP_EXT_I2C_SDA_PIN,
    .glitch_ignore_cnt            = 7,
    .flags.enable_internal_pullup = false,  // 10k external pull-ups
};

esp_err_t bsp_sao_initialize(void) {
    if (sao_i2c_bus_handle != NULL) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&sao_i2c_bus_config, &sao_i2c_bus_handle), TAG,
                        "Failed to initialize SAO I2C bus");
    return ESP_OK;
}

esp_err_t bsp_sao_i2c_bus_get_handle(i2c_master_bus_handle_t* out_handle) {
    ESP_RETURN_ON_FALSE(out_handle, ESP_ERR_INVALID_ARG, TAG, "Handle output argument is NULL");
    ESP_RETURN_ON_FALSE(sao_i2c_bus_handle, ESP_ERR_INVALID_STATE, TAG, "SAO I2C bus not initialized");
    *out_handle = sao_i2c_bus_handle;
    return ESP_OK;
}

gpio_num_t bsp_sao_get_gpio(sao_pin_num_t pin) {
    switch (pin) {
        case SAO_PIN_D0:
            return BSP_SAO_IO1_PIN;
        case SAO_PIN_D1:
            return BSP_SAO_IO2_PIN;
        default:
            return GPIO_NUM_NC;
    }
}
