/**
 * @file AppManager.cpp
 * @brief AppManager 实现桩
 */

#include "AppManager.h"
#include "esp_log.h"

static const char *TAG = "APP_MANAGER";

namespace AppFramework {

esp_err_t AppManager::registerApp(std::shared_ptr<App> app) {
    if (!app) return ESP_ERR_INVALID_ARG;
    m_apps.push_back(app);
    ESP_LOGI(TAG, "App 已注册（桩）: %s", app->getName());
    return ESP_OK;
}

esp_err_t AppManager::switchToApp(const std::string &app_name) {
    for (auto &app : m_apps) {
        if (app_name == app->getName()) {
            if (m_active_app) {
                m_active_app->destroy();
            }
            m_active_app = app;
            m_active_app->init();
            ESP_LOGI(TAG, "已切换到 App（桩）: %s", app_name.c_str());
            return ESP_OK;
        }
    }
    ESP_LOGE(TAG, "未找到 App: %s", app_name.c_str());
    return ESP_ERR_NOT_FOUND;
}

esp_err_t AppManager::pauseCurrentApp() {
    ESP_LOGI(TAG, "当前 App 已暂停（桩）");
    return ESP_OK;
}

esp_err_t AppManager::resumeCurrentApp() {
    ESP_LOGI(TAG, "当前 App 已恢复（桩）");
    return ESP_OK;
}

void AppManager::update() {
    if (m_active_app && m_active_app->getState() == AppState::RUNNING) {
        m_active_app->update();
        m_active_app->draw();
    }
}

} // namespace AppFramework
