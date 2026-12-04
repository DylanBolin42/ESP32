/**
 * @file button_service.c
 * @brief BOOT 按键服务：去抖、边沿与长按事件
 *
 * @details
 * 只在主任务轮询（ui_service_update() 每 ~10 ms 调用一次），因此状态变量
 * 不需要加锁。原始电平来自 button_hal_is_pressed(BUTTON_BOOT)。
 *
 * 安全确认弹窗显示期间（收到 EVENT_SECURITY_PROMPT_SHOWN 之后），
 * BOOT 键由 CTAP2 的用户到场轮询接管。本服务不仅当时不发布事件，还会把
 * 那次物理按压整体标记为"已被 UI 消费"——否则弹窗在手指仍按住时关闭，
 * 松手/长按仍会被误当成 App 的操作。
 *
 * 弹窗状态通过 event_bus 订阅获得，而不是直接调用 UIService：服务之间只允许
 * 走事件总线（CLAUDE.md 的硬约束），否则两个服务的初始化顺序会变成隐式依赖。
 */

#include "services/ButtonService.h"
#include "hal_layer/button_hal.h"
#include "event_bus.h"
#include "esp_timer.h"
#include "esp_log.h"
#include <stdbool.h>
#include <stdint.h>

static const char *TAG = "BUTTON_SERVICE";

/** 电平需稳定这么久才算一次有效边沿 */
#define BUTTON_DEBOUNCE_MS  20u

/** 按住这么久发一次 EVENT_KEY_BOOT_LONG */
#define BUTTON_LONG_HOLD_MS 800u

/** 事件发送者标识（ButtonService） */
#define BUTTON_SENDER_ID    0x0002u

/* ---- 去抖与手势状态（只在主任务访问） ---- */
static bool     s_initialized;
static bool     s_raw_last;       /**< 上一次看到的原始电平 */
static bool     s_stable;         /**< 去抖后的稳定状态：true = 按住 */
static uint32_t s_raw_change_ms;  /**< 原始电平最近一次变化的时刻 */
static uint32_t s_press_ms;       /**< 稳定按下开始的时刻 */
static bool     s_long_fired;     /**< 本次按压的长按事件是否已发过 */
static bool     s_swallow_press;  /**< 本次按压已被弹窗流程消费，不再派发 */
static volatile bool s_prompt_active; /**< 安全弹窗是否在屏幕上（由事件总线更新） */
static volatile bool s_display_on = true; /**< 显示输出是否点亮（由电源事件维护） */

/**
 * @brief 跟踪安全弹窗的显示状态
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件消息（只关心 EVENT_SECURITY_PROMPT_SHOWN/HIDDEN）
 *   - user_ctx: [in] 未使用
 * 做哪些处理：在事件总线的发布任务上同步更新标志；本服务与 UIService 因此
 *            不需要互相包含头文件。
 * 返回哪些值：无
 */
static void on_security_prompt_event(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    if (event_msg->event_id == EVENT_SECURITY_PROMPT_SHOWN) {
        s_prompt_active = true;
    } else if (event_msg->event_id == EVENT_SECURITY_PROMPT_HIDDEN) {
        s_prompt_active = false;
    }
}

/**
 * @brief 跟踪显示输出开/关状态
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件（只关心 POWER_SCREEN_OFF / ON）
 *   - user_ctx: [in] 未使用
 * 做哪些处理：熄屏期间到来的按下只用于唤醒屏幕，不派发给 App。
 * 返回哪些值：无
 */
static void on_power_screen_event(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    s_display_on = (event_msg->event_id == EVENT_POWER_SCREEN_ON);
}

/**
 * @brief 取当前毫秒时基
 *
 * @details
 * 传入参数：无
 * 做哪些处理：esp_timer_get_time() 返回微秒，折算成毫秒。
 * 返回哪些值：开机以来的毫秒数（32 位回绕，但相邻差值的无符号运算仍正确）
 */
static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/**
 * @brief 发布一个无载荷的 BOOT 键事件
 *
 * @details
 * 传入参数：
 *   - event_id: [in] 事件 ID
 *   - name: [in] 事件名（仅用于日志）
 * 做哪些处理：调用 event_bus_publish()；失败只警告，不影响后续轮询。
 * 返回哪些值：无
 */
