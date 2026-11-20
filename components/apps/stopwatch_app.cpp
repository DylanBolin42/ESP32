/**
 * @file stopwatch_app.cpp
 * @brief 秒表 App 实现
 *
 * @details
 * 绘制只走 ui_draw 原语，时间数据只来自 TimerService。每帧最多更新一次
 * 大字时间（百分秒变化才写），分圈列表只在圈数变化时重排。
 */

#include "StopwatchApp.h"

#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "STOPWATCH_APP";

namespace Apps {

/* ---- 布局（屏幕 368 × 448） ---- */
#define SW_TITLE_Y      18
#define SW_ELAPSED_Y    72
#define SW_STATE_Y      140
#define SW_ROW_Y        182
#define SW_ROW_H        60
#define SW_RESET_Y      252
#define SW_RESET_H      52
#define SW_LAP_FIRST_Y  312
#define SW_LAP_STEP_Y   20

/**
 * @brief 初始化画布与静态界面
 *
 * @details
 * 传入参数：无
 * 做哪些处理：创建画布、标题、大字时间、状态行、按钮与 6 条隐藏的分圈
 *            标签；重置文本缓存后刷新一次。不复位秒表。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 *   - ESP_FAIL: 画布或界面对象创建失败（画布已回滚）
 */
esp_err_t StopwatchApp::init() {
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

    m_elapsed_text[0] = '\0';
    m_state_text[0] = '\0';
    m_start_text[0] = '\0';
    for (uint32_t i = 0; i < STOPWATCH_VISIBLE_LAPS; i++) {
        m_lap_text[i][0] = '\0';
    }
    m_lap_count_cached = 0xFFFFFFFFu;   /* 强制刷新分圈 */
    m_touch_valid = false;

    refresh_from_service();
    refresh_laps();
    return ESP_OK;
}

/**
 * @brief 创建全部界面对象
 *
 * @details
 * 传入参数：无
 * 做哪些处理：创建标签与按钮，并把分圈标签初始化为隐藏。
 * 返回哪些值：
 *   - ESP_OK: 全部创建成功
 *   - ESP_FAIL: 有对象创建失败
 */
esp_err_t StopwatchApp::build_ui() {
    const int32_t center_x = BOARD_LCD_WIDTH / 2;

    m_title = TimerUi::make_label(m_canvas, center_x, SW_TITLE_Y, UI_FONT_TITLE,
                                  UI_ALIGN_CENTER, TimerUi::kColorText, "Stopwatch");
    m_elapsed_label = TimerUi::make_label(m_canvas, center_x, SW_ELAPSED_Y, UI_FONT_HUGE,
                                          UI_ALIGN_CENTER, TimerUi::kColorText, "00:00.00");
    m_state_label = TimerUi::make_label(m_canvas, center_x, SW_STATE_Y, UI_FONT_BODY,
                                        UI_ALIGN_CENTER, TimerUi::kColorMuted, "Ready");

    if (m_title == nullptr || m_elapsed_label == nullptr || m_state_label == nullptr) {
        return ESP_FAIL;
    }

    if (TimerUi::make_button(m_canvas, &m_start, 20, SW_ROW_Y, 150, SW_ROW_H,
                             TimerUi::kColorAccent, "Start", UI_FONT_BODY) != ESP_OK ||
        TimerUi::make_button(m_canvas, &m_lap, 198, SW_ROW_Y, 150, SW_ROW_H,
                             TimerUi::kColorPanel, "Lap", UI_FONT_BODY) != ESP_OK ||
        TimerUi::make_button(m_canvas, &m_reset, 20, SW_RESET_Y, 328, SW_RESET_H,
                             TimerUi::kColorButton, "Reset", UI_FONT_BODY) != ESP_OK) {
        return ESP_FAIL;
    }

    for (uint32_t i = 0; i < STOPWATCH_VISIBLE_LAPS; i++) {
        int32_t y = SW_LAP_FIRST_Y + (int32_t)i * SW_LAP_STEP_Y;
        m_lap_labels[i] = TimerUi::make_label(m_canvas, 24, y, UI_FONT_SMALL,
                                              UI_ALIGN_LEFT, TimerUi::kColorMuted, "Lap");
        if (m_lap_labels[i] == nullptr) {
            return ESP_FAIL;
        }
        esp_err_t err = ui_draw_set_visible(m_lap_labels[i], false);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "隐藏分圈标签失败: %s", esp_err_to_name(err));
            return ESP_FAIL;
        }
        m_lap_visible[i] = false;
    }

    return ESP_OK;
}

/**
 * @brief 读取服务状态并刷新文本
 *
 * @details
 * 传入参数：无
 * 做哪些处理：已用时间按 MM:SS.cc 格式化；状态行与 Start 按钮文字随运行
 *            状态变化；分圈总数变化时调用 refresh_laps()。
 * 返回哪些值：无
 */
