/**
 * @file main.cpp
 * @brief 系统固件主入口 (Phase 4 更新：UI 画布与 App 生命周期全贯通)
 */

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board.h"
#include "event_bus.h"
#include "hal/hal.h"
#include "services/services.h"
#include "AppManager.h"
#include "ClockApp.h"

static const char *TAG = "MAIN_ENTRY";

extern "C" esp_err_t apps_register_all(void);

/**
 * @brief 注册所有业务 App 至 AppManager
 *
 * @details
 * 传入参数：无
 * 做哪些处理：实例化并注册 ClockApp、AIClientApp、LinuxMonitorApp。
 * 返回哪些值：
 *   - ESP_OK: 注册成功
 */
extern "C" esp_err_t apps_register_all(void) {
    auto &mgr = AppFramework::AppManager::getInstance();

    // 注册时钟 App
    mgr.registerApp(std::make_shared<Apps::ClockApp>());

    // 其他 App 后续 Phase 逐步接入
    ESP_LOGI("APPS", "All apps registered to AppManager");
    return ESP_OK;
}

/**
 * @brief 系统主入口
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. BSP 初始化（电源轨、I2C 总线）
 *   2. EventBus 初始化（线程安全 Pub/Sub）
 *   3. HAL 驱动层初始化（Display, Audio, Button, RTC, Battery）
 *   4. 全系统 Service 初始化（Security, UIService/LVGL, Notification, Battery, RTC）
 *   5. 注册 App 并切换至首个 App（ClockApp）
 *   6. 发布系统启动完成事件与欢迎通知
 *   7. 进入主循环：驱动 UIService Tick 与 AppManager 调度
 * 返回哪些值：无
 */
extern "C" void app_main(void) {
    ESP_LOGI(TAG, "========== ESP32-S3 Desktop Terminal Booting ==========");

    if (board_init()        != ESP_OK) { ESP_LOGE(TAG, "BSP init failed!");       return; }
    if (event_bus_init()    != ESP_OK) { ESP_LOGE(TAG, "EventBus init failed!");  return; }
    if (hal_init_all()      != ESP_OK) { ESP_LOGE(TAG, "HAL init failed!");       return; }
    if (services_init_all() != ESP_OK) { ESP_LOGE(TAG, "Services init failed!");  return; }

    apps_register_all();

    // 切换到时钟 App（Phase 4 首个带 UI 画布的 App）
    AppFramework::AppManager::getInstance().switchToApp("ClockApp");

    // 发布系统启动完成事件
    event_bus_publish(EVENT_SYS_BOOT_COMPLETE, 0x0001, NULL, 0);

    // 发布欢迎通知（将经由 EventBus → UIService → LVGL Toast 渲染）
    notification_service_post("System Ready",
                               "ESP32-S3 Desktop Terminal Phase 4 UI Framework Active",
                               NOTIF_PRIO_HIGH);

    ESP_LOGI(TAG, "========== System Boot Complete. Entering Main Loop ==========");

    // 主循环：UIService Tick + AppManager 调度
    while (1) {
        ui_service_update();                                    // 驱动 LVGL 渲染
        AppFramework::AppManager::getInstance().update();       // App 状态更新与绘制
        vTaskDelay(pdMS_TO_TICKS(10));                          // ~100 Hz 调度帧率
    }
}
