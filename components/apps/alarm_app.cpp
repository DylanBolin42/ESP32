/**
 * @file alarm_app.cpp
 * @brief 闹钟 App 实现：列表 / 编辑 / 铃声选择三页
 *
 * @details
 * 页面切换与离散状态变化（重复规则、七天开关、扫描完成）只在
 * `m_need_rebuild` 置位后由 build_ui() 重建一次；每帧路径只做文本比较与
 * 滚轮/滚动列表的 update()，不创建对象、不打日志。
 *
 * 长按进入编辑：`EVENT_UI_TOUCH_LONG_PRESS` 只带长按点坐标，而长按期间手指
 * 允许有 24 px 抖动，所以要用 `TOUCH_DOWN` 时记录的行号，不能拿长按点再
 * 判一次（那会在行边缘漏判）。
 */

#include "AlarmApp.h"

#include <cstdio>
#include <cstring>

#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "ALARM_APP";

namespace {

/* ---- 列表页布局（屏幕 368 × 448） ---- */
constexpr int32_t AL_TITLE_Y        = 12;
constexpr int32_t AL_ROW_X          = 8;
constexpr int32_t AL_ROW_W          = 352;
constexpr int32_t AL_ROW_H          = 74;
constexpr int32_t AL_ROW_FIRST_Y    = 56;
constexpr int32_t AL_ROW_STEP_Y     = 84;
constexpr int32_t AL_TOGGLE_CENTER  = 40;
constexpr int32_t AL_TIME_X         = 68;
constexpr int32_t AL_INFO_X         = 150;
constexpr int32_t AL_REPEAT_DY      = 12;
constexpr int32_t AL_RING_DY        = 40;
constexpr int32_t AL_HINT_Y         = 408;

/* ---- 编辑页布局 ---- */
constexpr int32_t AL_EDIT_TITLE_Y    = 8;
constexpr int32_t AL_WHEEL_LABEL_Y   = 38;
constexpr int32_t AL_WHEEL_Y         = 58;
constexpr int32_t AL_WHEEL_ROW_H     = 40;
constexpr int32_t AL_WHEEL_H         = 5 * AL_WHEEL_ROW_H;
constexpr int32_t AL_HOUR_X          = 44;
constexpr int32_t AL_MIN_X           = 214;
constexpr int32_t AL_WHEEL_W         = 110;
constexpr int32_t AL_REPEAT_Y        = 266;
constexpr int32_t AL_REPEAT_H        = 40;
constexpr int32_t AL_DAY_Y           = 312;
constexpr int32_t AL_DAY_H           = 32;
constexpr int32_t AL_DAY_W           = 46;
constexpr int32_t AL_DAY_STEP        = 50;
constexpr int32_t AL_DAY_X0          = 8;
constexpr int32_t AL_RING_ROW_Y      = 350;
constexpr int32_t AL_RING_ROW_H      = 40;
constexpr int32_t AL_ACTIONS_Y       = 398;
constexpr int32_t AL_ACTION_H        = 44;

/* ---- 铃声选择页布局 ---- */
constexpr int32_t AL_PICKER_TITLE_Y  = 8;
constexpr int32_t AL_PICKER_LIST_X   = 8;
constexpr int32_t AL_PICKER_LIST_Y   = 52;
constexpr int32_t AL_PICKER_LIST_W   = 344;
constexpr int32_t AL_PICKER_LIST_H   = 280;
constexpr int32_t AL_PICKER_ROW_H    = 56;
constexpr int32_t AL_PICKER_VISIBLE  = 5;
constexpr int32_t AL_PICKER_STATUS_Y = 340;
constexpr int32_t AL_PICKER_CANCEL_X = 104;
constexpr int32_t AL_PICKER_CANCEL_Y = 384;
constexpr int32_t AL_PICKER_CANCEL_W = 160;
constexpr int32_t AL_PICKER_CANCEL_H = 48;

/** 列表页每一项最多显示的字符数（14 px 字体，右侧信息区约 210 px） */
constexpr size_t AL_LIST_TEXT_CHARS = 26;

const char *const kDayAbbr[7] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};

/** @brief 超长文本截断并加省略号（按字符，界面字体只有 ASCII） */
void fit_chars(char *text, size_t max_chars) {
    size_t length = strlen(text);
    if (length <= max_chars) {
        return;
    }
    if (max_chars < 3) {
        text[max_chars] = '\0';
        return;
    }
    text[max_chars - 3] = '.';
    text[max_chars - 2] = '.';
    text[max_chars - 1] = '.';
    text[max_chars] = '\0';
}

