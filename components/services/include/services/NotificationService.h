/**
 * @file NotificationService.h
 * @brief 系统全局通知服务
 */

#ifndef NOTIFICATION_SERVICE_H
#define NOTIFICATION_SERVICE_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NOTIF_PRIO_LOW = 0,
    NOTIF_PRIO_NORMAL = 1,
    NOTIF_PRIO_HIGH = 2,
} notification_priority_t;

/**
 * @brief 通知消息结构体
 */
typedef struct {
    char title[32];                 /**< 通知标题 */
    char body[128];                 /**< 通知正文 */
    notification_priority_t prio;   /**< 优先级 */
} notification_payload_t;

/**
 * @brief 初始化系统通知服务
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：分配内部通知队列与准备事件通道。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t notification_service_init(void);

/**
 * @brief 发送全局通知消息
 * 
 * @details
 * 传入参数：
 *   - title: [in] 通知标题
 *   - body: [in] 通知正文
 *   - prio: [in] 优先级
 * 做哪些处理：打包 notification_payload_t 数据结构，并通过 EventBus 广播 EVENT_NOTIFICATION_POSTED。
 * 返回哪些值：
 *   - ESP_OK: 发送成功
 */
esp_err_t notification_service_post(const char *title, const char *body, notification_priority_t prio);

#ifdef __cplusplus
}
#endif

#endif // NOTIFICATION_SERVICE_H
