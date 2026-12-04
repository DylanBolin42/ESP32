/**
 * @file event_bus.h
 * @brief 全局解耦事件总线头文件
 * @details 基于发布/订阅模型实现模块间的完全解耦机制，支持多订阅者动态注册与取消订阅。
 */

#ifndef EVENT_BUS_H
#define EVENT_BUS_H

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/*                              预定义系统事件 ID                            */
/* ========================================================================= */
#define EVENT_SYS_BOOT_COMPLETE         0x0001  /**< 系统引导及全服务初始化完成事件 */
#define EVENT_KEY_PRESSED               0x0010  /**< 物理按键 (BOOT / Power) 按下事件 */
#define EVENT_BATTERY_UPDATE            0x0020  /**< PMIC 电池电量或充电状态变更事件 */
#define EVENT_RTC_TICK                  0x0030  /**< RTC 硬件秒/分 Tick 更新事件 */
/* 0x004x：电源与 UI 活动状态。PowerService 订阅它们来判定熄屏/深睡时机。 */
#define EVENT_UI_IDLE                   0x0040  /**< UI 回到空闲屏（可开始熄屏计时） */
#define EVENT_UI_ACTIVITY               0x0041  /**< UI 进入提示/结果屏或有新请求（禁止熄屏） */
#define EVENT_POWER_SCREEN_OFF          0x0042  /**< PowerService 已关闭显示输出，渲染应暂停 */
#define EVENT_POWER_SCREEN_ON           0x0043  /**< PowerService 已点亮显示；载荷 bool 表示是否吞掉本次唤醒输入 */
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
