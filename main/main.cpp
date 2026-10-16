/**
 * @file main.cpp
 * @brief 系统固件主入口 (Phase 6 更新：多 App 生命周期轮转与事件流集成)
 */

#include "esp_log.h"
#include "esp_task_wdt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "board.h"
#include "event_bus.h"
#include "hal_layer/hal.h"
#include "services/services.h"
#include "AppManager.h"
#include "ctap2/ctap2_logbuf.h"
#include "ctap2/ctap2_logflash.h"

static const char *TAG = "MAIN_ENTRY";

/** 主任务是否已成功注册进任务看门狗（只有 USB HID 模式会注册）。
 *  用于决定主循环要不要喂狗——未注册时调 esp_task_wdt_reset() 会报错刷屏。 */
static bool s_wdt_registered = false;

extern "C" esp_err_t apps_register_all(void);
/* 开发期串口 CTAP2 调试通道，实现在 ctap2_serial_debug.c */
extern "C" void ctap2_serial_debug_start(void);
/* CTAP2 与本板环境的接线（按键到场 + eFuse 派生主密钥），实现在 ctap2_glue.c */
extern "C" esp_err_t ctap2_glue_init(void);
/* USB HID / CTAPHID 传输的启动（含 TinyUSB 安装），实现在 ctap2_usb_glue.c */
extern "C" esp_err_t ctap2_usb_start(void);
/* 日志镜像的心跳状态填充，实现在 ctap2_usb_glue.c */
extern "C" void ctap2_usb_status(char *buf, size_t cap);

/**
 * @brief Phase 5 SecurityService & pico-fido2 解耦集成测试
 */
static void run_phase5_fido2_test(void) {
    ESP_LOGI(TAG, "---------------- Phase 5 FIDO2 Integration Test ----------------");

    uint8_t user_id[8] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    uint8_t challenge[32] = {0xAA};
    fido2_credential_t cred;

    ESP_LOGI(TAG, "[TEST] Step 1: Initiating security_fido2_make_credential for 'github.com'...");
    event_bus_publish(EVENT_KEY_PRESSED, 0x0010, NULL, 0);

    esp_err_t err = security_fido2_make_credential("github.com", user_id, sizeof(user_id), challenge, &cred);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "[TEST] Step 1 PASSED! Credential ID Length: %zu, Sign Counter: %ld",
                 cred.credential_id_len, (long)cred.sign_counter);
    }

    fido2_assertion_t assertion;
    uint8_t client_data_hash[32] = {0xBB};
    ESP_LOGI(TAG, "[TEST] Step 2: Initiating security_fido2_get_assertion for 'github.com'...");
    event_bus_publish(EVENT_KEY_PRESSED, 0x0010, NULL, 0);

    err = security_fido2_get_assertion("github.com", cred.credential_id, cred.credential_id_len,
                                        client_data_hash, &assertion);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "[TEST] Step 2 PASSED! Signature Length: %zu, New Sign Counter: %ld",
                 assertion.signature_len, (long)assertion.sign_counter);
    }

    ESP_LOGI(TAG, "------------------------------------------------------------------");
}

/**
 * @brief Phase 6 动态多 App 轮转与画布切换测试
 */
static void run_phase6_app_rotation_test(void) {
    ESP_LOGI(TAG, "================ Phase 6 App Lifecycle Test ================");
    auto &mgr = AppFramework::AppManager::getInstance();

    // 1. 切换到 ClockApp
    ESP_LOGI(TAG, "[Phase 6] Switching to ClockApp...");
    mgr.switchToApp("ClockApp");
    mgr.update(); // 触发 update & draw

    // 2. 切换到 AIClientApp
    ESP_LOGI(TAG, "[Phase 6] Switching to AIClientApp...");
    mgr.switchToApp("AIClientApp");
    mgr.update();

    // 3. 切换到 LinuxMonitorApp
    ESP_LOGI(TAG, "[Phase 6] Switching to LinuxMonitorApp...");
    mgr.switchToApp("LinuxMonitorApp");
    mgr.update();

    // 4. 切回默认 ClockApp 准备进入主循环
    ESP_LOGI(TAG, "[Phase 6] Switching back to ClockApp for main loop...");
    mgr.switchToApp("ClockApp");
    ESP_LOGI(TAG, "============================================================");
}

/**
 * @brief 系统主入口
 */
