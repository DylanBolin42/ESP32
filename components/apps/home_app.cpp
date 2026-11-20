/**
 * @file home_app.cpp
 * @brief 主界面 App 实现：RTC 时钟与触摸设时
 *
 * @details
 * 绘制只走 `services/ui_draw.h`，时间只走 `RTCService`。界面是 retained mode：
 * 文本对象建一次，时间变化时用 ui_draw_text_update() 改内容，不在 update()
 * 里反复创建对象。
 */

#include "HomeApp.h"

#include <cstdio>
#include <cstring>

#include "AppManager.h"
#include "board_config.h"
#include "event_bus.h"
#include "services/ui_events.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "HOME_APP";

namespace {

/* ---- 屏幕与布局 ---- */
constexpr int32_t kWidth  = BOARD_LCD_WIDTH;
constexpr int32_t kHeight = BOARD_LCD_HEIGHT;

/* ---- 显示模式布局 ---- */
constexpr int32_t kDateY      = 142;
constexpr int32_t kTimeY      = 172;
constexpr int32_t kSecondsY   = 240;
constexpr int32_t kStatusY    = 174;
constexpr int32_t kHintY      = 408;
constexpr int32_t kClockLeft  = 32;
constexpr int32_t kClockRight = kWidth - 32;
constexpr int32_t kClockTop   = 130;
constexpr int32_t kClockBottom = 282;

/* ---- 设时模式布局 ---- */
constexpr int32_t kRowTop      = 84;
constexpr int32_t kRowStep     = 52;
constexpr int32_t kButtonH     = 44;
constexpr int32_t kButtonW     = 52;
constexpr int32_t kMinusX      = 16;
constexpr int32_t kPlusX       = kWidth - 16 - kButtonW;
constexpr int32_t kFieldNameX  = 84;
constexpr int32_t kFieldValueX = 232;
constexpr int32_t kActionY     = 384;
constexpr int32_t kActionH     = 48;

/* ---- 配色 ---- */
constexpr uint32_t kColorDate   = 0x8FA3B8;
constexpr uint32_t kColorTime   = 0xFFFFFF;
constexpr uint32_t kColorHint   = 0x5E7184;
constexpr uint32_t kColorStatus = 0xFFB454;
constexpr uint32_t kColorButton = 0x243447;
constexpr uint32_t kColorCancel = 0x3A2A2A;
constexpr uint32_t kColorSave   = 0x1F6F4A;

/**
 * @brief 返回某年某月的天数
 *
 * @details
 * 传入参数：
 *   - year: [in] 年份
 *   - month: [in] 月份（1..12）
 * 做哪些处理：按公历闰年规则计算，用于设时界面的日期回绕与合法性收敛。
 * 返回哪些值：该月天数（参数越界时按 31 处理）
 */
int days_in_month(int year, int month) {
    static const int kDays[12] = {31, 28, 31, 30, 31, 30,
                                  31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12) {
        return 31;
    }
    if (month == 2) {
        const bool leap = (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
        return leap ? 29 : 28;
    }
    return kDays[month - 1];
}

bool same_time(const rtc_time_t &a, const rtc_time_t &b) {
    return a.year == b.year && a.month == b.month && a.day == b.day &&
           a.hour == b.hour && a.minute == b.minute && a.second == b.second;
}

bool fields_valid(const rtc_time_t &t) {
    return t.year >= 2000 && t.year <= 2099 &&
           t.month >= 1 && t.month <= 12 &&
           t.day >= 1 && t.day <= 31 &&
           t.hour <= 23 && t.minute <= 59 && t.second <= 59;
}

} // namespace

namespace Apps {

const char *HomeApp::getName() const {
    return AppFramework::AppNames::HOME;
}

uint32_t HomeApp::now_ms() {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

void HomeApp::set_text(ui_item_handle_t item, const char *text) {
    if (item == nullptr || text == nullptr) {
        return;
    }
    esp_err_t err = ui_draw_text_update(item, text);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "更新文本失败: %s", esp_err_to_name(err));
    }
}

void HomeApp::show_item(ui_item_handle_t item, bool visible) {
    if (item == nullptr) {
        return;
    }
    esp_err_t err = ui_draw_set_visible(item, visible);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设置文本可见性失败: %s", esp_err_to_name(err));
    }
}

