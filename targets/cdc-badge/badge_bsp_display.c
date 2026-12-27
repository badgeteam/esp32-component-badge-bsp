// Board support package API: CDC badge implementation
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

// GDEY029T94 e-paper panel (SSD1680 controller, 128 x 296) with frontlight.
//
// The frame buffer is 128 x 296 pixels in the PAX 1 bit grey format (PAX_BUF_1_GREY): rows
// along the 296 gate lines, 16 bytes per row, the least significant bit first. A pixel value
// of 1 is white, 0 is black. bsp_display_blit() converts the frame to the bit order of the
// controller and hands it to a task that runs the refresh, which takes from a few hundred
// milliseconds (partial) to a few seconds (full); bsp_display_wait() waits for it.
//
// Refresh modes: the first frame after boot gets a full refresh, which clears whatever the
// panel showed. Later frames use the mode set with bsp_display_set_refresh_mode(), AUTO by
// default: the AUTO mode of the SSD1680 driver does partial refreshes, with a fast refresh
// after 50 partial ones and a full refresh after 10 fast ones.
// bsp_display_set_next_refresh_mode() selects another mode for the next frame only.

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "bsp/display.h"
#include "cdc_badge_hardware.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "ssd1680.h"

static char const* TAG = "BSP display";

#define H_RES      BSP_EPAPER_WIDTH
#define V_RES      BSP_EPAPER_HEIGHT
#define COLOUR_FMT BSP_DISPLAY_COLOR_FORMAT_1_GREY

#define FRONTLIGHT_MAX_DUTY ((1 << BSP_FRONTLIGHT_LEDC_RES) - 1)
#define FRAME_SIZE          (H_RES / 8 * V_RES)

#define DISPLAY_TASK_STACK_SIZE 4096
#define DISPLAY_TASK_PRIORITY   4
#define EVENT_IDLE              (1 << 0)  // No refresh pending or running
#define EVENT_INTERRUPT         (1 << 1)  // bsp_display_interrupt() was called

static bool    frontlight_initialized = false;
static uint8_t frontlight_brightness  = 0;

static ssd1680_handle_t       epaper;
static bool                   epaper_initialized = false;
static uint8_t*               frame              = NULL;  // Frame in the bit order of the controller
static TaskHandle_t           display_task       = NULL;
static EventGroupHandle_t     display_events     = NULL;
static portMUX_TYPE           refresh_lock       = portMUX_INITIALIZER_UNLOCKED;
static ssd1680_refresh_mode_t default_refresh    = SSD1680_REFRESH_AUTO;  // bsp_display_set_refresh_mode()
static ssd1680_refresh_mode_t next_refresh       = SSD1680_REFRESH_FULL;  // Clear the panel on the first frame
static bool                   next_refresh_valid = true;                  // next_refresh applies to the next frame
static volatile bool          last_refresh_ok    = false;                 // The panel shows the frame buffer
static ssd1680_refresh_mode_t frame_refresh      = SSD1680_REFRESH_AUTO;  // Mode of the frame being refreshed

// PAX packs 1 bit pixels starting at the least significant bit, the SSD1680 at the most significant bit
static inline uint8_t reverse_bits(uint8_t value) {
    value = (uint8_t)((value & 0xF0) >> 4 | (value & 0x0F) << 4);
    value = (uint8_t)((value & 0xCC) >> 2 | (value & 0x33) << 2);
    value = (uint8_t)((value & 0xAA) >> 1 | (value & 0x55) << 1);
    return value;
}

static void display_task_entry(void* parameters) {
    (void)parameters;
    static char const* const mode_names[] = {"full", "fast", "partial", "auto", "custom"};
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        ssd1680_refresh_mode_t used  = frame_refresh;
        int64_t                start = esp_timer_get_time();
        esp_err_t              res   = ssd1680_write(&epaper, frame, frame_refresh, &used);
        last_refresh_ok              = res == ESP_OK;
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "E-paper refresh failed: %s", esp_err_to_name(res));
        } else {
            ESP_LOGD(TAG, "E-paper %s refresh took %lld ms", mode_names[used], (esp_timer_get_time() - start) / 1000);
        }
        xEventGroupSetBits(display_events, EVENT_IDLE);
    }
}

