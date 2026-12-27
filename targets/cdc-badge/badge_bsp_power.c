// Board support package API: CDC badge implementation
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

// Power management with the BQ25895 charger.
//
// cdc_badge_charger_initialize() runs from bsp_device_initialize_custom(), before every other
// subsystem, and writes the charger configuration: the charger otherwise charges the 1200 mAh
// cell with its default 2048 mA. It disables the I2C watchdog of the charger first, so the
// configuration is not reset to the defaults after 40 seconds.
//
// bsp_power_initialize() then starts a task that, every POWER_TASK_INTERVAL_MS and after every
// charger interrupt:
// - checks that the charger still holds the configuration and restores it if not,
// - runs a battery monitor conversion and caches the results for the API functions,
// - reduces the charge current while the board is outside the 10 to 40 degrees C band,
// - sends BSP_INPUT_ACTION_TYPE_PMIC_FAULT input events when charger faults appear and clear.
//
// Automatic D+/D- input source detection is disabled, because it runs on the USB data lines
// that the ESP32-S3 uses. The input current limit is therefore fixed at
// BSP_CHARGER_INPUT_LIMIT_MA.

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "bq25895.h"
#include "bsp/i2c.h"
#include "bsp/input.h"
#include "bsp/power.h"
#include "cdc_badge_hardware.h"
#include "cdc_badge_power.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static char const TAG[] = "BSP: power";

#define POWER_TASK_INTERVAL_MS  5000
#define POWER_TASK_STACK_SIZE   4096
#define POWER_TASK_PRIORITY     4
#define CHARGER_TASK_PRIORITY   5
#define NOTIFY_CHARGER_EVENT    (1 << 0)
#define BATTERY_ABSENT_MAX_MV   2500  // Battery voltage below which a battery counts as absent with input power
#define SHIP_MODE_POWER_DOWN_MS 1000  // Time after BATFET_DIS within which the system loses power

// Registers REG00 to REG07 and the bits of each that hold the configuration of this BSP
#define CONFIG_REGISTER_COUNT 8
static uint8_t const config_masks[CONFIG_REGISTER_COUNT] = {
    [BQ25895_REG_00] = BQ25895_REG00_EN_ILIM | BQ25895_REG00_IINLIM_MASK,
    [BQ25895_REG_02] = BQ25895_REG02_HVDCP_EN | BQ25895_REG02_MAXC_EN | BQ25895_REG02_AUTO_DPDM_EN,
    [BQ25895_REG_03] = BQ25895_REG03_OTG_CONFIG | BQ25895_REG03_CHG_CONFIG | BQ25895_REG03_SYS_MIN_MASK,
    [BQ25895_REG_04] = BQ25895_REG04_ICHG_MASK,
    [BQ25895_REG_06] = BQ25895_REG06_VREG_MASK,
    [BQ25895_REG_07] = BQ25895_REG07_WATCHDOG_MASK,
};

static bq25895_handle_t  charger;
static bool              charger_ready = false;
static SemaphoreHandle_t state_mutex   = NULL;
static TaskHandle_t      power_task    = NULL;

// Configuration, protected by state_mutex
static bool     charging_disabled   = false;
static uint16_t charging_current_ma = BSP_CHARGER_CURRENT_MA;  // Requested through the API
static bool     thermal_derated     = false;
static uint8_t  applied_registers[CONFIG_REGISTER_COUNT];  // REG00 to REG07 after the last configuration

// Battery monitor cache, protected by state_mutex
static bool                 adc_valid = false;
static bq25895_adc_values_t adc_values;

// Interrupt handling, only used by the power task
static bq25895_event_t pending_event;
static bool volatile pending_event_valid   = false;
static portMUX_TYPE     pending_event_lock = portMUX_INITIALIZER_UNLOCKED;
static bool             fault_reported     = false;
static bq25895_status_t previous_status;
static bool             previous_status_valid = false;

// Configuration

static uint16_t effective_charge_current(void) {
    uint16_t current = charging_current_ma;
    if (thermal_derated && current > BSP_CHARGER_CURRENT_DERATED_MA) {
        current = BSP_CHARGER_CURRENT_DERATED_MA;
    }
    return current;
}

