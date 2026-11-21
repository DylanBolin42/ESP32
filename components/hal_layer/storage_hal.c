/**
 * @file storage_hal.c
 * @brief 存储 HAL 接口实现，对接 microSD 卡驱动
 *
 * @details
 * HAL 层只做转调与降级策略，不直接接触 SDMMC/FATFS API。
 */

#include "hal_layer/storage_hal.h"
#include "sdcard.h"
#include "esp_log.h"

static const char *TAG = "STORAGE_HAL";

esp_err_t storage_hal_init(void) {
    ESP_LOGI(TAG, "正在初始化存储 HAL（microSD）...");

    esp_err_t err = sdcard_mount();
    if (err != ESP_OK) {
        /* 本机主职责是 FIDO2 认证器，没插卡是正常状态：
           只告警并返回成功，不能因为一张可选的卡阻止设备启动。
           上层用 storage_hal_is_ready() 判断文件功能是否可用。 */
        ESP_LOGW(TAG, "SD 卡不可用（%s），存储功能降级，设备继续启动",
                 esp_err_to_name(err));
        return ESP_OK;
    }

    return ESP_OK;
}

esp_err_t storage_hal_mount(void) {
    return sdcard_mount();
}

esp_err_t storage_hal_unmount(void) {
    return sdcard_unmount();
}

bool storage_hal_is_ready(void) {
    return sdcard_is_mounted();
}

const char *storage_hal_mount_point(void) {
    return sdcard_mount_point();
}
