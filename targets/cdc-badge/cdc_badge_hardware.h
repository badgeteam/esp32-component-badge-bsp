// Board support package: RIAT CDC badge (hardware v1.0 / v1.1) pin definitions
// SPDX-FileCopyrightText: 2026 Nicolai Electronics
// SPDX-License-Identifier: MIT

// Pin assignments are taken from the KiCad schematic of the CDC badge
// (https://github.com/riatlabs/cdc-badge, cdc-badge/cdc-badge.kicad_sch).
//
// The BQ25895 charger defaults to a 2048 mA fast charge current, which exceeds the
// rating of the 1200 mAh LiPo battery supplied with the badge. badge_bsp_power.c
// configures the charger at every boot, before any other subsystem, and restores the
// configuration when the charger loses it.

#pragma once

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_common.h"

// Internal I2C bus (BQ25895 charger and TCA9535 IO expander, also on RPi header pins 27/28)
#define BSP_I2C_BUS     0
#define BSP_I2C_SDA_PIN GPIO_NUM_17
#define BSP_I2C_SCL_PIN GPIO_NUM_18
#define BSP_I2C_SPEED   100000  // 100 kHz, the bus is designed for standard mode

// External I2C bus (SAO port, RPi header pins 3/5), 10k external pull-ups
#define BSP_EXT_I2C_BUS     1
#define BSP_EXT_I2C_SDA_PIN GPIO_NUM_47
#define BSP_EXT_I2C_SCL_PIN GPIO_NUM_48

// TCA9535 IO expander (keypad)
#define BSP_TCA9535_I2C_ADDRESS 0x20
#define BSP_TCA9535_INT_PIN     GPIO_NUM_1  // Open drain, active low, 10k external pull-up

// TCA9535 port bits (port 0 = bit 0..7, port 1 = bit 8..15), keys are active low
#define BSP_TCA9535_BIT_KEY_0   0
#define BSP_TCA9535_BIT_KEY_1   1
#define BSP_TCA9535_BIT_KEY_2   2
#define BSP_TCA9535_BIT_KEY_3   3
#define BSP_TCA9535_BIT_KEY_4   4
#define BSP_TCA9535_BIT_KEY_5   5
#define BSP_TCA9535_BIT_KEY_6   6
#define BSP_TCA9535_BIT_KEY_7   7
#define BSP_TCA9535_BIT_KEY_8   8
#define BSP_TCA9535_BIT_KEY_9   9
#define BSP_TCA9535_BIT_KEY_YES 10
#define BSP_TCA9535_BIT_KEY_NO  11
#define BSP_TCA9535_BIT_EXP_P14 12  // RPi header pin 11
#define BSP_TCA9535_BIT_EXP_P15 13  // RPi header pin 13
#define BSP_TCA9535_BIT_EXP_P16 14  // RPi header pin 15
#define BSP_TCA9535_BIT_EXP_P17 15  // RPi header pin 16

// BQ25895 charger
#define BSP_BQ25895_I2C_ADDRESS 0x6A
#define BSP_BQ25895_INT_PIN     GPIO_NUM_39  // Active low, 10k external pull-up
#define BSP_BQ25895_DSEL_PIN    GPIO_NUM_21  // Low while the charger runs D+/D- detection, 10k pull-up

// BQ25895 charger configuration
#define BSP_CHARGER_CURRENT_MA         1024  // Fast charge current, 0.85 C for the 1200 mAh cell; also the API maximum
#define BSP_CHARGER_CURRENT_DERATED_MA 512   // Fast charge current outside the board temperature band below
#define BSP_CHARGER_VOLTAGE_MV         4208  // Charge voltage (chip default, standard 4.2 V LiPo)
#define BSP_CHARGER_SYS_MIN_MV         3300  // Minimum system voltage
#define BSP_CHARGER_INPUT_LIMIT_MA     500   // USB 2.0 port budget; R11 (220 ohm) on ILIM caps the input at ~1.6 A

