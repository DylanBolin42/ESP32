/**
 * @file ControlApp.h
 * @brief 下拉控制中心应用（亮度 / 音量 / 电池）
 *
 * @details
 * 名称必须恰好是 "control"（AppNames::CONTROL）：AppManager 的默认导航路由
 * 按名称查找本 App，从屏幕顶部下拉时自动切过来。因此本 App **不需要**自己
 * 监听下拉手势来打开面板，只需在面板内消费下拉手势以关闭。
 *
 * 界面通过 services/ui_draw.h 的保留模式原语绘制，不包含 lvgl.h，也不包含
 * hal_layer/ 或 drivers/ 头文件；亮度、音量与电池数据全部来自服务层。
 */

#ifndef CONTROL_APP_H
#define CONTROL_APP_H

#include <stdint.h>

#include "App.h"
#include "services/ui_draw.h"

namespace Apps {

/**
 * @brief 下拉控制中心：亮度滑条、音量滑条与电池状态
 */
class ControlApp : public AppFramework::App {
public:
    ControlApp() = default;
    ~ControlApp() override = default;

    /**
     * @brief 创建画布并建立静态界面
     *
     * @details
     * 传入参数：无
     * 做哪些处理：申请 App 画布；清空画布；从 DeviceService 读取当前亮度/
     *             音量；创建标题、两个滑条、电池状态与关闭提示；读一次电池。
     * 返回哪些值：
     *   - ESP_OK: 初始化成功
     *   - ESP_FAIL: 画布创建失败或任一绘制对象创建失败
     */
    esp_err_t init() override;

    /**
     * @brief 每帧更新
     *
     * @details
     * 传入参数：无
     * 做哪些处理：按需就地更新滑条填充/数值文本与电池文本；电池最多每秒
     *             查询一次。不创建任何新对象。
     * 返回哪些值：无
     */
    void update() override;

    /**
     * @brief 每帧绘制
     *
     * @details
     * 传入参数：无
     * 做哪些处理：本 App 使用保留模式对象，所有内容已在 init() 创建、
     *             在 update() 就地更新，因此这里不需要再做任何事。
     * 返回哪些值：无
     */
    void draw() override;

    /**
     * @brief 处理触摸、下拉与 BOOT 事件
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息；触摸载荷只在回调期间有效，坐标必须拷走
     * 做哪些处理：
     *   - TOUCH_DOWN：命中滑条判定区则开始拖动并立即应用；点面板外关闭区则关闭；
     *   - TOUCH_MOVE：拖动中按 x 继续更新并消费；
     *   - TOUCH_UP：应用最终值、落盘一次并结束拖动；
     *   - SWIPE_DOWN / BOOT_DOWN：消费并请求切回 "home"。
     * 返回哪些值：
     *   - true: 本 App 已消费该事件
     *   - false: 不处理，交给 AppManager 的默认路由
     */
    bool onEvent(const event_message_t *event_msg) override;

    /**
     * @brief 销毁画布并复位内部状态
     *
     * @details
     * 传入参数：无
     * 做哪些处理：销毁本 App 的画布（连带其中所有对象），把句柄与拖动状态
     *             复位，使本 App 可以安全地再次 init()。
     * 返回哪些值：无
     */
    void destroy() override;

    /**
     * @brief 取 App 名称
     *
     * @details
     * 传入参数：无
     * 做哪些处理：返回固定名称 "control"，与 AppNames::CONTROL 一致。
     * 返回哪些值：NUL 结尾的 App 名称
     */
    const char *getName() const override;

private:
    /** 当前正在拖动的滑条 */
    enum class DragTarget {
        NONE = 0,
        BRIGHTNESS,
        VOLUME,
    };

    /**
     * @brief 建立静态界面对象
     *
     * @details
     * 传入参数：无
     * 做哪些处理：创建面板底色、标题、两个滑条、电池文本与关闭提示。
     * 返回哪些值：
     *   - ESP_OK: 全部对象创建成功
     *   - ESP_ERR_INVALID_STATE / ESP_FAIL: 清空画布或创建对象失败
     */
    esp_err_t buildUi();

