/**
 * @file AppManager.h
 * @brief 应用程序生命周期管理器
 * @details 负责管理所有 App 注册、调度前台当前运行 App、后台应用暂停与恢复、以及应用间的平滑切换。
 *          同时把全局事件（触摸、BOOT 键、手势）分发给前台 App，并执行一套
 *          按 App 名称约定的默认导航路由。
 */

#ifndef APP_MANAGER_H
#define APP_MANAGER_H

#include <vector>
#include <memory>
#include <string>
#include "App.h"
#include "event_bus.h"

namespace AppFramework {

/**
 * @brief 参与默认导航路由的 App 名称常量
 *
 * @details
 * AppManager 不认识任何具体的 App 类型，只按名称找已注册的实例。因此这些
 * 名称是**跨分支的约定**，不是实现细节：屏幕主页必须叫 home，应用菜单必须
 * 叫 menu，控制中心必须叫 control，否则默认路由会找不到它（只会打一条
 * ESP_LOGW，不会崩）。
 */
namespace AppNames {
inline constexpr const char *HOME    = "home";     /**< 时钟/主界面 */
inline constexpr const char *MENU    = "menu";     /**< 应用菜单 */
inline constexpr const char *CONTROL = "control";  /**< 下拉控制中心 */
inline constexpr const char *RING    = "ring";     /**< 闹钟响铃覆盖界面（不是菜单入口） */
}  // namespace AppNames

class AppManager {
public:
    static AppManager& getInstance() {
        static AppManager instance;
        return instance;
    }

    /**
     * @brief 注册应用到管理器
     *
     * @details
     * 传入参数：
     *   - app: [in] 应用实例的共享/独占指针
     * 做哪些处理：将新 App 添加到管理列表中。
     * 返回哪些值：
     *   - ESP_OK: 注册成功
     */
    esp_err_t registerApp(std::shared_ptr<App> app);

    /**
     * @brief 开始把全局事件路由给前台 App
     *
     * @details
     * 传入参数：无
     * 做哪些处理：订阅触摸、BOOT 键与边缘手势事件；若存在名为 "home" 的 App，
     *            请求切换过去（实际的 switchToApp 发生在下一次 update()，
     *            那时所有 App 都已注册完毕）。
     *            重复调用无副作用；应在 apps_register_all() 末尾调用一次。
     * 返回哪些值：
     *   - ESP_OK: 订阅成功
     *   - 其它: event_bus_subscribe() 的错误码
     */
    esp_err_t beginEventRouting();

    /**
     * @brief 切换前台当前活动应用
     *
     * @details
     * 传入参数：
     *   - app_name: [in] 预备切换的目标应用注册标识名称
     * 做哪些处理：将旧 App 销毁，调用新 App 的 init()，将其置为前台焦点。
     * 返回哪些值：
     *   - ESP_OK: 切换成功
     *   - ESP_ERR_NOT_FOUND: 未找到目标应用
     * @note 会**立即**销毁当前 App。不要在 App 自己的回调里调用它——
     *       那等于在自己的调用栈上删掉自己。那种场合请用 requestSwitchTo()。
     */
    esp_err_t switchToApp(const std::string &app_name);

    /**
     * @brief 请求在下一帧切换前台应用（安全，可在 App 回调中调用）
     *
     * @details
     * 传入参数：
     *   - app_name: [in] 目标 App 名称
     * 做哪些处理：只记下目标名称，由下一次 update() 在没有任何 App 代码在栈上
     *            时执行真正的切换。名称未注册时打一条警告并忽略。
     * 返回哪些值：无
     */
    void requestSwitchTo(const std::string &app_name);

    /**
     * @brief 暂停当前前台应用 (切入后台)
     *
     * @details
     * 传入参数：无
     * 做哪些处理：将前台 App 状态修改为 PAUSED，暂停 UI 渲染更新。
     * 返回哪些值：
     *   - ESP_OK: 成功暂停
     */
    esp_err_t pauseCurrentApp();

