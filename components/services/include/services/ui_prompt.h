/**
 * @file ui_prompt.h
 * @brief 安全确认弹窗的内部接口（仅供 UIService 自己使用）
 *
 * @details
 * 这些函数会碰 lv_*，**只能在主任务的 ui_service_update() 路径上调用**。
 * 业务 App 与其它 Service 不得包含本文件，也不得直接调用。
 */

#ifndef UI_PROMPT_H
#define UI_PROMPT_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化弹窗模块（创建黑色底屏）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：由 UIService 在 LVGL 适配器就绪后调用一次。
 * 返回哪些值：ESP_OK
 */
esp_err_t ui_prompt_init(void);

/**
 * @brief 处理弹窗的显示/关闭请求并刷新倒计时
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读取请求标志；真正调用 lv_* 创建或销毁界面；更新环形倒计时。
 * 必须在主任务调用（当前由 ui_service_update() 每 10 ms 调用一次）。
 * 返回哪些值：无
 */
void ui_prompt_update(void);

#ifdef __cplusplus
}
#endif

#endif // UI_PROMPT_H
