/**
 * @file ui_draw.h
 * @brief 业务 App 可用的最小绘制原语（矩形 / 文本 / 像素帧层）
 *
 * @details
 * 这是 UIService 之上的一层薄包装：**只有本组件内部调用 lv_***，App 层
 * 通过这里以坐标与颜色描述界面，因此依然满足"App 不得包含 lvgl.h"的约束。
 *
 * ## 使用契约（重要）
 *
 * AppManager 每帧调用 App::draw()。原语是**保留模式**的：每次调用都会创建
 * 一个真实的图形对象，重复创建/销毁会持续消耗堆内存。因此：
 *
 * - 静态内容（按钮、标题、列表）在 init() 里建一次，之后只在状态变化时
 *   ui_draw_reset() 后重建；
 * - 每帧都在变的内容（钟面数字、进度条长度）用返回的句柄调用
 *   ui_draw_text_update() / ui_draw_rect_update() 就地更新；
 * - 大面积逐像素动画（尘埃、波形）用 ui_draw_create_layer() 建一次 16 位
 *   像素层，之后每帧改缓冲区并 ui_draw_layer_flush()。
 *
 * 所有函数都与 LVGL 一样**只能在主任务调用**（ui_service_update() 路径上）。
 */

#ifndef UI_DRAW_H
#define UI_DRAW_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "services/UIService.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 可用字号（对应 sdkconfig 里已启用的 Montserrat 尺寸）
 */
typedef enum {
    UI_FONT_SMALL = 0,  /**< 14 px，用于次要说明 */
    UI_FONT_BODY,       /**< 24 px，用于列表与常规文本 */
    UI_FONT_TITLE,      /**< 28 px，用于页面标题 */
    UI_FONT_HUGE,       /**< 48 px，用于钟面时间等主角数字 */
} ui_font_t;

/**
 * @brief 横向对齐方式；决定 ui_text_t 里 x 的含义
 */
typedef enum {
    UI_ALIGN_LEFT = 0,  /**< x 为文本左边缘 */
    UI_ALIGN_CENTER,    /**< x 为文本水平中心 */
    UI_ALIGN_RIGHT,     /**< x 为文本右边缘 */
} ui_align_t;

/**
 * @brief 图形对象句柄；用于就地更新，不透明类型
 */
typedef void *ui_item_handle_t;

/**
 * @brief 像素层句柄；用于逐像素动画，不透明类型
 */
typedef void *ui_layer_handle_t;

/**
 * @brief 矩形描述
 *
 * @details radius >= h/2 且 w == h 时就是一个圆。
 */
typedef struct {
    int32_t  x;        /**< 左上角 X */
    int32_t  y;        /**< 左上角 Y */
    int32_t  w;        /**< 宽（像素） */
    int32_t  h;        /**< 高（像素） */
    int32_t  radius;   /**< 圆角半径（像素），0 表示直角 */
    uint32_t color;    /**< 0xRRGGBB */
    uint8_t  opacity;  /**< 0（全透明）～ 255（不透明），常用 LV_OPA_COVER=255 */
} ui_rect_t;

/**
 * @brief 文本描述
 */
typedef struct {
    int32_t    x;       /**< 横向锚点，含义由 align 决定 */
    int32_t    y;       /**< 文本顶部 Y */
    ui_font_t  font;
    ui_align_t align;
    uint32_t   color;   /**< 0xRRGGBB */
} ui_text_t;

/**
 * @brief 删除画布下的全部子对象，并释放该画布创建的像素层缓冲区
 *
 * @details
 * 传入参数：
 *   - canvas: [in] App 画布句柄
 * 做哪些处理：销毁该画布的所有子对象；属于该画布的像素层缓冲区一并释放
 *            （LVGL 只删对象，不会释放调用方传入的外部缓冲区）。
 * 返回哪些值：
 *   - ESP_OK: 清空成功
 *   - ESP_ERR_INVALID_ARG: 句柄为空
 */
esp_err_t ui_draw_reset(ui_canvas_handle_t canvas);

/**
 * @brief 创建一个矩形（或圆角矩形/圆）
 *
 * @details
 * 传入参数：
 *   - canvas: [in] App 画布句柄
 *   - r: [in] 矩形描述
 * 做哪些处理：在画布上创建一个无边框、无内边距、不可滚动的矩形对象。
 * 返回哪些值：
 *   - 非 NULL: 对象句柄，可用于 ui_draw_rect_update() / ui_draw_delete()
 *   - NULL: 参数无效或内存不足
 */
ui_item_handle_t ui_draw_rect(ui_canvas_handle_t canvas, const ui_rect_t *r);

/**
 * @brief 就地更新矩形的几何与颜色
 *
 * @details
 * 传入参数：
 *   - item: [in] ui_draw_rect() 返回的句柄
 *   - r: [in] 新的矩形描述
 * 做哪些处理：只改属性，不销毁重建对象。
 * 返回哪些值：
 *   - ESP_OK: 更新成功
 *   - ESP_ERR_INVALID_ARG: 句柄为空
 *   - ESP_ERR_INVALID_STATE: 句柄对应对象已被销毁
 */
esp_err_t ui_draw_rect_update(ui_item_handle_t item, const ui_rect_t *r);

/**
 * @brief 创建一段文本
 *
 * @details
 * 传入参数：
 *   - canvas: [in] App 画布句柄
 *   - t: [in] 文本样式与锚点
 *   - text: [in] UTF-8 文本（仅 ASCII 与拉丁字符有字形；中文无字形，会显示为空白）
 * 做哪些处理：创建一个标签对象；文本按 align 相对画布宽度定位。
 * 返回哪些值：
 *   - 非 NULL: 对象句柄
 *   - NULL: 参数无效或内存不足
 */