    /**
     * @brief 恢复前台应用
     *
     * @details
     * 传入参数：无
     * 做哪些处理：恢复前台 App 的运行逻辑与 UI 绘图 Tick。
     * 返回哪些值：
     *   - ESP_OK: 成功恢复
     */
    esp_err_t resumeCurrentApp();

    /**
     * @brief 应用管理器轮询主 Tick
     *
     * @details
     * 传入参数：无
     * 做哪些处理：先执行挂起的应用切换，再依次触发前台 App 的 update() 与 draw()。
     * 返回哪些值：无
     */
    void update();

    /**
     * @brief 取已注册应用列表（应用菜单据此枚举条目）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：返回内部注册表的只读引用；顺序即注册顺序。
     * 返回哪些值：已注册 App 的共享指针列表
     */
    const std::vector<std::shared_ptr<App>> &getApps() const { return m_apps; }

    /**
     * @brief 取当前前台 App 的名称
     *
     * @details
     * 传入参数：无
     * 做哪些处理：没有前台 App 时返回空字符串。
     * 返回哪些值：前台 App 名称，或空串
     */
    std::string activeAppName() const;

    /**
     * @brief 按名称查找已注册的 App
     *
     * @details
     * 传入参数：
     *   - app_name: [in] App 名称
     * 做哪些处理：在注册表中线性查找。
     * 返回哪些值：
     *   - 非空: 找到的实例
     *   - nullptr: 未注册
     */
    std::shared_ptr<App> findApp(const std::string &app_name) const;

private:
    AppManager() = default;
    ~AppManager() = default;
    AppManager(const AppManager&) = delete;
    AppManager& operator=(const AppManager&) = delete;

    /** event_bus 的 C 回调入口，转调 handleGlobalEvent() */
    static void onGlobalEvent(const event_message_t *event_msg, void *user_ctx);

    /** event_bus 的闹钟事件回调入口，转调 handleTimerAlarmEvent() */
    static void onTimerAlarmEvent(const event_message_t *event_msg, void *user_ctx);

    /** 把事件交给前台 App；未被消费则执行默认导航路由 */
    void handleGlobalEvent(const event_message_t *event_msg);

    /**
     * @brief 处理闹钟触发/关闭：强制弹出或退出响铃界面
     *
     * @details
     * FIRED：若当前不是 ring，记住当前 App 名并 requestSwitchTo("ring")；
     * DISMISSED：若当前是 ring，切回记住的 App（没有记录就回 home）。
     *
     * 事件可能由 TimerService 的周期任务发布，而 requestSwitchTo() 只写一个
     * 目标名称，真正的 switchToApp() 发生在下一帧 update()。这与现有 BOOT
     * 事件的处理方式一致，也保证不会在别人的调用栈上销毁 App。
     */
    void handleTimerAlarmEvent(const event_message_t *event_msg);

    /** 执行 requestSwitchTo() 挂起的切换 */
    void applyPendingSwitch();

    std::vector<std::shared_ptr<App>> m_apps;
    std::shared_ptr<App> m_active_app{nullptr};
    std::string m_pending_app;          /**< 空串表示没有挂起的切换 */
    /**
     * 闹钟响铃前的前台 App 名称。
     *
     * @details
     * 收到 EVENT_TIMER_ALARM_FIRED 时记下当前界面，DISMISSED 后切回去。
     * 空串表示"响铃前没有前台界面"或"已经恢复过"，此时回 home。
     * 闹钟在响铃界面再次触发时不会覆盖它。
     */
    std::string m_ring_return_app;
    bool m_routing_started{false};
    /**
     * 本次 BOOT 按压已经被长按处理（长按 = 回主界面）。
     *
     * @details
     * 长按会先发 EVENT_KEY_BOOT_LONG，松开时再发 EVENT_KEY_BOOT_UP。若不放这个
     * 标记，长按回主界面之后那次"松开"会被当成一次短按，在主页上又把菜单打开。
     */
    bool m_boot_long_consumed{false};
};

} // namespace AppFramework

#endif // APP_MANAGER_H
