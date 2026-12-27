#include "bsp/display.h"
#include "esp_err.h"
#include "esp_lcd_types.h"
#include "freertos/FreeRTOS.h"

esp_err_t __attribute__((weak)) bsp_display_initialize(const bsp_display_configuration_t* configuration) {
    (void)configuration;
    return ESP_OK;
}

esp_err_t __attribute__((weak)) bsp_display_get_parameters(size_t* h_res, size_t* v_res,
                                                           bsp_display_color_format_t* color_fmt,
                                                           bsp_display_endianness_t*   data_endian) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_get_panel(esp_lcd_panel_handle_t* panel) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_get_panel_io(esp_lcd_panel_io_handle_t* panel) {
    return ESP_ERR_NOT_SUPPORTED;
}

bsp_display_rotation_t __attribute__((weak)) bsp_display_get_default_rotation() {
    return BSP_DISPLAY_ROTATION_0;
}

esp_err_t __attribute__((weak)) bsp_display_get_backlight_brightness(uint8_t* out_percentage) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_set_backlight_brightness(uint8_t percentage) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_set_tearing_effect_mode(bsp_display_te_mode_t mode) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_get_tearing_effect_mode(bsp_display_te_mode_t* mode) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_get_tearing_effect_semaphore(SemaphoreHandle_t* semaphore) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_blit(size_t x_start, size_t y_start, size_t x_end, size_t y_end,
                                                 const void* buffer) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_wait(uint32_t timeout_ms) {
    (void)timeout_ms;
    return ESP_OK;
}

bool __attribute__((weak)) bsp_display_get_busy(void) {
    return false;
}

esp_err_t __attribute__((weak)) bsp_display_interrupt(void) {
    return ESP_OK;
}

esp_err_t __attribute__((weak)) bsp_display_set_refresh_mode(bsp_display_refresh_mode_t mode) {
    (void)mode;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_get_refresh_mode(bsp_display_refresh_mode_t* out_mode) {
    (void)out_mode;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_set_next_refresh_mode(bsp_display_refresh_mode_t mode) {
    (void)mode;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_get_vcom(uint8_t* out_vcom) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_get_vcom_default(uint8_t* out_vcom) {
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t __attribute__((weak)) bsp_display_set_vcom(uint8_t vcom) {
    return ESP_ERR_NOT_SUPPORTED;
}
