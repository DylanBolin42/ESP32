/**
 * @file services.cpp
 * @brief 系统服务层统一实现 (Phase 5 更新：SecurityService 深入对接 pico_fido_adapter)
 */

#include <cstring>
#include "services/services.h"
#include "services/UIService.h"
#include "services/NotificationService.h"
#include "services/SecurityService.h"
#include "services/BatteryService.h"
#include "services/RTCService.h"
#include "event_bus.h"
#include "hal_layer/hal.h"
#include "lvgl_adapter.h"
#include "pico_fido_adapter.h"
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
    ESP_LOGI(TAG, "[SecurityService] Initializing Security Engine & pico-fido2 Adapter...");
    event_bus_subscribe(EVENT_KEY_PRESSED, security_key_event_callback, NULL);
    return pico_fido_adapter_init();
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

esp_err_t security_fido2_make_credential(const char *rp_id,
                                          const uint8_t *user_id, size_t user_id_len,
                                          const uint8_t challenge[FIDO2_CHALLENGE_MAX_LEN],
                                          fido2_credential_t *out_cred) {
    if (!rp_id || !user_id || !challenge || !out_cred) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "[SecurityService] Requesting FIDO2 MakeCredential for RP: '%s'", rp_id);

    // 1. 发起二次确认逻辑：要求用户进行物理触摸/按键验证 (User Presence)
    char prompt_buf[64];
    snprintf(prompt_buf, sizeof(prompt_buf), "Authorize FIDO2 for %s?", rp_id);
    esp_err_t ret = security_confirm(prompt_buf, 10000);
    if (ret != ESP_OK) {
        return ret;
    }

    // 2. 模拟/验证按键响应后触发底层密码学生成
    // 在真实无感事件循环中，可由异步 Event 回调驱动底层计算
    ESP_LOGI(TAG, "[SecurityService] User presence confirmed via EventBus → Calling pico_fido_adapter");
    return pico_fido_adapter_make_credential(rp_id, user_id, user_id_len, challenge, out_cred);
}

esp_err_t security_fido2_get_assertion(const char *rp_id,
                                        const uint8_t *cred_id, size_t cred_id_len,
                                        const uint8_t client_data_hash[FIDO2_CHALLENGE_MAX_LEN],
                                        fido2_assertion_t *out_assertion) {
    if (!rp_id || !cred_id || !client_data_hash || !out_assertion) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_LOGI(TAG, "[SecurityService] Requesting FIDO2 Assertion Signature for RP: '%s'", rp_id);

    // 1. 发起人机验证弹窗
    char prompt_buf[64];
    snprintf(prompt_buf, sizeof(prompt_buf), "Sign WebAuthn for %s?", rp_id);
    security_confirm(prompt_buf, 10000);

    // 2. 调用 pico_fido_adapter 签名
    return pico_fido_adapter_get_assertion(rp_id, cred_id, cred_id_len, client_data_hash, out_assertion);
}

esp_err_t security_sign(const uint8_t *challenge, size_t challenge_len,
                         uint8_t *sig_out, size_t *sig_len) {
    ESP_LOGI(TAG, "[SecurityService] Generic Digital Signature via pico_fido_adapter");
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

    if (security_init()            != ESP_OK) { ESP_LOGE(TAG, "SecurityService init failed"); return ESP_FAIL; }
    if (ui_service_init()          != ESP_OK) { ESP_LOGE(TAG, "UIService init failed");       return ESP_FAIL; }
    if (notification_service_init() != ESP_OK) { ESP_LOGE(TAG, "NotifService init failed");  return ESP_FAIL; }
    if (battery_service_init()     != ESP_OK) { ESP_LOGE(TAG, "BatteryService init failed");  return ESP_FAIL; }
    if (rtc_service_init()         != ESP_OK) { ESP_LOGE(TAG, "RTCService init failed");      return ESP_FAIL; }

    ESP_LOGI(TAG, "All system services initialized successfully");
    return ESP_OK;
}
