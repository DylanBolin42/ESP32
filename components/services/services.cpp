/**
 * @file services.cpp
 * @brief 系统服务层统一实现
 */

#include <cstring>
#include "services/services.h"
#include "services/UIService.h"
#include "services/NotificationService.h"
#include "services/BatteryService.h"
#include "services/RTCService.h"
#include "event_bus.h"
#include "hal_layer/hal.h"
#include "lvgl_adapter.h"
#include "services/ui_prompt.h"
#include "esp_log.h"

static const char *TAG = "SERVICES";

/** 显示输出是否点亮。PowerService 通过 EVENT_POWER_SCREEN_ON/OFF 维护它。 */
static bool s_display_on = true;

/* ========================================================================= */
/*                          内部状态变量                                     */
/* ========================================================================= */
/* ========================================================================= */
/*                          UIService 实现                                   */
/* ========================================================================= */

/* ---- 内部事件回调 ---- */

static void ui_on_notification_event(const event_message_t *event_msg, void *user_ctx) {
    if (!event_msg->data || event_msg->data_len < sizeof(notification_payload_t)) return;
    const notification_payload_t *notif = (const notification_payload_t *)event_msg->data;
    ESP_LOGI(TAG, "[UIService] 收到通知事件 → Toast: [%s] %s", notif->title, notif->body);
    ui_service_show_toast(notif->title, notif->body, 3000, UI_TOAST_POS_TOP);
}

/** PowerService 关闭显示后，主循环不再驱动 LVGL 与 QSPI 传输。 */
static void ui_on_screen_off(const event_message_t *event_msg, void *user_ctx) {
    (void)event_msg;
    (void)user_ctx;
    s_display_on = false;
}

/**
 * PowerService 点亮显示后恢复渲染。
 * 载荷为 true 时表示这次唤醒来自触摸/按键，第一次输入必须吞掉。
 */
static void ui_on_screen_on(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    bool swallow = true;
    if (event_msg->data != NULL && event_msg->data_len >= sizeof(bool)) {
        swallow = *(const bool *)event_msg->data;
    }
    s_display_on = true;
    lvgl_adapter_suppress_input(swallow);
    /* 面板 sleep-in 后显存可能已丢，唤醒时把最后一帧重新推一次。 */
    lvgl_adapter_request_full_refresh();
}

/* ---- 对外接口实现 ---- */

esp_err_t ui_service_init(void) {
    ESP_LOGI(TAG, "[UIService] 正在初始化 LVGL 界面框架...");

    // 初始化 LVGL 适配器（分配缓冲区并绑定 display_hal_flush 刷屏回调）
    esp_err_t ret = lvgl_adapter_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "[UIService] LVGL 适配器初始化失败: %s", esp_err_to_name(ret));
        return ret;
    }

    // 建立空闲底屏（黑）。没有弹窗时屏幕保持这个状态，而不是黑得与"没开机"无从区分。
    ui_prompt_init();


    // 通过 EventBus 订阅全局通知发布事件
    event_bus_subscribe(EVENT_NOTIFICATION_POSTED, ui_on_notification_event, NULL);

    // 电源服务控制显示开关：熄屏后停止 LVGL 与刷屏，唤醒后恢复。
    event_bus_subscribe(EVENT_POWER_SCREEN_OFF, ui_on_screen_off, NULL);
    event_bus_subscribe(EVENT_POWER_SCREEN_ON, ui_on_screen_on, NULL);

    ESP_LOGI(TAG, "[UIService] LVGL 界面框架就绪，事件订阅已注册");
    return ESP_OK;
}

esp_err_t ui_service_update(void) {
    if (!s_display_on) {
        return ESP_OK;
    }
    lvgl_adapter_tick();
    ui_prompt_update();
    return ESP_OK;
}

