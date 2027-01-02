// Board support package API: Generic touch screen handling
// SPDX-License-Identifier: MIT

// Internal BSP helper for touch screens.
//
// A target creates the driver of its touch controller and registers a function that reads the touched points from
// its bsp_input_initialize() function. A task polls the controller, rotates the points to the orientation of the
// display contents, detects gestures of the primary touch point and sends touch and gesture events using
// bsp_input_inject_event(), so the events pass the input hooks like the events of other input devices.
//
// This helper implements the public touch functions of bsp/input.h for all targets; they return
// ESP_ERR_NOT_SUPPORTED when no touch screen has been registered. The task is the only reader of the controller:
// bsp_input_get_touch_coordinates() returns the points read by the task.

#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Maximum number of points handled
#define BSP_TOUCH_MAX_POINTS 10

// Stack size of the touch task, input hook callbacks run on this task
#define BSP_TOUCH_TASK_STACK_SIZE 4096

// Priority of the touch task
#define BSP_TOUCH_TASK_PRIORITY 5

typedef struct _bsp_touch_point {
    uint8_t  id;  // Identifies the point while it is touched, e.g. the track ID of the controller
    uint16_t x;
    uint16_t y;
    uint16_t strength;
} bsp_touch_point_t;

/// @brief Read the points currently touched, in the native coordinates of the display panel
/// @return ESP-IDF error code; a failed read counts as a read without points
typedef esp_err_t (*bsp_touch_read_cb_t)(void* ctx, bsp_touch_point_t* points, uint8_t* out_count, uint8_t max_count);

typedef struct _bsp_touch_config {
    bsp_touch_read_cb_t read;           // Reads the controller, claiming the I2C bus if needed
    void*               read_ctx;       // Passed to read
    uint16_t            native_width;   // Native horizontal resolution of the display panel
    uint16_t            native_height;  // Native vertical resolution of the display panel
    uint8_t             max_points;     // Maximum number of points the controller reports (up to BSP_TOUCH_MAX_POINTS)
} bsp_touch_config_t;

/// @brief Register the touch screen of the device and start polling it
/// @return ESP-IDF error code, ESP_ERR_INVALID_STATE if a touch screen has been registered already
esp_err_t bsp_touch_create(bsp_touch_config_t const* config);

#ifdef __cplusplus
}
#endif
