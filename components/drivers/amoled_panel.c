/**
 * @file amoled_panel.c
 * @brief AMOLED 面板（CO5300 / SH8601 兼容）QSPI 显示驱动实现
 *
 * @details
 * 面板走 4 线 QSPI，控制器初始化命令取自厂商 ESP-IDF 示例
 * （waveshareteam/ESP32-S3-Touch-AMOLED-1.8，examples/esp-idf/13_display_colorbar）。
 * 厂商示例对原始版（SH8601）与 V2 版（CO5300）统一使用 CO5300 驱动，
 * 两版只在面板横向偏移上不同，因此这里也用同一套驱动并按触摸芯片区分版本。
 */

#include "amoled_panel.h"
#include "board_config.h"
#include "board.h"
#include "esp_log.h"
#include "esp_check.h"
#include "driver/spi_master.h"
#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_co5300.h"

static const char *TAG = "AMOLED_DRV";

/** 显示屏挂在哪条 SPI 总线上。SPI2 是通用的外设总线，SPI0/1 被 flash 占用。 */
#define LCD_HOST                SPI2_HOST

/** 单笔 SPI 事务的字节上限。
 *
 *  esp_lcd 按这个上限把一次整屏刷新拆成多笔事务（各笔之间保持 CS 有效，
 *  对面板仍是一次完整刷新）。不能设成整屏字节数：ESP32-S3 的 GPSPI DMA
 *  访问不到 PSRAM —— 内部 `spi_master.c` 会为 tx_buffer 在内部 RAM 里
 *  分配一块同样大小的临时 DMA 缓冲再 memcpy。整屏是 329728 字节，
 *  这要求内部 RAM 里有一块连续的 322 KB 空闲区间；BLE 初始化吃掉内部
 *  RAM 之后这块就分配不出来，每笔传输都返回 ESP_ERR_NO_MEM
 *  （现象是屏一直黑、日志刷 `整屏传输失败: ESP_ERR_NO_MEM`）。
 *  实测 BLE 上线后内部 DMA 最大空闲块只剩 31 KB（低于 32 KB 一个块），
 *  所以这里取 16 KB，留一倍余量；整屏 21 笔事务的开销可以接受。 */
#define LCD_MAX_TRANSFER_BYTES  (16 * 1024)

/** 控制器亮度命令，参数 1 字节，取值 0x00-0xFF。 */
#define LCD_CMD_BRIGHTNESS      0x51

/** QSPI 模式下命令帧的高 8 位：0x02 = 写命令。 */
#define LCD_OPCODE_WRITE_CMD    (0x02u << 24)

/** V2 板的触摸控制器 CST820 的 I2C 地址；原始板 FT3168 在 0x38。 */
#define TOUCH_ADDR_V2           0x15

/** V2 板面板横向偏移；不补的话画面整体左移 16 像素。 */
#define V2_PANEL_X_GAP          0x10

/** 厂商初始化序列，逐条照抄官方示例。 */
static const co5300_lcd_init_cmd_t s_lcd_init_cmds[] = {
    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x00, 0x01, 0x6F}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xBF}, 4, 0},
    {0x11, NULL, 0, 100},
    {0x29, NULL, 0, 0},
};

static esp_lcd_panel_handle_t    s_panel;   /**< 面板句柄，未初始化为 NULL */
static esp_lcd_panel_io_handle_t s_io;      /**< 面板 IO 句柄，未初始化为 NULL */
static bool                      s_ready;   /**< 初始化是否已完成 */
static uint8_t                   s_brightness = 80; /**< 熄屏前的亮度，唤醒时恢复 */

/**
 * @brief 探测面板版本（原始版 / V2）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：在板级 I2C 总线上探测 RTC 之外的触摸控制器地址。
 *            V2 的 CST820 在 0x15，原始版的 FT3168 在 0x38。
 * 返回哪些值：
 *   - true: V2 板
 *   - false: 原始板，或总线不可用（按原始板处理，偏移为 0）
 */
static bool panel_is_v2(void) {
    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (bus == NULL) {
        ESP_LOGW(TAG, "I2C 总线不可用，无法区分面板版本，按原始板处理");
        return false;
    }

    bool is_v2 = (i2c_master_probe(bus, TOUCH_ADDR_V2, 50) == ESP_OK);
    ESP_LOGI(TAG, "面板版本：%s", is_v2 ? "V2（CO5300 + CST820）" : "原始版（CST/FT 系列触摸）");
    return is_v2;
}

