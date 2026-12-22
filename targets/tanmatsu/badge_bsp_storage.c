#include "bsp/input.h"
#include "bsp/storage.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_partition.h"
#include "esp_vfs.h"
#include "esp_vfs_fat.h"
#include "hal/gpio_types.h"
#include "sd_protocol_defs.h"
#include "sd_pwr_ctrl.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sdmmc_cmd.h"

#define MOUNT_POINT_STRING_LENGTH 32

#if defined(CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE) && (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0))
#define SDCARD_WORKAROUND_HOSTED_DOES_SDMMC_HOST_INIT 1
#else
#define SDCARD_WORKAROUND_HOSTED_DOES_SDMMC_HOST_INIT 0
#endif

static char const TAG[] = "sdcard";

// SD card
static sdmmc_card_t*        sd_card       = NULL;
static sd_pwr_ctrl_handle_t sd_pwr_handle = NULL;
static uint8_t*             sd_dma_buf    = NULL;  // 2KB aligned buffer, allocated once and reused
static char                 sd_mount_point[MOUNT_POINT_STRING_LENGTH] = "";
static bool                 sd_failed                                 = false;
static bool                 sd_mounted = false;  // FAT filesystem mounted (sd_card != NULL means initialized)

// Internal FAT filesystem
static wl_handle_t int_wl_handle                              = WL_INVALID_HANDLE;
static char        int_mount_point[MOUNT_POINT_STRING_LENGTH] = "";
static bool        int_mounted = false;  // FAT filesystem mounted (int_wl_handle valid means initialized)

#if SDCARD_WORKAROUND_HOSTED_DOES_SDMMC_HOST_INIT
static esp_err_t sdmmc_host_init_noop(void) {
    return ESP_OK;
}

// The SDMMC ISR services the slot of the last transaction (cur_slot_id). If slot 0 is removed while it
// is still that slot, the next SDIO interrupt from ESP-Hosted dereferences the removed slot and panics.
// Do a harmless CMD52 read (CCCR address 0) on the ESP-Hosted slot first so the ISR points at a live slot.
static esp_err_t sdmmc_host_deinit_slot_hosted(int slot) {
    if (slot != CONFIG_ESP_HOSTED_SDIO_SLOT) {
        sdmmc_command_t cmd = {
            .opcode     = SD_IO_RW_DIRECT,
            .arg        = 0,
            .flags      = SCF_CMD_AC | SCF_RSP_R5,
            // The raw host call doesn't apply a default timeout; 0 would give up before the
            // response arrives and leave it pending for ESP-Hosted's next transaction.
            .timeout_ms = 1000,
        };
        esp_err_t res = sdmmc_host_do_transaction(CONFIG_ESP_HOSTED_SDIO_SLOT, &cmd);
        if (res != ESP_OK) {
            ESP_LOGW(TAG, "Dummy transaction on ESP-Hosted slot failed (%s)", esp_err_to_name(res));
        }
    }
    return sdmmc_host_deinit_slot(slot);
}
#endif

static sd_pwr_ctrl_handle_t initialize_sd_ldo(void) {
    sd_pwr_ctrl_ldo_config_t ldo_config = {
        .ldo_chan_id = 4,
    };
    sd_pwr_ctrl_handle_t pwr_ctrl_handle = NULL;
    esp_err_t            res             = sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &pwr_ctrl_handle);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create a new on-chip LDO power control driver");
        return NULL;
    }
    // Don't set voltage here - let SDMMC driver set it via host.io_voltage (3.3V default)
    return pwr_ctrl_handle;
}

static esp_err_t reset_sd_card(void) {
    if (sd_pwr_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_LOGI(TAG, "Power cycling SD card...");

    // Pull all SDIO bus lines low
    gpio_config_t gpio_cfg = {
        .pin_bit_mask = BIT64(GPIO_NUM_39) | BIT64(GPIO_NUM_40) | BIT64(GPIO_NUM_41) | BIT64(GPIO_NUM_42) |
                        BIT64(GPIO_NUM_43) | BIT64(GPIO_NUM_44),
        .mode         = GPIO_MODE_OUTPUT_OD,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&gpio_cfg);
    gpio_set_level(GPIO_NUM_39, 0);
    gpio_set_level(GPIO_NUM_40, 0);
    gpio_set_level(GPIO_NUM_41, 0);
    gpio_set_level(GPIO_NUM_42, 0);
    gpio_set_level(GPIO_NUM_43, 0);
    gpio_set_level(GPIO_NUM_44, 0);

    // Decrease LDO output voltage to minimum
    sd_pwr_ctrl_set_io_voltage(sd_pwr_handle, 0);
    vTaskDelay(pdMS_TO_TICKS(150));  // Wait 150ms for card to power down

    // Power on the SD card at 3.3V & release GPIOs
    gpio_cfg.mode = GPIO_MODE_INPUT;
    gpio_config(&gpio_cfg);
    sd_pwr_ctrl_set_io_voltage(sd_pwr_handle, 3300);
    vTaskDelay(pdMS_TO_TICKS(150));  // Wait 150ms for card to stabilize
    return ESP_OK;
}

static bool get_sd_inserted(void) {
    bool      sdcard_inserted = false;
    esp_err_t res             = bsp_input_read_action(BSP_INPUT_ACTION_TYPE_SD_CARD, &sdcard_inserted);
    return (res == ESP_OK) && sdcard_inserted;
}

esp_err_t bsp_storage_initialize(void) {
    sd_pwr_handle = initialize_sd_ldo();
    if (sd_pwr_handle == NULL) {
        return ESP_FAIL;
    }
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
            if (get_sd_inserted()) {
                if (sd_failed) {
                    return BSP_STORAGE_STATUS_ERROR;
                }
                if (sd_card == NULL) {
                    return BSP_STORAGE_STATUS_NOT_MOUNTED;
                }
                return sd_mounted ? BSP_STORAGE_STATUS_MOUNTED : BSP_STORAGE_STATUS_INITIALIZED;
            } else {
                return BSP_STORAGE_STATUS_NOT_PRESENT;
            }
            break;
        default:
            break;
    }
    return BSP_STORAGE_STATUS_NOT_SUPPORTED;
}