// Writes the full configuration to the charger. The caller holds state_mutex.
static esp_err_t charger_apply_config(void) {
    // The watchdog first: the first write starts it, and when it expires the charger resets
    // the charge current to 2048 mA. The charge current second, it is the critical setting.
    ESP_RETURN_ON_ERROR(bq25895_set_watchdog(&charger, BQ25895_WATCHDOG_DISABLED), TAG, "Failed to disable watchdog");
    ESP_RETURN_ON_ERROR(bq25895_set_charge_current(&charger, effective_charge_current()), TAG,
                        "Failed to set charge current");
    ESP_RETURN_ON_ERROR(bq25895_set_charge_voltage(&charger, BSP_CHARGER_VOLTAGE_MV), TAG,
                        "Failed to set charge voltage");
    ESP_RETURN_ON_ERROR(bq25895_set_minimum_system_voltage(&charger, BSP_CHARGER_SYS_MIN_MV), TAG,
                        "Failed to set minimum system voltage");
    // Input source detection would run on the USB data lines of the ESP32-S3, and the high
    // voltage handshakes could raise VBUS above 5 V
    ESP_RETURN_ON_ERROR(bq25895_set_auto_dpdm(&charger, false), TAG, "Failed to disable D+/D- detection");
    ESP_RETURN_ON_ERROR(bq25895_set_hvdcp(&charger, false), TAG, "Failed to disable HVDCP");
    ESP_RETURN_ON_ERROR(bq25895_set_maxcharge(&charger, false), TAG, "Failed to disable MaxCharge");
    ESP_RETURN_ON_ERROR(bq25895_set_ilim_pin_enabled(&charger, true), TAG, "Failed to enable ILIM pin");
    ESP_RETURN_ON_ERROR(bq25895_set_input_current_limit(&charger, BSP_CHARGER_INPUT_LIMIT_MA), TAG,
                        "Failed to set input current limit");
    // The OTG pin is tied low and the board has no boost output capacitance: no boost mode
    ESP_RETURN_ON_ERROR(bq25895_set_otg_enabled(&charger, false), TAG, "Failed to disable OTG");
    ESP_RETURN_ON_ERROR(bq25895_set_charge_enabled(&charger, !charging_disabled), TAG, "Failed to configure charging");
    ESP_RETURN_ON_ERROR(bq25895_read_registers(&charger, BQ25895_REG_00, applied_registers, CONFIG_REGISTER_COUNT), TAG,
                        "Failed to read back configuration");
    return ESP_OK;
}

// Restores the configuration if the charger lost it. The caller holds state_mutex.
static esp_err_t charger_check_config(void) {
    uint8_t registers[CONFIG_REGISTER_COUNT];
    ESP_RETURN_ON_ERROR(bq25895_read_registers(&charger, BQ25895_REG_00, registers, CONFIG_REGISTER_COUNT), TAG,
                        "Failed to read configuration");
    for (uint8_t reg = 0; reg < CONFIG_REGISTER_COUNT; reg++) {
        if ((registers[reg] ^ applied_registers[reg]) & config_masks[reg]) {
            ESP_LOGW(TAG, "Charger register 0x%02X changed (0x%02X, expected 0x%02X), restoring configuration", reg,
                     registers[reg], applied_registers[reg]);
            return charger_apply_config();
        }
    }
    return ESP_OK;
}

// Faults

static bool faults_present(bq25895_faults_t const* faults) {
    // The watchdog fault is not reported: it only means that the charger was in default mode,
    // as after every power-on, and the configuration is restored when it is seen
    return faults->boost || faults->charge != BQ25895_CHARGE_FAULT_NORMAL || faults->battery_ovp ||
           faults->ntc != BQ25895_NTC_FAULT_NORMAL;
}

static void log_faults(char const* prefix, bq25895_faults_t const* faults) {
    ESP_LOGW(TAG, "%s: boost %d, charge %d, battery overvoltage %d, NTC %d", prefix, faults->boost, faults->charge,
             faults->battery_ovp, faults->ntc);
}