/** @brief 设置可见性，失败时告警（只在重建/状态切换时调用） */
void set_visible_checked(ui_item_handle_t item, bool visible) {
    if (item == nullptr) {
        return;
    }
    esp_err_t err = ui_draw_set_visible(item, visible);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设置可见性失败: %s", esp_err_to_name(err));
    }
}

/** @brief UiWheel 的小时条目格式 */
const char *wheel_hour_text(void *ctx, int index, char *buf, size_t cap) {
    (void)ctx;
    snprintf(buf, cap, "%02d", index);
    return buf;
}

/** @brief UiWheel 的分钟条目格式 */
const char *wheel_minute_text(void *ctx, int index, char *buf, size_t cap) {
    (void)ctx;
    snprintf(buf, cap, "%02d", index);
    return buf;
}

}  // namespace

namespace Apps {

/* ========================================================================= */
/*                              生命周期                                     */
/* ========================================================================= */

esp_err_t AlarmApp::init() {
    m_canvas = ui_service_create_app_canvas(getName());
    if (m_canvas == nullptr) {
        ESP_LOGE(TAG, "申请画布失败");
        return ESP_FAIL;
    }

    m_page = Page::LIST;
    m_need_rebuild = false;
    m_touch_valid = false;
    m_down_row = -1;
    m_config_error_logged = false;

    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        m_cache_valid[i] = false;
        m_on_visible[i] = false;
        m_off_visible[i] = false;
        m_row_time_text[i][0] = '\0';
        m_row_repeat_text[i][0] = '\0';
        m_row_ring_text[i][0] = '\0';
    }

    if (build_ui() != ESP_OK) {
        ESP_LOGE(TAG, "构建界面失败");
        destroy();
        return ESP_FAIL;
    }
    return ESP_OK;
}

void AlarmApp::update() {
    if (m_canvas == nullptr) {
        return;
    }

    if (m_need_rebuild) {
        m_need_rebuild = false;
        if (build_ui() != ESP_OK) {
            ESP_LOGE(TAG, "重建界面失败");
        }
    }

    switch (m_page) {
        case Page::LIST:
            refresh_list();
            break;

        case Page::EDIT:
            if (m_wheels_created) {
                m_hour_wheel.update();
                m_minute_wheel.update();
            }
            break;

        case Page::PICKER: {
            music_scan_status_t scan;
            music_service_get_scan_status(&scan);
            if ((int)scan.state != m_picker_scan_state ||
                (scan.state == MUSIC_SCAN_DONE &&
                 scan.view_count != m_picker_song_count)) {
                /* 扫描完成/失败会改变可选歌曲数；下一帧重建一次即可。 */
                m_need_rebuild = true;
            }
            if (m_list_created) {
                m_ringtone_list.update();
            }
            break;
        }
    }
}

void AlarmApp::draw() {
    /* 保留模式对象由 ui_draw 维护；这里没有逐帧绘制工作。 */
}

/**
 * @brief 构建当前页面的全部对象
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 若还在编辑页，先把滚轮当前值同步回 m_edit_*（重建会销毁滚轮）；
 *   2. ui_draw_reset() 清空画布，再让两个控件只清句柄（对象随画布删除）；
 *   3. 按 m_page 重建对应页面。
 * 返回哪些值：
 *   - ESP_OK: 成功
 *   - ESP_FAIL: 画布为空或关键对象创建失败
 */
esp_err_t AlarmApp::build_ui() {
    if (m_canvas == nullptr) {
        return ESP_FAIL;
    }

    if (m_page == Page::EDIT && m_wheels_created) {
        sync_edit_values_from_wheels();
    }

    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "清空画布失败: %s", esp_err_to_name(err));
    }

    /* 只清句柄：真实对象已经随 ui_draw_reset() 一起删除。 */
    m_hour_wheel.destroy();
    m_minute_wheel.destroy();
    m_ringtone_list.destroy();
    m_wheels_created = false;
    m_list_created = false;
    reset_view_handles();

    switch (m_page) {
        case Page::LIST:
            return build_list();
        case Page::EDIT:
            return build_edit();
        case Page::PICKER:
            return build_picker();
    }
    return ESP_FAIL;
}

void AlarmApp::reset_view_handles() {
    m_title = nullptr;
    m_hint = nullptr;

    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        m_rows[i].bg = nullptr;
        m_rows[i].on_label = nullptr;
        m_rows[i].off_label = nullptr;
        m_rows[i].time_label = nullptr;
        m_rows[i].repeat_label = nullptr;
        m_rows[i].ring_label = nullptr;
        m_rows[i].x = 0;
        m_rows[i].y = 0;
        m_rows[i].w = 0;
        m_rows[i].h = 0;
    }

    m_repeat_button = TimerUi::Button{};
    m_ringtone_button = TimerUi::Button{};
    m_save_button = TimerUi::Button{};
    m_cancel_button = TimerUi::Button{};
    for (auto &chip : m_day_chips) {
        chip.button = TimerUi::Button{};
        chip.bit = 0;
    }

    m_picker_cancel = TimerUi::Button{};
    m_picker_status = nullptr;
}

