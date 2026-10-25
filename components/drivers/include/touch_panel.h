/**
 * @file touch_panel.h
 * @brief FT3168（FT5x06 兼容）触摸控制器驱动头文件
 */

#ifndef TOUCH_PANEL_H
#define TOUCH_PANEL_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 一次触摸读数
 *
 * @details
 * pressed 为 false 时 x / y 无意义（驱动会清零）。
 * 坐标单位是像素，原点在面板左上角。
 */
typedef struct {
    uint16_t x;         /**< X 坐标（像素） */
    uint16_t y;         /**< Y 坐标（像素） */
    bool     pressed;   /**< 当前是否有手指按下 */
} touch_point_t;

/**
 * @brief 初始化触摸控制器
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 在板级 I2C 总线上建立 esp_lcd 面板 IO；
 *   2. 用 esp_lcd_touch_ft5x06 创建触摸句柄，配置分辨率与中断脚。
 * 前提：TCA9554 的 0/1/2 脚必须先拉高（见 tca9554_init），否则芯片不应答。
 * 返回哪些值：
 *   - ESP_OK: 触摸控制器就绪
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未创建
 *   - 其它: 面板 IO 或触摸驱动返回的错误码
 */
esp_err_t touch_panel_init(void);

/**
 * @brief 读取一次触摸状态
 *
 * @details
 * 传入参数：
 *   - point: [out] 读到的坐标与按压状态
 * 做哪些处理：通过 I2C 读取控制器数据并取出第一个触点。
 *            没有触摸时 point->pressed 为 false。
 * 返回哪些值：
 *   - ESP_OK: 读取成功（无论是否按下）
 *   - ESP_ERR_INVALID_STATE: 触摸控制器尚未初始化
 *   - ESP_ERR_INVALID_ARG: point 为空
 *   - 其它: I2C 读取失败的错误码
 */
esp_err_t touch_panel_read(touch_point_t *point);

#ifdef __cplusplus
}
#endif

#endif // TOUCH_PANEL_H
