// Board support package API: CDC badge implementation
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

// Input devices of the CDC badge:
// - a 12-key keypad (0-9, YES, NO) on a TCA9535 IO expander, one key per expander pin
// - the FLASH / POWER OFF button on GPIO0

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "badge_bsp_gpio_buttons.h"
#include "bsp/i2c.h"
#include "bsp/input.h"
#include "cdc_badge_hardware.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "tca9535.h"

static char const* TAG = "BSP INPUT";

// The keys have a hardware RC debounce on release only, wait this long after a change
// before sampling the keys again
#define KEYPAD_DEBOUNCE_MS 10

// Priority of the TCA9535 interrupt task, input hook callbacks run on this task
#define KEYPAD_TASK_PRIORITY 5

static QueueHandle_t             event_queue = NULL;
static bsp_gpio_buttons_handle_t buttons     = NULL;

// FLASH / POWER OFF button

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

// Keypad

typedef struct {
    uint8_t                    pin;             // TCA9535 pin
    bsp_input_scancode_t       scancode;        // Scancode, sent on press and release
    bsp_input_navigation_key_t navigation_key;  // Navigation key, sent on press and release
    char                       ascii;           // Character, sent on press ('\0' for none)
} keypad_key_t;

// Phone style keypad: 2, 4, 6 and 8 double as arrow keys, YES is return, NO is escape. The
// other digits double as function keys in keypad reading order (1, 3, 5, 7, 9, 0 are F1 to
// F6), as menus written for a keyboard use those.
static keypad_key_t const keypad_keys[] = {
    {BSP_TCA9535_BIT_KEY_0, BSP_INPUT_SCANCODE_0, BSP_INPUT_NAVIGATION_KEY_F6, '0'},
    {BSP_TCA9535_BIT_KEY_1, BSP_INPUT_SCANCODE_1, BSP_INPUT_NAVIGATION_KEY_F1, '1'},
    {BSP_TCA9535_BIT_KEY_2, BSP_INPUT_SCANCODE_2, BSP_INPUT_NAVIGATION_KEY_UP, '2'},
    {BSP_TCA9535_BIT_KEY_3, BSP_INPUT_SCANCODE_3, BSP_INPUT_NAVIGATION_KEY_F2, '3'},
    {BSP_TCA9535_BIT_KEY_4, BSP_INPUT_SCANCODE_4, BSP_INPUT_NAVIGATION_KEY_LEFT, '4'},
    {BSP_TCA9535_BIT_KEY_5, BSP_INPUT_SCANCODE_5, BSP_INPUT_NAVIGATION_KEY_F3, '5'},
    {BSP_TCA9535_BIT_KEY_6, BSP_INPUT_SCANCODE_6, BSP_INPUT_NAVIGATION_KEY_RIGHT, '6'},
    {BSP_TCA9535_BIT_KEY_7, BSP_INPUT_SCANCODE_7, BSP_INPUT_NAVIGATION_KEY_F4, '7'},
    {BSP_TCA9535_BIT_KEY_8, BSP_INPUT_SCANCODE_8, BSP_INPUT_NAVIGATION_KEY_DOWN, '8'},
    {BSP_TCA9535_BIT_KEY_9, BSP_INPUT_SCANCODE_9, BSP_INPUT_NAVIGATION_KEY_F5, '9'},
    {BSP_TCA9535_BIT_KEY_YES, BSP_INPUT_SCANCODE_ENTER, BSP_INPUT_NAVIGATION_KEY_RETURN, '\0'},
    {BSP_TCA9535_BIT_KEY_NO, BSP_INPUT_SCANCODE_ESC, BSP_INPUT_NAVIGATION_KEY_ESC, '\0'},
};

#define KEYPAD_NUM_KEYS (sizeof(keypad_keys) / sizeof(keypad_keys[0]))

// TCA9535 pins with a key, all active low
#define KEYPAD_KEY_MASK                                                                  \
    (TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_0) | TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_1) | \
     TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_2) | TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_3) | \
     TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_4) | TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_5) | \
     TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_6) | TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_7) | \
     TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_8) | TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_9) | \
     TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_YES) | TCA9535_PIN_MASK(BSP_TCA9535_BIT_KEY_NO))

static tca9535_handle_t  keypad_expander    = {0};
static bool              keypad_initialized = false;
static volatile uint16_t keypad_pressed     = 0;  // Debounced state: bit set while the key on that pin is pressed

static void keypad_send_events(keypad_key_t const* key, bool pressed) {
    bsp_input_event_t event;

    memset(&event, 0, sizeof(event));
    event.type                   = INPUT_EVENT_TYPE_SCANCODE;
    event.args_scancode.scancode = key->scancode | (pressed ? 0 : BSP_INPUT_SCANCODE_RELEASE_MODIFIER);
    bsp_input_inject_event(&event);

    if (key->navigation_key != BSP_INPUT_NAVIGATION_KEY_NONE) {
        memset(&event, 0, sizeof(event));
        event.type                      = INPUT_EVENT_TYPE_NAVIGATION;
        event.args_navigation.key       = key->navigation_key;
        event.args_navigation.modifiers = 0;
        event.args_navigation.state     = pressed;
        bsp_input_inject_event(&event);
    }

    if (pressed && key->ascii != '\0') {
        memset(&event, 0, sizeof(event));
        event.type                    = INPUT_EVENT_TYPE_KEYBOARD;
        event.args_keyboard.ascii     = key->ascii;
        event.args_keyboard.utf8[0]   = key->ascii;
        event.args_keyboard.modifiers = 0;
        bsp_input_inject_event(&event);
    }
}

