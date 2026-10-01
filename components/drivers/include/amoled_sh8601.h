/**
 * @file amoled_sh8601.h
 * @brief AMOLED (SH8601/CO5300 驱动) QSPI 显示控制器驱动头文件
 */

#ifndef AMOLED_SH8601_H
#define AMOLED_SH8601_H

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 显示刷新区域结构体
 *
 * @details
 * 本类型定义在驱动层而非 HAL 层。分层约束为 HAL → Driver（HAL 在上、驱动在下），
 * 驱动不得反向包含 hal_layer 的头文件。HAL 侧通过 display_hal.h 间接获得本类型。
 */
typedef struct {
    uint16_t x1;    /**< 起始 X 坐标 */
    uint16_t y1;    /**< 起始 Y 坐标 */
    uint16_t x2;    /**< 结束 X 坐标 */
    uint16_t y2;    /**< 结束 Y 坐标 */
} display_area_t;

/**
 * @brief 初始化 AMOLED QSPI 显示屏
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：配置 QSPI 总线 (CS, SCLK, D0-D3)、复位 AMOLED 显示屏硬件引脚并发送厂商初始化命令列表。
 * 返回哪些值：
 *   - ESP_OK: 屏端初始化成功
 *   - ESP_FAIL: QSPI 总线配置或响应失败
 */
esp_err_t amoled_sh8601_init(void);

/**
 * @brief 通过 QSPI DMA 传送帧缓存区数据到 AMOLED
 * 
 * @details
 * 传入参数：
 *   - area: [in] 目标刷屏矩形坐标区域指针
 *   - color_map: [in] RGB565 / RGB888 像素内存指针
 * 做哪些处理：发送 Column/Page 地址指令并开启 QSPI DMA 块数据传送。
 * 返回哪些值：
 *   - ESP_OK: DMA 数据传送触发成功
 *   - ESP_ERR_INVALID_ARG: 指针或区域越界
 */
esp_err_t amoled_sh8601_flush_area(const display_area_t *area, const uint16_t *color_map);

/**
 * @brief 设置屏幕背光亮度
 * 
 * @details
 * 传入参数：
 *   - brightness: [in] 亮度级别 (0 - 100)
 * 做哪些处理：发送 Write Display Brightness 命令 (0x51) 至 AMOLED IC。
 * 返回哪些值：
 *   - ESP_OK: 修改成功
 */
esp_err_t amoled_sh8601_set_brightness(uint8_t brightness);

#ifdef __cplusplus
}
#endif

#endif // AMOLED_SH8601_H
