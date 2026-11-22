/**
 * @file UiWidgets.cpp
 * @brief 滚轮与滚动列表的实现（只使用 ui_draw 原语，不触碰 lv_*）
 */

#include "UiWidgets.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "UI_WIDGETS";

namespace Apps {

/* ========================================================================= */
/*                                 滚轮                                      */
/* ========================================================================= */

/** 吸附动画每帧逼近目标的比例；约 4 帧收敛 */
static constexpr float kWheelSnapFactor = 0.35f;
/** 小于这个距离就直接到位，避免永远差一点点地抖 */
static constexpr float kWheelSnapEpsilon = 0.02f;
/** 松手后按最后速度继续滑行的时长（秒）。0.12 s 约等于再滑两三格。 */
static constexpr float kWheelInertiaSeconds = 0.12f;
/** 速度估计上限（项/秒），防止一次快速甩动飞出去十几格 */
static constexpr float kWheelMaxVelocity = 40.0f;
/** 最后一次采样距松手超过这个时间就认为手指已经停住，不再有惯性 */
static constexpr int64_t kWheelIdleCutoffUs = 80 * 1000;

int UiWheel::normalize(int index) const {
    const int count = m_cfg.item_count;
    if (count <= 0) {
        return 0;
    }
    if (m_cfg.wrap) {
        int v = index % count;
        return (v < 0) ? (v + count) : v;
    }
    if (index < 0) {
        return 0;
    }
    if (index >= count) {
        return count - 1;
    }
    return index;
}

esp_err_t UiWheel::create(ui_canvas_handle_t canvas, const Config &cfg, int initial_index) {
    if (canvas == nullptr || cfg.item_count <= 0 || cfg.item_count > 1000 ||
        cfg.row_h <= 0 || cfg.h < cfg.row_h || cfg.text == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    m_canvas = canvas;
    m_cfg = cfg;
    m_dragging = false;
    m_velocity = 0.0f;
    m_last_move_us = 0;
    m_dirty = true;

    const int32_t band_y = cfg.y + (cfg.h - cfg.row_h) / 2;

    ui_rect_t band{};
    band.x = cfg.x;
    band.y = band_y;
    band.w = cfg.w;
    band.h = cfg.row_h;
    band.radius = cfg.row_h / 2;
    band.color = cfg.color_band;
    band.opacity = 255;
    m_band = ui_draw_rect(canvas, &band);
    if (m_band == nullptr) {
        ESP_LOGE(TAG, "滚轮选中行底色创建失败");
        return ESP_FAIL;
    }

    const int32_t center_x = cfg.x + cfg.w / 2;
    for (int s = 0; s < kVisibleRows; s++) {
        ui_text_t style{};
        style.x = center_x;
        style.y = cfg.y;
        style.font = cfg.font;
        style.align = UI_ALIGN_CENTER;
        style.color = (s == kVisibleRows / 2) ? cfg.color_active : cfg.color_muted;

        m_labels[s] = ui_draw_text(canvas, &style, "");
        m_label_index[s] = -1;
        if (m_labels[s] == nullptr) {
            ESP_LOGE(TAG, "滚轮文本创建失败（行 %d）", s);
            destroy();
            return ESP_FAIL;
        }
    }

    set_value(initial_index, false);
    return ESP_OK;
}

void UiWheel::destroy() {
    m_canvas = nullptr;
    m_band = nullptr;
    for (int s = 0; s < kVisibleRows; s++) {
        m_labels[s] = nullptr;
        m_label_index[s] = -1;
    }
    m_dragging = false;
    m_dirty = true;
}

int UiWheel::value() const {
    return normalize((int)lroundf(m_pos));
}

void UiWheel::set_value(int index, bool animate) {
    const int v = normalize(index);
    if (!animate) {
        m_pos = (float)v;
        m_target = m_pos;
    } else {
        m_target = (float)v;
    }
    m_dirty = true;
}

bool UiWheel::contains(int32_t x, int32_t y) const {
    return x >= m_cfg.x && x < (m_cfg.x + m_cfg.w) &&
           y >= m_cfg.y && y < (m_cfg.y + m_cfg.h);
}

void UiWheel::on_touch_down(int32_t x, int32_t y) {
    if (!contains(x, y)) {
        return;
    }
    m_dragging = true;
    m_drag_start_y = y;
    m_drag_start_pos = m_pos;
    m_target = m_pos;
    m_velocity = 0.0f;
    m_last_move_us = esp_timer_get_time();
}

void UiWheel::on_touch_move(int32_t x, int32_t y) {
    (void)x;
    if (!m_dragging || m_cfg.row_h <= 0) {
        return;
    }
    float pos = m_drag_start_pos + (float)(m_drag_start_y - y) / (float)m_cfg.row_h;
    if (!m_cfg.wrap) {
        /* 不循环的滚轮拖到两端就停住，露出的空白行由 layout() 隐藏。 */
        if (pos < 0.0f) {
            pos = 0.0f;
        }
        const float max_pos = (float)(m_cfg.item_count - 1);
        if (pos > max_pos) {
            pos = max_pos;
        }
    }

    /* 估计拖动速度，供松手后的惯性使用。 */
    const int64_t now_us = esp_timer_get_time();
    const int64_t dt_us = now_us - m_last_move_us;
    if (dt_us > 0) {
        float inst = (pos - m_pos) / ((float)dt_us / 1000000.0f);
        if (inst > kWheelMaxVelocity) {
            inst = kWheelMaxVelocity;
        } else if (inst < -kWheelMaxVelocity) {
            inst = -kWheelMaxVelocity;
        }
        /* 轻度平滑，避免单个抖动样本主导。 */
        m_velocity = m_velocity * 0.5f + inst * 0.5f;
    }
    m_last_move_us = now_us;

    if (pos != m_pos) {
        m_pos = pos;
        /* 动画目标必须跟着走，否则 update() 会把 m_pos 拉回按下时的位置——
           这正是"滚轮抽搐、一次只滚一格"的根因。 */
        m_target = pos;
        m_dirty = true;
    }
}

void UiWheel::on_touch_up() {
    if (!m_dragging) {
        return;
    }
    m_dragging = false;

    /* 手指停住后再松手，不应继续滑行。 */
    float velocity = 0.0f;
    if ((esp_timer_get_time() - m_last_move_us) <= kWheelIdleCutoffUs) {
        velocity = m_velocity;
    }
    m_velocity = 0.0f;

    float projected = m_pos + velocity * kWheelInertiaSeconds;
    if (!m_cfg.wrap) {
        if (projected < 0.0f) {
            projected = 0.0f;
        }
        const float max_pos = (float)(m_cfg.item_count - 1);
        if (projected > max_pos) {
            projected = max_pos;
        }
    }

    m_target = (float)normalize((int)lroundf(projected));
    m_dirty = true;
}

bool UiWheel::update() {
    bool changed = false;

    /* 拖动期间由 on_touch_move() 直接决定位置；这里只负责松手后的
       惯性/吸附动画。两条路径同时改 m_pos 会互相打架。 */
    if (!m_dragging && m_target != m_pos) {
        const float diff = m_target - m_pos;
        const float step = diff * kWheelSnapFactor;
        if (fabsf(diff) < kWheelSnapEpsilon) {
            m_pos = m_target;
        } else {
            m_pos += step;
        }
        m_dirty = true;
    }

    if (m_dirty) {
        layout();
        m_dirty = false;
        changed = true;
    }
    return changed;
}

void UiWheel::layout() {
    if (m_band == nullptr) {
        return;
    }

    const int32_t center_slot = kVisibleRows / 2;
    const int base = (int)floorf(m_pos);
    const float frac = m_pos - (float)base;
    const int32_t center_y = m_cfg.y + (m_cfg.h - m_cfg.row_h) / 2;
    const int32_t text_x = m_cfg.x + m_cfg.w / 2;

    for (int s = 0; s < kVisibleRows; s++) {
        if (m_labels[s] == nullptr) {
            continue;
        }

        const int item = base + (s - center_slot);
        const bool in_range = m_cfg.wrap || (item >= 0 && item < m_cfg.item_count);

        if (!in_range) {
            esp_err_t err = ui_draw_set_visible(m_labels[s], false);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "隐藏滚轮行失败: %s", esp_err_to_name(err));
            }
            m_label_index[s] = -1;
            continue;
        }

        const int shown = normalize(item);
        if (shown != m_label_index[s]) {
            char buf[32];
            const char *text = m_cfg.text(m_cfg.ctx, shown, buf, sizeof(buf));
            esp_err_t err = ui_draw_text_update(m_labels[s], text ? text : "");
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "更新滚轮文本失败: %s", esp_err_to_name(err));
            }
            esp_err_t vis_err = ui_draw_set_visible(m_labels[s], true);
            if (vis_err != ESP_OK) {
                ESP_LOGW(TAG, "显示滚轮行失败: %s", esp_err_to_name(vis_err));
            }
            m_label_index[s] = shown;
        }

        const int32_t y = center_y + (int32_t)(((float)(s - center_slot) - frac) *
                                               (float)m_cfg.row_h);
        esp_err_t move_err = ui_draw_move(m_labels[s], text_x, y);
        if (move_err != ESP_OK) {
            ESP_LOGW(TAG, "移动滚轮行失败: %s", esp_err_to_name(move_err));
        }
    }
}

