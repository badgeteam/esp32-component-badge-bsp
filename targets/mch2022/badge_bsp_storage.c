// Board support package API: MCH2022 implementation
// SPDX-FileCopyrightText: 2025 Nicolai Electronics
// SPDX-License-Identifier: MIT

#include <string.h>
#include "bsp/storage.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_vfs_fat.h"
#include "mch2022_hardware.h"
#include "sdmmc_cmd.h"

#define MOUNT_POINT_STRING_LENGTH 32

static char const TAG[] = "BSP: storage";

// SD card
static sdmmc_card_t* sd_card                                   = NULL;
static char          sd_mount_point[MOUNT_POINT_STRING_LENGTH] = "";
static bool          sd_failed                                 = false;
static bool          sd_mounted = false;  // FAT filesystem mounted (sd_card != NULL means initialized)

// Internal FAT filesystem
static wl_handle_t int_wl_handle                              = WL_INVALID_HANDLE;
static char        int_mount_point[MOUNT_POINT_STRING_LENGTH] = "";
static bool        int_mounted = false;  // FAT filesystem mounted (int_wl_handle valid means initialized)

esp_err_t bsp_storage_initialize(void) {
    gpio_config_t power_pin_conf = {
        .pin_bit_mask = BIT64(BSP_SDCARD_LED_POWER_PIN),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = 0,
        .pull_down_en = 0,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&power_pin_conf);
    gpio_set_level(BSP_SDCARD_LED_POWER_PIN, true);
    return ESP_OK;
}

bool bsp_storage_get_supported(bsp_storage_type_t type) {
    switch (type) {
        case BSP_STORAGE_TYPE_INTERNAL:
        case BSP_STORAGE_TYPE_SDCARD:
            return true;
        default:
            return false;
    }
}

bsp_storage_status_t bsp_storage_get_status(bsp_storage_type_t type) {
    switch (type) {
        case BSP_STORAGE_TYPE_INTERNAL:
            if (int_wl_handle == WL_INVALID_HANDLE) {
                return BSP_STORAGE_STATUS_NOT_MOUNTED;
            }
            return int_mounted ? BSP_STORAGE_STATUS_MOUNTED : BSP_STORAGE_STATUS_INITIALIZED;
        case BSP_STORAGE_TYPE_SDCARD:
            if (sd_card != NULL) {
                return sd_mounted ? BSP_STORAGE_STATUS_MOUNTED : BSP_STORAGE_STATUS_INITIALIZED;
            }
            return sd_failed ? BSP_STORAGE_STATUS_ERROR : BSP_STORAGE_STATUS_NOT_MOUNTED;
        default:
            return BSP_STORAGE_STATUS_NOT_SUPPORTED;
    }
}

static void sdcard_call_host_deinit(const sdmmc_host_t* host) {
    if (host->flags & SDMMC_HOST_FLAG_DEINIT_ARG) {
        host->deinit_p(host->slot);
    } else {
        host->deinit();
    }
}

// Power on the SD card, configure the bus pins and prepare the SDMMC host and slot configuration
static void sdcard_prepare(sdmmc_host_t* host, sdmmc_slot_config_t* slot_config) {
    gpio_set_level(BSP_SDCARD_LED_POWER_PIN, true);

    // The SD bus only has a single data line connected (D1/D2/D3 are
    // repurposed as I2S pins), so pull-ups on CMD/CLK/D0 must be
    // enabled in software: the board has no pull-up resistors for them.
    gpio_config_t bus_pin_conf = {
        .pin_bit_mask = BIT64(BSP_SDCARD_CLK_PIN) | BIT64(BSP_SDCARD_CMD_PIN) | BIT64(BSP_SDCARD_D0_PIN),
        .mode         = GPIO_MODE_INPUT_OUTPUT_OD,
        .pull_up_en   = 1,
        .pull_down_en = 0,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&bus_pin_conf);
    gpio_set_level(BSP_SDCARD_CLK_PIN, 1);
    gpio_set_level(BSP_SDCARD_CMD_PIN, 1);
    gpio_set_level(BSP_SDCARD_D0_PIN, 1);

    // 1-bit mode only. Keep SDMMC_HOST_FLAG_DEINIT_ARG: the default host config uses deinit_p(slot), which shares
    // a union with deinit(), so dropping the flag would make the host deinit get called without a slot argument.
    *host       = (sdmmc_host_t)SDMMC_HOST_DEFAULT();
    host->flags = SDMMC_HOST_FLAG_1BIT | (host->flags & SDMMC_HOST_FLAG_DEINIT_ARG);

    *slot_config       = (sdmmc_slot_config_t)SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config->clk   = BSP_SDCARD_CLK_PIN;
    slot_config->cmd   = BSP_SDCARD_CMD_PIN;
    slot_config->d0    = BSP_SDCARD_D0_PIN;
    slot_config->width = 1;
}

