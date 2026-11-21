/**
 * @file apps.cpp
 * @brief 应用集中注册与初始化实现
 *
 * @details
 * 应用列表由各功能分支在此追加。原来的 ClockApp / AIClientApp /
 * LinuxMonitorApp 三个占位 App 已删除：它们不绘制任何界面，却会出现在
 * 应用菜单里（菜单按注册表枚举），等于对用户撒谎。
 *
 * 注册顺序即应用菜单的显示顺序。home / menu / control 三个名字同时是
 * AppManager 默认路由的约定名称，写错不会崩，但路由会找不到它。
 */

#include <memory>

#include "esp_log.h"
#include "AppManager.h"
#include "AlarmApp.h"
#include "ControlApp.h"
#include "CountdownApp.h"
#include "HomeApp.h"
#include "MenuApp.h"
#include "MusicApp.h"
#include "RingApp.h"
#include "StopwatchApp.h"

static const char *TAG = "APPS_INIT";

/**
 * @brief 注册并初始化所有板载独立应用
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 按显示顺序向 AppManager 注册全部 App 实例；
 *   2. 调用 AppManager::beginEventRouting() 启动全局事件路由，并把
 *      AppNames::HOME 置为默认界面。
 * 返回哪些值：
 *   - ESP_OK: 注册与事件路由均成功
 *   - 其它: 注册失败或事件订阅失败的错误码
 */
extern "C" esp_err_t apps_register_all(void) {
    auto &mgr = AppFramework::AppManager::getInstance();

    /* 注册顺序即应用菜单的显示顺序：时钟主页排第一。控制中心不在这里——
       "control" 由顶部下拉手势经 AppManager 的默认路由进入，不是菜单项。 */
    const std::shared_ptr<AppFramework::App> apps[] = {
        std::make_shared<Apps::HomeApp>(),
        std::make_shared<Apps::MenuApp>(),
        std::make_shared<Apps::ControlApp>(),
        std::make_shared<Apps::CountdownApp>(),
        std::make_shared<Apps::StopwatchApp>(),
        std::make_shared<Apps::AlarmApp>(),
        std::make_shared<Apps::MusicApp>(),
        /* "ring" 不是用户入口：由 AppManager 在闹钟触发时强制切过去，
           应用菜单按名称跳过它（见 menu_app.cpp）。 */
        std::make_shared<Apps::RingApp>(),
    };

    for (const auto &app : apps) {
        esp_err_t err = mgr.registerApp(app);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "注册 App 失败: %s (%s)", app->getName(), esp_err_to_name(err));
            return err;
        }
    }

    esp_err_t err = mgr.beginEventRouting();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "全局事件路由启动失败: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "App 注册完成（共 %u 个），已启动全局事件路由",
             (unsigned)mgr.getApps().size());
    return ESP_OK;
}
