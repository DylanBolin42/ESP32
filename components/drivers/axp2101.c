/**
 * @file axp2101.c
 * @brief AXP2101 PMIC 电源管理芯片驱动实现
 *
 * @details 寄存器地址与位定义交叉核对自 XPowersLib（AXP2101Constants.h /
 *          XPowersAXP2101.hpp）与 AXP2101 数据手册。
 *
 * @note 本驱动只做真实 I2C 读写，不再返回假数据。初始化阶段不修改任何
 *       充电参数，也不主动开关电源轨——DCDC1 关掉就是整板断电。
 */

#include "axp2101.h"
#include "board.h"
#include "board_config.h"
#include "driver/i2c_master.h"
#include "esp_log.h"

static const char *TAG = "AXP2101_DRV";

/** I2C 单次传输超时（毫秒） */
#define AXP_I2C_TIMEOUT_MS      50
/** I2C 时钟：PMIC 只用于状态轮询，100 kHz 足够 */
#define AXP_I2C_SPEED_HZ        100000

/* AXP2101 寄存器地址 */
#define AXP_REG_STATUS1         0x00
#define AXP_REG_STATUS2         0x01
#define AXP_REG_IC_TYPE         0x03
#define AXP_REG_ADC_CH_CTRL     0x30
#define AXP_REG_BAT_VOLT_H      0x34
#define AXP_REG_BAT_VOLT_L      0x35
#define AXP_REG_ICC_CHG_SET     0x62
#define AXP_REG_CV_CHG_VOL_SET  0x64
#define AXP_REG_DC_ONOFF        0x80
#define AXP_REG_DC_VOL0         0x82
#define AXP_REG_BAT_PERCENT     0xA4

#define AXP_CHIP_ID             0x4A

static i2c_master_dev_handle_t s_dev;

/**
 * @brief 读一个寄存器
 *
 * @details
 * 传入参数：
 *   - reg: [in] 寄存器地址
 *   - out: [out] 单字节结果
 * 做哪些处理：向从机写寄存器地址后读回一个字节。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: out 为空
 *   - ESP_ERR_INVALID_STATE: PMIC 未挂载
 *   - 其它: I2C 错误
 */
static esp_err_t axp_read_reg(uint8_t reg, uint8_t *out) {
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return i2c_master_transmit_receive(s_dev, &reg, 1, out, 1, AXP_I2C_TIMEOUT_MS);
}

/**
 * @brief 写一个寄存器
 *
 * @details
 * 传入参数：
 *   - reg: [in] 寄存器地址
 *   - val: [in] 待写入值
 * 做哪些处理：一次传输写入「地址 + 值」两字节。
 * 返回哪些值：
 *   - ESP_OK: 写入成功
 *   - ESP_ERR_INVALID_STATE: PMIC 未挂载
 *   - 其它: I2C 错误
 */
static esp_err_t axp_write_reg(uint8_t reg, uint8_t val) {
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), AXP_I2C_TIMEOUT_MS);
}

/**
 * @brief 读-改-写指定寄存器的掩码位
 *
 * @details
 * 传入参数：
 *   - reg: [in] 寄存器地址
 *   - mask: [in] 要修改的位
 *   - val: [in] 新值（只在 mask 覆盖的位上生效）
 * 做哪些处理：读回原值，保留 mask 之外的位，再写回。
 * 返回哪些值：
 *   - ESP_OK: 更新成功
 *   - 其它: 读或写失败的错误码
 */
static esp_err_t axp_update_bits(uint8_t reg, uint8_t mask, uint8_t val) {
    uint8_t cur = 0;
    esp_err_t err = axp_read_reg(reg, &cur);
    if (err != ESP_OK) {
        return err;
    }
    cur = (uint8_t)((cur & (uint8_t)~mask) | (val & mask));
    return axp_write_reg(reg, cur);
}

/**
 * @brief 读取状态寄存器 0x00 与 0x01
 *
 * @details
 * 传入参数：
 *   - status1: [out] 0x00 的值
 *   - status2: [out] 0x01 的值
 * 做哪些处理：连续读两个状态寄存器。任一失败即返回。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - 其它: 写入/读取失败的错误码
 */
static esp_err_t axp_read_status(uint8_t *status1, uint8_t *status2) {
    esp_err_t err = axp_read_reg(AXP_REG_STATUS1, status1);
    if (err != ESP_OK) {
        return err;
    }
    return axp_read_reg(AXP_REG_STATUS2, status2);
}

