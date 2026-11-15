/**
 * @file alarm_app.cpp
 * @brief 闹钟 App 实现
 *
 * @details
 * 事件回调运行在 TimerService 的周期任务上（event_bus 同步分发），所以它
 * 只把载荷拷进带锁的静态槽位；切换报警页与更新文本全部在主任务的
 * update() 里完成。触摸命中判定按本文件维护的矩形坐标进行，不依赖 LVGL。
 */

#include "AlarmApp.h"

#include <string.h>

#include "board_config.h"
#include "esp_log.h"
#include "event_bus.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "ALARM_APP";

namespace Apps {

/* ---- 布局（屏幕 368 × 448） ---- */
#define AL_TITLE_Y        18
#define AL_ROW_X          12
#define AL_ROW_W          344
#define AL_ROW_H          68
#define AL_ROW_FIRST_Y    64
#define AL_ROW_STEP_Y     80
#define AL_TOGGLE_CENTER  54
#define AL_ONOFF_TEXT_Y   22   /* 相对行顶：BODY 字号垂直居中 */
#define AL_TIME_X         104
#define AL_TIME_TEXT_Y    20   /* 相对行顶：TITLE 字号垂直居中 */
#define AL_H_MINUS_X      198
#define AL_H_PLUS_X       234
#define AL_M_MINUS_X      278
#define AL_M_PLUS_X       314
#define AL_ADJUST_Y       18   /* 相对行顶 */
#define AL_ADJUST_W       34
#define AL_ADJUST_H       32

#define AL_ALARM_TITLE_Y  120
#define AL_ALARM_TIME_Y   200
#define AL_ALARM_HINT_Y   384

/* ---- 事件回调与主任务之间的载荷槽 ---- */
static portMUX_TYPE s_pending_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_alarm_pending = false;
static timer_alarm_event_t s_pending_alarm{};

/**
 * @brief EVENT_TIMER_ALARM_FIRED 的回调
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件消息（载荷 timer_alarm_event_t）
 *   - user_ctx: [in] 未使用
 * 做哪些处理：校验载荷后在临界区里拷进静态槽并置标志。**不碰任何 UI**：
 *            回调在 TimerService 的任务上执行，lv_* 只能在主任务调用。
 * 返回哪些值：无
 */
static void on_alarm_fired(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    if (event_msg == nullptr || event_msg->event_id != EVENT_TIMER_ALARM_FIRED) {
        return;
    }
    if (event_msg->data == nullptr || event_msg->data_len < sizeof(timer_alarm_event_t)) {
        return;
    }

    const timer_alarm_event_t *event = static_cast<const timer_alarm_event_t *>(event_msg->data);
    if (event->index >= TIMER_SERVICE_ALARM_COUNT || event->hours > 23 || event->minutes > 59) {
        return;
    }

    portENTER_CRITICAL(&s_pending_lock);
    s_pending_alarm = *event;
    s_alarm_pending = true;
    portEXIT_CRITICAL(&s_pending_lock);
}

/**
 * @brief 设置对象可见性，失败时打日志
 *
 * @details
 * 传入参数：
 *   - item: [in] 对象句柄，可为 NULL
 *   - visible: [in] 目标可见性
 * 做哪些处理：仅用于状态切换（不是每帧路径），因此不做缓存判断。
 * 返回哪些值：无
 */
static void set_visible_or_warn(ui_item_handle_t item, bool visible) {
    if (item == nullptr) {
        return;
    }
    esp_err_t err = ui_draw_set_visible(item, visible);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设置可见性失败: %s", esp_err_to_name(err));
    }
}

/**
 * @brief 初始化画布、界面与事件订阅
 *
 * @details
 * 传入参数：无
 * 做哪些处理：清空待显示槽；创建列表页与报警页；用哨兵值清掉配置缓存，
 *            强制首次 refresh_alarms() 真正写一遍文本；最后订阅闹钟事件。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 *   - ESP_FAIL: 画布或界面对象创建失败（画布已回滚）
 *   - 其它: event_bus_subscribe() 的错误码（画布已回滚）
 */