/**
 * @brief 构建列表页
 *
 * @details 每一行：左侧 ON/OFF、HH:MM、右侧重复说明与铃声名。文本初始为
 *          空串并把可见性缓存置为"已隐藏"，随后 refresh_list() 按真实配置
 *          写一遍，避免重建后残留在上一页的内容。
 */
esp_err_t AlarmApp::build_list() {
    const int32_t center_x = BOARD_LCD_WIDTH / 2;

    m_title = TimerUi::make_label(m_canvas, center_x, AL_TITLE_Y, UI_FONT_TITLE,
                                  UI_ALIGN_CENTER, TimerUi::kColorText, "Alarm");
    if (m_title == nullptr) {
        return ESP_FAIL;
    }

    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        ListRow &row = m_rows[i];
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

        const int32_t body_y = row.y + (AL_ROW_H - TimerUi::font_px(UI_FONT_BODY)) / 2;
        const int32_t title_y = row.y + (AL_ROW_H - TimerUi::font_px(UI_FONT_TITLE)) / 2;

        row.on_label = TimerUi::make_label(m_canvas, AL_TOGGLE_CENTER, body_y,
                                           UI_FONT_BODY, UI_ALIGN_CENTER,
                                           TimerUi::kColorOk, "ON");
        row.off_label = TimerUi::make_label(m_canvas, AL_TOGGLE_CENTER, body_y,
                                            UI_FONT_BODY, UI_ALIGN_CENTER,
                                            TimerUi::kColorMuted, "OFF");
        row.time_label = TimerUi::make_label(m_canvas, AL_TIME_X, title_y,
                                             UI_FONT_TITLE, UI_ALIGN_LEFT,
                                             TimerUi::kColorText, "00:00");
        row.repeat_label = TimerUi::make_label(m_canvas, AL_INFO_X, row.y + AL_REPEAT_DY,
                                               UI_FONT_SMALL, UI_ALIGN_LEFT,
                                               TimerUi::kColorMuted, "");
        row.ring_label = TimerUi::make_label(m_canvas, AL_INFO_X, row.y + AL_RING_DY,
                                             UI_FONT_SMALL, UI_ALIGN_LEFT,
                                             TimerUi::kColorAccent, "");
        if (row.on_label == nullptr || row.off_label == nullptr ||
            row.time_label == nullptr || row.repeat_label == nullptr ||
            row.ring_label == nullptr) {
            return ESP_FAIL;
        }

        set_visible_checked(row.on_label, false);
        set_visible_checked(row.off_label, false);

        /* 缓存复位：让 refresh_list() 真正写一遍文本/可见性。 */
        m_on_visible[i] = false;
        m_off_visible[i] = false;
        m_row_time_text[i][0] = '\0';
        m_row_repeat_text[i][0] = '\0';
        m_row_ring_text[i][0] = '\0';
        m_cache_valid[i] = false;
    }

    m_hint = TimerUi::make_label(m_canvas, center_x, AL_HINT_Y, UI_FONT_SMALL,
                                 UI_ALIGN_CENTER, TimerUi::kColorMuted,
                                 "Tap to toggle · hold 2s to edit");
    if (m_hint == nullptr) {
        return ESP_FAIL;
    }

    refresh_list();
    return ESP_OK;
}

/**
 * @brief 构建编辑页
 *
 * @details 两个滚轮沿用 m_edit_hours / m_edit_minutes；Custom 模式才创建
 *          七个开关。按钮文字都带当前值，状态变化时整页重建。
 */
