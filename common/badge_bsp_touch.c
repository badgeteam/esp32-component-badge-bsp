// Board support package API: Generic touch screen handling
// SPDX-License-Identifier: MIT

#include "badge_bsp_touch.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "bsp/display.h"
#include "bsp/input.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

_Static_assert(sizeof(bsp_input_event_args_touch_t) <= sizeof(bsp_input_event_args_navigation_t),
               "The touch event must not grow the event union");
_Static_assert(sizeof(bsp_input_event_args_gesture_t) <= sizeof(bsp_input_event_args_navigation_t),
               "The gesture event must not grow the event union");

static char const TAG[] = "BSP: touch";

#define TOUCH_POLL_ACTIVE_MS       10
#define TOUCH_POLL_IDLE_MS         20
#define TOUCH_RELEASE_DEBOUNCE_MS  30  // Controllers report no points when polled before their next frame
#define TOUCH_MIN_FREE_QUEUE_SLOTS 8   // Moves and scroll steps wait while the queue is fuller than this

#define TOUCH_DEFAULT_TAP_SLOP_PX    20
#define TOUCH_DEFAULT_LONG_PRESS_MS  500
#define TOUCH_DEFAULT_SCROLL_STEP_PX 40

typedef enum {
    GESTURE_STATE_IDLE = 0,      // No points
    GESTURE_STATE_PRESSED,       // Primary point down, within the slop
    GESTURE_STATE_SCROLLING,     // Primary point down, has left the slop
    GESTURE_STATE_WAIT_RELEASE,  // Primary point lifted, waiting for the other points to be lifted
} gesture_state_t;

typedef struct {
    gesture_state_t state;
    uint8_t         id;
    uint16_t        start_x;
    uint16_t        start_y;
    uint16_t        x;  // Last position of the primary point
    uint16_t        y;
    TickType_t      pressed_at;
    TickType_t      seen_at;  // Time the primary point was last read
    bool            hold_sent;
    bool            vertical;  // Scroll axis
    int32_t         anchor;    // Position on the scroll axis where the next step is counted from
} gesture_t;

typedef struct {
    bsp_touch_config_t config;
    portMUX_TYPE       lock;

    // Protected by lock
    uint32_t                   events;
    bsp_input_gesture_config_t gesture_config;
    bsp_display_rotation_t     rotation;
    bsp_touch_point_t          cache[BSP_TOUCH_MAX_POINTS];
    uint8_t                    cache_count;

    // Used by the task only
    bsp_touch_point_t current[BSP_TOUCH_MAX_POINTS];  // Debounced points
    uint8_t           current_count;
    bsp_touch_point_t reported[BSP_TOUCH_MAX_POINTS];  // Points as last sent in raw events
    uint8_t           reported_count;
    TickType_t        last_seen;
    gesture_t         gesture;
} touch_t;

typedef struct {
    uint32_t                   events;
    bsp_input_gesture_config_t gesture_config;
    bsp_display_rotation_t     rotation;
} touch_settings_t;

static touch_t* touch = NULL;

static void rotate_point(bsp_touch_point_t* point, bsp_display_rotation_t rotation, uint16_t width, uint16_t height) {
    uint16_t x = point->x < width ? point->x : width - 1;
    uint16_t y = point->y < height ? point->y : height - 1;
    switch (rotation) {
        case BSP_DISPLAY_ROTATION_90:
            point->x = height - 1 - y;
            point->y = x;
            break;
        case BSP_DISPLAY_ROTATION_180:
            point->x = width - 1 - x;
            point->y = height - 1 - y;
            break;
        case BSP_DISPLAY_ROTATION_270:
            point->x = y;
            point->y = width - 1 - x;
            break;
        default:
            point->x = x;
            point->y = y;
            break;
    }
}

static bsp_touch_point_t const* find_point(bsp_touch_point_t const* points, uint8_t count, uint8_t id) {
    for (uint8_t i = 0; i < count; i++) {
        if (points[i].id == id) {
            return &points[i];
        }
    }
    return NULL;
}

static bool queue_has_room(void) {
    QueueHandle_t queue = NULL;
    if (bsp_input_get_queue(&queue) != ESP_OK || queue == NULL) {
        return false;
    }
    return uxQueueSpacesAvailable(queue) >= TOUCH_MIN_FREE_QUEUE_SLOTS;
}

// Raw events

static void send_touch_event(bsp_touch_point_t const* point, bsp_input_touch_state_t state) {
    bsp_input_event_t event;
    memset(&event, 0, sizeof(event));
    event.type                = INPUT_EVENT_TYPE_TOUCH;
    event.args_touch.id       = point->id;
    event.args_touch.state    = state;
    event.args_touch.x        = point->x;
    event.args_touch.y        = point->y;
    event.args_touch.strength = point->strength;
    bsp_input_inject_event(&event);
}

