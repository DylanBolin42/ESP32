/**
 * @file PowerService.c
 * @brief 电源管理服务实现：空闲熄屏与拔线深睡
 *
 * @details 策略（与设计确认一致）：
 *   - 任何界面在无触摸/按键操作满默认 30 秒后熄屏；
 *   - 安全提示屏、结果屏与闹钟响铃期间不熄屏；
 *   - 插着 USB 时只熄屏，不深睡；
 *   - 拔掉 USB 且熄屏满 5 分钟仍未操作，才进入深睡；
 *   - 闹钟启用、倒计时/秒表运行、音乐播放时通过 EVENT_POWER_HOLD 暂缓深睡；
 *   - 熄屏只关面板输出，不切 DCDC1，触摸控制器保持供电以便深睡唤醒。
 *
 * 唤醒不靠本服务轮询触摸/按键：ui_input.c 与 button_service.c 在熄屏期间
 * 照常采样，发现输入后发布 EVENT_POWER_WAKE_REQUEST 并吞掉这次输入。
 */

#include "services/PowerService.h"
#include "event_bus.h"
#include "hal_layer/display_hal.h"
#include "hal_layer/power_hal.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include <string.h>

static const char *TAG = "POWER_SERVICE";

/* 深睡后串口通常是断开的，日志抓不到；USB 复位又会清掉 RTC 内存。
   把关键阶段计数写进 NVS，下次启动能打印出来，定位"为什么没睡/睡到哪一步"。
   只在拔线、拔线后熄屏与深睡尝试这三种低频事件上写，不增加日常磨损。 */
#define POWER_DIAG_NAMESPACE "powerdiag"
#define POWER_DIAG_KEY       "stats"

typedef struct {
    uint32_t unplug_count;     /**< 检测到 USB 拔出次数 */
    uint32_t screen_off_count; /**< 拔线状态下熄屏次数 */
    uint32_t sleep_attempts;   /**< 进入深睡前写下的尝试次数 */
    uint8_t  stage;            /**< 1=拔线，2=拔线后熄屏，3=已尝试深睡 */
} power_diag_t;

static power_diag_t s_diag;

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
/** 运行期诊断日志间隔。深睡唤醒后的启动日志常常因为串口尚未接上而丢失，
    周期性打印 RTC 唤醒计数，可以在设备正常运行中确认深睡确实发生过。 */
#define DIAG_LOG_INTERVAL_MS    30000u
/** 深睡前留一点时间让日志镜像任务把最后几行写到 flash。 */
#define DEEP_SLEEP_LOG_GRACE_MS 100u

#define POWER_SENDER_ID         0x7001u

static bool     s_screen_on = true;
static bool     s_pmic_ready;
static bool     s_vbus_valid;
static bool     s_vbus_present;

/** 安全提示屏或结果屏在屏幕上：禁止熄屏，并强制点亮。 */
static volatile bool s_ui_block;
/** 闹钟正在响：禁止熄屏与深睡，强制点亮。 */
static volatile bool s_alarm_ringing;

/** 各来源的深睡暂缓请求；由 EVENT_POWER_HOLD 维护。 */
static bool     s_holds[4];

static volatile bool s_force_screen_on;
/** 仅当唤醒来源是触摸或 BOOT 时为 true：第一次输入只用于点亮屏幕。 */
static volatile bool s_wake_swallow_pending;

static uint32_t s_idle_since_ms;
static uint32_t s_screen_off_since_ms;
static uint32_t s_last_vbus_poll_ms;
static uint32_t s_last_diag_log_ms;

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
 * @brief 从 NVS 读取电源诊断计数
 *
 * @details
 * 传入参数：无
 * 做哪些处理：确保 NVS 已初始化；命名空间/键不存在或长度不符时清零。
 *            任何失败都只告警，绝不擦除分区。
 * 返回哪些值：无
 */
static void diag_load(void) {
    memset(&s_diag, 0, sizeof(s_diag));

    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS 初始化失败(%s)，电源诊断不可用", esp_err_to_name(err));
        return;
    }

    nvs_handle_t handle;
    if (nvs_open(POWER_DIAG_NAMESPACE, NVS_READONLY, &handle) != ESP_OK) {
        return;
    }
    size_t len = sizeof(s_diag);
    if (nvs_get_blob(handle, POWER_DIAG_KEY, &s_diag, &len) != ESP_OK ||
        len != sizeof(s_diag)) {
        memset(&s_diag, 0, sizeof(s_diag));
    }
    nvs_close(handle);
}

/**
 * @brief 把电源诊断计数写回 NVS
 *
 * @details
 * 传入参数：无
 * 做哪些处理：覆盖写 blob 并提交；失败只告警。
 * 返回哪些值：无
 */
