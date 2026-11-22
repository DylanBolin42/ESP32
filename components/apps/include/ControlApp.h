/**
 * @file ControlApp.h
 * @brief 下拉控制中心应用（亮度 / 音量 / 电池 / 蓝牙）
 *
 * @details
 * 名称必须恰好是 "control"（AppNames::CONTROL）：AppManager 的默认导航路由
 * 按名称查找本 App，从屏幕顶部下拉时自动切过来。因此本 App **不需要**自己
 * 监听下拉手势来打开面板，只需在面板内消费下拉手势以关闭。
 *
 * 界面通过 services/ui_draw.h 的保留模式原语绘制，不包含 lvgl.h，也不包含
 * hal_layer/ 或 drivers/ 头文件；亮度、音量、电池与蓝牙数据全部来自服务层。
 *
 * 蓝牙入口是**本 App 内部的第二个视图**（View::BLUETOOTH），不注册新的 App：
 * 面板里点 Bluetooth 进入全屏蓝牙页，Back / 右滑 / 短按 BOOT 回到面板。
 * 离开本 App（切到 home 等）时 AppManager 只调用 destroy()，再次 init() 总是
 * 从面板开始。
 */

#ifndef CONTROL_APP_H
#define CONTROL_APP_H

#include <stddef.h>
#include <stdint.h>

