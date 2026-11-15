/**
 * @file AlarmApp.h
 * @brief 闹钟 App
 *
 * @details
 * 界面元素：4 个闹钟条目（时间、ON/OFF）、每条的 H−/H+/M−/M+ 调整按钮；
 * 闹钟触发时切换到整屏报警页（"Alarm" + 时间 + Dismiss）。
 *
 * ## 事件
 *
 * 本 App 在 `init()` 里直接 `event_bus_subscribe(EVENT_TIMER_ALARM_FIRED)`，
 * 在 `destroy()` 里 `event_bus_unsubscribe()`：AppManager 只转发触摸/按键/
 * 手势这几类事件，闹钟事件必须由 App 自己订阅。
 *
 * 回调运行在 TimerService 的周期任务上（event_bus 同步分发），因此回调
 * **只把载荷拷进静态槽位并置标志**，所有 ui_draw 调用都留到主任务的
 * `update()` 里做。
 *
 * ## 已知边界
 *
 * 订阅只在 App 处于初始化状态时存在。闹钟到点时如果用户不在本界面，
 * TimerService 仍会响铃并发布事件，但整屏报警页不会出现；用户打开闹钟
 * App 后可以看到配置。要做到"任何界面都强制弹出报警页"，需要一个全局
 * 报警界面（UIService 层）而不是某个 App。
 *
 * 触摸坐标必须从事件载荷拷走；BOOT 键不消费，交给 AppManager 的默认导航。
 */

#ifndef ALARM_APP_H
#define ALARM_APP_H

#include <stdint.h>

#include "App.h"
#include "TimerAppsCommon.h"
#include "services/TimerService.h"
#include "services/ui_draw.h"

namespace Apps {

/**
 * @brief 闹钟界面与触摸交互
 */
class AlarmApp : public AppFramework::App {
public:
    AlarmApp() = default;
    ~AlarmApp() override = default;

    /**
     * @brief 初始化画布、静态界面与事件订阅
     *
     * @details
     * 传入参数：无
     * 做哪些处理：申请画布；为 4 个闹钟各创建一行（背景、时间、ON/OFF、
     * 4 个调整按钮）；创建默认隐藏的报警页；订阅
     * EVENT_TIMER_ALARM_FIRED。任一界面对象或订阅失败都会回滚画布。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布或界面对象创建失败
     *   - 其它: 事件订阅失败的错误码
     */
    esp_err_t init() override;

    /**
     * @brief 每帧处理待显示报警并刷新配置文本
     *
     * @details
     * 传入参数：无
     * 做哪些处理：先在锁内取走事件回调留下的待显示载荷（只拷数据）；
     *            报警页可见时不再刷新列表，否则读 4 个闹钟配置并在变化时
     *            更新文本与 ON/OFF 可见性。
     * 返回哪些值：无
     */
    void update() override;

    /**
     * @brief 帧绘制钩子（空实现）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：无；文本已在 update() 里就地更新，状态切换在事件/触摸
     *            处理时完成。
     * 返回哪些值：无
     */
    void draw() override;

    /**
     * @brief 处理触摸事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息
     * 做哪些处理：
     *   - 报警页：只有 Dismiss 按钮响应；
     *   - 列表页：点 ON/OFF 区域切换启用状态，点 H−/H+/M−/M+ 调整时间。
     * BOOT 键不消费，交给默认导航。
     * 返回哪些值：
     *   - true: 已消费（本 App 拥有全部触摸）
     *   - false: 按键等其它事件
     */
    bool onEvent(const event_message_t *event_msg) override;

    /**
     * @brief 取消订阅、销毁画布并清空句柄
     *
     * @details
     * 传入参数：无
     * 做哪些处理：先 event_bus_unsubscribe()（避免回调写进正在销毁的
     * 状态），再销毁画布。闹钟配置与响铃状态保留在服务里，不受影响。
     * 返回哪些值：无
     */
    void destroy() override;

    /**
     * @brief 应用名称（应用菜单的显示条目来源）
     */
    const char *getName() const override { return "alarm"; }

private:
    /**
     * @brief 一行闹钟的全部界面对象与触摸几何
     */
    struct AlarmRow {
        TimerUi::Button hour_minus;
        TimerUi::Button hour_plus;
        TimerUi::Button minute_minus;
        TimerUi::Button minute_plus;
        ui_item_handle_t bg{nullptr};
        ui_item_handle_t time_label{nullptr};
        ui_item_handle_t on_label{nullptr};
        ui_item_handle_t off_label{nullptr};
        int32_t x{0};
        int32_t y{0};
        int32_t w{0};
        int32_t h{0};

        /** @brief 左侧是否落在 ON/OFF 切换区内（宽 88 px） */
        bool contains_toggle(int32_t px, int32_t py) const {
            return px >= x && px < (x + 88) && py >= y && py < (y + h);
        }
    };

    /** @brief 创建全部界面对象，失败返回 ESP_FAIL */
    esp_err_t build_ui();

    /** @brief 读 4 个闹钟配置，有变化才更新文本与 ON/OFF */
    void refresh_alarms();

    /** @brief 在列表页与报警页之间切换可见性 */
    void apply_alarm_screen(bool active);

    /** @brief 关闭当前响铃并回到列表页 */
    void dismiss_alarm();

    ui_item_handle_t m_title{nullptr};
    AlarmRow m_rows[TIMER_SERVICE_ALARM_COUNT];

    ui_item_handle_t m_alarm_bg{nullptr};
    ui_item_handle_t m_alarm_title{nullptr};
    ui_item_handle_t m_alarm_time_label{nullptr};
    ui_item_handle_t m_alarm_hint{nullptr};
    TimerUi::Button m_dismiss;

    timer_alarm_t m_cached[TIMER_SERVICE_ALARM_COUNT]{};
    bool m_on_visible[TIMER_SERVICE_ALARM_COUNT]{};
    bool m_off_visible[TIMER_SERVICE_ALARM_COUNT]{};
    char m_row_time_text[TIMER_SERVICE_ALARM_COUNT][8]{};
    char m_alarm_time_text[8]{};

    bool m_alarm_screen{false};      /**< 当前是否显示报警页 */
    bool m_subscribed{false};        /**< 是否成功注册了闹钟事件订阅 */
    bool m_config_error_logged{false};
    uint8_t m_fired_index{0xFF};     /**< 正在报警的闹钟索引 */

    int32_t m_touch_x{0};
    int32_t m_touch_y{0};
    bool    m_touch_valid{false};
};

}  // namespace Apps

#endif // ALARM_APP_H