static esp_err_t bsp_display_initialize_epaper(void) {
    display_events = xEventGroupCreate();
    ESP_RETURN_ON_FALSE(display_events, ESP_ERR_NO_MEM, TAG, "Failed to create event group");
    xEventGroupSetBits(display_events, EVENT_IDLE);

    frame = heap_caps_malloc(FRAME_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    ESP_RETURN_ON_FALSE(frame, ESP_ERR_NO_MEM, TAG, "Failed to allocate frame buffer");

    ssd1680_config_t config = {
        .spi_bus                  = BSP_SPI_BUS,
        .pin_cs                   = BSP_EPAPER_CS_PIN,
        .pin_dc                   = BSP_EPAPER_DCX_PIN,
        .pin_reset                = BSP_EPAPER_RESET_PIN,
        .pin_busy                 = BSP_EPAPER_BUSY_PIN,
        .spi_speed_hz             = BSP_EPAPER_SPEED,
        .width                    = H_RES,
        .height                   = V_RES,
        .source_output_s8_to_s167 = true,
    };
    ESP_RETURN_ON_ERROR(ssd1680_initialize(&epaper, &config), TAG, "Failed to initialize e-paper driver");

    ESP_RETURN_ON_FALSE(xTaskCreate(display_task_entry, "bsp_display", DISPLAY_TASK_STACK_SIZE, NULL,
                                    DISPLAY_TASK_PRIORITY, &display_task) == pdPASS,
                        ESP_ERR_NO_MEM, TAG, "Failed to create display task");
    epaper_initialized = true;
    return ESP_OK;
}

static esp_err_t bsp_display_initialize_frontlight(void) {
    ledc_timer_config_t timer_config = {
        .speed_mode      = BSP_FRONTLIGHT_LEDC_MODE,
        .duty_resolution = BSP_FRONTLIGHT_LEDC_RES,
        .timer_num       = BSP_FRONTLIGHT_LEDC_TIMER,
        .freq_hz         = BSP_FRONTLIGHT_LEDC_FREQ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer_config), TAG, "Failed to configure frontlight timer");

    ledc_channel_config_t channel_config = {
        .gpio_num   = BSP_FRONTLIGHT_PIN,
        .speed_mode = BSP_FRONTLIGHT_LEDC_MODE,
        .channel    = BSP_FRONTLIGHT_LEDC_CHANNEL,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = BSP_FRONTLIGHT_LEDC_TIMER,
        .duty       = 0,
        .hpoint     = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel_config), TAG, "Failed to configure frontlight channel");

    frontlight_initialized = true;
    frontlight_brightness  = 0;
    return ESP_OK;
}

esp_err_t bsp_display_initialize(const bsp_display_configuration_t* configuration) {
    (void)configuration;

    ESP_RETURN_ON_ERROR(bsp_display_initialize_frontlight(), TAG, "Failed to initialize frontlight");

    // The SPI bus is shared between the display and the TROPIC01 secure element, so MISO is configured too
    spi_bus_config_t spi_bus_config = {
        .mosi_io_num     = BSP_SPI_MOSI_PIN,
        .miso_io_num     = BSP_SPI_MISO_PIN,
        .sclk_io_num     = BSP_SPI_SCLK_PIN,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = FRAME_SIZE,  // A whole e-paper RAM in one transaction
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BSP_SPI_BUS, &spi_bus_config, SPI_DMA_CH_AUTO), TAG,
                        "Failed to initialize the SPI bus");

    ESP_RETURN_ON_ERROR(bsp_display_initialize_epaper(), TAG, "Failed to initialize e-paper display");
    return ESP_OK;
}

esp_err_t bsp_display_get_parameters(size_t* h_res, size_t* v_res, bsp_display_color_format_t* color_fmt,
                                     bsp_display_endianness_t* data_endian) {
    if (h_res) *h_res = H_RES;
    if (v_res) *v_res = V_RES;
    if (color_fmt) *color_fmt = COLOUR_FMT;
    if (data_endian) *data_endian = BSP_DISPLAY_ENDIAN_LITTLE;
    return ESP_OK;
}

