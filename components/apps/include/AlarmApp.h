/**
 * @file AlarmApp.h
 * @brief 闹钟 App：列表页 + 编辑页 + SD 卡铃声选择
 *
 * @details
 * 界面分三页，统一由 build_ui() 在状态变化时重建（先 ui_draw_reset），
 * 每帧只做文本比较与滚轮/滚动列表的 update()，不在帧路径上创建对象：
 *
 * - **列表页**：4 行，每行显示 ON/OFF、HH:MM、重复说明与铃声名。
 *   轻点一行切换启停；按住满 2 秒进入编辑（EVENT_UI_TOUCH_LONG_PRESS，
 *   命中行号在 TOUCH_DOWN 时记录）。
 * - **编辑页**：时/分两个 UiWheel（wrap），重复规则行（点一下在
 *   Every day → Weekdays → Weekend → Custom 之间循环，Custom 时显示
 *   Mon..Sun 七个开关），铃声行（打开滚动列表从 SD 卡曲库选歌，第一项固定
 *   为 Default），底部 Save / Cancel。
 * - **铃声选择页**：UiScrollList，数据来自 music_service_get_track()。
 *   曲库尚未扫描完时只显示 Default 并提示 Scanning...，禁止选歌，界面不卡死。
 *
 * 报警界面已经搬到独立的 RingApp（整屏覆盖，任何界面都能弹出），本 App
 * 不再订阅 EVENT_TIMER_ALARM_FIRED。
 *
 * 所有绘制都走 `services/ui_draw.h` 与 Apps::UiWheel/UiScrollList，不包含
 * lvgl.h。触摸坐标必须从事件载荷拷走；BOOT 键不消费，交给 AppManager 的
 * 默认导航。
 */

#ifndef ALARM_APP_H
#define ALARM_APP_H

#include <stdint.h>

#include "App.h"
#include "TimerAppsCommon.h"
#include "UiWidgets.h"
#include "services/MusicService.h"
#include "services/TimerService.h"
#include "services/ui_draw.h"

namespace Apps {

/**
 * @brief 闹钟配置与界面交互
 */
class AlarmApp : public AppFramework::App {
public:
    AlarmApp() = default;
    ~AlarmApp() override = default;

    /**
     * @brief 初始化画布并构建列表页
     *
     * @details
     * 传入参数：无
     * 做哪些处理：申请画布；清空配置缓存（强制首次刷新写一遍真实文本）；
     *            构建列表页。不再订阅闹钟事件——响铃界面由 RingApp 负责。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布或界面对象创建失败（画布已回滚）
     */
    esp_err_t init() override;

    /**
     * @brief 每帧更新
     *
     * @details
     * 传入参数：无
     * 做哪些处理：需要时重建界面；列表页比较 4 个闹钟配置并就地更新文本；
     *            编辑页推进两个滚轮的吸附动画；铃声页在扫描状态变化时重排
     *            列表并推进滚动。
     * 返回哪些值：无
     */
    void update() override;

    /**
     * @brief 帧绘制钩子（空实现）
     *
     * @details 传入参数：无；做哪些处理：无（更新都在 update()/事件里完成）；
     * 返回哪些值：无
     */
    void draw() override;

    /**
     * @brief 处理触摸与长按事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息
     * 做哪些处理：
     *   - 列表页：轻点行 = 切换启停；长按行满 2 秒 = 进入该行编辑；
     *   - 编辑页：滚轮拖动、重复规则循环、七天开关、铃声页、Save/Cancel；
     *   - 铃声页：滚动列表拖动/轻点选择、Cancel。
     * BOOT 键不消费，交给 AppManager 的默认导航。
     * 返回哪些值：
     *   - true: 已消费
     *   - false: 其它事件
     */
    bool onEvent(const event_message_t *event_msg) override;

    /**
     * @brief 销毁画布并清空全部句柄
     *
     * @details 传入参数：无；做哪些处理：调用 UIService 销毁画布（连带子对象），
     *            清空滚轮/列表与按钮句柄。闹钟配置保留在 TimerService 里。
     *            返回哪些值：无
     */
    void destroy() override;

    /**
     * @brief 应用名称（应用菜单的显示条目来源）
     */
    const char *getName() const override { return "alarm"; }

private:
    /** 当前页面 */
    enum class Page : uint8_t {
        LIST = 0,   /**< 闹钟列表 */
        EDIT,       /**< 编辑单个闹钟 */
        PICKER,     /**< 从曲库选择铃声 */
    };

    /** 重复规则的四种快捷模式 */
    enum class RepeatMode : uint8_t {
        EVERY = 0,   /**< 每天（days_mask = 0） */
        WEEKDAYS,    /**< 周一至周五 */
        WEEKEND,     /**< 周六、周日 */
        CUSTOM,      /**< 逐天选择 */
    };