ui_item_handle_t ui_draw_text(ui_canvas_handle_t canvas, const ui_text_t *t, const char *text);

/**
 * @brief 就地更新文本内容
 *
 * @details
 * 传入参数：
 *   - item: [in] ui_draw_text() 返回的句柄
 *   - text: [in] 新文本
 * 做哪些处理：只改文字内容；样式与锚点不变。
 * 返回哪些值：
 *   - ESP_OK: 更新成功
 *   - ESP_ERR_INVALID_ARG: 句柄或文本为空
 *   - ESP_ERR_INVALID_STATE: 句柄对应对象已被销毁
 */
esp_err_t ui_draw_text_update(ui_item_handle_t item, const char *text);

/**
 * @brief 就地移动一个对象（不改内容、不重建对象）
 *
 * @details
 * 传入参数：
 *   - item: [in] ui_draw_rect() / ui_draw_text() 返回的句柄
 *   - x / y: [in] 新位置，语义与创建时一致（文本按创建时的 align 解释 x）
 * 做哪些处理：只改坐标。滚轮与滚动列表每帧靠它重排可见行——
 *            反复创建/删除标签会持续消耗堆内存，而 set_text + move 不会。
 * 返回哪些值：
 *   - ESP_OK: 移动成功
 *   - ESP_ERR_INVALID_ARG: 句柄为空
 *   - ESP_ERR_INVALID_STATE: 句柄对应对象已被销毁
 */
esp_err_t ui_draw_move(ui_item_handle_t item, int32_t x, int32_t y);

/**
 * @brief 设置对象可见性
 *
 * @details
 * 传入参数：
 *   - item: [in] 对象句柄
 *   - visible: [in] true 显示，false 隐藏
 * 做哪些处理：隐藏的对象不参与渲染，但仍占用内存。
 * 返回哪些值：
 *   - ESP_OK: 设置成功
 *   - ESP_ERR_INVALID_ARG: 句柄为空
 *   - ESP_ERR_INVALID_STATE: 对象已被销毁
 */
esp_err_t ui_draw_set_visible(ui_item_handle_t item, bool visible);

/**
 * @brief 删除单个对象
 *
 * @details
 * 传入参数：
 *   - item: [in] 对象句柄
 * 做哪些处理：销毁对象；句柄随即失效，重复删除返回 ESP_ERR_INVALID_STATE。
 * 返回哪些值：
 *   - ESP_OK: 删除成功
 *   - ESP_ERR_INVALID_ARG: 句柄为空
 *   - ESP_ERR_INVALID_STATE: 对象已被销毁
 */
esp_err_t ui_draw_delete(ui_item_handle_t item);

/**
 * @brief 创建一块 16 位像素层（用于逐像素动画）
 *
 * @details
 * 传入参数：
 *   - canvas: [in] App 画布句柄
 *   - w: [in] 层宽（像素）
 *   - h: [in] 层高（像素）
 *   - out_pixels: [out] 返回可直接写入的 RGB565 缓冲区（PSRAM，w*h*2 字节）
 * 做哪些处理：在 PSRAM 里分配一块按 64 字节对齐的 RGB565 缓冲区，创建一个
 *            覆盖它的 LVGL 画布对象。缓冲区内容由调用方负责填充，
 *            每次填充完调用 ui_draw_layer_flush() 让 LVGL 重绘该层。
 * 返回哪些值：
 *   - 非 NULL: 像素层句柄
 *   - NULL: 参数无效、内存不足或对象创建失败
 * @note 像素格式为 RGB565，本工程的 LV_COLOR_DEPTH 为 16，与显示缓冲一致。
 */
ui_layer_handle_t ui_draw_create_layer(ui_canvas_handle_t canvas, int32_t w, int32_t h,
                                       uint16_t **out_pixels);

/**
 * @brief 把像素层的缓冲区内容刷新到屏幕
 *
 * @details
 * 传入参数：
 *   - layer: [in] ui_draw_create_layer() 返回的句柄
 * 做哪些处理：标记该层为脏区域，由 LVGL 在本次 tick 内重绘。
 * 返回哪些值：
 *   - ESP_OK: 刷新请求已提交
 *   - ESP_ERR_INVALID_ARG: 句柄为空
 *   - ESP_ERR_INVALID_STATE: 层已被销毁
 */
esp_err_t ui_draw_layer_flush(ui_layer_handle_t layer);

/**
 * @brief 销毁像素层并释放其缓冲区
 *
 * @details
 * 传入参数：
 *   - layer: [in] 像素层句柄
 * 做哪些处理：删除 LVGL 对象并释放 PSRAM 缓冲区。
 * 返回哪些值：
 *   - ESP_OK: 销毁成功
 *   - ESP_ERR_INVALID_ARG: 句柄为空
 *   - ESP_ERR_INVALID_STATE: 层已被销毁
 */
esp_err_t ui_draw_layer_destroy(ui_layer_handle_t layer);

/**
 * @brief 释放某个画布名下所有像素层的缓冲区（供画布销毁时调用）
 *
 * @details
 * 传入参数：
 *   - canvas: [in] 即将被销毁的画布句柄
 * 做哪些处理：只释放本模块记录的缓冲区与句柄表项；LVGL 对象由调用方随画布
 *            一起删除，这里不重复删除。
 * 返回哪些值：无
 * @note 仅供 UIService 内部在销毁画布时调用，App 层不需要关心。
 */
void ui_draw_canvas_cleanup(ui_canvas_handle_t canvas);

#ifdef __cplusplus
}
#endif

#endif // UI_DRAW_H
