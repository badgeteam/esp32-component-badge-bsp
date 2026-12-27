#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_lcd_types.h"
#include "freertos/FreeRTOS.h"

#ifdef __cplusplus
extern "C" {
#endif

/// @brief Display color format
/// @details The color format the display driver for the active target expects the pixel buffer to be in
typedef enum {
    BSP_DISPLAY_COLOR_FORMAT_1_PAL = 0,
    BSP_DISPLAY_COLOR_FORMAT_2_PAL,
    BSP_DISPLAY_COLOR_FORMAT_4_PAL,
    BSP_DISPLAY_COLOR_FORMAT_8_PAL,
    BSP_DISPLAY_COLOR_FORMAT_16_PAL,
    BSP_DISPLAY_COLOR_FORMAT_1_GREY,
    BSP_DISPLAY_COLOR_FORMAT_2_GREY,
    BSP_DISPLAY_COLOR_FORMAT_4_GREY,
    BSP_DISPLAY_COLOR_FORMAT_8_GREY,
    BSP_DISPLAY_COLOR_FORMAT_8_332RGB,
    BSP_DISPLAY_COLOR_FORMAT_16_565RGB,
    BSP_DISPLAY_COLOR_FORMAT_4_1111ARGB,
    BSP_DISPLAY_COLOR_FORMAT_8_2222ARGB,
    BSP_DISPLAY_COLOR_FORMAT_16_4444ARGB,
    BSP_DISPLAY_COLOR_FORMAT_24_888RGB,
    BSP_DISPLAY_COLOR_FORMAT_32_8888ARGB,
    BSP_DISPLAY_COLOR_FORMAT_18_666RGB,
} bsp_display_color_format_t;

/// @brief Display data endianness
/// @details Order of the bytes in each pixel
typedef enum {
    BSP_DISPLAY_ENDIAN_BIG = 0,
    BSP_DISPLAY_ENDIAN_LITTLE,
} bsp_display_endianness_t;

/// @brief Display rotation
/// @details Relative to how you would rotate the display clockwise
typedef enum {
    BSP_DISPLAY_ROTATION_0,
    BSP_DISPLAY_ROTATION_90,
    BSP_DISPLAY_ROTATION_180,
    BSP_DISPLAY_ROTATION_270,
} bsp_display_rotation_t;

/// @brief Refresh mode for e-paper displays
/// @details Trades update speed against image quality. A display driver that lacks a mode uses the closest mode
///          it has, and displays without a refresh mode (LCD panels) don't implement the refresh mode functions.
typedef enum {
    BSP_DISPLAY_REFRESH_MODE_AUTO = 0,  // Driver decides: quick updates, with a cleaning refresh now and then
    BSP_DISPLAY_REFRESH_MODE_PARTIAL,   // Quickest: drives only the changed pixels, no flashing, ghosting builds up
    BSP_DISPLAY_REFRESH_MODE_FAST,      // Clears most ghosting with a short refresh (a single flash)
    BSP_DISPLAY_REFRESH_MODE_FULL,      // Clears all ghosting with the full refresh waveform (several flashes)
} bsp_display_refresh_mode_t;

/// @brief Tearing effect pin modi
/// @details Mode of tearing effect pin of display
typedef enum {
    BSP_DISPLAY_TE_DISABLED,
    BSP_DISPLAY_TE_V_BLANKING,
    BSP_DISPLAY_TE_V_AND_H_BLANKING,
} bsp_display_te_mode_t;

typedef struct {
    bsp_display_color_format_t requested_color_format;  // Requested color format, applied if supported by the display
    size_t                     num_fbs;                 // Number of framebuffers to allocate
} bsp_display_configuration_t;

/// @brief Get display parameters
/// @details Get display parameters
/// @return ESP-IDF error code
///          - ESP_OK if succesful
///          - ESP_FAIL if not initialized
esp_err_t bsp_display_get_parameters(size_t* h_res, size_t* v_res, bsp_display_color_format_t* color_fmt,
                                     bsp_display_endianness_t* data_endian);

/// @brief Get display panel
/// @details Get display panel
/// @return ESP-IDF error code
///          - ESP_OK if succesful
///          - ESP_FAIL if not initialized
esp_err_t bsp_display_get_panel(esp_lcd_panel_handle_t* panel);

/// @brief Get display panel IO
/// @details Get display panel IO
/// @return ESP-IDF error code
///          - ESP_OK if succesful
///          - ESP_FAIL if not initialized
esp_err_t bsp_display_get_panel_io(esp_lcd_panel_io_handle_t* io);

/// @brief Get the default display rotation
/// @return The default display rotation
bsp_display_rotation_t bsp_display_get_default_rotation();

/// @brief Get display brightness
/// @return ESP-IDF error code
esp_err_t bsp_display_get_backlight_brightness(uint8_t* out_percentage);

/// @brief Set display brightness
/// @return ESP-IDF error code
esp_err_t bsp_display_set_backlight_brightness(uint8_t percentage);

/// @brief Set tearing effect (TE) output mode
/// @return ESP-IDF error code
esp_err_t bsp_display_set_tearing_effect_mode(bsp_display_te_mode_t mode);

/// @brief Read current tearing effect (TE) output mode
/// @return ESP-IDF error code
esp_err_t bsp_display_get_tearing_effect_mode(bsp_display_te_mode_t* mode);

/// @brief Get handle for the tearing effect (TE) semaphore
/// @return ESP-IDF error code
esp_err_t bsp_display_get_tearing_effect_semaphore(SemaphoreHandle_t* semaphore);

/// @brief Start sending pixel data to the display without waiting for the transfer to complete
/// @note Use bsp_display_wait to wait for the transfer to complete, the buffer must stay valid until then.
///       If a previous transfer is still in progress this function blocks until it has completed.
/// @param x_start Start pixel index on the x-axis, included
/// @param y_start Start pixel index on the y-axis, included
/// @param x_end End pixel index on the x-axis, not included
/// @param y_end End pixel index on the y-axis, not included
/// @param buffer Pixel data for the window, tightly packed
/// @return ESP-IDF error code
esp_err_t bsp_display_blit(size_t x_start, size_t y_start, size_t x_end, size_t y_end, const void* buffer);

/// @brief Wait for display flush to be completed, returns immediately if no flush is in progress
/// @param timeout_ms Timeout in milliseconds, UINT32_MAX waits forever
/// @return ESP_OK when the flush completed, ESP_ERR_TIMEOUT on timeout,
///         ESP_ERR_INVALID_STATE when interrupted using bsp_display_interrupt
esp_err_t bsp_display_wait(uint32_t timeout_ms);

/// @brief Returns true if display is busy (flusing)
/// @return boolean, true when display is busy
bool bsp_display_get_busy(void);

/// @brief Interrupt threads waiting on the bsp_display_wait function
/// @return ESP-IDF error code
esp_err_t bsp_display_interrupt(void);

/// @brief Set the refresh mode for all following frames (e-paper displays)
/// @param mode Refresh mode, BSP_DISPLAY_REFRESH_MODE_AUTO is the default
/// @return ESP-IDF error code
///          - ESP_OK if the mode was set
///          - ESP_ERR_INVALID_ARG if the mode is invalid
///          - ESP_ERR_NOT_SUPPORTED if the display has no refresh modes
esp_err_t bsp_display_set_refresh_mode(bsp_display_refresh_mode_t mode);

/// @brief Get the refresh mode set with bsp_display_set_refresh_mode (e-paper displays)
/// @param out_mode Refresh mode output
/// @return ESP-IDF error code
///          - ESP_OK if the mode was read
///          - ESP_ERR_NOT_SUPPORTED if the display has no refresh modes
esp_err_t bsp_display_get_refresh_mode(bsp_display_refresh_mode_t* out_mode);

/// @brief Set the refresh mode for the next frame only (e-paper displays)
/// @details Use this when the whole screen changes, for example BSP_DISPLAY_REFRESH_MODE_FULL when an application
///          starts. The frame after it uses the mode set with bsp_display_set_refresh_mode again. Drivers may keep a
///          stronger pending refresh, such as the full refresh of the first frame after initialization.
/// @param mode Refresh mode
/// @return ESP-IDF error code
///          - ESP_OK if the mode was set
///          - ESP_ERR_INVALID_ARG if the mode is invalid
///          - ESP_ERR_NOT_SUPPORTED if the display has no refresh modes
esp_err_t bsp_display_set_next_refresh_mode(bsp_display_refresh_mode_t mode);

/// @brief Get framebuffer pointer
/// @return ESP-IDF error code
esp_err_t bsp_display_get_framebuffer(uint8_t** out_framebuffer_ptr);

/// @brief Get framebuffer pointer (for multiple framebuffers)
/// @return ESP-IDF error code
esp_err_t bsp_display_get_framebuffer_n(uint8_t buffer, uint8_t** out_framebuffer_ptr);

/// @brief Read the current LCD common voltage calibration value
/// @return ESP-IDF error code
esp_err_t bsp_display_get_vcom(uint8_t* out_vcom);

/// @brief Read the default LCD common voltage calibration value
/// @return ESP-IDF error code
esp_err_t bsp_display_get_vcom_default(uint8_t* out_vcom);

/// @brief Write the LCD common voltage calibration value
/// @return ESP-IDF error code
esp_err_t bsp_display_set_vcom(uint8_t vcom);

#ifdef __cplusplus
}
#endif
