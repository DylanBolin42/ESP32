/**
 * @file ui_input.c
 * @brief 触摸输入解析：边缘手势、长按与触摸点事件
 *
 * @details
 * 状态机只在主任务上推进（ui_service_update() 每 ~10 ms 调用一次），
 * 因此不需要加锁。手势识别发生在"松开"这一刻：只看起点与终点的净位移，
 * 不关心中间路径，避免用户手指轻微抖动导致误判。
 *
 * 长按识别发生在**按住期间**：满 2 秒即发布一次 EVENT_UI_TOUCH_LONG_PRESS，
 * 并抑制本次按压的 EVENT_UI_TOUCH_UP。这样"进入编辑"这类动作只需要响应
 * 长按事件，不必再猜松开那一下算不算长按的尾巴。
 */

#include "services/ui_input.h"
#include "services/ui_events.h"
#include "hal_layer/touch_hal.h"
#include "event_bus.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdbool.h>
#include <stdint.h>

static const char *TAG = "UI_INPUT";

/** 从顶部多少像素内开始算"下拉"手势 */
#define SWIPE_TOP_ZONE_PX    60
/** 纵向至少移动多少像素才算下拉 */
#define SWIPE_MIN_DY_PX      80
/** 下拉手势允许的最大横向位移（超过就是横向滑动） */
#define SWIPE_MAX_DX_PX      80
/** 横向右滑至少移动多少像素才算返回手势 */
#define SWIPE_MIN_DX_PX      100
/** 横向右滑允许的最大纵向位移 */
#define SWIPE_MAX_DY_PX      60
/** 按住多久算长按（应用层的"点一下进入编辑"一律改成长按 2 秒） */
#define LONG_PRESS_MS        2000
/** 长按期间允许的手指抖动半径；超过就当作滑动，不再判长按 */
#define LONG_PRESS_TOL_PX    24

/** 事件发送者标识（UI 手势输入） */
#define UI_INPUT_SENDER_ID   0x0003u

/* ---- 手势状态（只在主任务访问） ---- */
static bool    s_tracking;      /**< 当前是否处于一次按下过程中 */
static int32_t s_start_x;       /**< 按下起点 */
static int32_t s_start_y;
static int32_t s_last_x;        /**< 最近一次按下的坐标 */
static int32_t s_last_y;
static int64_t s_down_us;       /**< 按下时刻（esp_timer 单调微秒） */
static bool    s_long_fired;    /**< 本次按压已经发过长按事件 */
static bool    s_read_error;    /**< 上一次触摸读取是否失败（用于只警告一次） */
static volatile bool s_prompt_active; /**< 安全弹窗是否在屏幕上（由事件总线更新） */
static volatile bool s_display_on = true; /**< 显示输出是否点亮（由电源事件维护） */
static bool    s_suppress_touch; /**< 唤醒那一次触摸：吞掉事件直到手指松开 */

/** 事件发送者标识（UI 手势输入） */
#define UI_POWER_WAKE_SENDER_ID 0x7002u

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

/**
 * @brief 跟踪显示输出开/关状态
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件（POWER_SCREEN_ON 的载荷是 bool，true 表示吞掉唤醒输入）
 *   - user_ctx: [in] 未使用
 * 做哪些处理：熄屏时记下状态；点亮时若要求吞输入，则屏蔽到手指松开。
 * 返回哪些值：无
 */
static void on_power_screen_event(const event_message_t *event_msg, void *user_ctx) {
    (void)user_ctx;
    if (event_msg->event_id == EVENT_POWER_SCREEN_OFF) {
        s_display_on = false;
        return;
    }
    s_display_on = true;
    if (event_msg->data != NULL && event_msg->data_len >= sizeof(bool) &&
        *(const bool *)event_msg->data) {
        s_suppress_touch = true;
    }
}

