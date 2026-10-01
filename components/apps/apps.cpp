/**
 * @file apps.cpp
 * @brief 应用集中注册与初始化实现 (Phase 6 扩充：集成 ClockApp, AIClientApp, LinuxMonitorApp)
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

    ESP_LOGI(TAG, "All Apps (Clock, AIClient, LinuxMonitor) registered successfully to AppManager");
    return ESP_OK;
}
