/**
 * @file TimerAppsCommon.h
 * @brief 倒计时 / 秒表 / 闹钟三个 App 共用的小工具
 *
 * @details
 * 这里只放画按钮、排版文本、格式化时间这类无状态的辅助函数，不放任何 App
 * 状态。所有函数都只是对 `ui_draw.h` 原语的薄封装，因此同样满足
 * "App 不包含 lvgl.h、不调用 lv_*" 的约束。
 *
 * 关键纪律：这些函数只能在 App 的 `init()` 或状态切换时调用，绝不能每帧
 * 无条件调用——`ui_draw_rect()` / `ui_draw_text()` 每次都会创建真实对象。
 * 每帧变化的文本用 `update_text_if_changed()` 走就地更新。
 */

#ifndef TIMER_APPS_COMMON_H
#define TIMER_APPS_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"

#include "services/UIService.h"
#include "services/MusicService.h"
#include "services/ui_draw.h"
#include "services/ui_events.h"

namespace Apps {
namespace TimerUi {

static const char *TAG = "TIMER_APPS";

/* ---- 统一配色 ---- */
inline constexpr uint32_t kColorText    = 0xFFFFFF;
inline constexpr uint32_t kColorMuted   = 0x9CA3AF;
inline constexpr uint32_t kColorAccent  = 0x3B82F6;
inline constexpr uint32_t kColorPanel   = 0x1F2937;
inline constexpr uint32_t kColorButton  = 0x374151;
inline constexpr uint32_t kColorDanger  = 0xEF4444;
inline constexpr uint32_t kColorOk      = 0x10B981;

/**
 * @brief 一个"矩形底 + 居中文字"的按钮
 *
 * @details
 * 句柄来自 ui_draw 原语；几何信息保留下来供触摸命中判定使用。
 * App 自己维护这些矩形，不创建 LVGL 控件，也不依赖布局系统。
 */
struct Button {
    ui_item_handle_t bg{nullptr};
    ui_item_handle_t label{nullptr};
    int32_t x{0};
    int32_t y{0};
    int32_t w{0};
    int32_t h{0};

    /** @brief 判断屏幕坐标是否落在按钮矩形内（含左/上边，不含右/下边） */
    bool contains(int32_t px, int32_t py) const {
        return px >= x && px < (x + w) && py >= y && py < (y + h);
    }
};

/**
 * @brief 取字号对应的近似像素高度，用于文字垂直居中
 *
 * @details
 * 传入参数：
 *   - font: [in] 字号枚举
 * 做哪些处理：映射到 sdkconfig 里启用的 Montserrat 字号。
 * 返回哪些值：近似行高（像素）
 */
static inline int32_t font_px(ui_font_t font) {
    switch (font) {
        case UI_FONT_SMALL: return 14;
        case UI_FONT_BODY:  return 24;
        case UI_FONT_TITLE: return 28;
        case UI_FONT_HUGE:  return 48;
        default:            return 24;
    }
}

/**
 * @brief 创建一段静态文本
 *
 * @details
 * 传入参数：
 *   - canvas: [in] App 画布
 *   - x / y: [in] 锚点与顶部坐标（含义由 align 决定）
 *   - font / align / color: [in] 样式
 *   - text: [in] 文本内容
 * 做哪些处理：调用 ui_draw_text()，失败时打一条错误日志。
 * 返回哪些值：
 *   - 非 NULL: 文本句柄
 *   - NULL: 创建失败
 */
static inline ui_item_handle_t make_label(ui_canvas_handle_t canvas, int32_t x, int32_t y,
                                          ui_font_t font, ui_align_t align, uint32_t color,
                                          const char *text) {
    ui_text_t style{};
    style.x = x;
    style.y = y;
    style.font = font;
    style.align = align;
    style.color = color;

    ui_item_handle_t item = ui_draw_text(canvas, &style, text);
    if (item == nullptr) {
        ESP_LOGE(TAG, "创建文本失败: %s", text ? text : "(null)");
    }
    return item;
}

/**
 * @brief 创建一个按钮（矩形 + 居中文字）
 *
 * @details
 * 传入参数：
 *   - canvas: [in] App 画布
 *   - button: [out] 按钮描述与句柄
 *   - x / y / w / h: [in] 几何
 *   - color: [in] 底色 0xRRGGBB
 *   - label: [in] 按钮文字
 *   - font: [in] 文字字号
 * 做哪些处理：先建圆角矩形，再在矩形中心建文本；文本创建失败时回滚矩形。
 * 返回哪些值：
 *   - ESP_OK: 创建成功
 *   - ESP_FAIL: 矩形或文本对象创建失败
 */
static inline esp_err_t make_button(ui_canvas_handle_t canvas, Button *button, int32_t x, int32_t y,
                                    int32_t w, int32_t h, uint32_t color, const char *label,
                                    ui_font_t font) {
    if (button == nullptr || canvas == nullptr || label == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }

    ui_rect_t rect{};
    rect.x = x;
    rect.y = y;
    rect.w = w;
    rect.h = h;
    rect.radius = 10;
    rect.color = color;
    rect.opacity = 255;

    button->x = x;
    button->y = y;
    button->w = w;
    button->h = h;
    button->bg = ui_draw_rect(canvas, &rect);
    if (button->bg == nullptr) {
        ESP_LOGE(TAG, "创建按钮矩形失败: %s", label);
        return ESP_FAIL;
    }

    int32_t text_y = y + (h - font_px(font)) / 2;
    button->label = make_label(canvas, x + w / 2, text_y, font, UI_ALIGN_CENTER, kColorText, label);
    if (button->label == nullptr) {
        esp_err_t err = ui_draw_delete(button->bg);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "回滚按钮矩形失败: %s", esp_err_to_name(err));
        }
        button->bg = nullptr;
        return ESP_FAIL;
    }
    return ESP_OK;
}

