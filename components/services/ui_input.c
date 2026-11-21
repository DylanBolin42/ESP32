/**
 * @file ui_input.c
 * @brief 主界面边缘手势识别（从顶部下拉 / 从底部上滑）
 *
 * @details
 * 状态机只在主任务上推进（ui_service_update() 每 ~10 ms 调用一次），
 * 因此不需要加锁。识别发生在"松开"这一刻：只看起点与终点的净位移，
 * 不关心中间路径，避免用户手指轻微抖动导致误判。
 */

#include "services/ui_input.h"
#include "services/ui_events.h"
#include "hal_layer/touch_hal.h"
#include "board_config.h"
#include "event_bus.h"
#include "esp_log.h"
#include <stdbool.h>
#include <stdint.h>

static const char *TAG = "UI_INPUT";

/** 从顶部多少像素内开始算"下拉"手势 */
#define SWIPE_TOP_ZONE_PX    60
/** 从底部多少像素内开始算"上滑"手势 */
#define SWIPE_BOTTOM_ZONE_PX 80
/** 纵向至少移动多少像素才算滑动 */
#define SWIPE_MIN_DY_PX      80
/** 横向移动超过这个值就不算纯纵向滑动 */
#define SWIPE_MAX_DX_PX      80

/** 事件发送者标识（UI 手势输入） */
#define UI_INPUT_SENDER_ID   0x0003u

/* ---- 手势状态（只在主任务访问） ---- */
static bool    s_tracking;      /**< 当前是否处于一次按下过程中 */
static int32_t s_start_x;       /**< 按下起点 */
static int32_t s_start_y;
static int32_t s_last_x;        /**< 最近一次按下的坐标 */
static int32_t s_last_y;
static bool    s_read_error;    /**< 上一次触摸读取是否失败（用于只警告一次） */
static volatile bool s_prompt_active; /**< 安全弹窗是否在屏幕上（由事件总线更新） */

/**
 * @brief 跟踪安全弹窗的显示状态
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件消息（只关心 EVENT_SECURITY_PROMPT_SHOWN/HIDDEN）
 *   - user_ctx: [in] 未使用
 * 做哪些处理：同步更新本模块的活跃标志。用事件而不是直接查询 UIService，
 *            保证服务之间只通过 event_bus 通信。
 * 返回哪些值：无
 */
static void on_security_prompt_event(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    if (event_msg->event_id == EVENT_SECURITY_PROMPT_SHOWN) {
        s_prompt_active = true;
    } else if (event_msg->event_id == EVENT_SECURITY_PROMPT_HIDDEN) {
        s_prompt_active = false;
    }
}

esp_err_t ui_input_init(void) {
    s_prompt_active = false;
    esp_err_t err = event_bus_subscribe(EVENT_SECURITY_PROMPT_SHOWN,
                                        on_security_prompt_event, NULL);
    if (err != ESP_OK) {
        return err;
    }
    return event_bus_subscribe(EVENT_SECURITY_PROMPT_HIDDEN,
                               on_security_prompt_event, NULL);
}

/**
 * @brief 发布一个触摸点事件
 *
 * @details
 * 传入参数：
 *   - event_id: [in] EVENT_UI_TOUCH_DOWN / MOVE / UP
 *   - x / y: [in] 屏幕坐标
 * 做哪些处理：安全弹窗活跃时不发布——那段时间的触摸属于 CTAP2 的确认流程，
 *            App 不该收到。载荷是栈上变量，靠 event_bus 的同步分发保证
 *            回调期间有效（订阅方必须拷走，不能存指针）。
 * 返回哪些值：无
 */
static void publish_touch(uint32_t event_id, int32_t x, int32_t y) {
    if (s_prompt_active) {
        return;
    }
    ui_touch_payload_t payload = {
        .x = (int16_t)x,
        .y = (int16_t)y,
    };
    esp_err_t err = event_bus_publish(event_id, UI_INPUT_SENDER_ID,
                                      &payload, sizeof(payload));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发布触摸事件 0x%04X 失败: %s", (unsigned)event_id, esp_err_to_name(err));
    }
}

/**
 * @brief 发布一个无载荷的 UI 手势事件
 *
 * @details
 * 传入参数：
 *   - event_id: [in] 事件 ID
 *   - name: [in] 事件名（仅用于日志）
 * 做哪些处理：调用 event_bus_publish()；失败只警告。
 * 返回哪些值：无
 */
static void publish_gesture(uint32_t event_id, const char *name) {
    esp_err_t err = event_bus_publish(event_id, UI_INPUT_SENDER_ID, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发布 %s 手势事件失败: %s", name, esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "识别到手势：%s", name);
}

/**
 * @brief 在松开时判定这次滑动属于哪种边缘手势
 *
 * @details
 * 传入参数：无（使用已记录的起点与终点）
 * 做哪些处理：按纵向/横向净位移与起点所在的边缘区域分类；
 *            命中则发布对应事件。安全弹窗活跃时直接丢弃。
 * 返回哪些值：无
 */
static void recognize_gesture(void) {
    if (s_prompt_active) {
        /* 弹窗正在问用户"确认/拒绝"，这次触摸属于 CTAP2 流程。 */
        return;
    }

    const int32_t dx = s_last_x - s_start_x;
    const int32_t dy = s_last_y - s_start_y;
    const int32_t adx = (dx < 0) ? -dx : dx;

    if (adx >= SWIPE_MAX_DX_PX) {
        return;   /* 横向位移太大，不是纵向手势 */
    }

    if (s_start_y <= SWIPE_TOP_ZONE_PX && dy > SWIPE_MIN_DY_PX) {
        publish_gesture(EVENT_UI_SWIPE_DOWN, "SWIPE_DOWN");
    } else if (s_start_y >= (BOARD_LCD_HEIGHT - SWIPE_BOTTOM_ZONE_PX) &&
               dy < -SWIPE_MIN_DY_PX) {
        publish_gesture(EVENT_UI_SWIPE_UP, "SWIPE_UP");
    }
}

void ui_input_poll(void) {
    touch_point_t p;

    esp_err_t err = touch_hal_read(&p);
    if (err != ESP_OK) {
        /* 只警告一次：触摸控制器掉线时，100 Hz 的重复警告会淹没其它日志。 */
        if (!s_read_error) {
            s_read_error = true;
            ESP_LOGW(TAG, "读取触摸失败: %s（后续失败不再重复打印）", esp_err_to_name(err));
        }
        return;
    }
    if (s_read_error) {
        s_read_error = false;
        ESP_LOGI(TAG, "触摸读取已恢复");
    }

    if (p.pressed) {
        if (!s_tracking) {
            s_tracking = true;
            s_start_x = p.x;
            s_start_y = p.y;
            publish_touch(EVENT_UI_TOUCH_DOWN, p.x, p.y);
        } else if (p.x != s_last_x || p.y != s_last_y) {
            publish_touch(EVENT_UI_TOUCH_MOVE, p.x, p.y);
        }
        s_last_x = p.x;
        s_last_y = p.y;
    } else if (s_tracking) {
        s_tracking = false;
        /* 抬起点用最近一次按下的坐标：控制器在松开那一帧通常已经不再报点。 */
        publish_touch(EVENT_UI_TOUCH_UP, s_last_x, s_last_y);
        recognize_gesture();
    }
}
