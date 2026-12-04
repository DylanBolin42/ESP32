/**
 * @file board.h
 * @brief Board Support Package (BSP) 统一接口
 * @details 负责板级硬件基础管脚、电源域初始化、睡眠模式切换与重启复位。不包含具体外设驱动。
 */

#ifndef BOARD_H
#define BOARD_H

#include "esp_err.h"
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 板级低功耗睡眠模式枚举
 */
typedef enum {
    BOARD_SLEEP_LIGHT = 0,  /**< 浅度睡眠 Mode */
    BOARD_SLEEP_DEEP = 1,   /**< 深度睡眠 Mode */
} board_sleep_mode_t;

/**
 * @brief 初始化板级 BSP 硬件环境
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：配置核心 GPIO、初始化系统总线（I2C/SPI 总线句柄占位）、开启关键电源轨。
 * 返回哪些值：
 *   - ESP_OK: 板级初始化成功
 *   - ESP_FAIL: 总线或电源配置失败
 */
esp_err_t board_init(void);

/**
 * @brief 逆初始化板级 BSP 硬件环境
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：关闭外设总线、释放管脚引脚占用、恢复低功耗引脚状态。
 * 返回哪些值：
 *   - ESP_OK: 卸载成功
 */
esp_err_t board_deinit(void);

/**
 * @brief 取得板级共享 I2C 主总线句柄
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回 board_init() 创建的总线句柄，供驱动层探测或挂载从机。
 * 返回哪些值：
 *   - 非 NULL: 总线句柄
 *   - NULL: 总线尚未创建
 */
i2c_master_bus_handle_t board_i2c_bus(void);

/**
 * @brief 控制板级进入低功耗睡眠模式
 * 
 * @details
 * 传入参数：
 *   - mode: [in] 目标睡眠模式 (浅度睡眠 BOARD_SLEEP_LIGHT / 深度睡眠 BOARD_SLEEP_DEEP)
 * 做哪些处理：配置唤醒源（按键/RTC timer），关闭非必要外设电源，触发芯片进入休眠。
 * 返回哪些值：
 *   - ESP_OK: 成功进入休眠模式并唤醒
 *   - ESP_ERR_INVALID_ARG: 模式参数无效
 */
esp_err_t board_sleep(board_sleep_mode_t mode);

/**
 * @brief 读取 RTC 内存中的深睡唤醒累计次数
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回 board_log_wakeup() 在每次 ext1 唤醒时递增的计数。
 *            该计数位于 RTC 内存，深睡不丢；整机断电或芯片硬复位（含
 *            USB-Serial-JTAG 的 chip reset）会清零。
 * 返回哪些值：
 *   - 0: 本次上电以来尚未发生过深睡唤醒
 *   - >0: 深睡唤醒次数
 */
uint32_t board_deep_wake_count(void);

/**
 * @brief 触发板级系统软重启
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：安全同步底层数据，关闭电源轨，调用 ESP-IDF 重启 API 芯片复位。
 * 返回哪些值：无（该函数执行后直接复位，不返回）
 */
void board_restart(void);

#ifdef __cplusplus
}
#endif

#endif // BOARD_H
