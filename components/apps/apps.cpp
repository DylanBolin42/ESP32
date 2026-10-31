/**
 * @file apps.cpp
 * @brief 应用集中注册与初始化实现
 *
 * @details
 * 注册 ClockApp / AIClientApp / LinuxMonitorApp 三个占位 App。
 * 三者目前都只打日志、不绘制界面，也没有任何代码调用 switchToApp() 把它们
 * 切到前台——屏幕上的一切由 UIService（空闲画面与安全确认弹窗）负责。
 * 保留注册是为了让 App 框架的生命周期随时可验证，而不是因为它们已经可用。
 */

#include "esp_log.h"
#include "AppManager.h"
#include "ClockApp.h"
#include "AIClientApp.h"
#include "LinuxMonitorApp.h"

static const char *TAG = "APPS_INIT";

/**
 * @brief 注册并初始化所有板载独立应用
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：向 AppManager 统一注册 ClockApp, AIClientApp, LinuxMonitorApp 实例。
 * 返回哪些值：
 *   - ESP_OK: 注册成功
 */
extern "C" esp_err_t apps_register_all(void) {
    auto &mgr = AppFramework::AppManager::getInstance();

    mgr.registerApp(std::make_shared<Apps::ClockApp>());
    mgr.registerApp(std::make_shared<Apps::AIClientApp>());
    mgr.registerApp(std::make_shared<Apps::LinuxMonitorApp>());

    ESP_LOGI(TAG, "全部 App（Clock、AIClient、LinuxMonitor）已注册到 AppManager");
    return ESP_OK;
}