ui_item_handle_t HomeApp::add_text(int32_t x, int32_t y, ui_font_t font,
                                   ui_align_t align, uint32_t color,
                                   const char *text) {
    ui_text_t t = {};
    t.x     = x;
    t.y     = y;
    t.font  = font;
    t.align = align;
    t.color = color;

    ui_item_handle_t item = ui_draw_text(m_canvas, &t, text);
    if (item == nullptr) {
        ESP_LOGW(TAG, "创建文本失败: %s", (text != nullptr) ? text : "(null)");
    }
    return item;
}

esp_err_t HomeApp::init() {
    m_mode              = Mode::DISPLAY;
    m_trusted           = false;
    m_have_time         = false;
    m_have_shown        = false;
    m_shown_trusted     = false;
    m_rtc_error_logged  = false;
    m_now               = rtc_time_t{};
    m_shown             = rtc_time_t{};
    for (int i = 0; i < kFieldCount; ++i) {
        m_edit[i] = 0;
    }

    m_canvas = ui_service_create_app_canvas(getName());
    if (m_canvas == nullptr) {
        ESP_LOGE(TAG, "申请画布失败，主界面无法显示");
        return ESP_FAIL;
    }

    build_display_ui();

    m_last_rtc_ms = now_ms() - 1000u;  /* 第一次 update() 立即读 RTC */
    return ESP_OK;
}

void HomeApp::build_display_ui() {
    if (m_canvas == nullptr) {
        return;
    }

    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "清空画布失败: %s", esp_err_to_name(err));
    }

    /* ui_draw_reset() 释放旧对象，旧句柄必须立即作废。 */
    m_date_item      = nullptr;
    m_time_item      = nullptr;
    m_seconds_item   = nullptr;
    m_status_item    = nullptr;
    m_hint_item      = nullptr;
    for (int i = 0; i < kFieldCount; ++i) {
        m_edit_value_items[i] = nullptr;
    }
    m_edit_hint_item = nullptr;

    m_date_item    = add_text(kWidth / 2, kDateY, UI_FONT_BODY, UI_ALIGN_CENTER,
                              kColorDate, "");
    m_time_item    = add_text(kWidth / 2, kTimeY, UI_FONT_HUGE, UI_ALIGN_CENTER,
                              kColorTime, "--:--");
    m_seconds_item = add_text(kWidth / 2, kSecondsY, UI_FONT_BODY, UI_ALIGN_CENTER,
                              kColorDate, "--");
    m_status_item  = add_text(kWidth / 2, kStatusY, UI_FONT_TITLE, UI_ALIGN_CENTER,
                              kColorStatus, "Not calibrated");
    m_hint_item    = add_text(kWidth / 2, kHintY, UI_FONT_SMALL, UI_ALIGN_CENTER,
                              kColorHint, "Tap clock to set time");

    m_have_shown = false;
    apply_display_state(true);
}

