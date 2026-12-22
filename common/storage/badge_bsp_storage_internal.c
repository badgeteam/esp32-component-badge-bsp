// Board support package API: generic storage implementation
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

// Used for every target that has no badge_bsp_storage.c of its own (see CMakeLists.txt).
// Supports the internal FAT filesystem (wear levelled "locfd" data partition) only.

#include <string.h>
#include "bsp/storage.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_vfs_fat.h"

#define MOUNT_POINT_STRING_LENGTH 32
#define INTERNAL_PARTITION_LABEL  "locfd"

static char const TAG[] = "BSP: storage";

// Internal FAT filesystem
static wl_handle_t int_wl_handle                              = WL_INVALID_HANDLE;
static char        int_mount_point[MOUNT_POINT_STRING_LENGTH] = "";
static bool        int_mounted = false;  // FAT filesystem mounted (int_wl_handle valid means initialized)

esp_err_t bsp_storage_initialize(void) {
    return ESP_OK;
}

static esp_partition_t const* find_internal_partition(void) {
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, INTERNAL_PARTITION_LABEL);
}

bool bsp_storage_get_supported(bsp_storage_type_t type) {
    // Internal storage is only available if the partition table contains the internal FAT partition
    return (type == BSP_STORAGE_TYPE_INTERNAL) && (find_internal_partition() != NULL);
}

bsp_storage_status_t bsp_storage_get_status(bsp_storage_type_t type) {
    if (type != BSP_STORAGE_TYPE_INTERNAL) {
        return BSP_STORAGE_STATUS_NOT_SUPPORTED;
    }
    if (int_wl_handle == WL_INVALID_HANDLE) {
        return (find_internal_partition() != NULL) ? BSP_STORAGE_STATUS_NOT_MOUNTED : BSP_STORAGE_STATUS_NOT_PRESENT;
    }
    return int_mounted ? BSP_STORAGE_STATUS_MOUNTED : BSP_STORAGE_STATUS_INITIALIZED;
}

esp_err_t bsp_storage_initialize_without_mounting(bsp_storage_type_t type) {
    if (type != BSP_STORAGE_TYPE_INTERNAL) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (int_wl_handle != WL_INVALID_HANDLE) {
        esp_err_t res = bsp_storage_unmount(BSP_STORAGE_TYPE_INTERNAL);
        if (res != ESP_OK) {
            return res;
        }
    }

    const esp_partition_t* partition = find_internal_partition();
    if (partition == NULL) {
        ESP_LOGE(TAG, "Internal FAT partition not found");
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t res = wl_mount(partition, &int_wl_handle);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize wear levelling on internal FAT partition: %s", esp_err_to_name(res));
        int_wl_handle = WL_INVALID_HANDLE;
        return res;
    }

    int_mounted = false;
    ESP_LOGI(TAG, "Internal FAT partition initialized (not mounted)");
    return ESP_OK;
}

esp_err_t bsp_storage_mount(bsp_storage_type_t type, const char* mountpoint) {
    return bsp_storage_mount_advanced(type, mountpoint, 5, false);
}

esp_err_t bsp_storage_mount_advanced(bsp_storage_type_t type, const char* mountpoint, int max_files,
                                     bool format_if_mount_failed) {
    if (type != BSP_STORAGE_TYPE_INTERNAL) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (mountpoint == NULL || strlen(mountpoint) >= MOUNT_POINT_STRING_LENGTH) {
        ESP_LOGE(TAG, "Invalid mount point");
        return ESP_ERR_INVALID_ARG;
    }

    if (int_wl_handle != WL_INVALID_HANDLE) {
        esp_err_t res = bsp_storage_unmount(BSP_STORAGE_TYPE_INTERNAL);
        if (res != ESP_OK) {
            return res;
        }
    }

    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed   = format_if_mount_failed,
        .max_files                = max_files,
        .allocation_unit_size     = CONFIG_WL_SECTOR_SIZE,
        .disk_status_check_enable = false,
        .use_one_fat              = false,
    };

    snprintf(int_mount_point, sizeof(int_mount_point), "%s", mountpoint);

    esp_err_t res =
        esp_vfs_fat_spiflash_mount_rw_wl(int_mount_point, INTERNAL_PARTITION_LABEL, &mount_config, &int_wl_handle);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to mount internal FAT filesystem: %s", esp_err_to_name(res));
        int_wl_handle = WL_INVALID_HANDLE;
        return res;
    }

    int_mounted = true;
    ESP_LOGI(TAG, "Mounted internal FAT filesystem at '%s'", int_mount_point);
    return ESP_OK;
}

esp_err_t bsp_storage_unmount(bsp_storage_type_t type) {
    if (type != BSP_STORAGE_TYPE_INTERNAL) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (int_wl_handle == WL_INVALID_HANDLE) {
        ESP_LOGI(TAG, "Already unmounted");
        return ESP_OK;
    }

    if (int_mounted) {
        // Unmounts the filesystem and the wear levelling layer
        esp_err_t res = esp_vfs_fat_spiflash_unmount_rw_wl(int_mount_point, int_wl_handle);
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Internal FAT unmount returned error: %s", esp_err_to_name(res));
            return res;
        }
        ESP_LOGI(TAG, "Internal FAT filesystem unmounted");
    } else {
        // Initialized without mounting: only unmount the wear levelling layer
        esp_err_t res = wl_unmount(int_wl_handle);
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Internal FAT wear levelling unmount returned error: %s", esp_err_to_name(res));
            return res;
        }
        ESP_LOGI(TAG, "Internal FAT partition deinitialized");
    }

    int_wl_handle = WL_INVALID_HANDLE;
    int_mounted   = false;
    return ESP_OK;
}

esp_err_t bsp_storage_get_mounted(bsp_storage_type_t type, bool* out_mounted) {
    if (out_mounted == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (type != BSP_STORAGE_TYPE_INTERNAL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    *out_mounted = (int_wl_handle != WL_INVALID_HANDLE) && int_mounted;
    return ESP_OK;
}

esp_err_t bsp_storage_get_mountpoint(bsp_storage_type_t type, char* out_mountpoint, size_t max_length) {
    if (out_mountpoint == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (type != BSP_STORAGE_TYPE_INTERNAL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    snprintf(out_mountpoint, max_length, "%s", int_mount_point);
    return ESP_OK;
}

esp_err_t bsp_storage_get_internal_handle(wl_handle_t* out_handle) {
    if (out_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (int_wl_handle == WL_INVALID_HANDLE) {
        return ESP_ERR_INVALID_STATE;
    }
    *out_handle = int_wl_handle;
    return ESP_OK;
}

esp_err_t bsp_storage_format(bsp_storage_type_t type) {
    if (type != BSP_STORAGE_TYPE_INTERNAL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (int_wl_handle == WL_INVALID_HANDLE || !int_mounted) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_vfs_fat_spiflash_format_rw_wl(int_mount_point, INTERNAL_PARTITION_LABEL);
}
