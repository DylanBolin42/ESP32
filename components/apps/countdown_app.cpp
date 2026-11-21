/**
 * @file countdown_app.cpp
 * @brief 倒计时 App 实现
 *
 * @details
 * 所有绘制都走 ui_draw 原语；计时状态由 TimerService 持有，本文件只做
 * "读状态 → 更新文本" 与 "触摸命中 → 调用服务"。界面文案英文，日志中文。
 *
 * 设时长走滚轮浮层：在大字时间区域长按 2 秒创建 3 个 `Apps::UiWheel`
 * （时/分/秒），Set 写入服务后关闭；浮层对象只在打开时创建一次，关闭时
 * 通过 ui_draw_reset() 清空并重建底层列表页。
 */

#include "CountdownApp.h"

#include <cstdio>

#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "COUNTDOWN_APP";

namespace {

/* ---- 布局（屏幕 368 × 448） ---- */
#define CD_TITLE_Y          18
#define CD_TIME_Y           84
#define CD_STATUS_Y         156
#define CD_ROW1_Y           208
#define CD_ROW1_H           56
#define CD_ROW2_Y           282
#define CD_ROW2_H           68
#define CD_HINT_Y           384
#define CD_HOLD_HINT_Y      404

/* 长按打开滚轮的"大字时间区域"命中矩形 */
constexpr int32_t kTimeAreaX = 20;
constexpr int32_t kTimeAreaY = 76;
constexpr int32_t kTimeAreaW = 328;
constexpr int32_t kTimeAreaH = 84;

/* ---- 滚轮浮层布局 ---- */
constexpr int32_t  kPickerTitleY       = 36;
constexpr int32_t  kPickerColTitleY    = 72;
constexpr int32_t  kPickerWheelX0      = 40;
constexpr int32_t  kPickerWheelStep    = 96;
constexpr int32_t  kPickerWheelW       = 96;
constexpr int32_t  kPickerWheelY       = 96;
constexpr int32_t  kPickerWheelH       = 240;
constexpr int32_t  kPickerWheelRowH    = 48;
constexpr int32_t  kPickerActionY      = 360;
constexpr int32_t  kPickerActionH      = 52;
constexpr int32_t  kPickerActionTextY  = kPickerActionY + (kPickerActionH - 24) / 2;
constexpr uint32_t kPickerBackdrop     = 0x0B1220;
constexpr uint32_t kPickerBand         = 0x1F2937;

/** 滚轮条目文本：下标即显示值，两位补零 */
const char *picker_text_two_digits(void *ctx, int index, char *buf, size_t cap) {
    (void)ctx;
    snprintf(buf, cap, "%02d", index);
    return buf;
}

} // namespace

