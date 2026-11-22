/**
 * @file RingApp.h
 * @brief 闹钟响铃覆盖界面
 *
 * @details
 * 这是一个**不是给用户点的入口**的 App：它不出现在应用菜单里，只由
 * AppManager 在收到 EVENT_TIMER_ALARM_FIRED 时请求切换过来，整屏覆盖当前
 * 界面（包括音乐、控制中心等）。关闭方式只有两种：轻点 Dismiss，或短按
 * BOOT；关闭后由 AppManager 切回闹钟触发前记住的那个 App。
 *
 * 本 App 不订阅闹钟事件：时间与铃声名在 init() 时通过 TimerService 的
 * getter 读取（此时 TimerService 已经置好"等待关闭"状态）。所有绘制走
 * `services/ui_draw.h`，不包含 lvgl.h。
 */

#ifndef RING_APP_H
#define RING_APP_H

#include <stdint.h>

#include "App.h"
#include "TimerAppsCommon.h"
#include "services/TimerService.h"
#include "services/ui_draw.h"

namespace Apps {

/**
 * @brief 整屏响铃界面
 */
class RingApp : public AppFramework::App {
public:
    RingApp() = default;
    ~RingApp() override = default;

    /**
     * @brief 申请画布并绘制响铃界面
     *
     * @details
     * 传入参数：无
     * 做哪些处理：申请画布；从 TimerService 取当前待关闭闹钟的索引与配置；
     *            整屏绘制 Alarm、HH:MM、铃声名与 Dismiss 按钮。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布或界面对象创建失败（画布已回滚）
     */
    esp_err_t init() override;

    /**
     * @brief 每帧更新（无逻辑）
     *
     * @details 传入参数：无；做哪些处理：无；返回哪些值：无
     */
    void update() override;

    /**
     * @brief 帧绘制钩子（空实现）
     *
     * @details 传入参数：无；做哪些处理：无；返回哪些值：无
     */
    void draw() override;

    /**
     * @brief 处理 Dismiss / BOOT 事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息
     * 做哪些处理：
     *   - 轻点 Dismiss 或短按 BOOT：关闭闹钟并请求返回原界面；
     *   - 消耗触摸与右滑/下拉手势，避免用户在响铃期间误切走。
     * 返回哪些值：
     *   - true: 已消费
     *   - false: 其它事件
     */
    bool onEvent(const event_message_t *event_msg) override;

    /**
     * @brief 销毁画布并清空句柄
     *
     * @details 传入参数：无；做哪些处理：销毁画布；返回哪些值：无
     */
    void destroy() override;

    /**
     * @brief 应用注册名（不出现在应用菜单里）
     */
    const char *getName() const override { return "ring"; }

private:
    /** @brief 创建整屏界面对象，失败返回 ESP_FAIL */
    esp_err_t build_ui();

    /** @brief 关闭当前闹钟；DISMISSED 事件会让 AppManager 切回原界面 */
    void dismiss();

    ui_item_handle_t m_bg{nullptr};
    ui_item_handle_t m_title{nullptr};
    ui_item_handle_t m_time_label{nullptr};
    ui_item_handle_t m_ring_label{nullptr};
    ui_item_handle_t m_hint{nullptr};
    TimerUi::Button  m_dismiss;

    int32_t m_touch_x{0};
    int32_t m_touch_y{0};
    bool    m_touch_valid{false};
};

}  // namespace Apps

#endif // RING_APP_H
