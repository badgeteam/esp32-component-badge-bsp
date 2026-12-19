// Board support package API: Input event injection
// SPDX-License-Identifier: MIT

#include "badge_bsp_input_hooks.h"
#include "bsp/input.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

esp_err_t bsp_input_inject_event(bsp_input_event_t* event) {
    if (event == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (xPortInIsrContext()) {
        return ESP_ERR_INVALID_STATE;  // Hooks take a mutex, which is not possible from ISR context
    }

    // Use the queue of the target, so that targets with their own input driver
    // and targets using the stub implementation both work
    QueueHandle_t queue = NULL;
    if (bsp_input_get_queue(&queue) != ESP_OK || queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    // Work on a copy, hooks are allowed to modify the event
    bsp_input_event_t event_copy = *event;

    // Offer to hooks first; if consumed, don't queue
    if (bsp_input_hooks_process(&event_copy)) {
        return ESP_OK;
    }

    if (xQueueSend(queue, &event_copy, pdMS_TO_TICKS(10)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    return ESP_OK;
}
