/**
 * @file imu_service.c
 * @brief IMU 数据通道服务实现
 *
 * @details
 * 只做"取数 + 缓存 + 时间戳"，不参与任何物理计算。缓存让 App 在驱动暂时
 * 没有新样本（ESP_ERR_TIMEOUT，250 Hz 采样下属于正常现象）时仍能拿到
 * 上一帧的读数，而不必在动画里对错误码做特殊分支。
 */

#include "services/ImuService.h"
#include "hal_layer/imu_hal.h"
#include "esp_timer.h"
#include "esp_log.h"

static const char *TAG = "IMU_SERVICE";

/** 最近一次成功读数是否有效 */
static bool         s_have_sample;
/** 最近一次成功读数 */
static imu_sample_t s_last_sample;
/** 服务是否已成功初始化 */
static bool         s_ready;
/** 是否已经记录过一次读取错误，用于避免 100 Hz 刷屏 */
static bool         s_error_logged;

/**
 * @brief 取当前毫秒时基
 *
 * @details
 * 传入参数：无
 * 做哪些处理：esp_timer_get_time() 返回微秒，折算成毫秒并截断为 32 位。
 * 返回哪些值：开机以来的毫秒数
 */
static uint32_t now_ms(void) {
    return (uint32_t)(esp_timer_get_time() / 1000);
}

esp_err_t imu_service_init(void) {
    s_have_sample  = false;
    s_error_logged = false;

    esp_err_t err = imu_hal_init();
    if (err != ESP_OK) {
        s_ready = false;
        ESP_LOGW(TAG, "IMU 初始化失败: %s", esp_err_to_name(err));
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "IMU 数据服务已就绪");
    return ESP_OK;
}

bool imu_service_is_ready(void) {
    return s_ready;
}

esp_err_t imu_service_read(imu_sample_t *out) {
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    imu_data_t raw = {0};
    esp_err_t err = imu_hal_read(&raw);

    if (err == ESP_OK) {
        if (s_error_logged) {
            ESP_LOGI(TAG, "IMU 读取已恢复");
            s_error_logged = false;
        }
        s_last_sample.accel_x      = raw.accel_x;
        s_last_sample.accel_y      = raw.accel_y;
        s_last_sample.accel_z      = raw.accel_z;
        s_last_sample.gyro_x       = raw.gyro_x;
        s_last_sample.gyro_y       = raw.gyro_y;
        s_last_sample.gyro_z       = raw.gyro_z;
        s_last_sample.timestamp_ms = now_ms();
        s_have_sample              = true;

        *out = s_last_sample;
        return ESP_OK;
    }

    /* 没有新样本不是硬件故障：有缓存时照常交出去。 */
    if (err == ESP_ERR_TIMEOUT && s_have_sample) {
        *out = s_last_sample;
        return ESP_OK;
    }

    if (err != ESP_ERR_TIMEOUT && !s_error_logged) {
        s_error_logged = true;
        ESP_LOGW(TAG, "IMU 读取失败: %s（后续同类失败不再重复打印）",
                 esp_err_to_name(err));
    }

    if (s_have_sample) {
        *out = s_last_sample;
    }
    return err;
}
