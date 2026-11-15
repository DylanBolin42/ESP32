/**
 * @file UIService.h
 * @brief 系统 UI 抽象管理服务接口 (Phase 4 全面扩充版)
 * @details UIService 是业务 App 与底层图形引擎 (LVGL) 之间的强制隔离层。
 *          所有界面操作必须通过本服务提供的抽象接口进行，
 *          严禁在 App 层或 Service 层直接 #include "lvgl.h"。
 *
 * @note 通过 EventBus 订阅响应：
 *   - EVENT_NOTIFICATION_POSTED → 弹出顶部 Toast 通知条
 */

#ifndef UI_SERVICE_H
#define UI_SERVICE_H

#include <stdbool.h>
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
 *             向 EventBus 订阅 EVENT_NOTIFICATION_POSTED 事件。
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
 * 做哪些处理：先调用 ui_input_poll() 从触摸控制器取一次读数并识别边缘手势，
 *             再调用 button_service_poll() 处理 BOOT 键去抖与边沿，
 *             然后调用 lvgl_adapter_tick() 驱动 LVGL 定时任务与帧渲染，
 *             最后调用 ui_prompt_update() 处理弹窗的显示/关闭请求。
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
 * @brief 安全确认的操作类型
 *
 * @details
 * 注册与登录对用户是不同的风险，必须区分显示。
 * 刻意不复用 ctap2 的枚举：services 不得包含 ctap2 的头文件，
 * 转换由组装点 main/ctap2_glue.c 负责。
 */
typedef enum {
    UI_SECURITY_OP_MAKE_CREDENTIAL = 0,  /**< 注册新凭据 */
    UI_SECURITY_OP_GET_ASSERTION,        /**< 登录签名 */
} ui_security_op_t;

/**
 * @brief 安全确认弹窗的内容
 *
 * @details
 * rp_id / user_name 必须已经净化：仅可打印 ASCII、NUL 结尾。
 * rp_id_truncated 为 true 时界面必须给出可见提示（截断不能悄悄发生）。
 */
typedef struct {
    ui_security_op_t op;
    char             rp_id[128];
    bool             rp_id_truncated;
    char             user_name[64];
    bool             has_user_name;
    uint32_t         timeout_ms;
} ui_security_prompt_t;

/**
 * @brief 用户对安全确认的决定
 */
typedef enum {
    UI_SECURITY_DECISION_NONE = 0,       /**< 尚无决定 */
    UI_SECURITY_DECISION_CONFIRM,        /**< 确认 */
    UI_SECURITY_DECISION_DENY,           /**< 拒绝 */
} ui_security_decision_t;

/**
 * @brief 请求显示安全确认弹窗
 *
 * @details
 * 传入参数：
 *   - p: [in] 弹窗内容
 * 做哪些处理：拷贝内容并置请求标志；**本函数不碰任何 lv_***，
 *            真正的界面创建发生在主任务的 ui_service_update() 里。
 *            因此可以从任意任务调用（例如 CTAP2 的工作线程）。
 * 返回哪些值：
 *   - ESP_OK: 请求已记录
 *   - ESP_ERR_INVALID_ARG: p 为空
 */
esp_err_t ui_service_security_prompt_show(const ui_security_prompt_t *p);

/**
 * @brief 请求关闭安全确认弹窗
 *
 * @details
 * 传入参数：无
 * 做哪些处理：置关闭标志，实际的控件销毁发生在 ui_service_update() 里。
 * 返回哪些值：
 *   - ESP_OK: 请求已记录
 */
esp_err_t ui_service_security_prompt_dismiss(void);

/**
 * @brief 查询安全确认弹窗此刻是否显示在屏幕上
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转调 ui_prompt_is_active()。标志只在弹窗创建/销毁处更新，
 *            结果反馈页（SUCCEED / REJECTED / FAILED）不算弹窗。
 * 返回哪些值：
 *   - true: 确认弹窗正在屏上
 *   - false: 没有确认弹窗
 * @note 可从任意任务调用；BOOT 键与触摸手势据此决定事件归 CTAP2 还是 App。
 */
