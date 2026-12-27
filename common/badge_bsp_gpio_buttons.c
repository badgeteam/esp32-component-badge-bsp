// Board support package API: Generic debounced GPIO buttons
// SPDX-License-Identifier: MIT

#include "badge_bsp_gpio_buttons.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "bsp/input.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static char const TAG[] = "BSP: GPIO buttons";

typedef struct {
    bsp_gpio_button_t config;
    volatile bool     state;       // Debounced state (true: pressed), written by the debounce task only
    bool              candidate;   // Last sampled state
    TickType_t        changed_at;  // Tick count at which the sampled state last changed
    bool              isr_added;   // Interrupt handler has been registered for this button
} bsp_gpio_button_state_t;

struct _bsp_gpio_buttons {
    TaskHandle_t             task;
    TickType_t               debounce_ticks;
    TickType_t               poll_ticks;
    size_t                   num_buttons;
    bsp_gpio_button_state_t* buttons;
};

static bool read_button(bsp_gpio_button_t const* button) {
    bool level = gpio_get_level(button->pin);
    return button->active_low ? !level : level;
}

static void send_events(bsp_gpio_button_t const* button, bool state) {
    bsp_input_event_t event;

    if (button->scancode != BSP_INPUT_SCANCODE_NONE) {
        memset(&event, 0, sizeof(event));
        event.type                   = INPUT_EVENT_TYPE_SCANCODE;
        event.args_scancode.scancode = button->scancode | (state ? 0 : BSP_INPUT_SCANCODE_RELEASE_MODIFIER);
        bsp_input_inject_event(&event);
    }

    if (button->navigation_key != BSP_INPUT_NAVIGATION_KEY_NONE) {
        memset(&event, 0, sizeof(event));
        event.type                      = INPUT_EVENT_TYPE_NAVIGATION;
        event.args_navigation.key       = button->navigation_key;
        event.args_navigation.modifiers = button->modifiers;
        event.args_navigation.state     = state;
        bsp_input_inject_event(&event);
    }

    if (button->action != BSP_INPUT_ACTION_TYPE_NONE) {
        memset(&event, 0, sizeof(event));
        event.type              = INPUT_EVENT_TYPE_ACTION;
        event.args_action.type  = button->action;
        event.args_action.state = state;
        bsp_input_inject_event(&event);
    }
}

// Only wakes the debounce task, events are sent from the task
IRAM_ATTR static void gpio_buttons_isr(void* arg) {
    bsp_gpio_buttons_handle_t handle                = (bsp_gpio_buttons_handle_t)arg;
    BaseType_t                higher_priority_woken = pdFALSE;
    vTaskNotifyGiveFromISR(handle->task, &higher_priority_woken);
    portYIELD_FROM_ISR(higher_priority_woken);
}

static void gpio_buttons_task(void* arg) {
    bsp_gpio_buttons_handle_t handle = (bsp_gpio_buttons_handle_t)arg;

    while (true) {
        // Sleep until one of the buttons changes level
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        // Sample the buttons until all of them are stable. A change is reported
        // once the new level has been stable for the debounce time; glitches
        // shorter than that are ignored.
        bool settling;
        do {
            settling       = false;
            TickType_t now = xTaskGetTickCount();
            for (size_t i = 0; i < handle->num_buttons; i++) {
                bsp_gpio_button_state_t* button = &handle->buttons[i];
                bool                     sample = read_button(&button->config);
                if (sample != button->candidate) {
                    button->candidate  = sample;
                    button->changed_at = now;
                }
                if (button->candidate != button->state) {
                    if ((TickType_t)(now - button->changed_at) >= handle->debounce_ticks) {
                        button->state = button->candidate;
                        send_events(&button->config, button->state);
                    } else {
                        settling = true;
                    }
                }
            }
            if (settling) {
                vTaskDelay(handle->poll_ticks);
            }
        } while (settling);
    }
}

static void gpio_buttons_free(bsp_gpio_buttons_handle_t handle) {
    if (handle == NULL) {
        return;
    }
    if (handle->buttons != NULL) {
        for (size_t i = 0; i < handle->num_buttons; i++) {
            if (handle->buttons[i].isr_added) {
                gpio_set_intr_type(handle->buttons[i].config.pin, GPIO_INTR_DISABLE);
                gpio_isr_handler_remove(handle->buttons[i].config.pin);
            }
        }
    }
    if (handle->task != NULL) {
        vTaskDelete(handle->task);
    }
    free(handle->buttons);
    free(handle);
}