esp_err_t AlarmApp::build_edit() {
    const int32_t center_x = BOARD_LCD_WIDTH / 2;

    m_title = TimerUi::make_label(m_canvas, center_x, AL_EDIT_TITLE_Y, UI_FONT_TITLE,
                                  UI_ALIGN_CENTER, TimerUi::kColorText, "Edit Alarm");
    if (m_title == nullptr) {
        return ESP_FAIL;
    }

    (void)TimerUi::make_label(m_canvas, AL_HOUR_X + AL_WHEEL_W / 2, AL_WHEEL_LABEL_Y,
                              UI_FONT_SMALL, UI_ALIGN_CENTER, TimerUi::kColorMuted, "Hour");
    (void)TimerUi::make_label(m_canvas, AL_MIN_X + AL_WHEEL_W / 2, AL_WHEEL_LABEL_Y,
                              UI_FONT_SMALL, UI_ALIGN_CENTER, TimerUi::kColorMuted, "Minute");

    UiWheel::Config wheel{};
    wheel.w = AL_WHEEL_W;
    wheel.y = AL_WHEEL_Y;
    wheel.h = AL_WHEEL_H;
    wheel.row_h = AL_WHEEL_ROW_H;
    wheel.font = UI_FONT_BODY;
    wheel.color_active = TimerUi::kColorText;
    wheel.color_muted = TimerUi::kColorMuted;
    wheel.color_band = TimerUi::kColorPanel;
    wheel.wrap = true;

    wheel.x = AL_HOUR_X;
    wheel.item_count = 24;
    wheel.text = wheel_hour_text;
    wheel.ctx = nullptr;
    if (m_hour_wheel.create(m_canvas, wheel, m_edit_hours) != ESP_OK) {
        ESP_LOGE(TAG, "创建小时滚轮失败");
        return ESP_FAIL;
    }

    wheel.x = AL_MIN_X;
    wheel.item_count = 60;
    wheel.text = wheel_minute_text;
    if (m_minute_wheel.create(m_canvas, wheel, m_edit_minutes) != ESP_OK) {
        ESP_LOGE(TAG, "创建分钟滚轮失败");
        return ESP_FAIL;
    }
    m_wheels_created = true;

    char repeat[64];
    char repeat_label[80];
    repeat_display_text(m_edit_days, true, repeat, sizeof(repeat));
    snprintf(repeat_label, sizeof(repeat_label), "Repeat: %s", repeat);
    if (TimerUi::make_button(m_canvas, &m_repeat_button, 8, AL_REPEAT_Y, 352,
                             AL_REPEAT_H, TimerUi::kColorPanel, repeat_label,
                             UI_FONT_BODY) != ESP_OK) {
        return ESP_FAIL;
    }

    if (m_repeat_mode == RepeatMode::CUSTOM) {
        for (uint8_t day = 0; day < 7; day++) {
            const bool selected = (m_edit_days & (uint8_t)(1u << day)) != 0;
            m_day_chips[day].bit = (uint8_t)(1u << day);
            if (TimerUi::make_button(m_canvas, &m_day_chips[day].button,
                                     AL_DAY_X0 + (int32_t)day * AL_DAY_STEP, AL_DAY_Y,
                                     AL_DAY_W, AL_DAY_H,
                                     selected ? TimerUi::kColorAccent
                                              : TimerUi::kColorButton,
                                     kDayAbbr[day], UI_FONT_SMALL) != ESP_OK) {
                return ESP_FAIL;
            }
        }
    }

    char ringtone[64];
    char ringtone_label[96];
    TimerUi::ringtone_display_name(m_edit_ringtone, ringtone, sizeof(ringtone));
    snprintf(ringtone_label, sizeof(ringtone_label), "Ringtone: %s", ringtone);
    if (TimerUi::make_button(m_canvas, &m_ringtone_button, 8, AL_RING_ROW_Y, 352,
                             AL_RING_ROW_H, TimerUi::kColorButton, ringtone_label,
                             UI_FONT_SMALL) != ESP_OK) {
        return ESP_FAIL;
    }

    if (TimerUi::make_button(m_canvas, &m_save_button, 20, AL_ACTIONS_Y, 150,
                             AL_ACTION_H, TimerUi::kColorAccent, "Save",
                             UI_FONT_BODY) != ESP_OK ||
        TimerUi::make_button(m_canvas, &m_cancel_button, 198, AL_ACTIONS_Y, 150,
                             AL_ACTION_H, TimerUi::kColorButton, "Cancel",
                             UI_FONT_BODY) != ESP_OK) {
        return ESP_FAIL;
    }

    return ESP_OK;
}

/**
 * @brief 构建铃声选择页
 *
 * @details 第一项固定为 Default；扫描完成前只保留 Default，并显示
 *          "Scanning..." / "No SD card" / "Scan failed" 状态，禁止选歌。
 */
