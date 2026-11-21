/**
 * @file HomeApp.h
 * @brief 主界面：RTC 时钟与触摸设时
 *
 * @details
 * 时钟与设时界面全部通过 `services/ui_draw.h` 绘制。App 层不包含 `lvgl.h`、
 * 也不包含 `hal_layer/` 或 `drivers/` 头文件：时间来自 `RTCService`。
 *
 * 该 App 的注册名必须恰好是 `AppNames::HOME`（"home"），否则
 * `AppManager` 的默认导航路由找不到它。
 */

#ifndef HOME_APP_H
#define HOME_APP_H

#include "App.h"
#include "services/RTCService.h"
#include "services/ui_draw.h"

namespace Apps {

/**
 * @brief 桌面主界面 App
 */
class HomeApp : public AppFramework::App {
public:
    /**
     * @brief 申请画布并建立时钟界面
     *
     * @details
     * 传入参数：无
     * 做哪些处理：通过 ui_service_create_app_canvas("home") 申请全屏画布，
     *            创建时钟文本。画布申请失败返回 ESP_FAIL，由 AppManager 记录。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布申请失败
     */
    esp_err_t init() override;

    /**
     * @brief 每帧逻辑更新（节流后驱动 RTC 刷新）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：每 1 秒读一次 RTC（值没变就不碰 UI）。只在时间真正变化时
     *            更新文本，不按 100 Hz 重画。
     * 返回哪些值：无
     */
    void update() override;

    /**
     * @brief 每帧绘制
     *
     * @details
     * 传入参数：无
     * 做哪些处理：界面是 retained mode（ui_draw 对象自己留在屏上），文本在
     *            update() 里按需更新，这里没有逐帧绘制工作。
     * 返回哪些值：无
     */
    void draw() override;

    /**
     * @brief 处理 BOOT 键与触摸事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息；触摸载荷只在回调期间有效，坐标会先拷走
     * 做哪些处理：
     *   - 显示模式下 BOOT 短按返回 false，让 AppManager 打开应用菜单；
     *   - 设时模式下 BOOT 短按作为取消并消费；
     *   - 触摸按下时按屏幕矩形做命中判定：时钟区域进入设时，设时界面里
     *     的 +/− 与取消/保存按钮改值或保存。
     * 返回哪些值：
     *   - true: 已消费
     *   - false: 交给 AppManager 默认路由
     */
    bool onEvent(const event_message_t *event_msg) override;

    /**
     * @brief 销毁画布并释放界面资源
     *
     * @details
     * 传入参数：无
     * 做哪些处理：调用 ui_service_destroy_app_canvas()，本 App 只清空句柄。
     * 返回哪些值：无
     */
    void destroy() override;

    /**
     * @brief 返回注册名
     *
     * @details
     * 返回哪些值：`AppNames::HOME`（"home"）
     */
    const char *getName() const override;

private:
    /** 界面模式 */
    enum class Mode {
        DISPLAY = 0,  /**< 显示时钟 */
        SET_TIME,     /**< 触摸设时 */
    };

    /** 设时界面可编辑字段数：年 月 日 时 分 */
    static constexpr int kFieldCount = 5;

    /* ---- 绘制 ---- */
    void build_display_ui();
    void build_settime_ui();
    void apply_display_state(bool force);
    void update_edit_labels();

    /* ---- 状态 ---- */
    void refresh_time();
    void enter_set_mode();
    void leave_set_mode();
    void adjust_field(int field, int delta);
    void save_edit();
    void handle_settime_touch(int16_t x, int16_t y);

    /* ---- 小工具 ---- */
    static uint32_t now_ms();
    ui_item_handle_t add_text(int32_t x, int32_t y, ui_font_t font,
                              ui_align_t align, uint32_t color, const char *text);
    static void set_text(ui_item_handle_t item, const char *text);
    static void show_item(ui_item_handle_t item, bool visible);

    /* ---- 画布 ---- */
    ui_canvas_handle_t m_canvas {nullptr};

    /* ---- 显示模式控件 ---- */
    ui_item_handle_t m_date_item {nullptr};
    ui_item_handle_t m_time_item {nullptr};
    ui_item_handle_t m_seconds_item {nullptr};
    ui_item_handle_t m_status_item {nullptr};
    ui_item_handle_t m_hint_item {nullptr};

    /* ---- 设时模式控件 ---- */
    ui_item_handle_t m_edit_value_items[kFieldCount] {};
    ui_item_handle_t m_edit_hint_item {nullptr};

    /* ---- 时间缓存 ---- */
    Mode       m_mode {Mode::DISPLAY};
    rtc_time_t m_now {};            /**< 最近一次可信读数，用于显示与设时初值 */
    rtc_time_t m_shown {};          /**< 上一次真正写入界面的时间 */
    bool       m_trusted {false};   /**< 当前时间是否可信 */
    bool       m_have_time {false}; /**< 是否成功读过一次 RTC */
    bool       m_have_shown {false};/**< 本次界面是否已经写入过时间 */
    bool       m_shown_trusted {false};
    bool       m_rtc_error_logged {false};
    uint32_t   m_last_rtc_ms {0};

    /* ---- 设时编辑值：[0]=年 [1]=月 [2]=日 [3]=时 [4]=分 ---- */
    int m_edit[kFieldCount] {};
};

} // namespace Apps

#endif // HOME_APP_H