static void sdcard_call_host_deinit(const sdmmc_host_t* host) {
    if (host->flags & SDMMC_HOST_FLAG_DEINIT_ARG) {
        host->deinit_p(host->slot);
    } else {
        host->deinit();
    }
}

// Power cycle the SD card and prepare the SDMMC host and slot configuration
static esp_err_t sdcard_prepare(sdmmc_host_t* host, sdmmc_slot_config_t* slot_config) {
    ESP_LOGI(TAG, "Initializing SD card");

    // Power cycle the SD card to ensure it's in a known state
    // This prevents issues when the card was left in SDMMC mode from a previous session
    esp_err_t res = reset_sd_card();
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to reset SD card");
        return res;
    }

    if (sd_dma_buf == NULL) {
        ESP_LOGI(TAG, "Allocating SD DMA buffer");
        sd_dma_buf = heap_caps_malloc(512 * 4, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (sd_dma_buf == NULL) {
            ESP_LOGE(TAG, "Failed to allocate DMA buffer for SD card");
            return ESP_ERR_NO_MEM;
        }
    }

    *host                 = (sdmmc_host_t)SDMMC_HOST_DEFAULT();
    host->slot            = SDMMC_HOST_SLOT_0;     // Use SLOT0 for native IOMUX pins
    host->max_freq_khz    = SDMMC_FREQ_HIGHSPEED;  // 40MHz
    host->pwr_ctrl_handle = sd_pwr_handle;
#if SDCARD_WORKAROUND_HOSTED_DOES_SDMMC_HOST_INIT
    // ESP-Hosted already owns the shared SDMMC host controller, so skip init. Don't set
    // host.deinit: it shares a union with deinit_p, which must still release slot 0
    // on unmount (the controller is kept while ESP-Hosted uses it).
    host->init     = &sdmmc_host_init_noop;
    host->deinit_p = &sdmmc_host_deinit_slot_hosted;
#endif
    host->dma_aligned_buffer = sd_dma_buf;

    *slot_config       = (sdmmc_slot_config_t)SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config->clk   = GPIO_NUM_43;
    slot_config->cmd   = GPIO_NUM_44;
    slot_config->d0    = GPIO_NUM_39;
    slot_config->d1    = GPIO_NUM_40;
    slot_config->d2    = GPIO_NUM_41;
    slot_config->d3    = GPIO_NUM_42;
    slot_config->width = 4;  // 4-bit mode

    return ESP_OK;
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
        esp_err_t           res = sdcard_prepare(&host, &slot_config);
        if (res != ESP_OK) {
            sd_failed = true;
            return res;
        }

        sdmmc_card_t* card = malloc(sizeof(sdmmc_card_t));
        if (card == NULL) {
            sd_failed = true;
            return ESP_ERR_NO_MEM;
        }

        res = host.init();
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
    return bsp_storage_mount_advanced(type, mountpoint, 10, false);  // Default to 10 files and no auto-format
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

        esp_vfs_fat_sdmmc_mount_config_t mount_config = {.format_if_mount_failed = format_if_mount_failed,
                                                         .max_files              = max_files,
                                                         .allocation_unit_size   = 16 * 1024};

        sdmmc_host_t        host;
        sdmmc_slot_config_t slot_config;
        esp_err_t           res = sdcard_prepare(&host, &slot_config);
        if (res != ESP_OK) {
            sd_failed = true;
            return res;
        }

        snprintf(sd_mount_point, sizeof(sd_mount_point), "%s", mountpoint);

        res = esp_vfs_fat_sdmmc_mount(sd_mount_point, &host, &slot_config, &mount_config, &sd_card);

        if (res != ESP_OK) {
            if (res == ESP_FAIL) {
                ESP_LOGE(TAG, "Failed to mount SD card filesystem");
            } else {
                ESP_LOGE(TAG, "Failed to initialize the SD card (%s)", esp_err_to_name(res));
            }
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
            // Already unmounted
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
        bsp_storage_status_t status = bsp_storage_get_status(type);
        if (status != BSP_STORAGE_STATUS_MOUNTED) {
            return ESP_ERR_INVALID_STATE;
        }
        return esp_vfs_fat_sdcard_format(sd_mount_point, sd_card);
    }
    return ESP_ERR_NOT_SUPPORTED;
}