esp_err_t AlarmApp::init() {
    portENTER_CRITICAL(&s_pending_lock);
    s_alarm_pending = false;
    portEXIT_CRITICAL(&s_pending_lock);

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

    m_alarm_screen = false;
    m_config_error_logged = false;
    m_fired_index = 0xFF;
    m_touch_valid = false;
    m_alarm_time_text[0] = '\0';
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        /* 哨兵值保证与任何合法配置都不同，首次刷新必然写入文本。 */
        m_cached[i].hours = 0xFF;
        m_cached[i].minutes = 0xFF;
        m_cached[i].enabled = true;
        m_row_time_text[i][0] = '\0';
        /* 缓存置 true 强制 refresh_alarms() 对 ON/OFF 各写一次可见性，
           不会残留 build_ui() 阶段按零值缓存显示出来的 OFF 标签。 */
        m_on_visible[i] = true;
        m_off_visible[i] = true;
    }

    refresh_alarms();

    esp_err_t err = event_bus_subscribe(EVENT_TIMER_ALARM_FIRED, on_alarm_fired, nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "订阅闹钟事件失败: %s", esp_err_to_name(err));
        destroy();
        return err;
    }
    m_subscribed = true;

    return ESP_OK;
}

/**
 * @brief 创建列表页与报警页的全部对象
 *
 * @details
 * 传入参数：无
 * 做哪些处理：先建 4 行列表（背景、时间、ON/OFF、4 个调整按钮），再建
 *            整屏报警页（后创建，因此盖在列表页之上），并把报警页隐藏。
 * 返回哪些值：
 *   - ESP_OK: 全部创建成功
 *   - ESP_FAIL: 有对象创建失败
 */
