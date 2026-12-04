/**
 * @file ui_prompt.c
 * @brief 安全确认弹窗的界面实现
 *
 * @details
 * 布局（用户指定）：
 *   上：网站名        —— rpId，最大最显眼
 *   中：网站图标      —— 由 rpId 生成的字母图标（无网络，取不到真实 favicon）
 *   下：用户名        —— 有才显示
 *   边缘：环形倒计时  —— 沿屏幕四边顺时针消耗，圆角处同样有进度
 *
 * 线程纪律：对外接口只置标志，所有 lv_* 都在 ui_prompt_update() 里执行，
 * 而它只由主任务的 ui_service_update() 调用。
 */

#include "services/UIService.h"
#include "services/ui_prompt.h"
#include "board_config.h"
#include "event_bus.h"
#include "esp_log.h"
#include "lvgl.h"

/* 拒绝手势字形（✋）。LVGL 内置符号里没有手，单独用 FreeSerif 生成一个
   只含该字形的未压缩字体；生成命令见文件末尾注释。 */
LV_FONT_DECLARE(ui_font_reject_64);
/* 通用站点图标（Twemoji 地球）。取不到真实 favicon 时的默认样式。 */
LV_IMAGE_DECLARE(ui_img_globe);
#include "freertos/FreeRTOS.h"
#include <math.h>
#include <string.h>

static const char *TAG = "UI_PROMPT";

/* ---- 配色 ---- */
#define COLOR_BG       0x000000
#define COLOR_TEXT     0xFFFFFF
#define COLOR_MUTED    0x9CA3AF
#define COLOR_ACCENT   0x3B82F6
#define COLOR_DANGER   0xEF4444
#define COLOR_TRACK    0x1F2937
#define COLOR_OK       0x10B981
#define COLOR_FAIL     0xEF4444

/* ---- 环形倒计时几何 ----
   屏幕是圆角的，贴边画方角会被面板切掉。轨道画成大圆角矩形，
   进度沿同一条中心线走，圆角段也用折线画出来，因此是连续的一圈。 */
#define RING_INSET      6
#define RING_THICK      8
#define RING_RADIUS     40
#define RING_W          (BOARD_LCD_WIDTH  - 2 * RING_INSET)
#define RING_H          (BOARD_LCD_HEIGHT - 2 * RING_INSET)

/** 最后这段时间进度条变红 */
#define RING_DANGER_MS  2000u

/** 路径采样点上限（约 6 px 一个点，整圈约 260 点） */
#define RING_PATH_MAX   1200

/* ---- 跨任务共享的请求状态 ---- */
static portMUX_TYPE           s_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool          s_show_requested;
static volatile bool          s_dismiss_requested;
static ui_security_prompt_t   s_pending;
static ui_security_decision_t s_decision = UI_SECURITY_DECISION_NONE;

/* ---- 界面对象（只在主任务访问） ---- */
static lv_obj_t              *s_base_screen;
static lv_obj_t              *s_prompt_screen;
static lv_obj_t              *s_ring_layer;          /* 自定义绘制层 */
static lv_point_precise_t     s_path[RING_PATH_MAX]; /* 圆角矩形中心线采样点 */
static uint32_t               s_path_n;
static uint32_t               s_drawn_upto;          /* 已绘制的点数 */
static uint32_t               s_drawn_color;
static uint32_t               s_deadline_ms;
static uint32_t               s_total_ms;

/* ---- 结果反馈（成功 / 失败） ---- */
static volatile bool          s_result_requested;
static volatile ui_result_t   s_result_kind;
static lv_obj_t              *s_result_screen;
static lv_obj_t              *s_result_bar;
static uint32_t               s_result_deadline_ms;
static uint32_t               s_result_color;

/** 当前界面模式：只有空闲屏允许 PowerService 开始熄屏计时。 */
typedef enum {
    UI_MODE_IDLE = 0,
    UI_MODE_ACTIVE,
} ui_mode_t;

static volatile ui_mode_t s_last_mode = UI_MODE_IDLE;

