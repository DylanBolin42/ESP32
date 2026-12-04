/**
 * @file PowerService.c
 * @brief 电源管理服务实现：空闲熄屏与拔线深睡
 *
 * @details 策略（与设计确认一致）：
 *   - 只在空闲屏计时，默认 30 秒熄屏；
 *   - 插着 USB 时只熄屏，不深睡；
 *   - 拔掉 USB 且熄屏满 5 分钟仍未操作，才进入深睡；
 *   - 触摸、BOOT 键、CTAP2 提示请求、USB 插拔都会点亮屏幕并重置计时；
 *   - 熄屏只关面板输出，不切 DCDC1，触摸控制器保持供电以便深睡唤醒。
 */

#include "services/PowerService.h"
#include "event_bus.h"
#include "hal_layer/button_hal.h"
#include "hal_layer/display_hal.h"
#include "hal_layer/power_hal.h"
#include "hal_layer/touch_hal.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "POWER_SERVICE";

/* Kconfig 未生成时（例如 host 侧语法检查）使用与 menuconfig 一致的默认值。 */
#ifndef CONFIG_POWER_SCREEN_OFF_TIMEOUT_S
#define CONFIG_POWER_SCREEN_OFF_TIMEOUT_S 30
#endif
#ifndef CONFIG_POWER_DEEP_SLEEP_DELAY_S
#define CONFIG_POWER_DEEP_SLEEP_DELAY_S 300
#endif

#define SCREEN_OFF_TIMEOUT_MS   ((uint32_t)CONFIG_POWER_SCREEN_OFF_TIMEOUT_S * 1000u)
#define DEEP_SLEEP_DELAY_MS     ((uint32_t)CONFIG_POWER_DEEP_SLEEP_DELAY_S * 1000u)
#define VBUS_POLL_INTERVAL_MS   1000u
/** 深睡前留一点时间让日志镜像任务把最后几行写到 flash。 */
#define DEEP_SLEEP_LOG_GRACE_MS 100u

#define POWER_SENDER_ID         0x7001u

static volatile bool s_ui_idle = true;
static volatile bool s_force_screen_on;
/** 仅当唤醒来源是触摸或 BOOT 时为 true：第一次输入只用于点亮屏幕。 */
static volatile bool s_wake_swallow_pending;

static bool     s_screen_on = true;
static bool     s_pmic_ready;
static bool     s_vbus_valid;
static bool     s_vbus_present;
static bool     s_boot_was_pressed;
static bool     s_touch_error_logged;

static uint32_t s_idle_since_ms;
static uint32_t s_screen_off_since_ms;
static uint32_t s_last_vbus_poll_ms;

/**
 * @brief 取单调毫秒时间
 *
 * @details
 * 传入参数：无
 * 做哪些处理：把 esp_timer 的微秒计数换算成毫秒（32 位，约 49 天回绕）。
 * 返回哪些值：当前毫秒数
 */
static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/**
 * @brief UI 回到空闲屏
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件（未使用）
 *   - user_ctx: [in] 订阅上下文（未使用）
 * 做哪些处理：允许熄屏计时，并把计时起点重置为当前时刻。
 * 返回哪些值：无
 */
static void on_ui_idle(const event_message_t *event_msg, void *user_ctx) {
    (void)event_msg;
    (void)user_ctx;
    s_ui_idle = true;
    s_idle_since_ms = now_ms();
}

/**
 * @brief UI 进入提示/结果屏或收到新请求
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件（未使用）
 *   - user_ctx: [in] 订阅上下文（未使用）
 * 做哪些处理：禁止熄屏，并请求点亮屏幕（真正的硬件动作在主任务完成）。
 * 返回哪些值：无
 */
static void on_ui_activity(const event_message_t *event_msg, void *user_ctx) {
    (void)event_msg;
    (void)user_ctx;
    s_ui_idle = false;
    s_force_screen_on = true;
}