esp_err_t AlarmApp::build_ui() {
    const int32_t center_x = BOARD_LCD_WIDTH / 2;

    m_title = TimerUi::make_label(m_canvas, center_x, AL_TITLE_Y, UI_FONT_TITLE,
                                  UI_ALIGN_CENTER, TimerUi::kColorText, "Alarm");
    if (m_title == nullptr) {
        return ESP_FAIL;
    }

    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        AlarmRow &row = m_rows[i];
        row.x = AL_ROW_X;
        row.y = AL_ROW_FIRST_Y + (int32_t)i * AL_ROW_STEP_Y;
        row.w = AL_ROW_W;
        row.h = AL_ROW_H;

        ui_rect_t bg{};
        bg.x = row.x;
        bg.y = row.y;
        bg.w = row.w;
        bg.h = row.h;
        bg.radius = 12;
        bg.color = TimerUi::kColorPanel;
        bg.opacity = 255;
        row.bg = ui_draw_rect(m_canvas, &bg);
        if (row.bg == nullptr) {
            ESP_LOGE(TAG, "创建闹钟行背景失败（索引 %u）", (unsigned)i);
            return ESP_FAIL;
        }

        row.on_label = TimerUi::make_label(m_canvas, AL_TOGGLE_CENTER, row.y + AL_ONOFF_TEXT_Y,
                                           UI_FONT_BODY, UI_ALIGN_CENTER, TimerUi::kColorOk, "ON");
        row.off_label = TimerUi::make_label(m_canvas, AL_TOGGLE_CENTER, row.y + AL_ONOFF_TEXT_Y,
                                            UI_FONT_BODY, UI_ALIGN_CENTER, TimerUi::kColorMuted,
                                            "OFF");
        row.time_label = TimerUi::make_label(m_canvas, AL_TIME_X, row.y + AL_TIME_TEXT_Y,
                                             UI_FONT_TITLE, UI_ALIGN_LEFT, TimerUi::kColorText,
                                             "00:00");
        if (row.on_label == nullptr || row.off_label == nullptr || row.time_label == nullptr) {
            return ESP_FAIL;
        }

        /* 两个状态标签初始都隐藏，由 refresh_alarms() 按配置显示其一。 */
        set_visible_or_warn(row.on_label, false);
        set_visible_or_warn(row.off_label, false);

        const int32_t adjust_y = row.y + AL_ADJUST_Y;
        if (TimerUi::make_button(m_canvas, &row.hour_minus, AL_H_MINUS_X, adjust_y, AL_ADJUST_W,
                                 AL_ADJUST_H, TimerUi::kColorButton, "H-", UI_FONT_SMALL) != ESP_OK ||
            TimerUi::make_button(m_canvas, &row.hour_plus, AL_H_PLUS_X, adjust_y, AL_ADJUST_W,
                                 AL_ADJUST_H, TimerUi::kColorButton, "H+", UI_FONT_SMALL) != ESP_OK ||
            TimerUi::make_button(m_canvas, &row.minute_minus, AL_M_MINUS_X, adjust_y, AL_ADJUST_W,
                                 AL_ADJUST_H, TimerUi::kColorButton, "M-", UI_FONT_SMALL) != ESP_OK ||
            TimerUi::make_button(m_canvas, &row.minute_plus, AL_M_PLUS_X, adjust_y, AL_ADJUST_W,
                                 AL_ADJUST_H, TimerUi::kColorButton, "M+", UI_FONT_SMALL) != ESP_OK) {
            return ESP_FAIL;
        }
    }

    /* ---- 报警页（整屏覆盖，最后创建） ---- */
    ui_rect_t full{};
    full.x = 0;
    full.y = 0;
    full.w = BOARD_LCD_WIDTH;
    full.h = BOARD_LCD_HEIGHT;
    full.radius = 0;
    full.color = 0x111827;
    full.opacity = 255;
    m_alarm_bg = ui_draw_rect(m_canvas, &full);
    m_alarm_title = TimerUi::make_label(m_canvas, center_x, AL_ALARM_TITLE_Y, UI_FONT_HUGE,
                                        UI_ALIGN_CENTER, TimerUi::kColorDanger, "Alarm");
    m_alarm_time_label = TimerUi::make_label(m_canvas, center_x, AL_ALARM_TIME_Y, UI_FONT_BODY,
                                             UI_ALIGN_CENTER, TimerUi::kColorText, "00:00");
    m_alarm_hint = TimerUi::make_label(m_canvas, center_x, AL_ALARM_HINT_Y, UI_FONT_SMALL,
                                       UI_ALIGN_CENTER, TimerUi::kColorMuted,
                                       "Tap Dismiss to stop");

    if (m_alarm_bg == nullptr || m_alarm_title == nullptr ||
        m_alarm_time_label == nullptr || m_alarm_hint == nullptr) {
        return ESP_FAIL;
    }
    if (TimerUi::make_button(m_canvas, &m_dismiss, 84, 292, 200, 72,
                             TimerUi::kColorDanger, "Dismiss", UI_FONT_BODY) != ESP_OK) {
        return ESP_FAIL;
    }

    apply_alarm_screen(false);
    return ESP_OK;
}

/**
 * @brief 读取闹钟配置，有变化才更新文本与状态
 *
 * @details
 * 传入参数：无
 * 做哪些处理：逐项读服务里的配置快照，与缓存比较；时间变化更新文本，
 *            启用状态变化切换 ON/OFF 标签。读取失败只按边沿告警一次。
 * 返回哪些值：无
 */
void AlarmApp::refresh_alarms() {
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        timer_alarm_t config{};
        esp_err_t err = timer_service_alarm_get(i, &config);
        if (err != ESP_OK) {
            if (!m_config_error_logged) {
                ESP_LOGW(TAG, "读取闹钟 %u 配置失败: %s", (unsigned)i, esp_err_to_name(err));
                m_config_error_logged = true;
            }
            return;
        }
        m_config_error_logged = false;

        bool changed = (config.hours != m_cached[i].hours) ||
                       (config.minutes != m_cached[i].minutes) ||
                       (config.enabled != m_cached[i].enabled);
        if (!changed) {
            continue;
        }
        m_cached[i] = config;

        char time_text[8];
        TimerUi::format_alarm_time(config.hours, config.minutes, time_text, sizeof(time_text));
        TimerUi::update_text_if_changed(m_rows[i].time_label, time_text, m_row_time_text[i],
                                        sizeof(m_row_time_text[i]));

        TimerUi::set_visible_if_changed(m_rows[i].on_label, config.enabled, &m_on_visible[i]);
        TimerUi::set_visible_if_changed(m_rows[i].off_label, !config.enabled, &m_off_visible[i]);
    }
}

