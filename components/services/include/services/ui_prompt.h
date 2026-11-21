/**
 * @file ui_prompt.h
 * @brief 安全确认弹窗的内部接口（仅供 UIService 自己使用）
 *
 * @details
 * 除 ui_prompt_is_active()（只读一个 volatile 标志）外，这些函数会碰 lv_*，
 * **只能在主任务的 ui_service_update() 路径上调用**。
 * 业务 App 与其它 Service 不得包含本文件，也不得直接调用。
 */

#ifndef UI_PROMPT_H
#define UI_PROMPT_H

#include <stdbool.h>
#include "esp_err.h"

/* LVGL 对象的不透明前向声明：本头文件刻意不引入 lvgl.h，
   只有 UIService 的实现文件需要操作 lv_obj_t*。 */
struct _lv_obj_t;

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

/**
 * @brief 查询安全确认弹窗此刻是否显示在屏幕上
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回内部活跃标志。该标志只在弹窗创建/销毁处更新；
 *            结果反馈页（SUCCEED / REJECTED / FAILED）不算弹窗，
 *            因此不会让它变成 true。
 * 返回哪些值：
 *   - true: 确认弹窗正在屏上，用户的按键/触摸应归 CTAP2 流程
 *   - false: 没有确认弹窗
 */
bool ui_prompt_is_active(void);

/**
 * @brief 取得弹窗模块管理的底屏对象
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回 ui_prompt_init() 创建的黑底屏幕。
 *            App 画布必须挂在这张屏幕上，而不是 lv_screen_active()——
 *            弹窗显示时活动屏幕是弹窗自己，画布挂上去会随弹窗一起被销毁。
 * 返回哪些值：
 *   - 非 NULL: 底屏对象（类型为 lv_obj_t*）
 *   - NULL: ui_prompt_init() 尚未执行
 * @note 只能在主任务调用。
 */
struct _lv_obj_t *ui_prompt_get_base_screen(void);

#ifdef __cplusplus
}
#endif

#endif // UI_PROMPT_H
