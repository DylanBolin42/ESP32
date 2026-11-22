/**
 * @file App.h
 * @brief 应用程序抽象纯虚基类 (Phase 4 更新：增加 UI 画布集成)
 * @details 所有独立 App（Clock, AI, Linux Monitor 等）必须继承此类并实现其生命周期钩子函数。
 *          App 通过持有 ui_canvas_handle_t 进行界面绘制，严禁直接调用 LVGL 原生 API。
 */

#ifndef APP_H
#define APP_H

#include <string>
#include "esp_err.h"
#include "event_bus.h"
#include "services/UIService.h"

namespace AppFramework {

/**
 * @brief App 运行状态枚举
 */
enum class AppState {
    UNINITIALIZED,  /**< 未初始化 */
    RUNNING,        /**< 前台运行中 */
    PAUSED,         /**< 后台挂起/暂停 */
    DESTROYED       /**< 已销毁 */
};

class App {
public:
    virtual ~App() = default;

    /**
     * @brief 初始化应用资源并申请 UI 画布
     *
     * @details
     * 传入参数：无
     * 做哪些处理：分配当前 App 所需资源；通过 ui_service_create_app_canvas()
     *             申请专属绘制区域；向 EventBus 注册感兴趣的事件。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布申请或资源分配失败
     */
    virtual esp_err_t init() = 0;

    /**
     * @brief 应用程序主逻辑 Tick 更新（每帧调用）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：状态机更新、数据刷新、定时器管理。
     * 返回哪些值：无
     */
    virtual void update() = 0;

    /**
     * @brief 应用 UI 帧绘制（每帧调用，仅允许操作 m_canvas 句柄）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：调用 UIService 通过 m_canvas 提交 LVGL 绘制指令，更新屏幕内容。
     *             严禁在此函数中直接 include 或调用任何 lv_* LVGL 原生函数。
     * 返回哪些值：无
     */
    virtual void draw() = 0;

    /**
     * @brief 系统事件到达处理回调
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] EventBus 分发的通用事件结构体指针；data 指针仅在
     *               回调期间有效，需要留存内容时必须自己拷贝
     * 做哪些处理：按事件 ID 分类响应。当前会转发给前台 App 的事件有：
     *   - EVENT_UI_TOUCH_DOWN / MOVE / UP（载荷 ui_touch_payload_t，屏幕坐标）
     *   - EVENT_UI_TOUCH_LONG_PRESS（按住满 2 秒，同一载荷；此前的 TOUCH_UP 不会再发）
     *   - EVENT_KEY_BOOT_DOWN / UP / LONG
     *   - EVENT_UI_SWIPE_DOWN / SWIPE_RIGHT
     * 返回哪些值：
     *   - true: 本 App 已处理该事件，AppManager 不再做默认处理
     *   - false: 未处理，交给 AppManager 的默认路由（见 AppManager.h）
     * @note 本回调在 event_bus 的同步分发中执行，处于 AppManager 的调用栈上。
     *       因此**不要在这里直接 switchToApp() 销毁自己**，用
     *       AppManager::getInstance().requestSwitchTo() 延迟到本帧末尾生效。
     */
    virtual bool onEvent(const event_message_t *event_msg) = 0;

    /**
     * @brief 销毁应用并释放所有资源
     *
     * @details
     * 传入参数：无
     * 做哪些处理：取消事件订阅，调用 ui_service_destroy_app_canvas() 释放画布，
     *             释放所有动态堆内存。
     * 返回哪些值：无
     */
    virtual void destroy() = 0;

    /**
     * @brief 获取应用唯一标识名称
     */
    virtual const char *getName() const = 0;

    /**
     * @brief 获取当前应用运行状态
     */
    AppState getState() const { return m_state; }

    /**
     * @brief 获取当前应用的 UI 画布句柄
     *
     * @details
     * 传入参数：无
     * 做哪些处理：返回 init() 期间由 ui_service_create_app_canvas() 分配的画布句柄。
     * 返回哪些值：
     *   - 非 NULL: 有效的画布句柄
     *   - NULL: App 未初始化或画布分配失败
     */
    ui_canvas_handle_t getCanvas() const { return m_canvas; }

protected:
    /* AppManager 负责生命周期状态机（初始化成功后才进入 RUNNING、切走时置
       DESTROYED），因此它需要能改写 m_state。把状态留在 App 内部、由派生类
       各自维护，一旦某个 App 忘记置位，update() 就会永远不画——这类静默失败
       比一个 friend 声明更难查。 */
    friend class AppManager;

    AppState          m_state  {AppState::UNINITIALIZED};
    ui_canvas_handle_t m_canvas {nullptr};  /**< App 专属 UI 绘制画布句柄 */
};

} // namespace AppFramework

#endif // APP_H