    /** 列表页的一行 */
    struct ListRow {
        ui_item_handle_t bg{nullptr};
        ui_item_handle_t on_label{nullptr};
        ui_item_handle_t off_label{nullptr};
        ui_item_handle_t time_label{nullptr};
        ui_item_handle_t repeat_label{nullptr};
        ui_item_handle_t ring_label{nullptr};
        int32_t x{0};
        int32_t y{0};
        int32_t w{0};
        int32_t h{0};

        /** @brief 判断坐标是否落在整行内（轻点切换、长按编辑都按整行命中） */
        bool contains(int32_t px, int32_t py) const {
            return px >= x && px < (x + w) && py >= y && py < (y + h);
        }
    };

    /** 自定义重复里的一天开关 */
    struct DayChip {
        TimerUi::Button button;
        uint8_t bit{0};   /**< days_mask 里的 bit0=周一 … bit6=周日 */
    };

    /* ---- 生命周期 ---- */
    esp_err_t build_ui();
    esp_err_t build_list();
    esp_err_t build_edit();
    esp_err_t build_picker();
    void reset_view_handles();

    /* ---- 列表页 ---- */
    void refresh_list();
    void enter_edit(uint8_t index);
    void toggle_alarm(uint8_t index);

    /* ---- 编辑页 ---- */
    void sync_edit_values_from_wheels();
    void cycle_repeat();
    void toggle_day(uint8_t bit);
    RepeatMode repeat_mode_from_mask(uint8_t mask) const;
    void repeat_display_text(uint8_t mask, bool edit_form, char *out, size_t cap) const;
    void open_picker();
    void save_edit();

    /* ---- 铃声选择页 ---- */
    static void bind_picker_row(void *ctx, int index, char *primary, size_t primary_cap,
                                char *secondary, size_t secondary_cap);
    void select_ringtone(int index);

    /* ---- 触摸分发 ---- */
    void handle_touch_down(const ui_touch_payload_t &touch);
    void handle_touch_move(const ui_touch_payload_t &touch);
    void handle_touch_up(const ui_touch_payload_t &touch);
    void handle_long_press(const ui_touch_payload_t &touch);

    /* ---- 页面与刷新 ---- */
    Page m_page{Page::LIST};
    bool m_need_rebuild{false};

    ui_item_handle_t m_title{nullptr};
    ui_item_handle_t m_hint{nullptr};

    /* ---- 列表页 ---- */
    ListRow m_rows[TIMER_SERVICE_ALARM_COUNT];
    timer_alarm_t m_cached[TIMER_SERVICE_ALARM_COUNT]{};
    bool m_cache_valid[TIMER_SERVICE_ALARM_COUNT]{};
    bool m_on_visible[TIMER_SERVICE_ALARM_COUNT]{};
    bool m_off_visible[TIMER_SERVICE_ALARM_COUNT]{};
    char m_row_time_text[TIMER_SERVICE_ALARM_COUNT][8]{};
    char m_row_repeat_text[TIMER_SERVICE_ALARM_COUNT][64]{};
    char m_row_ring_text[TIMER_SERVICE_ALARM_COUNT][64]{};
    bool m_config_error_logged{false};

    /* ---- 触摸 ---- */
    int32_t m_touch_x{0};
    int32_t m_touch_y{0};
    bool    m_touch_valid{false};
    int8_t  m_down_row{-1};   /**< TOUCH_DOWN 命中的列表行；-1 表示没命中 */

    /* ---- 编辑页 ---- */
    uint8_t    m_edit_index{0xFF};
    uint8_t    m_edit_hours{7};
    uint8_t    m_edit_minutes{0};
    bool       m_edit_enabled{false};
    uint8_t    m_edit_days{0};         /**< 正在编辑的 days_mask */
    uint8_t    m_custom_days{0x1F};    /**< 进入 Custom 时使用的掩码 */
    RepeatMode m_repeat_mode{RepeatMode::EVERY};
    char       m_edit_ringtone[MUSIC_PATH_MAX]{};

    UiWheel m_hour_wheel;
    UiWheel m_minute_wheel;
    bool    m_wheels_created{false};

    TimerUi::Button m_repeat_button;
    TimerUi::Button m_ringtone_button;
    TimerUi::Button m_save_button;
    TimerUi::Button m_cancel_button;
    DayChip         m_day_chips[7];

    /* ---- 铃声选择页 ---- */
    UiScrollList    m_ringtone_list;
    bool            m_list_created{false};
    TimerUi::Button m_picker_cancel;
    ui_item_handle_t m_picker_status{nullptr};
    int             m_picker_scan_state{-1};
    uint16_t        m_picker_song_count{0};
    bool            m_list_dragging{false};
};

}  // namespace Apps

#endif // ALARM_APP_H
