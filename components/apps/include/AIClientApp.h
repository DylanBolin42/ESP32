/**
 * @file AIClientApp.h
 * @brief AI Client 桌面助手 App 桩
 * @details 作为桌面 AI 语音与文本交互客户端，展示 App 层如何通过 UIService 和 AIService 进行业务交互。
 *          严格遵循架构隔离规范，绝不直接引用 hal/、drivers/ 或 lvgl.h。
 */

#ifndef AI_CLIENT_APP_H
#define AI_CLIENT_APP_H

#include "App.h"
#include "services/UIService.h"
#include "services/NotificationService.h"
#include "esp_log.h"

namespace Apps {

class AIClientApp : public AppFramework::App {
public:
    AIClientApp() = default;
    ~AIClientApp() override = default;

    /**
     * @brief 初始化 AI Client App 并向 UIService 申请绘制画布
     *
     * @details
     * 传入参数：无
     * 做哪些处理：申请 App 专有 UI 画布；初始化 AI 交互会话状态机。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     */
    esp_err_t init() override {
        m_canvas = ui_service_create_app_canvas(getName());
        m_state  = AppFramework::AppState::RUNNING;
        m_is_listening = false;
        ESP_LOGI(getName(), "AIClientApp initialized with UI canvas");
        return ESP_OK;
    }

    /**
     * @brief 逻辑轮询更新（每帧调用）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：轮询与 AIService 的底层数据通信状态。
     * 返回哪些值：无
     */
    void update() override {
        if (m_is_listening) {
            // 模拟 AI 语音流式接收或交互思考中
        }
    }

    /**
     * @brief UI 画布内容重绘（每帧调用）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：通过 m_canvas 向 UIService 提交 AI 助手说话/听取状态动效。
     *             严禁直接调用任何 lv_* 函数。
     * 返回哪些值：无
     */
    void draw() override {
        // 抽象 UI 绘制：使用 m_canvas 向 UIService 提交波形/文本框
    }

    /**
     * @brief 响应 EventBus 系统事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息体指针
     * 做哪些处理：捕获按键或语音触发事件，发起 AI 对话，通过 Toast 展示状态。
     * 返回哪些值：无
     */
    void onEvent(const event_message_t *event_msg) override {
        if (!event_msg) return;

        if (event_msg->event_id == EVENT_KEY_PRESSED) {
            m_is_listening = !m_is_listening;
            const char *status_msg = m_is_listening ? "AI Listening..." : "AI Processing...";
            ESP_LOGI(getName(), "[Event] Button pressed → %s", status_msg);
            
            // 发送 Toast 提示
            ui_service_show_toast("AI Assistant", status_msg, 2000, UI_TOAST_POS_TOP);
        }
    }

    /**
     * @brief 销毁应用并释放 UI 画布
     *
     * @details
     * 传入参数：无
     * 做哪些处理：调用 ui_service_destroy_app_canvas() 销毁画布，重置状态。
     * 返回哪些值：无
     */
    void destroy() override {
        if (m_canvas) {
            ui_service_destroy_app_canvas(m_canvas);
            m_canvas = nullptr;
        }
        m_state = AppFramework::AppState::DESTROYED;
        ESP_LOGI(getName(), "AIClientApp destroyed, canvas released");
    }

    const char *getName() const override { return "AIClientApp"; }

private:
    bool m_is_listening{false};
};

} // namespace Apps

#endif // AI_CLIENT_APP_H
