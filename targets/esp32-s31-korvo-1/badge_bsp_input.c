// SPDX-License-Identifier: MIT

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "badge_bsp_gpio_buttons.h"
#include "badge_bsp_touch.h"
#include "bsp/display.h"
#include "bsp/i2c.h"
#include "bsp/input.h"
#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_gt1151.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define BSP_GPIO_BTN_BOOT GPIO_NUM_61
#define BSP_GPIO_BTN_ADC  GPIO_NUM_42

// The ADC buttons pull GPIO 42 down through a resistor, against a 10K pull-up to 3.3V
#define ADC_BUTTONS_SUPPLY_MV      3300
#define ADC_BUTTONS_PULL_UP_OHM    10000
#define ADC_BUTTONS_LEVEL_MV(ohms) (ADC_BUTTONS_SUPPLY_MV * (ohms) / (ADC_BUTTONS_PULL_UP_OHM + (ohms)))

// The single-ended input range of the ADC ends at about 2V, with no button pressed it reads full scale
#define ADC_BUTTONS_IDLE_MV 2000

#define ADC_BUTTONS_POLL_INTERVAL_MS 10
#define ADC_BUTTONS_STABLE_SAMPLES   3
#define ADC_BUTTONS_TASK_STACK_SIZE  4096
#define ADC_BUTTONS_TASK_PRIORITY    5

#define ADC_BUTTON_NONE (-1)

typedef struct {
    int                        level_mv;
    bsp_input_navigation_key_t navigation_key;
} adc_button_t;

static char const* TAG = "BSP INPUT";

static bsp_gpio_button_t const gpio_button_config[] = {
    {
        .pin            = BSP_GPIO_BTN_BOOT,
        .active_low     = true,
        .pull           = BSP_GPIO_BUTTON_PULL_UP,
        .navigation_key = BSP_INPUT_NAVIGATION_KEY_HOME,
    },
};

static adc_button_t const adc_buttons[] = {
    {ADC_BUTTONS_LEVEL_MV(13000), BSP_INPUT_NAVIGATION_KEY_GAMEPAD_B},
    {ADC_BUTTONS_LEVEL_MV(6800), BSP_INPUT_NAVIGATION_KEY_GAMEPAD_A},
    {ADC_BUTTONS_LEVEL_MV(3300), BSP_INPUT_NAVIGATION_KEY_DOWN},
    {ADC_BUTTONS_LEVEL_MV(1300), BSP_INPUT_NAVIGATION_KEY_UP},
};

#define ADC_BUTTON_COUNT (sizeof(adc_buttons) / sizeof(adc_buttons[0]))

static QueueHandle_t             event_queue  = NULL;
static bsp_gpio_buttons_handle_t gpio_buttons = NULL;

static adc_oneshot_unit_handle_t adc_unit           = NULL;
static adc_cali_handle_t         adc_cali           = NULL;
static adc_channel_t             adc_channel        = ADC_CHANNEL_0;
static TaskHandle_t              adc_task           = NULL;
static volatile int              adc_button_pressed = ADC_BUTTON_NONE;

static esp_lcd_panel_io_handle_t touch_io     = NULL;
static esp_lcd_touch_handle_t    touch_handle = NULL;

static int adc_buttons_classify(int millivolts) {
    int button   = ADC_BUTTON_NONE;
    int distance = abs(millivolts - ADC_BUTTONS_IDLE_MV);
    for (size_t i = 0; i < ADC_BUTTON_COUNT; i++) {
        int button_distance = abs(millivolts - adc_buttons[i].level_mv);
        if (button_distance < distance) {
            distance = button_distance;
            button   = (int)i;
        }
    }
    return button;
}

static void adc_buttons_send_event(int button, bool state) {
    bsp_input_event_t event;
    memset(&event, 0, sizeof(event));
    event.type                  = INPUT_EVENT_TYPE_NAVIGATION;
    event.args_navigation.key   = adc_buttons[button].navigation_key;
    event.args_navigation.state = state;
    bsp_input_inject_event(&event);
}

static void adc_buttons_task(void* arg) {
    int        candidate    = ADC_BUTTON_NONE;
    int        stable_count = 0;
    TickType_t last_wake    = xTaskGetTickCount();

    while (true) {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(ADC_BUTTONS_POLL_INTERVAL_MS));

        int raw        = 0;
        int millivolts = 0;
        if (adc_oneshot_read(adc_unit, adc_channel, &raw) != ESP_OK ||
            adc_cali_chan_raw_to_voltage(adc_cali, adc_channel, raw, &millivolts) != ESP_OK) {
            continue;
        }

        int sample = adc_buttons_classify(millivolts);
        if (sample != candidate) {
            candidate    = sample;
            stable_count = 0;
        }
        if (stable_count < ADC_BUTTONS_STABLE_SAMPLES) {
            stable_count++;
        }

        if (stable_count >= ADC_BUTTONS_STABLE_SAMPLES && candidate != adc_button_pressed) {
            ESP_LOGD(TAG, "ADC buttons: %d mV, button %d", millivolts, candidate);
            int previous       = adc_button_pressed;
            adc_button_pressed = candidate;
            if (previous != ADC_BUTTON_NONE) {
                adc_buttons_send_event(previous, false);
            }
            if (candidate != ADC_BUTTON_NONE) {
                adc_buttons_send_event(candidate, true);
            }
        }
    }
}

