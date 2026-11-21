/**
 * @file device_service.c
 * @brief 设备可调项（亮度 / 音量）服务实现
 *
 * @details
 * 本服务只做一件事：把百分比**下发给硬件**，并缓存最近一次成功下发的值。
 *
 * 它刻意**不碰 NVS**，也刻意不包含 SettingsService 的头文件：
 * CLAUDE.md 要求服务之间只通过 event_bus 通信、不得直接互相调用。
 * 持久化由 App 层负责——ControlApp 在 init() 里读回设置、在交互结束时落盘，
 * 分别调用本服务与 SettingsService（App → Service 是允许的方向）。
 * 这样也顺带解决了拖动时 ~100 Hz 写 NVS 的问题：setter 只下发，不写盘。
 * 两个缓存值只在 HAL 下发成功后更新，避免 getter 报出一个硬件并未接受的数。
 */

#include "services/DeviceService.h"
#include "hal_layer/display_hal.h"
#include "hal_layer/audio_hal.h"
#include "esp_log.h"

static const char *TAG = "DEVICE_SERVICE";

/** 当前已成功下发给硬件的值 */
static uint8_t s_brightness = DEVICE_SERVICE_DEFAULT_BRIGHTNESS;
static uint8_t s_volume     = DEVICE_SERVICE_DEFAULT_VOLUME;

/**
 * @brief 把百分比钳制到 0–100
 *
 * @details
 * 传入参数：
 *   - percent: [in] 原始百分比
 * 做哪些处理：大于 100 的一律按 100 处理；uint8_t 不会小于 0。
 * 返回哪些值：钳制后的百分比
 */
static uint8_t clamp_percent(uint8_t percent) {
    return (percent > 100) ? 100 : percent;
}

esp_err_t device_service_init(void) {
    esp_err_t first_err = ESP_OK;

    /* 开机先落到确定的默认值；App 若从 NVS 读到了用户设置，会在自己的
       init() 里随后覆盖。这里不读 NVS，理由见文件头。 */
    s_brightness = DEVICE_SERVICE_DEFAULT_BRIGHTNESS;
    s_volume     = DEVICE_SERVICE_DEFAULT_VOLUME;

    esp_err_t err = display_hal_set_brightness(s_brightness);
    if (err != ESP_OK) {
        if (first_err == ESP_OK) {
            first_err = err;
        }
        ESP_LOGW(TAG, "下发初始亮度 %u%% 失败: %s",
                 (unsigned)s_brightness, esp_err_to_name(err));
    }

    err = audio_hal_set_volume(s_volume);
    if (err != ESP_OK) {
        if (first_err == ESP_OK) {
            first_err = err;
        }
        ESP_LOGW(TAG, "下发初始音量 %u%% 失败: %s",
                 (unsigned)s_volume, esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "设备可调项已就绪（亮度 %u%%，音量 %u%%）",
             (unsigned)s_brightness, (unsigned)s_volume);
    return first_err;
}

uint8_t device_service_get_brightness(void) {
    return s_brightness;
}

esp_err_t device_service_set_brightness(uint8_t percent) {
    uint8_t value = clamp_percent(percent);

    esp_err_t err = display_hal_set_brightness(value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "下发亮度 %u%% 失败: %s",
                 (unsigned)value, esp_err_to_name(err));
        return err;
    }

    s_brightness = value;
    return ESP_OK;
}

uint8_t device_service_get_volume(void) {
    return s_volume;
}

esp_err_t device_service_set_volume(uint8_t percent) {
    uint8_t value = clamp_percent(percent);

    esp_err_t err = audio_hal_set_volume(value);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "下发音量 %u%% 失败: %s",
                 (unsigned)value, esp_err_to_name(err));
        return err;
    }

    s_volume = value;
    return ESP_OK;
}