/**
 * @brief 把空闲/活动状态变化广播给 PowerService
 *
 * @details
 * 传入参数：无
 * 做哪些处理：根据当前是否存在提示屏或结果屏推导模式；只在变化时发布，
 *            避免每帧刷事件总线。
 * 返回哪些值：无
 */
static void publish_ui_mode(void) {
    const ui_mode_t mode = (s_prompt_screen != NULL || s_result_screen != NULL)
                               ? UI_MODE_ACTIVE
                               : UI_MODE_IDLE;
    if (mode == s_last_mode) {
        return;
    }
    s_last_mode = mode;
    event_bus_publish(mode == UI_MODE_IDLE ? EVENT_UI_IDLE : EVENT_UI_ACTIVITY,
                      0x7002u, NULL, 0);
}

/**
 * @brief 往路径里追加一条直线段
 *
 * @details
 * 传入参数：
 *   - x0 / y0 / x1 / y1: [in] 线段端点
 * 做哪些处理：按步长约 6 px 采样并追加到 s_path。
 * 返回哪些值：无
 */
static void path_add_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    int32_t dx = x1 - x0;
    int32_t dy = y1 - y0;
    int32_t adx = (dx > 0) ? dx : -dx;
    int32_t ady = (dy > 0) ? dy : -dy;
    int32_t dist = (adx > ady) ? adx : ady;
    int steps = (int)(dist / 2);
    if (steps < 1) steps = 1;

    for (int i = 0; i <= steps && s_path_n < RING_PATH_MAX; i++) {
        s_path[s_path_n].x = x0 + dx * i / steps;
        s_path[s_path_n].y = y0 + dy * i / steps;
        s_path_n++;
    }
}

/**
 * @brief 往路径里追加一段圆弧
 *
 * @details
 * 传入参数：
 *   - cx / cy / r: [in] 圆心与半径
 *   - a0 / a1: [in] 起止角度（弧度，屏幕坐标 y 向下）
 * 做哪些处理：按弧长约 6 px 采样并追加到 s_path。
 * 返回哪些值：无
 */
static void path_add_arc(int32_t cx, int32_t cy, int32_t r, float a0, float a1) {
    int steps = (int)(fabsf(a1 - a0) * (float)r / 2.0f);
    if (steps < 2) steps = 2;

    for (int i = 0; i <= steps && s_path_n < RING_PATH_MAX; i++) {
        float a = a0 + (a1 - a0) * (float)i / (float)steps;
        s_path[s_path_n].x = (int32_t)((float)cx + cosf(a) * (float)r);
        s_path[s_path_n].y = (int32_t)((float)cy + sinf(a) * (float)r);
        s_path_n++;
    }
}

/**
 * @brief 生成圆角矩形的中心线路径（顺时针）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：直线段与四分之一圆弧依次采样，供绘制回调使用。
 * 返回哪些值：无
 */
static void ring_build_path(void) {
    const int32_t t2     = RING_THICK / 2;
    const int32_t left   = RING_INSET + t2;
    const int32_t top    = RING_INSET + t2;
    const int32_t right  = BOARD_LCD_WIDTH  - RING_INSET - t2;
    const int32_t bottom = BOARD_LCD_HEIGHT - RING_INSET - t2;
    const int32_t rad    = RING_RADIUS - t2;

    s_path_n = 0;

    /* 上边：左 → 右 */
    path_add_line(left + rad, top, right - rad, top);
    /* 右上角：-90° → 0° */
    path_add_arc(right - rad, top + rad, rad, -1.5707963f, 0.0f);
    /* 右边：上 → 下 */
    path_add_line(right, top + rad, right, bottom - rad);
    /* 右下角：0° → 90° */
    path_add_arc(right - rad, bottom - rad, rad, 0.0f, 1.5707963f);
    /* 下边：右 → 左 */
    path_add_line(right - rad, bottom, left + rad, bottom);
    /* 左下角：90° → 180° */
    path_add_arc(left + rad, bottom - rad, rad, 1.5707963f, 3.1415926f);
    /* 左边：下 → 上 */
    path_add_line(left, bottom - rad, left, top + rad);
    /* 左上角：180° → 270° */
    path_add_arc(left + rad, top + rad, rad, 3.1415926f, 4.7123890f);

    ESP_LOGI(TAG, "倒计时路径：%u 个采样点", (unsigned)s_path_n);
}