/**
 * @brief 文本内容变化时才就地更新
 *
 * @details
 * 传入参数：
 *   - item: [in] 文本句柄
 *   - text: [in] 新文本
 *   - cached: [in/out] 上一次写过的文本缓存
 *   - cap: [in] cached 的字节容量
 * 做哪些处理：与缓存相同则立即返回；不同则 ui_draw_text_update() 并更新缓存。
 * 返回哪些值：
 *   - true: 确实更新了
 *   - false: 内容未变或更新失败
 */
static inline bool update_text_if_changed(ui_item_handle_t item, const char *text, char *cached,
                                          size_t cap) {
    if (item == nullptr || text == nullptr || cached == nullptr || cap == 0) {
        return false;
    }
    if (strncmp(cached, text, cap) == 0) {
        return false;
    }

    esp_err_t err = ui_draw_text_update(item, text);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "更新文本失败: %s", esp_err_to_name(err));
        return false;
    }

    /* 缓存只需要保留用于比较的前缀；按长度截断拷贝，避免 snprintf 的
       format-truncation 告警（这里截断是预期行为，不是缺陷）。 */
    size_t text_len = strlen(text);
    size_t copy_len = (text_len < (cap - 1)) ? text_len : (cap - 1);
    memcpy(cached, text, copy_len);
    cached[copy_len] = '\0';
    return true;
}

/**
 * @brief 可见性变化时才调用 ui_draw_set_visible()
 *
 * @details
 * 传入参数：
 *   - item: [in] 对象句柄
 *   - visible: [in] 目标可见性
 *   - cached: [in/out] 上一次设置的值
 * 做哪些处理：状态相同则跳过，避免每帧重复调用底层接口。
 * 返回哪些值：无
 */
static inline void set_visible_if_changed(ui_item_handle_t item, bool visible, bool *cached) {
    if (item == nullptr || cached == nullptr || *cached == visible) {
        return;
    }
    esp_err_t err = ui_draw_set_visible(item, visible);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "设置可见性失败: %s", esp_err_to_name(err));
        return;
    }
    *cached = visible;
}

/**
 * @brief 从触摸事件里拷出坐标
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件消息
 *   - out: [out] 坐标
 * 做哪些处理：校验载荷长度后 memcpy。载荷指针只在回调期间有效，必须拷贝。
 * 返回哪些值：
 *   - true: 载荷有效
 *   - false: 载荷为空或长度不足
 */
static inline bool read_touch_payload(const event_message_t *event_msg, ui_touch_payload_t *out) {
    if (event_msg == nullptr || out == nullptr) {
        return false;
    }
    if (event_msg->data == nullptr || event_msg->data_len < sizeof(ui_touch_payload_t)) {
        return false;
    }
    memcpy(out, event_msg->data, sizeof(ui_touch_payload_t));
    return true;
}

/**
 * @brief 把剩余毫秒格式化为倒计时文本
 *
 * @details
 * 传入参数：
 *   - remaining_ms: [in] 剩余毫秒
 *   - out: [out] 输出缓冲
 *   - cap: [in] 缓冲容量
 * 做哪些处理：向上取整到秒；超过 59 分显示 H:MM:SS，否则 MM:SS。
 * 返回哪些值：无
 */
