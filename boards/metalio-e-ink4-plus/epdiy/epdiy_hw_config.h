#pragma once

#include <driver/gpio.h>
#include "sdkconfig.h"

// Hardware pin map and EPD timing constants for Metalio E-Ink4-Plus (ESP32-S31, Rev V1.4)
// Derived from CloudZao/Metalio-E-INK4-Plus/main/boards/metalio-e-ink4-plus/config.h

#define DISPLAY_WIDTH 684
#define DISPLAY_HEIGHT 1216
#define DISPLAY_WHITE_BORDER_PIXELS 0

#define EPD_TPS_WAKEUP_DELAY_US 4000
#define EPD_SY_ENABLE_DELAY_MS 4
// 1600 mV matches Metalio's "Medium" black-depth tier (safe range 1000..3000 mV)
// for crisp, dark ink on ED047TC2 / E0470A14-AF panels without factory UART VCOM.
#define EPD_VCOM_MV 1600
#define EPD_VCOM_MIN_MV 1000
#define EPD_VCOM_MAX_MV 3000

// 8-bit parallel EPD data bus (ESP32-S31 IOMUX LCD_DATA0..7)
#define EPD_PIN_D0 GPIO_NUM_8
#define EPD_PIN_D1 GPIO_NUM_9
#define EPD_PIN_D2 GPIO_NUM_10
#define EPD_PIN_D3 GPIO_NUM_11
#define EPD_PIN_D4 GPIO_NUM_12
#define EPD_PIN_D5 GPIO_NUM_13
#define EPD_PIN_D6 GPIO_NUM_14
#define EPD_PIN_D7 GPIO_NUM_15

// Parallel EPD control signals
#define EPD_PIN_XCL GPIO_NUM_16
#define EPD_PIN_XLE GPIO_NUM_17
#define EPD_PIN_XOE GPIO_NUM_18
#define EPD_PIN_XSTL GPIO_NUM_4
#define EPD_PIN_MODE GPIO_NUM_19
#define EPD_PIN_CKV GPIO_NUM_40
#define EPD_PIN_SPV GPIO_NUM_35
#define EPD_PIN_BORDER GPIO_NUM_37

#define EPD_LCD_PROBE_BOUNCE 8

// TCA9555 IO expander pins (Port 0: 0..7, Port 1: 8..15)
#define EPD_TPS_IO_VCOM_CTRL 0
#define EPD_TPS_IO_PWRUP 1
#define EPD_SY_IO_ENABLE EPD_TPS_IO_PWRUP
#define EPD_TPS_IO_WAKEUP 2
#define EPD_IO_MOTOR 3
#define EPD_IO_PA_EN 4
#define EPD_IO_CAM_SCR_EN 5
#define EPD_IO_AUDIO_SEL 6
#define EPD_TPS_IO_PWR_GOOD 7

#define EPD_IO_VOL_UP 8
#define EPD_IO_VOL_DOWN 9
#define EPD_IO_TP_RST 10
#define EPD_IO_PWR_PULSE 11
#define EPD_IO_BT_PA_PWR 12
#define EPD_IO_RTC_INT 14
#define EPD_IO_POWER 15
#define EPD_TPS_IO_INT EPD_IO_POWER

#define POWER_DISCHARGE_MOTOR_PULSE_MS 3000
#define POWER_BT_RESET_LOW_MS 3000
#define POWER_RAIL_SETTLE_MS 80
#define PWR_PULSE_INTERVAL_MS 100
#define PWR_PULSE_COUNT 15

// Shared I2C1 bus and direct GPIOs
#define I2C_SDA_PIN GPIO_NUM_0
#define I2C_SCL_PIN GPIO_NUM_1
#define IO_EXPANDER_INT_GPIO GPIO_NUM_2
#define NT26_SRDY_PIN GPIO_NUM_3
#undef TOUCH_INT_PIN
#define TOUCH_INT_PIN GPIO_NUM_5
#undef FL_COOL_PIN
#define FL_COOL_PIN GPIO_NUM_6
#undef FL_WARM_PIN
#define FL_WARM_PIN GPIO_NUM_7
#define ANA_SW_GPIO GPIO_NUM_36
#define BOOT_BUTTON_GPIO GPIO_NUM_61

// Frontlight hard safety limit (YX6016N LED driver protection)
#define BOARD_FRONTLIGHT_MAX_OUTPUT_PERCENT 10

// SDMMC Slot 0 pins
#define SDMMC_CLK_PIN GPIO_NUM_24
#define SDMMC_CMD_PIN GPIO_NUM_25
#define SDMMC_D0_PIN GPIO_NUM_20
#define SDMMC_D1_PIN GPIO_NUM_21
#define SDMMC_D2_PIN GPIO_NUM_22
#define SDMMC_D3_PIN GPIO_NUM_23

// Touch controller and bezel virtual keys
#define TOUCH_I2C_ADDR 0x38
#define TOUCH_VK_Y 1600
#define TOUCH_VK_TOL 30
#define TOUCH_VK_HOME_X 100
#define TOUCH_VK_PREV_X 200
#define TOUCH_VK_NEXT_X 300

// Power / RTC I2C addresses
#define PCF8563_I2C_ADDR 0x51
#define BQ27220_I2C_ADDR 0x55
#define CX25601N_I2C_ADDR 0x6B
#define SC7A20H_I2C_ADDR_DEFAULT 0x19

#ifndef EPD_VERBOSE_LOG
#define EPD_VERBOSE_LOG 0
#endif
