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
#include "esp_log.h"

static const char *TAG = "SERVICES";

/* ========================================================================= */
/*                          内部状态变量                                     */
/* ========================================================================= */
static bool s_security_modal_visible   = false;

/* ========================================================================= */
/*                          UIService 实现                                   */
/* ========================================================================= */

/* ---- 内部事件回调 ---- */

static void ui_on_notification_event(const event_message_t *event_msg, void *user_ctx) {
    if (!event_msg->data || event_msg->data_len < sizeof(notification_payload_t)) return;
    const notification_payload_t *notif = (const notification_payload_t *)event_msg->data;
    ESP_LOGI(TAG, "[UIService] EVENT_NOTIFICATION_POSTED → Toast: [%s] %s", notif->title, notif->body);
    ui_service_show_toast(notif->title, notif->body, 3000, UI_TOAST_POS_TOP);
}

/* ---- 对外接口实现 ---- */

esp_err_t ui_service_init(void) {
    ESP_LOGI(TAG, "[UIService] Initializing LVGL UI Framework...");

    // 初始化 LVGL 适配器（分配缓冲区并绑定 display_hal_flush 刷屏回调）
    esp_err_t ret = lvgl_adapter_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "[UIService] LVGL adapter init failed: %d", ret);
        return ret;
    }

    // 显示 bring-up：LVGL 尚未接入，先用整屏纯红证明 QSPI 通路与面板初始化成功。
    // 看不到红色说明面板初始化或引脚不对，而不是"UI 还没写"。
    esp_err_t fill_ret = display_hal_fill(0xF800);
    if (fill_ret != ESP_OK) {
        // 显示只是附属功能，失败不应阻止认证器等核心功能启动
        ESP_LOGE(TAG, "[UIService] 显示 bring-up 填充失败: %s", esp_err_to_name(fill_ret));
    } else {
        ESP_LOGI(TAG, "[UIService] 显示 bring-up：整屏已填充红色");
    }

    // 通过 EventBus 订阅全局通知发布事件
    event_bus_subscribe(EVENT_NOTIFICATION_POSTED, ui_on_notification_event, NULL);

    ESP_LOGI(TAG, "[UIService] LVGL UI Framework ready, subscriptions registered");
    return ESP_OK;
}

esp_err_t ui_service_update(void) {
    lvgl_adapter_tick();
    return ESP_OK;
}

esp_err_t ui_service_show_toast(const char *title, const char *message,
                                 uint32_t duration_ms, ui_toast_position_t pos) {
    if (!title || !message) return ESP_ERR_INVALID_ARG;
    const char *pos_str = (pos == UI_TOAST_POS_TOP) ? "TOP" : "BOTTOM";
    ESP_LOGI(TAG, "[UIService] TOAST [%s] (%s, %ldms): %s", title, pos_str, (long)duration_ms, message);
    return ESP_OK;
}

esp_err_t ui_service_show_security_modal(const char *prompt, uint32_t timeout_ms) {
    if (!prompt) return ESP_ERR_INVALID_ARG;
    s_security_modal_visible = true;
    ESP_LOGI(TAG, "[UIService] SECURITY MODAL shown: '%s' (timeout: %ldms, press BOOT key to confirm)",
             prompt, (long)timeout_ms);
    return ESP_OK;
}

esp_err_t ui_service_dismiss_security_modal(void) {
    if (s_security_modal_visible) {
        s_security_modal_visible = false;
        ESP_LOGI(TAG, "[UIService] Security modal dismissed");
    }
    return ESP_OK;
}

ui_canvas_handle_t ui_service_create_app_canvas(const char *app_name) {
    if (!app_name) return NULL;
    ESP_LOGI(TAG, "[UIService] Creating canvas for App: %s", app_name);
    return (ui_canvas_handle_t)(void *)app_name;
}

esp_err_t ui_service_destroy_app_canvas(ui_canvas_handle_t canvas) {
    if (!canvas) return ESP_ERR_INVALID_ARG;
    ESP_LOGI(TAG, "[UIService] Destroying app canvas");
    return ESP_OK;
}

/* ========================================================================= */
/*                        NotificationService 实现                           */
/* ========================================================================= */

esp_err_t notification_service_init(void) {
    ESP_LOGI(TAG, "[NotificationService] Initialized");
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

    ESP_LOGI(TAG, "[NotificationService] Broadcasting notification: '%s'", title);
    return event_bus_publish(EVENT_NOTIFICATION_POSTED, 0x6001, &payload, sizeof(payload));
}

/* ========================================================================= */
/*                          BatteryService 实现                              */
/* ========================================================================= */

esp_err_t battery_service_init(void) {
    ESP_LOGI(TAG, "[BatteryService] Initialized");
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
    ESP_LOGI(TAG, "[RTCService] Initialized");
    return ESP_OK;
}

esp_err_t rtc_service_get_datetime(rtc_time_t *datetime) {
    return rtc_hal_get_time(datetime);
}

/* ========================================================================= */
/*                      全系统 Service 统一初始化                            */
/* ========================================================================= */

esp_err_t services_init_all(void) {
    ESP_LOGI(TAG, "========== Initializing All System Services ==========");

    if (ui_service_init()          != ESP_OK) { ESP_LOGE(TAG, "UIService init failed");       return ESP_FAIL; }
    if (notification_service_init() != ESP_OK) { ESP_LOGE(TAG, "NotifService init failed");  return ESP_FAIL; }
    if (battery_service_init()     != ESP_OK) { ESP_LOGE(TAG, "BatteryService init failed");  return ESP_FAIL; }
    if (rtc_service_init()         != ESP_OK) { ESP_LOGE(TAG, "RTCService init failed");      return ESP_FAIL; }

    ESP_LOGI(TAG, "All system services initialized successfully");
    return ESP_OK;
}
