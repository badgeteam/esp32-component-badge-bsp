#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "sd_protocol_types.h"
#include "wear_levelling.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BSP_STORAGE_TYPE_INTERNAL = 0,
    BSP_STORAGE_TYPE_SDCARD   = 1,
} bsp_storage_type_t;

typedef enum {
    BSP_STORAGE_STATUS_NOT_SUPPORTED = 0,  // Not supported by the hardware platform
    BSP_STORAGE_STATUS_NOT_PRESENT   = 1,  // Card not inserted or partition not available
    BSP_STORAGE_STATUS_NOT_MOUNTED   = 2,  // Card present or partition available, but not mounted
    BSP_STORAGE_STATUS_MOUNTED       = 3,  // Card or partition mounted
    BSP_STORAGE_STATUS_ERROR         = 4,  // Card or partition error
    BSP_STORAGE_STATUS_INITIALIZED   = 5,  // Card or partition initialized for raw access, but not mounted
} bsp_storage_status_t;

/// @brief Check if a storage type is supported
/// @return Supported
bool bsp_storage_get_supported(bsp_storage_type_t type);

/// @brief Get the status of a storage type
/// @return Status of the storage type
bsp_storage_status_t bsp_storage_get_status(bsp_storage_type_t type);

/// @brief Initialize a storage device for raw (block level) access without mounting a filesystem
/// @details Unmounts or deinitializes the storage device first if it was mounted or initialized.
///          Use bsp_storage_mount() to mount the filesystem or bsp_storage_unmount() to deinitialize it.
///          Use bsp_storage_get_sdcard_handle() or bsp_storage_get_internal_handle() to access the storage.
/// @return ESP-IDF error code
esp_err_t bsp_storage_initialize_without_mounting(bsp_storage_type_t type);

/// @brief Mount a storage device
/// @return ESP-IDF error code
esp_err_t bsp_storage_mount(bsp_storage_type_t type, const char* mountpoint);

/// @brief Mount a storage device (advanced options)
/// @return ESP-IDF error code
esp_err_t bsp_storage_mount_advanced(bsp_storage_type_t type, const char* mountpoint, int max_files,
                                     bool format_if_mount_failed);

/// @brief Unmount a storage device
/// @return ESP-IDF error code
esp_err_t bsp_storage_unmount(bsp_storage_type_t type);

/// @brief Check if a storage device is mounted
/// @return ESP-IDF error code
esp_err_t bsp_storage_get_mounted(bsp_storage_type_t type, bool* out_mounted);

/// @brief Get the mountpoint of a storage device
/// @return ESP-IDF error code
esp_err_t bsp_storage_get_mountpoint(bsp_storage_type_t type, char* out_mountpoint, size_t max_length);

/// @brief Get the handle of the SD card
/// @details Available while the SD card is initialized (see bsp_storage_initialize_without_mounting()) or mounted.
///          The handle is owned by the BSP and becomes invalid after bsp_storage_unmount(). Do not access the card
///          directly while its filesystem is mounted.
/// @return ESP-IDF error code, ESP_ERR_INVALID_STATE if the SD card is not initialized or mounted
esp_err_t bsp_storage_get_sdcard_handle(sdmmc_card_t** out_card);

/// @brief Get the wear levelling handle of the internal FAT partition
/// @details Available while the internal storage is initialized (see bsp_storage_initialize_without_mounting()) or
///          mounted. The handle is owned by the BSP and becomes invalid after bsp_storage_unmount(). Do not access the
///          partition directly while its filesystem is mounted.
/// @return ESP-IDF error code, ESP_ERR_INVALID_STATE if the internal storage is not initialized or mounted
esp_err_t bsp_storage_get_internal_handle(wl_handle_t* out_handle);

/// @brief Format a storage device
/// @return ESP-IDF error code
esp_err_t bsp_storage_format(bsp_storage_type_t type);

#ifdef __cplusplus
}
#endif