static void process_raw(touch_t* t, bool send) {
    bsp_touch_point_t reported[BSP_TOUCH_MAX_POINTS];
    uint8_t           reported_count = 0;

    for (uint8_t i = 0; i < t->reported_count; i++) {
        if (find_point(t->current, t->current_count, t->reported[i].id) == NULL && send) {
            send_touch_event(&t->reported[i], BSP_INPUT_TOUCH_STATE_UP);
        }
    }

    for (uint8_t i = 0; i < t->current_count; i++) {
        bsp_touch_point_t const* point    = &t->current[i];
        bsp_touch_point_t const* previous = find_point(t->reported, t->reported_count, point->id);
        if (previous == NULL) {
            if (send) {
                send_touch_event(point, BSP_INPUT_TOUCH_STATE_DOWN);
            }
            reported[reported_count++] = *point;
        } else if (previous->x != point->x || previous->y != point->y) {
            if (send && queue_has_room()) {
                send_touch_event(point, BSP_INPUT_TOUCH_STATE_MOVE);
                reported[reported_count++] = *point;
            } else {
                reported[reported_count++] = send ? *previous : *point;
            }
        } else {
            reported[reported_count++] = *point;
        }
    }

    memcpy(t->reported, reported, sizeof(reported));
    t->reported_count = reported_count;
}

// Gestures

static void send_gesture_event(touch_t* t, bool send, bsp_input_gesture_t gesture,
                               bsp_input_gesture_direction_t direction, uint16_t steps) {
    if (!send) {
        return;
    }
    gesture_t const*  g = &t->gesture;
    bsp_input_event_t event;
    memset(&event, 0, sizeof(event));
    event.type                   = INPUT_EVENT_TYPE_GESTURE;
    event.args_gesture.gesture   = gesture;
    event.args_gesture.direction = direction;
    event.args_gesture.steps     = steps;
    event.args_gesture.x         = g->x;
    event.args_gesture.y         = g->y;
    event.args_gesture.start_x   = g->start_x;
    event.args_gesture.start_y   = g->start_y;
    bsp_input_inject_event(&event);
}

// Steps that are not sent (queue too full) stay pending: the anchor only moves when a step is sent
static void send_scroll_steps(touch_t* t, bool send, uint16_t step_px, bool flush) {
    gesture_t* g        = &t->gesture;
    int32_t    position = g->vertical ? g->y : g->x;
    int32_t    steps    = (position - g->anchor) / (int32_t)step_px;
    if (steps == 0 || (!flush && !queue_has_room())) {
        return;
    }
    g->anchor += steps * (int32_t)step_px;

    bsp_input_gesture_direction_t direction;
    if (g->vertical) {
        direction = steps < 0 ? BSP_INPUT_GESTURE_DIRECTION_UP : BSP_INPUT_GESTURE_DIRECTION_DOWN;
    } else {
        direction = steps < 0 ? BSP_INPUT_GESTURE_DIRECTION_LEFT : BSP_INPUT_GESTURE_DIRECTION_RIGHT;
    }
    uint32_t count = (uint32_t)(steps < 0 ? -steps : steps);
    send_gesture_event(t, send, BSP_INPUT_GESTURE_SCROLL, direction, count > UINT16_MAX ? UINT16_MAX : count);
}

