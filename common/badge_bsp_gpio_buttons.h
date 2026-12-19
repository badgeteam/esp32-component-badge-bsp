// Board support package API: Generic debounced GPIO buttons
// SPDX-License-Identifier: MIT

// Internal BSP helper for buttons connected directly to GPIO pins of the SoC.
//
// A target describes its buttons in a table (pin, active level, pull resistor
// and the input events to send) and creates an instance from its
// bsp_input_initialize() function. A GPIO interrupt (any edge) only wakes a
// small task; that task debounces the buttons by sampling them until they are
// stable and then sends the events using bsp_input_inject_event(), so the
// events pass the input hooks and end up in the input queue of the target just
// like the events of other input devices. No events are sent from interrupt
// context and no CPU time is used while the buttons are idle.
//
// The debounced state of the buttons can be read using the
// bsp_gpio_buttons_read_* functions, for implementing bsp_input_read_*().

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bsp/input.h"
#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Debounce time used when the configuration specifies 0
#define BSP_GPIO_BUTTONS_DEFAULT_DEBOUNCE_MS 20

// Stack size of the debounce task, input hook callbacks run on this task
#define BSP_GPIO_BUTTONS_TASK_STACK_SIZE 4096

// Priority of the debounce task
#define BSP_GPIO_BUTTONS_TASK_PRIORITY 5

typedef enum _bsp_gpio_button_pull {
    BSP_GPIO_BUTTON_PULL_NONE = 0,  // No internal pull resistor (external pull resistor on the board)
    BSP_GPIO_BUTTON_PULL_UP,        // Enable the internal pull-up resistor
    BSP_GPIO_BUTTON_PULL_DOWN,      // Enable the internal pull-down resistor
} bsp_gpio_button_pull_t;

typedef struct _bsp_gpio_button {
    gpio_num_t             pin;         // GPIO the button is connected to
    bool                   active_low;  // true if the GPIO reads low while the button is pressed
    bsp_gpio_button_pull_t pull;        // Internal pull resistor to enable

    // Events to send on press and release, in this order: scancode, navigation, action.
    // Set a field to its NONE value to not send that event.
    bsp_input_scancode_t       scancode;        // Scancode (release events get BSP_INPUT_SCANCODE_RELEASE_MODIFIER)
    bsp_input_navigation_key_t navigation_key;  // Navigation key
    uint32_t                   modifiers;       // Modifiers sent with the navigation key event
    bsp_input_action_type_t    action;          // Action
} bsp_gpio_button_t;

typedef struct _bsp_gpio_buttons_config {
    bsp_gpio_button_t const* buttons;      // Button table, copied by bsp_gpio_buttons_create()
    size_t                   num_buttons;  // Number of entries in the button table
    uint32_t                 debounce_ms;  // Time a button must be stable before a change is reported (0: default)
} bsp_gpio_buttons_config_t;

typedef struct _bsp_gpio_buttons* bsp_gpio_buttons_handle_t;

/// @brief Configure the GPIOs of a set of buttons and start debouncing them
/// The initial state of the buttons is read without sending events. The input
/// event queue of the target must exist before the first button changes state.
/// Requires the GPIO ISR service, which bsp_device_initialize() installs.
/// @param config Button configuration
/// @param out_handle Handle of the new instance
/// @return ESP-IDF error code
esp_err_t bsp_gpio_buttons_create(bsp_gpio_buttons_config_t const* config, bsp_gpio_buttons_handle_t* out_handle);

/// @brief Read the debounced state of the buttons sending a navigation key
/// @return ESP_OK if a button sends this key, ESP_ERR_NOT_FOUND if none does,
///         ESP_ERR_INVALID_STATE if handle is NULL (instance not created)
esp_err_t bsp_gpio_buttons_read_navigation_key(bsp_gpio_buttons_handle_t handle, bsp_input_navigation_key_t key,
                                               bool* out_state);

/// @brief Read the debounced state of the buttons sending a scancode
/// @return ESP_OK if a button sends this scancode, ESP_ERR_NOT_FOUND if none does,
///         ESP_ERR_INVALID_STATE if handle is NULL (instance not created)
esp_err_t bsp_gpio_buttons_read_scancode(bsp_gpio_buttons_handle_t handle, bsp_input_scancode_t scancode,
                                         bool* out_state);

/// @brief Read the debounced state of the buttons sending an action
/// @return ESP_OK if a button sends this action, ESP_ERR_NOT_FOUND if none does,
///         ESP_ERR_INVALID_STATE if handle is NULL (instance not created)
esp_err_t bsp_gpio_buttons_read_action(bsp_gpio_buttons_handle_t handle, bsp_input_action_type_t action,
                                       bool* out_state);

#ifdef __cplusplus
}
#endif
