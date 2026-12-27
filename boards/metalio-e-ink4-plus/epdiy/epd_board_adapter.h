#pragma once

#include <stdbool.h>
#include "epd_board.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

// 并行墨水屏板级驱动定义，具体屏幕参数由板级配置维护。
extern const EpdBoardDefinition epd_board_adapter;

/**
 * @brief 最近一次屏幕电源上电是否成功
 */
bool epd_board_adapter_pmic_ok(void);

/**
 * @brief Return detected PMIC name ("TPS65185", "SY7636A", or "NONE")
 */
const char* epd_board_adapter_pmic_name(void);

/**
 * @brief Read current PWR_GOOD status bit from TCA9555 Port 0 (or SY7636A)
 */
bool epd_board_adapter_read_pwrgood(void);

/**
 * @brief TCA9555 是否已探测并配置成功
 */
bool epd_board_adapter_ioexp_ok(void);

/**
 * @brief 脉冲 FT6336U RST（TCA P12），低 ≥5ms 后拉高并等待 300ms
 */
void epd_board_adapter_tp_reset(void);

/**
 * @brief 租用共享复位脚并确认供电和复位已释放，不改写扩展器输出
 * @note 成功后须在同一任务调用 release，期间阻止触摸复位。
 */
esp_err_t epd_board_adapter_camera_acquire(uint32_t timeout_ms);

/** @brief 释放当前任务持有的共享复位脚租约。 */
void epd_board_adapter_camera_release(void);

/**
 * @brief 震动马达输出（TCA P0.3），高有效；与 TPS 控制脚同口锁存
 * @param on true 开，false 关
 */
esp_err_t epd_board_adapter_motor_set(bool on);

/**
 * @brief 功放使能（TCA P0.4=PA_EN），高有效；与 TPS 控制脚同口锁存
 * @param on true 开，false 关
 * @return 成功返回 ESP_OK；复位期间开启或写入失败返回对应错误
 */
esp_err_t epd_board_adapter_pa_set(bool on);

/**
 * @brief 切换功放输入通路
 * @param cellular true 选择 4G 通话音频，false 选择蓝牙芯片音频
 * @return 成功返回 ESP_OK，失败返回对应错误码
 */
esp_err_t epd_board_adapter_audio_route_set(bool cellular);

/** @brief P14 共享电源拉低后执行马达放电，再恢复供电；调用方须阻止待机。 */
esp_err_t epd_board_adapter_bt_power_reset(void);

/**
 * @brief 模拟开关（ESP GPIO36=ANA_SW）；虚拟 U 盘时置低，关闭后置高
 * @param high true 置高，false 置低
 */
void epd_board_adapter_ana_sw_set(bool high);

/**
 * @brief 入睡时关闭 P5 摄像屏电，保留 P14 共享供电
 * @return 成功返回 ESP_OK；失败时可能已部分关轨，调用方须恢复
 */
esp_err_t epd_board_adapter_sleep_cut_rails(void);

/**
 * @brief 退出待机或绘制关机画面前恢复 P5，保留 P14 状态
 * @return 成功返回 ESP_OK，失败返回对应错误
 */
esp_err_t epd_board_adapter_sleep_restore_rails(void);

/**
 * @brief 读 TCA 一整口输入（失败返回 false，*out 不变）
 */
bool epd_board_adapter_ioexp_read_port(int port, uint8_t* out);

/** @brief 一次读取 TCA 的 P0、P1 输入，失败时 out 不变 */
bool epd_board_adapter_ioexp_read_inputs(uint8_t out[2]);

/**
 * @brief 等待 TCA INT（GPIO2 下降沿）；读输入口可清中断
 * @param timeout_ms 超时毫秒，0 表示不等待
 * @return true 等到中断
 */
bool epd_board_adapter_ioexp_irq_wait(uint32_t timeout_ms);

/**
 * @brief 订阅 GPIO2 下降沿（与 TCA/SC7A20H INT 共用）；ISR 内 TaskNotifyGive
 * @param task 接收通知的任务；传 NULL 取消订阅
 */
void epd_board_adapter_gpio2_irq_subscribe(TaskHandle_t task);

/**
 * @brief 按已识别的屏幕电源型号完成关轨、放电并进入休眠
 * @note 入睡前调用；休眠后 I²C 无效，下次上电恢复寄存器配置
 * @return 成功返回 ESP_OK，失败时不继续推进后续休眠步骤
 */
esp_err_t epd_board_adapter_pmic_enter_sleep(void);

/**
 * @brief 入睡前：释放 LCD 外设，屏幕并行通信脚全部输出低
 * @note D0..D7/XCL/XLE/XOE/XSTL/SPV/CKV/MODE/BORDER
 */
void epd_board_adapter_bus_hold_low(void);

/**
 * @brief 启动时清理一次握手 DMA 与 GPIO 中断残留，并解除屏总线保持状态
 */
void epd_board_adapter_boot_release_holds(void);

/**
 * @brief 入睡前：gpio_hold_en 保持总线脚低电平（深/浅睡）
 */
void epd_board_adapter_bus_latch_for_sleep(void);

/**
 * @brief 浅睡醒后：解除 hold 并重新 epd_lcd_init
 */
void epd_board_adapter_bus_restore(void);

/**
 * @brief 入睡前：Port0/Port1 全部改输出；TPS 控制脚置低；音量/电源脚驱空闲高；按绑定恢复唤醒输入
 * @return 成功返回 ESP_OK，失败返回对应错误；失败后须恢复，不能继续配置唤醒
 */
esp_err_t epd_board_adapter_ioexp_mask_for_sleep(void);

/**
 * @brief 配置已选按键输入，清除方向切换中断并确认按键已松开
 * @return true 配置及采样成功且已选按键均已松开
 */
bool epd_board_adapter_ioexp_enable_key_wake_pins(uint8_t input_mask);

/**
 * @brief 浅睡醒后：恢复 Port0/Port1 默认输入输出（音量键等）
 * @return 配置及读口成功返回 ESP_OK，失败返回对应错误
 */
esp_err_t epd_board_adapter_ioexp_restore_keys(void);

/**
 * @brief 向开关机芯片发关机脉冲：IO_P13 高/低各 PWR_PULSE_INTERVAL_MS，共 PWR_PULSE_COUNT 次
 */
void epd_board_adapter_pwr_key_pulse_train(void);

#ifdef __cplusplus
}
#endif