// Board temperature band for the full charge current, as TS voltage in 0.001 % of REGN.
// TS network: R7 5.1k to REGN, R19 30k parallel to TH2 (10k NTC, B57332V5103F360, B 3435 K)
// to GND. A lower ratio means a warmer board. Derating starts at ENTER and ends at LEAVE.
// The charger itself suspends charging below ~3 degrees C (VLTF) and above ~45 degrees C (VTCO).
#define BSP_CHARGER_TS_WARM_ENTER 48650  // 40 degrees C
#define BSP_CHARGER_TS_WARM_LEAVE 50120  // 38 degrees C
#define BSP_CHARGER_TS_COLD_ENTER 69110  // 10 degrees C
#define BSP_CHARGER_TS_COLD_LEAVE 67950  // 12 degrees C

// Buttons
#define BSP_GPIO_BTN_FLASH \
    GPIO_NUM_0  // "FLASH / POWER OFF" button, active low, 10k external pull-up
                // Also drives the red LED D4 when low: never drive this pin low

// Shared SPI bus (e-paper display and TROPIC01 secure element, also on the RPi header)
#define BSP_SPI_BUS      SPI2_HOST
#define BSP_SPI_MOSI_PIN GPIO_NUM_13
#define BSP_SPI_MISO_PIN GPIO_NUM_11  // 47k external pull-up
#define BSP_SPI_SCLK_PIN GPIO_NUM_12

// GDEY029T94-FL03 e-paper display (SSD1680 controller)
#define BSP_EPAPER_CS_PIN    GPIO_NUM_41  // 47k external pull-up, see the slide switch note in CDC.md
#define BSP_EPAPER_DCX_PIN   GPIO_NUM_45  // Strapping pin
#define BSP_EPAPER_RESET_PIN GPIO_NUM_46  // Strapping pin
#define BSP_EPAPER_BUSY_PIN  GPIO_NUM_42
#define BSP_EPAPER_SPEED     10000000
#define BSP_EPAPER_WIDTH     128
#define BSP_EPAPER_HEIGHT    296

// E-paper frontlight (Si1308EDL low-side MOSFET, current limited in hardware to ~67 mA)
#define BSP_FRONTLIGHT_PIN          GPIO_NUM_8
#define BSP_FRONTLIGHT_LEDC_MODE    LEDC_LOW_SPEED_MODE
#define BSP_FRONTLIGHT_LEDC_TIMER   LEDC_TIMER_0
#define BSP_FRONTLIGHT_LEDC_CHANNEL LEDC_CHANNEL_0
#define BSP_FRONTLIGHT_LEDC_FREQ    20000  // Hz, above the audible range
#define BSP_FRONTLIGHT_LEDC_RES     LEDC_TIMER_10_BIT

// TROPIC01 secure element (on the shared SPI bus)
#define BSP_TROPIC01_CS_PIN  GPIO_NUM_10  // 47k external pull-up
#define BSP_TROPIC01_IRQ_PIN GPIO_NUM_38

// SAO port
#define BSP_SAO_IO1_PIN GPIO_NUM_15
#define BSP_SAO_IO2_PIN GPIO_NUM_16

// Grove port (power selected with solder jumper JP1)
#define BSP_GROVE_IO1_PIN GPIO_NUM_2
#define BSP_GROVE_IO2_PIN GPIO_NUM_3

// Raspberry Pi header extras
#define BSP_RPI_CE0_PIN    GPIO_NUM_9   // Header pin 24 when slide switch SW16 selects the ESP32
#define BSP_RPI_CE1_PIN    GPIO_NUM_14  // Header pin 26 when slide switch SW15 selects the ESP32
#define BSP_RPI_GPCLK0_PIN GPIO_NUM_40  // Header pin 7
#define BSP_RPI_PCM_CLK    GPIO_NUM_4   // Header pin 12
#define BSP_RPI_PCM_FS     GPIO_NUM_5   // Header pin 35
#define BSP_RPI_PCM_DIN    GPIO_NUM_6   // Header pin 38
#define BSP_RPI_PCM_DOUT   GPIO_NUM_7   // Header pin 40
