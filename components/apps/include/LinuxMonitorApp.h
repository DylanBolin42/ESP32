/**
 * @file LinuxMonitorApp.h
 * @brief Linux 桌面状态监控 App 声明头文件
 */

#ifndef LINUX_MONITOR_APP_H
#define LINUX_MONITOR_APP_H

#include "App.h"

namespace Apps {

class LinuxMonitorApp : public AppFramework::App {
public:
    LinuxMonitorApp() = default;
    ~LinuxMonitorApp() override = default;

    esp_err_t init() override {
        m_state = AppFramework::AppState::RUNNING;
        return ESP_OK;
    }

    void update() override {}
    void draw() override {}
    void onEvent(const event_message_t *event_msg) override {}
    void destroy() override {
        m_state = AppFramework::AppState::DESTROYED;
    }

    const char* getName() const override {
        return "LinuxMonitorApp";
    }
};

} // namespace Apps

#endif // LINUX_MONITOR_APP_H