esp_err_t ui_service_show_toast(const char *title, const char *message,
                                 uint32_t duration_ms, ui_toast_position_t pos) {
    if (!title || !message) return ESP_ERR_INVALID_ARG;
    const char *pos_str = (pos == UI_TOAST_POS_TOP) ? "TOP" : "BOTTOM";
    ESP_LOGI(TAG, "[UIService] 弹出 Toast [%s]（%s，%ld 毫秒）: %s", title, pos_str, (long)duration_ms, message);
    return ESP_OK;
}

ui_canvas_handle_t ui_service_create_app_canvas(const char *app_name) {
    if (!app_name) return NULL;
    ESP_LOGI(TAG, "[UIService] 正在为 App 创建画布: %s", app_name);
    return (ui_canvas_handle_t)(void *)app_name;
}

esp_err_t ui_service_destroy_app_canvas(ui_canvas_handle_t canvas) {
    if (!canvas) return ESP_ERR_INVALID_ARG;
    ESP_LOGI(TAG, "[UIService] 正在销毁 App 画布");
    return ESP_OK;
}

/* ========================================================================= */
/*                        NotificationService 实现                           */
/* ========================================================================= */

esp_err_t notification_service_init(void) {
    ESP_LOGI(TAG, "[NotificationService] 已初始化");
    return ESP_OK;
}

esp_err_t notification_service_post(const char *title, const char *body,
                                     notification_priority_t prio) {
    if (!title || !body) return ESP_ERR_INVALID_ARG;

    notification_payload_t payload;
    strncpy(payload.title, title, sizeof(payload.title) - 1);
    payload.title[sizeof(payload.title) - 1] = '\0';
    strncpy(payload.body, body, sizeof(payload.body) - 1);
    payload.body[sizeof(payload.body) - 1] = '\0';
    payload.prio = prio;

    ESP_LOGI(TAG, "[NotificationService] 正在广播通知: '%s'", title);
    return event_bus_publish(EVENT_NOTIFICATION_POSTED, 0x6001, &payload, sizeof(payload));
}

/* ========================================================================= */
/*                          BatteryService 实现                              */
/* ========================================================================= */

esp_err_t battery_service_init(void) {
    ESP_LOGI(TAG, "[BatteryService] 已初始化");
    return ESP_OK;
}

esp_err_t battery_service_get_info(uint8_t *percent, bool *is_charging) {
    if (percent == NULL || is_charging == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bool usb_plugged = false;
    esp_err_t err = battery_hal_get_status(is_charging, &usb_plugged);
    if (err != ESP_OK) {
        return err;
    }
    return battery_hal_get_percentage(percent);
}

/* ========================================================================= */
/*                           RTCService 实现                                 */
/* ========================================================================= */

esp_err_t rtc_service_init(void) {
    ESP_LOGI(TAG, "[RTCService] 已初始化");
    return ESP_OK;
}

esp_err_t rtc_service_get_datetime(rtc_time_t *datetime) {
    return rtc_hal_get_time(datetime);
}

/* ========================================================================= */
/*                      全系统 Service 统一初始化                            */
/* ========================================================================= */

esp_err_t services_init_all(void) {
    ESP_LOGI(TAG, "========== 正在初始化全部系统服务 ==========");

    if (ui_service_init()          != ESP_OK) { ESP_LOGE(TAG, "UIService 初始化失败");       return ESP_FAIL; }
    /* 必须排在 UIService 之后：它要订阅 UIService 的空闲/活动事件。 */
    if (power_service_init()       != ESP_OK) { ESP_LOGW(TAG, "PowerService 初始化失败：熄屏/深睡不可用"); }
    if (notification_service_init() != ESP_OK) { ESP_LOGE(TAG, "NotificationService 初始化失败");  return ESP_FAIL; }
    if (battery_service_init()     != ESP_OK) { ESP_LOGE(TAG, "BatteryService 初始化失败");  return ESP_FAIL; }
    if (rtc_service_init()         != ESP_OK) { ESP_LOGE(TAG, "RTCService 初始化失败");      return ESP_FAIL; }

    ESP_LOGI(TAG, "全部系统服务初始化完成");
    return ESP_OK;
}