static void process_gesture(touch_t* t, bool send, bsp_input_gesture_config_t const* config) {
    gesture_t* g               = &t->gesture;
    TickType_t long_press_time = pdMS_TO_TICKS(config->long_press_ms);

    switch (g->state) {
        case GESTURE_STATE_IDLE:
            if (t->current_count == 0) {
                break;
            }
            g->state      = GESTURE_STATE_PRESSED;
            g->id         = t->current[0].id;
            g->start_x    = t->current[0].x;
            g->start_y    = t->current[0].y;
            g->x          = g->start_x;
            g->y          = g->start_y;
            g->pressed_at = t->last_seen;
            g->seen_at    = t->last_seen;
            g->hold_sent  = false;
            send_gesture_event(t, send, BSP_INPUT_GESTURE_PRESS, BSP_INPUT_GESTURE_DIRECTION_NONE, 0);
            break;

        case GESTURE_STATE_PRESSED:
        case GESTURE_STATE_SCROLLING: {
            bsp_touch_point_t const* primary = find_point(t->current, t->current_count, g->id);
            if (primary == NULL) {
                if (g->state == GESTURE_STATE_PRESSED) {
                    bool long_press = (TickType_t)(g->seen_at - g->pressed_at) >= long_press_time;
                    send_gesture_event(t, send, long_press ? BSP_INPUT_GESTURE_LONG_PRESS : BSP_INPUT_GESTURE_TAP,
                                       BSP_INPUT_GESTURE_DIRECTION_NONE, 0);
                } else {
                    send_scroll_steps(t, send, config->scroll_step_px, true);
                    send_gesture_event(t, send, BSP_INPUT_GESTURE_SCROLL_END, BSP_INPUT_GESTURE_DIRECTION_NONE, 0);
                }
                g->state = t->current_count > 0 ? GESTURE_STATE_WAIT_RELEASE : GESTURE_STATE_IDLE;
                break;
            }

            g->x       = primary->x;
            g->y       = primary->y;
            g->seen_at = t->last_seen;

            if (g->state == GESTURE_STATE_PRESSED) {
                int32_t dx   = (int32_t)g->x - g->start_x;
                int32_t dy   = (int32_t)g->y - g->start_y;
                int32_t slop = config->tap_slop_px;
                if (dx * dx + dy * dy > slop * slop) {
                    g->state    = GESTURE_STATE_SCROLLING;
                    g->vertical = (dy < 0 ? -dy : dy) >= (dx < 0 ? -dx : dx);
                    g->anchor   = g->vertical ? g->start_y : g->start_x;
                    send_scroll_steps(t, send, config->scroll_step_px, false);
                } else if (!g->hold_sent && (TickType_t)(g->seen_at - g->pressed_at) >= long_press_time) {
                    g->hold_sent = true;
                    send_gesture_event(t, send, BSP_INPUT_GESTURE_HOLD, BSP_INPUT_GESTURE_DIRECTION_NONE, 0);
                }
            } else {
                send_scroll_steps(t, send, config->scroll_step_px, false);
            }
            break;
        }

        case GESTURE_STATE_WAIT_RELEASE:
            if (t->current_count == 0) {
                g->state = GESTURE_STATE_IDLE;
            }
            break;
    }
}

static void touch_task(void* arg) {
    touch_t* t = (touch_t*)arg;

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(t->current_count > 0 ? TOUCH_POLL_ACTIVE_MS : TOUCH_POLL_IDLE_MS));

        touch_settings_t settings;
        taskENTER_CRITICAL(&t->lock);
        settings.events         = t->events;
        settings.gesture_config = t->gesture_config;
        settings.rotation       = t->rotation;
        taskEXIT_CRITICAL(&t->lock);

        bsp_touch_point_t points[BSP_TOUCH_MAX_POINTS];
        uint8_t           count = 0;
        if (t->config.read(t->config.read_ctx, points, &count, t->config.max_points) != ESP_OK) {
            count = 0;
        }
        if (count > t->config.max_points) {
            count = t->config.max_points;
        }
        TickType_t now = xTaskGetTickCount();

        if (count > 0) {
            for (uint8_t i = 0; i < count; i++) {
                rotate_point(&points[i], settings.rotation, t->config.native_width, t->config.native_height);
            }
            memcpy(t->current, points, sizeof(points));
            t->current_count = count;
            t->last_seen     = now;
        } else if (t->current_count > 0 &&
                   (TickType_t)(now - t->last_seen) < pdMS_TO_TICKS(TOUCH_RELEASE_DEBOUNCE_MS)) {
            continue;
        } else {
            t->current_count = 0;
        }

        taskENTER_CRITICAL(&t->lock);
        memcpy(t->cache, t->current, sizeof(t->cache));
        t->cache_count = t->current_count;
        taskEXIT_CRITICAL(&t->lock);

        process_raw(t, (settings.events & BSP_INPUT_TOUCH_EVENTS_RAW) != 0);
        process_gesture(t, (settings.events & BSP_INPUT_TOUCH_EVENTS_GESTURES) != 0, &settings.gesture_config);
    }
}