esp_err_t axp2101_init(void) {
    if (s_dev != NULL) {
        return ESP_OK;
    }

    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "板级 I2C 总线尚未创建，无法挂载 AXP2101");
        return ESP_ERR_INVALID_STATE;
    }

    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = AXP2101_I2C_ADDR,
        .scl_speed_hz    = AXP_I2C_SPEED_HZ,
    };

    esp_err_t err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) {
        s_dev = NULL;
        ESP_LOGE(TAG, "挂载 AXP2101（0x%02X）失败: %s",
                 AXP2101_I2C_ADDR, esp_err_to_name(err));
        return err;
    }

    uint8_t chip_id = 0;
    err = axp_read_reg(AXP_REG_IC_TYPE, &chip_id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取 AXP2101 芯片 ID 失败: %s", esp_err_to_name(err));
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return err;
    }
    if (chip_id != AXP_CHIP_ID) {
        ESP_LOGE(TAG, "AXP2101 芯片 ID 不符：读到 0x%02X，期望 0x%02X",
                 chip_id, AXP_CHIP_ID);
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    bool usb = false;
    bool bat = false;
    (void)axp2101_is_usb_present(&usb);
    (void)axp2101_is_battery_present(&bat);
    ESP_LOGI(TAG, "AXP2101 已就绪（ID=0x%02X，VBUS=%s，电池=%s）",
             chip_id, usb ? "有效" : "无", bat ? "在位" : "不在位");

    if (bat) {
        uint8_t percent = 0;
        uint16_t mv = 0;
        if (axp2101_get_battery_percent(&percent) == ESP_OK) {
            ESP_LOGI(TAG, "电池电量 %u%%", percent);
        }
        if (axp2101_get_battery_voltage_mv(&mv) == ESP_OK) {
            ESP_LOGI(TAG, "电池电压 %u mV", mv);
        }
    }
    return ESP_OK;
}

bool axp2101_is_ready(void) {
    return s_dev != NULL;
}

