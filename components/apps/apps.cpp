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
#include "ControlApp.h"
#include "HomeApp.h"
#include "MenuApp.h"

static const char *TAG = "APPS_INIT";

/**
 * @brief 注册并初始化所有板载独立应用
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 向 AppManager 注册本工程的全部 App 实例；
 *   2. 调用 AppManager::beginEventRouting() 启动全局事件路由，并把
 *      AppNames::HOME 置为默认界面。
 * 返回哪些值：
 *   - ESP_OK: 注册与事件路由均成功
 *   - 其它: 注册失败或事件订阅失败的错误码
 */
extern "C" esp_err_t apps_register_all(void) {
    auto &mgr = AppFramework::AppManager::getInstance();

    /* 注册顺序即应用菜单的显示顺序：时钟主页必须排在第一位。 */
    esp_err_t err = mgr.registerApp(std::make_shared<Apps::HomeApp>());
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "注册 HomeApp 失败: %s", esp_err_to_name(err));
        return err;
    }

    err = mgr.registerApp(std::make_shared<Apps::MenuApp>());
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "注册 MenuApp 失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 控制中心：名称固定为 "control"，顶部下拉时由 AppManager 的默认路由切过来。 */
    err = mgr.registerApp(std::make_shared<Apps::ControlApp>());
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "注册 ControlApp 失败: %s", esp_err_to_name(err));
        return err;
    }

    err = mgr.beginEventRouting();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "全局事件路由启动失败: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "App 注册完成（共 %u 个），已启动全局事件路由",
             (unsigned)mgr.getApps().size());
    return ESP_OK;
}
