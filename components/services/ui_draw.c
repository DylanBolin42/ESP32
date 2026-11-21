/**
 * @file ui_draw.c
 * @brief App 绘制原语的 LVGL 实现
 *
 * @details
 * 本文件是"App 不碰 lvgl.h"这条约束的落地处：App 只给出坐标、颜色与文本，
 * 由这里翻译成 LVGL 对象。
 *
 * 内部维护一张**顶层对象登记表**：所有对象都以 App 画布为父节点直接创建，
 * 因此删除画布即删除全部内容，登记表用于两件事：
 *   1. 判断句柄是否仍然有效（LVGL 9 没有 lv_obj_is_valid()，用悬空指针裸调
 *      lv_* 会直接 panic，所以必须自己查表）；
 *   2. 画布销毁/清空时释放像素层的外部缓冲区——LVGL 只删除对象，
 *      不会释放调用方传进去的缓冲区。
 *
 * 登记表只在主任务访问（App::draw() 路径），不需要加锁。
 */

#include "services/ui_draw.h"

#include <string.h>

#include "lvgl.h"
#include "board_config.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "UI_DRAW";

/** 单个画布最多承载的顶层对象数。一面钟 + 一个菜单 + 若干按钮都远小于这个值。 */
#define UI_DRAW_MAX_ITEMS   192
/** 同时存在的像素层上限（每层都是一整块 PSRAM 缓冲区，不该很多）。 */
#define UI_DRAW_MAX_LAYERS  4

/** 登记表里的对象种类，用于拒绝"拿矩形句柄当文本更新"这类误用。 */
typedef enum {
    UI_ITEM_KIND_RECT = 0,
    UI_ITEM_KIND_TEXT,
} ui_item_kind_t;

typedef struct {
    lv_obj_t          *obj;     /**< NULL 表示空槽 */
    ui_canvas_handle_t canvas;  /**< 所属画布，用于按画布批量清理 */
    ui_item_kind_t     kind;
    ui_align_t         align;   /**< 创建时的锚点方式，ui_draw_move() 据此重定位 */
} ui_item_entry_t;

typedef struct {
    lv_obj_t          *obj;     /**< NULL 表示空槽 */
    uint16_t          *pixels;  /**< PSRAM 缓冲区，由本模块分配与释放 */
    ui_canvas_handle_t canvas;
} ui_layer_entry_t;

static ui_item_entry_t  s_items[UI_DRAW_MAX_ITEMS];
static ui_layer_entry_t s_layers[UI_DRAW_MAX_LAYERS];

/* ---- 字体映射 ---- */

static const lv_font_t *font_of(ui_font_t font) {
    switch (font) {
        case UI_FONT_SMALL: return &lv_font_montserrat_14;
        case UI_FONT_BODY:  return &lv_font_montserrat_24;
        case UI_FONT_TITLE: return &lv_font_montserrat_28;
        case UI_FONT_HUGE:  return &lv_font_montserrat_48;
        default:            return &lv_font_montserrat_24;
    }
}

/* ---- 登记表操作 ---- */

static ui_item_entry_t *find_item(ui_item_handle_t item) {
    if (item == NULL) {
        return NULL;
    }
    for (int i = 0; i < UI_DRAW_MAX_ITEMS; i++) {
        if (s_items[i].obj == (lv_obj_t *)item) {
            return &s_items[i];
        }
    }
    return NULL;
}

static void register_item(lv_obj_t *obj, ui_canvas_handle_t canvas, ui_item_kind_t kind,
                          ui_align_t align) {
    for (int i = 0; i < UI_DRAW_MAX_ITEMS; i++) {
        if (s_items[i].obj == NULL) {
            s_items[i].obj = obj;
            s_items[i].canvas = canvas;
            s_items[i].kind = kind;
            s_items[i].align = align;
            return;
        }
    }
    /* 登记表满：对象仍然可用，只是不受管理。宁可少一个可更新的对象，
       也不要为了让登记成功而删除别的东西。 */
    ESP_LOGE(TAG, "对象登记表已满（上限 %d），该对象不再支持就地更新", UI_DRAW_MAX_ITEMS);
}