/**
 * @brief 在列表页与报警页之间切换
 *
 * @details
 * 传入参数：
 *   - active: [in] true 显示报警页，false 显示列表页
 * 做哪些处理：逐对象设置可见性；列表页恢复时 ON/OFF 标签按缓存配置显示。
 *            只在状态切换时调用，因此不做每帧缓存优化。
 * 返回哪些值：无
 */
void AlarmApp::apply_alarm_screen(bool active) {
    m_alarm_screen = active;

    set_visible_or_warn(m_title, !active);

    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        AlarmRow &row = m_rows[i];
        set_visible_or_warn(row.bg, !active);
        set_visible_or_warn(row.time_label, !active);
        set_visible_or_warn(row.hour_minus.bg, !active);
        set_visible_or_warn(row.hour_minus.label, !active);
        set_visible_or_warn(row.hour_plus.bg, !active);
        set_visible_or_warn(row.hour_plus.label, !active);
        set_visible_or_warn(row.minute_minus.bg, !active);
        set_visible_or_warn(row.minute_minus.label, !active);
        set_visible_or_warn(row.minute_plus.bg, !active);
        set_visible_or_warn(row.minute_plus.label, !active);

        bool show_on = !active && m_cached[i].enabled;
        bool show_off = !active && !m_cached[i].enabled;
        set_visible_or_warn(row.on_label, show_on);
        set_visible_or_warn(row.off_label, show_off);
        m_on_visible[i] = show_on;
        m_off_visible[i] = show_off;
    }

    set_visible_or_warn(m_alarm_bg, active);
    set_visible_or_warn(m_alarm_title, active);
    set_visible_or_warn(m_alarm_time_label, active);
    set_visible_or_warn(m_alarm_hint, active);
    set_visible_or_warn(m_dismiss.bg, active);
    set_visible_or_warn(m_dismiss.label, active);
}

/**
 * @brief 关闭当前响铃并回到列表页
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 timer_service_alarm_dismiss()（传当前闹钟索引）；即使
 *            服务报告"当前没有在响"，也把界面切回列表页——用户点了
 *            Dismiss 就应当离开报警页。最后刷新一次列表文本。
 * 返回哪些值：无
 */
void AlarmApp::dismiss_alarm() {
    esp_err_t err = timer_service_alarm_dismiss(m_fired_index);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "关闭闹钟响铃失败: %s", esp_err_to_name(err));
    }

    m_fired_index = 0xFF;
    apply_alarm_screen(false);
    refresh_alarms();
}

/**
 * @brief 每帧处理待显示的报警与配置刷新
 *
 * @details
 * 传入参数：无
 * 做哪些处理：在临界区里取走事件回调留下的载荷（只拷数据），更新报警页
 *            时间文本并切到报警页；列表页可见时刷新 4 个闹钟的文本。
 * 返回哪些值：无
 */
void AlarmApp::update() {
    bool pending = false;
    timer_alarm_event_t event{};

    portENTER_CRITICAL(&s_pending_lock);
    if (s_alarm_pending) {
        event = s_pending_alarm;
        s_alarm_pending = false;
        pending = true;
    }
    portEXIT_CRITICAL(&s_pending_lock);

    if (pending) {
        m_fired_index = event.index;

        char time_text[8];
        TimerUi::format_alarm_time(event.hours, event.minutes, time_text, sizeof(time_text));
        TimerUi::update_text_if_changed(m_alarm_time_label, time_text, m_alarm_time_text,
                                        sizeof(m_alarm_time_text));

        if (!m_alarm_screen) {
            apply_alarm_screen(true);
        }
    }

    if (!m_alarm_screen) {
        refresh_alarms();
    }
}