    /**
     * @brief 查询并刷新电池状态文本
     *
     * @details
     * 传入参数：
     *   - force: [in] true 表示忽略刷新间隔，立即查询
     * 做哪些处理：调用 battery_service_get_info()；成功时显示百分比与充电
     *             状态，没接电池（ESP_ERR_NOT_FOUND）显示 "No battery"，
     *             其它错误显示 "Battery --"。文本变化时才置脏标志。
     * 返回哪些值：无
     */
    void refreshBattery(bool force);

    /**
     * @brief 按触摸 x 坐标应用亮度
     *
     * @details
     * 传入参数：
     *   - x: [in] 屏幕 x 坐标（钳制到轨道范围）
     * 做哪些处理：换算成 0–100 后调用 DeviceService 下发；值未变则跳过，
     *             下发成功才更新本地值与脏标志。
     * 返回哪些值：无
     */
    void applyBrightnessFromX(int32_t x);

    /**
     * @brief 按触摸 x 坐标应用音量
     *
     * @details
     * 传入参数：
     *   - x: [in] 屏幕 x 坐标（钳制到轨道范围）
     * 做哪些处理：换算成 0–100 后调用 DeviceService 下发；值未变则跳过，
     *             下发成功才更新本地值与脏标志。
     * 返回哪些值：无
     */
    void applyVolumeFromX(int32_t x);

    /**
     * @brief 把 x 坐标换算成 0–100 百分比
     *
     * @details
     * 传入参数：
     *   - x: [in] 屏幕 x 坐标
     * 做哪些处理：按轨道起止位置线性映射并四舍五入，越界钳制到 0/100。
     * 返回哪些值：0–100 的百分比
     */
    uint8_t percentFromX(int32_t x) const;

    /**
     * @brief 判断触摸 y 是否落在某个滑条判定区内
     *
     * @details
     * 传入参数：
     *   - track_y: [in] 滑条轨道顶部 y
     *   - y: [in] 触摸 y
     * 做哪些处理：以轨道高度加纵向容差形成判定区。
     * 返回哪些值：
     *   - true: 落在判定区内
     *   - false: 不在
     */
    static bool inSliderZone(int32_t track_y, int32_t y);

    /**
     * @brief 判断触摸 x 是否在轨道的横向范围内（含少量容差）
     *
     * @details
     * 传入参数：
     *   - x: [in] 触摸 x
     * 做哪些处理：与轨道左右端点比较。
     * 返回哪些值：
     *   - true: 可以开始拖动
     *   - false: 不在轨道上
     */
    static bool inTrackX(int32_t x);

    /**
     * @brief 取当前毫秒时基
     *
     * @details
     * 传入参数：无
     * 做哪些处理：esp_timer_get_time() 返回微秒，折算成毫秒。
     * 返回哪些值：开机以来的毫秒数（32 位回绕对差值运算无影响）
     */
    static uint32_t nowMs();

    /** App 专属画布 */
    ui_canvas_handle_t m_canvas{nullptr};

    /* 需要就地更新的对象句柄 */
    ui_item_handle_t m_brightness_value{nullptr};
    ui_item_handle_t m_brightness_fill{nullptr};
    ui_item_handle_t m_volume_value{nullptr};
    ui_item_handle_t m_volume_fill{nullptr};
    ui_item_handle_t m_battery_value{nullptr};

    DragTarget m_drag{DragTarget::NONE};  /**< 当前拖动的滑条 */
    /**
     * 刚结束一次滑条拖动，随后若来一次右滑手势要吃掉它。
     *
     * @details 滑条本来就是横向拖动，用户把音量拖到 80% 再松手会产生一次
     *          EVENT_UI_SWIPE_RIGHT（位移足够长）；不消费的话面板会被莫名
     *          其妙地关掉。每次新的按下都把它清为 false。
     */
    bool       m_slider_swiped{false};
    uint8_t    m_brightness{0};           /**< 界面显示的亮度 */
    uint8_t    m_volume{0};               /**< 界面显示的音量 */

    bool     m_brightness_dirty{false};   /**< 填充/数值文本待更新 */
    bool     m_volume_dirty{false};
    bool     m_battery_dirty{false};
    bool     m_battery_loaded{false};
    uint32_t m_last_battery_ms{0};        /**< 上次查询电池的时刻 */
    char     m_battery_text[48]{};        /**< 上次渲染的电池文本 */
};

}  // namespace Apps

#endif // CONTROL_APP_H
