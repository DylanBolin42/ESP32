/**
 * @file CountdownApp.h
 * @brief 倒计时 App
 *
 * @details
 * 界面元素：大字剩余时间、+1 min / +10 s / −10 s 调整、Start/Pause、Reset。
 * 计时状态**不在本类里**：真正的时间由 TimerService 维护，本 App 被切走
 * （`destroy()`）后倒计时继续走，回来时只是重新读服务状态并重建界面。
 *
 * 设时长入口：**在大字时间区域长按 2 秒**打开滚轮浮层（时/分/秒三个
 * `Apps::UiWheel`），用 Set / Cancel 关闭。浮层打开期间底层按钮不响应触摸，
 * BOOT 短按也被忽略（避免误启动倒计时），必须先关闭浮层。
 *
 * BOOT 键（浮层关闭时）：松开 = 开始 / 暂停，并由 `onEvent()` 返回 true
 * **消费**该事件，避免 AppManager 把它当成"回主页"。
 *
 * 触摸：不创建 LVGL 控件，按钮矩形由本类维护，在 EVENT_UI_TOUCH_UP 的
 * 坐标上做命中判定；坐标必须从事件载荷拷走，指针只在回调期间有效。
 */

#ifndef COUNTDOWN_APP_H
#define COUNTDOWN_APP_H

#include "App.h"
#include "TimerAppsCommon.h"
#include "UiWidgets.h"
#include "services/TimerService.h"
#include "services/ui_draw.h"

namespace Apps {

/**
 * @brief 倒计时界面与触摸交互
 */
class CountdownApp : public AppFramework::App {
public:
    CountdownApp() = default;
    ~CountdownApp() override = default;

    /**
     * @brief 初始化画布与静态界面
     *
     * @details
     * 传入参数：无
     * 做哪些处理：申请全屏画布；创建标题、大字时间、状态行、调整/启停/复位
     *            按钮与 BOOT 提示；随后从 TimerService 读一次状态刷新文本。
     *            重复 init() 是安全的（切走再回来会走这条路径），但**不会**
     *            复位计时。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布或任一界面对象创建失败（已回滚画布）
     */
    esp_err_t init() override;

    /**
     * @brief 每帧从服务读状态并按需更新文本
     *
     * @details
     * 传入参数：无
     * 做哪些处理：读剩余时间、运行/归零标志，只在文本真正变化时调用
     *            ui_draw_text_update()；滚轮浮层打开时同时推进三个滚轮的
     *            吸附动画。浮层对象只在打开时创建一次，不在每帧创建。
     * 返回哪些值：无
     */
    void update() override;

    /**
     * @brief 帧绘制钩子（本 App 为空实现）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：所有状态变化已在 update() 里用就地更新完成，这里不创建
     *            任何对象，避免每帧分配。
     * 返回哪些值：无
     */
    void draw() override;

    /**
     * @brief 处理触摸与 BOOT 事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息；触摸载荷只在回调期间有效
     * 做哪些处理：
     *   - 大字时间区域长按 2 秒打开滚轮浮层；
     *   - 浮层打开时：DOWN 命中滚轮即开始拖动，MOVE/UP 转发给该滚轮；
     *     UP 判 Set / Cancel；底层按钮不响应，BOOT 短按被忽略；
     *   - 浮层关闭时：TOUCH_UP 按抬起点做按钮命中判定，BOOT 短按切换开始/暂停。
     * 返回哪些值：
     *   - true: 已消费
     *   - false: 其它事件，交给 AppManager 默认路由
     */
    bool onEvent(const event_message_t *event_msg) override;

    /**
     * @brief 销毁画布并清空句柄
     *
     * @details
     * 传入参数：无
     * 做哪些处理：作废滚轮句柄，再销毁本 App 的画布（连带其中所有对象）。
     *            **刻意不改动计时服务状态**，这正是离开界面后计时继续的原因。
     * 返回哪些值：无
     */
    void destroy() override;

    /**
     * @brief 应用名称（应用菜单的显示条目来源）
     */
    const char *getName() const override { return "countdown"; }

private:
    /** 浮层滚轮个数：时 / 分 / 秒 */
    static constexpr int kPickerWheelCount = 3;

    /** @brief 创建全部底层界面对象，失败返回 ESP_FAIL */
    esp_err_t build_ui();

    /** @brief 从服务读状态并刷新文本/可见性 */
    void refresh_from_service();

    /** @brief 开始或暂停（BOOT 与 Start 按钮共用） */
    void toggle_start_pause();

    /** @brief 打开时长滚轮浮层（创建对象并读取当前配置时长） */
    void open_picker();

    /** @brief 关闭浮层：销毁滚轮句柄，清空画布后重建底层界面 */
    void close_picker();

    /** @brief 每帧推进三个滚轮 */
    void update_picker();

    /** @brief 把滚轮选中的时分秒写入计时服务并关闭浮层 */
    void apply_picker();

    /** @brief 浮层触摸按下：先判滚轮，再记录拖动目标 */
    void picker_touch_down(int32_t x, int32_t y);
    /** @brief 浮层触摸移动：转发给当前拖动的滚轮 */
    void picker_touch_move(int32_t x, int32_t y);
    /** @brief 浮层触摸抬起：结束拖动或判定 Set / Cancel */
    void picker_touch_up(int32_t x, int32_t y);

    ui_item_handle_t m_title{nullptr};
    ui_item_handle_t m_time_label{nullptr};
    ui_item_handle_t m_done_label{nullptr};
    ui_item_handle_t m_status_label{nullptr};
    ui_item_handle_t m_hint_label{nullptr};

    TimerUi::Button m_add_minute;
    TimerUi::Button m_add_ten_seconds;
    TimerUi::Button m_sub_ten_seconds;
    TimerUi::Button m_start;
    TimerUi::Button m_reset;

    /* ---- 时长滚轮浮层（打开时创建，关闭时随画布重置销毁） ---- */
    bool             m_picker_open{false};
    UiWheel          m_picker_wheels[kPickerWheelCount];
    TimerUi::Button  m_picker_set;
    TimerUi::Button  m_picker_cancel;
    int              m_drag_wheel{-1};  /**< 当前拖动中的滚轮下标，-1 = 无 */

    bool m_time_visible{true};   /**< 是否正在显示大字时间 */
    bool m_done_visible{false};  /**< 是否正在显示 "Time's up" */
    char m_time_text[24]{};      /**< 大字时间文本缓存 */
    char m_status_text[32]{};    /**< 状态行文本缓存 */
    char m_start_text[16]{};     /**< Start 按钮文字缓存 */

    int32_t m_touch_x{0};
    int32_t m_touch_y{0};
    bool    m_touch_valid{false};
};

} // namespace Apps

#endif // COUNTDOWN_APP_H