esp_err_t bsp_display_get_panel(esp_lcd_panel_handle_t* panel) {
    if (panel == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *panel = NULL;
    return ESP_OK;
}

esp_err_t bsp_display_get_panel_io(esp_lcd_panel_io_handle_t* panel_io) {
    if (panel_io == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *panel_io = NULL;
    return ESP_OK;
}

bsp_display_rotation_t bsp_display_get_default_rotation() {
    // Landscape: the same mapping as rotation 1 of the CalEPD driver used by the CDC firmware
    // (landscape x along the gate lines, landscape y along the sources in reverse)
    return BSP_DISPLAY_ROTATION_270;
}

esp_err_t bsp_display_blit(size_t x_start, size_t y_start, size_t x_end, size_t y_end, const void* buffer) {
    ESP_RETURN_ON_FALSE(epaper_initialized, ESP_ERR_INVALID_STATE, TAG, "Display not initialized");
    ESP_RETURN_ON_FALSE(buffer, ESP_ERR_INVALID_ARG, TAG, "Buffer is NULL");
    ESP_RETURN_ON_FALSE(x_start == 0 && y_start == 0 && x_end == H_RES && y_end == V_RES, ESP_ERR_NOT_SUPPORTED, TAG,
                        "The e-paper display only supports full frames");

    // Wait for the previous refresh, the frame buffer is in use until then
    xEventGroupWaitBits(display_events, EVENT_IDLE, pdTRUE, pdTRUE, portMAX_DELAY);

    uint8_t const* source  = buffer;
    bool           changed = false;
    for (size_t i = 0; i < FRAME_SIZE; i++) {
        uint8_t value  = reverse_bits(source[i]);
        changed       |= value != frame[i];
        frame[i]       = value;
    }

    taskENTER_CRITICAL(&refresh_lock);
    ssd1680_refresh_mode_t mode = next_refresh_valid ? next_refresh : default_refresh;
    // A frame equal to the one on the panel needs no partial refresh. Menus redraw on every
    // input event, also on key releases, and each refresh would take half a second.
    bool                   skip = !changed && !next_refresh_valid && last_refresh_ok &&
                                  (mode == SSD1680_REFRESH_PARTIAL || mode == SSD1680_REFRESH_AUTO);
    if (!skip) {
        frame_refresh      = mode;
        next_refresh_valid = false;
    }
    taskEXIT_CRITICAL(&refresh_lock);

    if (skip) {
        xEventGroupSetBits(display_events, EVENT_IDLE);
        return ESP_OK;
    }

    xTaskNotifyGive(display_task);
    return ESP_OK;
}

esp_err_t bsp_display_wait(uint32_t timeout_ms) {
    ESP_RETURN_ON_FALSE(epaper_initialized, ESP_ERR_INVALID_STATE, TAG, "Display not initialized");
    TickType_t  ticks = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    EventBits_t bits  = xEventGroupWaitBits(display_events, EVENT_IDLE | EVENT_INTERRUPT, pdFALSE, pdFALSE, ticks);
    if (bits & EVENT_INTERRUPT) {
        xEventGroupClearBits(display_events, EVENT_INTERRUPT);
        return ESP_ERR_INVALID_STATE;
    }
    return (bits & EVENT_IDLE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

bool bsp_display_get_busy(void) {
    if (!epaper_initialized) {
        return false;
    }
    return (xEventGroupGetBits(display_events) & EVENT_IDLE) == 0;
}

esp_err_t bsp_display_interrupt(void) {
    ESP_RETURN_ON_FALSE(epaper_initialized, ESP_ERR_INVALID_STATE, TAG, "Display not initialized");
    xEventGroupSetBits(display_events, EVENT_INTERRUPT);
    return ESP_OK;
}

static bool refresh_mode_to_ssd1680(bsp_display_refresh_mode_t mode, ssd1680_refresh_mode_t* out_mode) {
    switch (mode) {
        case BSP_DISPLAY_REFRESH_MODE_AUTO:
            *out_mode = SSD1680_REFRESH_AUTO;
            return true;
        case BSP_DISPLAY_REFRESH_MODE_PARTIAL:
            *out_mode = SSD1680_REFRESH_PARTIAL;
            return true;
        case BSP_DISPLAY_REFRESH_MODE_FAST:
            *out_mode = SSD1680_REFRESH_FAST;
            return true;
        case BSP_DISPLAY_REFRESH_MODE_FULL:
            *out_mode = SSD1680_REFRESH_FULL;
            return true;
        default:
            return false;
    }
}

esp_err_t bsp_display_set_refresh_mode(bsp_display_refresh_mode_t mode) {
    ssd1680_refresh_mode_t ssd1680_mode;
    ESP_RETURN_ON_FALSE(refresh_mode_to_ssd1680(mode, &ssd1680_mode), ESP_ERR_INVALID_ARG, TAG, "Invalid refresh mode");
    taskENTER_CRITICAL(&refresh_lock);
    default_refresh = ssd1680_mode;
    taskEXIT_CRITICAL(&refresh_lock);
    return ESP_OK;
}

esp_err_t bsp_display_get_refresh_mode(bsp_display_refresh_mode_t* out_mode) {
    ESP_RETURN_ON_FALSE(out_mode, ESP_ERR_INVALID_ARG, TAG, "Mode output argument is NULL");
    taskENTER_CRITICAL(&refresh_lock);
    ssd1680_refresh_mode_t mode = default_refresh;
    taskEXIT_CRITICAL(&refresh_lock);
    switch (mode) {
        case SSD1680_REFRESH_PARTIAL:
            *out_mode = BSP_DISPLAY_REFRESH_MODE_PARTIAL;
            break;
        case SSD1680_REFRESH_FAST:
            *out_mode = BSP_DISPLAY_REFRESH_MODE_FAST;
            break;
        case SSD1680_REFRESH_FULL:
            *out_mode = BSP_DISPLAY_REFRESH_MODE_FULL;
            break;
        default:
            *out_mode = BSP_DISPLAY_REFRESH_MODE_AUTO;
            break;
    }
    return ESP_OK;
}

esp_err_t bsp_display_set_next_refresh_mode(bsp_display_refresh_mode_t mode) {
    ssd1680_refresh_mode_t ssd1680_mode;
    ESP_RETURN_ON_FALSE(refresh_mode_to_ssd1680(mode, &ssd1680_mode), ESP_ERR_INVALID_ARG, TAG, "Invalid refresh mode");
    taskENTER_CRITICAL(&refresh_lock);
    // Never weaken a pending full refresh, such as the first one after boot
    if (!next_refresh_valid || next_refresh != SSD1680_REFRESH_FULL || ssd1680_mode == SSD1680_REFRESH_FULL) {
        next_refresh       = ssd1680_mode;
        next_refresh_valid = true;
    }
    taskEXIT_CRITICAL(&refresh_lock);
    return ESP_OK;
}

esp_err_t bsp_display_get_backlight_brightness(uint8_t* out_percentage) {
    ESP_RETURN_ON_FALSE(out_percentage, ESP_ERR_INVALID_ARG, TAG, "Percentage output argument is NULL");
    ESP_RETURN_ON_FALSE(frontlight_initialized, ESP_ERR_INVALID_STATE, TAG, "Frontlight not initialized");
    *out_percentage = frontlight_brightness;
    return ESP_OK;
}

esp_err_t bsp_display_set_backlight_brightness(uint8_t percentage) {
    ESP_RETURN_ON_FALSE(frontlight_initialized, ESP_ERR_INVALID_STATE, TAG, "Frontlight not initialized");
    if (percentage > 100) {
        percentage = 100;
    }
    uint32_t duty = ((uint32_t)FRONTLIGHT_MAX_DUTY * percentage) / 100;
    ESP_RETURN_ON_ERROR(ledc_set_duty(BSP_FRONTLIGHT_LEDC_MODE, BSP_FRONTLIGHT_LEDC_CHANNEL, duty), TAG,
                        "Failed to set frontlight duty cycle");
    ESP_RETURN_ON_ERROR(ledc_update_duty(BSP_FRONTLIGHT_LEDC_MODE, BSP_FRONTLIGHT_LEDC_CHANNEL), TAG,
                        "Failed to update frontlight duty cycle");
    frontlight_brightness = percentage;
    return ESP_OK;
}
