/**
 * @file ui_input.h
 * @brief 触摸输入解析（顶部下拉 / 横向右滑 / 2 秒长按）
 *
 * @details
 * 触摸控制器每帧只读一次：ui_input_poll() 读取并刷新 touch_hal 的缓存，
 * LVGL 的输入设备回调随后只读缓存。
 *
 * 识别出的事件通过 event_bus 发布：
 *   - EVENT_UI_SWIPE_DOWN        0x0040  从屏幕顶部下拉（用于打开控制中心）
 *   - EVENT_UI_SWIPE_RIGHT       0x0045  横向右滑（返回主界面）
 *   - EVENT_UI_TOUCH_LONG_PRESS  0x0046  按住满 2 秒（载荷 ui_touch_payload_t）
 * 安全确认弹窗显示期间不发布任何手势事件。
 */

#ifndef UI_INPUT_H
#define UI_INPUT_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化手势识别（订阅安全弹窗状态）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：订阅 EVENT_SECURITY_PROMPT_SHOWN/HIDDEN，维护本模块自己的
 *            弹窗活跃标志——服务之间只走事件总线，不直接包含 UIService。
 * 返回哪些值：
 *   - ESP_OK: 订阅成功
 *   - 其它: 事件总线订阅失败（手势仍可工作，但弹窗期间可能误判）
 */
esp_err_t ui_input_init(void);

/**
 * @brief 读取一次触摸并识别手势与长按
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 调用 touch_hal_read() 刷新触摸缓存（失败只警告，不中止；
 *      同一次连续失败只在第一次打警告，避免 100 Hz 刷屏）；
 *   2. 记录按下起点，松开时判断位移：
 *      - 起点在顶部 60 px 内，纵向位移 > 80 px 且横向位移 < 80 px
 *        → 发布 EVENT_UI_SWIPE_DOWN；
 *      - 横向位移 >= 100 px 且纵向位移 <= 60 px
 *        → 发布 EVENT_UI_SWIPE_RIGHT；
 *   3. 按住期间每帧检查：满 2000 ms 且手指没有离开起点 24 px
 *      → 发布一次 EVENT_UI_TOUCH_LONG_PRESS，并**不再发布**本次的
 *      EVENT_UI_TOUCH_UP（订阅方不必区分"长按"与"长按后松手"）；
 *   4. 安全确认弹窗活跃时不发布事件（那次触摸归 CTAP2 流程）。
 * 返回哪些值：无
 * @note 必须在主任务调用（当前由 ui_service_update() 驱动）。
 */
void ui_input_poll(void);

#ifdef __cplusplus
}
#endif

#endif // UI_INPUT_H