esp_err_t ui_input_init(void) {
    s_prompt_active = false;
    s_tracking = false;
    s_long_fired = false;
    esp_err_t err = event_bus_subscribe(EVENT_SECURITY_PROMPT_SHOWN,
                                        on_security_prompt_event, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = event_bus_subscribe(EVENT_SECURITY_PROMPT_HIDDEN,
                              on_security_prompt_event, NULL);
    if (err != ESP_OK) {
        return err;
    }
    err = event_bus_subscribe(EVENT_POWER_SCREEN_OFF,
                              on_power_screen_event, NULL);
    if (err != ESP_OK) {
        return err;
    }
    return event_bus_subscribe(EVENT_POWER_SCREEN_ON,
                               on_power_screen_event, NULL);
}

/**
 * @brief 发布一个触摸点事件
 *
 * @details
 * 传入参数：
 *   - event_id: [in] EVENT_UI_TOUCH_DOWN / MOVE / UP / LONG_PRESS
 *   - x / y: [in] 屏幕坐标
 * 做哪些处理：安全弹窗活跃时不发布——那段时间的触摸属于 CTAP2 的确认流程，
 *            App 不该收到。载荷是栈上变量，靠 event_bus 的同步分发保证
 *            回调期间有效（订阅方必须拷走，不能存指针）。
 * 返回哪些值：无
 */
static void publish_touch(uint32_t event_id, int32_t x, int32_t y) {
    if (s_prompt_active || s_suppress_touch) {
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
    if (s_suppress_touch) {
        return;
    }
    esp_err_t err = event_bus_publish(event_id, UI_INPUT_SENDER_ID, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发布 %s 手势事件失败: %s", name, esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "识别到手势：%s", name);
}

/**
 * @brief 在松开时判定这次滑动属于哪种手势
 *
 * @details
 * 传入参数：无（使用已记录的起点与终点）
 * 做哪些处理：按纵向/横向净位移分类：
 *            - 起点在顶部 60 px 内、明显向下 ⇒ EVENT_UI_SWIPE_DOWN；
 *            - 明显向右、纵向位移很小 ⇒ EVENT_UI_SWIPE_RIGHT（返回主界面）。
 *            命中则发布对应事件。安全弹窗活跃时直接丢弃。
 * 返回哪些值：无
 * @note 原来"从底部上滑返回"的识别已删除，返回手势改为右滑。水平拖动
 *       较多的界面（例如控制中心的滑条）必须自己消费 EVENT_UI_SWIPE_RIGHT，
 *       否则松开滑条会被当成一次返回。
 */
static void recognize_gesture(void) {
    if (s_prompt_active) {
        /* 弹窗正在问用户"确认/拒绝"，这次触摸属于 CTAP2 流程。 */
        return;
    }

    const int32_t dx = s_last_x - s_start_x;
    const int32_t dy = s_last_y - s_start_y;
    const int32_t adx = (dx < 0) ? -dx : dx;
    const int32_t ady = (dy < 0) ? -dy : dy;

    if (dx >= SWIPE_MIN_DX_PX && ady <= SWIPE_MAX_DY_PX) {
        publish_gesture(EVENT_UI_SWIPE_RIGHT, "SWIPE_RIGHT");
        return;
    }

    if (adx >= SWIPE_MAX_DX_PX) {
        return;   /* 横向位移太大，不是纵向手势 */
    }

    if (s_start_y <= SWIPE_TOP_ZONE_PX && dy > SWIPE_MIN_DY_PX) {
        publish_gesture(EVENT_UI_SWIPE_DOWN, "SWIPE_DOWN");
    }
}

/**
 * @brief 按住期间推进长按计时
 *
 * @details
 * 传入参数：
 *   - x / y: [in] 当前触点坐标
 * 做哪些处理：距按下已满 LONG_PRESS_MS 且期间没有离开起点 LONG_PRESS_TOL_PX
 *            时发布一次 EVENT_UI_TOUCH_LONG_PRESS，并置 s_long_fired。
 *            发出之后本次按压的 TOUCH_UP 不再发布（见 ui_input_poll）。
 * 返回哪些值：无
 */
static void poll_long_press(int32_t x, int32_t y) {
    if (s_long_fired || s_prompt_active) {
        return;
    }

    const int64_t elapsed_us = esp_timer_get_time() - s_down_us;
    if (elapsed_us < (int64_t)LONG_PRESS_MS * 1000) {
        return;
    }

    const int32_t dx = (x > s_start_x) ? (x - s_start_x) : (s_start_x - x);
    const int32_t dy = (y > s_start_y) ? (y - s_start_y) : (s_start_y - y);
    if (dx > LONG_PRESS_TOL_PX || dy > LONG_PRESS_TOL_PX) {
        return;   /* 手指已经移开：这是拖动，不是长按 */
    }

    s_long_fired = true;
    ESP_LOGI(TAG, "识别到长按（%d ms）", LONG_PRESS_MS);
    publish_touch(EVENT_UI_TOUCH_LONG_PRESS, x, y);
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
            s_down_us = esp_timer_get_time();
            s_long_fired = false;

            if (!s_display_on) {
                /* 熄屏期间的第一次触摸只负责点亮屏幕；请求发出后吞掉整次
                   按压，直到手指松开，避免把唤醒动作当成点击/长按。 */
                s_suppress_touch = true;
                esp_err_t pub_err = event_bus_publish(EVENT_POWER_WAKE_REQUEST,
                                                      UI_POWER_WAKE_SENDER_ID, NULL, 0);
                if (pub_err != ESP_OK) {
                    ESP_LOGW(TAG, "发布唤醒请求失败: %s", esp_err_to_name(pub_err));
                }
            }
            publish_touch(EVENT_UI_TOUCH_DOWN, p.x, p.y);
        } else if (p.x != s_last_x || p.y != s_last_y) {
            publish_touch(EVENT_UI_TOUCH_MOVE, p.x, p.y);
        }
        s_last_x = p.x;
        s_last_y = p.y;
        poll_long_press(p.x, p.y);
    } else if (s_tracking) {
        s_tracking = false;

        if (s_suppress_touch) {
            /* 唤醒触摸：手指已松开，解除屏蔽，这次按压不产生任何 UI 事件。 */
            s_suppress_touch = false;
            s_long_fired = false;
            return;
        }

        if (s_long_fired) {
            /* 长按已经处理过一次，松手不必再通知，也不识别手势：
               长按期间手指基本没动，本来也不会命中任何滑动。 */
            s_long_fired = false;
            return;
        }

        /* 抬起点用最近一次按下的坐标：控制器在松开那一帧通常已经不再报点。 */
        publish_touch(EVENT_UI_TOUCH_UP, s_last_x, s_last_y);
        recognize_gesture();
    }
}