#include "App.h"
#include "UiWidgets.h"
#include "services/BleService.h"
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
     * @brief 处理触摸、下拉、右滑、BOOT 与蓝牙页交互
     *
     * @details
     * 传入参数：
     *   - event_msg: [in] 事件消息；触摸载荷只在回调期间有效，坐标必须拷走
     * 做哪些处理：
     *   - 面板视图：TOUCH_DOWN 命中蓝牙入口则进入蓝牙页；命中滑条则拖动；
     *     点面板外关闭区则关闭；TOUCH_UP 落盘；SWIPE_DOWN / BOOT_UP 回 home；
     *   - 蓝牙页：点 Scan/Stop、Disconnect、Back 与列表条目；右滑与 BOOT_UP
     *     回面板（不交给默认路由，避免直接跳回 home）。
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
    /** 本 App 的两个视图：控制面板与蓝牙全屏页 */
    enum class View {
        PANEL = 0,
        BLUETOOTH,
    };

    /** 当前正在拖动的滑条 */
    enum class DragTarget {
        NONE = 0,
        BRIGHTNESS,
        VOLUME,
    };

    /** 蓝牙页最多展示的设备数（与服务层上限一致） */
    static constexpr size_t kMaxDevices = BLE_SERVICE_MAX_DEVICES;

    /**
     * @brief 建立控制面板的静态界面对象
     *
     * @details
     * 传入参数：无
     * 做哪些处理：创建面板底色、标题、两个滑条、电池、蓝牙入口与关闭提示。
     * 返回哪些值：
     *   - ESP_OK: 全部对象创建成功
     *   - ESP_ERR_INVALID_STATE / ESP_FAIL: 清空画布或创建对象失败
     */
    esp_err_t buildUi();

    /**
     * @brief 建立蓝牙全屏页的静态界面对象
     *
     * @details
     * 传入参数：无
     * 做哪些处理：创建标题、状态行、连接名、Scan/Stop、Disconnect、Back、
     *             设备滚动列表与底部提示；列表初始为空。
     * 返回哪些值：
     *   - ESP_OK: 全部对象创建成功
     *   - ESP_FAIL: 任一对象创建失败
     */
    esp_err_t buildBluetoothUi();

    /**
     * @brief 从面板切到蓝牙页
     *
     * @details
     * 传入参数：无
     * 做哪些处理：作废面板句柄、清空画布、重建蓝牙页，再取一次设备快照。
     * 返回哪些值：无
     */
    void enterBluetoothPage();

    /**
     * @brief 从蓝牙页切回面板
     *
     * @details
     * 传入参数：无
     * 做哪些处理：销毁滚动列表句柄、清空画布、按当前状态重建面板，
     *             并强制刷新一次电池文本。
     * 返回哪些值：无
     */
    void enterPanel();

    /**
     * @brief 每帧推进蓝牙服务状态
     *
     * @details
     * 传入参数：无
     * 做哪些处理：调用 ble_service_poll()（内部每秒节流）；状态变化时
     *             就地更新状态文本，并在蓝牙页里强制刷新设备快照。
     *             不创建任何对象、不打日志。
     * 返回哪些值：无
     */
    void pollBluetooth();

    /**
     * @brief 就地更新蓝牙相关文本
     *
     * @details
     * 传入参数：无
     * 做哪些处理：更新面板状态、页面状态、连接名与 Scan/Stop 按钮文字；
     *             句柄为空（该视图未显示）时跳过。
     * 返回哪些值：无
     */
    void updateBluetoothTexts();

    /**
     * @brief 刷新设备快照（节流 1 秒）
     *
     * @details
     * 传入参数：
     *   - force: [in] true 表示忽略节流，立即读取
     * 做哪些处理：从服务层取快照；内容变化时更新 UiScrollList 的条目数。
     *             条目数不变但内容变化时用一次 set_count(n+1)/set_count(n)
     *             强制控件重排（UiWidgets 未暴露 invalidate；该技巧不改
     *             滚动偏移）。不创建对象、不打日志。
     * 返回哪些值：无
     */
    void refreshDevices(bool force);

    /**
     * @brief UiScrollList 的行文本回调
     *
     * @details
     * 传入参数：
     *   - ctx: [in] ControlApp 实例
     *   - index: [in] 设备下标
     *   - primary / secondary: [out] 主/次文本缓冲
     * 做哪些处理：主文本是设备名（没有则 "(unnamed)"），次文本是地址尾
     *             4 位与 RSSI。
     * 返回哪些值：无
     */
    static void bindDeviceRow(void *ctx, int index, char *primary,
                              size_t primary_cap, char *secondary,
                              size_t secondary_cap);

    /**
     * @brief 判断坐标是否落在矩形内
     *
     * @details
     * 传入参数：
     *   - x / y: [in] 触摸坐标
     *   - rx / ry / rw / rh: [in] 矩形
     * 做哪些处理：半开区间判断，供按钮命中使用。
     * 返回哪些值：
     *   - true: 在矩形内
     *   - false: 不在
     */
    static bool inRect(int32_t x, int32_t y, int32_t rx, int32_t ry,
                       int32_t rw, int32_t rh);

    /** 作废面板对象句柄并清掉未消费的脏标志 */
    void resetPanelHandles();

    /** 作废蓝牙页对象句柄与滚动列表 */
    void resetBluetoothHandles();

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
    /**
     * 从蓝牙页点 Back 回到面板时，随后的那次右滑要吃掉。
     *
     * @details Back 在 TOUCH_DOWN 生效，而右滑手势在松手后才判定；若不消费，
     *          "点 Back" 之后紧接的一个右滑会直接把控制中心关回主界面。
     *          标志在下一次面板按下时清除，未发生右滑也不会误伤后续手势。
     */
    bool       m_consume_panel_swipe{false};
    uint8_t    m_brightness{0};           /**< 界面显示的亮度 */
    uint8_t    m_volume{0};               /**< 界面显示的音量 */

    bool     m_brightness_dirty{false};   /**< 填充/数值文本待更新 */
    bool     m_volume_dirty{false};
    bool     m_battery_dirty{false};
    bool     m_battery_loaded{false};
    uint32_t m_last_battery_ms{0};        /**< 上次查询电池的时刻 */
    char     m_battery_text[48]{};        /**< 上次渲染的电池文本 */

    /* ---- 视图与蓝牙 ---- */
    View             m_view{View::PANEL};
    ui_item_handle_t m_panel_bt_status{nullptr};  /**< 面板里的蓝牙状态文本 */

    ui_item_handle_t m_page_status{nullptr};      /**< 蓝牙页状态行 */
    ui_item_handle_t m_page_conn_name{nullptr};   /**< 已连接设备名 */
    ui_item_handle_t m_scan_label{nullptr};       /**< Scan / Stop 按钮文字 */

    UiScrollList m_list{};                        /**< 蓝牙设备列表 */
    bool         m_list_created{false};
    int          m_list_count{0};                 /**< 上次 set_count 的值 */

    ble_service_device_t m_devices[kMaxDevices]{};/**< 最近一次设备快照 */
    size_t               m_device_count{0};
    uint32_t             m_last_device_refresh_ms{0};

    ble_service_state_t m_bt_state{BLE_SERVICE_OFF};
    bool                m_bt_state_known{false};  /**< 是否已同步过服务状态 */
};

}  // namespace Apps

#endif // CONTROL_APP_H
