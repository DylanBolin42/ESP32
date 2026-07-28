/**
 * @file AppManager.h
 * @brief 应用程序生命周期管理器
 * @details 负责管理所有 App 注册、调度前台当前运行 App、后台应用暂停与恢复、以及应用间的平滑切换。
 */

#ifndef APP_MANAGER_H
#define APP_MANAGER_H

#include <vector>
#include <memory>
#include <string>
#include "App.h"

namespace AppFramework {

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
     * @brief 切换前台当前活动应用
     * 
     * @details
     * 传入参数：
     *   - app_name: [in] 预备切换的目标应用注册标识名称
     * 做哪些处理：将旧 App 挂起或销毁，调用新 App 的 init()/resume()，将其置为前台焦点。
     * 返回哪些值：
     *   - ESP_OK: 切换成功
     *   - ESP_ERR_NOT_FOUND: 未找到目标应用
     */
    esp_err_t switchToApp(const std::string &app_name);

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
     * 做哪些处理：被 main 循环定期调用，依次触发前台 App 的 update() 与 draw()。
     * 返回哪些值：无
     */
    void update();

private:
    AppManager() = default;
    ~AppManager() = default;
    AppManager(const AppManager&) = delete;
    AppManager& operator=(const AppManager&) = delete;

    std::vector<std::shared_ptr<App>> m_apps;
    std::shared_ptr<App> m_active_app{nullptr};
};

} // namespace AppFramework

#endif // APP_MANAGER_H
