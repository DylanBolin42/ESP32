/**
 * @file tca9554.c
 * @brief TCA9554 I2C 8 路 IO 扩展器驱动实现
 */

#include "tca9554.h"
#include "board.h"
#include "esp_log.h"
#include "esp_check.h"
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "TCA9554";

/* 寄存器地址：输入口 / 输出口 / 极性反转 / 配置（1 = 输入） */
#define TCA9554_REG_INPUT       0x00
#define TCA9554_REG_OUTPUT      0x01
#define TCA9554_REG_POLARITY    0x02
#define TCA9554_REG_CONFIG      0x03

/** 触摸/显示复位与供电所在的三个脚 */
#define TCA9554_PWR_MASK        0x07

/** 扩展器复位脉冲宽度（厂商触摸示例用的就是 20 ms） */
#define TCA9554_RESET_PULSE_MS  20

static i2c_master_dev_handle_t s_dev;   /**< 扩展器设备句柄，未初始化为 NULL */

/**
 * @brief 读一个寄存器
 *
 * @details
 * 传入参数：
 *   - reg: [in] 寄存器地址
 *   - val: [out] 读回的字节
 * 做哪些处理：先写寄存器地址，再读一个字节。
 * 返回哪些值：I2C 传输结果
 */
static esp_err_t tca9554_read_reg(uint8_t reg, uint8_t *val) {
    return i2c_master_transmit_receive(s_dev, &reg, 1, val, 1, 100);
}

/**
 * @brief 写一个寄存器
 *
 * @details
 * 传入参数：
 *   - reg: [in] 寄存器地址
 *   - val: [in] 要写入的字节
 * 做哪些处理：寄存器地址与数据一次写出。
 * 返回哪些值：I2C 传输结果
 */
static esp_err_t tca9554_write_reg(uint8_t reg, uint8_t val) {
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 100);
}

esp_err_t tca9554_init(void) {
    if (s_dev != NULL) {
        return ESP_OK;
    }

    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "板级 I2C 总线尚未创建");
        return ESP_ERR_INVALID_STATE;
    }

    const i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = TCA9554_I2C_ADDRESS,
        .scl_speed_hz    = 400000,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev_config, &s_dev),
                        TAG, "扩展器挂载失败");

    /* 1. 0-2 号脚设为输出，其余脚保持输入（读回原值再改，避免影响 TF 卡检测等脚） */
    uint8_t config = 0xFF;
    ESP_RETURN_ON_ERROR(tca9554_read_reg(TCA9554_REG_CONFIG, &config), TAG, "读配置寄存器失败");
    config &= (uint8_t)~TCA9554_PWR_MASK;
    ESP_RETURN_ON_ERROR(tca9554_write_reg(TCA9554_REG_CONFIG, config), TAG, "写配置寄存器失败");

    /* 2. 三脚拉低 20 ms 再拉高：给触摸/显示一个干净的复位脉冲 */
    uint8_t output = 0x00;
    ESP_RETURN_ON_ERROR(tca9554_read_reg(TCA9554_REG_OUTPUT, &output), TAG, "读输出寄存器失败");
    output &= (uint8_t)~TCA9554_PWR_MASK;
    ESP_RETURN_ON_ERROR(tca9554_write_reg(TCA9554_REG_OUTPUT, output), TAG, "拉低复位脚失败");
    vTaskDelay(pdMS_TO_TICKS(TCA9554_RESET_PULSE_MS));

    output |= TCA9554_PWR_MASK;
    ESP_RETURN_ON_ERROR(tca9554_write_reg(TCA9554_REG_OUTPUT, output), TAG, "拉高复位脚失败");

    ESP_LOGI(TAG, "扩展器已就绪（0/1/2 脚已拉高）");
    return ESP_OK;
}

esp_err_t tca9554_set_pin(uint8_t pin, bool high) {
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (pin > 7) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t output = 0x00;
    ESP_RETURN_ON_ERROR(tca9554_read_reg(TCA9554_REG_OUTPUT, &output), TAG, "读输出寄存器失败");
    if (high) {
        output |= (uint8_t)(1u << pin);
    } else {
        output &= (uint8_t)~(1u << pin);
    }
    return tca9554_write_reg(TCA9554_REG_OUTPUT, output);
}