namespace Apps {

/**
 * @brief 初始化画布与静态界面
 *
 * @details
 * 传入参数：无
 * 做哪些处理：创建画布、标题、大字时间、状态行、提示行与五个按钮；
 *            重建缓存文本后从 TimerService 读一次状态。**复位只由 Reset
 *            按钮触发**，init() 绝不会重置正在走的倒计时。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 *   - ESP_FAIL: 画布或界面对象创建失败（画布已回滚）
 */
esp_err_t CountdownApp::init() {
    m_picker_open = false;
    m_drag_wheel  = -1;
    m_picker_set  = TimerUi::Button{};
    m_picker_cancel = TimerUi::Button{};
    for (int i = 0; i < kPickerWheelCount; ++i) {
        m_picker_wheels[i].destroy();
    }

    m_canvas = ui_service_create_app_canvas(getName());
    if (m_canvas == nullptr) {
        ESP_LOGE(TAG, "申请画布失败");
        return ESP_FAIL;
    }

    if (build_ui() != ESP_OK) {
        ESP_LOGE(TAG, "构建界面失败");
        destroy();
        return ESP_FAIL;
    }

    /* 重新进入界面时清掉文本缓存，让下一次刷新真正写一遍。 */
    m_time_text[0] = '\0';
    m_status_text[0] = '\0';
    m_start_text[0] = '\0';
    m_time_visible = true;
    m_done_visible = false;
    m_touch_valid = false;

    refresh_from_service();
    return ESP_OK;
}

/**
 * @brief 创建全部底层界面对象
 *
 * @details
 * 传入参数：无
 * 做哪些处理：按固定坐标创建标签与按钮；任一对象失败即返回 ESP_FAIL，
 *            已创建的对象随画布一起由 destroy() 回收。
 * 返回哪些值：
 *   - ESP_OK: 全部创建成功
 *   - ESP_FAIL: 有对象创建失败
 */
esp_err_t CountdownApp::build_ui() {
    const int32_t center_x = BOARD_LCD_WIDTH / 2;

    m_title = TimerUi::make_label(m_canvas, center_x, CD_TITLE_Y, UI_FONT_TITLE,
                                  UI_ALIGN_CENTER, TimerUi::kColorText, "Countdown");
    m_time_label = TimerUi::make_label(m_canvas, center_x, CD_TIME_Y, UI_FONT_HUGE,
                                       UI_ALIGN_CENTER, TimerUi::kColorText, "00:00");
    m_done_label = TimerUi::make_label(m_canvas, center_x, CD_TIME_Y, UI_FONT_HUGE,
                                       UI_ALIGN_CENTER, TimerUi::kColorDanger, "Time's up");
    m_status_label = TimerUi::make_label(m_canvas, center_x, CD_STATUS_Y, UI_FONT_BODY,
                                         UI_ALIGN_CENTER, TimerUi::kColorMuted, "Ready");
    m_hint_label = TimerUi::make_label(m_canvas, center_x, CD_HINT_Y, UI_FONT_SMALL,
                                       UI_ALIGN_CENTER, TimerUi::kColorMuted,
                                       "BOOT: start/pause · hold 1s: back");
    (void)TimerUi::make_label(m_canvas, center_x, CD_HOLD_HINT_Y, UI_FONT_SMALL,
                              UI_ALIGN_CENTER, TimerUi::kColorMuted,
                              "Hold the time to set duration");

    if (m_title == nullptr || m_time_label == nullptr || m_done_label == nullptr ||
        m_status_label == nullptr || m_hint_label == nullptr) {
        return ESP_FAIL;
    }

    esp_err_t err = ui_draw_set_visible(m_done_label, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "隐藏 \"Time's up\" 失败: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }

    if (TimerUi::make_button(m_canvas, &m_add_minute, 20, CD_ROW1_Y, 104, CD_ROW1_H,
                             TimerUi::kColorPanel, "+1 min", UI_FONT_BODY) != ESP_OK ||
        TimerUi::make_button(m_canvas, &m_add_ten_seconds, 132, CD_ROW1_Y, 104, CD_ROW1_H,
                             TimerUi::kColorPanel, "+10 s", UI_FONT_BODY) != ESP_OK ||
        TimerUi::make_button(m_canvas, &m_sub_ten_seconds, 244, CD_ROW1_Y, 104, CD_ROW1_H,
                             TimerUi::kColorPanel, "-10 s", UI_FONT_BODY) != ESP_OK ||
        TimerUi::make_button(m_canvas, &m_start, 20, CD_ROW2_Y, 150, CD_ROW2_H,
                             TimerUi::kColorAccent, "Start", UI_FONT_BODY) != ESP_OK ||
        TimerUi::make_button(m_canvas, &m_reset, 198, CD_ROW2_Y, 150, CD_ROW2_H,
                             TimerUi::kColorButton, "Reset", UI_FONT_BODY) != ESP_OK) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

/**
 * @brief 从服务读状态并刷新界面
 *
 * @details
 * 传入参数：无
 * 做哪些处理：取剩余时间/配置时长/运行与归零标志；只在字符串变化时更新
 *            文本，只在可见性变化时切换 "Time's up" 与大字时间。
 * 返回哪些值：无
 */
void CountdownApp::refresh_from_service() {
    uint32_t remaining = timer_service_countdown_remaining_ms();
    uint32_t duration = timer_service_countdown_duration_ms();
    bool running = timer_service_countdown_is_running();
    bool done = timer_service_countdown_is_done();

    char time_buf[24];
    TimerUi::format_countdown(remaining, time_buf, sizeof(time_buf));
    TimerUi::update_text_if_changed(m_time_label, time_buf, m_time_text, sizeof(m_time_text));

    const char *status = "Ready";
    if (done) {
        status = "Press Reset";
    } else if (running) {
        status = "Running";
    } else if (remaining > 0 && remaining < duration) {
        status = "Paused";
    }
    TimerUi::update_text_if_changed(m_status_label, status, m_status_text, sizeof(m_status_text));

    const char *start_text = "Start";
    if (running) {
        start_text = "Pause";
    } else if (!done && remaining > 0 && remaining < duration) {
        start_text = "Resume";
    }
    TimerUi::update_text_if_changed(m_start.label, start_text, m_start_text, sizeof(m_start_text));

    TimerUi::set_visible_if_changed(m_time_label, !done, &m_time_visible);
    TimerUi::set_visible_if_changed(m_done_label, done, &m_done_visible);
}

/**
 * @brief 开始或暂停倒计时
 *
 * @details
 * 传入参数：无
 * 做哪些处理：按当前运行状态调用 start()/pause()，失败只告警，然后刷新界面。
 * 返回哪些值：无
 */
void CountdownApp::toggle_start_pause() {
    esp_err_t err = timer_service_countdown_is_running()
                        ? timer_service_countdown_pause()
                        : timer_service_countdown_start();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "切换倒计时状态失败: %s", esp_err_to_name(err));
    }
    refresh_from_service();
}

/**
 * @brief 打开时长滚轮浮层
 *
 * @details
 * 传入参数：无
 * 做哪些处理：按当前配置时长换算初始时/分/秒；创建半透明背板、标题、
 *            3 个滚轮、Hour/Minute/Second 小标题与 Set/Cancel 按钮。
 *            任一步失败就回滚（关闭浮层并重建底层界面）。
 * 返回哪些值：无
 */
void CountdownApp::open_picker() {
    if (m_picker_open || m_canvas == nullptr) {
        return;
    }

    uint32_t total_s = timer_service_countdown_duration_ms() / 1000u;
    unsigned hours   = total_s / 3600u;
    if (hours > 99u) {
        hours = 99u;
    }
    const unsigned minutes = (total_s / 60u) % 60u;
    const unsigned seconds = total_s % 60u;

    ui_rect_t backdrop = {0, 0, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT, 0,
                          kPickerBackdrop, 255};
    if (ui_draw_rect(m_canvas, &backdrop) == nullptr) {
        ESP_LOGE(TAG, "创建浮层背板失败");
        return;
    }

    const int32_t center_x = BOARD_LCD_WIDTH / 2;
    (void)TimerUi::make_label(m_canvas, center_x, kPickerTitleY, UI_FONT_TITLE,
                              UI_ALIGN_CENTER, TimerUi::kColorText, "Set Duration");

    static const char *const kNames[kPickerWheelCount] = {"Hour", "Minute", "Second"};
    for (int i = 0; i < kPickerWheelCount; ++i) {
        const int32_t col_x = kPickerWheelX0 + i * kPickerWheelStep;
        (void)TimerUi::make_label(m_canvas, col_x + kPickerWheelW / 2, kPickerColTitleY,
                                  UI_FONT_SMALL, UI_ALIGN_CENTER, TimerUi::kColorMuted,
                                  kNames[i]);
    }

    const int initial[kPickerWheelCount] = {(int)hours, (int)minutes, (int)seconds};
    const int counts[kPickerWheelCount] = {100, 60, 60};

    bool ok = true;
    for (int i = 0; i < kPickerWheelCount; ++i) {
        UiWheel::Config cfg{};
        cfg.x            = kPickerWheelX0 + i * kPickerWheelStep;
        cfg.y            = kPickerWheelY;
        cfg.w            = kPickerWheelW;
        cfg.h            = kPickerWheelH;
        cfg.row_h        = kPickerWheelRowH;
        cfg.font         = UI_FONT_BODY;
        cfg.color_active = TimerUi::kColorText;
        cfg.color_muted  = TimerUi::kColorMuted;
        cfg.color_band   = kPickerBand;
        cfg.item_count   = counts[i];
        cfg.wrap         = true;
        cfg.text         = picker_text_two_digits;
        cfg.ctx          = nullptr;

        esp_err_t err = m_picker_wheels[i].create(m_canvas, cfg, initial[i]);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "创建时长滚轮 %d 失败: %s", i, esp_err_to_name(err));
            ok = false;
        }
    }

    if (TimerUi::make_button(m_canvas, &m_picker_set, 16, kPickerActionY, 160,
                             kPickerActionH, TimerUi::kColorOk, "Set",
                             UI_FONT_BODY) != ESP_OK ||
        TimerUi::make_button(m_canvas, &m_picker_cancel, 192, kPickerActionY, 160,
                             kPickerActionH, TimerUi::kColorButton, "Cancel",
                             UI_FONT_BODY) != ESP_OK) {
        ok = false;
    }

    if (!ok) {
        ESP_LOGE(TAG, "时长浮层创建失败，已回滚");
        close_picker();
        return;
    }

    m_picker_open = true;
    m_drag_wheel  = -1;
    ESP_LOGI(TAG, "打开时长滚轮: %02u:%02u:%02u", hours, minutes, seconds);
}