void HomeApp::build_settime_ui() {
    if (m_canvas == nullptr) {
        return;
    }

    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "清空画布失败: %s", esp_err_to_name(err));
    }

    m_date_item  = nullptr;
    m_time_item  = nullptr;
    m_seconds_item = nullptr;
    m_status_item  = nullptr;
    m_hint_item    = nullptr;
    for (int i = 0; i < kFieldCount; ++i) {
        m_edit_value_items[i] = nullptr;
    }
    m_edit_hint_item = nullptr;

    add_text(kWidth / 2, 18, UI_FONT_TITLE, UI_ALIGN_CENTER, kColorTime, "Set Time");

    static const char *const kFieldNames[kFieldCount] = {
        "Year", "Month", "Day", "Hour", "Minute"
    };

    for (int i = 0; i < kFieldCount; ++i) {
        const int32_t row_y = kRowTop + i * kRowStep;

        ui_rect_t minus = {kMinusX, row_y, kButtonW, kButtonH, 12, kColorButton, 255};
        if (ui_draw_rect(m_canvas, &minus) == nullptr) {
            ESP_LOGW(TAG, "创建减号按钮失败（第 %d 行）", i);
        }
        add_text(kMinusX + kButtonW / 2, row_y + 8, UI_FONT_BODY,
                 UI_ALIGN_CENTER, kColorTime, "-");

        add_text(kFieldNameX, row_y + 10, UI_FONT_BODY, UI_ALIGN_LEFT,
                 kColorDate, kFieldNames[i]);

        m_edit_value_items[i] = add_text(kFieldValueX, row_y + 10, UI_FONT_BODY,
                                         UI_ALIGN_CENTER, kColorTime, "00");

        ui_rect_t plus = {kPlusX, row_y, kButtonW, kButtonH, 12, kColorButton, 255};
        if (ui_draw_rect(m_canvas, &plus) == nullptr) {
            ESP_LOGW(TAG, "创建加号按钮失败（第 %d 行）", i);
        }
        add_text(kPlusX + kButtonW / 2, row_y + 8, UI_FONT_BODY,
                 UI_ALIGN_CENTER, kColorTime, "+");
    }

    ui_rect_t cancel = {16, kActionY, 160, kActionH, 12, kColorCancel, 255};
    if (ui_draw_rect(m_canvas, &cancel) == nullptr) {
        ESP_LOGW(TAG, "创建取消按钮失败");
    }
    add_text(96, kActionY + 10, UI_FONT_BODY, UI_ALIGN_CENTER, kColorTime, "Cancel");

    ui_rect_t save = {192, kActionY, 160, kActionH, 12, kColorSave, 255};
    if (ui_draw_rect(m_canvas, &save) == nullptr) {
        ESP_LOGW(TAG, "创建保存按钮失败");
    }
    add_text(272, kActionY + 10, UI_FONT_BODY, UI_ALIGN_CENTER, kColorTime, "Save");

    m_edit_hint_item = add_text(kWidth / 2, 348, UI_FONT_SMALL, UI_ALIGN_CENTER,
                                kColorHint, "Adjust values, then Save");
    update_edit_labels();
}

void HomeApp::apply_display_state(bool force) {
    if (m_mode != Mode::DISPLAY || m_canvas == nullptr) {
        return;
    }
    if (!force && m_have_shown && m_trusted == m_shown_trusted) {
        /* 未校准时界面内容与具体秒数无关，不必每秒重复写同一段提示。 */
        if (!m_trusted || same_time(m_shown, m_now)) {
            return;
        }
    }

    m_have_shown    = true;
    m_shown_trusted = m_trusted;
    m_shown         = m_now;

    char buf[24];

    if (m_trusted) {
        show_item(m_date_item, true);
        show_item(m_time_item, true);
        show_item(m_seconds_item, true);
        show_item(m_status_item, false);

        snprintf(buf, sizeof(buf), "%04u-%02u-%02u",
                 (unsigned)m_now.year, (unsigned)m_now.month, (unsigned)m_now.day);
        set_text(m_date_item, buf);

        snprintf(buf, sizeof(buf), "%02u:%02u",
                 (unsigned)m_now.hour, (unsigned)m_now.minute);
        set_text(m_time_item, buf);

        snprintf(buf, sizeof(buf), "%02u", (unsigned)m_now.second);
        set_text(m_seconds_item, buf);

        set_text(m_hint_item, "Tap clock to set time");
    } else {
        show_item(m_date_item, false);
        show_item(m_time_item, false);
        show_item(m_seconds_item, false);
        show_item(m_status_item, true);

        set_text(m_status_item, "Not calibrated");
        set_text(m_hint_item, "Tap clock to set the time");
    }
}

void HomeApp::update_edit_labels() {
    char buf[8];

    for (int i = 0; i < kFieldCount; ++i) {
        switch (i) {
            case 0: snprintf(buf, sizeof(buf), "%04d", m_edit[i]); break;
            default: snprintf(buf, sizeof(buf), "%02d", m_edit[i]); break;
        }
        set_text(m_edit_value_items[i], buf);
    }
}

