/**
 * @file apps.cpp
 * @brief 应用集中注册与初始化桩实现
 */

#include "esp_log.h"
#include "AppManager.h"

static const char *TAG = "APPS_INIT";

/**
 * @brief 注册并初始化所有板载独立应用
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：向 AppManager 注册 ClockApp, AIClientApp, LinuxMonitorApp。
 * 返回哪些值：
 *   - ESP_OK: 注册成功
 */
extern "C" esp_err_t apps_register_all(void) {
    ESP_LOGI(TAG, "All Apps registered to AppManager (Stub)");
    return ESP_OK;
}