esp_err_t cdc_badge_charger_initialize(void) {
    if (state_mutex == NULL) {
        state_mutex = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(state_mutex, ESP_ERR_NO_MEM, TAG, "Failed to create mutex");
    }

    i2c_master_bus_handle_t i2c_bus = NULL;
    ESP_RETURN_ON_ERROR(bsp_i2c_primary_bus_get_handle(&i2c_bus), TAG, "Failed to get I2C bus handle");

    bq25895_config_t config = {
        .i2c_address     = BSP_BQ25895_I2C_ADDRESS,
        .scl_speed_hz    = BSP_I2C_SPEED,
        .interrupt_pin   = BSP_BQ25895_INT_PIN,
        .task_priority   = CHARGER_TASK_PRIORITY,
        .task_stack_size = 4096,
    };
    ESP_RETURN_ON_ERROR(bq25895_initialize(&charger, i2c_bus, &config), TAG, "Failed to initialize BQ25895");

    xSemaphoreTake(state_mutex, portMAX_DELAY);
    esp_err_t res = charger_apply_config();
    xSemaphoreGive(state_mutex);
    if (res != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure the charger: charge current is NOT limited");
        bq25895_deinitialize(&charger);
        return res;
    }

    // Read the fault register twice: the first read returns the faults latched since power-on
    // (including the watchdog fault of default mode), the second read clears that state, so the
    // first interrupt event only reports what happens from now on
    bq25895_faults_t faults;
    if (bq25895_get_faults(&charger, false, &faults) == ESP_OK && faults_present(&faults)) {
        log_faults("Charger faults since power-on", &faults);
    }
    bq25895_get_faults(&charger, false, &faults);

    charger_ready = true;
    ESP_LOGI(TAG, "Charger configured: %u mA charge current, %u mV charge voltage, %u mA input limit",
             BSP_CHARGER_CURRENT_MA, BSP_CHARGER_VOLTAGE_MV, BSP_CHARGER_INPUT_LIMIT_MA);
    return ESP_OK;
}

// Battery monitor

// Runs a conversion and updates the cache and the thermal derating
static esp_err_t power_measure(void) {
    bq25895_adc_values_t values;
    ESP_RETURN_ON_ERROR(bq25895_adc_measure(&charger, &values), TAG, "Failed to measure");

    bq25895_status_t status;
    ESP_RETURN_ON_ERROR(bq25895_get_status(&charger, &status), TAG, "Failed to read status");

    xSemaphoreTake(state_mutex, portMAX_DELAY);
    adc_values = values;
    adc_valid  = true;

    // The temperature only matters while charging is possible
    esp_err_t res = ESP_OK;
    if (status.power_good) {
        bool     derated = thermal_derated;
        uint32_t ts      = values.ts_milli_percent;
        if (!derated && (ts <= BSP_CHARGER_TS_WARM_ENTER || ts >= BSP_CHARGER_TS_COLD_ENTER)) {
            derated = true;
        } else if (derated && ts >= BSP_CHARGER_TS_WARM_LEAVE && ts <= BSP_CHARGER_TS_COLD_LEAVE) {
            derated = false;
        }
        if (derated != thermal_derated) {
            thermal_derated = derated;
            ESP_LOGI(TAG,
                     "Board temperature %s the charging band (TS %" PRIu32 ".%03" PRIu32 " %%), charge current %u mA",
                     derated ? "outside" : "within", ts / 1000, ts % 1000, effective_charge_current());
            res = charger_apply_config();
        }
    }
    xSemaphoreGive(state_mutex);
    return res;
}

static esp_err_t power_get_adc_values(bq25895_adc_values_t* out_values) {
    ESP_RETURN_ON_FALSE(charger_ready, ESP_ERR_INVALID_STATE, TAG, "Charger not initialized");
    xSemaphoreTake(state_mutex, portMAX_DELAY);
    bool valid = adc_valid;
    xSemaphoreGive(state_mutex);
    if (!valid) {
        ESP_RETURN_ON_ERROR(power_measure(), TAG, "Failed to measure");
    }
    xSemaphoreTake(state_mutex, portMAX_DELAY);
    *out_values = adc_values;
    xSemaphoreGive(state_mutex);
    return ESP_OK;
}