static void unregister_item(ui_item_entry_t *entry) {
    entry->obj = NULL;
    entry->canvas = NULL;
}

/**
 * @brief 按锚点方式把一个对象放到 (x, y)
 *
 * @details
 * 传入参数：
 *   - obj: [in] LVGL 对象
 *   - kind / align: [in] 对象种类与锚点方式
 *   - x / y: [in] 锚点坐标（语义与 ui_text_t / ui_rect_t 一致）
 * 做哪些处理：文本用 align 定位（标签宽度自动，只有相对父对象对齐才能让
 *            CENTER / RIGHT 真正以文字边缘为准）；矩形直接 set_pos。
 *            ui_draw_text() 与 ui_draw_move() 共用这一份定位逻辑，避免两处
 *            对同一句柄算出不同的位置。
 * 返回哪些值：无
 */
static void apply_position(lv_obj_t *obj, ui_item_kind_t kind, ui_align_t align,
                           int32_t x, int32_t y) {
    if (kind != UI_ITEM_KIND_TEXT) {
        lv_obj_set_pos(obj, x, y);
        return;
    }

    switch (align) {
        case UI_ALIGN_CENTER:
            lv_obj_align(obj, LV_ALIGN_TOP_MID, x - BOARD_LCD_WIDTH / 2, y);
            break;
        case UI_ALIGN_RIGHT:
            lv_obj_align(obj, LV_ALIGN_TOP_RIGHT, x - BOARD_LCD_WIDTH, y);
            break;
        case UI_ALIGN_LEFT:
        default:
            lv_obj_set_pos(obj, x, y);
            break;
    }
}

static ui_layer_entry_t *find_layer(ui_layer_handle_t layer) {
    if (layer == NULL) {
        return NULL;
    }
    for (int i = 0; i < UI_DRAW_MAX_LAYERS; i++) {
        if (s_layers[i].obj == (lv_obj_t *)layer) {
            return &s_layers[i];
        }
    }
    return NULL;
}

/**
 * @brief 释放某个画布名下所有像素层缓冲区
 *
 * @details
 * 传入参数：
 *   - canvas: [in] 画布句柄；为 NULL 时释放全部
 *   - delete_obj: [in] 是否连 LVGL 对象一起删除（画布自身要销毁时传 false，
 *                 否则会重复删除已经随画布消失的对象）
 * 做哪些处理：逐个释放 PSRAM 缓冲区并清空表项。
 * 返回哪些值：无
 */
static void release_layers(ui_canvas_handle_t canvas, bool delete_obj) {
    for (int i = 0; i < UI_DRAW_MAX_LAYERS; i++) {
        if (s_layers[i].obj == NULL) {
            continue;
        }
        if (canvas != NULL && s_layers[i].canvas != canvas) {
            continue;
        }
        if (delete_obj) {
            lv_obj_delete(s_layers[i].obj);
        }
        heap_caps_free(s_layers[i].pixels);
        s_layers[i].obj = NULL;
        s_layers[i].pixels = NULL;
        s_layers[i].canvas = NULL;
    }
}

/**
 * @brief 删除某个画布下的全部 LVGL 子对象
 *
 * @details
 * 传入参数：
 *   - canvas: [in] 画布句柄
 * 做哪些处理：从后往前删除子对象（LVGL 删除父对象会连带子对象），
 *            再清空登记表中属于该画布的条目。
 * 返回哪些值：无
 */
