/**
 * @file music_app.cpp
 * @brief 音乐播放器 App 实现
 *
 * @details
 * 绘制全部走 `services/ui_draw.h` 的四种原语；本文件不出现 `lv_*`。
 * `update()` 与 `draw()` 由 AppManager 每帧依次调用：update() 只比较状态，
 * draw() 才真正改 LVGL 对象（重建或就地更新文本）。
 */

#include "MusicApp.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"

namespace {

/* ========================================================================= */
/*                              布局常量                                     */
/* ========================================================================= */

constexpr int32_t SCREEN_W = 368;

/* 列表页 */
constexpr int32_t HEADER_H = 56;
constexpr int32_t TITLE_X = 12;
constexpr int32_t TITLE_Y = 10;
constexpr int32_t PAGE_CENTER_X = 156;
constexpr int32_t PAGE_TEXT_Y = 14;
constexpr int32_t FILTER_X = 228;
constexpr int32_t FILTER_Y = 10;
constexpr int32_t FILTER_W = 132;
constexpr int32_t FILTER_H = 36;

/* 分组菜单仍然分页，每页 6 条 */
constexpr int32_t ROW_COUNT = 6;

/* 曲目滚动列表 */
constexpr int32_t LIST_X = 8;
constexpr int32_t LIST_Y = 58;
constexpr int32_t LIST_W = 352;
constexpr int32_t LIST_ROW_H = 60;
constexpr int32_t LIST_VISIBLE_ROWS = 5;
/* 高度必须取行高的整数倍：UiScrollList 不做矩形裁剪，若 h 比
   visible_rows * row_h 多出半行，滚到底部时半行会画到顶栏/按钮上。
   名字避开 LIST_H：FreeRTOS 的 list.h 用这个宏做头文件保护。 */
constexpr int32_t LIST_VIEW_H = LIST_ROW_H * LIST_VISIBLE_ROWS;

constexpr int32_t NOTICE_Y = 380;

constexpr int32_t NOW_X = 260;
constexpr int32_t NOW_Y = 380;
constexpr int32_t NOW_W = 100;
constexpr int32_t NOW_H = 56;

/* 筛选类型菜单 */
constexpr int32_t MENU_PANEL_X = 8;
constexpr int32_t MENU_PANEL_Y = 58;
constexpr int32_t MENU_PANEL_W = 352;
constexpr int32_t MENU_PANEL_H = 292;
constexpr int32_t MENU_TITLE_Y = 66;
constexpr int32_t MENU_ROW_X = 24;
constexpr int32_t MENU_ROW_W = 320;
constexpr int32_t MENU_ROW_H = 40;
constexpr int32_t MENU_ROW_Y0 = 96;
constexpr int32_t MENU_ROW_STEP = 48;
constexpr int32_t MENU_CLOSE_X = 104;
constexpr int32_t MENU_CLOSE_Y = 292;
constexpr int32_t MENU_CLOSE_W = 160;
constexpr int32_t MENU_CLOSE_H = 44;

/* 分组菜单 */
constexpr int32_t GROUP_TITLE_Y = 60;
constexpr int32_t GROUP_ROW_X = 24;
constexpr int32_t GROUP_ROW_W = 320;
constexpr int32_t GROUP_ROW_H = 36;
constexpr int32_t GROUP_ROW_Y0 = 84;
constexpr int32_t GROUP_ROW_STEP = 42;
constexpr int32_t GROUP_NAV_Y = 334;
constexpr int32_t GROUP_NAV_H = 44;
constexpr int32_t GROUP_UP_X = 8;
constexpr int32_t GROUP_DOWN_X = 104;
constexpr int32_t GROUP_BTN_W = 88;
constexpr int32_t GROUP_CLOSE_X = 200;
constexpr int32_t GROUP_CLOSE_W = 160;

/* 播放页 */
constexpr int32_t P_HEADER_Y = 8;
constexpr int32_t P_TITLE_Y = 48;
constexpr int32_t P_ARTIST_Y = 86;
constexpr int32_t P_ALBUM_Y = 118;
constexpr int32_t P_TIME_Y = 146;
constexpr int32_t P_BAR_X = 24;
constexpr int32_t P_BAR_Y = 168;
constexpr int32_t P_BAR_W = 320;
constexpr int32_t P_BAR_H = 8;
constexpr int32_t P_BTN_Y = 196;
constexpr int32_t P_BTN_H = 64;
constexpr int32_t P_BTN_W = 88;
constexpr int32_t P_PREV_X = 16;
constexpr int32_t P_PLAY_X = 140;
constexpr int32_t P_NEXT_X = 264;
constexpr int32_t P_MODE_Y = 282;
constexpr int32_t P_MODE_H = 48;
constexpr int32_t P_MODE_X = 16;
constexpr int32_t P_MODE_W = 160;
constexpr int32_t P_LIST_X = 192;
constexpr int32_t P_LIST_W = 160;
constexpr int32_t P_ERROR_Y = 348;
constexpr int32_t P_HINT_Y = 372;

/* 颜色 */
constexpr uint32_t COLOR_BG = 0x000000;
constexpr uint32_t COLOR_HEADER = 0x0E1116;
constexpr uint32_t COLOR_ROW = 0x171A20;
constexpr uint32_t COLOR_ROW_ACTIVE = 0x123650;
constexpr uint32_t COLOR_BUTTON = 0x26303A;
constexpr uint32_t COLOR_ACCENT = 0x3FA9F5;
constexpr uint32_t COLOR_TEXT = 0xFFFFFF;
constexpr uint32_t COLOR_MUTED = 0x9AA4AE;
constexpr uint32_t COLOR_RED = 0xFF5A5A;
constexpr uint32_t COLOR_PANEL = 0x12151A;

/* ========================================================================= */
/*                              小工具                                       */
/* ========================================================================= */

int32_t font_height(ui_font_t font)
{
    switch (font) {
        case UI_FONT_SMALL: return 17;
        case UI_FONT_BODY:  return 28;
        case UI_FONT_TITLE: return 32;
        case UI_FONT_HUGE:  return 56;
        default:            return 28;
    }
}

void copy_fit(char *dst, size_t cap, const char *src, size_t max_chars)
{
    if (dst == nullptr || cap == 0) {
        return;
    }
    if (src == nullptr) {
        src = "";
    }
    size_t n = 0;
    while (src[n] != '\0' && n < max_chars) {
        n++;
    }
    if (src[n] != '\0' && n >= 3) {
        n -= 3;
        dst[n++] = '.';
        dst[n++] = '.';
        dst[n++] = '.';
    }
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void copy_str(char *dst, size_t cap, const char *src)
{
    copy_fit(dst, cap, src, cap > 0 ? cap - 1 : 0);
}

bool hit_rect(int16_t x, int16_t y, int32_t rx, int32_t ry, int32_t rw, int32_t rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

ui_item_handle_t add_text(ui_canvas_handle_t canvas, int32_t x, int32_t y,
                          ui_font_t font, ui_align_t align, uint32_t color,
                          const char *text)
{
    ui_text_t t = {x, y, font, align, color};
    return ui_draw_text(canvas, &t, text);
}

ui_item_handle_t add_center_text(ui_canvas_handle_t canvas, int32_t y,
                                 ui_font_t font, uint32_t color, const char *text)
{
    return add_text(canvas, SCREEN_W / 2, y, font, UI_ALIGN_CENTER, color, text);
}

ui_item_handle_t add_rect(ui_canvas_handle_t canvas, int32_t x, int32_t y,
                          int32_t w, int32_t h, int32_t radius, uint32_t color)
{
    ui_rect_t r = {x, y, w, h, radius, color, 255};
    return ui_draw_rect(canvas, &r);
}

void add_button(ui_canvas_handle_t canvas, int32_t x, int32_t y, int32_t w,
                int32_t h, uint32_t color, ui_font_t font, uint32_t text_color,
                const char *label)
{
    add_rect(canvas, x, y, w, h, 10, color);
    int32_t ty = y + (h - font_height(font)) / 2;
    add_text(canvas, x + w / 2, ty, font, UI_ALIGN_CENTER, text_color, label);
}

void format_time(uint32_t ms, char *out, size_t cap)
{
    uint32_t total_s = ms / 1000u;
    uint32_t minutes = total_s / 60u;
    uint32_t seconds = total_s % 60u;
    (void)snprintf(out, cap, "%02lu:%02lu", (unsigned long)minutes,
                   (unsigned long)seconds);
}

void format_time_pair(uint32_t pos_ms, uint32_t dur_ms, char *out, size_t cap)
{
    char pos[16];
    char dur[16];
    format_time(pos_ms, pos, sizeof(pos));
    if (dur_ms == 0) {
        (void)snprintf(out, cap, "%s / --:--", pos);
    } else {
        format_time(dur_ms, dur, sizeof(dur));
        (void)snprintf(out, cap, "%s / %s", pos, dur);
    }
}

uint32_t now_ms()
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

int32_t progress_width(uint32_t pos_ms, uint32_t dur_ms)
{
    if (dur_ms == 0) {
        return 1;
    }
    uint64_t w = (uint64_t)P_BAR_W * pos_ms / dur_ms;
    if (w > (uint64_t)P_BAR_W) {
        w = P_BAR_W;
    }
    if (w < 1) {
        w = 1;
    }
    return (int32_t)w;
}

const char *mode_text(music_play_mode_t mode)
{
    switch (mode) {
        case MUSIC_MODE_SHUFFLE:    return "Shuffle";
        case MUSIC_MODE_REPEAT_ONE: return "Repeat 1";
        case MUSIC_MODE_SEQUENTIAL:
        default:                    return "Seq";
    }
}

const char *filter_type_text(music_filter_type_t type)
{
    switch (type) {
        case MUSIC_FILTER_ARTIST: return "Artist";
        case MUSIC_FILTER_ALBUM:  return "Album";
        case MUSIC_FILTER_FOLDER: return "Folder";
        case MUSIC_FILTER_ALL:
        default:                  return "All";
    }
}

}  // namespace

namespace Apps {

/* ========================================================================= */
/*                              生命周期                                     */
/* ========================================================================= */

esp_err_t MusicApp::init()
{
    m_canvas = ui_service_create_app_canvas("music");
    if (m_canvas == nullptr) {
        ESP_LOGE("MUSIC_APP", "画布创建失败");
        return ESP_FAIL;
    }

    m_view = View::LIST;
    m_overlay = Overlay::NONE;
    m_group_page = 0;
    m_notice[0] = '\0';
    m_notice_until_ms = 0;
    m_down = false;
    m_have_status = false;
    m_have_scan = false;
    m_need_rebuild = true;
    m_list_active = false;
    m_list_gesture = false;
    m_pending_scroll_to_current = false;
    m_list.destroy();
    reset_inplace_cache();
    return ESP_OK;
}

void MusicApp::destroy()
{
    if (m_canvas != nullptr) {
        esp_err_t err = ui_service_destroy_app_canvas(m_canvas);
        if (err != ESP_OK) {
            ESP_LOGW("MUSIC_APP", "销毁画布失败: %s", esp_err_to_name(err));
        }
        m_canvas = nullptr;
    }
    /* 对象随画布一起销毁，这里只把句柄作废。 */
    m_list.destroy();
    m_list_active = false;
    m_list_gesture = false;
    m_h_filter_label = nullptr;
    m_h_page_label = nullptr;
    m_h_scan_label = nullptr;
    m_h_notice = nullptr;
    m_h_now_bg = nullptr;
    m_h_now_label = nullptr;
    m_h_time = nullptr;
    m_h_progress = nullptr;
    m_h_play_label = nullptr;
    m_h_mode_label = nullptr;
}

void MusicApp::update()
{
    if (m_canvas == nullptr) {
        return;
    }

    uint32_t now = now_ms();
    if (m_notice[0] != '\0' && (int32_t)(now - m_notice_until_ms) >= 0) {
        /* 提示条就地隐藏，避免为了它整页重建把滚动位置清零。 */
        m_notice[0] = '\0';
        if (m_h_notice != nullptr) {
            (void)ui_draw_set_visible(m_h_notice, false);
        }
    }

    /* ---- 扫描状态 ---- */
    music_scan_status_t scan;
    music_service_get_scan_status(&scan);

    bool scan_state_changed = !m_have_scan || scan.state != m_last_scan.state;
    bool scan_view_changed = !m_have_scan || scan.view_count != m_last_scan.view_count;

    m_last_scan = scan;
    m_have_scan = true;

    if (scan_state_changed || (scan_view_changed && scan.state == MUSIC_SCAN_DONE)) {
        /* 扫描阶段 / 筛选视图变化会改变列表内容，按新数量重建一次。 */
        m_need_rebuild = true;
    }

    /* ---- 播放状态 ---- */
    music_status_t status;
    if (music_service_get_status(&status) != ESP_OK) {
        if (m_service_available) {
            m_service_available = false;
            m_need_rebuild = true;
        }
        return;
    }
    if (!m_service_available) {
        m_service_available = true;
        m_need_rebuild = true;
    }

    bool track_changed = !m_have_status ||
                         strcmp(status.track.path, m_last_status.track.path) != 0;
    bool state_changed = !m_have_status || status.state != m_last_status.state;
    bool mode_changed = !m_have_status || status.mode != m_last_status.mode;
    bool error_changed = !m_have_status ||
                         strcmp(status.error_msg, m_last_status.error_msg) != 0;

    if (track_changed) {
        reset_player_cache();
    }
    /* 列表页的曲目文本、高亮与 Now 按钮都能就地更新，状态变化不必整页重建；
       播放页的静态内容依赖这些值，仍需重建。 */
    if (m_view == View::PLAYER &&
        (track_changed || state_changed || mode_changed || error_changed)) {
        m_need_rebuild = true;
    }

    m_last_status = status;
    m_have_status = true;

    /* 列表的拖动、吸附与滚动条由控件自己完成；这里每帧只同步数量/高亮。 */
    if (m_view == View::LIST && m_list_active && !m_need_rebuild) {
        sync_list_state();
        (void)m_list.update();
    }
}

void MusicApp::draw()
{
    if (m_canvas == nullptr) {
        return;
    }
    if (m_need_rebuild) {
        m_need_rebuild = false;
        rebuild();
    }
    apply_inplace_updates();
}

/* ========================================================================= */
/*                              重建界面                                     */
/* ========================================================================= */

void MusicApp::reset_inplace_cache()
{
    m_disp_pos_sec = 0xFFFFFFFFu;
    m_disp_dur_sec = 0xFFFFFFFFu;
    m_disp_progress_w = -1;
    m_disp_state = MUSIC_STATE_STOPPED;
    m_disp_mode = MUSIC_MODE_SEQUENTIAL;
    m_disp_scan_count = 0xFFFFFFFFu;
    m_disp_list_count = 0xFFFFFFFFu;
    m_disp_has_now = false;
    m_h_filter_label = nullptr;
    m_h_page_label = nullptr;
    m_h_scan_label = nullptr;
    m_h_notice = nullptr;
    m_h_now_bg = nullptr;
    m_h_now_label = nullptr;
    m_h_time = nullptr;
    m_h_progress = nullptr;
    m_h_play_label = nullptr;
    m_h_mode_label = nullptr;
}

void MusicApp::reset_player_cache()
{
    m_disp_pos_sec = 0xFFFFFFFFu;
    m_disp_dur_sec = 0xFFFFFFFFu;
    m_disp_progress_w = -1;
    m_disp_state = MUSIC_STATE_STOPPED;
    m_disp_mode = MUSIC_MODE_SEQUENTIAL;
}

void MusicApp::rebuild()
{
    if (m_canvas == nullptr) {
        return;
    }
    esp_err_t err = ui_draw_reset(m_canvas);
    if (err != ESP_OK) {
        ESP_LOGW("MUSIC_APP", "清空画布失败: %s", esp_err_to_name(err));
    }
    /* 画布对象已全部销毁，列表句柄随之失效。 */
    m_list.destroy();
    m_list_active = false;
    m_list_gesture = false;
    reset_inplace_cache();

    if (m_view == View::LIST) {
        build_list();
    } else {
        build_player();
    }
}

void MusicApp::build_list()
{
    /* ---- 顶栏 ---- */
    add_rect(m_canvas, 0, 0, SCREEN_W, HEADER_H, 0, COLOR_HEADER);
    add_text(m_canvas, TITLE_X, TITLE_Y, UI_FONT_TITLE, UI_ALIGN_LEFT,
             COLOR_TEXT, "Music");

    char filter_value[MUSIC_FIELD_MAX];
    music_filter_type_t filter_type =
        music_service_get_filter(filter_value, sizeof(filter_value));
    char chip[48];
    if (filter_type == MUSIC_FILTER_ALL) {
        copy_str(chip, sizeof(chip), "All");
    } else {
        char fitted[24];
        copy_fit(fitted, sizeof(fitted), filter_value, 10);
        (void)snprintf(chip, sizeof(chip), "%s: %s", filter_type_text(filter_type),
                       fitted);
    }
    add_rect(m_canvas, FILTER_X, FILTER_Y, FILTER_W, FILTER_H, FILTER_H / 2,
             COLOR_BUTTON);
    m_h_filter_label = add_text(m_canvas, FILTER_X + FILTER_W / 2,
                                FILTER_Y + (FILTER_H - font_height(UI_FONT_SMALL)) / 2,
                                UI_FONT_SMALL, UI_ALIGN_CENTER, COLOR_TEXT, chip);

    /* 曲目数（不再显示分页，列表靠拖动滚动） */
    char page_text[40];
    if (m_have_scan && m_last_scan.state == MUSIC_SCAN_RUNNING) {
        copy_str(page_text, sizeof(page_text), "Scanning");
    } else {
        uint32_t count = m_have_scan ? m_last_scan.view_count : 0;
        (void)snprintf(page_text, sizeof(page_text), "%u track%s",
                       (unsigned)count, count == 1 ? "" : "s");
    }
    m_h_page_label = add_text(m_canvas, PAGE_CENTER_X, PAGE_TEXT_Y, UI_FONT_BODY,
                              UI_ALIGN_CENTER, COLOR_MUTED, page_text);

    /* ---- 浮层优先 ---- */
    if (m_overlay == Overlay::TYPE_MENU) {
        build_type_menu();
        return;
    }
    if (m_overlay == Overlay::GROUP_MENU) {
        build_group_menu();
        return;
    }

    if (!m_service_available) {
        add_center_text(m_canvas, 168, UI_FONT_TITLE, COLOR_TEXT,
                        "Music unavailable");
        add_center_text(m_canvas, 218, UI_FONT_BODY, COLOR_MUTED,
                        "Player service failed to initialize");
        return;
    }

    /* ---- 扫描中 / 无卡 / 空库 ---- */
    if (m_have_scan && m_last_scan.state == MUSIC_SCAN_RUNNING) {
        add_center_text(m_canvas, 168, UI_FONT_TITLE, COLOR_TEXT, "Scanning...");
        char found[40];
        (void)snprintf(found, sizeof(found), "%u tracks found",
                       (unsigned)m_last_scan.track_count);
        m_h_scan_label = add_center_text(m_canvas, 218, UI_FONT_BODY,
                                         COLOR_MUTED, found);
        m_disp_scan_count = m_last_scan.track_count;
        add_center_text(m_canvas, 300, UI_FONT_SMALL, COLOR_MUTED,
                        "This may take a moment");
        return;
    }

    bool sd_ready = m_have_scan && m_last_scan.sd_ready;
    bool scan_failed = !m_have_scan || m_last_scan.state == MUSIC_SCAN_FAILED;
    if (!sd_ready || scan_failed) {
        add_center_text(m_canvas, 168, UI_FONT_TITLE, COLOR_TEXT,
                        sd_ready ? "Scan failed" : "No SD card");
        m_h_scan_label = add_center_text(m_canvas, 218, UI_FONT_BODY,
                                         COLOR_ACCENT, "Tap to retry");
        if (m_have_scan && m_last_scan.last_error[0] != '\0') {
            char err_text[64];
            copy_fit(err_text, sizeof(err_text), m_last_scan.last_error, 40);
            add_center_text(m_canvas, 264, UI_FONT_SMALL, COLOR_MUTED, err_text);
        }
        return;
    }

    uint16_t view_count = m_last_scan.view_count;
    if (view_count == 0) {
        add_center_text(m_canvas, 168, UI_FONT_TITLE, COLOR_TEXT,
                        filter_type == MUSIC_FILTER_ALL ? "No tracks found"
                                                        : "No tracks in this filter");
        return;
    }

    /* ---- 曲目滚动列表 ---- */
    UiScrollList::Config list_cfg{};
    list_cfg.x = LIST_X;
    list_cfg.y = LIST_Y;
    list_cfg.w = LIST_W;
    list_cfg.h = LIST_VIEW_H;
    list_cfg.row_h = LIST_ROW_H;
    list_cfg.visible_rows = LIST_VISIBLE_ROWS;
    list_cfg.color_row = COLOR_ROW;
    list_cfg.color_row_selected = COLOR_ROW_ACTIVE;
    list_cfg.color_text = COLOR_TEXT;
    list_cfg.color_text_muted = COLOR_MUTED;
    list_cfg.color_scrollbar = COLOR_ACCENT;
    list_cfg.binder = &MusicApp::list_binder;
    list_cfg.ctx = this;

    esp_err_t list_err = m_list.create(m_canvas, list_cfg);
    if (list_err == ESP_OK) {
        m_list_active = true;
        m_list.set_count(view_count);
        m_disp_list_count = view_count;
        int selected = current_view_index();
        m_list.set_selected(selected);
        if (m_pending_scroll_to_current) {
            if (selected >= 0) {
                m_list.scroll_to_index(selected);
            }
            m_pending_scroll_to_current = false;
        }
        /* 立刻排一次版，避免重建后的这一帧只看到空行。 */
        (void)m_list.update();
    } else {
        ESP_LOGW("MUSIC_APP", "曲目滚动列表创建失败: %s", esp_err_to_name(list_err));
        m_list_active = false;
    }

    /* ---- 提示条（AAC 不支持等） ---- */
    char notice[64];
    notice[0] = '\0';
    if (m_notice[0] != '\0') {
        copy_fit(notice, sizeof(notice), m_notice, 28);
    }
    m_h_notice = add_text(m_canvas, LIST_X + 4, NOTICE_Y, UI_FONT_SMALL,
                          UI_ALIGN_LEFT, COLOR_RED, notice);
    if (m_h_notice != nullptr) {
        (void)ui_draw_set_visible(m_h_notice, m_notice[0] != '\0');
    }

    /* ---- 右下角：回到播放页 ---- */
    bool has_now = has_now_track();
    m_h_now_bg = add_rect(m_canvas, NOW_X, NOW_Y, NOW_W, NOW_H, 10, COLOR_ACCENT);
    m_h_now_label = add_text(m_canvas, NOW_X + NOW_W / 2,
                             NOW_Y + (NOW_H - font_height(UI_FONT_BODY)) / 2,
                             UI_FONT_BODY, UI_ALIGN_CENTER, COLOR_BG, "Now");
    if (m_h_now_bg != nullptr) {
        (void)ui_draw_set_visible(m_h_now_bg, has_now);
    }
    if (m_h_now_label != nullptr) {
        (void)ui_draw_set_visible(m_h_now_label, has_now);
    }
    m_disp_has_now = has_now;
}

void MusicApp::build_type_menu()
{
    add_rect(m_canvas, MENU_PANEL_X, MENU_PANEL_Y, MENU_PANEL_W, MENU_PANEL_H,
             12, COLOR_PANEL);
    add_text(m_canvas, MENU_PANEL_X + MENU_PANEL_W / 2, MENU_TITLE_Y,
             UI_FONT_TITLE, UI_ALIGN_CENTER, COLOR_TEXT, "Filter by");

    static const char *const labels[4] = {"All", "Artist", "Album", "Folder"};
    for (int i = 0; i < 4; i++) {
        int32_t y = MENU_ROW_Y0 + i * MENU_ROW_STEP;
        add_button(m_canvas, MENU_ROW_X, y, MENU_ROW_W, MENU_ROW_H,
                   COLOR_BUTTON, UI_FONT_BODY, COLOR_TEXT, labels[i]);
    }
    add_button(m_canvas, MENU_CLOSE_X, MENU_CLOSE_Y, MENU_CLOSE_W, MENU_CLOSE_H,
               COLOR_BUTTON, UI_FONT_BODY, COLOR_MUTED, "Close");
}

void MusicApp::build_group_menu()
{
    char title[48];
    (void)snprintf(title, sizeof(title), "%s: choose",
                   filter_type_text(m_menu_type));
    add_text(m_canvas, SCREEN_W / 2, GROUP_TITLE_Y, UI_FONT_TITLE,
             UI_ALIGN_CENTER, COLOR_TEXT, title);

    uint16_t count = music_service_get_group_count(m_menu_type);
    uint16_t pages = group_page_count();
    if (m_group_page >= pages) {
        m_group_page = pages > 0 ? pages - 1 : 0;
    }

    if (count == 0) {
        add_center_text(m_canvas, 160, UI_FONT_BODY, COLOR_MUTED,
                        "No groups available");
    } else {
        uint16_t start = (uint16_t)(m_group_page * ROW_COUNT);
        for (int32_t i = 0; i < ROW_COUNT; i++) {
            uint16_t index = (uint16_t)(start + i);
            if (index >= count) {
                break;
            }
            char name[MUSIC_FIELD_MAX];
            if (music_service_get_group_name(m_menu_type, index, name,
                                             sizeof(name)) != ESP_OK) {
                continue;
            }
            int32_t y = GROUP_ROW_Y0 + i * GROUP_ROW_STEP;
            add_rect(m_canvas, GROUP_ROW_X, y, GROUP_ROW_W, GROUP_ROW_H, 8,
                     COLOR_ROW);
            char fitted[64];
            copy_fit(fitted, sizeof(fitted), name, 40);
            add_text(m_canvas, GROUP_ROW_X + 12,
                     y + (GROUP_ROW_H - font_height(UI_FONT_SMALL)) / 2,
                     UI_FONT_SMALL, UI_ALIGN_LEFT, COLOR_TEXT, fitted);
        }
    }

    char page_text[24];
    (void)snprintf(page_text, sizeof(page_text), "%u / %u",
                   (unsigned)(m_group_page + 1), (unsigned)pages);
    int32_t page_y = GROUP_NAV_Y + (GROUP_NAV_H - font_height(UI_FONT_SMALL)) / 2;
    add_text(m_canvas, SCREEN_W / 2, page_y, UI_FONT_SMALL, UI_ALIGN_CENTER,
             COLOR_MUTED, page_text);

    add_button(m_canvas, GROUP_UP_X, GROUP_NAV_Y, GROUP_BTN_W, GROUP_NAV_H,
               COLOR_BUTTON, UI_FONT_SMALL, COLOR_TEXT, "Up");
    add_button(m_canvas, GROUP_DOWN_X, GROUP_NAV_Y, GROUP_BTN_W, GROUP_NAV_H,
               COLOR_BUTTON, UI_FONT_SMALL, COLOR_TEXT, "Down");
    add_button(m_canvas, GROUP_CLOSE_X, GROUP_NAV_Y, GROUP_CLOSE_W, GROUP_NAV_H,
               COLOR_BUTTON, UI_FONT_SMALL, COLOR_MUTED, "Close");
}

void MusicApp::build_player()
{
    add_rect(m_canvas, 0, 0, SCREEN_W, 40, 0, COLOR_HEADER);
    add_center_text(m_canvas, P_HEADER_Y, UI_FONT_SMALL, COLOR_MUTED,
                    "Now Playing");

    bool has_track = m_have_status && m_last_status.track.path[0] != '\0';
    const music_track_t empty{};
    const music_track_t &track = has_track ? m_last_status.track : empty;

    if (has_track) {
        char title[64];
        char artist[64];
        char album[64];
        copy_fit(title, sizeof(title), track.title, 20);
        copy_fit(artist, sizeof(artist), track.artist, 28);
        copy_fit(album, sizeof(album), track.album, 44);
        add_center_text(m_canvas, P_TITLE_Y, UI_FONT_TITLE, COLOR_TEXT, title);
        add_center_text(m_canvas, P_ARTIST_Y, UI_FONT_BODY, COLOR_MUTED, artist);
        add_center_text(m_canvas, P_ALBUM_Y, UI_FONT_SMALL, COLOR_MUTED, album);
    } else {
        add_center_text(m_canvas, P_TITLE_Y, UI_FONT_TITLE, COLOR_TEXT, "No track");
        add_center_text(m_canvas, P_ARTIST_Y, UI_FONT_BODY, COLOR_MUTED,
                        "Select a song from the list");
        add_center_text(m_canvas, P_ALBUM_Y, UI_FONT_SMALL, COLOR_MUTED, "");
    }

    uint32_t pos_ms = has_track ? m_last_status.position_ms : 0;
    uint32_t dur_ms = has_track ? m_last_status.duration_ms : 0;
    char time_text[40];
    format_time_pair(pos_ms, dur_ms, time_text, sizeof(time_text));
    m_h_time = add_center_text(m_canvas, P_TIME_Y, UI_FONT_SMALL, COLOR_TEXT,
                               time_text);
    m_disp_pos_sec = pos_ms / 1000u;
    m_disp_dur_sec = dur_ms / 1000u;

    add_rect(m_canvas, P_BAR_X, P_BAR_Y, P_BAR_W, P_BAR_H, P_BAR_H / 2,
             COLOR_BUTTON);
    int32_t fill_w = progress_width(pos_ms, dur_ms);
    m_h_progress = add_rect(m_canvas, P_BAR_X, P_BAR_Y, fill_w, P_BAR_H,
                            P_BAR_H / 2, COLOR_ACCENT);
    m_disp_progress_w = fill_w;

    add_button(m_canvas, P_PREV_X, P_BTN_Y, P_BTN_W, P_BTN_H, COLOR_BUTTON,
               UI_FONT_BODY, COLOR_TEXT, "Prev");
    add_button(m_canvas, P_NEXT_X, P_BTN_Y, P_BTN_W, P_BTN_H, COLOR_BUTTON,
               UI_FONT_BODY, COLOR_TEXT, "Next");

    add_rect(m_canvas, P_PLAY_X, P_BTN_Y, P_BTN_W, P_BTN_H, 10, COLOR_ACCENT);
    const char *play_text =
        (m_have_status && m_last_status.state == MUSIC_STATE_PLAYING) ? "Pause"
                                                                      : "Play";
    m_h_play_label = add_text(m_canvas, P_PLAY_X + P_BTN_W / 2,
                              P_BTN_Y + (P_BTN_H - font_height(UI_FONT_BODY)) / 2,
                              UI_FONT_BODY, UI_ALIGN_CENTER, COLOR_BG, play_text);

    music_play_mode_t mode =
        m_have_status ? m_last_status.mode : MUSIC_MODE_SEQUENTIAL;
    char mode_label[40];
    (void)snprintf(mode_label, sizeof(mode_label), "Mode: %s", mode_text(mode));
    add_rect(m_canvas, P_MODE_X, P_MODE_Y, P_MODE_W, P_MODE_H, 10, COLOR_BUTTON);
    m_h_mode_label = add_text(m_canvas, P_MODE_X + P_MODE_W / 2,
                              P_MODE_Y + (P_MODE_H - font_height(UI_FONT_SMALL)) / 2,
                              UI_FONT_SMALL, UI_ALIGN_CENTER, COLOR_TEXT,
                              mode_label);
    m_disp_mode = mode;
    m_disp_state = m_have_status ? m_last_status.state : MUSIC_STATE_STOPPED;

    add_button(m_canvas, P_LIST_X, P_MODE_Y, P_LIST_W, P_MODE_H, COLOR_BUTTON,
               UI_FONT_BODY, COLOR_TEXT, "List");

    if (m_have_status && m_last_status.error_msg[0] != '\0') {
        char err_text[64];
        copy_fit(err_text, sizeof(err_text), m_last_status.error_msg, 44);
        add_center_text(m_canvas, P_ERROR_Y, UI_FONT_SMALL, COLOR_RED, err_text);
    } else if (track.format == MUSIC_FORMAT_M4A) {
        add_center_text(m_canvas, P_ERROR_Y, UI_FONT_SMALL, COLOR_RED,
                        "AAC playback not supported");
    }

    add_center_text(m_canvas, P_HINT_Y, UI_FONT_SMALL, COLOR_MUTED,
                    "BOOT: play/pause · hold 1s: back");
}

/* ========================================================================= */
/*                          就地更新（每帧）                                 */
/* ========================================================================= */

void MusicApp::apply_inplace_updates()
{
    if (m_view == View::LIST) {
        if (m_h_scan_label != nullptr && m_have_scan &&
            m_last_scan.state == MUSIC_SCAN_RUNNING &&
            m_last_scan.track_count != m_disp_scan_count) {
            char found[40];
            (void)snprintf(found, sizeof(found), "%u tracks found",
                           (unsigned)m_last_scan.track_count);
            if (ui_draw_text_update(m_h_scan_label, found) == ESP_OK) {
                m_disp_scan_count = m_last_scan.track_count;
            }
        }
        return;
    }

    if (!m_have_status) {
        return;
    }

    uint32_t pos_sec = m_last_status.position_ms / 1000u;
    uint32_t dur_sec = m_last_status.duration_ms / 1000u;
    if (pos_sec != m_disp_pos_sec || dur_sec != m_disp_dur_sec) {
        char time_text[40];
        format_time_pair(m_last_status.position_ms, m_last_status.duration_ms,
                         time_text, sizeof(time_text));
        if (m_h_time != nullptr && ui_draw_text_update(m_h_time, time_text) == ESP_OK) {
            m_disp_pos_sec = pos_sec;
            m_disp_dur_sec = dur_sec;
        }
    }

    int32_t fill_w = progress_width(m_last_status.position_ms,
                                    m_last_status.duration_ms);
    if (fill_w != m_disp_progress_w && m_h_progress != nullptr) {
        ui_rect_t r = {P_BAR_X, P_BAR_Y, fill_w, P_BAR_H, P_BAR_H / 2,
                       COLOR_ACCENT, 255};
        if (ui_draw_rect_update(m_h_progress, &r) == ESP_OK) {
            m_disp_progress_w = fill_w;
        }
    }

    if (m_last_status.state != m_disp_state && m_h_play_label != nullptr) {
        const char *play_text =
            (m_last_status.state == MUSIC_STATE_PLAYING) ? "Pause" : "Play";
        if (ui_draw_text_update(m_h_play_label, play_text) == ESP_OK) {
            m_disp_state = m_last_status.state;
        }
    }

    if (m_last_status.mode != m_disp_mode && m_h_mode_label != nullptr) {
        char mode_label[40];
        (void)snprintf(mode_label, sizeof(mode_label), "Mode: %s",
                       mode_text(m_last_status.mode));
        if (ui_draw_text_update(m_h_mode_label, mode_label) == ESP_OK) {
            m_disp_mode = m_last_status.mode;
        }
    }
}

/* ========================================================================= */
/*                              事件处理                                     */
/* ========================================================================= */

bool MusicApp::onEvent(const event_message_t *event_msg)
{
    if (event_msg == nullptr) {
        return false;
    }

    switch (event_msg->event_id) {
        case EVENT_UI_TOUCH_DOWN:
            if (event_msg->data != nullptr &&
                event_msg->data_len >= sizeof(ui_touch_payload_t)) {
                const ui_touch_payload_t *p =
                    static_cast<const ui_touch_payload_t *>(event_msg->data);
                m_down_x = p->x;
                m_down_y = p->y;
                m_last_x = p->x;
                m_last_y = p->y;
                m_down = true;
                /* 列表矩形内的手势交给滚动控件；浮层打开时不转发。 */
                m_list_gesture = false;
                if (m_view == View::LIST && m_overlay == Overlay::NONE &&
                    m_list_active && m_list.contains(p->x, p->y)) {
                    m_list.on_touch_down(p->x, p->y);
                    m_list_gesture = true;
                }
            }
            return false;

        case EVENT_UI_TOUCH_MOVE:
            if (event_msg->data != nullptr &&
                event_msg->data_len >= sizeof(ui_touch_payload_t)) {
                const ui_touch_payload_t *p =
                    static_cast<const ui_touch_payload_t *>(event_msg->data);
                m_last_x = p->x;
                m_last_y = p->y;
                if (m_list_gesture) {
                    m_list.on_touch_move(p->x, p->y);
                }
            }
            return false;

        case EVENT_UI_TOUCH_UP:
            if (event_msg->data != nullptr &&
                event_msg->data_len >= sizeof(ui_touch_payload_t)) {
                const ui_touch_payload_t *p =
                    static_cast<const ui_touch_payload_t *>(event_msg->data);
                int16_t x = p->x;
                int16_t y = p->y;
                if (m_list_gesture) {
                    /* 列表接管了这次手势：抬起后命中轻点就播放该曲目。 */
                    m_list_gesture = false;
                    m_down = false;
                    m_list.on_touch_up();
                    int index = m_list.take_tap_index();
                    if (index >= 0) {
                        play_track((uint16_t)index);
                    }
                    return false;
                }
                bool tap = m_down &&
                           std::abs((int)x - (int)m_down_x) +
                                   std::abs((int)y - (int)m_down_y) <= 24;
                m_down = false;
                if (tap) {
                    handle_tap(x, y);
                }
            }
            return false;

        case EVENT_KEY_BOOT_UP:
            /* 音乐 App 在前台时 BOOT 短按是播放/暂停，必须消费，
               否则 AppManager 会把它当成"打开菜单/回主页"。
               长按（800 ms）不经过这里：AppManager 先用它回主界面。 */
            toggle_play_pause();
            return true;

        default:
            return false;
    }
}

void MusicApp::handle_tap(int16_t x, int16_t y)
{
    bool filter_hit = hit_rect(x, y, FILTER_X, FILTER_Y, FILTER_W, FILTER_H);
    if (m_overlay != Overlay::NONE && filter_hit) {
        m_overlay = Overlay::NONE;
        m_need_rebuild = true;
        return;
    }

    if (m_overlay == Overlay::TYPE_MENU) {
        handle_type_menu_tap(x, y);
        return;
    }
    if (m_overlay == Overlay::GROUP_MENU) {
        handle_group_menu_tap(x, y);
        return;
    }

    if (filter_hit) {
        m_overlay = Overlay::TYPE_MENU;
        m_need_rebuild = true;
        return;
    }

    if (m_view == View::LIST) {
        handle_list_tap(x, y);
    } else {
        handle_player_tap(x, y);
    }
}

void MusicApp::handle_list_tap(int16_t x, int16_t y)
{
    bool scanning = m_have_scan && m_last_scan.state == MUSIC_SCAN_RUNNING;
    bool sd_ready = m_have_scan && m_last_scan.sd_ready;
    bool failed = !m_have_scan || m_last_scan.state == MUSIC_SCAN_FAILED;

    if (scanning) {
        return;
    }
    if (!sd_ready || failed) {
        if (y > HEADER_H) {
            esp_err_t err = music_service_start_scan();
            if (err != ESP_OK) {
                set_notice("Cannot start scan", 3000);
            }
        }
        return;
    }

    /* 曲目行由 UiScrollList 在触摸路径里消费；这里只剩右下角 Now。 */
    if (hit_rect(x, y, NOW_X, NOW_Y, NOW_W, NOW_H) &&
        m_last_scan.view_count > 0 && has_now_track()) {
        open_player_from_list();
    }
}

void MusicApp::handle_player_tap(int16_t x, int16_t y)
{
    if (hit_rect(x, y, P_PREV_X, P_BTN_Y, P_BTN_W, P_BTN_H)) {
        esp_err_t err = music_service_prev();
        if (err == ESP_OK) {
            reset_player_cache();
            m_need_rebuild = true;
        } else if (err == ESP_ERR_NOT_SUPPORTED) {
            set_notice("AAC playback not supported", 4000);
        }
        return;
    }
    if (hit_rect(x, y, P_PLAY_X, P_BTN_Y, P_BTN_W, P_BTN_H)) {
        toggle_play_pause();
        return;
    }
    if (hit_rect(x, y, P_NEXT_X, P_BTN_Y, P_BTN_W, P_BTN_H)) {
        esp_err_t err = music_service_next();
        if (err == ESP_OK) {
            reset_player_cache();
            m_need_rebuild = true;
        } else if (err == ESP_ERR_NOT_SUPPORTED) {
            set_notice("AAC playback not supported", 4000);
        }
        return;
    }
    if (hit_rect(x, y, P_MODE_X, P_MODE_Y, P_MODE_W, P_MODE_H)) {
        cycle_mode();
        return;
    }
    if (hit_rect(x, y, P_LIST_X, P_MODE_Y, P_LIST_W, P_MODE_H)) {
        m_view = View::LIST;
        m_overlay = Overlay::NONE;
        /* 切回列表时把正在播放的曲目滚到可见。 */
        m_pending_scroll_to_current = true;
        m_need_rebuild = true;
    }
}

void MusicApp::handle_type_menu_tap(int16_t x, int16_t y)
{
    if (hit_rect(x, y, MENU_CLOSE_X, MENU_CLOSE_Y, MENU_CLOSE_W, MENU_CLOSE_H)) {
        m_overlay = Overlay::NONE;
        m_need_rebuild = true;
        return;
    }

    for (int i = 0; i < 4; i++) {
        int32_t ry = MENU_ROW_Y0 + i * MENU_ROW_STEP;
        if (!hit_rect(x, y, MENU_ROW_X, ry, MENU_ROW_W, MENU_ROW_H)) {
            continue;
        }
        if (i == 0) {
            esp_err_t err = music_service_set_filter(MUSIC_FILTER_ALL, nullptr);
            if (err != ESP_OK) {
                set_notice("Filter failed", 3000);
            }
            m_overlay = Overlay::NONE;
            m_need_rebuild = true;
        } else {
            m_menu_type = (i == 1) ? MUSIC_FILTER_ARTIST
                                   : ((i == 2) ? MUSIC_FILTER_ALBUM
                                               : MUSIC_FILTER_FOLDER);
            m_group_page = 0;
            m_overlay = Overlay::GROUP_MENU;
            m_need_rebuild = true;
        }
        return;
    }
}

void MusicApp::handle_group_menu_tap(int16_t x, int16_t y)
{
    if (hit_rect(x, y, GROUP_CLOSE_X, GROUP_NAV_Y, GROUP_CLOSE_W, GROUP_NAV_H)) {
        m_overlay = Overlay::NONE;
        m_need_rebuild = true;
        return;
    }

    uint16_t pages = group_page_count();
    if (hit_rect(x, y, GROUP_UP_X, GROUP_NAV_Y, GROUP_BTN_W, GROUP_NAV_H)) {
        if (m_group_page > 0) {
            m_group_page--;
            m_need_rebuild = true;
        }
        return;
    }
    if (hit_rect(x, y, GROUP_DOWN_X, GROUP_NAV_Y, GROUP_BTN_W, GROUP_NAV_H)) {
        if ((uint32_t)m_group_page + 1u < (uint32_t)pages) {
            m_group_page++;
            m_need_rebuild = true;
        }
        return;
    }

    uint16_t count = music_service_get_group_count(m_menu_type);
    if (!hit_rect(x, y, GROUP_ROW_X, GROUP_ROW_Y0, GROUP_ROW_W,
                  ROW_COUNT * GROUP_ROW_STEP)) {
        return;
    }
    uint16_t row = (uint16_t)((y - GROUP_ROW_Y0) / GROUP_ROW_STEP);
    uint16_t index = (uint16_t)(m_group_page * ROW_COUNT + row);
    if (index >= count) {
        return;
    }

    char name[MUSIC_FIELD_MAX];
    if (music_service_get_group_name(m_menu_type, index, name, sizeof(name)) !=
        ESP_OK) {
        return;
    }
    esp_err_t err = music_service_set_filter(m_menu_type, name);
    if (err != ESP_OK) {
        set_notice("Filter failed", 3000);
        return;
    }
    m_overlay = Overlay::NONE;
    m_need_rebuild = true;
}

/* ========================================================================= */
/*                              辅助操作                                     */
/* ========================================================================= */

void MusicApp::toggle_play_pause()
{
    if (!m_have_status) {
        if (music_service_get_status(&m_last_status) == ESP_OK) {
            m_have_status = true;
        }
    }
    if (!m_have_status) {
        return;
    }

    switch (m_last_status.state) {
        case MUSIC_STATE_PLAYING:
            (void)music_service_pause();
            break;
        case MUSIC_STATE_PAUSED:
            (void)music_service_resume();
            break;
        default: {
            if (m_last_status.view_count == 0) {
                return;
            }
            uint16_t index = m_last_status.view_index;
            if (index >= m_last_status.view_count) {
                index = 0;
            }
            esp_err_t err = music_service_play(index);
            if (err == ESP_ERR_NOT_SUPPORTED) {
                set_notice("AAC playback not supported", 4000);
            } else if (err != ESP_OK) {
                set_notice("Playback failed", 3000);
            } else {
                reset_player_cache();
                m_need_rebuild = true;
            }
            break;
        }
    }
}

void MusicApp::cycle_mode()
{
    music_play_mode_t mode = music_service_get_mode();
    int next = (static_cast<int>(mode) + 1) % 3;
    if (music_service_set_mode(static_cast<music_play_mode_t>(next)) == ESP_OK) {
        m_need_rebuild = true;
    }
}

void MusicApp::open_player_from_list()
{
    m_view = View::PLAYER;
    reset_player_cache();
    m_need_rebuild = true;
}

void MusicApp::play_track(uint16_t index)
{
    esp_err_t err = music_service_play(index);
    if (err == ESP_OK) {
        m_view = View::PLAYER;
        reset_player_cache();
        m_need_rebuild = true;
    } else if (err == ESP_ERR_NOT_SUPPORTED) {
        set_notice("AAC playback not supported", 4000);
    } else {
        set_notice("Playback failed", 3000);
    }
}

void MusicApp::sync_list_state()
{
    if (!m_list_active) {
        return;
    }

    uint16_t count = m_have_scan ? m_last_scan.view_count : 0;
    if (count != m_disp_list_count) {
        m_list.set_count(count);
        m_disp_list_count = count;
    }

    m_list.set_selected(current_view_index());

    bool has_now = has_now_track();
    if (has_now != m_disp_has_now) {
        if (m_h_now_bg != nullptr) {
            (void)ui_draw_set_visible(m_h_now_bg, has_now);
        }
        if (m_h_now_label != nullptr) {
            (void)ui_draw_set_visible(m_h_now_label, has_now);
        }
        m_disp_has_now = has_now;
    }
}

int MusicApp::current_view_index() const
{
    if (!m_have_status || m_last_status.state == MUSIC_STATE_STOPPED) {
        return -1;
    }
    uint16_t count = m_have_scan ? m_last_scan.view_count : 0;
    if (m_last_status.view_index >= count) {
        return -1;
    }
    return (int)m_last_status.view_index;
}

bool MusicApp::has_now_track() const
{
    return m_have_status && m_last_status.track.path[0] != '\0' &&
           m_last_status.state != MUSIC_STATE_STOPPED;
}

void MusicApp::list_binder(void *ctx, int index, char *primary, size_t primary_cap,
                           char *secondary, size_t secondary_cap)
{
    if (primary != nullptr && primary_cap > 0) {
        primary[0] = '\0';
    }
    if (secondary != nullptr && secondary_cap > 0) {
        secondary[0] = '\0';
    }
    if (ctx == nullptr || index < 0 || primary == nullptr || secondary == nullptr) {
        return;
    }

    music_track_t track;
    if (music_service_get_track((uint16_t)index, &track) != ESP_OK) {
        /* 取不到就留空行；本回调每帧都会执行，不能打日志。 */
        return;
    }
    copy_fit(primary, primary_cap, track.title, 24);
    copy_fit(secondary, secondary_cap, track.artist, 42);
}

void MusicApp::set_notice(const char *text, uint32_t duration_ms)
{
    copy_str(m_notice, sizeof(m_notice), text);
    m_notice_until_ms = now_ms() + duration_ms;

    /* 提示条已存在时就地改写；不在这里置 m_need_rebuild，避免滚动位置被重置。
       句柄为空（浮层/播放页）时由下一次 build_list() 画出。 */
    if (m_h_notice != nullptr) {
        char notice[64];
        copy_fit(notice, sizeof(notice), m_notice, 28);
        if (ui_draw_text_update(m_h_notice, notice) == ESP_OK) {
            (void)ui_draw_set_visible(m_h_notice, true);
        }
    }
}

uint16_t MusicApp::group_page_count() const
{
    uint16_t count = music_service_get_group_count(m_menu_type);
    if (count == 0) {
        return 1;
    }
    return (uint16_t)((count + ROW_COUNT - 1) / ROW_COUNT);
}

}  // namespace Apps
