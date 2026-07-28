/**
 * @file AIClientApp.h
 * @brief AI Client 客户端 App 声明头文件
 */

#ifndef AI_CLIENT_APP_H
#define AI_CLIENT_APP_H

#include "App.h"

namespace Apps {

class AIClientApp : public AppFramework::App {
public:
    AIClientApp() = default;
    ~AIClientApp() override = default;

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
        return "AIClientApp";
    }
};

} // namespace Apps

#endif // AI_CLIENT_APP_H