esp_err_t bsp_storage_initialize_without_mounting(bsp_storage_type_t type) {
    if (type == BSP_STORAGE_TYPE_INTERNAL) {
        if (int_wl_handle != WL_INVALID_HANDLE) {
            esp_err_t res = bsp_storage_unmount(BSP_STORAGE_TYPE_INTERNAL);
            if (res != ESP_OK) {
                return res;
            }
        }

        const esp_partition_t* partition =
            esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "locfd");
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

    if (type == BSP_STORAGE_TYPE_SDCARD) {
        sd_failed = false;
        if (sd_card) {
            esp_err_t res = bsp_storage_unmount(BSP_STORAGE_TYPE_SDCARD);
            if (res != ESP_OK) {
                return res;
            }
        }

        sdmmc_host_t        host;
        sdmmc_slot_config_t slot_config;
        sdcard_prepare(&host, &slot_config);

        sdmmc_card_t* card = malloc(sizeof(sdmmc_card_t));
        if (card == NULL) {
            sd_failed = true;
            return ESP_ERR_NO_MEM;
        }

        esp_err_t res = host.init();
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "SDMMC host init failed: %s", esp_err_to_name(res));
            free(card);
            sd_failed = true;
            return res;
        }

        res = sdmmc_host_init_slot(host.slot, &slot_config);
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "SDMMC slot init failed: %s", esp_err_to_name(res));
            sdcard_call_host_deinit(&host);
            free(card);
            sd_failed = true;
            return res;
        }

        res = sdmmc_card_init(&host, card);
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "SD card init failed: %s", esp_err_to_name(res));
            sdcard_call_host_deinit(&host);
            free(card);
            sd_failed = true;
            return res;
        }

        sd_card    = card;
        sd_mounted = false;
        ESP_LOGI(TAG, "SD card initialized (not mounted)");
        return ESP_OK;
    }

    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_storage_mount(bsp_storage_type_t type, const char* mountpoint) {
    return bsp_storage_mount_advanced(type, mountpoint, 5, false);
}

