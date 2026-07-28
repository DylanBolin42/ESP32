/**
 * @file event_bus.cpp
 * @brief 线程安全的订阅/发布事件总线实现
 */

#include "event_bus.h"
#include <vector>
#include <mutex>
#include "esp_log.h"

static const char *TAG = "EVENT_BUS";

struct SubscriberNode {
    uint32_t event_id;
    event_callback_t cb;
    void *user_ctx;
};

static std::vector<SubscriberNode> s_subscribers;
static std::mutex s_bus_mutex;

esp_err_t event_bus_init(void) {
    std::lock_guard<std::mutex> lock(s_bus_mutex);
    s_subscribers.clear();
    ESP_LOGI(TAG, "Event Bus initialized (Thread-safe Pub/Sub ready)");
    return ESP_OK;
}

esp_err_t event_bus_publish(uint32_t event_id, uint32_t sender_id, const void *data, size_t data_len) {
    if (data != nullptr && data_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    event_message_t msg;
    msg.event_id = event_id;
    msg.sender_id = sender_id;
    msg.data = data;
    msg.data_len = data_len;

    std::vector<SubscriberNode> matched_targets;
    {
        std::lock_guard<std::mutex> lock(s_bus_mutex);
        for (const auto &node : s_subscribers) {
            if (node.event_id == event_id) {
                matched_targets.push_back(node);
            }
        }
    }

    ESP_LOGD(TAG, "Publishing Event ID 0x%04" PRIx32 " (Sender: 0x%" PRIx32 ") to %zu subscribers",
             event_id, sender_id, matched_targets.size());

    // 依次触发订阅回调
    for (const auto &target : matched_targets) {
        if (target.cb) {
            target.cb(&msg, target.user_ctx);
        }
    }

    return ESP_OK;
}

esp_err_t event_bus_subscribe(uint32_t event_id, event_callback_t cb, void *user_ctx) {
    if (!cb) return ESP_ERR_INVALID_ARG;

    std::lock_guard<std::mutex> lock(s_bus_mutex);
    for (const auto &node : s_subscribers) {
        if (node.event_id == event_id && node.cb == cb && node.user_ctx == user_ctx) {
            ESP_LOGW(TAG, "Event ID 0x%04" PRIx32 " already subscribed by this callback", event_id);
            return ESP_OK;
        }
    }

    s_subscribers.push_back({event_id, cb, user_ctx});
    ESP_LOGI(TAG, "Subscribed to Event ID 0x%04" PRIx32 " (Total Subscribers: %zu)", event_id, s_subscribers.size());
    return ESP_OK;
}

esp_err_t event_bus_unsubscribe(uint32_t event_id, event_callback_t cb) {
    if (!cb) return ESP_ERR_INVALID_ARG;

    std::lock_guard<std::mutex> lock(s_bus_mutex);
    for (auto it = s_subscribers.begin(); it != s_subscribers.end(); ++it) {
        if (it->event_id == event_id && it->cb == cb) {
            s_subscribers.erase(it);
            ESP_LOGI(TAG, "Unsubscribed Event ID 0x%04" PRIx32, event_id);
            return ESP_OK;
        }
    }

    return ESP_ERR_NOT_FOUND;
}