void HomeApp::refresh_time() {
    if (m_mode != Mode::DISPLAY) {
        return;
    }

    rtc_time_t t = {};
    bool oscillator_stopped = true;
    esp_err_t err = rtc_service_get_datetime_checked(&t, &oscillator_stopped);

    if (err == ESP_OK) {
        if (m_rtc_error_logged) {
            ESP_LOGI(TAG, "RTC 读取已恢复");
            m_rtc_error_logged = false;
        }
        m_have_time = true;
        m_now       = t;
        m_trusted   = !oscillator_stopped && fields_valid(t);
    } else {
        if (!m_rtc_error_logged) {
            m_rtc_error_logged = true;
            ESP_LOGW(TAG, "读取 RTC 失败: %s（后续失败不再重复打印）",
                     esp_err_to_name(err));
        }
        /* 从未成功读过：如实显示「未校准」。读过一次后遇到瞬时总线错误，
           保留上一秒的读数（最多旧 1 秒），避免时钟闪成空白。 */
        if (!m_have_time) {
            m_trusted = false;
        }
    }

    apply_display_state(false);
}

void HomeApp::enter_set_mode() {
    if (m_mode == Mode::SET_TIME) {
        return;
    }

    rtc_time_t base = {};
    if (m_have_time) {
        base = m_now;
    } else {
        /* 没有可信来源时从一个明确、合法的日期开始，绝不假装成当前时间。 */
        base.year   = 2026;
        base.month  = 1;
        base.day    = 1;
        base.hour   = 0;
        base.minute = 0;
        base.second = 0;
    }

    if (base.year < 2000 || base.year > 2099) {
        base.year = 2026;
    }
    if (base.month < 1 || base.month > 12) {
        base.month = 1;
    }
    const int max_day = days_in_month(base.year, base.month);
    if (base.day < 1 || base.day > max_day) {
        base.day = 1;
    }
    if (base.hour > 23) {
        base.hour = 0;
    }
    if (base.minute > 59) {
        base.minute = 0;
    }

    m_edit[0] = base.year;
    m_edit[1] = base.month;
    m_edit[2] = base.day;
    m_edit[3] = base.hour;
    m_edit[4] = base.minute;

    m_mode = Mode::SET_TIME;
    build_settime_ui();
    ESP_LOGI(TAG, "进入设时模式");
}

void HomeApp::leave_set_mode() {
    m_mode       = Mode::DISPLAY;
    m_have_shown = false;
    build_display_ui();
    /* 立即读一次，回到显示模式时不会短暂停留在旧值上。 */
    m_last_rtc_ms = now_ms() - 1000u;
    refresh_time();
}

void HomeApp::adjust_field(int field, int delta) {
    if (field < 0 || field >= kFieldCount) {
        return;
    }

    switch (field) {
        case 0: {  /* 年 */
            m_edit[0] += delta;
            if (m_edit[0] > 2099) { m_edit[0] = 2000; }
            if (m_edit[0] < 2000) { m_edit[0] = 2099; }
            break;
        }
        case 1: {  /* 月 */
            m_edit[1] += delta;
            if (m_edit[1] > 12) { m_edit[1] = 1; }
            if (m_edit[1] < 1)  { m_edit[1] = 12; }
            break;
        }
        case 2: {  /* 日 */
            const int max_day = days_in_month(m_edit[0], m_edit[1]);
            m_edit[2] += delta;
            if (m_edit[2] > max_day) { m_edit[2] = 1; }
            if (m_edit[2] < 1)       { m_edit[2] = max_day; }
            break;
        }
        case 3: {  /* 时 */
            m_edit[3] += delta;
            if (m_edit[3] > 23) { m_edit[3] = 0; }
            if (m_edit[3] < 0)  { m_edit[3] = 23; }
            break;
        }
        default: {  /* 分 */
            m_edit[4] += delta;
            if (m_edit[4] > 59) { m_edit[4] = 0; }
            if (m_edit[4] < 0)  { m_edit[4] = 59; }
            break;
        }
    }

    /* 改年/月后把「日」收敛到该月合法范围（例如 1/31 → 2/28）。 */
    if (field == 0 || field == 1) {
        const int max_day = days_in_month(m_edit[0], m_edit[1]);
        if (m_edit[2] > max_day) {
            m_edit[2] = max_day;
        }
    }

    update_edit_labels();
}

