#include <inttypes.h>
#include <stdint.h>
#include <string.h>
#include "badge_bsp_touch.h"
#include "bsp/display.h"
#include "bsp/i2c.h"
#include "bsp/input.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/projdefs.h"
#include "freertos/queue.h"
#include "hal/gpio_types.h"

static char const* TAG = "BSP: INPUT";

static QueueHandle_t             event_queue  = NULL;
static esp_lcd_panel_io_handle_t tp_io_handle = NULL;
static esp_lcd_touch_handle_t    tp_handle    = NULL;

static esp_err_t touch_read(void* ctx, bsp_touch_point_t* points, uint8_t* out_count, uint8_t max_count) {
    esp_lcd_touch_handle_t handle = (esp_lcd_touch_handle_t)ctx;

    bsp_i2c_primary_bus_claim();
    esp_err_t res = esp_lcd_touch_read_data(handle);
    bsp_i2c_primary_bus_release();
    if (res != ESP_OK) {
        return res;
    }

    esp_lcd_touch_point_data_t data[CONFIG_ESP_LCD_TOUCH_MAX_POINTS];
    uint8_t limit = max_count < CONFIG_ESP_LCD_TOUCH_MAX_POINTS ? max_count : CONFIG_ESP_LCD_TOUCH_MAX_POINTS;
    uint8_t count = 0;
    res           = esp_lcd_touch_get_data(handle, data, &count, limit);
    if (res != ESP_OK) {
        return res;
    }

    for (uint8_t i = 0; i < count; i++) {
        points[i].id       = data[i].track_id;
        points[i].x        = data[i].x;
        points[i].y        = data[i].y;
        points[i].strength = data[i].strength;
    }
    *out_count = count;
    return ESP_OK;
}

// GT911 touch screen
static esp_err_t touch_initialize(void) {
    i2c_master_bus_handle_t i2c_bus = NULL;
    esp_err_t               res     = bsp_i2c_primary_bus_get_handle(&i2c_bus);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get I2C bus: %s", esp_err_to_name(res));
        return res;
    }

    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
    res                                     = esp_lcd_new_panel_io_i2c(i2c_bus, &io_config, &tp_io_handle);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize GT911 touch panel IO handle: %s", esp_err_to_name(res));
        return res;
    }

    esp_lcd_touch_io_gt911_config_t tp_gt911_config = {
        .dev_addr = io_config.dev_addr,
    };

    size_t display_h_res = 0;
    size_t display_v_res = 0;
    res                  = bsp_display_get_parameters(&display_h_res, &display_v_res, NULL, NULL);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get display parameters: %s", esp_err_to_name(res));
        return res;
    }

    esp_lcd_touch_config_t tp_cfg = {
        .x_max        = display_h_res,
        .y_max        = display_v_res,
        .rst_gpio_num = -1,
        .int_gpio_num = -1,
        .levels =
            {
                .reset     = 0,
                .interrupt = 0,
            },
        .flags =
            {
                .swap_xy  = 0,
                .mirror_x = 1,
                .mirror_y = 1,
            },
        .driver_data = &tp_gt911_config,
    };

    res = esp_lcd_touch_new_i2c_gt911(tp_io_handle, &tp_cfg, &tp_handle);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize GT911 touch panel: %s", esp_err_to_name(res));
        esp_lcd_panel_io_del(tp_io_handle);
        tp_io_handle = NULL;
        tp_handle    = NULL;
        return res;
    }

    bsp_touch_config_t engine_config = {
        .read          = touch_read,
        .read_ctx      = tp_handle,
        .native_width  = display_h_res,
        .native_height = display_v_res,
        .max_points    = CONFIG_ESP_LCD_TOUCH_MAX_POINTS,
    };
    res = bsp_touch_create(&engine_config);
    if (res != ESP_OK) {
        esp_lcd_touch_del(tp_handle);
        esp_lcd_panel_io_del(tp_io_handle);
        tp_io_handle = NULL;
        tp_handle    = NULL;
        return res;
    }

    return ESP_OK;
}

esp_err_t bsp_input_initialize(void) {
    if (event_queue == NULL) {
        event_queue = xQueueCreate(32, sizeof(bsp_input_event_t));
        ESP_RETURN_ON_FALSE(event_queue, ESP_ERR_NO_MEM, TAG, "Failed to create input event queue");
    }

    // The launcher refuses to start when the BSP fails to initialize, the touch screen is optional
    if (tp_handle == NULL) {
        esp_err_t res = touch_initialize();
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize touch screen: %s", esp_err_to_name(res));
        }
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
    // The board only has a touchscreen, no keyboard
    return true;
}

esp_err_t bsp_input_read_navigation_key(bsp_input_navigation_key_t key, bool* out_state) {
    *out_state = false;
    return ESP_OK;
}

esp_err_t bsp_input_read_action(bsp_input_action_type_t action, bool* out_state) {
    *out_state = false;
    return ESP_OK;
}