/**
 * @brief 关闭时长滚轮浮层
 *
 * @details
 * 传入参数：无
 * 做哪些处理：作废滚轮句柄；清空画布（这会销毁浮层与底层界面对象），
 *            重建底层界面并刷新状态。取消时长修改时也走这里。
 * 返回哪些值：无
 */
void CountdownApp::close_picker() {
    for (int i = 0; i < kPickerWheelCount; ++i) {
        m_picker_wheels[i].destroy();
    }
    m_picker_set    = TimerUi::Button{};
    m_picker_cancel = TimerUi::Button{};
    m_drag_wheel    = -1;
    m_picker_open   = false;

    if (m_canvas == nullptr) {
        return;
    }

    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "清空浮层失败: %s", esp_err_to_name(err));
    }

    /* ui_draw_reset() 释放旧对象，旧句柄必须立即作废。 */
    m_title = nullptr;
    m_time_label = nullptr;
    m_done_label = nullptr;
    m_status_label = nullptr;
    m_hint_label = nullptr;
    m_add_minute = TimerUi::Button{};
    m_add_ten_seconds = TimerUi::Button{};
    m_sub_ten_seconds = TimerUi::Button{};
    m_start = TimerUi::Button{};
    m_reset = TimerUi::Button{};

    if (build_ui() != ESP_OK) {
        ESP_LOGE(TAG, "重建底层界面失败");
        return;
    }

    /* 新对象是可见/隐藏的初始状态，缓存必须同步。 */
    m_time_text[0]   = '\0';
    m_status_text[0] = '\0';
    m_start_text[0]  = '\0';
    m_time_visible   = true;
    m_done_visible   = false;
    refresh_from_service();
}

