/**
 * @file apps.cpp
 * @brief 应用集中注册与初始化实现
 *
 * @details
 * 应用列表由各功能分支在此追加。原来的 ClockApp / AIClientApp /
 * LinuxMonitorApp 三个占位 App 已删除：它们不绘制任何界面，却会出现在
 * 应用菜单里（菜单按注册表枚举），等于对用户撒谎。
 */

#include "esp_log.h"
#include "AppManager.h"
#include "MusicApp.h"

static const char *TAG = "APPS_INIT";

/**
 * @brief 注册并初始化所有板载独立应用
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 向 AppManager 注册本工程的全部 App 实例。注册顺序即应用菜单的显示
 *      顺序，有先后偏好时按偏好顺序注册；
 *   2. 调用 AppManager::beginEventRouting() 启动全局事件路由，并把
 *      AppNames::HOME 置为默认界面。
 * 返回哪些值：
 *   - ESP_OK: 注册与事件路由均成功
 *   - 其它: 事件订阅失败的错误码
 */
extern "C" esp_err_t apps_register_all(void) {
    auto &mgr = AppFramework::AppManager::getInstance();

    /* 各 App 在此注册，例如：
       mgr.registerApp(std::make_shared<Apps::HomeApp>()); */

    /* 音乐播放器：注册名必须恰好是 "music"（菜单按注册名枚举）。 */
    esp_err_t err = mgr.registerApp(std::make_shared<Apps::MusicApp>());
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "MusicApp 注册失败: %s", esp_err_to_name(err));
        return err;
    }

    err = mgr.beginEventRouting();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "全局事件路由启动失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 本分支没有 home / menu App。若最终合并的代码里存在 "home"，
       beginEventRouting() 已经把它排成默认界面，这里绝不能覆盖；只有在
       完全没有 home 时才退而把音乐播放器设为默认界面，避免屏幕停在
       空白的底屏上。 */
    if (mgr.findApp(AppFramework::AppNames::HOME) == nullptr) {
        mgr.requestSwitchTo("music");
    }

    ESP_LOGI(TAG, "App 注册完成（共 %u 个），已启动全局事件路由",
             (unsigned)mgr.getApps().size());
    return ESP_OK;
}