static void publish_boot_event(uint32_t event_id, const char *name) {
    esp_err_t err = event_bus_publish(event_id, BUTTON_SENDER_ID, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发布 %s 事件失败: %s", name, esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "BOOT 键事件：%s", name);
}

esp_err_t button_service_init(void) {
    /* 以当前电平作为"上一次原始电平"：开机时按键已按住的话，
       不会在第一次 poll 里被误判成一次新的按下。 */
    s_raw_last      = button_hal_is_pressed(BUTTON_BOOT);
    s_stable        = s_raw_last;
    s_raw_change_ms = now_ms();
    s_press_ms      = s_raw_change_ms;
    s_long_fired    = s_stable;   /* 开机就按着，不发长按 */
    s_swallow_press = s_stable;   /* 这次按压的松开沿也不派发 */
    s_prompt_active = false;
    s_initialized   = true;

    /* 订阅弹窗状态。失败只告警：最坏情况是弹窗期间按键事件仍派发给 App，
       而 CTAP2 侧的"先见松开"规则仍能防止静默确认。 */
    if (event_bus_subscribe(EVENT_SECURITY_PROMPT_SHOWN, on_security_prompt_event, NULL) != ESP_OK ||
        event_bus_subscribe(EVENT_SECURITY_PROMPT_HIDDEN, on_security_prompt_event, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "订阅安全弹窗事件失败，BOOT 路由可能不精确");
    }
    if (event_bus_subscribe(EVENT_POWER_SCREEN_OFF, on_power_screen_event, NULL) != ESP_OK ||
        event_bus_subscribe(EVENT_POWER_SCREEN_ON, on_power_screen_event, NULL) != ESP_OK) {
        ESP_LOGW(TAG, "订阅电源事件失败，熄屏时的 BOOT 唤醒可能不可用");
    }

    ESP_LOGI(TAG, "BOOT 按键服务已初始化（初始电平：%s）",
             s_raw_last ? "按住" : "松开");
    return ESP_OK;
}

void button_service_poll(void) {
    if (!s_initialized) {
        return;
    }

    const uint32_t now = now_ms();
    const bool raw = button_hal_is_pressed(BUTTON_BOOT);
    const bool display_on = s_display_on;
    const bool prompt_active = s_prompt_active;

    /* 原始电平变化：重新开始计去抖时间。 */
    if (raw != s_raw_last) {
        s_raw_last = raw;
        s_raw_change_ms = now;
    }

    /* 原始电平稳定够久，才认作一次有效边沿。 */
    if (s_stable != s_raw_last && (now - s_raw_change_ms) >= BUTTON_DEBOUNCE_MS) {
        s_stable = s_raw_last;

        if (s_stable) {
            /* 按下沿 */
            s_press_ms   = now;
            s_long_fired = false;
            if (prompt_active || !display_on) {
                /* 弹窗期间归 CTAP2；熄屏期间这次按压只用于唤醒屏幕。
                   整次按压（含松开与长按）都不再派发给 App。 */
                s_swallow_press = true;
                if (!display_on) {
                    esp_err_t err = event_bus_publish(EVENT_POWER_WAKE_REQUEST,
                                                      BUTTON_SENDER_ID, NULL, 0);
                    if (err != ESP_OK) {
                        ESP_LOGW(TAG, "发布唤醒请求失败: %s", esp_err_to_name(err));
                    }
                }
            } else {
                s_swallow_press = false;
                publish_boot_event(EVENT_KEY_BOOT_DOWN, "DOWN");
            }
        } else {
            /* 松开沿 */
            if (!s_swallow_press && !prompt_active && display_on) {
                publish_boot_event(EVENT_KEY_BOOT_UP, "UP");
            }
            s_swallow_press = false;
        }
    }

    /* 长按：每次按压只发一次。 */
    if (s_stable && !s_long_fired && (now - s_press_ms) >= BUTTON_LONG_HOLD_MS) {
        s_long_fired = true;
        if (!s_swallow_press && !prompt_active && display_on) {
            publish_boot_event(EVENT_KEY_BOOT_LONG, "LONG");
        }
    }
}