esp_err_t bsp_gpio_buttons_create(bsp_gpio_buttons_config_t const* config, bsp_gpio_buttons_handle_t* out_handle) {
    ESP_RETURN_ON_FALSE(config != NULL && out_handle != NULL, ESP_ERR_INVALID_ARG, TAG, "Invalid argument");
    ESP_RETURN_ON_FALSE(config->buttons != NULL && config->num_buttons > 0, ESP_ERR_INVALID_ARG, TAG,
                        "No buttons configured");

    esp_err_t ret = ESP_OK;

    bsp_gpio_buttons_handle_t handle = calloc(1, sizeof(struct _bsp_gpio_buttons));
    ESP_RETURN_ON_FALSE(handle != NULL, ESP_ERR_NO_MEM, TAG, "Failed to allocate memory");

    handle->buttons = calloc(config->num_buttons, sizeof(bsp_gpio_button_state_t));
    ESP_GOTO_ON_FALSE(handle->buttons != NULL, ESP_ERR_NO_MEM, error, TAG, "Failed to allocate memory");
    handle->num_buttons = config->num_buttons;

    uint32_t debounce_ms   = config->debounce_ms ? config->debounce_ms : BSP_GPIO_BUTTONS_DEFAULT_DEBOUNCE_MS;
    handle->debounce_ticks = pdMS_TO_TICKS(debounce_ms);
    if (handle->debounce_ticks < 1) {
        handle->debounce_ticks = 1;
    }
    handle->poll_ticks = handle->debounce_ticks / 4;
    if (handle->poll_ticks < 1) {
        handle->poll_ticks = 1;
    }

    // Configure the GPIOs, with interrupts disabled for now
    for (size_t i = 0; i < config->num_buttons; i++) {
        bsp_gpio_button_t const* button = &config->buttons[i];
        handle->buttons[i].config       = *button;

        gpio_config_t pin_cfg = {
            .pin_bit_mask = BIT64(button->pin),
            .mode         = GPIO_MODE_INPUT,
            .pull_up_en   = (button->pull == BSP_GPIO_BUTTON_PULL_UP) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
            .pull_down_en = (button->pull == BSP_GPIO_BUTTON_PULL_DOWN) ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
            .intr_type    = GPIO_INTR_DISABLE,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&pin_cfg), error, TAG, "Failed to configure GPIO %d", button->pin);
    }

    // Give the pull resistors some time to settle, then read the initial state without sending events
    esp_rom_delay_us(100);
    TickType_t now = xTaskGetTickCount();
    for (size_t i = 0; i < handle->num_buttons; i++) {
        bool state                    = read_button(&handle->buttons[i].config);
        handle->buttons[i].state      = state;
        handle->buttons[i].candidate  = state;
        handle->buttons[i].changed_at = now;
    }

    ESP_GOTO_ON_FALSE(xTaskCreate(gpio_buttons_task, "BSP GPIO buttons", BSP_GPIO_BUTTONS_TASK_STACK_SIZE, handle,
                                  BSP_GPIO_BUTTONS_TASK_PRIORITY, &handle->task) == pdPASS,
                      ESP_ERR_NO_MEM, error, TAG, "Failed to create task");

    // Uses the GPIO ISR service installed by bsp_device_initialize()
    for (size_t i = 0; i < handle->num_buttons; i++) {
        gpio_num_t pin = handle->buttons[i].config.pin;
        ESP_GOTO_ON_ERROR(gpio_isr_handler_add(pin, gpio_buttons_isr, handle), error, TAG,
                          "Failed to add interrupt handler for GPIO %d", pin);
        handle->buttons[i].isr_added = true;
        ESP_GOTO_ON_ERROR(gpio_set_intr_type(pin, GPIO_INTR_ANYEDGE), error, TAG,
                          "Failed to set interrupt type for GPIO %d", pin);
        ESP_GOTO_ON_ERROR(gpio_intr_enable(pin), error, TAG, "Failed to enable interrupt for GPIO %d", pin);
    }

    // Check once for changes between reading the initial state and enabling the interrupts
    xTaskNotifyGive(handle->task);

    *out_handle = handle;
    return ESP_OK;

error:
    gpio_buttons_free(handle);
    return ret;
}

esp_err_t bsp_gpio_buttons_read_navigation_key(bsp_gpio_buttons_handle_t handle, bsp_input_navigation_key_t key,
                                               bool* out_state) {
    if (out_state == NULL || key == BSP_INPUT_NAVIGATION_KEY_NONE) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    bool found = false;
    bool state = false;
    for (size_t i = 0; i < handle->num_buttons; i++) {
        if (handle->buttons[i].config.navigation_key == key) {
            found  = true;
            state |= handle->buttons[i].state;
        }
    }
    if (!found) {
        return ESP_ERR_NOT_FOUND;
    }
    *out_state = state;
    return ESP_OK;
}

esp_err_t bsp_gpio_buttons_read_scancode(bsp_gpio_buttons_handle_t handle, bsp_input_scancode_t scancode,
                                         bool* out_state) {
    if (out_state == NULL || scancode == BSP_INPUT_SCANCODE_NONE) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    bool found = false;
    bool state = false;
    for (size_t i = 0; i < handle->num_buttons; i++) {
        if (handle->buttons[i].config.scancode == scancode) {
            found  = true;
            state |= handle->buttons[i].state;
        }
    }
    if (!found) {
        return ESP_ERR_NOT_FOUND;
    }
    *out_state = state;
    return ESP_OK;
}

esp_err_t bsp_gpio_buttons_read_action(bsp_gpio_buttons_handle_t handle, bsp_input_action_type_t action,
                                       bool* out_state) {
    if (out_state == NULL || action == BSP_INPUT_ACTION_TYPE_NONE) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    bool found = false;
    bool state = false;
    for (size_t i = 0; i < handle->num_buttons; i++) {
        if (handle->buttons[i].config.action == action) {
            found  = true;
            state |= handle->buttons[i].state;
        }
    }
    if (!found) {
        return ESP_ERR_NOT_FOUND;
    }
    *out_state = state;
    return ESP_OK;
}
