/**
 * @file settings_service.c
 * @brief 系统配置参数存储服务（NVS 命名空间 "settings"）
 *
 * @details
 * 只做最朴素的键值持久化：字符串与 u8。所有 NVS 返回值都检查并向上传递，
 * 写入后立即 commit。
 *
 * ⚠️ 本文件刻意**不调用 nvs_flash_erase()**：
 * NVS 里可能还留着历史遗留的主密钥/凭据状态，而且 ctap2_glue_init() 在分区
 * 必须重建时会自己擦除并重建整个 NVS。本服务不是那个决策点，只报告错误并
 * 返回失败。副作用要说清楚：一旦 CTAP2 触发重建，settings 命名空间里的
 * 亮度/音量等设置也会一起消失——这是整分区重建的必然结果，不是本服务的缺陷。
 */

#include "services/SettingsService.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include <stdbool.h>

static const char *TAG = "SETTINGS_SERVICE";

/** 设置项统一放在这个 NVS 命名空间下 */
#define SETTINGS_NVS_NAMESPACE  "settings"

/** NVS 是否已成功初始化（false 时 get/set 一律返回 ESP_ERR_INVALID_STATE） */
static bool s_ready;

esp_err_t settings_service_init(void) {
    esp_err_t err = nvs_flash_init();

    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* 绝不在这里 nvs_flash_erase()：NVS 里可能还有历史遗留的凭据状态，
           而"要不要重建整个分区"是 CTAP2 组装点（main/ctap2_glue.c）的决定。
           本服务只报告失败，设置退化为不持久化。 */
        ESP_LOGE(TAG, "NVS 需要重建(%s)，本服务拒绝擦除分区；"
                      "设置将无法持久化，分区重建由 CTAP2 组装点负责",
                 esp_err_to_name(err));
        s_ready = false;
        return err;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 初始化失败: %s", esp_err_to_name(err));
        s_ready = false;
        return err;
    }

    /* 以读写方式打开一次，确认命名空间可用（不存在时会被创建）。 */
    nvs_handle_t handle;
    err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "打开设置命名空间 \"%s\" 失败: %s",
                 SETTINGS_NVS_NAMESPACE, esp_err_to_name(err));
        s_ready = false;
        return err;
    }
    nvs_close(handle);

    s_ready = true;
    ESP_LOGI(TAG, "设置存储已就绪（NVS 命名空间 \"%s\"）", SETTINGS_NVS_NAMESPACE);
    return ESP_OK;
}

esp_err_t settings_service_get_string(const char *key, char *out_buf, size_t buf_len) {
    if (key == NULL || out_buf == NULL || buf_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* 命名空间还没建立，等价于键不存在。 */
        return ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取设置 \"%s\" 时打开命名空间失败: %s",
                 key, esp_err_to_name(err));
        return err;
    }

    size_t len = buf_len;
    err = nvs_get_str(handle, key, out_buf, &len);
    nvs_close(handle);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取设置 \"%s\" 失败: %s", key, esp_err_to_name(err));
        return err;
    }
    return ESP_OK;
}

esp_err_t settings_service_set_string(const char *key, const char *value) {
    if (key == NULL || value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "写入设置 \"%s\" 时打开命名空间失败: %s",
                 key, esp_err_to_name(err));
        return err;
    }

    err = nvs_set_str(handle, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "写入设置 \"%s\" 失败: %s", key, esp_err_to_name(err));
        return err;
    }
    return ESP_OK;
}

esp_err_t settings_service_get_u8(const char *key, uint8_t *out, uint8_t default_value) {
    if (key == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = default_value;

    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* 命名空间还没建立：使用默认值，视为正常。 */
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取设置 \"%s\" 时打开命名空间失败: %s",
                 key, esp_err_to_name(err));
        return err;
    }

    err = nvs_get_u8(handle, key, out);
    nvs_close(handle);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* 键不存在：保持默认值，不当作错误。 */
        *out = default_value;
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取设置 \"%s\" 失败: %s", key, esp_err_to_name(err));
        *out = default_value;
        return err;
    }
    return ESP_OK;
}

esp_err_t settings_service_set_u8(const char *key, uint8_t value) {
    if (key == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    nvs_handle_t handle;
    esp_err_t err = nvs_open(SETTINGS_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "写入设置 \"%s\" 时打开命名空间失败: %s",
                 key, esp_err_to_name(err));
        return err;
    }

    err = nvs_set_u8(handle, key, value);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "写入设置 \"%s\" 失败: %s", key, esp_err_to_name(err));
        return err;
    }
    return ESP_OK;
}