void HomeApp::save_edit() {
    rtc_time_t t = {};
    t.year   = (uint16_t)m_edit[0];
    t.month  = (uint8_t)m_edit[1];
    t.day    = (uint8_t)m_edit[2];
    t.hour   = (uint8_t)m_edit[3];
    t.minute = (uint8_t)m_edit[4];
    t.second = 0;

    esp_err_t err = rtc_service_set_datetime(&t);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "写入 RTC 失败: %s", esp_err_to_name(err));
        set_text(m_edit_hint_item, "Save failed - try again");
        return;
    }

    ESP_LOGI(TAG, "RTC 时间已设置: %04u-%02u-%02u %02u:%02u",
             (unsigned)t.year, (unsigned)t.month, (unsigned)t.day,
             (unsigned)t.hour, (unsigned)t.minute);

    m_have_time = true;
    m_now       = t;
    m_trusted   = true;
    leave_set_mode();
}

void HomeApp::handle_settime_touch(int16_t x, int16_t y) {
    for (int i = 0; i < kFieldCount; ++i) {
        const int32_t row_y = kRowTop + i * kRowStep;
        if (y < row_y || y >= row_y + kButtonH) {
            continue;
        }
        if (x >= kMinusX && x < kMinusX + kButtonW) {
            adjust_field(i, -1);
            return;
        }
        if (x >= kPlusX && x < kPlusX + kButtonW) {
            adjust_field(i, 1);
            return;
        }
    }

    if (y >= kActionY && y < kActionY + kActionH) {
        if (x >= 16 && x < 176) {
            ESP_LOGI(TAG, "设时取消");
            leave_set_mode();
            return;
        }
        if (x >= 192 && x < 352) {
            save_edit();
            return;
        }
    }
}

void HomeApp::update() {
    const uint32_t now = now_ms();

    if (m_mode == Mode::DISPLAY && (uint32_t)(now - m_last_rtc_ms) >= 1000u) {
        m_last_rtc_ms = now;
        refresh_time();
    }
}

void HomeApp::draw() {
    /* retained mode：文本对象留在屏上，时间变化时在 refresh_time() 里更新，
       这里没有逐帧绘制工作。 */
}

bool HomeApp::onEvent(const event_message_t *event_msg) {
    if (event_msg == nullptr) {
        return false;
    }

    switch (event_msg->event_id) {
        case EVENT_KEY_BOOT_UP:
            /* 显示模式下让 AppManager 打开菜单；设时模式下 BOOT 短按当作取消。
               长按（800 ms）不经过这里：AppManager 用它回主界面。 */
            if (m_mode == Mode::SET_TIME) {
                ESP_LOGI(TAG, "设时取消（BOOT 键）");
                leave_set_mode();
                return true;
            }
            return false;

        case EVENT_UI_TOUCH_DOWN: {
            if (event_msg->data == nullptr ||
                event_msg->data_len < sizeof(ui_touch_payload_t)) {
                return false;
            }
            /* 载荷只在本次回调期间有效，先拷走坐标。 */
            ui_touch_payload_t p = {};
            memcpy(&p, event_msg->data, sizeof(p));

            if (m_mode == Mode::DISPLAY) {
                if (p.x >= kClockLeft && p.x <= kClockRight &&
                    p.y >= kClockTop && p.y <= kClockBottom) {
                    enter_set_mode();
                    return true;
                }
                return false;
            }

            handle_settime_touch(p.x, p.y);
            return true;
        }

        case EVENT_UI_TOUCH_MOVE:
        case EVENT_UI_TOUCH_UP:
            /* 设时界面自己接管触摸序列；显示模式不消费（默认路由也无动作）。 */
            return m_mode == Mode::SET_TIME;

        default:
            return false;
    }
}

void HomeApp::destroy() {
    if (m_canvas != nullptr) {
        esp_err_t err = ui_service_destroy_app_canvas(m_canvas);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "销毁画布失败: %s", esp_err_to_name(err));
        }
    }

    m_canvas         = nullptr;
    m_date_item      = nullptr;
    m_time_item      = nullptr;
    m_seconds_item   = nullptr;
    m_status_item    = nullptr;
    m_hint_item      = nullptr;
    m_edit_hint_item = nullptr;
    for (int i = 0; i < kFieldCount; ++i) {
        m_edit_value_items[i] = nullptr;
    }

    m_mode       = Mode::DISPLAY;
    m_have_shown = false;
}

} // namespace Apps