// Interrupt handling

static void send_fault_event(bool state) {
    bsp_input_event_t event = {
        .type              = INPUT_EVENT_TYPE_ACTION,
        .args_action.type  = BSP_INPUT_ACTION_TYPE_PMIC_FAULT,
        .args_action.state = state,
    };
    bsp_input_inject_event(&event);
}

static void charger_event_callback(bq25895_handle_t* handle, bq25895_event_t const* event, void* user_data) {
    (void)handle;
    (void)user_data;
    taskENTER_CRITICAL(&pending_event_lock);
    if (pending_event_valid) {
        // Keep the latched faults of an event that was not handled yet
        bq25895_faults_t latched                  = pending_event.faults_latched;
        pending_event                             = *event;
        pending_event.faults_latched.watchdog    |= latched.watchdog;
        pending_event.faults_latched.boost       |= latched.boost;
        pending_event.faults_latched.battery_ovp |= latched.battery_ovp;
        if (pending_event.faults_latched.charge == BQ25895_CHARGE_FAULT_NORMAL) {
            pending_event.faults_latched.charge = latched.charge;
        }
        if (pending_event.faults_latched.ntc == BQ25895_NTC_FAULT_NORMAL) {
            pending_event.faults_latched.ntc = latched.ntc;
        }
    } else {
        pending_event = *event;
    }
    pending_event_valid = true;
    taskEXIT_CRITICAL(&pending_event_lock);
    if (power_task != NULL) {
        xTaskNotify(power_task, NOTIFY_CHARGER_EVENT, eSetBits);
    }
}

static void handle_charger_event(void) {
    bq25895_event_t event;
    taskENTER_CRITICAL(&pending_event_lock);
    bool valid          = pending_event_valid;
    event               = pending_event;
    pending_event_valid = false;
    taskEXIT_CRITICAL(&pending_event_lock);
    if (!valid) {
        return;
    }

    if (event.faults_latched.watchdog || event.faults.watchdog) {
        ESP_LOGW(TAG, "Charger watchdog expired, restoring configuration");
        xSemaphoreTake(state_mutex, portMAX_DELAY);
        charger_apply_config();
        xSemaphoreGive(state_mutex);
    }

    bool latched = faults_present(&event.faults_latched);
    bool present = faults_present(&event.faults);
    if (latched && !present) {
        log_faults("Charger fault (cleared)", &event.faults_latched);
    } else if (present) {
        log_faults("Charger fault", &event.faults);
    }
    if ((latched || present) && !fault_reported) {
        send_fault_event(true);
        fault_reported = true;
    }
    if (!present && fault_reported) {
        send_fault_event(false);
        fault_reported = false;
    }

    bq25895_status_t const* status = &event.status;
    if (!previous_status_valid || status->power_good != previous_status.power_good ||
        status->charge_status != previous_status.charge_status) {
        static char const* const charge_status_names[] = {"not charging", "pre-charge", "fast charge", "charged"};
        ESP_LOGI(TAG, "Input power %s, %s", status->power_good ? "present" : "absent",
                 charge_status_names[status->charge_status & 3]);
    }
    previous_status       = *status;
    previous_status_valid = true;
}

static void power_task_entry(void* parameters) {
    (void)parameters;
    while (true) {
        uint32_t notifications = 0;
        xTaskNotifyWait(0, UINT32_MAX, &notifications, pdMS_TO_TICKS(POWER_TASK_INTERVAL_MS));
        if (notifications & NOTIFY_CHARGER_EVENT) {
            handle_charger_event();
        }
        xSemaphoreTake(state_mutex, portMAX_DELAY);
        charger_check_config();
        xSemaphoreGive(state_mutex);
        if (fault_reported) {
            // A fault that clears does not always cause an interrupt
            bq25895_faults_t faults;
            if (bq25895_get_faults(&charger, true, &faults) == ESP_OK && !faults_present(&faults)) {
                ESP_LOGI(TAG, "Charger faults cleared");
                send_fault_event(false);
                fault_reported = false;
            }
        }
        power_measure();
    }
}

// BSP API