esp_err_t AlarmApp::build_picker() {
    const int32_t center_x = BOARD_LCD_WIDTH / 2;

    m_title = TimerUi::make_label(m_canvas, center_x, AL_PICKER_TITLE_Y, UI_FONT_TITLE,
                                  UI_ALIGN_CENTER, TimerUi::kColorText, "Ringtone");
    if (m_title == nullptr) {
        return ESP_FAIL;
    }

    music_scan_status_t scan;
    music_service_get_scan_status(&scan);
    const bool done = (scan.state == MUSIC_SCAN_DONE);
    const int count = done ? (1 + (int)scan.view_count) : 1;

    UiScrollList::Config list{};
    list.x = AL_PICKER_LIST_X;
    list.y = AL_PICKER_LIST_Y;
    list.w = AL_PICKER_LIST_W;
    list.h = AL_PICKER_LIST_H;
    list.row_h = AL_PICKER_ROW_H;
    list.visible_rows = AL_PICKER_VISIBLE;
    list.color_row = TimerUi::kColorPanel;
    list.color_row_selected = TimerUi::kColorButton;
    list.color_text = TimerUi::kColorText;
    list.color_text_muted = TimerUi::kColorMuted;
    list.color_scrollbar = TimerUi::kColorAccent;
    list.binder = bind_picker_row;
    list.ctx = nullptr;

    if (m_ringtone_list.create(m_canvas, list) != ESP_OK) {
        ESP_LOGE(TAG, "创建铃声列表失败");
        return ESP_FAIL;
    }
    m_list_created = true;
    m_ringtone_list.set_count(count);
    m_ringtone_list.set_selected(0);

    const char *status = nullptr;
    if (scan.state == MUSIC_SCAN_RUNNING) {
        status = "Scanning...";
    } else if (!scan.sd_ready) {
        status = "No SD card";
    } else if (scan.state == MUSIC_SCAN_FAILED) {
        status = "Scan failed";
    } else if (scan.view_count == 0) {
        status = "No songs on SD card";
    }
    if (status != nullptr) {
        m_picker_status = TimerUi::make_label(m_canvas, center_x, AL_PICKER_STATUS_Y,
                                              UI_FONT_SMALL, UI_ALIGN_CENTER,
                                              TimerUi::kColorMuted, status);
    }

    if (TimerUi::make_button(m_canvas, &m_picker_cancel, AL_PICKER_CANCEL_X,
                             AL_PICKER_CANCEL_Y, AL_PICKER_CANCEL_W,
                             AL_PICKER_CANCEL_H, TimerUi::kColorButton, "Cancel",
                             UI_FONT_BODY) != ESP_OK) {
        return ESP_FAIL;
    }

    m_picker_scan_state = (int)scan.state;
    m_picker_song_count = scan.view_count;
    m_list_dragging = false;
    return ESP_OK;
}

/* ========================================================================= */
/*                              列表页逻辑                                   */
/* ========================================================================= */

void AlarmApp::refresh_list() {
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

        const bool changed =
            !m_cache_valid[i] ||
            config.hours != m_cached[i].hours ||
            config.minutes != m_cached[i].minutes ||
            config.enabled != m_cached[i].enabled ||
            config.days_mask != m_cached[i].days_mask ||
            strcmp(config.ringtone, m_cached[i].ringtone) != 0;
        if (!changed) {
            continue;
        }

        m_cached[i] = config;
        m_cache_valid[i] = true;

        char time_text[8];
        TimerUi::format_alarm_time(config.hours, config.minutes, time_text, sizeof(time_text));
        TimerUi::update_text_if_changed(m_rows[i].time_label, time_text,
                                        m_row_time_text[i], sizeof(m_row_time_text[i]));

        TimerUi::set_visible_if_changed(m_rows[i].on_label, config.enabled,
                                        &m_on_visible[i]);
        TimerUi::set_visible_if_changed(m_rows[i].off_label, !config.enabled,
                                        &m_off_visible[i]);

        char repeat_text[64];
        repeat_display_text(config.days_mask, false, repeat_text, sizeof(repeat_text));
        fit_chars(repeat_text, AL_LIST_TEXT_CHARS);
        TimerUi::update_text_if_changed(m_rows[i].repeat_label, repeat_text,
                                        m_row_repeat_text[i],
                                        sizeof(m_row_repeat_text[i]));

        char ring_name[64];
        TimerUi::ringtone_display_name(config.ringtone, ring_name, sizeof(ring_name));
        fit_chars(ring_name, AL_LIST_TEXT_CHARS);
        TimerUi::update_text_if_changed(m_rows[i].ring_label, ring_name,
                                        m_row_ring_text[i], sizeof(m_row_ring_text[i]));
    }
}

void AlarmApp::toggle_alarm(uint8_t index) {
    timer_alarm_t config{};
    esp_err_t err = timer_service_alarm_get(index, &config);
    if (err == ESP_OK) {
        err = timer_service_alarm_set_enabled(index, !config.enabled);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "切换闹钟 %u 失败: %s", (unsigned)index, esp_err_to_name(err));
    }

    /* 即使持久化失败，内存里的状态也已经变了；强制下一帧重新读一遍。 */
    if (index < TIMER_SERVICE_ALARM_COUNT) {
        m_cache_valid[index] = false;
    }
    refresh_list();
}

