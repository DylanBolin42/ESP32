/**
 * @file MenuApp.h
 * @brief 应用菜单：按注册表自动枚举所有 App 的两列网格
 *
 * @details
 * 菜单不维护硬编码的应用列表：它遍历 `AppManager::getApps()`，跳过自己与
 * `control`（控制中心不是应用菜单项），因此其它分支注册的新 App 会自动出现。
 * 注册名必须恰好是 `AppNames::MENU`（"menu"）。
 *
 * 绘制只走 `services/ui_draw.h`；触摸坐标自行做矩形命中判定。
 */

#ifndef MENU_APP_H
#define MENU_APP_H

#include <string>
#include <vector>

#include "App.h"
#include "services/ui_draw.h"

namespace Apps {

/**
 * @brief 应用菜单 App
 */
class MenuApp : public AppFramework::App {
public:
    /**
     * @brief 申请画布并按注册表生成网格
     *
     * @details
     * 传入参数：无
     * 做哪些处理：创建全屏画布；遍历已注册 App，跳过 "menu" 与 "control"，
     *            生成两列圆角矩形 + 名称文本；超出可视区时只画前 8 个并告警。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布申请失败
     */
    esp_err_t init() override;

    /**
     * @brief 每帧更新（菜单为静态界面，无逻辑需要更新）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：无；条目只在 init() 里创建一次。
     * 返回哪些值：无
     */
    void update() override;

    /**
     * @brief 每帧绘制（内容由 ui_draw 保留模式对象维护，无需重画）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：无。
     * 返回哪些值：无
     */
    void draw() override;

    /**
     * @brief 处理触摸与 BOOT 键
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息；触摸载荷只在回调期间有效，坐标会先拷走
     * 做哪些处理：
     *   - 触摸点落在某个条目矩形内 → requestSwitchTo(该 App 名称)；
     *   - 触摸空白处 → requestSwitchTo("home")；
     *   - BOOT_DOWN → requestSwitchTo("home") 并消费事件。
     *   全部使用 requestSwitchTo()，真正的 destroy/init 由 AppManager 在下一帧执行。
     * 返回哪些值：
     *   - true: 已消费
     *   - false: 交给 AppManager 默认路由
     */
    bool onEvent(const event_message_t *event_msg) override;

    /**
     * @brief 销毁画布并清空条目
     *
     * @details
     * 传入参数：无
     * 做哪些处理：调用 ui_service_destroy_app_canvas() 并清空条目表；
     *            句柄随即置空，App 可安全地再次 init()。
     * 返回哪些值：无
     */
    void destroy() override;

    /**
     * @brief 返回注册名
     *
     * @details
     * 返回哪些值：`AppNames::MENU`（"menu"）
     */
    const char *getName() const override;

private:
    /** 一个可点击的菜单条目 */
    struct Entry {
        std::string name;  /**< 注册名，用于 requestSwitchTo */
        int32_t x;
        int32_t y;
        int32_t w;
        int32_t h;
    };

    /** 注册名 → 界面显示名；未知名称直接显示注册名 */
    static const char *display_name(const char *app_name);

    ui_canvas_handle_t   m_canvas {nullptr};
    std::vector<Entry>   m_entries;
};

} // namespace Apps

#endif // MENU_APP_H