/* ========================================================================= */
/*                               滚动列表                                     */
/* ========================================================================= */

/** 轻点判定：按下到抬起的总位移不超过这个像素数 */
static constexpr int32_t kTapTolerancePx = 12;
/** 滚动条最小长度（像素），避免条目多到看不见 */
static constexpr int32_t kThumbMinPx = 24;

esp_err_t UiScrollList::create(ui_canvas_handle_t canvas, const Config &cfg) {
    if (canvas == nullptr || cfg.visible_rows <= 0 || cfg.visible_rows > kMaxRows ||
        cfg.row_h <= 0 || cfg.h < cfg.row_h || cfg.binder == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    m_canvas = canvas;
    m_cfg = cfg;
    m_count = 0;
    m_selected = -1;
    m_offset = 0.0f;
    m_dragging = false;
    m_moved = false;
    m_tap_index = -1;
    m_dirty = true;

    const int32_t text_x = cfg.x + 12;
    for (int r = 0; r < cfg.visible_rows; r++) {
        Row &row = m_rows[r];
        row.index = -1;
        row.primary_text[0] = '\0';
        row.secondary_text[0] = '\0';

        ui_rect_t bg{};
        bg.x = cfg.x;
        bg.y = cfg.y + r * cfg.row_h;
        bg.w = cfg.w;
        bg.h = cfg.row_h - 2;
        bg.radius = 8;
        bg.color = cfg.color_row;
        bg.opacity = 255;
        row.bg = ui_draw_rect(canvas, &bg);

        ui_text_t primary{};
        primary.x = text_x;
        primary.y = bg.y + 2;
        primary.font = UI_FONT_BODY;
        primary.align = UI_ALIGN_LEFT;
        primary.color = cfg.color_text;
        row.primary = ui_draw_text(canvas, &primary, "");

        ui_text_t secondary{};
        secondary.x = text_x;
        secondary.y = bg.y + cfg.row_h - 20;
        secondary.font = UI_FONT_SMALL;
        secondary.align = UI_ALIGN_LEFT;
        secondary.color = cfg.color_text_muted;
        row.secondary = ui_draw_text(canvas, &secondary, "");

        if (row.bg == nullptr || row.primary == nullptr || row.secondary == nullptr) {
            ESP_LOGE(TAG, "滚动列表行对象创建失败（行 %d）", r);
            destroy();
            return ESP_FAIL;
        }

        esp_err_t err = ui_draw_set_visible(row.bg, false);
        if (err == ESP_OK) {
            err = ui_draw_set_visible(row.primary, false);
        }
        if (err == ESP_OK) {
            err = ui_draw_set_visible(row.secondary, false);
        }
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "初始隐藏滚动列表行失败: %s", esp_err_to_name(err));
        }
    }

    ui_rect_t thumb{};
    thumb.x = cfg.x + cfg.w - 4;
    thumb.y = cfg.y;
    thumb.w = 4;
    thumb.h = kThumbMinPx;
    thumb.radius = 2;
    thumb.color = cfg.color_scrollbar;
    thumb.opacity = 255;
    m_scroll_thumb = ui_draw_rect(canvas, &thumb);
    if (m_scroll_thumb == nullptr) {
        ESP_LOGE(TAG, "滚动条创建失败");
        destroy();
        return ESP_FAIL;
    }
    esp_err_t err = ui_draw_set_visible(m_scroll_thumb, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "初始隐藏滚动条失败: %s", esp_err_to_name(err));
    }

    return ESP_OK;
}