/**
 * @brief 绘制回调：沿路径画进度
 *
 * @details
 * 传入参数：
 *   - e: [in] LVGL 事件（LV_EVENT_DRAW_MAIN）
 * 做哪些处理：从起点开始画 s_drawn_upto 段，颜色由 s_drawn_color 决定。
 * 返回哪些值：无
 */
static void ring_draw_cb(lv_event_t *e) {
    lv_layer_t *layer = lv_event_get_layer(e);

    lv_draw_line_dsc_t dsc;
    lv_draw_line_dsc_init(&dsc);
    dsc.color       = lv_color_hex(s_drawn_color);
    dsc.width       = RING_THICK;
    dsc.round_start = 1;
    dsc.round_end   = 1;

    /* 每 4 个采样点连一条弦：半径 40 px 的圆角上，8 px 弦的偏差不到半个像素，
       肉眼看不出来；整屏刷新时绘制开销却降到四分之一。 */
    const uint32_t step = 4;
    for (uint32_t i = 0; i < s_drawn_upto && i + 1 < s_path_n; i += step) {
        const uint32_t j = (i + step < s_drawn_upto && i + step < s_path_n) ? i + step : i + 1;
        dsc.p1 = s_path[i];
        dsc.p2 = s_path[j];
        lv_draw_line(layer, &dsc);
        if (j == i + 1) break;
    }
}

/**
 * @brief 取弹窗顶部那行操作类型的文案
 *
 * @details
 * 传入参数：
 *   - op: [in] 操作类型
 * 做哪些处理：三种操作必须显示成三句不同的话。注册与登录的风险本来就不同，
 *            reset 更是不可撤销——把它们混成同一句话，等于让用户在不知情的
 *            情况下按下"清除全部通行密钥"。
 * 返回哪些值：静态字符串
 */
static const char *op_title(ui_security_op_t op) {
    switch (op) {
        case UI_SECURITY_OP_MAKE_CREDENTIAL:
            return "REGISTER NEW PASSKEY";
        case UI_SECURITY_OP_RESET:
            return "ERASE ALL PASSKEYS";
        case UI_SECURITY_OP_GET_ASSERTION:
        default:
            return "SIGN IN";
    }
}

/**
 * @brief 创建弹窗界面
 *
 * @details
 * 传入参数：
 *   - p: [in] 弹窗内容
 * 做哪些处理：新建屏幕并按设定布局放置网站名、图标、用户名、轨道与进度层。
 * 返回哪些值：无
 */
