/**
 * @file touch_panel.c
 * @brief FT3168（FT5x06 兼容）触摸控制器驱动实现
 *
 * @details
 * 触摸芯片挂在板级 I2C 总线上，地址 0x38，中断脚 GPIO21。
 * 读数采用**轮询**而不是中断：按下时 INT 会拉低，但松手时不会产生新事件，
 * 只靠中断无法可靠地得知"已经松开"。轮询一帧约 20 ms，代价可以接受。
 */

#include "touch_panel.h"
#include "board.h"
#include "board_config.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_ft5x06.h"

static const char *TAG = "TOUCH_DRV";

/** 触摸控制器 I2C 速率：芯片支持 10k-400k，取上限 */
#define TOUCH_I2C_SPEED_HZ  400000

/** 判定"真的松手"的静默时长。
 *
 * FT5x06 的 INT 是**按报告脉冲**拉低的：手指持续按住时，控制器只在每个
 * 扫描周期（约 10-20 ms）拉低一次，读走数据后 INT 就回高。若把 INT 高
 * 直接当成"已松开"，100 Hz 轮询就会在一根手指按住期间反复产生
 * 按下/松开，应用层看到的是连续短按——长按永远攒不满 2 秒，轻点界面
 * 还会疯狂切换状态。因此 INT 高只代表"这一拍没有新数据"，必须连续
 * 这么静默超过本阈值才算松手。 */
#define TOUCH_RELEASE_TIMEOUT_US  (120 * 1000)

static esp_lcd_touch_handle_t s_touch;   /**< 触摸句柄，未初始化为 NULL */

/* 锁存状态：pressed 由"最近一次有效触摸数据"维持，到超时才掉落。
   只在主任务访问。 */
static bool    s_down;
static int32_t s_x;
static int32_t s_y;
static int64_t s_last_point_us;

esp_err_t touch_panel_init(void) {
    if (s_touch != NULL) {
        return ESP_OK;
    }

    s_down = false;
    s_x = 0;
    s_y = 0;
    s_last_point_us = 0;

    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "板级 I2C 总线尚未创建");
        return ESP_ERR_INVALID_STATE;
    }

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_i2c_config_t io_config = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
    io_config.scl_speed_hz = TOUCH_I2C_SPEED_HZ;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(bus, &io_config, &io),
                        TAG, "触摸面板 IO 创建失败");

    const esp_lcd_touch_config_t touch_config = {
        .x_max        = BOARD_LCD_WIDTH,
        .y_max        = BOARD_LCD_HEIGHT,
        .rst_gpio_num = -1,                     /* 复位由 TCA9554 控制，没有独立 GPIO */
        .int_gpio_num = BOARD_TOUCH_INT_PIN,
        .levels = {
            .reset     = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy  = 0,
            .mirror_x = 0,
            .mirror_y = 0,
        },
    };
    ESP_RETURN_ON_ERROR(esp_lcd_touch_new_i2c_ft5x06(io, &touch_config, &s_touch),
                        TAG, "FT5x06 触摸驱动创建失败");

    ESP_LOGI(TAG, "触摸控制器就绪（地址 0x%02X，分辨率 %dx%d，中断 GPIO%d）",
             BOARD_TOUCH_I2C_ADDR, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT, BOARD_TOUCH_INT_PIN);
    return ESP_OK;
}

esp_err_t touch_panel_read(touch_point_t *point) {
    if (s_touch == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (point == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 先看 INT 再读 I2C：FT3168 空闲一段时间后会进低功耗，此时不应答 I2C，
       盲读会周期性报错（实测每 3.7 秒一次）。
       INT 低 = 有新报告，读一次；读到的点数 > 0 就刷新锁存坐标与时间戳。
       INT 高不等于松手（见 TOUCH_RELEASE_TIMEOUT_US），静默够久才掉落。
       点数 = 0 的报告也不单独当作松手：它和"按住期间的空报告"无法可靠区分，
       统一交给静默超时判定，避免按住时被一拍空数据打断。 */
    if (gpio_get_level((gpio_num_t)BOARD_TOUCH_INT_PIN) == 0) {
        ESP_RETURN_ON_ERROR(esp_lcd_touch_read_data(s_touch), TAG, "读取触摸数据失败");

        esp_lcd_touch_point_data_t data = {0};
        uint8_t count = 0;
        ESP_RETURN_ON_ERROR(esp_lcd_touch_get_data(s_touch, &data, &count, 1),
                            TAG, "解析触摸点失败");

        if (count > 0) {
            s_down = true;
            s_x = data.x;
            s_y = data.y;
            s_last_point_us = esp_timer_get_time();
        }
    }

    if (s_down &&
        (esp_timer_get_time() - s_last_point_us) > TOUCH_RELEASE_TIMEOUT_US) {
        s_down = false;
    }

    point->pressed = s_down;
    point->x = s_down ? s_x : 0;
    point->y = s_down ? s_y : 0;
    return ESP_OK;
}