esp_err_t bsp_storage_mount_advanced(bsp_storage_type_t type, const char* mountpoint, int max_files,
                                     bool format_if_mount_failed) {
    if (mountpoint == NULL || strlen(mountpoint) >= MOUNT_POINT_STRING_LENGTH) {
        ESP_LOGE(TAG, "Invalid mount point");
        return ESP_ERR_INVALID_ARG;
    }

    if (type == BSP_STORAGE_TYPE_INTERNAL) {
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

        esp_err_t res = esp_vfs_fat_spiflash_mount_rw_wl(int_mount_point, "locfd", &mount_config, &int_wl_handle);
        if (res != ESP_OK) {
            ESP_LOGE(TAG, "Failed to mount internal FAT filesystem: %s", esp_err_to_name(res));
            int_wl_handle = WL_INVALID_HANDLE;
            return res;
        }

        int_mounted = true;
        ESP_LOGI(TAG, "Mounted internal FAT filesystem at '%s'", int_mount_point);

        return ESP_OK;
    }

    if (type == BSP_STORAGE_TYPE_SDCARD) {
        sd_failed = false;
        if (sd_card) {
            esp_err_t res = bsp_storage_unmount(BSP_STORAGE_TYPE_SDCARD);
            if (res != ESP_OK) {
                return res;
            }
        }

        sdmmc_host_t        host;
        sdmmc_slot_config_t slot_config;
        sdcard_prepare(&host, &slot_config);

        esp_vfs_fat_sdmmc_mount_config_t mount_config = {
            .format_if_mount_failed = format_if_mount_failed,
            .max_files              = max_files,
            .allocation_unit_size   = 16 * 1024,
        };

        snprintf(sd_mount_point, sizeof(sd_mount_point), "%s", mountpoint);

        esp_err_t res = esp_vfs_fat_sdmmc_mount(sd_mount_point, &host, &slot_config, &mount_config, &sd_card);
        if (res != ESP_OK) {
            if (res == ESP_FAIL) {
                ESP_LOGE(TAG, "Failed to mount the SD card filesystem");
            } else {
                ESP_LOGE(TAG, "Failed to initialize the SD card (%s)", esp_err_to_name(res));
            }
            sd_card   = NULL;
            sd_failed = true;
            return res;
        }

        sd_mounted = true;
        ESP_LOGI(TAG, "Mounted SD at '%s'", sd_mount_point);

        return ESP_OK;
    }

    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_storage_unmount(bsp_storage_type_t type) {
    if (type == BSP_STORAGE_TYPE_INTERNAL) {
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
    if (type == BSP_STORAGE_TYPE_SDCARD) {
        if (sd_card == NULL) {
            ESP_LOGI(TAG, "Already unmounted");
            return ESP_OK;
        }
        if (sd_mounted) {
            // Unmounts the filesystem, deinitializes the SDMMC host and frees the card
            esp_err_t res = esp_vfs_fat_sdcard_unmount(sd_mount_point, sd_card);
            if (res != ESP_OK) {
                ESP_LOGE(TAG, "SD card unmount returned error: %s", esp_err_to_name(res));
                return res;
            }
            ESP_LOGI(TAG, "SD card unmounted");
        } else {
            // Initialized without mounting: only deinitialize the SDMMC host and free the card
            sdcard_call_host_deinit(&sd_card->host);
            free(sd_card);
            ESP_LOGI(TAG, "SD card deinitialized");
        }
        sd_card    = NULL;
        sd_mounted = false;
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_storage_get_mounted(bsp_storage_type_t type, bool* out_mounted) {
    if (out_mounted == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (type == BSP_STORAGE_TYPE_INTERNAL) {
        *out_mounted = (int_wl_handle != WL_INVALID_HANDLE) && int_mounted;
        return ESP_OK;
    }
    if (type == BSP_STORAGE_TYPE_SDCARD) {
        *out_mounted = (sd_card != NULL) && sd_mounted;
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_storage_get_mountpoint(bsp_storage_type_t type, char* out_mountpoint, size_t max_length) {
    if (out_mountpoint == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (type == BSP_STORAGE_TYPE_INTERNAL) {
        snprintf(out_mountpoint, max_length, "%s", int_mount_point);
        return ESP_OK;
    }
    if (type == BSP_STORAGE_TYPE_SDCARD) {
        snprintf(out_mountpoint, max_length, "%s", sd_mount_point);
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t bsp_storage_get_sdcard_handle(sdmmc_card_t** out_card) {
    if (out_card == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (sd_card == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    *out_card = sd_card;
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
    if (type == BSP_STORAGE_TYPE_INTERNAL) {
        if (int_wl_handle == WL_INVALID_HANDLE || !int_mounted) {
            return ESP_ERR_INVALID_STATE;
        }
        return esp_vfs_fat_spiflash_format_rw_wl(int_mount_point, "locfd");
    }
    if (type == BSP_STORAGE_TYPE_SDCARD) {
        if (sd_card == NULL || !sd_mounted) {
            return ESP_ERR_INVALID_STATE;
        }
        return esp_vfs_fat_sdcard_format(sd_mount_point, sd_card);
    }
    return ESP_ERR_NOT_SUPPORTED;
}