/**
 * @brief 初始化 AMOLED QSPI 显示屏
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 初始化 SPI2 总线的 4 条数据线与时钟；
 *   2. 建立 esp_lcd 面板 IO（QSPI 帧格式：32 位命令 + 8 位参数）；
 *   3. 用 esp_lcd_co5300 组件与厂商序列创建面板，执行复位、初始化、点亮；
 *   4. 按版本补横向偏移，并设置初始亮度。
 * 返回哪些值：
 *   - ESP_OK: 屏端初始化成功
 *   - 其它: SPI 总线、面板 IO 或面板驱动返回的错误码
 */
esp_err_t amoled_panel_init(void) {
    if (s_ready) {
        return ESP_OK;
    }

    ESP_LOGI(TAG, "AMOLED 初始化（QSPI %dx%d，CS=%d SCLK=%d D0..D3=%d/%d/%d/%d）",
             BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT,
             BOARD_LCD_CS_PIN, BOARD_LCD_PCLK_PIN,
             BOARD_LCD_DATA0_PIN, BOARD_LCD_DATA1_PIN,
             BOARD_LCD_DATA2_PIN, BOARD_LCD_DATA3_PIN);

    const spi_bus_config_t bus_config = CO5300_PANEL_BUS_QSPI_CONFIG(
        BOARD_LCD_PCLK_PIN,
        BOARD_LCD_DATA0_PIN, BOARD_LCD_DATA1_PIN,
        BOARD_LCD_DATA2_PIN, BOARD_LCD_DATA3_PIN,
        LCD_MAX_TRANSFER_BYTES);
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO),
                        TAG, "QSPI 总线初始化失败");

    /* 队列深度取 1：amoled_panel_fill() 复用同一行缓冲，必须等上一笔 DMA
       真正完成才能改写它。深度大于 1 时驱动会把队列塞满并直接返回，
       行缓冲就会被提前覆盖，屏幕出现斜纹。 */
    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num       = BOARD_LCD_CS_PIN,
        .dc_gpio_num       = -1,
        .spi_mode          = 0,
        .pclk_hz           = 80 * 1000 * 1000,
        .trans_queue_depth = 1,
        .lcd_cmd_bits      = 32,
        .lcd_param_bits    = 8,
        .flags = {
            .quad_mode = true,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST,
                                                 &io_config, &s_io),
                        TAG, "面板 IO 创建失败");

    const co5300_vendor_config_t vendor_config = {
        .init_cmds      = s_lcd_init_cmds,
        .init_cmds_size = sizeof(s_lcd_init_cmds) / sizeof(s_lcd_init_cmds[0]),
        .flags = {
            .use_qspi_interface = 1,
        },
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = BOARD_LCD_RST_PIN,
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .vendor_config  = (void *)&vendor_config,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_co5300(s_io, &panel_config, &s_panel),
                        TAG, "CO5300 面板创建失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "面板复位失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "面板初始化失败");

    const bool is_v2 = panel_is_v2();
    ESP_RETURN_ON_ERROR(esp_lcd_panel_set_gap(s_panel, is_v2 ? V2_PANEL_X_GAP : 0, 0),
                        TAG, "面板偏移设置失败");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true), TAG, "点亮面板失败");

    s_ready = true;
    ESP_LOGI(TAG, "AMOLED 面板已点亮");
    return amoled_panel_set_brightness(80);
}

/**
 * @brief 通过 QSPI DMA 传送帧缓存区数据到 AMOLED
 *
 * @details
 * 传入参数：
 *   - area: [in] 目标刷屏矩形坐标区域指针（x2 / y2 为闭区间）
 *   - color_map: [in] RGB565 像素内存指针，须已按 SPI 发送序做字节交换
 * 做哪些处理：校验区域合法性后交给 esp_lcd 发送列/页地址与像素数据。
 *            控制器要求四条边界都是偶数，否则直接拒绝而不是画出错位图像。
 * 返回哪些值：
 *   - ESP_OK: 数据传送完成
 *   - ESP_ERR_INVALID_STATE: 面板尚未初始化
 *   - ESP_ERR_INVALID_ARG: 指针为空、区域非法或边界非偶数
 */