/**
 * @brief 点亮显示输出
 *
 * @details
 * 传入参数：
 *   - swallow_input: [in] true 表示这是唤醒动作，第一次输入只用于点亮，不传给 UI
 * 做哪些处理：
 *   1. 调用 display_hal_set_power(true)；
 *   2. 更新屏幕状态与空闲计时；
 *   3. 发布 EVENT_POWER_SCREEN_ON，让 UIService 恢复渲染并按需屏蔽输入。
 * 返回哪些值：无
 */
static void screen_on(bool swallow_input) {
    if (s_screen_on) {
        return;
    }

    esp_err_t err = display_hal_set_power(true);
    if (err != ESP_OK) {
        /* 不在这里无限重试：屏幕点不亮通常意味着面板/总线已经坏了，
           每 10 ms 重试只会刷屏。记录后把状态置为点亮，等下一次事件再试。 */
        ESP_LOGE(TAG, "点亮屏幕失败: %s", esp_err_to_name(err));
    }

    s_screen_on = true;
    s_idle_since_ms = now_ms();

    const bool payload = swallow_input;
    event_bus_publish(EVENT_POWER_SCREEN_ON, POWER_SENDER_ID, &payload, sizeof(payload));
    ESP_LOGI(TAG, "屏幕点亮%s", swallow_input ? "（吞掉本次唤醒输入）" : "");
}

/**
 * @brief 关闭显示输出
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 调用 display_hal_set_power(false)（亮度归零 + 0x28 + 0x10）；
 *   2. 记录熄屏起点；
 *   3. 发布 EVENT_POWER_SCREEN_OFF，让 UIService 暂停渲染。
 * 返回哪些值：无
 */
static void screen_off(void) {
    if (!s_screen_on) {
        return;
    }

    esp_err_t err = display_hal_set_power(false);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "关闭屏幕失败: %s", esp_err_to_name(err));
    }

    s_screen_on = false;
    s_screen_off_since_ms = now_ms();
    event_bus_publish(EVENT_POWER_SCREEN_OFF, POWER_SENDER_ID, NULL, 0);
    ESP_LOGI(TAG, "空闲 %u 秒，熄屏（插 USB 时只熄屏，不深睡）",
             (unsigned)(SCREEN_OFF_TIMEOUT_MS / 1000u));
}

/**
 * @brief 轮询 USB 插拔状态
 *
 * @details
 * 传入参数：
 *   - now: [in] 当前毫秒时间
 * 做哪些处理：
 *   - 最多每秒读一次 AXP2101 状态；
 *   - 读失败时把 VBUS 标记为未知，自动深睡暂停；
 *   - 状态变化时点亮屏幕并重置空闲计时。
 * 返回哪些值：无
 */
static void poll_vbus(uint32_t now) {
    if ((uint32_t)(now - s_last_vbus_poll_ms) < VBUS_POLL_INTERVAL_MS) {
        return;
    }
    s_last_vbus_poll_ms = now;

    bool usb = false;
    esp_err_t err = power_hal_is_usb_present(&usb);
    if (err != ESP_OK) {
        if (s_vbus_valid) {
            ESP_LOGW(TAG, "读取 VBUS 状态失败(%s)，自动深睡暂停",
                     esp_err_to_name(err));
        }
        s_vbus_valid = false;
        return;
    }

    if (!s_vbus_valid) {
        /* 第一次读到有效值只建立基线，不算一次插拔事件。 */
        s_vbus_valid = true;
        s_vbus_present = usb;
        return;
    }

    if (usb != s_vbus_present) {
        s_vbus_present = usb;
        ESP_LOGI(TAG, "USB %s", usb ? "已插入" : "已拔出");
        s_force_screen_on = true;
        s_idle_since_ms = now;
    }
}