bool ui_service_security_prompt_active(void);

/**
 * @brief 操作结果的三种状态
 *
 * @details
 * REJECTED 与 FAILED 必须分开：前者是用户主动拒绝，后者是设备/协议出了问题。
 * 把"用户拒绝"显示成 FAILED，会让用户以为设备坏了。
 */
typedef enum {
    UI_RESULT_SUCCEED = 0,   /**< 成功：绿色对勾 */
    UI_RESULT_REJECTED,      /**< 用户拒绝：灰色拒绝手势 */
    UI_RESULT_FAILED,        /**< 出现错误：红色叉 */
} ui_result_t;

/**
 * @brief 显示操作结果反馈（3 秒后自动消失）
 *
 * @details
 * 传入参数：
 *   - result: [in] 结果状态
 * 做哪些处理：只置请求标志；界面创建与 3 秒后的自动关闭都在主任务的
 *            ui_service_update() 里完成，因此可以从任意任务调用。
 * 返回哪些值：
 *   - ESP_OK: 请求已记录
 */
esp_err_t ui_service_show_security_result(ui_result_t result);

/**
 * @brief 写入用户决定（预留接缝）
 *
 * @details
 * 今天没有任何代码调用它；将来触摸按钮或物理按键会在这里写入决定。
 * 保留它是为了明确「决定从哪里来」这一个接缝，而不是死代码。
 * 传入参数：
 *   - d: [in] 确认或拒绝
 * 返回哪些值：无
 */
void ui_service_security_prompt_resolve(ui_security_decision_t d);

/**
 * @brief 取走用户决定
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回当前决定并清空为「尚无决定」。
 * 返回哪些值：
 *   - UI_SECURITY_DECISION_NONE: 尚无决定
 *   - UI_SECURITY_DECISION_CONFIRM / DENY: 用户已作出决定
 */
ui_security_decision_t ui_service_security_prompt_take_decision(void);

/**
 * @brief 为前台 App 创建独立的绘制画布区域
 *
 * @details
 * 传入参数：
 *   - app_name: [in] 请求创建画布的 App 名称（用于调试与资源追踪）
 * 做哪些处理：在 ui_prompt 管理的底屏上创建一个全屏、纯黑、无边框、
 *             无滚动、无内边距的 lv_obj_t 容器，并包装为不透明的
 *             ui_canvas_handle_t 返回。画布挂到底屏而非当前活动屏幕：
 *             弹窗显示时活动屏幕是弹窗自己，挂上去会随弹窗一起销毁。
 *             同一 app_name 重复创建时**复用已有句柄**，不叠出第二张画布。
 * 返回哪些值：
 *   - 非 NULL: 画布句柄创建成功
 *   - NULL: 参数为空、底屏未就绪、登记表已满（上限 8）或内存不足
 * @note 涉及 lv_* 调用，**只能在主任务的 ui_service_update() 路径上调用**。
 */
ui_canvas_handle_t ui_service_create_app_canvas(const char *app_name);

/**
 * @brief 销毁指定 App 的绘制画布区域
 *
 * @details
 * 传入参数：
 *   - canvas: [in] 由 ui_service_create_app_canvas() 返回的画布句柄
 * 做哪些处理：校验句柄确实登记在内部表中，然后调用 lv_obj_delete()
 *             销毁对应的 LVGL 对象树并从登记表移除。
 * 返回哪些值：
 *   - ESP_OK: 销毁成功
 *   - ESP_ERR_INVALID_ARG: canvas 句柄为空，或不在登记表中
 * @note 涉及 lv_* 调用，**只能在主任务的 ui_service_update() 路径上调用**。
 */
esp_err_t ui_service_destroy_app_canvas(ui_canvas_handle_t canvas);

#ifdef __cplusplus
}
#endif

#endif // UI_SERVICE_H
