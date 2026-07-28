/**
 * @file lvgl_adapter.h
 * @brief LVGL 图形引擎适配器接口
 * @details 本文件是 UIService 与 LVGL 之间的唯一桥接层。
 *          业务应用 (App) 与服务层 (Service) 禁止直接包含此文件，
 *          只允许 UIService 内部使用。
 */

#ifndef LVGL_ADAPTER_H
#define LVGL_ADAPTER_H

#include "esp_err.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 LVGL 图形引擎与刷屏缓冲区适配
 *
 * @details
 * 传入参数：无
 * 做哪些处理：分配 LVGL 双缓冲 (DMA 友好)，注册刷屏回调函数指向
 *             display_hal_flush()，启动 LVGL 输入设备适配器占位。
 * 返回哪些值：
 *   - ESP_OK: LVGL 引擎初始化成功
 *   - ESP_ERR_NO_MEM: 显示缓冲区内存分配失败
 */
esp_err_t lvgl_adapter_init(void);

/**
 * @brief 驱动 LVGL 图形引擎 Tick 与定时任务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 lv_timer_handler() 处理待渲染任务，更新 lv_tick_inc()
 *             时基。此函数应在主循环或独立 FreeRTOS Task 中以 ~10ms 间隔调用。
 * 返回哪些值：无
 */
void lvgl_adapter_tick(void);

#ifdef __cplusplus
}
#endif

#endif // LVGL_ADAPTER_H