/**
 * @brief 帧绘制钩子（空实现）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：无；文本已就地更新，页面切换在 update()/触摸处理里完成。
 * 返回哪些值：无
 */
void AlarmApp::draw() {
}

/**
 * @brief 处理触摸事件
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件消息
 * 做哪些处理：
 *   - 报警页：只响应 Dismiss；
 *   - 列表页：左侧 88 px 区域切换启用；H−/H+/M−/M+ 以 ±60/±1 分钟调整。
 * 返回哪些值：
 *   - true: 已消费（触摸）
 *   - false: 按键与其它事件，交给默认路由
 */
bool AlarmApp::onEvent(const event_message_t *event_msg) {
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

            if (m_alarm_screen) {
                if (m_dismiss.contains(touch.x, touch.y)) {
                    dismiss_alarm();
                }
                return true;
            }

            bool handled = false;
            esp_err_t err = ESP_OK;

            for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT && !handled; i++) {
                AlarmRow &row = m_rows[i];

                if (row.contains_toggle(touch.x, touch.y)) {
                    timer_alarm_t config{};
                    err = timer_service_alarm_get(i, &config);
                    if (err == ESP_OK) {
                        err = timer_service_alarm_set_enabled(i, !config.enabled);
                    }
                    handled = true;
                } else if (row.hour_minus.contains(touch.x, touch.y)) {
                    err = timer_service_alarm_adjust(i, -60);
                    handled = true;
                } else if (row.hour_plus.contains(touch.x, touch.y)) {
                    err = timer_service_alarm_adjust(i, 60);
                    handled = true;
                } else if (row.minute_minus.contains(touch.x, touch.y)) {
                    err = timer_service_alarm_adjust(i, -1);
                    handled = true;
                } else if (row.minute_plus.contains(touch.x, touch.y)) {
                    err = timer_service_alarm_adjust(i, 1);
                    handled = true;
                }
            }

            if (err != ESP_OK) {
                ESP_LOGW(TAG, "闹钟操作失败: %s", esp_err_to_name(err));
            }
            if (handled) {
                refresh_alarms();
            }
            return true;
        }

        default:
            /* BOOT 键不消费：交给 AppManager 的默认导航。 */
            return false;
    }
}

/**
 * @brief 取消订阅并销毁画布
 *
 * @details
 * 传入参数：无
 * 做哪些处理：先取消 EVENT_TIMER_ALARM_FIRED 订阅，再销毁画布并把句柄
 *            置空。闹钟配置和响铃状态保留在服务里。
 * 返回哪些值：无
 */
void AlarmApp::destroy() {
    esp_err_t err = ESP_OK;
    if (m_subscribed) {
        err = event_bus_unsubscribe(EVENT_TIMER_ALARM_FIRED, on_alarm_fired);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "取消闹钟事件订阅失败: %s", esp_err_to_name(err));
        }
        m_subscribed = false;
    }

    if (m_canvas != nullptr) {
        err = ui_service_destroy_app_canvas(m_canvas);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "销毁画布失败: %s", esp_err_to_name(err));
        }
        m_canvas = nullptr;
    }

    m_title = nullptr;
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        m_rows[i].bg = nullptr;
        m_rows[i].time_label = nullptr;
        m_rows[i].on_label = nullptr;
        m_rows[i].off_label = nullptr;
        m_rows[i].hour_minus = TimerUi::Button{};
        m_rows[i].hour_plus = TimerUi::Button{};
        m_rows[i].minute_minus = TimerUi::Button{};
        m_rows[i].minute_plus = TimerUi::Button{};
    }
    m_alarm_bg = nullptr;
    m_alarm_title = nullptr;
    m_alarm_time_label = nullptr;
    m_alarm_hint = nullptr;
    m_dismiss = TimerUi::Button{};
    m_alarm_screen = false;
    m_touch_valid = false;
}

}  // namespace Apps