void AlarmApp::enter_edit(uint8_t index) {
    timer_alarm_t config{};
    esp_err_t err = timer_service_alarm_get(index, &config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "打开闹钟 %u 编辑失败: %s", (unsigned)index, esp_err_to_name(err));
        return;
    }

    m_edit_index = index;
    m_edit_hours = config.hours;
    m_edit_minutes = config.minutes;
    m_edit_enabled = config.enabled;
    m_edit_days = config.days_mask;
    memcpy(m_edit_ringtone, config.ringtone, MUSIC_PATH_MAX);
    m_edit_ringtone[MUSIC_PATH_MAX - 1] = '\0';

    m_repeat_mode = repeat_mode_from_mask(m_edit_days);
    if (m_repeat_mode == RepeatMode::CUSTOM) {
        m_custom_days = m_edit_days;
    } else if (m_repeat_mode == RepeatMode::WEEKEND) {
        m_custom_days = 0x60;
    } else {
        m_custom_days = 0x1F;
    }
    if (m_custom_days == 0) {
        m_custom_days = 0x1F;
    }

    m_page = Page::EDIT;
    m_need_rebuild = true;
    m_down_row = -1;
    m_touch_valid = false;
}

/* ========================================================================= */
/*                              编辑页逻辑                                   */
/* ========================================================================= */

void AlarmApp::sync_edit_values_from_wheels() {
    if (m_wheels_created) {
        m_edit_hours = (uint8_t)m_hour_wheel.value();
        m_edit_minutes = (uint8_t)m_minute_wheel.value();
    }
}

AlarmApp::RepeatMode AlarmApp::repeat_mode_from_mask(uint8_t mask) const {
    if (mask == 0) {
        return RepeatMode::EVERY;
    }
    if (mask == 0x1F) {
        return RepeatMode::WEEKDAYS;
    }
    if (mask == 0x60) {
        return RepeatMode::WEEKEND;
    }
    return RepeatMode::CUSTOM;
}

/**
 * @brief 把 days_mask 转成界面文本
 *
 * @details edit_form 为 true 时只给四种快捷模式的名字（编辑页的循环按钮）；
 *          为 false 时，自定义规则展开成具体的七天缩写（列表页）。
 */
void AlarmApp::repeat_display_text(uint8_t mask, bool edit_form,
                                   char *out, size_t cap) const {
    if (out == nullptr || cap == 0) {
        return;
    }

    if (mask == 0) {
        TimerUi::copy_fit(out, cap, "Every day");
        return;
    }
    if (mask == 0x1F) {
        TimerUi::copy_fit(out, cap, "Weekdays");
        return;
    }
    if (mask == 0x60) {
        TimerUi::copy_fit(out, cap, "Weekend");
        return;
    }
    if (edit_form) {
        TimerUi::copy_fit(out, cap, "Custom");
        return;
    }

    size_t used = 0;
    out[0] = '\0';
    for (uint8_t day = 0; day < 7; day++) {
        if ((mask & (uint8_t)(1u << day)) == 0) {
            continue;
        }
        const char *name = kDayAbbr[day];
        size_t name_len = strlen(name);
        if (used != 0) {
            if (used + 1 >= cap) {
                break;
            }
            out[used++] = ' ';
        }
        if (used + name_len >= cap) {
            break;
        }
        memcpy(out + used, name, name_len);
        used += name_len;
        out[used] = '\0';
    }
    if (used == 0) {
        TimerUi::copy_fit(out, cap, "Custom");
    }
}

void AlarmApp::cycle_repeat() {
    switch (m_repeat_mode) {
        case RepeatMode::EVERY:
            m_repeat_mode = RepeatMode::WEEKDAYS;
            m_edit_days = 0x1F;
            break;
        case RepeatMode::WEEKDAYS:
            m_repeat_mode = RepeatMode::WEEKEND;
            m_edit_days = 0x60;
            break;
        case RepeatMode::WEEKEND:
            m_repeat_mode = RepeatMode::CUSTOM;
            m_edit_days = (m_custom_days != 0) ? m_custom_days : 0x1F;
            break;
        case RepeatMode::CUSTOM:
        default:
            m_repeat_mode = RepeatMode::EVERY;
            m_edit_days = 0;
            break;
    }
    m_need_rebuild = true;
}

void AlarmApp::toggle_day(uint8_t bit) {
    if (m_repeat_mode != RepeatMode::CUSTOM) {
        return;
    }
    uint8_t next = (uint8_t)(m_edit_days ^ bit);
    if (next == 0) {
        /* days_mask==0 的语义是"每天"；Custom 下不允许把最后一天关掉，
           否则"自定义 = 一天都不选"与"每天"无法区分。 */
        return;
    }
    m_edit_days = next;
    m_custom_days = next;
    m_need_rebuild = true;
}

