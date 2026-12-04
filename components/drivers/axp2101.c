/**
 * @file axp2101.c
 * @brief AXP2101 PMIC 电源管理芯片驱动实现
 *
 * @details
 * 只实现**读**路径：电量百分比、充电状态、VBUS 状态。电源轨配置仍保持为
 * 只打日志——本板的显示与触摸供电实际由 TCA9554 控制，此前那些"配置电源轨"
 * 从未真正写过寄存器，贸然补上反而会改变已经点亮的板子的供电状态。
 *
 * 寄存器语义取自官方 XPowersLib（AXP2101Constants.h / XPowersAXP2101.tpp）：
 *   0x00 STATUS1：bit5 VBUS good，bit3 电池在位
 *   0x01 STATUS2：bit7:5 充电状态（1=恒流充电），bit3 VBUS 状态（0=插入）
 *   0xA4 电量百分比，芯片内部库仑计/电压折算，0-100
 */

#include "axp2101.h"
#include "board.h"
#include "board_config.h"
#include "esp_check.h"
#include "esp_log.h"
#include "driver/i2c_master.h"

static const char *TAG = "AXP2101_DRV";

#define AXP2101_REG_STATUS1      0x00
#define AXP2101_REG_STATUS2      0x01
#define AXP2101_REG_BAT_PERCENT  0xA4

#define AXP2101_STATUS1_VBUS_GOOD      (1u << 5)
#define AXP2101_STATUS1_BAT_PRESENT    (1u << 3)
#define AXP2101_STATUS2_VBUS_IN        (1u << 3)

/** 充电状态字段（STATUS2 bit7:5）等于 1 表示正在恒流充电。 */
#define AXP2101_CHG_CONSTANT_CURRENT   0x01

static i2c_master_dev_handle_t s_dev;
static bool                    s_ready;

/**
 * @brief 直接走一次 I2C，不检查 s_ready
 *
 * @details
 * 传入参数：
 *   - reg: [in] 寄存器地址
 *   - val: [out] 读回的字节
 * 做哪些处理：先写寄存器地址，再读一个字节。**只给 axp2101_init() 的探针用**：
 *   初始化阶段 s_ready 还是 false，若走 axp2101_read_reg() 会立刻返回
 *   ESP_ERR_INVALID_STATE、根本没碰总线，却把日志写成"0x34 无应答"——
 *   实机验证时正是这样，把"探针没执行"错报成"芯片不存在"，并让 board_init()
 *   直接失败、整个设备停在 app_main 之前。
 * 返回哪些值：I2C 传输结果
 */
static esp_err_t axp2101_probe_read(uint8_t reg, uint8_t *val) {
    return i2c_master_transmit_receive(s_dev, &reg, 1, val, 1, 100);
}

/**
 * @brief 读一个 PMIC 寄存器
 *
 * @details
 * 传入参数：
 *   - reg: [in] 寄存器地址
 *   - val: [out] 读回的字节
 * 做哪些处理：先确认驱动已就绪，再走一次总线读。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_STATE: 驱动尚未初始化成功
 *   - 其它: I2C 传输错误
 */
static esp_err_t axp2101_read_reg(uint8_t reg, uint8_t *val) {
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    return axp2101_probe_read(reg, val);
}

esp_err_t axp2101_init(void) {
    if (s_ready) {
        return ESP_OK;
    }

    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "板级 I2C 总线尚未创建");
        return ESP_ERR_INVALID_STATE;
    }

    const i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = AXP2101_I2C_ADDR,
        .scl_speed_hz    = BOARD_I2C_FREQ_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &dev_config, &s_dev),
                        TAG, "PMIC 挂载失败");

    uint8_t status1 = 0;
    esp_err_t err = axp2101_probe_read(AXP2101_REG_STATUS1, &status1);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取 STATUS1 失败（0x%02X 无应答）: %s",
                 AXP2101_I2C_ADDR, esp_err_to_name(err));
        /* 探针失败：把刚挂上的设备摘掉，避免留下一个"挂着但不响"的句柄。 */
        esp_err_t rm_err = i2c_master_bus_rm_device(s_dev);
        if (rm_err != ESP_OK) {
            ESP_LOGW(TAG, "摘除 PMIC 设备句柄失败: %s", esp_err_to_name(rm_err));
        }
        s_dev = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    s_ready = true;
    ESP_LOGI(TAG, "PMIC 就绪：VBUS=%s，电池%s在位",
             (status1 & AXP2101_STATUS1_VBUS_GOOD) ? "已插入" : "未插入",
             (status1 & AXP2101_STATUS1_BAT_PRESENT) ? "" : "不");
    return ESP_OK;
}

bool axp2101_is_ready(void) {
    return s_ready;
}

esp_err_t axp2101_is_battery_present(bool *out_present) {
    if (out_present == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t status1 = 0;
    ESP_RETURN_ON_ERROR(axp2101_read_reg(AXP2101_REG_STATUS1, &status1),
                        TAG, "读取电池在位状态失败");
    *out_present = (status1 & AXP2101_STATUS1_BAT_PRESENT) != 0;
    return ESP_OK;
}

esp_err_t axp2101_set_power_rail(uint8_t channel, uint16_t voltage_mv, bool enable) {
    /* 见文件头：本板电源轨由硬件/TCA9554 决定，这里刻意不写寄存器。 */
    ESP_LOGD(TAG, "电源轨 %u 请求 %umV（%s）——本板不通过 PMIC 配置，忽略",
             channel, voltage_mv, enable ? "使能" : "关闭");
    return ESP_OK;
}

esp_err_t axp2101_get_battery_percent(uint8_t *out_percent) {
    if (out_percent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t status1 = 0;
    ESP_RETURN_ON_ERROR(axp2101_read_reg(AXP2101_REG_STATUS1, &status1),
                        TAG, "读取电池在位状态失败");
    if ((status1 & AXP2101_STATUS1_BAT_PRESENT) == 0) {
        /* 没接电池时 0xA4 无意义，报失败让界面显示 "--"，而不是显示 0%。 */
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t percent = 0;
    ESP_RETURN_ON_ERROR(axp2101_read_reg(AXP2101_REG_BAT_PERCENT, &percent),
                        TAG, "读取电量失败");
    if (percent > 100) {
        ESP_LOGW(TAG, "电量寄存器返回越界值 %u，按 100 处理", percent);
        percent = 100;
    }
    *out_percent = percent;
    return ESP_OK;
}

esp_err_t axp2101_get_power_status(bool *is_charging, bool *is_usb_plugged) {
    if (is_charging == NULL || is_usb_plugged == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t status1 = 0;
    uint8_t status2 = 0;
    ESP_RETURN_ON_ERROR(axp2101_read_reg(AXP2101_REG_STATUS1, &status1),
                        TAG, "读取 STATUS1 失败");
    ESP_RETURN_ON_ERROR(axp2101_read_reg(AXP2101_REG_STATUS2, &status2),
                        TAG, "读取 STATUS2 失败");

    const bool vbus_good = (status1 & AXP2101_STATUS1_VBUS_GOOD) != 0;
    const bool vbus_in   = (status2 & AXP2101_STATUS2_VBUS_IN) == 0;
    *is_usb_plugged = vbus_good && vbus_in;
    *is_charging = ((status2 >> 5) == AXP2101_CHG_CONSTANT_CURRENT);
    return ESP_OK;
}
