/**
 * @file lvgl_adapter.c
 * @brief LVGL 图形引擎适配器实现
 * @details 负责将 LVGL 的刷屏回调绑定到 display_hal_flush()，
 *          分配 PSRAM 友好的双帧显示缓冲区。
 *          Phase 4 为适配器桩实现，Phase 4 接入 LVGL 源码后替换为真实调用。
 */

#include "lvgl_adapter.h"
#include "hal_layer/display_hal.h"
#include "board_config.h"
#include "esp_log.h"

static const char *TAG = "LVGL_ADAPTER";

/* ========================================================================= */
/*   注意：下列 lv_* 调用在 Phase 4 真正接入 LVGL 库后取消注释并替换       */
/* ========================================================================= */

/* LVGL 显示缓冲区大小：屏幕宽度 × 40 行，使用 PSRAM 分配                  */
#define LVGL_DRAW_BUF_LINES   40
#define LVGL_BUF_SIZE         (BOARD_LCD_WIDTH * LVGL_DRAW_BUF_LINES)

static uint16_t *s_lvgl_draw_buf1 = NULL;
static uint16_t *s_lvgl_draw_buf2 = NULL;

esp_err_t lvgl_adapter_init(void) {
    ESP_LOGI(TAG, "Initializing LVGL Adapter (Buf: %d×%d px)", BOARD_LCD_WIDTH, LVGL_DRAW_BUF_LINES);

    // 在 PSRAM 中分配双缓冲区
    // Phase 4 真实接入后替换为：heap_caps_malloc(LVGL_BUF_SIZE * sizeof(uint16_t), MALLOC_CAP_SPIRAM)
    s_lvgl_draw_buf1 = NULL; // LVGL Stub: 等待 LVGL 库接入
    s_lvgl_draw_buf2 = NULL;

    /*
     * 真实 LVGL 初始化代码预留（Phase 4 接入 LVGL 源码后启用）：
     *
     * lv_init();
     *
     * static lv_disp_draw_buf_t draw_buf;
     * lv_disp_draw_buf_init(&draw_buf, s_lvgl_draw_buf1, s_lvgl_draw_buf2, LVGL_BUF_SIZE);
     *
     * static lv_disp_drv_t disp_drv;
     * lv_disp_drv_init(&disp_drv);
     * disp_drv.hor_res = BOARD_LCD_WIDTH;
     * disp_drv.ver_res = BOARD_LCD_HEIGHT;
     * disp_drv.flush_cb = lvgl_flush_cb;  // 内部调用 display_hal_flush()
     * disp_drv.draw_buf = &draw_buf;
     * lv_disp_drv_register(&disp_drv);
     */

    ESP_LOGI(TAG, "LVGL Adapter initialized (Stub: awaiting LVGL library integration in Phase 4)");
    return ESP_OK;
}

void lvgl_adapter_tick(void) {
    /*
     * 真实 LVGL Tick 代码预留：
     * lv_tick_inc(10);
     * lv_timer_handler();
     */
}
