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
        if (app_name != app->getName()) {
            continue;
        }
        if (m_active_app == app) {
            return ESP_OK;   /* 已经在前台，不重复 destroy/init */
        }
        if (m_active_app) {
            m_active_app->destroy();
            m_active_app->m_state = AppState::DESTROYED;
        }
        m_active_app = app;
        esp_err_t err = m_active_app->init();
        if (err != ESP_OK) {
            /* 画布或资源申请失败：不要留一个半初始化的 App 在前台。 */
            ESP_LOGE(TAG, "App 初始化失败: %s (%s)", app_name.c_str(), esp_err_to_name(err));
            m_active_app->m_state = AppState::UNINITIALIZED;
            m_active_app.reset();
            return err;
        }
        m_active_app->m_state = AppState::RUNNING;
        ESP_LOGI(TAG, "已切换到 App: %s", app_name.c_str());
        return ESP_OK;
    }
    ESP_LOGE(TAG, "未找到 App: %s", app_name.c_str());
    return ESP_ERR_NOT_FOUND;
}

esp_err_t AppManager::pauseCurrentApp() {
    if (!m_active_app || m_active_app->m_state != AppState::RUNNING) {
        return ESP_ERR_INVALID_STATE;
    }
    m_active_app->m_state = AppState::PAUSED;
    return ESP_OK;
}

esp_err_t AppManager::resumeCurrentApp() {
    if (!m_active_app || m_active_app->m_state != AppState::PAUSED) {
        return ESP_ERR_INVALID_STATE;
    }
    m_active_app->m_state = AppState::RUNNING;
    return ESP_OK;
}

void AppManager::update() {
    if (m_active_app && m_active_app->getState() == AppState::RUNNING) {
        m_active_app->update();
        m_active_app->draw();
    }
}

} // namespace AppFramework
