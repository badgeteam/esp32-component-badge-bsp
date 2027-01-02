#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "bsp/display.h"
#include "bsp/input_types.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

// Touch events that are sent to the input queue
#define BSP_INPUT_TOUCH_EVENTS_GESTURES (1 << 0)  // INPUT_EVENT_TYPE_GESTURE (default)
#define BSP_INPUT_TOUCH_EVENTS_RAW      (1 << 1)  // INPUT_EVENT_TYPE_TOUCH

/// @brief Get the queue handle for the input event queue
/// @return ESP-IDF error code
esp_err_t bsp_input_get_queue(QueueHandle_t* out_queue);

/// @brief Get whether or not the device needs an on-screen keyboard
/// @return true if the device needs an on-screen keyboard and false if it does not
bool bsp_input_needs_on_screen_keyboard(void);

/// @brief Get keyboard backlight brightness
/// @return ESP-IDF error code
esp_err_t bsp_input_get_backlight_brightness(uint8_t* out_percentage);

/// @brief Set keyboard backlight brightness
/// @return ESP-IDF error code
esp_err_t bsp_input_set_backlight_brightness(uint8_t percentage);

/// @brief Read the current state of a navigation key
/// @return ESP-IDF error code
esp_err_t bsp_input_read_navigation_key(bsp_input_navigation_key_t key, bool* out_state);

/// @brief Read the current state of a key by scancode
/// @return ESP-IDF error code
esp_err_t bsp_input_read_scancode(bsp_input_scancode_t key, bool* out_state);

/// @brief Read the current state of an action
/// @return ESP-IDF error code
esp_err_t bsp_input_read_action(bsp_input_action_type_t action, bool* out_state);

/// @brief Read the current state of the touch panel
/// @details Coordinates are rotated like those of the touch events, see bsp_input_set_touch_rotation()
/// @return ESP-IDF error code, ESP_ERR_NOT_SUPPORTED if the device has no (working) touch panel
esp_err_t bsp_input_get_touch_coordinates(uint16_t* out_x, uint16_t* out_y, uint16_t* out_strength, uint8_t* out_count,
                                          uint8_t max_count);

/// @brief Get the coordinate range and number of points of the touch panel
/// @return ESP-IDF error code, ESP_ERR_NOT_SUPPORTED if the device has no (working) touch panel
esp_err_t bsp_input_get_touch_info(bsp_input_touch_info_t* out_info);

/// @brief Select the touch events sent to the input queue
/// @param mask BSP_INPUT_TOUCH_EVENTS_* flags, BSP_INPUT_TOUCH_EVENTS_GESTURES by default
/// @return ESP-IDF error code, ESP_ERR_NOT_SUPPORTED if the device has no (working) touch panel
esp_err_t bsp_input_set_touch_events(uint32_t mask);

/// @brief Get the touch events sent to the input queue
/// @return ESP-IDF error code, ESP_ERR_NOT_SUPPORTED if the device has no (working) touch panel
esp_err_t bsp_input_get_touch_events(uint32_t* out_mask);

/// @brief Set the thresholds of the gesture detection
/// @return ESP-IDF error code, ESP_ERR_NOT_SUPPORTED if the device has no (working) touch panel
esp_err_t bsp_input_set_gesture_config(const bsp_input_gesture_config_t* config);

/// @brief Get the thresholds of the gesture detection
/// @return ESP-IDF error code, ESP_ERR_NOT_SUPPORTED if the device has no (working) touch panel
esp_err_t bsp_input_get_gesture_config(bsp_input_gesture_config_t* out_config);

/// @brief Set the rotation applied to touch coordinates, before gestures are detected
/// @details Defaults to bsp_display_get_default_rotation(), the rotation of the display contents
/// @return ESP-IDF error code, ESP_ERR_NOT_SUPPORTED if the device has no (working) touch panel
esp_err_t bsp_input_set_touch_rotation(bsp_display_rotation_t rotation);

/// @brief Get the rotation applied to touch coordinates
/// @return ESP-IDF error code, ESP_ERR_NOT_SUPPORTED if the device has no (working) touch panel
esp_err_t bsp_input_get_touch_rotation(bsp_display_rotation_t* out_rotation);

// ============================================
// Input Hook System
// ============================================

/// @brief Input hook callback type
/// @param event The input event to process
/// @param user_data User data passed during registration
/// @return true if the event was consumed (should not be queued), false to pass through
typedef bool (*bsp_input_hook_cb_t)(bsp_input_event_t* event, void* user_data);

/// @brief Register an input hook callback
/// Hooks are called for every input event before it is queued.
/// If a hook returns true, the event is consumed and not queued.
/// @param callback The callback function
/// @param user_data User data to pass to the callback
/// @return hook ID (>= 0) on success, -1 on failure
int bsp_input_hook_register(bsp_input_hook_cb_t callback, void* user_data);

/// @brief Unregister an input hook
/// @param hook_id The hook ID returned by bsp_input_hook_register
void bsp_input_hook_unregister(int hook_id);

/// @brief Inject an input event into the queue
/// The event is offered to the registered input hooks first, like the events
/// of the device itself, and queued if no hook consumes it. Events injected from
/// within a hook callback skip the hooks and are queued directly.
/// Can be called from any task, but not from ISR context.
/// @param event The event to inject
/// @return ESP-IDF error code (ESP_OK if the event was queued or consumed by a hook)
esp_err_t bsp_input_inject_event(bsp_input_event_t* event);

#ifdef __cplusplus
}
#endif