esp_err_t bsp_power_initialize(void) {
    ESP_RETURN_ON_FALSE(charger_ready, ESP_ERR_INVALID_STATE, TAG, "Charger not initialized");
    if (power_task == NULL) {
        ESP_RETURN_ON_FALSE(xTaskCreate(power_task_entry, "bsp_power", POWER_TASK_STACK_SIZE, NULL, POWER_TASK_PRIORITY,
                                        &power_task) == pdPASS,
                            ESP_ERR_NO_MEM, TAG, "Failed to create power task");
        // Also reads the current status and faults once, which clears faults latched before boot
        ESP_RETURN_ON_ERROR(bq25895_set_interrupt_callback(&charger, charger_event_callback, NULL), TAG,
                            "Failed to set charger callback");
    }
    return ESP_OK;
}

esp_err_t bsp_power_get_battery_information(bsp_power_battery_information_t* out_information) {
    ESP_RETURN_ON_FALSE(out_information, ESP_ERR_INVALID_ARG, TAG, "Information output argument is NULL");

    bq25895_adc_values_t values;
    ESP_RETURN_ON_ERROR(power_get_adc_values(&values), TAG, "Failed to get battery monitor values");
    bq25895_status_t status;
    ESP_RETURN_ON_ERROR(bq25895_get_status(&charger, &status), TAG, "Failed to read charger status");

    xSemaphoreTake(state_mutex, portMAX_DELAY);
    bool     disabled = charging_disabled;
    uint16_t current  = effective_charge_current();
    xSemaphoreGive(state_mutex);

    // The battery monitor has no fuel gauge: estimate the remaining capacity from the voltage
    static double const curve_v[] = {3.30, 3.40, 3.50, 3.60, 3.70, 3.80, 3.90, 4.00, 4.05};
    static double const curve_p[] = {0.0, 10.0, 22.0, 36.0, 51.0, 67.0, 81.0, 93.0, 100.0};
    static int const    curve_len = sizeof(curve_v) / sizeof(curve_v[0]);

    double voltage    = (double)values.battery_voltage_mv / 1000.0;
    double percentage = 0.0;
    if (voltage >= curve_v[curve_len - 1]) {
        percentage = 100.0;
    } else if (voltage > curve_v[0]) {
        for (int i = 1; i < curve_len; i++) {
            if (voltage <= curve_v[i]) {
                double t   = (voltage - curve_v[i - 1]) / (curve_v[i] - curve_v[i - 1]);
                percentage = curve_p[i - 1] + t * (curve_p[i] - curve_p[i - 1]);
                break;
            }
        }
    }

    // The charger can not detect a battery. Without input power the badge runs from the battery;
    // with input power a battery voltage near the bottom of the ADC range means no battery.
    bool battery_available = !status.power_good || values.battery_voltage_mv >= BATTERY_ABSENT_MAX_MV;

    out_information->type                     = "LiPo";
    out_information->power_supply_available   = status.power_good;
    out_information->battery_available        = battery_available;
    out_information->charging_disabled        = disabled;
    out_information->battery_charging         = status.charge_status == BQ25895_CHARGE_STATUS_PRE_CHARGE ||
                                                status.charge_status == BQ25895_CHARGE_STATUS_FAST_CHARGE;
    out_information->maximum_charging_current = disabled ? 0 : current;
    out_information->current_charging_current = values.charge_current_ma;
    out_information->voltage                  = values.battery_voltage_mv;
    out_information->charging_target_voltage  = BSP_CHARGER_VOLTAGE_MV;
    out_information->remaining_percentage     = battery_available ? percentage : 0.0;
    return ESP_OK;
}

esp_err_t bsp_power_get_battery_voltage(uint16_t* out_millivolt) {
    ESP_RETURN_ON_FALSE(out_millivolt, ESP_ERR_INVALID_ARG, TAG, "Millivolt output argument is NULL");
    bq25895_adc_values_t values;
    ESP_RETURN_ON_ERROR(power_get_adc_values(&values), TAG, "Failed to get battery monitor values");
    *out_millivolt = values.battery_voltage_mv;
    return ESP_OK;
}

