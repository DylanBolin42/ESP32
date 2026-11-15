/**
 * @file ButtonService.h
 * @brief BOOT 按键服务：去抖、边沿与长按事件
 *
 * @details
 * 把 button_hal 的原始电平整理成可直接消费的事件，通过 event_bus 发布：
 *   - EVENT_KEY_BOOT_DOWN  0x0011  去抖后的按下沿
 *   - EVENT_KEY_BOOT_UP    0x0012  去抖后的松开沿
 *   - EVENT_KEY_BOOT_LONG  0x0013  按住满 800 ms（每次按压只发一次）
 * 事件均无载荷（data 为 NULL，len 为 0）。
 *
 * 安全确认弹窗显示期间（ui_service_security_prompt_active() 为真），
 * 按键归 CTAP2 的阻塞轮询接管，本服务不发布任何事件。
 */

#ifndef BUTTON_SERVICE_H
#define BUTTON_SERVICE_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 BOOT 按键服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：把内部"上一次原始电平"设为当前电平。开机时按键已经按住
 *            不会在第一次 poll 时被误判成一次新的按下，那次按压的松开沿
 *            也会被吞掉。前提：button_hal_init() 已由 hal_init_all() 完成。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t button_service_init(void);

/**
 * @brief 轮询 BOOT 按键并发布边沿事件
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 读取原始电平，电平变化后需稳定 20 ms 才认定为有效边沿（去抖）；
 *   2. 按下沿 / 松开沿分别发布 EVENT_KEY_BOOT_DOWN / EVENT_KEY_BOOT_UP；
 *   3. 按住满 800 ms 发布一次 EVENT_KEY_BOOT_LONG（不会重复发布）；
 *   4. 安全确认弹窗活跃时不发布任何事件——那次按压属于 CTAP2，
 *      App 不应收到，弹窗关闭后也不会补发。
 * 返回哪些值：无
 * @note 必须在主任务以 ~10 ms 间隔调用（当前由 ui_service_update() 驱动）。
 */
void button_service_poll(void);

#ifdef __cplusplus
}
#endif

#endif // BUTTON_SERVICE_H