esp_err_t amoled_panel_flush_area(const display_area_t *area, const uint16_t *color_map) {
    if (!s_ready || area == NULL || color_map == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (area->x2 < area->x1 || area->y2 < area->y1) {
        return ESP_ERR_INVALID_ARG;
    }
    if (((area->x1 | area->y1 | (area->x2 + 1) | (area->y2 + 1)) & 1u) != 0) {
        ESP_LOGE(TAG, "面板要求刷新区域边界为偶数：[%u,%u]-[%u,%u]",
                 area->x1, area->y1, area->x2, area->y2);
        return ESP_ERR_INVALID_ARG;
    }
    return esp_lcd_panel_draw_bitmap(s_panel,
                                     area->x1, area->y1,
                                     area->x2 + 1, area->y2 + 1,
                                     color_map);
}

/**
 * @brief 用单一颜色填满整屏
 *
 * @details
 * 传入参数：
 *   - color: [in] RGB565 颜色值
 * 做哪些处理：逐行生成经字节交换的像素并推给面板。不分配整屏帧缓冲——
 *            本工程未启用 PSRAM，368×448×2 字节约 322 KB，内部 RAM 放不下。
 * 返回哪些值：
 *   - ESP_OK: 整屏填充完成
 *   - ESP_ERR_INVALID_STATE: 面板尚未初始化
 *   - 其它: 底层 DMA 传送返回的错误码
 */
esp_err_t amoled_panel_fill(uint16_t color) {
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    /* SPI 按字节发送，RGB565 是 16 位量，不交换字节会得到 BGR 顺序
       （甚至完全错色）。厂商示例在写缓冲时逐像素调用同一个宏。 */
    const uint16_t swapped = (uint16_t)SPI_SWAP_DATA_TX(color, 16);

    static uint16_t s_line[BOARD_LCD_WIDTH];
    for (int x = 0; x < BOARD_LCD_WIDTH; x++) {
        s_line[x] = swapped;
    }

    for (int y = 0; y < BOARD_LCD_HEIGHT; y++) {
        esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, 0, y,
                                                  BOARD_LCD_WIDTH, y + 1, s_line);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

/**
 * @brief 设置屏幕亮度
 *
 * @details
 * 传入参数：
 *   - brightness: [in] 亮度百分比 (0 - 100)，超过 100 按 100 处理
 * 做哪些处理：换算成 0x00-0xFF 后发送控制器亮度命令。
 * 返回哪些值：
 *   - ESP_OK: 修改成功
 *   - ESP_ERR_INVALID_STATE: 面板尚未初始化
 *   - 其它: 命令发送失败的错误码
 */
esp_err_t amoled_panel_set_brightness(uint8_t brightness) {
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (brightness > 100) {
        brightness = 100;
    }

    uint8_t level = (uint8_t)((uint16_t)brightness * 255u / 100u);
    uint32_t cmd  = LCD_OPCODE_WRITE_CMD | (LCD_CMD_BRIGHTNESS << 8);

    esp_err_t err = esp_lcd_panel_io_tx_param(s_io, (int)cmd, &level, 1);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "亮度设置失败: %s", esp_err_to_name(err));
        return err;
    }
    /* 熄屏时会写 0，但恢复亮度需要记住最后一次非零值。 */
    if (brightness > 0) {
        s_brightness = brightness;
    }
    ESP_LOGD(TAG, "亮度已设为 %u%%（0x%02X）", brightness, level);
    return ESP_OK;
}

esp_err_t amoled_panel_set_power(bool on) {
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    if (on) {
        /* esp_lcd_panel_disp_sleep(false) 内部发 0x11 并等待面板电源稳定
           （CO5300_SLEEP_SETTLE_TIME_MS），再恢复亮度。 */
        ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_sleep(s_panel, false),
                            TAG, "面板 sleep out 失败");
        ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, true),
                            TAG, "点亮面板失败");
        return amoled_panel_set_brightness(s_brightness);
    }

    /* 关屏不动 DCDC1：触摸控制器与 TCA9554 还要靠 VCC3V3 工作，
       否则深睡时触摸唤醒源会一起断电。 */
    (void)amoled_panel_set_brightness(0);
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(s_panel, false),
                        TAG, "关闭面板显示失败");
    return esp_lcd_panel_disp_sleep(s_panel, true);
}
