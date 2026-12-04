/**
 * @file hal.c
 * @brief HAL 统一初始化接口实现
 */

#include "hal_layer/hal.h"
#include "tca9554.h"
#include "esp_log.h"

static const char *TAG = "HAL_COMMON";

esp_err_t hal_init_all(void) {
    ESP_LOGI(TAG, "========== 正在初始化全部硬件抽象层 ==========");

    /* 必须排在显示之前：扩展器的 0/1/2 脚是触摸与显示的复位/供电，
       厂商触摸示例的顺序也是「扩展器 → 触摸 → 显示」。
       失败只告警不中止——显示与认证器不依赖它，但触摸会因此不可用。 */
    if (tca9554_init() != ESP_OK) {
        ESP_LOGW(TAG, "IO 扩展器初始化失败，触摸将不可用");
    }

    if (display_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "显示 HAL 初始化失败！");
        return ESP_FAIL;
    }

    /* 触摸排在扩展器与显示之后：芯片的复位/供电由扩展器控制，
       厂商 BSP 的顺序也是先显示后触摸。失败只告警——显示与认证器不依赖它。 */
    if (touch_hal_init() != ESP_OK) {
        ESP_LOGW(TAG, "触摸 HAL 初始化失败，触摸将不可用");
    }

    if (audio_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "音频 HAL 初始化失败！");
        return ESP_FAIL;
    }

    if (button_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "按键 HAL 初始化失败！");
        return ESP_FAIL;
    }

    if (rtc_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "RTC HAL 初始化失败！");
        return ESP_FAIL;
    }

    if (battery_hal_init() != ESP_OK) {
        ESP_LOGE(TAG, "电池 HAL 初始化失败！");
        return ESP_FAIL;
    }

    /* 电源 HAL 只读取 PMIC 状态；PMIC 不可用不中止启动，但会禁用自动深睡。 */
    if (power_hal_init() != ESP_OK) {
        ESP_LOGW(TAG, "电源 HAL 初始化失败，自动深睡将不可用");
    }

    ESP_LOGI(TAG, "全部 HAL 接口初始化完成。");
    return ESP_OK;
}