esp_err_t bsp_touch_create(bsp_touch_config_t const* config) {
    ESP_RETURN_ON_FALSE(config != NULL && config->read != NULL, ESP_ERR_INVALID_ARG, TAG, "Invalid argument");
    ESP_RETURN_ON_FALSE(config->native_width > 0 && config->native_height > 0 && config->max_points > 0,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid touch screen parameters");
    ESP_RETURN_ON_FALSE(touch == NULL, ESP_ERR_INVALID_STATE, TAG, "Touch screen already registered");

    touch_t* t = calloc(1, sizeof(touch_t));
    ESP_RETURN_ON_FALSE(t != NULL, ESP_ERR_NO_MEM, TAG, "Failed to allocate memory");

    t->config = *config;
    if (t->config.max_points > BSP_TOUCH_MAX_POINTS) {
        t->config.max_points = BSP_TOUCH_MAX_POINTS;
    }
    portMUX_INITIALIZE(&t->lock);
    t->events                        = BSP_INPUT_TOUCH_EVENTS_GESTURES;
    t->gesture_config.tap_slop_px    = TOUCH_DEFAULT_TAP_SLOP_PX;
    t->gesture_config.long_press_ms  = TOUCH_DEFAULT_LONG_PRESS_MS;
    t->gesture_config.scroll_step_px = TOUCH_DEFAULT_SCROLL_STEP_PX;
    t->rotation                      = bsp_display_get_default_rotation();

    if (xTaskCreate(touch_task, "BSP touch", BSP_TOUCH_TASK_STACK_SIZE, t, BSP_TOUCH_TASK_PRIORITY, NULL) != pdPASS) {
        free(t);
        ESP_LOGE(TAG, "Failed to create task");
        return ESP_ERR_NO_MEM;
    }

    touch = t;
    return ESP_OK;
}

// Public touch functions of bsp/input.h

esp_err_t bsp_input_get_touch_coordinates(uint16_t* out_x, uint16_t* out_y, uint16_t* out_strength, uint8_t* out_count,
                                          uint8_t max_count) {
    if (out_x == NULL || out_y == NULL || out_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_count = 0;
    if (touch == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    taskENTER_CRITICAL(&touch->lock);
    uint8_t count = touch->cache_count < max_count ? touch->cache_count : max_count;
    for (uint8_t i = 0; i < count; i++) {
        out_x[i] = touch->cache[i].x;
        out_y[i] = touch->cache[i].y;
        if (out_strength != NULL) {
            out_strength[i] = touch->cache[i].strength;
        }
    }
    taskEXIT_CRITICAL(&touch->lock);
    *out_count = count;
    return ESP_OK;
}

esp_err_t bsp_input_get_touch_info(bsp_input_touch_info_t* out_info) {
    if (out_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (touch == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    taskENTER_CRITICAL(&touch->lock);
    bsp_display_rotation_t rotation = touch->rotation;
    taskEXIT_CRITICAL(&touch->lock);
    bool swap            = rotation == BSP_DISPLAY_ROTATION_90 || rotation == BSP_DISPLAY_ROTATION_270;
    out_info->width      = swap ? touch->config.native_height : touch->config.native_width;
    out_info->height     = swap ? touch->config.native_width : touch->config.native_height;
    out_info->max_points = touch->config.max_points;
    return ESP_OK;
}

esp_err_t bsp_input_set_touch_events(uint32_t mask) {
    if (mask & ~(uint32_t)(BSP_INPUT_TOUCH_EVENTS_GESTURES | BSP_INPUT_TOUCH_EVENTS_RAW)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (touch == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    taskENTER_CRITICAL(&touch->lock);
    touch->events = mask;
    taskEXIT_CRITICAL(&touch->lock);
    return ESP_OK;
}

esp_err_t bsp_input_get_touch_events(uint32_t* out_mask) {
    if (out_mask == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (touch == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    taskENTER_CRITICAL(&touch->lock);
    *out_mask = touch->events;
    taskEXIT_CRITICAL(&touch->lock);
    return ESP_OK;
}

esp_err_t bsp_input_set_gesture_config(const bsp_input_gesture_config_t* config) {
    if (config == NULL || config->tap_slop_px == 0 || config->long_press_ms == 0 || config->scroll_step_px == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (touch == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    taskENTER_CRITICAL(&touch->lock);
    touch->gesture_config = *config;
    taskEXIT_CRITICAL(&touch->lock);
    return ESP_OK;
}

esp_err_t bsp_input_get_gesture_config(bsp_input_gesture_config_t* out_config) {
    if (out_config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (touch == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    taskENTER_CRITICAL(&touch->lock);
    *out_config = touch->gesture_config;
    taskEXIT_CRITICAL(&touch->lock);
    return ESP_OK;
}

esp_err_t bsp_input_set_touch_rotation(bsp_display_rotation_t rotation) {
    if (rotation > BSP_DISPLAY_ROTATION_270) {
        return ESP_ERR_INVALID_ARG;
    }
    if (touch == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    taskENTER_CRITICAL(&touch->lock);
    touch->rotation = rotation;
    taskEXIT_CRITICAL(&touch->lock);
    return ESP_OK;
}

esp_err_t bsp_input_get_touch_rotation(bsp_display_rotation_t* out_rotation) {
    if (out_rotation == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (touch == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    taskENTER_CRITICAL(&touch->lock);
    *out_rotation = touch->rotation;
    taskEXIT_CRITICAL(&touch->lock);
    return ESP_OK;
}