esp_err_t power_service_init(void) {
    esp_err_t err = event_bus_subscribe(EVENT_UI_IDLE, on_ui_idle, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "订阅 EVENT_UI_IDLE 失败: %s", esp_err_to_name(err));
        return err;
    }
    err = event_bus_subscribe(EVENT_UI_ACTIVITY, on_ui_activity, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "订阅 EVENT_UI_ACTIVITY 失败: %s", esp_err_to_name(err));
        return err;
    }

    s_pmic_ready = power_hal_pmic_ready();
    s_vbus_valid = false;
    s_vbus_present = false;
    s_last_vbus_poll_ms = 0;

    bool usb = false;
    if (power_hal_is_usb_present(&usb) == ESP_OK) {
        s_vbus_valid = true;
        s_vbus_present = usb;
    }

    s_ui_idle = true;
    s_screen_on = true;
    s_idle_since_ms = now_ms();

    if (s_pmic_ready) {
        ESP_LOGI(TAG, "电源服务就绪：熄屏 %u 秒，拔线深睡延迟 %u 秒，当前 USB=%s",
                 (unsigned)(SCREEN_OFF_TIMEOUT_MS / 1000u),
                 (unsigned)(DEEP_SLEEP_DELAY_MS / 1000u),
                 s_vbus_valid ? (s_vbus_present ? "已插入" : "未插入") : "未知");
    } else {
        ESP_LOGW(TAG, "PMIC 不可用：熄屏保留，自动深睡禁用");
    }
    return ESP_OK;
}

void power_service_update(void) {
    const uint32_t now = now_ms();

    poll_vbus(now);

    /* 触摸：只读一次 INT/坐标；按下即视为活动。 */
    touch_point_t point;
    const esp_err_t touch_err = touch_hal_read(&point);
    if (touch_err == ESP_OK && point.pressed) {
        s_force_screen_on = true;
        s_wake_swallow_pending = true;
        s_idle_since_ms = now;
    } else if (touch_err != ESP_OK && touch_err != ESP_ERR_INVALID_STATE &&
               !s_touch_error_logged) {
        ESP_LOGW(TAG, "读取触摸失败(%s)，熄屏后将无法靠触摸唤醒",
                 esp_err_to_name(touch_err));
        s_touch_error_logged = true;
    }

    /* BOOT 键：只在上升沿重置，长按不会阻止熄屏。 */
    const bool boot_pressed = button_hal_is_pressed(BUTTON_BOOT);
    if (boot_pressed && !s_boot_was_pressed) {
        s_force_screen_on = true;
        s_wake_swallow_pending = true;
        s_idle_since_ms = now;
    }
    s_boot_was_pressed = boot_pressed;

    if (s_force_screen_on) {
        /* 只有“熄屏时被触摸/按键叫醒”才吞掉第一次输入；
           主机请求或 USB 插拔导致的点亮不吞触摸。 */
        const bool swallow = !s_screen_on && s_wake_swallow_pending;
        s_force_screen_on = false;
        s_wake_swallow_pending = false;
        screen_on(swallow);
    }

    if (!s_screen_on) {
        /* 只在“PMIC 可读、确认未接 USB、熄屏已满延迟”时深睡。
           任一条件不成立就继续等待，宁可不睡，也不在未知电源状态下睡死。 */
        if (s_pmic_ready && s_vbus_valid && !s_vbus_present &&
            (uint32_t)(now - s_screen_off_since_ms) >= DEEP_SLEEP_DELAY_MS) {
            ESP_LOGW(TAG, "熄屏满 %u 秒且未接 USB，进入深睡（触摸/BOOT 唤醒）",
                     (unsigned)(DEEP_SLEEP_DELAY_MS / 1000u));
            vTaskDelay(pdMS_TO_TICKS(DEEP_SLEEP_LOG_GRACE_MS));
            esp_err_t err = power_hal_enter_deep_sleep();
            ESP_LOGE(TAG, "深睡返回（%s），保持运行并重新等待",
                     esp_err_to_name(err));
            s_screen_off_since_ms = now;
        }
        return;
    }

    /* 只有空闲屏才允许熄屏；提示/结果屏期间 s_ui_idle 为 false，
       无论等多久都不会黑屏。 */
    if (s_ui_idle &&
        (uint32_t)(now - s_idle_since_ms) >= SCREEN_OFF_TIMEOUT_MS) {
        screen_off();
    }
}

bool power_service_screen_is_on(void) {
    return s_screen_on;
}