esp_err_t bsp_power_get_system_voltage(uint16_t* out_millivolt) {
    ESP_RETURN_ON_FALSE(out_millivolt, ESP_ERR_INVALID_ARG, TAG, "Millivolt output argument is NULL");
    bq25895_adc_values_t values;
    ESP_RETURN_ON_ERROR(power_get_adc_values(&values), TAG, "Failed to get battery monitor values");
    *out_millivolt = values.system_voltage_mv;
    return ESP_OK;
}

esp_err_t bsp_power_get_input_voltage(uint16_t* out_millivolt) {
    ESP_RETURN_ON_FALSE(out_millivolt, ESP_ERR_INVALID_ARG, TAG, "Millivolt output argument is NULL");
    bq25895_adc_values_t values;
    ESP_RETURN_ON_ERROR(power_get_adc_values(&values), TAG, "Failed to get battery monitor values");
    // The VBUS conversion is not valid without input power
    *out_millivolt = values.vbus_good ? values.vbus_voltage_mv : 0;
    return ESP_OK;
}

esp_err_t bsp_power_get_charging_configuration(bool* out_disabled, uint16_t* out_current) {
    ESP_RETURN_ON_FALSE(charger_ready, ESP_ERR_INVALID_STATE, TAG, "Charger not initialized");
    xSemaphoreTake(state_mutex, portMAX_DELAY);
    if (out_disabled) {
        *out_disabled = charging_disabled;
    }
    if (out_current) {
        *out_current = charging_current_ma;
    }
    xSemaphoreGive(state_mutex);
    return ESP_OK;
}

esp_err_t bsp_power_configure_charging(bool disable, uint16_t current) {
    ESP_RETURN_ON_FALSE(charger_ready, ESP_ERR_INVALID_STATE, TAG, "Charger not initialized");
    if (current > BSP_CHARGER_CURRENT_MA) {
        ESP_LOGW(TAG, "Charge current %u mA limited to %u mA for the battery of the badge", current,
                 BSP_CHARGER_CURRENT_MA);
        current = BSP_CHARGER_CURRENT_MA;
    }
    xSemaphoreTake(state_mutex, portMAX_DELAY);
    charging_disabled   = disable;
    charging_current_ma = current;
    esp_err_t res       = charger_apply_config();
    xSemaphoreGive(state_mutex);
    return res;
}

esp_err_t bsp_power_off(bool enable_alarm_wakeup) {
    // The board has no RTC that could wake it
    ESP_RETURN_ON_FALSE(!enable_alarm_wakeup, ESP_ERR_NOT_SUPPORTED, TAG, "Alarm wakeup is not supported");
    ESP_RETURN_ON_FALSE(charger_ready, ESP_ERR_INVALID_STATE, TAG, "Charger not initialized");

    bq25895_status_t status;
    ESP_RETURN_ON_ERROR(bq25895_get_status(&charger, &status), TAG, "Failed to read charger status");

    if (!status.power_good) {
        // Ship mode: the charger disconnects the battery and the badge loses power. Holding the
        // power on (QON) button or connecting input power turns it on again.
        ESP_LOGI(TAG, "Entering ship mode");
        ESP_RETURN_ON_ERROR(bq25895_enter_ship_mode(&charger, false), TAG, "Failed to enter ship mode");
        vTaskDelay(pdMS_TO_TICKS(SHIP_MODE_POWER_DOWN_MS));
        // Still running: input power was connected in the meantime. Allow charging again and
        // continue as with input power.
        ESP_LOGW(TAG, "Still powered after entering ship mode");
        ESP_RETURN_ON_ERROR(bq25895_exit_ship_mode(&charger), TAG, "Failed to exit ship mode");
    }

    // With input power ship mode would not remove power, and would stop charging. Sleep instead,
    // so the battery keeps charging, until a key of the keypad is pressed. The keypad interrupt
    // is used instead of the FLASH button, which is a strapping pin.
    ESP_LOGI(TAG, "Input power present, entering deep sleep until a key is pressed");
    ESP_RETURN_ON_ERROR(esp_sleep_enable_ext0_wakeup(BSP_TCA9535_INT_PIN, 0), TAG, "Failed to configure wakeup");
    esp_deep_sleep_start();
    return ESP_FAIL;  // Not reached
}
