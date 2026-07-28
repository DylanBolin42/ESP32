/**
 * @file display_hal.h
 * @brief AMOLED 显示硬件抽象层接口
 */

#ifndef DISPLAY_HAL_H
#define DISPLAY_HAL_H

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 显示刷新区域结构体
 */
typedef struct {
    uint16_t x1;    /**< 起始 X 坐标 */
    uint16_t y1;    /**< 起始 Y 坐标 */
    uint16_t x2;    /**< 结束 X 坐标 */
    uint16_t y2;    /**< 结束 Y 坐标 */
} display_area_t;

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

#ifdef __cplusplus
}
#endif

#endif // DISPLAY_HAL_H
