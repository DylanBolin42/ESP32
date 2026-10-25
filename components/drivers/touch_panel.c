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
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_ft5x06.h"

static const char *TAG = "TOUCH_DRV";

/** 触摸控制器 I2C 速率：芯片支持 10k-400k，取上限 */
#define TOUCH_I2C_SPEED_HZ  400000

static esp_lcd_touch_handle_t s_touch;   /**< 触摸句柄，未初始化为 NULL */

esp_err_t touch_panel_init(void) {
    if (s_touch != NULL) {
        return ESP_OK;
    }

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
       盲读会周期性报错（实测每 3.7 秒一次）。INT 低 = 有触摸，高 = 没触摸；
       松手时 INT 会自动回高，所以不会漏掉"松开"。 */
    if (gpio_get_level((gpio_num_t)BOARD_TOUCH_INT_PIN) != 0) {
        point->pressed = false;
        point->x = 0;
        point->y = 0;
        return ESP_OK;
    }

    ESP_RETURN_ON_ERROR(esp_lcd_touch_read_data(s_touch), TAG, "读取触摸数据失败");

    esp_lcd_touch_point_data_t data = {0};
    uint8_t count = 0;
    ESP_RETURN_ON_ERROR(esp_lcd_touch_get_data(s_touch, &data, &count, 1),
                        TAG, "解析触摸点失败");

    point->pressed = (count > 0);
    point->x = point->pressed ? data.x : 0;
    point->y = point->pressed ? data.y : 0;
    return ESP_OK;
}
