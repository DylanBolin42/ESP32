/**
 * @file StopwatchApp.h
 * @brief 秒表 App
 *
 * @details
 * 界面元素：大字已用时间（MM:SS.cc）、Start/Pause、Lap、Reset，以及最近
 * 6 条分圈。计时状态由 TimerService 持有，App 被切走后秒表继续走。
 *
 * ## BOOT 键语义（单一按键、三种动作）
 *
 * | 秒表状态 | BOOT 按下 |
 * | :--- | :--- |
 * | 未开始（IDLE） | 开始计时 |
 * | 运行中（RUNNING） | 计一次分圈 |
 * | 暂停中（PAUSED） | 继续计时 |
 *
 * `onEvent()` 对 EVENT_KEY_BOOT_DOWN 返回 true，**消费**该事件，避免
 * AppManager 把它当成"回主页"。
 *
 * 触摸坐标必须从事件载荷拷走：指针只在 event_bus 同步回调期间有效。
 */

#ifndef STOPWATCH_APP_H
#define STOPWATCH_APP_H

#include <stdint.h>

#include "App.h"
#include "TimerAppsCommon.h"
#include "services/TimerService.h"
#include "services/ui_draw.h"

namespace Apps {

/** 界面显示的分圈条数 */
#define STOPWATCH_VISIBLE_LAPS 6

/**
 * @brief 秒表界面与触摸交互
 */
class StopwatchApp : public AppFramework::App {
public:
    StopwatchApp() = default;
    ~StopwatchApp() override = default;

    /**
     * @brief 初始化画布与静态界面
     *
     * @details
     * 传入参数：无
     * 做哪些处理：申请画布，创建标题、大字时间、状态行、三个按钮与 6 条
     *            分圈标签（先隐藏），再从服务刷新一次。不会复位秒表。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布或界面对象创建失败（画布已回滚）
     */
    esp_err_t init() override;

    /**
     * @brief 每帧读服务状态并刷新文本
     *
     * @details
     * 传入参数：无
     * 做哪些处理：已用时间只在百分秒字符串变化时更新；按钮文字随状态变化；
     *            分圈总数变化时才重排最近 6 条。
     * 返回哪些值：无
     */
    void update() override;

    /**
     * @brief 帧绘制钩子（空实现）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：无；文本已在 update() 里就地更新。
     * 返回哪些值：无
     */
    void draw() override;

    /**
     * @brief 处理触摸与 BOOT 事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息
     * 做哪些处理：触摸抬起时命中 Start/Pause、Lap、Reset；BOOT 按下按上表
     *            的三种语义处理并消费事件。
     * 返回哪些值：
     *   - true: 已消费
     *   - false: 其它事件
     */
    bool onEvent(const event_message_t *event_msg) override;

    /**
     * @brief 销毁画布并清空句柄
     *
     * @details
     * 传入参数：无
     * 做哪些处理：销毁画布，句柄置空；不改动秒表状态。
     * 返回哪些值：无
     */
    void destroy() override;

    /**
     * @brief 应用名称（应用菜单的显示条目来源）
     */
    const char *getName() const override { return "stopwatch"; }

private:
    /** @brief 创建全部界面对象，失败返回 ESP_FAIL */
    esp_err_t build_ui();

    /** @brief 刷新时间、状态与按钮文字 */
    void refresh_from_service();

    /** @brief 分圈总数变化时重排最近 6 条 */
    void refresh_laps();

    ui_item_handle_t m_title{nullptr};
    ui_item_handle_t m_elapsed_label{nullptr};
    ui_item_handle_t m_state_label{nullptr};

    TimerUi::Button m_start;
    TimerUi::Button m_lap;
    TimerUi::Button m_reset;

    ui_item_handle_t m_lap_labels[STOPWATCH_VISIBLE_LAPS]{};
    bool m_lap_visible[STOPWATCH_VISIBLE_LAPS]{};
    char m_lap_text[STOPWATCH_VISIBLE_LAPS][32]{};

    char m_elapsed_text[24]{};
    char m_state_text[24]{};
    char m_start_text[16]{};
    uint32_t m_lap_count_cached{0xFFFFFFFFu};  /**< 强制首次刷新 */

    int32_t m_touch_x{0};
    int32_t m_touch_y{0};
    bool    m_touch_valid{false};
};

}  // namespace Apps

#endif // STOPWATCH_APP_H