static void diag_save(void) {
    nvs_handle_t handle;
    if (nvs_open(POWER_DIAG_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return;
    }
    if (nvs_set_blob(handle, POWER_DIAG_KEY, &s_diag, sizeof(s_diag)) == ESP_OK) {
        (void)nvs_commit(handle);
    }
    nvs_close(handle);
}

/**
 * @brief 任意 UI 操作：重置熄屏计时
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件（只用于调试时区分来源）
 *   - user_ctx: [in] 订阅上下文（未使用）
 * 做哪些处理：把空闲计时起点设为当前时刻。
 * 返回哪些值：无
 */
static void on_user_activity(const event_message_t *event_msg, void *user_ctx) {
    (void)event_msg;
    (void)user_ctx;
    s_idle_since_ms = now_ms();
}

/**
 * @brief UI 出现提示/结果屏（EVENT_UI_ACTIVITY）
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
    s_ui_block = true;
    s_force_screen_on = true;
    s_idle_since_ms = now_ms();
}

/**
 * @brief UI 回到没有任何提示/结果屏的状态（EVENT_UI_IDLE）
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
    s_ui_block = false;
    s_idle_since_ms = now_ms();
}

/**
 * @brief 熄屏期间检测到触摸或按键（EVENT_POWER_WAKE_REQUEST）
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件（未使用）
 *   - user_ctx: [in] 订阅上下文（未使用）
 * 做哪些处理：请求点亮屏幕，并标记这次输入只用于唤醒。
 * 返回哪些值：无
 */
static void on_wake_request(const event_message_t *event_msg, void *user_ctx) {
    (void)event_msg;
    (void)user_ctx;
    s_force_screen_on = true;
    s_wake_swallow_pending = true;
    s_idle_since_ms = now_ms();
}

/**
 * @brief 闹钟触发：强制点亮并禁止熄屏
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件（未使用）
 *   - user_ctx: [in] 订阅上下文（未使用）
 * 做哪些处理：标记响铃中，请求点亮屏幕。
 * 返回哪些值：无
 */
static void on_alarm_fired(const event_message_t *event_msg, void *user_ctx) {
    (void)event_msg;
    (void)user_ctx;
    s_alarm_ringing = true;
    s_force_screen_on = true;
    s_idle_since_ms = now_ms();
}

/**
 * @brief 闹钟被关闭：恢复空闲计时
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件（未使用）
 *   - user_ctx: [in] 订阅上下文（未使用）
 * 做哪些处理：清除响铃标志并重置熄屏计时。
 * 返回哪些值：无
 */
static void on_alarm_dismissed(const event_message_t *event_msg, void *user_ctx) {
    (void)event_msg;
    (void)user_ctx;
    s_alarm_ringing = false;
    s_idle_since_ms = now_ms();
}

/**
 * @brief 维护各功能对深睡的暂缓请求（EVENT_POWER_HOLD）
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件，data 指向 power_hold_event_t
 *   - user_ctx: [in] 订阅上下文（未使用）
 * 做哪些处理：按 source 记录 hold 状态；载荷非法时忽略并告警。
 * 返回哪些值：无
 */
static void on_power_hold(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    if (event_msg->data == NULL || event_msg->data_len < sizeof(power_hold_event_t)) {
        ESP_LOGW(TAG, "EVENT_POWER_HOLD 载荷非法，已忽略");
        return;
    }
    const power_hold_event_t *payload = (const power_hold_event_t *)event_msg->data;
    if (payload->source >= sizeof(s_holds) / sizeof(s_holds[0])) {
        ESP_LOGW(TAG, "未知的深睡暂缓来源 %u，已忽略", (unsigned)payload->source);
        return;
    }
    s_holds[payload->source] = payload->hold;
    ESP_LOGI(TAG, "深睡暂缓[%u] = %s", (unsigned)payload->source,
             payload->hold ? "保持" : "释放");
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
 *   1. 调用 display_hal_set_power(false)（亮度归零 + display off + sleep in）；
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
    if (s_vbus_valid && !s_vbus_present) {
        s_diag.screen_off_count++;
        s_diag.stage = 2;
        diag_save();
    }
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
        if (!usb) {
            s_diag.unplug_count++;
            s_diag.stage = 1;
            diag_save();
        }
        s_force_screen_on = true;
        s_idle_since_ms = now;
    }
}

/** 是否有任何功能要求暂缓深睡（例如闹钟已启用、音乐正在播放）。 */
static bool any_hold_active(void) {
    for (size_t i = 0; i < sizeof(s_holds) / sizeof(s_holds[0]); i++) {
        if (s_holds[i]) {
            return true;
        }
    }
    return false;
}