void StopwatchApp::refresh_from_service() {
    uint32_t elapsed_ms = timer_service_stopwatch_elapsed_ms();
    timer_run_state_t state = timer_service_stopwatch_get_state();

    char elapsed_buf[24];
    TimerUi::format_stopwatch(elapsed_ms, elapsed_buf, sizeof(elapsed_buf));
    TimerUi::update_text_if_changed(m_elapsed_label, elapsed_buf, m_elapsed_text,
                                    sizeof(m_elapsed_text));

    const char *state_text = "Ready";
    const char *start_text = "Start";
    if (state == TIMER_RUN_STATE_RUNNING) {
        state_text = "Running";
        start_text = "Pause";
    } else if (state == TIMER_RUN_STATE_PAUSED) {
        state_text = "Paused";
        start_text = "Resume";
    }
    TimerUi::update_text_if_changed(m_state_label, state_text, m_state_text,
                                    sizeof(m_state_text));
    TimerUi::update_text_if_changed(m_start.label, start_text, m_start_text,
                                    sizeof(m_start_text));

    if (timer_service_stopwatch_lap_count() != m_lap_count_cached) {
        refresh_laps();
    }
}

/**
 * @brief 重排最近 6 条分圈
 *
 * @details
 * 传入参数：无
 * 做哪些处理：取最新 6 圈（服务返回从新到旧），逐条更新文本并切换可见性。
 *            圈号按累计总数倒推，因此超过 32 圈后编号仍然连续。
 * 返回哪些值：无
 */
void StopwatchApp::refresh_laps() {
    uint32_t count = timer_service_stopwatch_lap_count();
    m_lap_count_cached = count;

    uint32_t laps[STOPWATCH_VISIBLE_LAPS];
    uint32_t available = timer_service_stopwatch_get_laps(laps, STOPWATCH_VISIBLE_LAPS);

    for (uint32_t i = 0; i < STOPWATCH_VISIBLE_LAPS; i++) {
        if (i >= available) {
            TimerUi::set_visible_if_changed(m_lap_labels[i], false, &m_lap_visible[i]);
            continue;
        }

        char duration[24];
        TimerUi::format_stopwatch(laps[i], duration, sizeof(duration));

        uint32_t number = (count > i) ? (count - i) : (i + 1u);
        char text[64];
        snprintf(text, sizeof(text), "Lap %u  %s", (unsigned)number, duration);

        TimerUi::update_text_if_changed(m_lap_labels[i], text, m_lap_text[i],
                                        sizeof(m_lap_text[i]));
        TimerUi::set_visible_if_changed(m_lap_labels[i], true, &m_lap_visible[i]);
    }
}

/**
 * @brief 每帧更新
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转发到 refresh_from_service()。
 * 返回哪些值：无
 */
void StopwatchApp::update() {
    refresh_from_service();
}

/**
 * @brief 帧绘制钩子（空实现）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：无；文本已在 update() 里就地更新。
 * 返回哪些值：无
 */
void StopwatchApp::draw() {
}

/**
 * @brief 处理触摸与 BOOT 事件
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件消息
 * 做哪些处理：
 *   - 触摸抬起时命中 Start/Pause、Lap、Reset；
 *   - BOOT 按下：IDLE 开始、RUNNING 计圈、PAUSED 继续，并消费事件。
 * 返回哪些值：
 *   - true: 已消费
 *   - false: 其它事件
 */
bool StopwatchApp::onEvent(const event_message_t *event_msg) {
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
            if (m_start.contains(touch.x, touch.y)) {
                err = (timer_service_stopwatch_get_state() == TIMER_RUN_STATE_RUNNING)
                          ? timer_service_stopwatch_pause()
                          : timer_service_stopwatch_start();
            } else if (m_lap.contains(touch.x, touch.y)) {
                err = timer_service_stopwatch_lap();
            } else if (m_reset.contains(touch.x, touch.y)) {
                err = timer_service_stopwatch_reset();
            }

            if (err != ESP_OK) {
                ESP_LOGW(TAG, "秒表操作失败: %s", esp_err_to_name(err));
            }
            refresh_from_service();
            refresh_laps();
            return true;
        }

        case EVENT_KEY_BOOT_UP: {
            /* 用"松开"：按住 800 ms 由 AppManager 当作"回主界面"。 */
            esp_err_t err = ESP_OK;
            switch (timer_service_stopwatch_get_state()) {
                case TIMER_RUN_STATE_IDLE:
                    err = timer_service_stopwatch_start();
                    break;
                case TIMER_RUN_STATE_RUNNING:
                    err = timer_service_stopwatch_lap();
                    break;
                case TIMER_RUN_STATE_PAUSED:
                    err = timer_service_stopwatch_start();
                    break;
                default:
                    break;
            }
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "BOOT 秒表操作失败: %s", esp_err_to_name(err));
            }
            refresh_from_service();
            refresh_laps();
            return true;
        }

        default:
            return false;
    }
}

/**
 * @brief 销毁画布
 *
 * @details
 * 传入参数：无
 * 做哪些处理：销毁画布并把所有句柄置空；秒表状态保留在服务里继续计时。
 * 返回哪些值：无
 */
void StopwatchApp::destroy() {
    if (m_canvas != nullptr) {
        esp_err_t err = ui_service_destroy_app_canvas(m_canvas);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "销毁画布失败: %s", esp_err_to_name(err));
        }
        m_canvas = nullptr;
    }

    m_title = nullptr;
    m_elapsed_label = nullptr;
    m_state_label = nullptr;
    m_start = TimerUi::Button{};
    m_lap = TimerUi::Button{};
    m_reset = TimerUi::Button{};
    for (uint32_t i = 0; i < STOPWATCH_VISIBLE_LAPS; i++) {
        m_lap_labels[i] = nullptr;
        m_lap_visible[i] = false;
        m_lap_text[i][0] = '\0';
    }
    m_touch_valid = false;
}

}  // namespace Apps
