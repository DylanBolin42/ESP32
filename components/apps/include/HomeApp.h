/**
 * @file HomeApp.h
 * @brief 主界面：RTC 时钟、触摸设时与重力尘埃动画
 *
 * @details
 * 时钟与设时界面全部通过 `services/ui_draw.h` 绘制，尘埃是画布上的一块
 * 全屏 RGB565 像素层，逐帧由本 App 直接写缓冲区。App 层不包含 `lvgl.h`、
 * 也不包含 `hal_layer/` 或 `drivers/` 头文件：时间来自 `RTCService`，
 * 重力方向来自 `ImuService`。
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
     * @brief 申请画布、生成尘埃粒子并建立时钟界面
     *
     * @details
     * 传入参数：无
     * 做哪些处理：通过 ui_service_create_app_canvas("home") 申请全屏画布；
     *            创建全屏像素层与时钟文本；初始化粒子状态。画布申请失败
     *            返回 ESP_FAIL，由 AppManager 记录。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布申请失败
     */
    esp_err_t init() override;

    /**
     * @brief 每帧逻辑更新（节流后驱动 RTC 刷新与尘埃动画）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：每 1 秒读一次 RTC（值没变就不碰 UI）；每 20 ms 重算一次
     *            粒子并写入像素层。所有绘制调用都发生在主任务上。
     * 返回哪些值：无
     */
    void update() override;

    /**
     * @brief 把像素层标记为需要重绘
     *
     * @details
     * 传入参数：无
     * 做哪些处理：仅在 update() 产生了新的一帧尘埃时调用
     *            ui_draw_layer_flush()，避免按 100 Hz 无谓刷屏。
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
     *   - 显示模式下 BOOT_DOWN 返回 false，让 AppManager 打开应用菜单；
     *   - 设时模式下 BOOT_DOWN 作为取消并消费；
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
     * 做哪些处理：调用 ui_service_destroy_app_canvas()；像素层缓冲区由
     *            UIService 在销毁画布时一并释放，本 App 只清空句柄。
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

    /** 尘埃粒子数（设计目标 80–150） */
    static constexpr int kDustCount = 110;
    /** 设时界面可编辑字段数：年 月 日 时 分 */
    static constexpr int kFieldCount = 5;
    /** 定点坐标小数位数 */
    static constexpr int kFixedShift = 8;

    /** 一个尘埃粒子；坐标与速度均为 Q8.8 定点 */
    struct DustParticle {
        int32_t x;
        int32_t y;
        int32_t vx;
        int32_t vy;
        uint8_t phase;  /**< 颜色相位差，避免所有粒子同色 */
        uint8_t size;   /**< 光斑半径（像素） */
    };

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

    /* ---- 尘埃 ---- */
    void dust_init();
    void dust_step();
    void dust_seed(uint32_t seed);

    /* ---- 小工具 ---- */
    static uint32_t now_ms();
    static uint32_t next_random();
    ui_item_handle_t add_text(int32_t x, int32_t y, ui_font_t font,
                              ui_align_t align, uint32_t color, const char *text);
    static void set_text(ui_item_handle_t item, const char *text);
    static void show_item(ui_item_handle_t item, bool visible);

    /* ---- 画布与图层 ---- */
    ui_canvas_handle_t m_canvas {nullptr};
    ui_layer_handle_t  m_layer {nullptr};
    uint16_t          *m_pixels {nullptr};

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

    /* ---- 尘埃状态 ---- */
    DustParticle m_particles[kDustCount] {};
    float        m_gravity_x {0.0f};
    float        m_gravity_y {9.81f};
    uint32_t     m_last_dust_ms {0};
    uint16_t     m_hue {0};
    bool         m_was_flat {false};   /**< 上一帧是否处于"屏幕平放"状态 */
    bool         m_dust_pending {false};
    bool         m_flush_error_logged {false};
};

} // namespace Apps

#endif // HOME_APP_H
