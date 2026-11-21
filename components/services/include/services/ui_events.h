/**
 * @file ui_events.h
 * @brief UI 事件的数据契约（事件载荷结构体）
 *
 * @details
 * 这个头文件只放**数据结构**，不放任何服务接口。发布方（ui_input.c）与
 * 订阅方（AppManager）都包含它，因此它们是靠事件总线解耦的，而不是互相
 * 包含对方的头文件。
 *
 * 载荷指针只在 event_bus_publish() 调用期间有效：发布方传的是栈上变量，
 * 订阅方必须在这期间把需要的字段拷走，不得把指针存下来。
 */

#ifndef UI_EVENTS_H
#define UI_EVENTS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 触摸点载荷（EVENT_UI_TOUCH_DOWN / MOVE / UP 共用）
 */
typedef struct {
    int16_t x;  /**< 屏幕坐标，原点在左上角 */
    int16_t y;
} ui_touch_payload_t;

#ifdef __cplusplus
}
#endif

#endif // UI_EVENTS_H
