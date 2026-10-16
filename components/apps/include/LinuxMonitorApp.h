/**
 * @file LinuxMonitorApp.h
 * @brief Linux 桌面状态监视器 App 桩
 * @details 实时显示远程 Linux PC 或服务器的 CPU 使用率、内存占用、温度及网络速率。
 *          严格遵守应用层隔离原则，只依赖 App 框架与 UIService 画布。
 */

#ifndef LINUX_MONITOR_APP_H
#define LINUX_MONITOR_APP_H

#include "App.h"
#include "services/UIService.h"
#include "esp_log.h"

namespace Apps {

/**
 * @brief Linux 监控数据载荷结构体
 */
typedef struct {
    uint8_t cpu_usage_percent;  /**< CPU 使用率 (0-100) */
    uint8_t mem_usage_percent;  /**< 内存使用率 (0-100) */
    int8_t  cpu_temp_celsius;   /**< CPU 温度 (°C) */
} linux_sys_metrics_t;

class LinuxMonitorApp : public AppFramework::App {
public:
    LinuxMonitorApp() = default;
    ~LinuxMonitorApp() override = default;

    /**
     * @brief 初始化 Linux 监视器 App 并申请 UI 画布
     *
     * @details
     * 传入参数：无
     * 做哪些处理：向 UIService 申请专有绘制画布；初始化监控指标默认值。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     */
    esp_err_t init() override {
        m_canvas = ui_service_create_app_canvas(getName());
        m_state  = AppFramework::AppState::RUNNING;

        m_metrics.cpu_usage_percent = 25;
        m_metrics.mem_usage_percent = 42;
        m_metrics.cpu_temp_celsius  = 48;

        ESP_LOGI(getName(), "LinuxMonitorApp initialized with UI canvas");
        return ESP_OK;
    }

    /**
     * @brief 逻辑轮询更新（每帧调用）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：模拟/刷新监控指标平滑波动。
     * 返回哪些值：无
     */
    void update() override {
        // 模拟 CPU/内存波形微调
        m_metrics.cpu_usage_percent = (m_metrics.cpu_usage_percent + 1) % 100;
    }

    /**
     * @brief UI 帧绘制（每帧调用）
     *
     * @details
     * 传入参数：无
     * 做哪些处理：使用 m_canvas 句柄向 UIService 提交图表与监控仪表盘重绘请求。
     *             严禁在此直接包含或调用 lv_* 函数。
     * 返回哪些值：无
     */
    void draw() override {
        // 抽象 UI 绘制：使用 m_canvas 向 UIService 提交仪表盘渲染
    }

    /**
     * @brief 响应 EventBus 系统与网络监控事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息体指针
     * 做哪些处理：解析远程 PC 推送的 JSON/Binary 监控指标数据。
     * 返回哪些值：无
     */
    void onEvent(const event_message_t *event_msg) override {
        if (!event_msg) return;

        // 处理 telemetry 广播消息
        ESP_LOGI(getName(), "[Event] Metrics Event Received (CPU: %d%%, Mem: %d%%)",
                 m_metrics.cpu_usage_percent, m_metrics.mem_usage_percent);
    }

    /**
     * @brief 销毁应用并释放 UI 画布
     *
     * @details
     * 传入参数：无
     * 做哪些处理：调用 ui_service_destroy_app_canvas() 销毁画布。
     * 返回哪些值：无
     */
    void destroy() override {
        if (m_canvas) {
            ui_service_destroy_app_canvas(m_canvas);
            m_canvas = nullptr;
        }
        m_state = AppFramework::AppState::DESTROYED;
        ESP_LOGI(getName(), "LinuxMonitorApp destroyed, canvas released");
    }

    const char *getName() const override { return "LinuxMonitorApp"; }

private:
    linux_sys_metrics_t m_metrics{};
};

} // namespace Apps

#endif // LINUX_MONITOR_APP_H
