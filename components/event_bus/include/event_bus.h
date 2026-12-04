/**
 * @file event_bus.h
 * @brief 全局解耦事件总线头文件
 * @details 基于发布/订阅模型实现模块间的完全解耦机制，支持多订阅者动态注册与取消订阅。
 */

#ifndef EVENT_BUS_H
#define EVENT_BUS_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/*                              预定义系统事件 ID                            */
/* ========================================================================= */
#define EVENT_SYS_BOOT_COMPLETE         0x0001  /**< 系统引导及全服务初始化完成事件 */
#define EVENT_KEY_PRESSED               0x0010  /**< 物理按键 (BOOT / Power) 按下事件 */
#define EVENT_KEY_BOOT_DOWN             0x0011  /**< BOOT 按键按下（去抖后的按下沿，无载荷） */
#define EVENT_KEY_BOOT_UP               0x0012  /**< BOOT 按键松开（去抖后的松开沿，无载荷） */
#define EVENT_KEY_BOOT_LONG             0x0013  /**< BOOT 按键长按（按住满 800 ms 只发一次，无载荷） */
#define EVENT_BATTERY_UPDATE            0x0020  /**< PMIC 电池电量或充电状态变更事件 */
#define EVENT_RTC_TICK                  0x0030  /**< RTC 硬件秒/分 Tick 更新事件 */
#define EVENT_UI_SWIPE_DOWN             0x0040  /**< 从屏幕顶部下拉手势（无载荷） */
/* 0x0041 已停用：原"从底部上滑"，改为横向右滑返回（见 EVENT_UI_SWIPE_RIGHT）。
   编号留空不复用，避免旧固件的日志解读错位。 */
#define EVENT_UI_TOUCH_DOWN             0x0042  /**< 手指按下（载荷 ui_touch_payload_t） */
#define EVENT_UI_TOUCH_MOVE             0x0043  /**< 手指移动（载荷 ui_touch_payload_t，坐标有变化才发） */
#define EVENT_UI_TOUCH_UP               0x0044  /**< 手指抬起（载荷 ui_touch_payload_t，坐标为抬起点） */
#define EVENT_UI_SWIPE_RIGHT            0x0045  /**< 横向右滑手势（无载荷）：返回主界面 */
/**
 * @brief 触摸长按满 2 秒（载荷 ui_touch_payload_t，坐标为长按点）
 *
 * @details 每次按压只发一次。发出之后这次按压的 EVENT_UI_TOUCH_UP **不再发送**，
 *          订阅方不必再区分"长按"和"长按后松手"。
 */
#define EVENT_UI_TOUCH_LONG_PRESS       0x0046
/* 计时服务事件（0x0070–0x007F 段，载荷结构定义在 services/TimerService.h）。
   同步分发：载荷指针只在发布期间有效，订阅方必须当场拷贝。 */
#define EVENT_TIMER_COUNTDOWN_DONE      0x0070  /**< 倒计时归零（无载荷） */
#define EVENT_TIMER_ALARM_FIRED         0x0071  /**< 闹钟触发（载荷 timer_alarm_event_t） */
#define EVENT_TIMER_ALARM_DISMISSED     0x0072  /**< 闹钟被关闭（载荷 timer_alarm_event_t） */
#define EVENT_TIMER_STATE_CHANGED       0x0073  /**< 倒计时/秒表/闹钟状态变化（载荷 timer_state_event_t） */
#define EVENT_SECURITY_PROMPT_SHOWN     0x0100  /**< 安全确认弹窗已真正显示（无载荷） */
#define EVENT_SECURITY_PROMPT_HIDDEN    0x0101  /**< 安全确认弹窗已关闭（无载荷） */
/* 0x005x：电源与 UI 活动状态。PowerService 订阅它们来判定熄屏/深睡时机。
   0x004x 已被触摸手势占用，电源事件另起一段，避免与既有日志编号错位。 */
#define EVENT_UI_IDLE                   0x0050  /**< UI 回到空闲屏（可开始熄屏计时） */
#define EVENT_UI_ACTIVITY               0x0051  /**< UI 离开空闲屏或有新请求（禁止熄屏） */
#define EVENT_POWER_SCREEN_OFF          0x0052  /**< PowerService 已关闭显示输出，渲染应暂停 */
#define EVENT_POWER_SCREEN_ON           0x0053  /**< PowerService 已点亮显示；载荷 bool 表示是否吞掉本次唤醒输入 */
#define EVENT_POWER_WAKE_REQUEST        0x0054  /**< 熄屏期间检测到触摸/按键，请求点亮屏幕（无载荷） */
#define EVENT_POWER_HOLD                0x0055  /**< 某功能要求暂缓深睡；载荷 power_hold_event_t */
#define EVENT_NOTIFICATION_POSTED       0x0200  /**< 全局系统通知发布事件 */
#define EVENT_NETWORK_CONNECTED         0x0300  /**< 网络 (WiFi/BLE) 连接建立事件 */

