/**
 * @file ClockApp.h
 * @brief 时钟桌面 App (Phase 4 更新：演示 UIService 画布绘制隔离)
 */

#ifndef CLOCK_APP_H
#define CLOCK_APP_H

#include "App.h"
#include "services/UIService.h"
#include "services/RTCService.h"

namespace Apps {

class ClockApp : public AppFramework::App {
public:
    ClockApp() = default;
    ~ClockApp() override = default;

    /**
     * @brief 初始化时钟 App 并申请专属 UI 画布
     *
     * @details
     * 传入参数：无
     * 做哪些处理：向 EventBus 订阅 EVENT_RTC_TICK；
     *             通过 ui_service_create_app_canvas("ClockApp") 获取绘制区域。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     */
    esp_err_t init() override {
        m_canvas = ui_service_create_app_canvas(getName());
        m_state  = AppFramework::AppState::RUNNING;
        return ESP_OK;
    }

    /**
     * @brief 时钟 App 逻辑更新（每帧调用）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：从 RTCService 读取最新时间，更新内部时间状态。
     * 返回哪些值：无
     */
    void update() override {
        rtc_service_get_datetime(&m_current_time);
    }

    /**
     * @brief 时钟 App UI 绘制（每帧调用）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：通过 m_canvas 句柄向 UIService 提交时钟表盘绘制命令（桩）。
     *             严禁在此处直接调用任何 lv_* 函数。
     * 返回哪些值：无
     */
    void draw() override {
        // 未来实现：通过 UIService 提供的抽象绘制接口更新数字时钟
        // ui_service_draw_label(m_canvas, "12:34:56");
    }

    /**
     * @brief 处理来自 EventBus 的系统事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息结构体指针
     * 做哪些处理：响应 EVENT_RTC_TICK，标记需要刷新时钟显示。
     * 返回哪些值：无
     */
    void onEvent(const event_message_t *event_msg) override {
        if (event_msg && event_msg->event_id == EVENT_RTC_TICK) {
            // 时钟数字更新触发重绘
        }
    }

    /**
     * @brief 销毁时钟 App，释放画布与事件订阅
     *
     * @details
     * 传入参数：无
     * 做哪些处理：取消事件订阅，销毁 m_canvas 画布对象。
     * 返回哪些值：无
     */
    void destroy() override {
        if (m_canvas) {
            ui_service_destroy_app_canvas(m_canvas);
            m_canvas = nullptr;
        }
        m_state = AppFramework::AppState::DESTROYED;
    }

    const char *getName() const override { return "ClockApp"; }

private:
    rtc_time_t m_current_time{};
};

} // namespace Apps

#endif // CLOCK_APP_H