static esp_err_t adc_buttons_initialize(void) {
    esp_err_t  ret  = ESP_OK;
    adc_unit_t unit = ADC_UNIT_1;

    ESP_RETURN_ON_ERROR(adc_oneshot_io_to_channel(BSP_GPIO_BTN_ADC, &unit, &adc_channel), TAG,
                        "GPIO %d is not an ADC pin", BSP_GPIO_BTN_ADC);

    adc_oneshot_unit_init_cfg_t unit_config = {
        .unit_id  = unit,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_GOTO_ON_ERROR(adc_oneshot_new_unit(&unit_config, &adc_unit), error, TAG, "Failed to initialize ADC unit");

    adc_oneshot_chan_cfg_t channel_config = {
        .atten    = ADC_ATTEN_DB_0,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_GOTO_ON_ERROR(adc_oneshot_config_channel(adc_unit, adc_channel, &channel_config), error, TAG,
                      "Failed to configure ADC channel");

    adc_cali_line_fitting_config_t cali_config = {
        .unit_id  = unit,
        .atten    = ADC_ATTEN_DB_0,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_GOTO_ON_ERROR(adc_cali_create_scheme_line_fitting(&cali_config, &adc_cali), error, TAG,
                      "Failed to initialize ADC calibration");

    ESP_GOTO_ON_FALSE(xTaskCreate(adc_buttons_task, "BSP ADC buttons", ADC_BUTTONS_TASK_STACK_SIZE, NULL,
                                  ADC_BUTTONS_TASK_PRIORITY, &adc_task) == pdPASS,
                      ESP_ERR_NO_MEM, error, TAG, "Failed to create task");

    return ESP_OK;

error:
    if (adc_cali != NULL) {
        adc_cali_delete_scheme_line_fitting(adc_cali);
        adc_cali = NULL;
    }
    if (adc_unit != NULL) {
        adc_oneshot_del_unit(adc_unit);
        adc_unit = NULL;
    }
    return ret;
}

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

static esp_err_t touch_initialize(void) {
    i2c_master_bus_handle_t i2c_bus = NULL;
    ESP_RETURN_ON_ERROR(bsp_i2c_primary_bus_get_handle(&i2c_bus), TAG, "Failed to get I2C bus");
    ESP_RETURN_ON_FALSE(i2c_bus != NULL, ESP_ERR_INVALID_STATE, TAG, "I2C bus not initialized");

    size_t display_h_res = 0;
    size_t display_v_res = 0;
    ESP_RETURN_ON_ERROR(bsp_display_get_parameters(&display_h_res, &display_v_res, NULL, NULL), TAG,
                        "Failed to get display parameters");

    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_GT1151_CONFIG();
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(i2c_bus, &io_config, &touch_io), TAG,
                        "Failed to create touch panel IO");

    esp_lcd_touch_config_t touch_config = {
        .x_max        = display_h_res,
        .y_max        = display_v_res,
        .rst_gpio_num = GPIO_NUM_NC,
        .int_gpio_num = GPIO_NUM_NC,
    };
    bsp_i2c_primary_bus_claim();
    esp_err_t ret = esp_lcd_touch_new_i2c_gt1151(touch_io, &touch_config, &touch_handle);
    bsp_i2c_primary_bus_release();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize GT1151: %s", esp_err_to_name(ret));
        esp_lcd_panel_io_del(touch_io);
        touch_io     = NULL;
        touch_handle = NULL;
        return ret;
    }

    bsp_touch_config_t engine_config = {
        .read          = touch_read,
        .read_ctx      = touch_handle,
        .native_width  = display_h_res,
        .native_height = display_v_res,
        .max_points    = CONFIG_ESP_LCD_TOUCH_MAX_POINTS,
    };
    ret = bsp_touch_create(&engine_config);
    if (ret != ESP_OK) {
        esp_lcd_touch_del(touch_handle);
        esp_lcd_panel_io_del(touch_io);
        touch_io     = NULL;
        touch_handle = NULL;
        return ret;
    }

    return ESP_OK;
}

esp_err_t bsp_input_initialize(void) {
    if (event_queue == NULL) {
        event_queue = xQueueCreate(32, sizeof(bsp_input_event_t));
        ESP_RETURN_ON_FALSE(event_queue, ESP_ERR_NO_MEM, TAG, "Failed to create input event queue");
    }

    esp_err_t ret = ESP_OK;

    if (gpio_buttons == NULL) {
        bsp_gpio_buttons_config_t gpio_buttons_config = {
            .buttons     = gpio_button_config,
            .num_buttons = sizeof(gpio_button_config) / sizeof(gpio_button_config[0]),
            .debounce_ms = BSP_GPIO_BUTTONS_DEFAULT_DEBOUNCE_MS,
        };
        esp_err_t res = bsp_gpio_buttons_create(&gpio_buttons_config, &gpio_buttons);
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize BOOT button: %s", esp_err_to_name(res));
            ret = res;
        }
    }

    if (adc_task == NULL) {
        esp_err_t res = adc_buttons_initialize();
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize ADC buttons: %s", esp_err_to_name(res));
            if (ret == ESP_OK) ret = res;
        }
    }

    // The launcher refuses to start when the BSP fails to initialize, the touch screen is optional
    if (touch_handle == NULL) {
        esp_err_t res = touch_initialize();
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Failed to initialize touch screen: %s", esp_err_to_name(res));
        }
    }

    return ret;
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
    // The board has no keyboard
    return true;
}

esp_err_t bsp_input_read_navigation_key(bsp_input_navigation_key_t key, bool* out_state) {
    if (out_state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (adc_task != NULL) {
        for (size_t i = 0; i < ADC_BUTTON_COUNT; i++) {
            if (adc_buttons[i].navigation_key == key) {
                *out_state = (adc_button_pressed == (int)i);
                return ESP_OK;
            }
        }
    }
    if (bsp_gpio_buttons_read_navigation_key(gpio_buttons, key, out_state) != ESP_OK) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}
