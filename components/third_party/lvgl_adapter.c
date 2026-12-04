/**
 * @file lvgl_adapter.c
 * @brief LVGL 图形引擎适配器实现
 *
 * @details
 * 本文件是工程里少数允许出现 lv_* 的地方之一（另一处是 UIService 的
 * ui_prompt.c，且同样只在主任务的 ui_service_update() 路径上被调用）。
 *
 * 刷新方式选的是**整屏刷新**（LV_DISPLAY_RENDER_MODE_FULL）而不是局部刷新：
 * 面板控制器要求刷新区域四条边都是偶数，局部刷新的区域不保证这一点；
 * 整屏刷新每次都是 (0,0)-(W,H)，天然满足。代价是每帧多渲染一些像素，
 * 对一块 368×448 的静态界面完全可以接受，换来的是不需要在驱动里做坐标补偿。
 */

#include "lvgl_adapter.h"
#include "hal_layer/display_hal.h"
#include "hal_layer/touch_hal.h"
#include "board_config.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "lvgl.h"
#include <string.h>

static const char *TAG = "LVGL_ADAPTER";

/** 局部渲染缓冲：宽度 × 40 行（双缓冲）。
 *  渲染按脏区域走，传输仍然是整屏——面板不接受任意小窗口（会出毛边），
 *  但我们没必要每帧重新渲染整屏。 */
#define LVGL_FB_LINES   (BOARD_LCD_WIDTH * 40)
#define LVGL_FB_BYTES   (LVGL_FB_LINES * sizeof(uint16_t))
#define LVGL_FULL_BYTES (BOARD_LCD_WIDTH * BOARD_LCD_HEIGHT * sizeof(uint16_t))

static uint8_t          *s_fb1;     /**< PSRAM 局部渲染缓冲 1 */
static uint8_t          *s_fb2;     /**< PSRAM 局部渲染缓冲 2（双缓冲） */
static uint8_t          *s_fb_full; /**< PSRAM 整屏合成缓冲（每次整屏传输的来源） */
static volatile bool     s_full_dirty; /**< 整屏合成缓冲是否有未发送的更新 */
static uint32_t          s_flush_count;   /**< 整屏刷新统计窗口内的帧数 */
static uint64_t          s_flush_us_sum;  /**< 窗口内传输总耗时（微秒） */
static uint64_t          s_flush_us_max;  /**< 窗口内单帧最大耗时（微秒） */
static lv_display_t     *s_disp;    /**< LVGL 显示对象 */
static lv_indev_t       *s_indev;   /**< LVGL 输入设备（触摸） */
static bool              s_input_suppressed; /**< 唤醒那一次触摸是否已被吞掉 */

/**
 * @brief LVGL 时基回调
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回开机以来的毫秒数。
 * 返回哪些值：毫秒计数
 */
static uint32_t tick_get_cb(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/**
 * @brief 刷屏回调
 *
 * @details
 * 传入参数：
 *   - disp: [in] 显示对象
 *   - area: [in] 本次刷新的区域
 *   - px_map: [in] RGB565 像素数据
 * 做哪些处理：按 SPI 发送序做字节交换后交给 display_hal_flush()。
 *            面板控制器的数据线是 SPI，字节序与 LVGL 的 RGB565 相反，
 *            漏掉这一步会得到蓝红互换甚至花屏。
 * 返回哪些值：无
 */
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map) {
    const uint32_t w = (uint32_t)lv_area_get_width(area);
    const uint32_t h = (uint32_t)lv_area_get_height(area);

    lv_draw_rgb565_swap(px_map, w * h);

    /* 把这块区域拷进整屏合成缓冲。真正的面板传输在 lvgl_adapter_tick() 里
       一次性完成——面板只接受整屏窗口。 */
    for (uint32_t row = 0; row < h; row++) {
        uint8_t *dst = s_fb_full + (((uint32_t)area->y1 + row) * BOARD_LCD_WIDTH
                                    + (uint32_t)area->x1) * sizeof(uint16_t);
        memcpy(dst, px_map + row * w * sizeof(uint16_t), w * sizeof(uint16_t));
    }
    s_full_dirty = true;

    lv_display_flush_ready(disp);
}

/**
 * @brief LVGL 输入设备读取回调
 *
 * @details
 * 传入参数：
 *   - indev: [in] 输入设备
 *   - data: [out] 坐标与按压状态
 * 做哪些处理：只读 touch_hal 的缓存，不再访问 I2C。主任务的
 *            ui_input_poll() 每帧会先调用 touch_hal_read() 刷新一次缓存，
 *            手势识别与 LVGL 因此共用同一份读数。
 * 返回哪些值：无
 */
