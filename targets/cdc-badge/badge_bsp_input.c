// Board support package API: CDC badge implementation
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

// Only the FLASH / POWER OFF button (GPIO0) is supported for now. The 12-key keypad is
// connected to a TCA9535 IO expander, which needs a driver this target does not have yet.

#include <stdbool.h>
#include <stdint.h>
#include "badge_bsp_gpio_buttons.h"
#include "bsp/input.h"
#include "cdc_badge_hardware.h"
#include "esp_check.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

static char const* TAG = "BSP INPUT";

static QueueHandle_t             event_queue = NULL;
static bsp_gpio_buttons_handle_t buttons     = NULL;

// The FLASH button is active low with an external pull-up. It is labeled "power off" on
// the badge, so it reports the power button action. The pin must never be driven low:
// that lights the red LED D4 and looks like a button press.
static bsp_gpio_button_t const button_config[] = {
    {
        .pin        = BSP_GPIO_BTN_FLASH,
        .active_low = true,
        .pull       = BSP_GPIO_BUTTON_PULL_NONE,
        .action     = BSP_INPUT_ACTION_TYPE_POWER_BUTTON,
    },
};

esp_err_t bsp_input_initialize(void) {
    if (event_queue == NULL) {
        event_queue = xQueueCreate(32, sizeof(bsp_input_event_t));
        ESP_RETURN_ON_FALSE(event_queue, ESP_ERR_NO_MEM, TAG, "Failed to create input event queue");
    }

    if (buttons == NULL) {
        bsp_gpio_buttons_config_t buttons_config = {
            .buttons     = button_config,
            .num_buttons = sizeof(button_config) / sizeof(button_config[0]),
            .debounce_ms = BSP_GPIO_BUTTONS_DEFAULT_DEBOUNCE_MS,
        };
        ESP_RETURN_ON_ERROR(bsp_gpio_buttons_create(&buttons_config, &buttons), TAG, "Failed to initialize buttons");
    }

    // TODO: initialize the TCA9535 keypad once a driver is available

    return ESP_OK;
}

esp_err_t bsp_input_get_queue(QueueHandle_t* out_queue) {
    if (out_queue == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (event_queue == NULL) {
        return ESP_FAIL;
    }
    *out_queue = event_queue;
    return ESP_OK;
}

bool bsp_input_needs_on_screen_keyboard(void) {
    return true;
}

esp_err_t bsp_input_get_backlight_brightness(uint8_t* out_percentage) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_input_set_backlight_brightness(uint8_t percentage) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_input_read_navigation_key(bsp_input_navigation_key_t key, bool* out_state) {
    if (out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (bsp_gpio_buttons_read_navigation_key(buttons, key, out_state) != ESP_OK) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

esp_err_t bsp_input_read_scancode(bsp_input_scancode_t key, bool* out_state) {
    if (out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (bsp_gpio_buttons_read_scancode(buttons, key, out_state) != ESP_OK) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

esp_err_t bsp_input_read_action(bsp_input_action_type_t action, bool* out_state) {
    if (out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (bsp_gpio_buttons_read_action(buttons, action, out_state) != ESP_OK) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}
