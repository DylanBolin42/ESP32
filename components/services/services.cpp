/**
 * @file services.cpp
 * @brief 系统服务层统一实现 (Phase 4 更新：UIService 全面接入 LVGL 适配层)
 */

#include <cstring>
#include "services/services.h"
#include "services/UIService.h"
#include "services/NotificationService.h"
#include "services/SecurityService.h"
#include "services/BatteryService.h"
#include "services/RTCService.h"
#include "event_bus.h"
#include "hal/hal.h"
#include "lvgl_adapter.h"
#include "esp_log.h"

static const char *TAG = "SERVICES";

/* ========================================================================= */
/*                          内部状态变量                                     */
/* ========================================================================= */
static bool s_security_confirm_pending = false;
static bool s_security_modal_visible   = false;

/* ========================================================================= */
/*                          SecurityService 实现                             */
/* ========================================================================= */

static void security_key_event_callback(const event_message_t *event_msg, void *user_ctx) {
    if (s_security_confirm_pending) {
        ESP_LOGI(TAG, "[SecurityService] KEY_PRESSED received → Human confirmation PASSED");
        s_security_confirm_pending = false;
        // 通知 UIService 关闭安全确认 Modal 弹窗
        ui_service_dismiss_security_modal();
    }
}

esp_err_t security_init(void) {
    ESP_LOGI(TAG, "[SecurityService] Initializing (pico-fido2 adapter placeholder)...");
    event_bus_subscribe(EVENT_KEY_PRESSED, security_key_event_callback, NULL);
    return ESP_OK;
}

esp_err_t security_confirm(const char *prompt_msg, uint32_t timeout_ms) {
    if (!prompt_msg) return ESP_ERR_INVALID_ARG;

    security_confirm_req_t req;
    strncpy(req.prompt_msg, prompt_msg, sizeof(req.prompt_msg) - 1);
    req.prompt_msg[sizeof(req.prompt_msg) - 1] = '\0';
    req.timeout_ms = timeout_ms;

    s_security_confirm_pending = true;
    ESP_LOGI(TAG, "[SecurityService] Publishing EVENT_SECURITY_CONFIRM: '%s'", prompt_msg);
    return event_bus_publish(EVENT_SECURITY_CONFIRM, 0x5001, &req, sizeof(req));
}

esp_err_t security_sign(const uint8_t *challenge, size_t challenge_len,
                         uint8_t *sig_out, size_t *sig_len) {
    ESP_LOGI(TAG, "[SecurityService] Digital Signature (Stub: pico-fido2 not yet integrated)");
    if (sig_len) *sig_len = 64;
    return ESP_OK;
}

esp_err_t security_reset(void) {
    ESP_LOGW(TAG, "[SecurityService] Resetting all security credentials");
    s_security_confirm_pending = false;
    return ESP_OK;
}

/* ========================================================================= */
/*                          UIService 实现                                   */
/* ========================================================================= */

/* ---- 内部事件回调 ---- */

static void ui_on_security_confirm_event(const event_message_t *event_msg, void *user_ctx) {
    if (!event_msg->data || event_msg->data_len < sizeof(security_confirm_req_t)) return;
    const security_confirm_req_t *req = (const security_confirm_req_t *)event_msg->data;
    ESP_LOGI(TAG, "[UIService] EVENT_SECURITY_CONFIRM received → Showing security modal: '%s'", req->prompt_msg);
    ui_service_show_security_modal(req->prompt_msg, req->timeout_ms);
}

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

    // 通过 EventBus 订阅安全确认请求事件
    event_bus_subscribe(EVENT_SECURITY_CONFIRM, ui_on_security_confirm_event, NULL);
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
    /*
     * 真实 LVGL 实现预留（Phase 4 接入 LVGL 源码后启用）：
     * lv_obj_t *toast = lv_obj_create(lv_scr_act());
     * lv_obj_set_size(toast, BOARD_LCD_WIDTH - 16, 48);
     * lv_label_set_text(label, message);
     * lv_anim_start(&anim);  // 淡入淡出动画
     */
    return ESP_OK;
}

esp_err_t ui_service_show_security_modal(const char *prompt, uint32_t timeout_ms) {
    if (!prompt) return ESP_ERR_INVALID_ARG;
    s_security_modal_visible = true;
    ESP_LOGI(TAG, "[UIService] SECURITY MODAL shown: '%s' (timeout: %ldms, press BOOT key to confirm)",
             prompt, (long)timeout_ms);
    /*
     * 真实 LVGL 实现预留：
     * lv_obj_t *overlay = lv_obj_create(lv_layer_top());
     * lv_obj_set_size(overlay, LV_PCT(100), LV_PCT(100));
     * lv_obj_t *modal = lv_obj_create(overlay);
     * lv_label_set_text(label_prompt, prompt);
     * lv_label_set_text(label_hint, "Press BOOT key to confirm");
     */
    return ESP_OK;
}

esp_err_t ui_service_dismiss_security_modal(void) {
    if (s_security_modal_visible) {
        s_security_modal_visible = false;
        ESP_LOGI(TAG, "[UIService] Security modal dismissed");
        /*
         * 真实 LVGL 实现预留：
         * lv_obj_del(s_modal_overlay);
         * s_modal_overlay = NULL;
         */
    }
    return ESP_OK;
}

ui_canvas_handle_t ui_service_create_app_canvas(const char *app_name) {
    if (!app_name) return NULL;
    ESP_LOGI(TAG, "[UIService] Creating canvas for App: %s", app_name);
    /*
     * 真实 LVGL 实现预留：
     * lv_obj_t *canvas = lv_obj_create(lv_scr_act());
     * lv_obj_set_size(canvas, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
     * return (ui_canvas_handle_t)canvas;
     */
    return (ui_canvas_handle_t)(void *)app_name; // 桩：返回非 NULL 占位
}

esp_err_t ui_service_destroy_app_canvas(ui_canvas_handle_t canvas) {
    if (!canvas) return ESP_ERR_INVALID_ARG;
    ESP_LOGI(TAG, "[UIService] Destroying app canvas");
    /*
     * 真实 LVGL 实现预留：
     * lv_obj_del((lv_obj_t*)canvas);
     */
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

    // 注意顺序：Security 先于 UI，因为 UIService 初始化时会订阅安全事件，
    // 而 Security 也需要在 UI 展示前注册其按键监听
    if (security_init()            != ESP_OK) { ESP_LOGE(TAG, "SecurityService init failed"); return ESP_FAIL; }
    if (ui_service_init()          != ESP_OK) { ESP_LOGE(TAG, "UIService init failed");       return ESP_FAIL; }
    if (notification_service_init() != ESP_OK) { ESP_LOGE(TAG, "NotifService init failed");  return ESP_FAIL; }
    if (battery_service_init()     != ESP_OK) { ESP_LOGE(TAG, "BatteryService init failed");  return ESP_FAIL; }
    if (rtc_service_init()         != ESP_OK) { ESP_LOGE(TAG, "RTCService init failed");      return ESP_FAIL; }

    ESP_LOGI(TAG, "All system services initialized successfully");
    return ESP_OK;
}