void AlarmApp::open_picker() {
    sync_edit_values_from_wheels();
    m_page = Page::PICKER;
    m_need_rebuild = true;
    m_list_dragging = false;
    m_down_row = -1;
}

void AlarmApp::save_edit() {
    if (m_edit_index >= TIMER_SERVICE_ALARM_COUNT) {
        m_page = Page::LIST;
        m_need_rebuild = true;
        return;
    }

    sync_edit_values_from_wheels();
    esp_err_t err = timer_service_alarm_set_extended(
        m_edit_index, m_edit_hours, m_edit_minutes, m_edit_enabled,
        m_edit_days, m_edit_ringtone);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "保存闹钟 %u 失败: %s", (unsigned)m_edit_index,
                 esp_err_to_name(err));
    }

    m_cache_valid[m_edit_index] = false;   /* 返回列表后强制重新读一遍 */
    m_page = Page::LIST;
    m_need_rebuild = true;
    m_touch_valid = false;
    m_down_row = -1;
}

/* ========================================================================= */
/*                            铃声选择页逻辑                                 */
/* ========================================================================= */

void AlarmApp::bind_picker_row(void *ctx, int index, char *primary, size_t primary_cap,
                               char *secondary, size_t secondary_cap) {
    (void)ctx;
    if (primary == nullptr || primary_cap == 0) {
        return;
    }
    primary[0] = '\0';
    if (secondary != nullptr && secondary_cap > 0) {
        secondary[0] = '\0';
    }

    if (index == 0) {
        TimerUi::copy_fit(primary, primary_cap, "Default");
        if (secondary != nullptr && secondary_cap > 0) {
            TimerUi::copy_fit(secondary, secondary_cap, "Built-in tone");
        }
        return;
    }

    music_track_t track;
    if (music_service_get_track((uint16_t)(index - 1), &track) == ESP_OK) {
        TimerUi::copy_fit(primary, primary_cap, track.title);
        if (secondary != nullptr && secondary_cap > 0) {
            TimerUi::copy_fit(secondary, secondary_cap, track.artist);
        }
    }
}

void AlarmApp::select_ringtone(int index) {
    if (index == 0) {
        m_edit_ringtone[0] = '\0';
        m_page = Page::EDIT;
        m_need_rebuild = true;
        return;
    }

    music_scan_status_t scan;
    music_service_get_scan_status(&scan);
    if (scan.state != MUSIC_SCAN_DONE) {
        /* 扫描没完成时列表里只有 Default，禁止选歌；界面保持不动。 */
        return;
    }

    music_track_t track;
    if (music_service_get_track((uint16_t)(index - 1), &track) != ESP_OK) {
        return;
    }
    if (track.format != MUSIC_FORMAT_MP3) {
        ESP_LOGW(TAG, "M4A 不能作为铃声（不支持 AAC 解码）: %s", track.path);
        return;
    }

    size_t length = strlen(track.path);
    if (length >= MUSIC_PATH_MAX) {
        ESP_LOGW(TAG, "铃声路径过长，忽略: %s", track.path);
        return;
    }
    memcpy(m_edit_ringtone, track.path, length + 1u);
    m_page = Page::EDIT;
    m_need_rebuild = true;
}

/* ========================================================================= */
/*                              事件处理                                     */
/* ========================================================================= */

bool AlarmApp::onEvent(const event_message_t *event_msg) {
    if (event_msg == nullptr) {
        return false;
    }

    ui_touch_payload_t touch{};

    switch (event_msg->event_id) {
        case EVENT_UI_TOUCH_DOWN:
            if (TimerUi::read_touch_payload(event_msg, &touch)) {
                m_touch_x = touch.x;
                m_touch_y = touch.y;
                m_touch_valid = true;
                handle_touch_down(touch);
            }
            return true;

        case EVENT_UI_TOUCH_MOVE:
            if (TimerUi::read_touch_payload(event_msg, &touch)) {
                m_touch_x = touch.x;
                m_touch_y = touch.y;
                handle_touch_move(touch);
            }
            return true;

        case EVENT_UI_TOUCH_UP:
            if (!TimerUi::read_touch_payload(event_msg, &touch) || !m_touch_valid) {
                m_touch_valid = false;
                m_down_row = -1;
                return true;
            }
            m_touch_valid = false;
            handle_touch_up(touch);
            return true;

        case EVENT_UI_TOUCH_LONG_PRESS:
            if (TimerUi::read_touch_payload(event_msg, &touch)) {
                handle_long_press(touch);
            }
            return true;

        default:
            /* BOOT 键不消费：交给 AppManager 的默认导航。 */
            return false;
    }
}