esp_err_t axp2101_is_usb_present(bool *out_present) {
    if (out_present == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t status1 = 0;
    esp_err_t err = axp_read_reg(AXP_REG_STATUS1, &status1);
    if (err != ESP_OK) {
        return err;
    }
    *out_present = (status1 & 0x20) != 0;
    return ESP_OK;
}

esp_err_t axp2101_is_battery_present(bool *out_present) {
    if (out_present == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t status1 = 0;
    esp_err_t err = axp_read_reg(AXP_REG_STATUS1, &status1);
    if (err != ESP_OK) {
        return err;
    }
    *out_present = (status1 & 0x08) != 0;
    return ESP_OK;
}

esp_err_t axp2101_get_battery_percent(uint8_t *out_percent) {
    if (out_percent == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    bool present = false;
    esp_err_t err = axp2101_is_battery_present(&present);
    if (err != ESP_OK) {
        return err;
    }
    if (!present) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t percent = 0;
    err = axp_read_reg(AXP_REG_BAT_PERCENT, &percent);
    if (err != ESP_OK) {
        return err;
    }
    if (percent > 100) {
        ESP_LOGW(TAG, "库仑计返回非法电量 %u", percent);
        return ESP_FAIL;
    }
    *out_percent = percent;
    return ESP_OK;
}

esp_err_t axp2101_get_battery_voltage_mv(uint16_t *out_mv) {
    if (out_mv == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    bool present = false;
    esp_err_t err = axp2101_is_battery_present(&present);
    if (err != ESP_OK) {
        return err;
    }
    if (!present) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 电池电压 ADC 上电默认开启，但软件可能关过它，这里幂等打开。 */
    uint8_t adc_ctrl = 0;
    err = axp_read_reg(AXP_REG_ADC_CH_CTRL, &adc_ctrl);
    if (err != ESP_OK) {
        return err;
    }
    if ((adc_ctrl & 0x01) == 0) {
        err = axp_write_reg(AXP_REG_ADC_CH_CTRL, (uint8_t)(adc_ctrl | 0x01));
        if (err != ESP_OK) {
            return err;
        }
    }

    uint8_t high = 0;
    uint8_t low = 0;
    err = axp_read_reg(AXP_REG_BAT_VOLT_H, &high);
    if (err != ESP_OK) {
        return err;
    }
    err = axp_read_reg(AXP_REG_BAT_VOLT_L, &low);
    if (err != ESP_OK) {
        return err;
    }

    *out_mv = (uint16_t)(((high & 0x1F) << 8) | low);
    return ESP_OK;
}

esp_err_t axp2101_get_power_status(bool *is_charging, bool *is_usb_plugged) {
    if (is_charging == NULL || is_usb_plugged == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t status1 = 0;
    uint8_t status2 = 0;
    esp_err_t err = axp_read_status(&status1, &status2);
    if (err != ESP_OK) {
        return err;
    }

    *is_usb_plugged = (status1 & 0x20) != 0;
    *is_charging    = ((status2 >> 5) & 0x03) == 0x01;
    return ESP_OK;
}

esp_err_t axp2101_set_power_rail(uint8_t channel, uint16_t voltage_mv, bool enable) {
    if (s_dev == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (channel != AXP2101_RAIL_DCDC1) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!enable) {
        /* DCDC1 输出 VCC3V3，同时供给 ESP32 自身与触摸/显示模块。
           关掉它不是省电，是整板掉电，且本板没有 RESET 键。 */
        ESP_LOGE(TAG, "拒绝关闭 DCDC1（VCC3V3）：该轨是整板电源");
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (voltage_mv != 0) {
        if (voltage_mv < 1500 || voltage_mv > 3400 || (voltage_mv % 100) != 0) {
            ESP_LOGE(TAG, "DCDC1 电压非法: %u mV（要求 1500-3400，100 mV 步进）",
                     voltage_mv);
            return ESP_ERR_INVALID_ARG;
        }
        esp_err_t err = axp_write_reg(AXP_REG_DC_VOL0,
                                      (uint8_t)((voltage_mv - 1500) / 100));
        if (err != ESP_OK) {
            return err;
        }
    }

    return axp_update_bits(AXP_REG_DC_ONOFF, 0x01, 0x01);
}

esp_err_t axp2101_get_power_rail(uint8_t channel, bool *out_enabled, uint16_t *out_mv) {
    if (out_enabled == NULL || out_mv == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (channel != AXP2101_RAIL_DCDC1) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    uint8_t onoff = 0;
    uint8_t vol = 0;
    esp_err_t err = axp_read_reg(AXP_REG_DC_ONOFF, &onoff);
    if (err != ESP_OK) {
        return err;
    }
    err = axp_read_reg(AXP_REG_DC_VOL0, &vol);
    if (err != ESP_OK) {
        return err;
    }

    *out_enabled = (onoff & 0x01) != 0;
    *out_mv = (uint16_t)(1500u + (uint16_t)(vol & 0x1F) * 100u);
    return ESP_OK;
}

/* AXP2101 恒流充电挡位表：索引即寄存器低 5 位的值。 */
static const uint16_t s_chg_current_ma[] = {
    0, 0, 0, 0, 100, 125, 150, 175, 200, 300, 400, 500, 600, 700, 800, 900, 1000
};

/* 截止电压挡位表：索引 0 为保留值，1-5 分别对应 4.0 / 4.1 / 4.2 / 4.35 / 4.4 V。 */
static const uint16_t s_chg_voltage_mv[] = {0, 4000, 4100, 4200, 4350, 4400};

esp_err_t axp2101_get_charge_current_ma(uint16_t *out_ma) {
    if (out_ma == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t reg = 0;
    esp_err_t err = axp_read_reg(AXP_REG_ICC_CHG_SET, &reg);
    if (err != ESP_OK) {
        return err;
    }
    const uint8_t code = reg & 0x1F;
    if (code >= sizeof(s_chg_current_ma) / sizeof(s_chg_current_ma[0])) {
        return ESP_FAIL;
    }
    *out_ma = s_chg_current_ma[code];
    return ESP_OK;
}

esp_err_t axp2101_set_charge_current_ma(uint16_t ma) {
    const size_t count = sizeof(s_chg_current_ma) / sizeof(s_chg_current_ma[0]);
    uint8_t code = 0xFF;
    for (size_t i = 0; i < count; i++) {
        if (s_chg_current_ma[i] == ma) {
            code = (uint8_t)i;
            break;
        }
    }
    if (code == 0xFF) {
        return ESP_ERR_INVALID_ARG;
    }
    return axp_update_bits(AXP_REG_ICC_CHG_SET, 0x1F, code);
}

esp_err_t axp2101_get_charge_voltage_mv(uint16_t *out_mv) {
    if (out_mv == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t reg = 0;
    esp_err_t err = axp_read_reg(AXP_REG_CV_CHG_VOL_SET, &reg);
    if (err != ESP_OK) {
        return err;
    }
    const uint8_t code = reg & 0x07;
    if (code == 0 || code >= sizeof(s_chg_voltage_mv) / sizeof(s_chg_voltage_mv[0])) {
        return ESP_FAIL;
    }
    *out_mv = s_chg_voltage_mv[code];
    return ESP_OK;
}

esp_err_t axp2101_set_charge_voltage_mv(uint16_t mv) {
    const size_t count = sizeof(s_chg_voltage_mv) / sizeof(s_chg_voltage_mv[0]);
    uint8_t code = 0xFF;
    for (size_t i = 1; i < count; i++) {
        if (s_chg_voltage_mv[i] == mv) {
            code = (uint8_t)i;
            break;
        }
    }
    if (code == 0xFF) {
        return ESP_ERR_INVALID_ARG;
    }
    return axp_update_bits(AXP_REG_CV_CHG_VOL_SET, 0x07, code);
}
