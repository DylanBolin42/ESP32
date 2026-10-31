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

    ESP_LOGI(TAG, "[UIService] LVGL 界面框架就绪，事件订阅已注册");
    return ESP_OK;
}

esp_err_t ui_service_update(void) {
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
    bool usb_plugged = false;
    battery_hal_get_percentage(percent);
    battery_hal_get_status(is_charging, &usb_plugged);
    return ESP_OK;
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
    if (notification_service_init() != ESP_OK) { ESP_LOGE(TAG, "NotificationService 初始化失败");  return ESP_FAIL; }
    if (battery_service_init()     != ESP_OK) { ESP_LOGE(TAG, "BatteryService 初始化失败");  return ESP_FAIL; }
    if (rtc_service_init()         != ESP_OK) { ESP_LOGE(TAG, "RTCService 初始化失败");      return ESP_FAIL; }

    ESP_LOGI(TAG, "全部系统服务初始化完成");
    return ESP_OK;
}
