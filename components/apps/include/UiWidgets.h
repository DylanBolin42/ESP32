/**
 * @file UiWidgets.h
 * @brief App 层共用的两个可拖动控件：竖直滚轮与滚动列表
 *
 * @details
 * 这两个控件**不是** LVGL 控件，而是用 `services/ui_draw.h` 的保留模式原语
 * 自己算位置画出来的：一组可见行对象在 create() 时建好，之后每帧只
 * `ui_draw_move()` / `ui_draw_text_update()` 就地挪动和改字。这样既满足
 * "业务 App 不得包含 lvgl.h" 的约束，也避免在 100 Hz 主循环里反复创建对象。
 *
 * 坐标与命中判定由调用方转发：本控件只认"已经落在自己矩形内"的触摸，
 * 但 `contains()` 仍会再判一次，调用方忘了判也不会把别处的拖动吃掉。
 *
 * 线程：所有函数只能在主任务调用（App::init/update/draw/onEvent 路径）。
 */

#ifndef UI_WIDGETS_H
#define UI_WIDGETS_H

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "services/UIService.h"
#include "services/ui_draw.h"

namespace Apps {

/**
 * @brief 竖直滚轮
 *
 * @details
 * 屏幕中间一行是选中项，上下各露出两行表示前后项。手指上下拖动改变位置，
 * 松手后吸附到最近的一整项。用于时间设置：时钟、倒计时、闹钟都共用它。
 *
 * 条目文本由调用方通过 `TextFn` 现场格式化（例如 `"%02u"`），控件只持有
 * 一个条目下标，不复制任何字符串表，因此 100 项的年份滚轮也不占额外内存。
 */
class UiWheel {
public:
    /** 可见行数（奇数：中间一行是选中项） */
    static constexpr int kVisibleRows = 5;

    /**
     * @brief 条目文本回调
     *
     * @details 传入参数：
     *   - ctx: [in] 调用方上下文
     *   - index: [in] 条目下标（0 - item_count-1）
     *   - buf / cap: [out] 文本输出缓冲
     * 返回哪些值：指向 buf 的文本指针
     */
    using TextFn = const char *(*)(void *ctx, int index, char *buf, size_t cap);

    /** 滚轮配置 */
    struct Config {
        int32_t   x;             /**< 左边缘 */
        int32_t   y;             /**< 顶边 */
        int32_t   w;             /**< 宽度 */
        int32_t   h;             /**< 高度（应为 row_h 的奇数倍） */
        int32_t   row_h;         /**< 单行高度 */
        ui_font_t font;          /**< 文字字号 */
        uint32_t  color_active;  /**< 选中行文字颜色 */
        uint32_t  color_muted;   /**< 非选中行文字颜色 */
        uint32_t  color_band;    /**< 选中行底色 */
        int       item_count;    /**< 条目数，1 - 1000 */
        bool      wrap;          /**< true: 首尾循环（小时/分钟）；false: 到头停住 */
        TextFn    text;          /**< 条目文本回调 */
        void     *ctx;           /**< 传给 text 的上下文 */
    };

    /**
     * @brief 创建滚轮并显示初始值
     *
     * @details
     * 传入参数：
     *   - canvas: [in] App 画布
     *   - cfg: [in] 配置
     *   - initial_index: [in] 初始选中下标（越界时收敛到合法范围）
     * 做哪些处理：先建选中行底色，再建 kVisibleRows 个居中文本对象，然后
     *            按初始值排一次版。失败时回滚已建对象。
     * 返回哪些值：
     *   - ESP_OK: 创建成功
     *   - ESP_ERR_INVALID_ARG: 参数非法
     *   - ESP_FAIL: 对象创建失败
     */
    esp_err_t create(ui_canvas_handle_t canvas, const Config &cfg, int initial_index);

    /**
     * @brief 句柄作废（对象随画布一起销毁）
     *
     * @details 传入参数：无
     * 做哪些处理：清空本控件记录的所有句柄，使本对象可以被再次 create()。
     * 返回哪些值：无
     */
    void destroy();