static void prompt_create(const ui_security_prompt_t *p) {
    s_prompt_screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_prompt_screen);
    lv_obj_set_style_bg_color(s_prompt_screen, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_prompt_screen, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_prompt_screen, false);

    /* 上：操作类型（小字）+ 网站名（主体） */
    lv_obj_t *op = lv_label_create(s_prompt_screen);
    lv_label_set_text(op, op_title(p->op));
    lv_obj_set_style_text_font(op, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(op, lv_color_hex(COLOR_ACCENT), 0);
    lv_obj_align(op, LV_ALIGN_TOP_MID, 0, 34);

    /* 网站名：reset 没有 rpId，这一行就不建，免得留一条空白 */
    if (p->rp_id[0] != '\0') {
        lv_obj_t *site = lv_label_create(s_prompt_screen);
        char site_text[132];
        lv_snprintf(site_text, sizeof(site_text), "%s%s",
                    p->rp_id, p->rp_id_truncated ? "..." : "");
        lv_label_set_text(site, site_text);
        lv_obj_set_style_text_font(site, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(site, lv_color_hex(COLOR_TEXT), 0);
        lv_obj_set_style_text_align(site, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(site, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(site, BOARD_LCD_WIDTH - 64);
        lv_obj_align(site, LV_ALIGN_TOP_MID, 0, 60);
    }

    /* 中：网站图标。真实 favicon 需要联网或桌面端伴随程序，这里用
       Twemoji 地球作为通用图标（彩色、不依赖外部输入）。 */
    lv_obj_t *icon = lv_image_create(s_prompt_screen);
    lv_image_set_src(icon, &ui_img_globe);
    lv_obj_align(icon, LV_ALIGN_CENTER, 0, -16);

    /* reset 是不可撤销的，必须有一行看得见的后果说明 */
    if (p->op == UI_SECURITY_OP_RESET) {
        lv_obj_t *warn = lv_label_create(s_prompt_screen);
        lv_label_set_text(warn, "THIS CANNOT BE UNDONE");
        lv_obj_set_style_text_font(warn, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(warn, lv_color_hex(COLOR_FAIL), 0);
        lv_obj_align(warn, LV_ALIGN_CENTER, 0, 48);
    }

    /* 下：用户名 */
    if (p->has_user_name) {
        lv_obj_t *user = lv_label_create(s_prompt_screen);
        lv_label_set_text(user, p->user_name);
        lv_obj_set_style_text_font(user, &lv_font_montserrat_24, 0);
        lv_obj_set_style_text_color(user, lv_color_hex(COLOR_MUTED), 0);
        lv_obj_set_style_text_align(user, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(user, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(user, BOARD_LCD_WIDTH - 80);
        lv_obj_align(user, LV_ALIGN_CENTER, 0, 104);
    }

    /* 边缘：轨道（大圆角矩形）+ 自定义绘制层（连续进度，含圆角） */
    lv_obj_t *track = lv_obj_create(s_prompt_screen);
    lv_obj_remove_style_all(track);
    lv_obj_set_pos(track, RING_INSET, RING_INSET);
    lv_obj_set_size(track, RING_W, RING_H);
    lv_obj_set_style_bg_opa(track, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(track, RING_THICK, 0);
    lv_obj_set_style_border_color(track, lv_color_hex(COLOR_TRACK), 0);
    lv_obj_set_style_radius(track, RING_RADIUS, 0);
    lv_obj_set_scrollable(track, false);
    /* lv_obj_create() 造出来的对象默认**可点击**，而这两个都是铺满全屏的
       纯装饰层，且创建在内容之后、位于最上层。今天没有按钮所以无害，
       一旦加入可点的控件（PIN 键盘），它们会静默吞掉所有点击——
       表现为"键盘完全没反应"，很容易被误判成驱动问题。
       lv_obj_remove_style_all() 只清样式，**不清 LV_OBJ_FLAG_CLICKABLE**，
       所以必须用 lv_obj_set_clickable(obj, false) 单独关掉。
       （LVGL 9.6 已弃用 lv_obj_remove_flag，改用专门的分项 setter。） */
    lv_obj_set_clickable(track, false);

    s_ring_layer = lv_obj_create(s_prompt_screen);
    lv_obj_remove_style_all(s_ring_layer);
    lv_obj_set_pos(s_ring_layer, 0, 0);
    lv_obj_set_size(s_ring_layer, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    lv_obj_set_style_bg_opa(s_ring_layer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_ring_layer, 0, 0);
    lv_obj_set_scrollable(s_ring_layer, false);
    lv_obj_set_clickable(s_ring_layer, false);
    lv_obj_add_event_cb(s_ring_layer, ring_draw_cb, LV_EVENT_DRAW_MAIN, NULL);

    ring_build_path();
    s_drawn_upto  = (uint32_t)-1;      /* 强制首帧绘制 */
    s_drawn_color = COLOR_ACCENT;

    s_total_ms    = (p->timeout_ms == 0) ? 1u : p->timeout_ms;
    s_deadline_ms = lv_tick_get() + s_total_ms;

    lv_screen_load(s_prompt_screen);
    ESP_LOGI(TAG, "弹窗已显示：%s，用户 %s，超时 %u ms",
             p->rp_id, p->has_user_name ? p->user_name : "(无)", (unsigned)p->timeout_ms);
}

/**
 * @brief 只把路径上某一段的包围盒标记为脏
 *
 * @details
 * 传入参数：
 *   - i0 / i1: [in] 采样点下标范围（含）
 * 做哪些处理：算出这段路径的包围盒并加上线宽余量，再交给 LVGL 局部刷新。
 *            局部刷新是帧率的关键：整屏一帧 330 KB，倒计时一次只改几十像素。
 * 返回哪些值：无
 */
static void invalidate_path_range(uint32_t i0, uint32_t i1) {
    if (i1 >= s_path_n) {
        i1 = s_path_n - 1;
    }
    if (i0 > i1) {
        return;
    }

    int32_t minx = (int32_t)s_path[i0].x;
    int32_t maxx = minx;
    int32_t miny = (int32_t)s_path[i0].y;
    int32_t maxy = miny;

    for (uint32_t i = i0; i <= i1 && i < s_path_n; i++) {
        int32_t x = (int32_t)s_path[i].x;
        int32_t y = (int32_t)s_path[i].y;
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
    }

    const int32_t pad = RING_THICK / 2 + 2;
    const lv_area_t dirty = {
        .x1 = minx - pad,
        .y1 = miny - pad,
        .x2 = maxx + pad,
        .y2 = maxy + pad,
    };
    lv_obj_invalidate_area(s_ring_layer, &dirty);
}

/**
 * @brief 更新环形倒计时
 *
 * @details
 * 传入参数：无
 * 做哪些处理：按剩余时间比例计算应绘制的采样点数；剩最后 2 秒变红。
 *            平时只把"消失的那一小段"标脏，颜色切换时才整圈重绘。
 * 返回哪些值：无
 */
static void ring_update(void) {
    const uint32_t now = lv_tick_get();
    const uint32_t remaining = (now < s_deadline_ms) ? (s_deadline_ms - now) : 0;

    const uint32_t upto = (uint32_t)((uint64_t)(s_path_n > 0 ? s_path_n - 1 : 0)
                                     * remaining / s_total_ms);
    const uint32_t color = (remaining <= RING_DANGER_MS) ? COLOR_DANGER : COLOR_ACCENT;

    if (s_drawn_upto == (uint32_t)-1 || color != s_drawn_color) {
        s_drawn_upto  = upto;
        s_drawn_color = color;
        lv_obj_invalidate(s_ring_layer);
        return;
    }

    if (upto != s_drawn_upto) {
        const uint32_t lo = (upto < s_drawn_upto) ? upto : s_drawn_upto;
        const uint32_t hi = (upto < s_drawn_upto) ? s_drawn_upto : upto;
        invalidate_path_range(lo, hi + 2);
        s_drawn_upto = upto;
    }
}

/**
 * @brief 创建结果反馈画面
 *
 * @details
 * 传入参数：
 *   - kind: [in] 成功 / 拒绝 / 失败
 * 做哪些处理：建屏、放标题、带轻微纵向渐变的圆形图标，以及底部一条
 *            3 秒内向中心收拢的进度条。
 * 返回哪些值：无
 */
static void result_create(ui_result_t kind) {
    uint32_t base = COLOR_OK;
    uint32_t grad = 0x059669;
    const char *title_text = "SUCCEED";

    if (kind == UI_RESULT_REJECTED) {
        base = 0x6B7280; grad = 0x4B5563; title_text = "REJECTED";
    } else if (kind == UI_RESULT_FAILED) {
        base = COLOR_FAIL; grad = 0xDC2626; title_text = "FAILED";
    }
    s_result_color = base;

    s_result_screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_result_screen);
    lv_obj_set_style_bg_color(s_result_screen, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_result_screen, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_result_screen, false);

    lv_obj_t *title = lv_label_create(s_result_screen);
    lv_label_set_text(title, title_text);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(base), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 70);

    /* 圆形图标：纵向轻微渐变（上方略亮、下方略暗），不是死板的纯色块。 */
    lv_obj_t *circle = lv_obj_create(s_result_screen);
    lv_obj_remove_style_all(circle);
    lv_obj_set_size(circle, 140, 140);
    lv_obj_set_style_radius(circle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(circle, lv_color_hex(base), 0);
    lv_obj_set_style_bg_grad_color(circle, lv_color_hex(grad), 0);
    lv_obj_set_style_bg_grad_dir(circle, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(circle, LV_OPA_COVER, 0);
    lv_obj_align(circle, LV_ALIGN_CENTER, 0, -10);
    lv_obj_set_scrollable(circle, false);

    lv_obj_t *sym = lv_label_create(circle);
    if (kind == UI_RESULT_REJECTED) {
        lv_label_set_text(sym, "\xE2\x9C\x8B");   /* U+270B ✋ */
        lv_obj_set_style_text_font(sym, &ui_font_reject_64, 0);
    } else {
        lv_label_set_text(sym, kind == UI_RESULT_SUCCEED ? LV_SYMBOL_OK : LV_SYMBOL_CLOSE);
        lv_obj_set_style_text_font(sym, &lv_font_montserrat_48, 0);
    }
    lv_obj_set_style_text_color(sym, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_center(sym);

    /* 底部进度条：整条从两侧向中心收拢（不是从两边各自生长）。 */
    s_result_bar = lv_obj_create(s_result_screen);
    lv_obj_remove_style_all(s_result_bar);
    lv_obj_set_pos(s_result_bar, 8, BOARD_LCD_HEIGHT - 14);
    lv_obj_set_size(s_result_bar, BOARD_LCD_WIDTH - 16, 6);
    lv_obj_set_style_radius(s_result_bar, 3, 0);
    lv_obj_set_style_bg_color(s_result_bar, lv_color_hex(base), 0);
    lv_obj_set_style_bg_opa(s_result_bar, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_result_bar, false);

    s_result_deadline_ms = lv_tick_get() + 3000u;
    lv_screen_load(s_result_screen);
    ESP_LOGI(TAG, "结果反馈：%s", title_text);
}

/**
 * @brief 更新结果画面的底部进度条
 *
 * @details
 * 传入参数：无
 * 做哪些处理：整条进度条两端同时向中心收拢；到点后回到空闲画面。
 * 返回哪些值：无
 */
static void result_update(void) {
    const uint32_t now = lv_tick_get();
    if (now >= s_result_deadline_ms) {
        lv_screen_load(s_base_screen);
        lv_obj_delete(s_result_screen);
        s_result_screen = NULL;
        s_result_bar = NULL;
        return;
    }

    const uint32_t elapsed = 3000u - (s_result_deadline_ms - now);
    const int32_t full_w = BOARD_LCD_WIDTH - 16;
    const int32_t shrink = (int32_t)((uint32_t)(full_w / 2) * elapsed / 3000u);
    const int32_t w = full_w - 2 * shrink;

    lv_obj_set_pos(s_result_bar, 8 + shrink, BOARD_LCD_HEIGHT - 14);
    lv_obj_set_size(s_result_bar, w, 6);
}

esp_err_t ui_prompt_init(void) {
    s_base_screen = lv_obj_create(NULL);
    lv_obj_remove_style_all(s_base_screen);
    lv_obj_set_style_bg_color(s_base_screen, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_base_screen, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(s_base_screen, false);

    /* 空闲画面（spec §7.5）：设备名 + 「就绪」。黑屏与「没开机」「死机」
       无从区分，所以没有请求时也必须看得出设备是活的。 */
    lv_obj_t *name = lv_label_create(s_base_screen);
    lv_label_set_text(name, "ESP32-S3 Passkey");
    lv_obj_set_style_text_font(name, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(name, lv_color_hex(COLOR_TEXT), 0);
    lv_obj_align(name, LV_ALIGN_CENTER, 0, -24);

    lv_obj_t *state = lv_label_create(s_base_screen);
    lv_label_set_text(state, "Ready");
    lv_obj_set_style_text_font(state, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(state, lv_color_hex(COLOR_MUTED), 0);
    lv_obj_align(state, LV_ALIGN_CENTER, 0, 24);

    lv_screen_load(s_base_screen);
    ESP_LOGI(TAG, "空闲画面已显示（ESP32-S3 Passkey / Ready）");
    return ESP_OK;
}

void ui_prompt_update(void) {
    bool show = false;
    bool dismiss = false;
    ui_security_prompt_t p;

    portENTER_CRITICAL(&s_lock);
    show = s_show_requested;
    dismiss = s_dismiss_requested;
    s_show_requested = false;
    s_dismiss_requested = false;
    p = s_pending;
    portEXIT_CRITICAL(&s_lock);

    if (dismiss) {
        /* 关闭优先于尚未创建的显示请求：屏幕被主机请求唤醒之前，
           请求可能已经被撤销。此时 show 和 dismiss 会在同一帧里到达，
           若仍按 show 创建弹窗，这个弹窗就再也没人关闭了。 */
        show = false;
        if (s_prompt_screen != NULL) {
            lv_screen_load(s_base_screen);
            lv_obj_delete(s_prompt_screen);
            s_prompt_screen = NULL;
            s_ring_layer = NULL;
            ESP_LOGI(TAG, "弹窗已关闭");
        }
    }

    if (show) {
        if (s_prompt_screen != NULL) {
            lv_screen_load(s_base_screen);
            lv_obj_delete(s_prompt_screen);
            s_prompt_screen = NULL;
            s_ring_layer = NULL;
        }
        prompt_create(&p);
    }

    if (s_prompt_screen != NULL) {
        ring_update();
    }

    bool show_result = false;
    ui_result_t result_kind = UI_RESULT_SUCCEED;
    portENTER_CRITICAL(&s_lock);
    show_result = s_result_requested;
    result_kind = s_result_kind;
    s_result_requested = false;
    portEXIT_CRITICAL(&s_lock);

    if (show_result) {
        if (s_result_screen != NULL) {
            lv_screen_load(s_base_screen);
            lv_obj_delete(s_result_screen);
            s_result_screen = NULL;
        }
        result_create(result_kind);
    }

    if (s_result_screen != NULL) {
        result_update();
    }

    publish_ui_mode();
}

esp_err_t ui_service_security_prompt_show(const ui_security_prompt_t *p) {
    if (p == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_lock);
    s_pending = *p;
    s_show_requested = true;
    s_dismiss_requested = false;
    portEXIT_CRITICAL(&s_lock);

    /* 立即通知 PowerService：即使屏幕已熄，也要先点亮再显示提示。
       同时把“已发布的活动状态”记为 ACTIVE——即使请求随后被取消、
       弹窗从未真正创建，下一帧也能补发 IDLE，不会让熄屏计时永久停摆。 */
    s_last_mode = UI_MODE_ACTIVE;
    event_bus_publish(EVENT_UI_ACTIVITY, 0x7002u, NULL, 0);
    return ESP_OK;
}

esp_err_t ui_service_security_prompt_dismiss(void) {
    portENTER_CRITICAL(&s_lock);
    s_dismiss_requested = true;
    portEXIT_CRITICAL(&s_lock);
    return ESP_OK;
}

esp_err_t ui_service_show_security_result(ui_result_t result) {
    portENTER_CRITICAL(&s_lock);
    s_result_kind = result;
    s_result_requested = true;
    portEXIT_CRITICAL(&s_lock);

    /* 结果屏同样属于“活动”，不能让熄屏计时在它显示期间继续走。 */
    s_last_mode = UI_MODE_ACTIVE;
    event_bus_publish(EVENT_UI_ACTIVITY, 0x7002u, NULL, 0);
    return ESP_OK;
}

void ui_service_security_prompt_resolve(ui_security_decision_t d) {
    portENTER_CRITICAL(&s_lock);
    s_decision = d;
    portEXIT_CRITICAL(&s_lock);
}

ui_security_decision_t ui_service_security_prompt_take_decision(void) {
    portENTER_CRITICAL(&s_lock);
    ui_security_decision_t d = s_decision;
    s_decision = UI_SECURITY_DECISION_NONE;
    portEXIT_CRITICAL(&s_lock);
    return d;
}

/*
 * ui_font_reject_64.c 的生成命令（拒绝手势 ✋）：
 *
 *   npx -y lv_font_conv \
 *     --font /usr/share/fonts/gnu-free/FreeSerif.otf \
 *     --size 64 --bpp 4 --format lvgl --no-compress \
 *     --symbols "✋" -o components/services/ui_font_reject_64.c
 *
 * 注意 --no-compress：LVGL 的 LV_USE_FONT_COMPRESSED 默认关闭，
 * 压缩字体不会报错，只会把字形画成空白。
 */