/** @brief 每帧推进三个滚轮（只在浮层打开时调用） */
void CountdownApp::update_picker() {
    for (int i = 0; i < kPickerWheelCount; ++i) {
        m_picker_wheels[i].update();
    }
}

/**
 * @brief 把滚轮选中的时长写入计时服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：时*3600 + 分*60 + 秒；全 0 时按 1 秒处理（服务要求
 *            1..TIMER_SERVICE_COUNTDOWN_MAX_SEC）。写入成功后关闭浮层；
 *            失败则保留浮层供重试。
 * 返回哪些值：无
 */
void CountdownApp::apply_picker() {
    const unsigned hours   = (unsigned)m_picker_wheels[0].value();
    const unsigned minutes = (unsigned)m_picker_wheels[1].value();
    const unsigned seconds = (unsigned)m_picker_wheels[2].value();

    uint32_t total = hours * 3600u + minutes * 60u + seconds;
    if (total == 0u) {
        total = 1u;
    }

    esp_err_t err = timer_service_countdown_set(total);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设置倒计时时长失败: %s", esp_err_to_name(err));
        return;
    }

    ESP_LOGI(TAG, "倒计时时长已设为 %02u:%02u:%02u", hours, minutes, seconds);
    close_picker();
}

void CountdownApp::picker_touch_down(int32_t x, int32_t y) {
    m_drag_wheel = -1;
    for (int i = 0; i < kPickerWheelCount; ++i) {
        if (m_picker_wheels[i].contains(x, y)) {
            m_picker_wheels[i].on_touch_down(x, y);
            m_drag_wheel = i;
            return;
        }
    }
}