void UiScrollList::destroy() {
    m_canvas = nullptr;
    for (int r = 0; r < kMaxRows; r++) {
        m_rows[r].bg = nullptr;
        m_rows[r].primary = nullptr;
        m_rows[r].secondary = nullptr;
        m_rows[r].index = -1;
        m_rows[r].primary_text[0] = '\0';
        m_rows[r].secondary_text[0] = '\0';
    }
    m_scroll_thumb = nullptr;
    m_count = 0;
    m_selected = -1;
    m_offset = 0.0f;
    m_dragging = false;
    m_moved = false;
    m_tap_index = -1;
    m_dirty = true;
}

void UiScrollList::set_count(int count) {
    if (count < 0) {
        count = 0;
    }
    if (count == m_count) {
        return;
    }
    m_count = count;

    const float max_offset = (float)(m_count * m_cfg.row_h - m_cfg.h);
    if (max_offset <= 0.0f) {
        m_offset = 0.0f;
    } else if (m_offset > max_offset) {
        m_offset = max_offset;
    }
    m_dirty = true;
}

void UiScrollList::set_selected(int index) {
    if (index == m_selected) {
        return;
    }
    m_selected = index;
    m_dirty = true;
}

void UiScrollList::invalidate() {
    m_dirty = true;
}

void UiScrollList::scroll_to_index(int index) {
    if (index < 0 || index >= m_count) {
        return;
    }
    const float row_top = (float)(index * m_cfg.row_h);
    const float max_offset = (float)(m_count * m_cfg.row_h - m_cfg.h);
    float offset = row_top;
    if (offset > max_offset) {
        offset = (max_offset > 0.0f) ? max_offset : 0.0f;
    }
    if (offset != m_offset) {
        m_offset = offset;
        m_dirty = true;
    }
}