    /** @brief 当前选中值（已按 item_count / wrap 归一化） */
    int value() const;

    /**
     * @brief 设置选中值
     *
     * @details
     * 传入参数：
     *   - index: [in] 目标下标
     *   - animate: [in] true 时由 update() 平滑滚过去，false 立即到位
     * 返回哪些值：无
     */
    void set_value(int index, bool animate);

    /** @brief 判断坐标是否落在滚轮矩形内 */
    bool contains(int32_t x, int32_t y) const;

    /** @brief 手指按下；只有 contains() 为真时才应调用 */
    void on_touch_down(int32_t x, int32_t y);

    /** @brief 手指移动；未处于拖动中时忽略 */
    void on_touch_move(int32_t x, int32_t y);

    /** @brief 手指抬起：带惯性滑动后吸附到最近的一整项 */
    void on_touch_up();

    /**
     * @brief 每帧推进吸附动画并重排可见行
     *
     * @details 传入参数：无
     * 做哪些处理：位置有变化时挪动文字并换字；松手后向目标推进。
     *            **拖动期间不推进动画**：否则动画会把手指刚设置的位置拉回
     *            上一帧的目标，表现为滚轮抽搐、一次只能滚一格。
     * 返回哪些值：
     *   - true: 本帧位置或文本有变化（界面已被改动）
     *   - false: 静止且无变化
     */
    bool update();

private:
    /** 把任意下标归一化到 [0, item_count) */
    int normalize(int index) const;
    /** 按 m_pos 重排可见行 */
    void layout();

    ui_canvas_handle_t m_canvas{nullptr};
    Config             m_cfg{};
    ui_item_handle_t   m_band{nullptr};
    ui_item_handle_t   m_labels[kVisibleRows]{};
    int                m_label_index[kVisibleRows]{};  /**< 每行当前条目，-1 = 空 */
    float              m_pos{0.0f};      /**< 连续位置，单位是"项" */
    float              m_target{0.0f};   /**< 吸附/动画目标 */
    bool               m_dragging{false};
    int32_t            m_drag_start_y{0};
    float              m_drag_start_pos{0.0f};
    int64_t            m_last_move_us{0};/**< 最近一次拖动采样时刻（惯性用） */
    float              m_velocity{0.0f}; /**< 拖动速度，单位：项/秒 */
    bool               m_dirty{true};
};

/**
 * @brief 竖直滚动列表
 *
 * @details
 * 固定显示 visible_rows 行，手指上下拖动整表滚动，松手吸附到整行，右侧有
 * 细滚动条。每行的文字由调用方通过 `Binder` 按需填充（曲库有上千条，不能
 * 一次性拷进控件）。轻点一行时 `take_tap_index()` 返回被点的条目下标。
 */
class UiScrollList {
public:
    /** 支持的最大可见行数（超出配置会被拒绝） */
    static constexpr int kMaxRows = 10;

    /**
     * @brief 行文本回调
     *
     * @details 传入参数：
     *   - ctx: [in] 调用方上下文
     *   - index: [in] 条目下标
     *   - primary / secondary: [out] 主/次文本缓冲
     * 做哪些处理：调用方按需格式化两行文字（次行可为空串）
     * 返回哪些值：无
     */
    using Binder = void (*)(void *ctx, int index, char *primary, size_t primary_cap,
                            char *secondary, size_t secondary_cap);

    /** 列表配置 */
    struct Config {
        int32_t  x;                    /**< 左边缘 */
        int32_t  y;                    /**< 顶边 */
        int32_t  w;                    /**< 宽度 */
        int32_t  h;                    /**< 高度 */
        int32_t  row_h;                /**< 单行高度 */
        int      visible_rows;         /**< 可见行数，1 - kMaxRows */
        uint32_t color_row;            /**< 普通行底色 */
        uint32_t color_row_selected;   /**< 选中行底色 */
        uint32_t color_text;           /**< 主文本颜色 */
        uint32_t color_text_muted;     /**< 次文本颜色 */
        uint32_t color_scrollbar;      /**< 滚动条颜色 */
        Binder   binder;               /**< 行文本回调 */
        void    *ctx;                  /**< 传给 binder 的上下文 */
    };

