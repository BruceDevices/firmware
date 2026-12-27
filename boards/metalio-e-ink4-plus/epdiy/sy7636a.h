#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <driver/i2c_master.h>
#include <esp_err.h>

#define SY7636A_DISCHARGE_MS 150 // 覆盖 VP 关断后 VN 延迟关断的放电时间
#define SY7636A_VCOM_SETTLE_MS 10 // VCOM 开启后的稳定等待时间
#define SY7636A_VCOM_OFF_MS 5 // VCOM 关闭后到高压关断的等待时间
#define SY7636A_POWER_TIMEOUT_MS 500 // 高压轨启动超时
#define SY7636A_POWER_GOOD 0x01
#define SY7636A_FAULT_MASK 0x1e

/** @brief 探测 SY7636A 的 I²C 地址是否应答 */
esp_err_t sy7636a_probe(i2c_port_t port);

/** @brief 在 EN 已拉高且高压关闭时配置手动 VCOM、输出电压和上电延迟 */
esp_err_t sy7636a_configure(i2c_port_t port, unsigned vcom_mv);

/** @brief 开关高压轨，保持手动 VCOM 控制和内部放电功能 */
esp_err_t sy7636a_set_rails(i2c_port_t port, bool on);

/** @brief 读取高压就绪标志与故障码，失败时保留输出值 */
esp_err_t sy7636a_read_status(i2c_port_t port, uint8_t* status);