void CountdownApp::picker_touch_move(int32_t x, int32_t y) {
    if (m_drag_wheel >= 0 && m_drag_wheel < kPickerWheelCount) {
        m_picker_wheels[m_drag_wheel].on_touch_move(x, y);
    }
}

void CountdownApp::picker_touch_up(int32_t x, int32_t y) {
    if (m_drag_wheel >= 0 && m_drag_wheel < kPickerWheelCount) {
        m_picker_wheels[m_drag_wheel].on_touch_up();
        m_drag_wheel = -1;
        return;
    }

    if (m_picker_set.contains(x, y)) {
        apply_picker();
        return;
    }
    if (m_picker_cancel.contains(x, y)) {
        ESP_LOGI(TAG, "取消设置倒计时时长");
        close_picker();
    }
}

/**
 * @brief 每帧更新
 *
 * @details
 * 传入参数：无
 * 做哪些处理：浮层打开时推进滚轮动画；随后转发到 refresh_from_service()，
 *            所有底层调用都是"值变了才写"。
 * 返回哪些值：无
 */
void CountdownApp::update() {
    if (m_picker_open) {
        update_picker();
    }
    refresh_from_service();
}

/**
 * @brief 帧绘制钩子（空实现）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：无。状态文本已经在 update() 里就地更新，这里不创建对象。
 * 返回哪些值：无
 */
void CountdownApp::draw() {
}

/**
 * @brief 处理触摸与 BOOT 事件
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件消息
 * 做哪些处理：
 *   - 大字时间区域长按 2 秒打开滚轮浮层；
 *   - 浮层打开时，DOWN/MOVE/UP 只服务滚轮与 Set/Cancel，底层按钮不响应；
 *     BOOT 短按被忽略（先关浮层，避免误启动倒计时）；
 *   - 浮层关闭时，UP 命中按钮并调用服务；BOOT 短按切换开始/暂停。
 * 返回哪些值：
 *   - true: 已消费
 *   - false: 其它事件
 */