extern "C" void app_main(void) {
#if CONFIG_CTAP2_TRANSPORT_USB_HID
    /* 尽早挂钩子：USB 一旦交给 TinyUSB，串口控制台就没了，此后所有日志只能靠
       内存缓冲加 CTAPHID 的厂商命令取回。挂得越早，能追回的启动期信息越多。 */
    ctap2_logbuf_install();
#endif

    ESP_LOGI(TAG, "========== ESP32-S3 Desktop Terminal Booting ==========");

    if (board_init()        != ESP_OK) { ESP_LOGE(TAG, "BSP init failed!");       return; }
    if (event_bus_init()    != ESP_OK) { ESP_LOGE(TAG, "EventBus init failed!");  return; }
    if (hal_init_all()      != ESP_OK) { ESP_LOGE(TAG, "HAL init failed!");       return; }
    if (services_init_all() != ESP_OK) { ESP_LOGE(TAG, "Services init failed!");  return; }

    // 注册板载三款应用 (ClockApp, AIClientApp, LinuxMonitorApp)
    apps_register_all();

    // 发布系统启动完成事件
    event_bus_publish(EVENT_SYS_BOOT_COMPLETE, 0x0001, NULL, 0);

    // 发布系统欢迎通知
    notification_service_post("System Ready",
                               "ESP32-S3 Terminal Phase 6 Framework Ready (Clock/AI/Monitor)",
                               NOTIF_PRIO_HIGH);

    // 执行 Phase 5 安全验证
    run_phase5_fido2_test();

    // 执行 Phase 6 App 调度与画布生命周期轮转测试
    run_phase6_app_rotation_test();

    // 把 CTAP2 接到本板环境：注入 BOOT 键到场确认，主密钥由 eFuse 派生
    // （预置是单独的仪式，见 docs/mkek-provisioning.md）。必须先于串口调试通道，
    // 否则第一条 MakeCredential 会因为主密钥未就绪而被拒。
    if (ctap2_glue_init() != ESP_OK) {
        ESP_LOGE(TAG, "CTAP2 接线失败——认证器将拒绝签发凭据");
    }

    // 启动 CTAP2 的 USB 传输。刻意放在所有启动日志之后：
    // 密码学必须先在串口上（看得见日志、能用 python-fido2 完整驱动）验证过，
    // 再切到 USB HID——切过去之后串口控制台就没了，只剩内存日志缓冲。
#if CONFIG_CTAP2_TRANSPORT_USB_HID
    // 日志镜像要在 USB 之前起来：USB 一旦没能枚举成功，串口和 CTAPHID 就都
    // 指望不上了，那时唯一还能留下证据的地方就是 flash 里的这份镜像。
    if (!ctap2_logflash_start(ctap2_usb_status)) {
        ESP_LOGW(TAG, "日志镜像未启动——若 USB 也起不来，将没有任何事后取证手段");
    }

    // 把主任务注册进任务看门狗。
    //
    // 为什么要这么绕一道：板载 RTC 看门狗在应用卡死时只会复位芯片，不经过
    // panic handler，因此不留任何调用栈——上一轮排查正是卡在这里，只看到
    // "看门狗复位"和一个戛然而止的日志，无法判断卡在哪一层。
    // 注册进 TWDT 之后，主任务若在 USB 初始化里卡住，5 秒就会 panic 并把
    // 所有任务的栈写进 coredump，用 `idf.py coredump-info` 就能看到卡在哪。
    //
    // 代价是主循环必须按时"喂狗"，下面那行 esp_task_wdt_reset() 就是干这个的。
    esp_err_t wdt_err = esp_task_wdt_add(NULL);
    if (wdt_err == ESP_OK) {
        s_wdt_registered = true;
    } else {
        ESP_LOGW(TAG, "注册任务看门狗失败（%s）——卡死将只能靠 RTC 看门狗复位，无调用栈",
                 esp_err_to_name(wdt_err));
    }

    if (ctap2_usb_start() != ESP_OK) {
        ESP_LOGE(TAG, "USB 认证器启动失败——本设备不会出现在主机上");
    }
#else
    ctap2_serial_debug_start();
#endif

    ESP_LOGI(TAG, "========== System Boot Complete. Entering Main Loop ==========");

    // 主循环：驱动 UIService 图形渲染与 App 调度
    while (1) {
        if (s_wdt_registered) {
            esp_task_wdt_reset();                               // 喂狗（见上方注册处的说明）
        }
        ui_service_update();                                    // 驱动 LVGL 渲染
        AppFramework::AppManager::getInstance().update();       // 前台 App 状态更新与绘制
        vTaskDelay(pdMS_TO_TICKS(10));                          // ~100 Hz 调度帧率
    }
}