static void delete_children(ui_canvas_handle_t canvas) {
    lv_obj_t *root = (lv_obj_t *)canvas;
    while (lv_obj_get_child_count(root) > 0) {
        lv_obj_t *child = lv_obj_get_child(root, -1);
        if (child == NULL) {
            break;
        }
        lv_obj_delete(child);
    }
    for (int i = 0; i < UI_DRAW_MAX_ITEMS; i++) {
        if (s_items[i].obj != NULL && s_items[i].canvas == canvas) {
            unregister_item(&s_items[i]);
        }
    }
}

/* ---- 对外接口 ---- */

esp_err_t ui_draw_reset(ui_canvas_handle_t canvas) {
    if (canvas == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    /* 先释放外部缓冲区，再删对象：反过来会先删掉 canvas 对象，
       缓冲区指针就再也追踪不到了。 */
    release_layers(canvas, false);
    delete_children(canvas);
    return ESP_OK;
}

ui_item_handle_t ui_draw_rect(ui_canvas_handle_t canvas, const ui_rect_t *r) {
    if (canvas == NULL || r == NULL) {
        return NULL;
    }

    lv_obj_t *obj = lv_obj_create((lv_obj_t *)canvas);
    if (obj == NULL) {
        ESP_LOGE(TAG, "创建矩形对象失败");
        return NULL;
    }

    lv_obj_remove_style_all(obj);
    apply_position(obj, UI_ITEM_KIND_RECT, UI_ALIGN_LEFT, r->x, r->y);
    lv_obj_set_size(obj, r->w, r->h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(r->color), 0);
    lv_obj_set_style_bg_opa(obj, (lv_opa_t)r->opacity, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, r->radius, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_scrollable(obj, false);

    register_item(obj, canvas, UI_ITEM_KIND_RECT, UI_ALIGN_LEFT);
    return (ui_item_handle_t)obj;
}

esp_err_t ui_draw_rect_update(ui_item_handle_t item, const ui_rect_t *r) {
    if (item == NULL || r == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ui_item_entry_t *entry = find_item(item);
    if (entry == NULL || entry->kind != UI_ITEM_KIND_RECT) {
        return ESP_ERR_INVALID_STATE;
    }

    lv_obj_t *obj = (lv_obj_t *)item;
    lv_obj_set_pos(obj, r->x, r->y);
    lv_obj_set_size(obj, r->w, r->h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(r->color), 0);
    lv_obj_set_style_bg_opa(obj, (lv_opa_t)r->opacity, 0);
    lv_obj_set_style_radius(obj, r->radius, 0);
    return ESP_OK;
}

ui_item_handle_t ui_draw_text(ui_canvas_handle_t canvas, const ui_text_t *t, const char *text) {
    if (canvas == NULL || t == NULL || text == NULL) {
        return NULL;
    }

    lv_obj_t *label = lv_label_create((lv_obj_t *)canvas);
    if (label == NULL) {
        ESP_LOGE(TAG, "创建文本对象失败");
        return NULL;
    }

    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font_of(t->font), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(t->color), 0);
    lv_obj_set_style_pad_all(label, 0, 0);

    /* 用 align 定位而不是直接 set_pos：标签宽度是自动的，只有相对父对象
       对齐才能让 CENTER / RIGHT 真正以文字边缘为准。 */
    apply_position(label, UI_ITEM_KIND_TEXT, t->align, t->x, t->y);

    register_item(label, canvas, UI_ITEM_KIND_TEXT, t->align);
    return (ui_item_handle_t)label;
}

esp_err_t ui_draw_move(ui_item_handle_t item, int32_t x, int32_t y) {
    if (item == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ui_item_entry_t *entry = find_item(item);
    if (entry == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    apply_position((lv_obj_t *)item, entry->kind, entry->align, x, y);
    return ESP_OK;
}

esp_err_t ui_draw_text_update(ui_item_handle_t item, const char *text) {
    if (item == NULL || text == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ui_item_entry_t *entry = find_item(item);
    if (entry == NULL || entry->kind != UI_ITEM_KIND_TEXT) {
        return ESP_ERR_INVALID_STATE;
    }
    lv_label_set_text((lv_obj_t *)item, text);
    return ESP_OK;
}

esp_err_t ui_draw_set_visible(ui_item_handle_t item, bool visible) {
    if (item == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (find_item(item) == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* 用专用 setter：lv_obj_add_flag/remove_flag 在 9.6 已被标记为弃用。 */
    lv_obj_set_hidden((lv_obj_t *)item, !visible);
    return ESP_OK;
}

esp_err_t ui_draw_delete(ui_item_handle_t item) {
    if (item == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ui_item_entry_t *entry = find_item(item);
    if (entry == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    /* 本模块创建的对象都是叶子节点，删除父对象只会删它自己。 */
    lv_obj_delete((lv_obj_t *)item);
    unregister_item(entry);
    return ESP_OK;
}

ui_layer_handle_t ui_draw_create_layer(ui_canvas_handle_t canvas, int32_t w, int32_t h,
                                       uint16_t **out_pixels) {
    if (canvas == NULL || out_pixels == NULL || w <= 0 || h <= 0) {
        return NULL;
    }
    *out_pixels = NULL;

    int slot = -1;
    for (int i = 0; i < UI_DRAW_MAX_LAYERS; i++) {
        if (s_layers[i].obj == NULL) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        ESP_LOGE(TAG, "像素层已达上限 %d", UI_DRAW_MAX_LAYERS);
        return NULL;
    }

    size_t bytes = (size_t)w * (size_t)h * sizeof(uint16_t);
    /* 64 字节对齐：LVGL 的绘制缓冲对对齐有要求，未对齐在部分路径上会走慢速拷贝。 */
    uint16_t *pixels = (uint16_t *)heap_caps_aligned_alloc(64, bytes,
                                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (pixels == NULL) {
        ESP_LOGE(TAG, "像素层缓冲区分配失败（%u 字节，PSRAM）", (unsigned)bytes);
        return NULL;
    }
    memset(pixels, 0, bytes);

    lv_obj_t *obj = lv_canvas_create((lv_obj_t *)canvas);
    if (obj == NULL) {
        ESP_LOGE(TAG, "创建像素层对象失败");
        heap_caps_free(pixels);
        return NULL;
    }
    lv_canvas_set_buffer(obj, pixels, w, h, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(obj, 0, 0);

    s_layers[slot].obj = obj;
    s_layers[slot].pixels = pixels;
    s_layers[slot].canvas = canvas;

    *out_pixels = pixels;
    ESP_LOGI(TAG, "已创建像素层 %dx%d（%u 字节 PSRAM）", (int)w, (int)h, (unsigned)bytes);
    return (ui_layer_handle_t)obj;
}

esp_err_t ui_draw_layer_flush(ui_layer_handle_t layer) {
    if (layer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (find_layer(layer) == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    lv_obj_invalidate((lv_obj_t *)layer);
    return ESP_OK;
}

esp_err_t ui_draw_layer_destroy(ui_layer_handle_t layer) {
    if (layer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ui_layer_entry_t *entry = find_layer(layer);
    if (entry == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    lv_obj_delete((lv_obj_t *)layer);
    heap_caps_free(entry->pixels);
    entry->obj = NULL;
    entry->pixels = NULL;
    entry->canvas = NULL;
    return ESP_OK;
}

void ui_draw_canvas_cleanup(ui_canvas_handle_t canvas) {
    if (canvas == NULL) {
        return;
    }
    /* 画布对象即将被 UIService 删除，这里只释放本模块自己分配的外部缓冲区，
       并把登记项清掉，避免留下悬空指针。 */
    release_layers(canvas, false);
    for (int i = 0; i < UI_DRAW_MAX_ITEMS; i++) {
        if (s_items[i].obj != NULL && s_items[i].canvas == canvas) {
            unregister_item(&s_items[i]);
        }
    }
}
