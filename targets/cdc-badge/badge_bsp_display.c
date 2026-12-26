// Board support package API: CDC badge implementation
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

// The GDEY029T94 e-paper panel (SSD1680 controller) needs a driver which does not
// exist yet. Until then this file configures the shared SPI bus and the frontlight,
// and reports the display parameters, but bsp_display_blit() reports
// ESP_ERR_NOT_SUPPORTED.

#include <stdbool.h>
#include <stdint.h>
#include "bsp/display.h"
#include "cdc_badge_hardware.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"

static char const* TAG = "BSP display";

#define H_RES      BSP_EPAPER_WIDTH
#define V_RES      BSP_EPAPER_HEIGHT
#define COLOUR_FMT BSP_DISPLAY_COLOR_FORMAT_1_PAL

#define FRONTLIGHT_MAX_DUTY ((1 << BSP_FRONTLIGHT_LEDC_RES) - 1)

static bool    frontlight_initialized = false;
static uint8_t frontlight_brightness  = 0;
static bool    blit_warning_shown     = false;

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
        .max_transfer_sz = SOC_SPI_MAXIMUM_BUFFER_SIZE,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BSP_SPI_BUS, &spi_bus_config, SPI_DMA_CH_AUTO), TAG,
                        "Failed to initialize the SPI bus");

    // TODO: initialize the SSD1680 e-paper controller once a driver is available
    ESP_LOGW(TAG, "E-paper display driver not available, display output is disabled");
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
    // Landscape, with the panel connector on the left; to be verified once the panel driver exists
    return BSP_DISPLAY_ROTATION_90;
}

esp_err_t bsp_display_blit(size_t x_start, size_t y_start, size_t x_end, size_t y_end, const void* buffer) {
    (void)x_start;
    (void)y_start;
    (void)x_end;
    (void)y_end;
    (void)buffer;
    if (!blit_warning_shown) {
        ESP_LOGW(TAG, "Display blit not supported yet (no e-paper driver)");
        blit_warning_shown = true;
    }
    return ESP_ERR_NOT_SUPPORTED;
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
