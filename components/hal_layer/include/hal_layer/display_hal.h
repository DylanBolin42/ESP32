/**
 * @file display_hal.h
 * @brief AMOLED 显示硬件抽象层接口
 */

#ifndef DISPLAY_HAL_H
#define DISPLAY_HAL_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "amoled_panel.h"  /* display_area_t 定义在驱动层，HAL 向下依赖驱动 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化显示控制器硬件抽象层
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：配置 QSPI/SPI 总线接口及 AMOLED 驱动芯片控制管脚。
 * 返回哪些值：
 *   - ESP_OK: 显示 HAL 初始化成功
 *   - ESP_FAIL: 总线或显示控制器配置失败
 */
esp_err_t display_hal_init(void);

/**
 * @brief 向显示屏指定区域刷写帧缓冲区数据
 * 
 * @details
 * 传入参数：
 *   - area: [in] 刷屏的目标矩形区域指针
 *   - color_map: [in] 像素颜色数据缓冲区指针
 * 做哪些处理：通过 DMA 将颜色数据传输到显示屏芯片显存中。
 * 返回哪些值：
 *   - ESP_OK: 刷写命令已成功触发或完成
 *   - ESP_ERR_INVALID_ARG: 坐标参数越界或指针为空
 */
esp_err_t display_hal_flush(const display_area_t *area, const uint16_t *color_map);

/**
 * @brief 用单一颜色填满整屏
 *
 * @details
 * 传入参数：
 *   - color: [in] RGB565 颜色值
 * 做哪些处理：逐行推送到面板，用于 bring-up 阶段确认显示通路是否打通。
 * 返回哪些值：
 *   - ESP_OK: 整屏填充完成
 *   - ESP_ERR_INVALID_STATE: 显示控制器尚未初始化
 *   - 其它: 底层传送失败的错误码
 */
esp_err_t display_hal_fill(uint16_t color);

/**
 * @brief 设置显示屏背光/亮度
 * 
 * @details
 * 传入参数：
 *   - level: [in] 亮度百分比 (0 - 100)
 * 做哪些处理：调整 PWM 占空比或向 AMOLED 驱动芯片发送亮度指令。
 * 返回哪些值：
 *   - ESP_OK: 亮度修改成功
 *   - ESP_ERR_INVALID_ARG: 亮度值超出 0-100
 */
esp_err_t display_hal_set_brightness(uint8_t level);

/**
 * @brief 打开或关闭 AMOLED 显示输出
 *
 * @details
 * 传入参数：
 *   - on: [in] true 唤醒面板，false 让面板进入睡眠
 * 做哪些处理：转发到 amoled_panel_set_power()。熄屏只关面板，
 *            不切 PMIC 电源轨——触摸与扩展器仍需 VCC3V3 供电。
 * 返回哪些值：
 *   - ESP_OK: 命令发送成功
 *   - ESP_ERR_INVALID_STATE: 面板尚未初始化
 *   - 其它: 面板驱动返回的错误码
 */
esp_err_t display_hal_set_power(bool on);

#ifdef __cplusplus
}
#endif

#endif // DISPLAY_HAL_H
