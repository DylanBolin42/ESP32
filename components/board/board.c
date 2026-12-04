/**
 * @file board.c
 * @brief Waveshare ESP32-S3-Touch-AMOLED-1.8 板级 BSP 实现
 */

#include "board.h"
#include "board_config.h"
#include "axp2101.h"
#include "driver/rtc_io.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "driver/i2c_master.h"

static const char *TAG = "BOARD_BSP";

static i2c_master_bus_handle_t s_i2c_bus_handle = NULL;

/** 深睡唤醒计数：RTC 内存，深睡不丢，整机断电才清零。 */
RTC_DATA_ATTR static uint32_t s_deep_wake_count;
/** 上一次深睡唤醒源：0=无，1=触摸 INT，2=BOOT 键。 */
RTC_DATA_ATTR static uint8_t s_last_wake_source;

/** 把唤醒源编码翻译成日志文字。 */
static const char *wake_source_name(uint8_t source) {
    switch (source) {
    case 1: return "触摸 INT";
    case 2: return "BOOT 键";
    default: return "无（尚未发生过深睡唤醒）";
    }
}

/**
 * @brief 记录并打印本次启动的唤醒原因
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   - 若为 ext1 唤醒，递增 RTC 内存中的深睡计数，并根据
 *     GPIO0 / GPIO21 的唤醒状态打印是 BOOT 键还是触摸；
 *   - 释放 RTC GPIO，让后续 button/touch 驱动可以按普通 GPIO 重新配置。
 * 返回哪些值：无
 */
static void board_log_wakeup(void) {
    const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();

    if (cause == ESP_SLEEP_WAKEUP_EXT1) {
        const uint64_t status = esp_sleep_get_ext1_wakeup_status();
        s_deep_wake_count++;

        const char *source = "未知";
        if ((status & (1ULL << BOARD_TOUCH_INT_PIN)) != 0) {
            source = "触摸 INT";
            s_last_wake_source = 1;
        } else if ((status & (1ULL << BOARD_BOOT_BTN_PIN)) != 0) {
            source = "BOOT 键";
            s_last_wake_source = 2;
        }
        ESP_LOGW(TAG, "深睡唤醒计数 %lu，唤醒源：%s（ext1 状态 0x%llx）",
                 (unsigned long)s_deep_wake_count, source,
                 (unsigned long long)status);

        /* 深睡期间这两个脚由 RTC 域接管；唤醒后交还给普通 GPIO。 */
        (void)rtc_gpio_deinit((gpio_num_t)BOARD_TOUCH_INT_PIN);
        (void)rtc_gpio_deinit((gpio_num_t)BOARD_BOOT_BTN_PIN);
    } else if (cause != ESP_SLEEP_WAKEUP_UNDEFINED) {
        ESP_LOGW(TAG, "非 ext1 唤醒，原因码 %d", (int)cause);
    }

    /* 无论本次是否由深睡唤醒都打印 RTC 记忆：深睡后第一次启动的串口可能
       还没接上（拔线测试），复位一次后仍能凭这里判断深睡是否真的发生过。 */
    ESP_LOGI(TAG, "RTC 记忆：深睡唤醒累计 %lu 次，上次唤醒源：%s",
             (unsigned long)s_deep_wake_count, wake_source_name(s_last_wake_source));
}

i2c_master_bus_handle_t board_i2c_bus(void) {
    return s_i2c_bus_handle;
}

uint32_t board_deep_wake_count(void) {
    return s_deep_wake_count;
}

esp_err_t board_init(void) {
    ESP_LOGI(TAG, "========== 正在初始化板级 BSP（Waveshare ESP32-S3-Touch-AMOLED-1.8） ==========");

    /* 唤醒原因必须在第一次 sleep 配置之前读取；放在最前面也方便启动日志取证。 */
    board_log_wakeup();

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
    // PMIC 不应答时丢掉的只是控制中心里的电量读数；同时 power_hal 会禁用自动深睡，
    // 避免在未知电源状态下睡过去。
    if (axp2101_init() != ESP_OK) {
        ESP_LOGW(TAG, "AXP2101 PMIC 初始化失败——电量显示与自动深睡将不可用，其余功能继续启动");
    }

    ESP_LOGI(TAG, "板级 BSP 初始化完成。");
    return ESP_OK;
}

esp_err_t board_deinit(void) {
    ESP_LOGI(TAG, "板级 BSP 已反初始化");
    return ESP_OK;
}

esp_err_t board_sleep(board_sleep_mode_t mode) {
    if (mode == BOARD_SLEEP_LIGHT) {
        ESP_LOGW(TAG, "浅睡模式尚未实现，本次只支持深睡");
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (mode != BOARD_SLEEP_DEEP) {
        return ESP_ERR_INVALID_ARG;
    }

    /* 唤醒源只有触摸 INT（GPIO21）与 BOOT 键（GPIO0）。
       AXP2101 的 IRQ 未接入 GPIO，因此插回 USB 本身不会唤醒深睡。
       ESP32-S3 的 ext1 只支持 ANY_LOW / ANY_HIGH，没有 ALL_LOW。 */
    const uint64_t wake_mask = (1ULL << BOARD_BOOT_BTN_PIN) |
                               (1ULL << BOARD_TOUCH_INT_PIN);

    /* 深睡期间保持 RTC 外设电源，给两个唤醒脚启用内部上拉：
       BOOT 键在松开时是高电平，触摸 INT 空闲时也应为高；
       没有上拉而悬空时，pin 可能被读成低电平，一进深睡就立刻醒。 */
    esp_err_t err = esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "保持 RTC 外设电源失败: %s（唤醒脚可能悬空）",
                 esp_err_to_name(err));
    }

    const gpio_num_t wake_pins[] = {
        (gpio_num_t)BOARD_BOOT_BTN_PIN,
        (gpio_num_t)BOARD_TOUCH_INT_PIN,
    };
    for (size_t i = 0; i < sizeof(wake_pins) / sizeof(wake_pins[0]); i++) {
        esp_err_t pull_err = rtc_gpio_init(wake_pins[i]);
        if (pull_err == ESP_OK) {
            pull_err = rtc_gpio_pullup_en(wake_pins[i]);
        }
        if (pull_err == ESP_OK) {
            pull_err = rtc_gpio_pulldown_dis(wake_pins[i]);
        }
        if (pull_err != ESP_OK) {
            ESP_LOGW(TAG, "配置 GPIO%d 深睡上拉失败: %s",
                     (int)wake_pins[i], esp_err_to_name(pull_err));
        }
    }

    err = esp_sleep_enable_ext1_wakeup(wake_mask, ESP_EXT1_WAKEUP_ANY_LOW);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "配置 ext1 唤醒失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 不在这里关 DCDC1：VCC3V3 同时供给触摸控制器与 ESP32 自身，
       关掉会连唤醒源一起断电。 */
    ESP_LOGW(TAG, "进入深睡：等待 BOOT(GPIO%d) 或触摸 INT(GPIO%d) 拉低唤醒",
             BOARD_BOOT_BTN_PIN, BOARD_TOUCH_INT_PIN);

    esp_deep_sleep_start();

    /* esp_deep_sleep_start() 不返回；保留返回语句只为满足函数签名。 */
    return ESP_OK;
}

void board_restart(void) {
    ESP_LOGW(TAG, "板级正在重启系统...");
    esp_restart();
}