bool UiScrollList::contains(int32_t x, int32_t y) const {
    return x >= m_cfg.x && x < (m_cfg.x + m_cfg.w) &&
           y >= m_cfg.y && y < (m_cfg.y + m_cfg.h);
}

void UiScrollList::on_touch_down(int32_t x, int32_t y) {
    if (!contains(x, y)) {
        return;
    }
    m_dragging = true;
    m_moved = false;
    m_down_x = x;
    m_down_y = y;
    m_last_y = y;
    m_start_offset = m_offset;
    m_tap_index = -1;
}

void UiScrollList::on_touch_move(int32_t x, int32_t y) {
    if (!m_dragging) {
        return;
    }

    const int32_t dx = (x > m_down_x) ? (x - m_down_x) : (m_down_x - x);
    const int32_t dy = (y > m_down_y) ? (y - m_down_y) : (m_down_y - y);
    if (dx > kTapTolerancePx || dy > kTapTolerancePx) {
        m_moved = true;
    }

    m_last_y = y;
    if (!m_moved) {
        return;
    }

    float offset = m_start_offset - (float)(y - m_down_y);
    const float max_offset = (float)(m_count * m_cfg.row_h - m_cfg.h);
    if (offset < 0.0f) {
        offset = 0.0f;
    }
    if (offset > max_offset) {
        offset = (max_offset > 0.0f) ? max_offset : 0.0f;
    }
    if (offset != m_offset) {
        m_offset = offset;
        m_dirty = true;
    }
}

void UiScrollList::on_touch_up() {
    if (!m_dragging) {
        return;
    }
    m_dragging = false;

    if (!m_moved) {
        /* 轻点：把按下点换算成条目下标。 */
        const int first = (int)floorf(m_offset / (float)m_cfg.row_h);
        const float frac = m_offset - (float)(first * m_cfg.row_h);
        const int row = (int)(((float)(m_last_y - m_cfg.y) + frac) / (float)m_cfg.row_h);
        const int index = first + row;
        if (row >= 0 && row < m_cfg.visible_rows && index >= 0 && index < m_count) {
            m_tap_index = index;
        }
        return;
    }

    /* 拖动结束：吸附到整行。 */
    float offset = roundf(m_offset / (float)m_cfg.row_h) * (float)m_cfg.row_h;
    const float max_offset = (float)(m_count * m_cfg.row_h - m_cfg.h);
    if (offset < 0.0f) {
        offset = 0.0f;
    }
    if (offset > max_offset) {
        offset = (max_offset > 0.0f) ? max_offset : 0.0f;
    }
    if (offset != m_offset) {
        m_offset = offset;
        m_dirty = true;
    }
}

int UiScrollList::take_tap_index() {
    const int index = m_tap_index;
    m_tap_index = -1;
    return index;
}

bool UiScrollList::update() {
    if (!m_dirty) {
        return false;
    }
    layout();
    m_dirty = false;
    return true;
}