static void touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
    (void)indev;
    touch_point_t p;
    const bool touched = (touch_hal_last(&p) == ESP_OK);
    const bool pressed = touched && p.pressed;

    if (s_input_suppressed) {
        /* 这是点亮屏幕的那次触摸：只唤醒，不操作界面。
           手指真正松开后解除屏蔽，下一次触摸才生效。 */
        if (!pressed) {
            s_input_suppressed = false;
        }
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (pressed) {
        data->point.x = p.x;
        data->point.y = p.y;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

esp_err_t lvgl_adapter_init(void) {
    if (s_disp != NULL) {
        return ESP_OK;
    }

    lv_init();
    lv_tick_set_cb(tick_get_cb);

    s_fb1     = (uint8_t *)heap_caps_malloc(LVGL_FB_BYTES,  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_fb2     = (uint8_t *)heap_caps_malloc(LVGL_FB_BYTES,  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_fb_full = (uint8_t *)heap_caps_malloc(LVGL_FULL_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_fb1 == NULL || s_fb2 == NULL || s_fb_full == NULL) {
        ESP_LOGE(TAG, "绘制缓冲分配失败（局部 %u×2 + 整屏 %u 字节）",
                 (unsigned)LVGL_FB_BYTES, (unsigned)LVGL_FULL_BYTES);
        heap_caps_free(s_fb1);
        heap_caps_free(s_fb2);
        heap_caps_free(s_fb_full);
        s_fb1 = s_fb2 = s_fb_full = NULL;
        return ESP_ERR_NO_MEM;
    }
    memset(s_fb_full, 0, LVGL_FULL_BYTES);

    s_disp = lv_display_create(BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "LVGL 显示对象创建失败");
        heap_caps_free(s_fb1);
        heap_caps_free(s_fb2);
        heap_caps_free(s_fb_full);
        s_fb1 = s_fb2 = s_fb_full = NULL;
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_disp, s_fb1, s_fb2, LVGL_FB_BYTES, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);

    s_indev = lv_indev_create();
    if (s_indev == NULL) {
        ESP_LOGE(TAG, "LVGL 输入设备创建失败");
        return ESP_ERR_NO_MEM;
    }
    lv_indev_set_type(s_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(s_indev, touch_read_cb);

    /* ESP32-S3 的 GPSPI 不能直接从 PSRAM 取数：spi_master 会为每笔事务在内部 RAM
       里分配同样大小的临时 DMA 缓冲。这块空闲区间的大小就是刷屏能用的上限；
       若它小于 amoled_panel 的单笔传输上限（32 KB），整屏刷新会返回
       ESP_ERR_NO_MEM，屏幕一直黑。BLE 等会吃内部 RAM 的服务上线后要回看这行。 */
    ESP_LOGI(TAG, "内部 DMA 最大空闲块 %u 字节", (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));

    ESP_LOGI(TAG, "LVGL 就绪（%dx%d，局部渲染 + 整屏传输，合成缓冲 %u 字节）",
             BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT, (unsigned)LVGL_FULL_BYTES);
    return ESP_OK;
}

void lvgl_adapter_tick(void) {
    if (s_disp == NULL) {
        return;
    }

    lv_timer_handler();

    /* 本轮里只要有任何区域被更新，就整屏传一次（面板只认整屏窗口）。 */
    if (s_full_dirty) {
        s_full_dirty = false;
        const display_area_t full = {
            .x1 = 0,
            .y1 = 0,
            .x2 = BOARD_LCD_WIDTH - 1,
            .y2 = BOARD_LCD_HEIGHT - 1,
        };
        const int64_t flush_start_us = esp_timer_get_time();
        esp_err_t err = display_hal_flush(&full, (const uint16_t *)s_fb_full);
        const int64_t flush_us = esp_timer_get_time() - flush_start_us;
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "整屏传输失败: %s（DMA 最大空闲块 %u 字节，源指针 DMA 可达=%d）",
                     esp_err_to_name(err),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
                     (int)esp_ptr_dma_capable(s_fb_full));
        } else {
            /* 每 300 帧报一次耗时，用来判断"卡顿"是渲染/排布还是 SPI 传输。
               正常整屏约 10-20 ms；明显更大说明该调分块大小或减少重排。 */
            s_flush_count++;
            s_flush_us_sum += (uint64_t)flush_us;
            if (flush_us > s_flush_us_max) {
                s_flush_us_max = flush_us;
            }
            if (s_flush_count >= 300) {
                ESP_LOGI(TAG, "整屏刷新统计：%u 帧，平均 %llu µs，最大 %llu µs",
                         (unsigned)s_flush_count,
                         (unsigned long long)(s_flush_us_sum / s_flush_count),
                         (unsigned long long)s_flush_us_max);
                s_flush_count = 0;
                s_flush_us_sum = 0;
                s_flush_us_max = 0;
            }
        }
    }
}

void lvgl_adapter_suppress_input(bool suppress) {
    s_input_suppressed = suppress;
}

void lvgl_adapter_request_full_refresh(void) {
    s_full_dirty = true;
}
