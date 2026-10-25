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

#ifdef __cplusplus
}
#endif

#endif // TOUCH_HAL_H
