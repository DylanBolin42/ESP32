/**
 * @file ble_service.c
 * @brief 蓝牙（BLE central）服务实现
 *
 * @details
 * 服务层只调用 hal_layer/ble_hal.h，不包含任何 NimBLE 头文件。内部状态由
 * portMUX 保护：getter 可能从任意任务调用，状态推进则集中在主任务的
 * ble_service_poll() 与 start/stop/connect/disconnect 接口上。
 *
 * 连接超时做两层：HAL 把 15 秒传给 ble_gap_connect()，这里是第二层——
 * 即使 NimBLE 的超时回调没有及时到达，服务也会取消连接并回到 IDLE。
 */

#include "services/BleService.h"

#include <string.h>

#include "freertos/FreeRTOS.h"

#include "esp_log.h"
#include "esp_timer.h"

#include "event_bus.h"
#include "hal_layer/ble_hal.h"

static const char *TAG = "BLE_SERVICE";

/** EVENT_NETWORK_CONNECTED 的发送者标识 */
#define BLE_SERVICE_SENDER_ID 0x0301u

static ble_service_state_t s_state = BLE_SERVICE_OFF;
static uint32_t            s_last_poll_ms;
static uint32_t            s_connect_started_ms;
static bool                s_last_connected;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/**
 * @brief 取当前毫秒时基
 *
 * @details
 * 传入参数：无
 * 做哪些处理：esp_timer_get_time() 返回微秒，折算成毫秒。
 * 返回哪些值：开机以来的毫秒数（32 位回绕对差值运算无影响）
 */
static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/**
 * @brief 在临界区内设置状态
 *
 * @details
 * 传入参数：
 *   - state: [in] 新状态
 * 做哪些处理：只改枚举值，不调用任何外部函数。
 * 返回哪些值：无
 */
static void set_state(ble_service_state_t state) {
    portENTER_CRITICAL(&s_lock);
    s_state = state;
    portEXIT_CRITICAL(&s_lock);
}

esp_err_t ble_service_init(void) {
    esp_err_t err = ble_hal_init();
    if (err != ESP_OK) {
        set_state(BLE_SERVICE_OFF);
        ESP_LOGW(TAG, "BLE HAL 不可用，蓝牙功能关闭");
        return ESP_FAIL;
    }

    portENTER_CRITICAL(&s_lock);
    s_state = BLE_SERVICE_IDLE;
    s_last_poll_ms = now_ms();
    s_connect_started_ms = 0;
    s_last_connected = false;
    portEXIT_CRITICAL(&s_lock);

    ESP_LOGI(TAG, "蓝牙服务已就绪（central，最长连接等待 %u 秒）",
             (unsigned)(BLE_SERVICE_CONNECT_TIMEOUT_MS / 1000));
    return ESP_OK;
}

void ble_service_poll(void) {
    const uint32_t now = now_ms();

    portENTER_CRITICAL(&s_lock);
    if ((uint32_t)(now - s_last_poll_ms) < BLE_SERVICE_POLL_INTERVAL_MS) {
        portEXIT_CRITICAL(&s_lock);
        return;
    }
    s_last_poll_ms = now;
    const ble_service_state_t state = s_state;
    const uint32_t connect_started_ms = s_connect_started_ms;
    const bool last_connected = s_last_connected;
    portEXIT_CRITICAL(&s_lock);

    if (state == BLE_SERVICE_OFF) {
        return;
    }

    const bool connected = ble_hal_is_connected();

    if (connected && !last_connected) {
        set_state(BLE_SERVICE_CONNECTED);
        portENTER_CRITICAL(&s_lock);
        s_last_connected = true;
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGI(TAG, "蓝牙已连接");
        esp_err_t err = event_bus_publish(EVENT_NETWORK_CONNECTED,
                                          BLE_SERVICE_SENDER_ID, NULL, 0);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "发布 EVENT_NETWORK_CONNECTED 失败: %s",
                     esp_err_to_name(err));
        }
        return;
    }

    if (!connected && last_connected) {
        set_state(BLE_SERVICE_IDLE);
        portENTER_CRITICAL(&s_lock);
        s_last_connected = false;
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGW(TAG, "蓝牙连接已断开");
        return;
    }

    if (!connected && state == BLE_SERVICE_CONNECTING) {
        /* 连接尝试已经结束却没有连上（例如对端拒绝、地址已失效）：
           HAL 的 connecting 标志已清零，不必白等 15 秒。 */
        if (!ble_hal_is_connecting()) {
            set_state(BLE_SERVICE_IDLE);
            ESP_LOGW(TAG, "蓝牙连接未建立（失败或被取消），已回到空闲");
            return;
        }
        if ((uint32_t)(now - connect_started_ms) >= BLE_SERVICE_CONNECT_TIMEOUT_MS) {
            esp_err_t err = ble_hal_disconnect();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "取消超时连接失败: %s", esp_err_to_name(err));
            }
            set_state(BLE_SERVICE_IDLE);
            ESP_LOGW(TAG, "蓝牙连接超时（%u 秒），已回到空闲",
                     (unsigned)(BLE_SERVICE_CONNECT_TIMEOUT_MS / 1000));
        }
    }
}

