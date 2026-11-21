/**
 * @file board.c
 * @brief Waveshare ESP32-S3-Touch-AMOLED-1.8 板级 BSP 实现
 */

#include "board.h"
#include "board_config.h"
#include "axp2101.h"
#include "esp_log.h"
#include "esp_system.h"
#include "driver/i2c_master.h"

static const char *TAG = "BOARD_BSP";

static i2c_master_bus_handle_t s_i2c_bus_handle = NULL;

i2c_master_bus_handle_t board_i2c_bus(void) {
    return s_i2c_bus_handle;
}

esp_err_t board_init(void) {
    ESP_LOGI(TAG, "========== 正在初始化板级 BSP（Waveshare ESP32-S3-Touch-AMOLED-1.8） ==========");

    // Step 1: 初始化全局共享 I2C0 主总线
    i2c_master_bus_config_t i2c_bus_config = {
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .i2c_port = BOARD_I2C_PORT,
        .scl_io_num = (gpio_num_t)BOARD_I2C_SCL_PIN,
        .sda_io_num = (gpio_num_t)BOARD_I2C_SDA_PIN,
        .glitch_ignore_cnt = 7,
        .flags = {
            .enable_internal_pullup = true,
        }
    };

    ESP_LOGI(TAG, "正在初始化 I2C 主总线，SDA: GPIO %d，SCL: GPIO %d", BOARD_I2C_SDA_PIN, BOARD_I2C_SCL_PIN);
    // 挂载总线。此前这里只有一句 (void)s_i2c_bus_handle，总线从未真正建立，
    // 后面所有挂在 I2C 上的初始化都等于没有接线。
    esp_err_t i2c_ret = i2c_new_master_bus(&i2c_bus_config, &s_i2c_bus_handle);
    if (i2c_ret != ESP_OK) {
        ESP_LOGE(TAG, "I2C 总线创建失败: %s", esp_err_to_name(i2c_ret));
        return i2c_ret;
    }

    // Step 2: 初始化 AXP2101 PMIC（只读：电量、充电状态、VBUS）
    // 失败不阻断启动：显示与触摸的供电由 TCA9554 控制，本板不通过 PMIC 配电源轨，
    // PMIC 不应答时丢掉的只是控制中心里的电量读数，整机照常可用。
    if (axp2101_init() != ESP_OK) {
        ESP_LOGW(TAG, "AXP2101 PMIC 初始化失败——电量显示将不可用，其余功能继续启动");
    }

    ESP_LOGI(TAG, "板级 BSP 初始化完成。");
    return ESP_OK;
}

esp_err_t board_deinit(void) {
    ESP_LOGI(TAG, "板级 BSP 已反初始化");
    return ESP_OK;
}

esp_err_t board_sleep(board_sleep_mode_t mode) {
    ESP_LOGI(TAG, "板级进入休眠模式: %d", (int)mode);
    if (mode == BOARD_SLEEP_DEEP) {
        // 关闭 PMIC 外设电源轨以节能
        axp2101_set_power_rail(1, 0, false);
    }
    return ESP_OK;
}

void board_restart(void) {
    ESP_LOGW(TAG, "板级正在重启系统...");
    esp_restart();
}