void AlarmApp::handle_touch_down(const ui_touch_payload_t &touch) {
    m_down_row = -1;

    switch (m_page) {
        case Page::LIST:
            for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
                if (m_rows[i].contains(touch.x, touch.y)) {
                    m_down_row = (int8_t)i;
                    break;
                }
            }
            break;

        case Page::EDIT:
            if (m_wheels_created) {
                m_hour_wheel.on_touch_down(touch.x, touch.y);
                m_minute_wheel.on_touch_down(touch.x, touch.y);
            }
            break;

        case Page::PICKER:
            m_list_dragging = m_list_created &&
                              m_ringtone_list.contains(touch.x, touch.y);
            if (m_list_dragging) {
                m_ringtone_list.on_touch_down(touch.x, touch.y);
            }
            break;
    }
}

void AlarmApp::handle_touch_move(const ui_touch_payload_t &touch) {
    switch (m_page) {
        case Page::EDIT:
            if (m_wheels_created) {
                m_hour_wheel.on_touch_move(touch.x, touch.y);
                m_minute_wheel.on_touch_move(touch.x, touch.y);
            }
            break;

        case Page::PICKER:
            if (m_list_dragging && m_list_created) {
                m_ringtone_list.on_touch_move(touch.x, touch.y);
            }
            break;

        case Page::LIST:
        default:
            break;
    }
}

void AlarmApp::handle_touch_up(const ui_touch_payload_t &touch) {
    switch (m_page) {
        case Page::LIST: {
            /* 长按会抑制 TOUCH_UP，所以能走到这里的都是短按：轻点 = 启停。 */
            const int8_t row = m_down_row;
            m_down_row = -1;
            if (row >= 0 && row < (int8_t)TIMER_SERVICE_ALARM_COUNT &&
                m_rows[row].contains(touch.x, touch.y)) {
                toggle_alarm((uint8_t)row);
            }
            return;
        }

        case Page::EDIT:
            if (m_wheels_created) {
                m_hour_wheel.on_touch_up();
                m_minute_wheel.on_touch_up();
            }

            if (m_repeat_button.contains(touch.x, touch.y)) {
                cycle_repeat();
                return;
            }
            if (m_repeat_mode == RepeatMode::CUSTOM) {
                for (auto &chip : m_day_chips) {
                    if (chip.button.contains(touch.x, touch.y)) {
                        toggle_day(chip.bit);
                        return;
                    }
                }
            }
            if (m_ringtone_button.contains(touch.x, touch.y)) {
                open_picker();
                return;
            }
            if (m_save_button.contains(touch.x, touch.y)) {
                save_edit();
                return;
            }
            if (m_cancel_button.contains(touch.x, touch.y)) {
                m_page = Page::LIST;
                m_need_rebuild = true;
                return;
            }
            return;

        case Page::PICKER:
            if (m_list_dragging) {
                m_list_dragging = false;
                if (m_list_created) {
                    m_ringtone_list.on_touch_up();
                    int index = m_ringtone_list.take_tap_index();
                    if (index >= 0) {
                        select_ringtone(index);
                    }
                }
                return;
            }
            if (m_picker_cancel.contains(touch.x, touch.y)) {
                m_page = Page::EDIT;
                m_need_rebuild = true;
            }
            return;
    }
}

void AlarmApp::handle_long_press(const ui_touch_payload_t &touch) {
    (void)touch;
    /* 长按事件之后不会再有 TOUCH_UP，必须在这里把触摸状态清干净。 */
    const int8_t row = m_down_row;
    m_down_row = -1;
    m_touch_valid = false;

    if (m_page != Page::LIST) {
        return;
    }
    if (row >= 0 && row < (int8_t)TIMER_SERVICE_ALARM_COUNT) {
        enter_edit((uint8_t)row);
    }
}

/* ========================================================================= */
/*                                销毁                                       */
/* ========================================================================= */

void AlarmApp::destroy() {
    if (m_canvas != nullptr) {
        esp_err_t err = ui_service_destroy_app_canvas(m_canvas);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "销毁画布失败: %s", esp_err_to_name(err));
        }
        m_canvas = nullptr;
    }

    m_hour_wheel.destroy();
    m_minute_wheel.destroy();
    m_ringtone_list.destroy();
    m_wheels_created = false;
    m_list_created = false;
    reset_view_handles();

    m_page = Page::LIST;
    m_need_rebuild = false;
    m_touch_valid = false;
    m_down_row = -1;
}

}  // namespace Apps