static inline void format_countdown(uint32_t remaining_ms, char *out, size_t cap) {
    uint64_t total_seconds = ((uint64_t)remaining_ms + 999ULL) / 1000ULL;
    unsigned hours = (unsigned)(total_seconds / 3600ULL);
    unsigned minutes = (unsigned)((total_seconds / 60ULL) % 60ULL);
    unsigned seconds = (unsigned)(total_seconds % 60ULL);

    if (hours > 0) {
        snprintf(out, cap, "%u:%02u:%02u", hours, minutes, seconds);
    } else {
        snprintf(out, cap, "%02u:%02u", minutes, seconds);
    }
}

/**
 * @brief 把毫秒格式化为秒表文本 MM:SS.cc
 *
 * @details
 * 传入参数：
 *   - elapsed_ms: [in] 已用毫秒
 *   - out: [out] 输出缓冲
 *   - cap: [in] 缓冲容量
 * 做哪些处理：分钟不设上限，秒与百分秒各两位。
 * 返回哪些值：无
 */
static inline void format_stopwatch(uint32_t elapsed_ms, char *out, size_t cap) {
    unsigned total_seconds = elapsed_ms / 1000u;
    unsigned minutes = total_seconds / 60u;
    unsigned seconds = total_seconds % 60u;
    unsigned centiseconds = (elapsed_ms / 10u) % 100u;
    snprintf(out, cap, "%02u:%02u.%02u", minutes, seconds, centiseconds);
}

/**
 * @brief 把时/分格式化为 HH:MM
 *
 * @details
 * 传入参数：
 *   - hours / minutes: [in] 时间字段
 *   - out: [out] 输出缓冲
 *   - cap: [in] 缓冲容量
 * 做哪些处理：两位补零。
 * 返回哪些值：无
 */
static inline void format_alarm_time(uint8_t hours, uint8_t minutes, char *out, size_t cap) {
    snprintf(out, cap, "%02u:%02u", (unsigned)hours, (unsigned)minutes);
}

/**
 * @brief 把字符串安全地拷进定长缓冲（超长截断并保证 NUL 结尾）
 *
 * @details
 * 传入参数：
 *   - out: [out] 目标缓冲
 *   - cap: [in] 缓冲字节数
 *   - src: [in] 源字符串，可为 NULL
 * 做哪些处理：最多拷贝 cap-1 字节；不用 snprintf，避免 GCC 的格式截断告警。
 * 返回哪些值：无
 */
static inline void copy_fit(char *out, size_t cap, const char *src) {
    if (out == nullptr || cap == 0) {
        return;
    }
    if (src == nullptr) {
        src = "";
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, src, n);
    out[n] = '\0';
}

/**
 * @brief 取铃声在界面上的显示名
 *
 * @details
 * 传入参数：
 *   - path: [in] 闹钟里保存的铃声完整路径；空串表示默认铃声
 *   - out: [out] 显示名输出缓冲
 *   - cap: [in] 缓冲字节数
 * 做哪些处理：
 *   1. 空路径直接显示 "Default"；
 *   2. 先按路径在曲库索引里找元数据标题（找不到时返回错误，不阻塞界面）；
 *   3. 索引里没有（未插卡、尚未扫描完、文件被移动）就退化为"文件名去扩展名"。
 * 返回哪些值：无
 * @note 只在配置变化时调用（不是每帧路径）。曲库最多 2000 条，按路径做一次
 *       线性比较的开销可以接受。
 */
static inline void ringtone_display_name(const char *path, char *out, size_t cap) {
    if (out == nullptr || cap == 0) {
        return;
    }
    if (path == nullptr || path[0] == '\0') {
        copy_fit(out, cap, "Default");
        return;
    }

    char title[MUSIC_FIELD_MAX];
    if (music_service_get_title_by_path(path, title, sizeof(title)) == ESP_OK &&
        title[0] != '\0') {
        copy_fit(out, cap, title);
        return;
    }

    const char *base = strrchr(path, '/');
    base = (base != nullptr) ? (base + 1) : path;
    size_t n = strlen(base);
    const char *dot = strrchr(base, '.');
    if (dot != nullptr && dot != base) {
        n = (size_t)(dot - base);
    }
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(out, base, n);
    out[n] = '\0';
    if (out[0] == '\0') {
        copy_fit(out, cap, "Default");
    }
}

}  // namespace TimerUi
}  // namespace Apps

#endif // TIMER_APPS_COMMON_H