esp_err_t power_service_init(void) {
    diag_load();

    /* 一个回调订阅所有“用户还在操作”的事件，统一重置空闲计时。 */
    const uint32_t activity_events[] = {
        EVENT_UI_TOUCH_DOWN, EVENT_UI_TOUCH_MOVE, EVENT_UI_TOUCH_UP,
        EVENT_UI_TOUCH_LONG_PRESS, EVENT_UI_SWIPE_DOWN, EVENT_UI_SWIPE_RIGHT,
        EVENT_KEY_BOOT_DOWN, EVENT_KEY_BOOT_UP, EVENT_KEY_BOOT_LONG,
    };
    for (size_t i = 0; i < sizeof(activity_events) / sizeof(activity_events[0]); i++) {
        esp_err_t err = event_bus_subscribe(activity_events[i], on_user_activity, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "订阅事件 0x%04X 失败: %s",
                     (unsigned)activity_events[i], esp_err_to_name(err));
            return err;
        }
    }

    const struct {
        uint32_t        event_id;
        event_callback_t callback;
    } subscriptions[] = {
        { EVENT_UI_ACTIVITY,        on_ui_activity },
        { EVENT_UI_IDLE,            on_ui_idle },
        { EVENT_POWER_WAKE_REQUEST, on_wake_request },
        { EVENT_POWER_HOLD,         on_power_hold },
        { EVENT_TIMER_ALARM_FIRED,  on_alarm_fired },
        { EVENT_TIMER_ALARM_DISMISSED, on_alarm_dismissed },
    };
    for (size_t i = 0; i < sizeof(subscriptions) / sizeof(subscriptions[0]); i++) {
        esp_err_t err = event_bus_subscribe(subscriptions[i].event_id,
                                            subscriptions[i].callback, NULL);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "订阅事件 0x%04X 失败: %s",
                     (unsigned)subscriptions[i].event_id, esp_err_to_name(err));
            return err;
        }
    }

    s_pmic_ready = power_hal_pmic_ready();
    s_vbus_valid = false;
    s_vbus_present = false;
    s_last_vbus_poll_ms = 0;
    s_last_diag_log_ms = now_ms();

    bool usb = false;
    if (power_hal_is_usb_present(&usb) == ESP_OK) {
        s_vbus_valid = true;
        s_vbus_present = usb;
    }

    /* 启动时屏幕由 amoled_panel_init() 点亮；这里只建立计时基线。 */
    s_ui_block = false;
    s_alarm_ringing = false;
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
    ESP_LOGI(TAG, "NVS 电源诊断：拔线 %lu 次，拔线后熄屏 %lu 次，深睡尝试 %lu 次，阶段码 %u",
             (unsigned long)s_diag.unplug_count,
             (unsigned long)s_diag.screen_off_count,
             (unsigned long)s_diag.sleep_attempts,
             (unsigned)s_diag.stage);
    return ESP_OK;
}

void power_service_update(void) {
    const uint32_t now = now_ms();

    if ((int32_t)(now - s_last_diag_log_ms) >= (int32_t)DIAG_LOG_INTERVAL_MS) {
        s_last_diag_log_ms = now;
        ESP_LOGI(TAG, "运行诊断：RTC 深睡唤醒累计 %lu 次（本次上电以来），NVS 深睡尝试 %lu 次",
                 (unsigned long)power_hal_deep_wake_count(),
                 (unsigned long)s_diag.sleep_attempts);
    }

    poll_vbus(now);

    if (s_force_screen_on) {
        /* 只有“熄屏时被触摸/按键叫醒”才吞掉第一次输入；
           主机请求、闹钟与 USB 插拔导致的点亮不吞触摸。 */
        const bool swallow = !s_screen_on && s_wake_swallow_pending;
        s_force_screen_on = false;
        s_wake_swallow_pending = false;
        screen_on(swallow);
        /* screen_on() 刚把空闲计时重置为“比本帧 now 更晚”的时刻；若继续用
           同一个 now 做无符号减法会回绕，导致立刻再次熄屏。这一帧到此为止。 */
        return;
    }

    if (!s_screen_on) {
        /* 只在“PMIC 可读、确认未接 USB、熄屏已满延迟、没有功能暂缓深睡”
           时睡觉。任一条件不成立就继续等待，宁可不睡，也不在未知电源状态
           或用户还有事要做时睡死。 */
        if (!s_ui_block && !s_alarm_ringing && !any_hold_active() &&
            s_pmic_ready && s_vbus_valid && !s_vbus_present &&
            (int32_t)(now - s_screen_off_since_ms) >= (int32_t)DEEP_SLEEP_DELAY_MS) {
            ESP_LOGW(TAG, "熄屏满 %u 秒且未接 USB，进入深睡（触摸/BOOT 唤醒）",
                     (unsigned)(DEEP_SLEEP_DELAY_MS / 1000u));
            s_diag.sleep_attempts++;
            s_diag.stage = 3;
            diag_save();
            vTaskDelay(pdMS_TO_TICKS(DEEP_SLEEP_LOG_GRACE_MS));
            esp_err_t err = power_hal_enter_deep_sleep();
            ESP_LOGE(TAG, "深睡返回（%s），保持运行并重新等待",
                     esp_err_to_name(err));
            s_screen_off_since_ms = now;
        }
        return;
    }

    /* 提示/结果屏与闹钟响铃期间无论等多久都不会黑屏；其余界面按空闲计时熄屏。 */
    if (!s_ui_block && !s_alarm_ringing &&
        (int32_t)(now - s_idle_since_ms) >= (int32_t)SCREEN_OFF_TIMEOUT_MS) {
        screen_off();
    }
}

bool power_service_screen_is_on(void) {
    return s_screen_on;
}