// Runs on the task of the TCA9535 driver after the inputs changed
static void keypad_interrupt_callback(tca9535_handle_t* handle, uint16_t inputs, uint16_t changed, void* user_data) {
    (void)user_data;

    if ((changed & KEYPAD_KEY_MASK) == 0) {
        return;  // Only the spare expander pins on the RPi header changed
    }

    // Let the contacts settle, then sample again. Bounces during this delay trigger another
    // interrupt, the next callback then finds no difference with the reported state.
    vTaskDelay(pdMS_TO_TICKS(KEYPAD_DEBOUNCE_MS));
    uint16_t stable_inputs = inputs;
    if (tca9535_get_inputs(handle, &stable_inputs) != ESP_OK) {
        ESP_LOGW(TAG, "Failed to sample keypad, using the state read at the interrupt");
        stable_inputs = inputs;
    }

    uint16_t pressed    = (uint16_t)(~stable_inputs) & KEYPAD_KEY_MASK;
    uint16_t difference = pressed ^ keypad_pressed;
    keypad_pressed      = pressed;

    for (size_t i = 0; i < KEYPAD_NUM_KEYS; i++) {
        uint16_t mask = TCA9535_PIN_MASK(keypad_keys[i].pin);
        if (difference & mask) {
            keypad_send_events(&keypad_keys[i], (pressed & mask) != 0);
        }
    }
}

static esp_err_t keypad_initialize(void) {
    i2c_master_bus_handle_t i2c_bus = NULL;
    ESP_RETURN_ON_ERROR(bsp_i2c_primary_bus_get_handle(&i2c_bus), TAG, "Failed to get I2C bus handle");

    tca9535_config_t config = {
        .i2c_address     = BSP_TCA9535_I2C_ADDRESS,
        .scl_speed_hz    = BSP_I2C_SPEED,
        .timeout_ms      = 0,
        .interrupt_pin   = BSP_TCA9535_INT_PIN,
        .task_priority   = KEYPAD_TASK_PRIORITY,
        .task_stack_size = 4096,
    };
    ESP_RETURN_ON_ERROR(tca9535_initialize(&keypad_expander, i2c_bus, &config), TAG,
                        "Failed to initialize TCA9535 keypad IO expander");

    // All pins are inputs: the 12 keys and the 4 spare pins on the RPi header (P14 to P17)
    ESP_RETURN_ON_ERROR(tca9535_set_directions(&keypad_expander, 0xFFFF), TAG, "Failed to configure directions");
    ESP_RETURN_ON_ERROR(tca9535_set_polarity_inversion(&keypad_expander, 0x0000), TAG,
                        "Failed to configure polarity inversion");

    // Keys held during startup do not send events until they change
    uint16_t inputs = 0xFFFF;
    ESP_RETURN_ON_ERROR(tca9535_get_inputs(&keypad_expander, &inputs), TAG, "Failed to read keypad");
    keypad_pressed = (uint16_t)(~inputs) & KEYPAD_KEY_MASK;

    ESP_RETURN_ON_ERROR(tca9535_set_interrupt_callback(&keypad_expander, keypad_interrupt_callback, NULL), TAG,
                        "Failed to set keypad callback");

    keypad_initialized = true;
    return ESP_OK;
}

static bool keypad_find_key(bool (*match)(keypad_key_t const*, uint32_t), uint32_t value, bool* out_state) {
    bool found = false;
    bool state = false;
    for (size_t i = 0; i < KEYPAD_NUM_KEYS; i++) {
        if (match(&keypad_keys[i], value)) {
            found  = true;
            state |= (keypad_pressed & TCA9535_PIN_MASK(keypad_keys[i].pin)) != 0;
        }
    }
    if (found) {
        *out_state = state;
    }
    return found;
}

static bool keypad_match_navigation_key(keypad_key_t const* key, uint32_t value) {
    return key->navigation_key == (bsp_input_navigation_key_t)value;
}

static bool keypad_match_scancode(keypad_key_t const* key, uint32_t value) {
    return key->scancode == (bsp_input_scancode_t)value;
}

// BSP input API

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

    if (!keypad_initialized) {
        ESP_RETURN_ON_ERROR(keypad_initialize(), TAG, "Failed to initialize keypad");
    }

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
    if (keypad_initialized && keypad_find_key(keypad_match_navigation_key, key, out_state)) {
        return ESP_OK;
    }
    if (bsp_gpio_buttons_read_navigation_key(buttons, key, out_state) == ESP_OK) {
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_input_read_scancode(bsp_input_scancode_t key, bool* out_state) {
    if (out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (keypad_initialized && keypad_find_key(keypad_match_scancode, key, out_state)) {
        return ESP_OK;
    }
    if (bsp_gpio_buttons_read_scancode(buttons, key, out_state) == ESP_OK) {
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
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