    /**
     * @brief 创建滚动列表
     *
     * @details
     * 传入参数：
     *   - canvas: [in] App 画布
     *   - cfg: [in] 配置
     * 做哪些处理：为每个可见行建"底色 + 主文本 + 次文本"，再建滚动条。
     *            初始条目数为 0（全部隐藏），由 set_count() 打开。
     * 返回哪些值：
     *   - ESP_OK: 创建成功
     *   - ESP_ERR_INVALID_ARG: 参数非法
     *   - ESP_FAIL: 对象创建失败
     */
    esp_err_t create(ui_canvas_handle_t canvas, const Config &cfg);

    /** @brief 句柄作废（对象随画布一起销毁） */
    void destroy();

    /**
     * @brief 设置条目总数
     *
     * @details 传入参数：条目数（0 表示空列表，全部行隐藏）。
     *          做哪些处理：偏移超出范围时收敛，并标记重排。
     *          返回哪些值：无
     */
    void set_count(int count);

    /**
     * @brief 设置高亮行（例如正在播放的曲目）
     *
     * @details 传入参数：条目下标；-1 表示不高亮任何行。返回哪些值：无
     */
    void set_selected(int index);

    /**
     * @brief 强制下一次 update() 重排一次
     *
     * @details
     * 传入参数：无
     * 做哪些处理：只置脏标志。条目数不变但某一行的文字/状态变了（蓝牙扫描
     *            结果里 RSSI 与连接状态会原地更新）时用它，不必靠改条目数
     *            触发重排。每帧调用也没问题——重排完后标志自动清掉。
     * 返回哪些值：无
     */
    void invalidate();

    /** @brief 把某条目滚动到可见区域内 */
    void scroll_to_index(int index);

    /** @brief 判断坐标是否落在列表矩形内 */
    bool contains(int32_t x, int32_t y) const;

    /** @brief 手指按下；只有 contains() 为真时才应调用 */
    void on_touch_down(int32_t x, int32_t y);

    /** @brief 手指移动 */
    void on_touch_move(int32_t x, int32_t y);

    /** @brief 手指抬起：吸附到整行并判定是否算一次轻点 */
    void on_touch_up();

    /**
     * @brief 每帧重排（位置或文本有变化时）
     *
     * @details 传入参数：无
     * 返回哪些值：
     *   - true: 本帧有变化
     *   - false: 静止
     */
    bool update();

    /**
     * @brief 取走上一次抬起时命中的条目下标
     *
     * @details 传入参数：无
     * 做哪些处理：返回并清空内部记录；移动距离超过轻点阈值时为 -1。
     * 返回哪些值：条目下标，或 -1（不是轻点）
     */
    int take_tap_index();

private:
    /** 重排可见行与滚动条 */
    void layout();

    struct Row {
        ui_item_handle_t bg{nullptr};
        ui_item_handle_t primary{nullptr};
        ui_item_handle_t secondary{nullptr};
        int              index{-1};
        char             primary_text[64]{};
        char             secondary_text[64]{};
    };

    ui_canvas_handle_t m_canvas{nullptr};
    Config             m_cfg{};
    Row                m_rows[kMaxRows]{};
    ui_item_handle_t   m_scroll_thumb{nullptr};
    int                m_count{0};
    int                m_selected{-1};
    float              m_offset{0.0f};      /**< 顶部偏移（像素） */
    bool               m_dragging{false};
    int32_t            m_down_x{0};
    int32_t            m_down_y{0};
    int32_t            m_last_y{0};
    float              m_start_offset{0.0f};
    bool               m_moved{false};
    int                m_tap_index{-1};
    bool               m_dirty{true};
};

}  // namespace Apps

#endif // UI_WIDGETS_H