void UiScrollList::layout() {
    if (m_canvas == nullptr) {
        return;
    }

    const int first = (int)floorf(m_offset / (float)m_cfg.row_h);
    const float frac = m_offset - (float)(first * m_cfg.row_h);
    const int32_t text_x = m_cfg.x + 12;
    const int rows = (m_cfg.visible_rows < kMaxRows) ? m_cfg.visible_rows : kMaxRows;

    for (int r = 0; r < kMaxRows; r++) {
        Row &row = m_rows[r];
        if (r >= rows || row.bg == nullptr) {
            continue;
        }

        const int index = first + r;
        const bool valid = (index >= 0 && index < m_count);
        if (!valid) {
            if (row.index != -1) {
                (void)ui_draw_set_visible(row.bg, false);
                (void)ui_draw_set_visible(row.primary, false);
                (void)ui_draw_set_visible(row.secondary, false);
                row.index = -1;
            }
            continue;
        }

        const int32_t y = m_cfg.y + r * m_cfg.row_h - (int32_t)frac;

        ui_rect_t bg{};
        bg.x = m_cfg.x;
        bg.y = y;
        bg.w = m_cfg.w;
        bg.h = m_cfg.row_h - 2;
        bg.radius = 8;
        bg.color = (index == m_selected) ? m_cfg.color_row_selected : m_cfg.color_row;
        bg.opacity = 255;
        esp_err_t err = ui_draw_rect_update(row.bg, &bg);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "重排行背景失败: %s", esp_err_to_name(err));
        }
        esp_err_t vis_err = ui_draw_set_visible(row.bg, true);
        if (vis_err != ESP_OK) {
            ESP_LOGW(TAG, "显示行背景失败: %s", esp_err_to_name(vis_err));
        }

        char primary[64];
        char secondary[64];
        primary[0] = '\0';
        secondary[0] = '\0';
        m_cfg.binder(m_cfg.ctx, index, primary, sizeof(primary), secondary, sizeof(secondary));

        if (index != row.index || strcmp(primary, row.primary_text) != 0) {
            if (ui_draw_text_update(row.primary, primary) == ESP_OK) {
                (void)ui_draw_set_visible(row.primary, primary[0] != '\0');
                memcpy(row.primary_text, primary, sizeof(row.primary_text));
                row.primary_text[sizeof(row.primary_text) - 1] = '\0';
            }
        }
        if (index != row.index || strcmp(secondary, row.secondary_text) != 0) {
            if (ui_draw_text_update(row.secondary, secondary) == ESP_OK) {
                (void)ui_draw_set_visible(row.secondary, secondary[0] != '\0');
                memcpy(row.secondary_text, secondary, sizeof(row.secondary_text));
                row.secondary_text[sizeof(row.secondary_text) - 1] = '\0';
            }
        }
        row.index = index;

        if (row.primary != nullptr) {
            esp_err_t move_err = ui_draw_move(row.primary, text_x, y + 2);
            if (move_err != ESP_OK) {
                ESP_LOGW(TAG, "移动主文本失败: %s", esp_err_to_name(move_err));
            }
        }
        if (row.secondary != nullptr) {
            esp_err_t move_err =
                ui_draw_move(row.secondary, text_x, y + m_cfg.row_h - 20);
            if (move_err != ESP_OK) {
                ESP_LOGW(TAG, "移动次文本失败: %s", esp_err_to_name(move_err));
            }
        }
    }

    /* 滚动条：条目装得下就隐藏。 */
    if (m_scroll_thumb != nullptr) {
        if (m_count <= m_cfg.visible_rows) {
            (void)ui_draw_set_visible(m_scroll_thumb, false);
        } else {
            const float total = (float)(m_count * m_cfg.row_h);
            int32_t thumb_h = (int32_t)((float)m_cfg.h * (float)m_cfg.h / total);
            if (thumb_h < kThumbMinPx) {
                thumb_h = kThumbMinPx;
            }
            if (thumb_h > m_cfg.h) {
                thumb_h = m_cfg.h;
            }
            float max_offset = total - (float)m_cfg.h;
            float ratio = (max_offset > 0.0f) ? (m_offset / max_offset) : 0.0f;
            if (ratio < 0.0f) {
                ratio = 0.0f;
            }
            if (ratio > 1.0f) {
                ratio = 1.0f;
            }

            ui_rect_t thumb{};
            thumb.x = m_cfg.x + m_cfg.w - 4;
            thumb.y = m_cfg.y + (int32_t)(ratio * (float)(m_cfg.h - thumb_h));
            thumb.w = 4;
            thumb.h = thumb_h;
            thumb.radius = 2;
            thumb.color = m_cfg.color_scrollbar;
            thumb.opacity = 255;
            esp_err_t err = ui_draw_rect_update(m_scroll_thumb, &thumb);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "重排滚动条失败: %s", esp_err_to_name(err));
            }
            (void)ui_draw_set_visible(m_scroll_thumb, true);
        }
    }
}

}  // namespace Apps