ble_service_state_t ble_service_get_state(void) {
    portENTER_CRITICAL(&s_lock);
    const ble_service_state_t state = s_state;
    portEXIT_CRITICAL(&s_lock);
    return state;
}

esp_err_t ble_service_start_scan(void) {
    const ble_service_state_t state = ble_service_get_state();

    if (state == BLE_SERVICE_OFF) {
        return ESP_ERR_INVALID_STATE;
    }
    if (state == BLE_SERVICE_SCANNING) {
        return ESP_OK;
    }
    if (state == BLE_SERVICE_CONNECTING || state == BLE_SERVICE_CONNECTED) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = ble_hal_start_scan();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "启动扫描失败: %s", esp_err_to_name(err));
        return err;
    }

    set_state(BLE_SERVICE_SCANNING);
    return ESP_OK;
}

esp_err_t ble_service_stop_scan(void) {
    const ble_service_state_t state = ble_service_get_state();
    if (state != BLE_SERVICE_SCANNING) {
        return ESP_OK;
    }

    esp_err_t err = ble_hal_stop_scan();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "停止扫描失败: %s", esp_err_to_name(err));
        return err;
    }

    set_state(BLE_SERVICE_IDLE);
    return ESP_OK;
}

esp_err_t ble_service_connect(const ble_service_device_t *device) {
    if (device == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const ble_service_state_t state = ble_service_get_state();
    if (state == BLE_SERVICE_CONNECTING || state == BLE_SERVICE_CONNECTED) {
        return ESP_ERR_INVALID_STATE;
    }
    if (state != BLE_SERVICE_IDLE && state != BLE_SERVICE_SCANNING) {
        return ESP_ERR_INVALID_STATE;
    }

    if (state == BLE_SERVICE_SCANNING) {
        /* 连接前先停扫描：本机只开一条连接，controller 活动数也按 2 配的。 */
        esp_err_t stop_err = ble_hal_stop_scan();
        if (stop_err != ESP_OK) {
            ESP_LOGW(TAG, "连接前停止扫描失败: %s", esp_err_to_name(stop_err));
            return stop_err;
        }
    }

    esp_err_t err = ble_hal_connect(device->addr, device->addr_type);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发起连接失败: %s", esp_err_to_name(err));
        set_state(BLE_SERVICE_IDLE);
        return err;
    }

    portENTER_CRITICAL(&s_lock);
    s_state = BLE_SERVICE_CONNECTING;
    s_connect_started_ms = now_ms();
    s_last_connected = false;
    portEXIT_CRITICAL(&s_lock);

    return ESP_OK;
}

esp_err_t ble_service_disconnect(void) {
    const ble_service_state_t state = ble_service_get_state();
    if (state == BLE_SERVICE_OFF || state == BLE_SERVICE_IDLE) {
        return ESP_OK;
    }

    esp_err_t err = ble_hal_disconnect();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "断开连接失败: %s", esp_err_to_name(err));
        return err;
    }

    portENTER_CRITICAL(&s_lock);
    s_state = BLE_SERVICE_IDLE;
    s_last_connected = false;
    s_connect_started_ms = 0;
    portEXIT_CRITICAL(&s_lock);

    return ESP_OK;
}

esp_err_t ble_service_get_scan_results(ble_service_device_t *out, size_t capacity,
                                       size_t *out_count) {
    if (out == NULL || out_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    ble_hal_device_t snapshot[BLE_SERVICE_MAX_DEVICES];
    size_t hal_count = 0;
    esp_err_t err = ble_hal_get_scan_results(snapshot, BLE_SERVICE_MAX_DEVICES,
                                             &hal_count);
    if (err != ESP_OK) {
        *out_count = 0;
        return err;
    }

    size_t n = hal_count;
    if (n > capacity) {
        n = capacity;
    }

    for (size_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        memcpy(out[i].addr, snapshot[i].addr, sizeof(out[i].addr));
        out[i].addr_type = snapshot[i].addr_type;
        out[i].connectable = snapshot[i].connectable;
        out[i].rssi = snapshot[i].rssi;
        memcpy(out[i].name, snapshot[i].name, sizeof(out[i].name));
        out[i].name[sizeof(out[i].name) - 1] = '\0';
    }

    *out_count = n;
    return ESP_OK;
}

esp_err_t ble_service_get_connected_name(char *buf, size_t capacity) {
    if (buf == NULL || capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    buf[0] = '\0';

    if (!ble_hal_is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    return ble_hal_get_connected_name(buf, capacity);
}

esp_err_t ble_service_get_status_text(char *buf, size_t capacity) {
    if (buf == NULL || capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    const char *text = "Off";
    switch (ble_service_get_state()) {
        case BLE_SERVICE_OFF:        text = "Off";          break;
        case BLE_SERVICE_IDLE:       text = "Idle";         break;
        case BLE_SERVICE_SCANNING:   text = "Scanning";     break;
        case BLE_SERVICE_CONNECTING: text = "Connecting...";break;
        case BLE_SERVICE_CONNECTED:  text = "Connected";    break;
        default:                     text = "Off";          break;
    }
    strncpy(buf, text, capacity - 1);
    buf[capacity - 1] = '\0';
    return ESP_OK;
}