/**
 * @brief 通用事件消息载荷结构体
 */
typedef struct {
    uint32_t event_id;      /**< 事件类型标识 ID */
    uint32_t sender_id;     /**< 发送者模块 ID */
    const void *data;       /**< 事件负载数据指针 */
    size_t data_len;        /**< 数据长度 (字节) */
} event_message_t;

/** EVENT_POWER_HOLD 的暂缓来源。 */
typedef enum {
    POWER_HOLD_TIMER_ALARM = 0, /**< 至少一个闹钟处于启用状态 */
    POWER_HOLD_TIMER_COUNTDOWN, /**< 倒计时运行或暂停（随时可能继续） */
    POWER_HOLD_TIMER_STOPWATCH, /**< 秒表运行或暂停 */
    POWER_HOLD_MUSIC,           /**< 音乐正在播放 */
} power_hold_source_t;

/** EVENT_POWER_HOLD 的载荷：source 取 power_hold_source_t，hold=true 表示请求暂缓深睡。 */
typedef struct {
    uint8_t source;  /**< power_hold_source_t */
    bool    hold;    /**< true=暂缓深睡；false=释放 */
} power_hold_event_t;

/**
 * @brief 事件回调函数指针类型
 * @param event_msg 事件消息结构体指针
 * @param user_ctx 用户在订阅时传入的自定义上下文指针
 */
typedef void (*event_callback_t)(const event_message_t *event_msg, void *user_ctx);

/**
 * @brief 初始化全局事件总线
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：分配互斥锁/信号量及初始化订阅者回调链表数据结构。
 * 返回哪些值：
 *   - ESP_OK: 事件总线初始化成功
 *   - ESP_ERR_NO_MEM: 内存分配失败
 */
esp_err_t event_bus_init(void);

/**
 * @brief 发布事件到总线
 * 
 * @details
 * 传入参数：
 *   - event_id: [in] 事件类型 ID (如 EVENT_KEY_PRESSED)
 *   - sender_id: [in] 发送者标识 ID
 *   - data: [in] 事件数据指针 (可为 NULL)
 *   - data_len: [in] 数据字节长度
 * 做哪些处理：加锁保护下检索已注册目标 event_id 的所有订阅者节点，依次触发其回调函数。
 * 返回哪些值：
 *   - ESP_OK: 事件发布分发成功
 *   - ESP_ERR_INVALID_ARG: data 非空但 data_len 为 0
 */
esp_err_t event_bus_publish(uint32_t event_id, uint32_t sender_id, const void *data, size_t data_len);

/**
 * @brief 订阅指定事件
 * 
 * @details
 * 传入参数：
 *   - event_id: [in] 目标事件 ID
 *   - cb: [in] 事件发生时的回调处理函数指针
 *   - user_ctx: [in] 传递给回调函数的自定义上下文指针
 * 做哪些处理：分配订阅节点结构，将其追加到指定 event_id 的订阅者链表尾部。
 * 返回哪些值：
 *   - ESP_OK: 订阅成功
 *   - ESP_ERR_INVALID_ARG: cb 为空
 *   - ESP_ERR_NO_MEM: 内存不足
 */
esp_err_t event_bus_subscribe(uint32_t event_id, event_callback_t cb, void *user_ctx);

/**
 * @brief 取消订阅指定事件
 * 
 * @details
 * 传入参数：
 *   - event_id: [in] 目标事件 ID
 *   - cb: [in] 原已注册的回调函数指针
 * 做哪些处理：在链表中搜寻并注销删除匹配的回调节点，释放节点内存。
 * 返回哪些值：
 *   - ESP_OK: 取消成功
 *   - ESP_ERR_NOT_FOUND: 未查找到匹配的订阅记录
 */
esp_err_t event_bus_unsubscribe(uint32_t event_id, event_callback_t cb);

#ifdef __cplusplus
}
#endif

#endif // EVENT_BUS_H
