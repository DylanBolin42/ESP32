/**
 * @file UIService.h
 * @brief 系统 UI 抽象管理服务接口 (Phase 4 全面扩充版)
 * @details UIService 是业务 App 与底层图形引擎 (LVGL) 之间的强制隔离层。
 *          所有界面操作必须通过本服务提供的抽象接口进行，
 *          严禁在 App 层或 Service 层直接 #include "lvgl.h"。
 *
 * @note 通过 EventBus 订阅响应：
 *   - EVENT_SECURITY_CONFIRM  → 弹出安全确认 Modal 弹窗
 *   - EVENT_NOTIFICATION_POSTED → 弹出顶部 Toast 通知条
 */

#ifndef UI_SERVICE_H
#define UI_SERVICE_H

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief App 绘制画布抽象句柄
 * @details 业务 App 持有此句柄以在 UIService 管理的显示区域内进行绘制。
 *          底层类型由 UIService 决定（如 lv_obj_t*），App 层不感知具体实现。
 */
typedef void *ui_canvas_handle_t;

/**
 * @brief Toast 通知条位置枚举
 */
typedef enum {
    UI_TOAST_POS_TOP    = 0,  /**< 屏幕顶部弹出 */
    UI_TOAST_POS_BOTTOM = 1,  /**< 屏幕底部弹出 */
} ui_toast_position_t;

/**
 * @brief 初始化 UI 管理服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 lvgl_adapter_init() 完成 LVGL 引擎与显示 HAL 的绑定；
 *             向 EventBus 订阅 EVENT_SECURITY_CONFIRM 与 EVENT_NOTIFICATION_POSTED 事件。
 * 返回哪些值：
 *   - ESP_OK: UIService 初始化成功
 *   - ESP_FAIL: LVGL 引擎初始化失败
 */
esp_err_t ui_service_init(void);

/**
 * @brief 驱动 UI 图形系统主 Tick 更新
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 lvgl_adapter_tick() 驱动 LVGL 定时任务与帧渲染。
 *             需在主循环以 ~10ms 间隔周期性调用。
 * 返回哪些值：
 *   - ESP_OK: Tick 执行成功
 */
esp_err_t ui_service_update(void);

/**
 * @brief 弹出顶部/底部 Toast 通知条
 *
 * @details
 * 传入参数：
 *   - title: [in] 通知标题文本
 *   - message: [in] 通知详细内容文本
 *   - duration_ms: [in] Toast 自动消失的持续时间（毫秒）
 *   - pos: [in] Toast 出现位置（顶部或底部）
 * 做哪些处理：在 LVGL 画布根节点上创建淡入淡出 Toast 控件，
 *             启动计时器在 duration_ms 后自动销毁。
 * 返回哪些值：
 *   - ESP_OK: Toast 创建成功
 *   - ESP_ERR_INVALID_ARG: title 或 message 为空
 */
esp_err_t ui_service_show_toast(const char *title, const char *message,
                                 uint32_t duration_ms, ui_toast_position_t pos);

/**
 * @brief 弹出安全确认 Modal 弹窗（居中阻断式）
 *
 * @details
 * 传入参数：
 *   - prompt: [in] 显示给用户的安全操作提示文本
 *   - timeout_ms: [in] 弹窗超时等待时间（毫秒），超时自动关闭
 * 做哪些处理：创建居中全屏遮罩层与确认提示框，
 *             提示用户按下物理 BOOT 键完成确认；
 *             订阅 EVENT_KEY_PRESSED 后自动关闭弹窗。
 * 返回哪些值：
 *   - ESP_OK: Modal 弹窗创建成功
 */
esp_err_t ui_service_show_security_modal(const char *prompt, uint32_t timeout_ms);

/**
 * @brief 关闭当前显示的安全确认 Modal 弹窗
 *
 * @details
 * 传入参数：无
 * 做哪些处理：销毁 Modal 控件与遮罩层，恢复正常 App 画布显示。
 * 返回哪些值：
 *   - ESP_OK: 关闭成功
 */
esp_err_t ui_service_dismiss_security_modal(void);

/**
 * @brief 为前台 App 创建独立的绘制画布区域
 *
 * @details
 * 传入参数：
 *   - app_name: [in] 请求创建画布的 App 名称（用于调试与资源追踪）
 * 做哪些处理：在 LVGL 根节点上分配一个全屏 lv_obj_t 容器作为 App 画布，
 *             将其包装为不透明的 ui_canvas_handle_t 返回给 App 使用。
 * 返回哪些值：
 *   - 非 NULL: 画布句柄创建成功
 *   - NULL: 内存不足或 LVGL 未初始化
 */
ui_canvas_handle_t ui_service_create_app_canvas(const char *app_name);

/**
 * @brief 销毁指定 App 的绘制画布区域
 *
 * @details
 * 传入参数：
 *   - canvas: [in] 由 ui_service_create_app_canvas() 返回的画布句柄
 * 做哪些处理：销毁对应的 LVGL 对象树，释放相关显存与内存。
 * 返回哪些值：
 *   - ESP_OK: 销毁成功
 *   - ESP_ERR_INVALID_ARG: canvas 句柄为空
 */
esp_err_t ui_service_destroy_app_canvas(ui_canvas_handle_t canvas);

#ifdef __cplusplus
}
#endif

#endif // UI_SERVICE_H
