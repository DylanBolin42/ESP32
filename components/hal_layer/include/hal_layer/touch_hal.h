/**
 * @file touch_hal.h
 * @brief 触摸输入硬件抽象层接口
 */

#ifndef TOUCH_HAL_H
#define TOUCH_HAL_H

#include "esp_err.h"
#include "touch_panel.h"  /* touch_point_t 定义在驱动层，HAL 向下依赖驱动 */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化触摸 HAL
 *
 * @details
 * 传入参数：无
 * 做哪些处理：对接底层触摸控制器驱动并完成就绪检查。
 * 返回哪些值：
 *   - ESP_OK: 触摸 HAL 初始化成功
 *   - 其它: 驱动层返回的错误码
 */
esp_err_t touch_hal_init(void);

/**
 * @brief 读取一次触摸状态
 *
 * @details
 * 传入参数：
 *   - point: [out] 坐标与按压状态
 * 做哪些处理：转交驱动层读取当前触点。
 * 返回哪些值：
 *   - ESP_OK: 读取成功（无论是否按下）
 *   - 其它: 驱动层返回的错误码
 */
esp_err_t touch_hal_read(touch_point_t *point);

/**
 * @brief 返回最近一次成功读到的触摸状态（不访问 I2C）
 *
 * @details
 * 传入参数：
 *   - point: [out] 缓存的坐标与按压状态
 * 做哪些处理：直接返回 touch_hal_read() 最近一次成功的读数。
 *            触摸控制器每帧只应读一次：手势识别先调用 touch_hal_read()
 *            刷新缓存，LVGL 的输入设备回调再调用本函数取同一份数据，
 *            避免同一帧对 I2C 读两次。
 * 返回哪些值：
 *   - ESP_OK: 缓存有效，point 已填写
 *   - ESP_ERR_INVALID_ARG: point 为空
 *   - ESP_ERR_INVALID_STATE: 尚未成功读取过（缓存无效）
 */
esp_err_t touch_hal_last(touch_point_t *point);

#ifdef __cplusplus
}
#endif

#endif // TOUCH_HAL_H