bool CountdownApp::onEvent(const event_message_t *event_msg) {
    if (event_msg == nullptr) {
        return false;
    }

    ui_touch_payload_t touch{};

    switch (event_msg->event_id) {
        case EVENT_UI_TOUCH_LONG_PRESS: {
            if (!TimerUi::read_touch_payload(event_msg, &touch)) {
                return m_picker_open;
            }
            if (m_picker_open) {
                /* 浮层里长按没有额外含义；顺带结束可能挂起的滚轮拖动，
                   因为长按会抑制本次按压的 TOUCH_UP。 */
                if (m_drag_wheel >= 0 && m_drag_wheel < kPickerWheelCount) {
                    m_picker_wheels[m_drag_wheel].on_touch_up();
                    m_drag_wheel = -1;
                }
                return true;
            }
            if (touch.x >= kTimeAreaX && touch.x < kTimeAreaX + kTimeAreaW &&
                touch.y >= kTimeAreaY && touch.y < kTimeAreaY + kTimeAreaH) {
                open_picker();
                return true;
            }
            return false;
        }

        case EVENT_UI_TOUCH_DOWN:
            if (!TimerUi::read_touch_payload(event_msg, &touch)) {
                return m_picker_open;
            }
            m_touch_x = touch.x;
            m_touch_y = touch.y;
            m_touch_valid = true;
            if (m_picker_open) {
                picker_touch_down(touch.x, touch.y);
            }
            return true;

        case EVENT_UI_TOUCH_MOVE:
            if (!TimerUi::read_touch_payload(event_msg, &touch)) {
                return m_picker_open;
            }
            m_touch_x = touch.x;
            m_touch_y = touch.y;
            m_touch_valid = true;
            if (m_picker_open) {
                picker_touch_move(touch.x, touch.y);
            }
            return true;

        case EVENT_UI_TOUCH_UP: {
            if (!TimerUi::read_touch_payload(event_msg, &touch)) {
                m_touch_valid = false;
                return m_picker_open;
            }

            if (m_picker_open) {
                m_touch_valid = false;
                picker_touch_up(touch.x, touch.y);
                return true;
            }

            if (!m_touch_valid) {
                m_touch_valid = false;
                return true;
            }
            m_touch_valid = false;

            esp_err_t err = ESP_OK;
            if (m_add_minute.contains(touch.x, touch.y)) {
                err = timer_service_countdown_adjust(60);
            } else if (m_add_ten_seconds.contains(touch.x, touch.y)) {
                err = timer_service_countdown_adjust(10);
            } else if (m_sub_ten_seconds.contains(touch.x, touch.y)) {
                err = timer_service_countdown_adjust(-10);
            } else if (m_start.contains(touch.x, touch.y)) {
                toggle_start_pause();
            } else if (m_reset.contains(touch.x, touch.y)) {
                err = timer_service_countdown_reset();
            }

            if (err != ESP_OK) {
                ESP_LOGW(TAG, "倒计时操作失败: %s", esp_err_to_name(err));
            }
            refresh_from_service();
            return true;
        }

        case EVENT_KEY_BOOT_UP:
            /* 用"松开"而不是"按下"：按住 800 ms 由 AppManager 当作"回主界面"，
               否则长按会在离开界面前先悄悄切换一次开始/暂停。
               浮层打开时不切换：用户正在设时长，突然启动倒计时只会造成困惑；
               先点 Cancel / Set 关闭浮层，再按 BOOT。 */
            if (m_picker_open) {
                return true;
            }
            toggle_start_pause();
            return true;

        default:
            return false;
    }
}

/**
 * @brief 销毁画布
 *
 * @details
 * 传入参数：无
 * 做哪些处理：作废滚轮句柄，调用 UIService 销毁画布（连带所有子对象），
 *            把所有句柄置空。不触碰 TimerService，计时在界面销毁后继续。
 * 返回哪些值：无
 */
void CountdownApp::destroy() {
    for (int i = 0; i < kPickerWheelCount; ++i) {
        m_picker_wheels[i].destroy();
    }
    m_picker_open = false;
    m_drag_wheel  = -1;
    m_picker_set  = TimerUi::Button{};
    m_picker_cancel = TimerUi::Button{};

    if (m_canvas != nullptr) {
        esp_err_t err = ui_service_destroy_app_canvas(m_canvas);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "销毁画布失败: %s", esp_err_to_name(err));
        }
        m_canvas = nullptr;
    }

    m_title = nullptr;
    m_time_label = nullptr;
    m_done_label = nullptr;
    m_status_label = nullptr;
    m_hint_label = nullptr;
    m_add_minute = TimerUi::Button{};
    m_add_ten_seconds = TimerUi::Button{};
    m_sub_ten_seconds = TimerUi::Button{};
    m_start = TimerUi::Button{};
    m_reset = TimerUi::Button{};
    m_touch_valid = false;
}

}  // namespace Apps
