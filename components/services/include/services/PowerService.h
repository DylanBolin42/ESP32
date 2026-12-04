/**
 * @file PowerService.h
 * @brief 电源管理服务接口：空闲熄屏与拔线深睡
 * @details 本服务是熄屏/深睡策略的唯一决策点。它通过事件总线订阅 UI 活动、
 *          安全提示/结果屏、闹钟响铃、触摸/按键唤醒请求与各功能的深睡暂缓请求；
 *          在主循环中轮询 USB 状态，然后调用 HAL 关闭显示或进入深睡。
 *
 * @note 所有会碰硬件或 LVGL 的动作都只在 power_service_update() 中执行；
 *       事件回调只置标志，因此可以从 CTAP2 工作线程或计时任务安全调用。
 */

#ifndef POWER_SERVICE_H
#define POWER_SERVICE_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化电源管理服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 订阅 UI 活动、唤醒请求、闹钟与深睡暂缓事件；
 *   2. 读取一次 PMIC 可用性与初始 VBUS 状态；
 *   3. 记录空闲计时起点。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 *   - 其它: event_bus_subscribe() 返回的错误码
 */
esp_err_t power_service_init(void);

/**
 * @brief 电源状态机主更新
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   - 每秒轮询一次 VBUS；插拔变化会点亮屏幕并重置计时；
 *   - 处理唤醒请求：点亮屏幕，并按需吞掉这次触摸/按键；
 *   - 屏幕点亮且没有提示/结果屏或闹钟响铃时，超过熄屏超时则关闭面板；
 *   - 屏幕已关、未接 USB、且没有任何功能暂缓深睡时，超过深睡延迟则进入深睡。
 * 必须由主任务以 ~10 ms 间隔调用。硬件动作只在这里发生。
 * 返回哪些值：无
 */
void power_service_update(void);

/**
 * @brief 查询屏幕当前是否点亮
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回 PowerService 维护的屏幕状态。
 * 返回哪些值：
 *   - true: 显示输出已打开
 *   - false: 面板已进入熄屏状态
 */
bool power_service_screen_is_on(void);

#ifdef __cplusplus
}
#endif

#endif // POWER_SERVICE_H
