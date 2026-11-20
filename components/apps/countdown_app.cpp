/**
 * @file countdown_app.cpp
 * @brief 倒计时 App 实现
 *
 * @details
 * 所有绘制都走 ui_draw 原语；计时状态由 TimerService 持有，本文件只做
 * "读状态 → 更新文本" 与 "触摸命中 → 调用服务"。界面文案英文，日志中文。
 */

#include "CountdownApp.h"

#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "COUNTDOWN_APP";

namespace Apps {

/* ---- 布局（屏幕 368 × 448） ---- */
#define CD_TITLE_Y          18
#define CD_TIME_Y           84
#define CD_STATUS_Y         156
#define CD_ROW1_Y           208
#define CD_ROW1_H           56
#define CD_ROW2_Y           282
#define CD_ROW2_H           68
#define CD_HINT_Y           384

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
 * @brief 创建全部界面对象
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
 * @brief 每帧更新
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转发到 refresh_from_service()；所有底层调用都是"值变了才写"。
 * 返回哪些值：无
 */
void CountdownApp::update() {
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
 * 做哪些处理：触摸事件拷贝坐标；抬起时命中按钮并调用服务；BOOT 按下切换
 *            开始/暂停并消费事件。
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
        case EVENT_UI_TOUCH_DOWN:
        case EVENT_UI_TOUCH_MOVE:
            if (TimerUi::read_touch_payload(event_msg, &touch)) {
                m_touch_x = touch.x;
                m_touch_y = touch.y;
                m_touch_valid = true;
            }
            return true;

        case EVENT_UI_TOUCH_UP: {
            if (!TimerUi::read_touch_payload(event_msg, &touch) || !m_touch_valid) {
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
               否则长按会在离开界面前先悄悄切换一次开始/暂停。 */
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
 * 做哪些处理：调用 UIService 销毁画布（连带所有子对象），把所有句柄置空。
 *            不触碰 TimerService，计时在界面销毁后继续。
 * 返回哪些值：无
 */
void CountdownApp::destroy() {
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
