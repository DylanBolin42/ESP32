/**
 * @file timer_service.c
 * @brief 倒计时 / 秒表 / 闹钟服务实现
 *
 * @details
 * 计时基准是 esp_timer_get_time()（单调微秒），周期任务每 200 ms 推进一次
 * 状态机；剩余时间与已用时间都在读取时现算，所以周期任务即使被响铃或
 * 日志短暂占用也不会累积误差。
 *
 * 锁的边界：s_lock 只保护几个内存字段的读写，临界区里不读 I2C、不写 NVS、
 * 不打日志、不发布事件。事件发布与 NVS 持久化都在锁外完成。
 *
 * 闹钟时间来自 rtc_hal（服务 → HAL 是允许的方向）。这里刻意不 include
 * RTCService.h：服务之间只通过 event_bus 通信，直接读 HAL 的数据源与
 * RTCService 完全一致，同时不引入服务之间的编译依赖。
 *
 * 闹钟持久化同理：直接写 NVS 命名空间 "settings"，与 SettingsService 共用
 * 同一个命名空间，但不 include 它的头文件。NVS 写入失败只让配置无法跨重启
 * 保留，内存里的闹钟仍然立即生效，错误码会返回给调用方。
 */

#include "services/TimerService.h"

#include <stddef.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "event_bus.h"
#include "hal_layer/audio_hal.h"
#include "hal_layer/rtc_hal.h"

static const char *TAG = "TIMER_SERVICE";

/* ---- 任务与周期 ---- */
#define TICK_PERIOD_MS          200u                       /**< 状态机推进周期 */
#define TICK_TICKS_PER_SECOND   (1000u / TICK_PERIOD_MS)   /**< 每几拍读一次 RTC */
#define TICK_TASK_STACK         4096u
#define TICK_TASK_PRIORITY      3
#define RING_TASK_STACK         4096u
#define RING_TASK_PRIORITY      2

/* ---- 事件发送者标识 ---- */
#define TIMER_SENDER_ID         0x0005u

/* ---- 倒计时默认值 ---- */
#define COUNTDOWN_DEFAULT_SEC   300u
#define COUNTDOWN_MIN_US        1000000ULL
#define COUNTDOWN_MAX_US        ((uint64_t)TIMER_SERVICE_COUNTDOWN_MAX_SEC * 1000000ULL)

/* ---- 响铃参数 ---- */
/** 音频通路租约的持有者标识（与音乐播放器共用 codec，见 audio_hal.h）。 */
#define TIMER_AUDIO_OWNER           "alarm"
#define RING_SAMPLE_RATE        16000u                     /**< 16 kHz 单声道 16 bit */
#define RING_TONE_HZ            880u                       /**< A5，容易听见 */
#define RING_BURST_MS           200u
#define RING_BURST_SAMPLES      ((RING_SAMPLE_RATE * RING_BURST_MS) / 1000u)
#define RING_BURST_COUNT        15u                        /**< 约 3 秒 */
#define RING_AMPLITUDE          6000                       /**< 留出余量，避免削顶 */

/* ---- 持久化 ---- */
#define ALARM_NVS_NAMESPACE     "settings"
#define ALARM_NVS_KEY           "alarms"
#define ALARM_BLOB_MAGIC        0xA5u
#define ALARM_BLOB_VERSION      1u

/**
 * @brief 闹钟持久化布局
 *
 * @details 全部成员都是 uint8_t，结构体没有填充字节，可以直接作为 blob 读写。
 */
typedef struct {
    uint8_t magic;                              /**< ALARM_BLOB_MAGIC */
    uint8_t version;                            /**< ALARM_BLOB_VERSION */
    uint8_t hours[TIMER_SERVICE_ALARM_COUNT];   /**< 各闹钟小时 */
    uint8_t minutes[TIMER_SERVICE_ALARM_COUNT]; /**< 各闹钟分钟 */
    uint8_t enabled[TIMER_SERVICE_ALARM_COUNT]; /**< 各闹钟启用标志，0/1 */
} alarm_blob_t;

/* ========================================================================= */
/*                              内部状态                                     */
/* ========================================================================= */

/** 保护下面所有计时/闹钟字段；只在内存操作中使用 */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/** 初始化完成标志；设置后不再改变 */
static volatile bool s_initialized;

/* ---- 倒计时 ---- */
static uint64_t s_cd_duration_us;    /**< 配置时长 */
static uint64_t s_cd_remaining_us;   /**< 未运行时的剩余时间 */
static uint64_t s_cd_end_us;         /**< 运行时的结束时刻 */
static bool     s_cd_running;
static bool     s_cd_done;

/* ---- 秒表 ---- */
static bool     s_sw_running;
static bool     s_sw_started;        /**< 曾启动过（用于区分空闲与暂停） */
static uint64_t s_sw_accum_us;       /**< 已固化的累计时间 */
static uint64_t s_sw_start_us;       /**< 本轮开始时刻 */
static uint32_t s_sw_laps[TIMER_SERVICE_STOPWATCH_LAP_CAP];
static uint32_t s_sw_lap_head;       /**< 下一圈的写入位置 */
static uint32_t s_sw_lap_count;      /**< 累计圈数（可能超过缓冲容量） */
static uint64_t s_sw_lap_total_us;   /**< 上一圈时的累计时间 */

/* ---- 闹钟 ---- */
static timer_alarm_t s_alarms[TIMER_SERVICE_ALARM_COUNT];
static uint32_t      s_alarm_last_minute[TIMER_SERVICE_ALARM_COUNT]; /**< 上次触发的"分钟键" */
static bool          s_alarm_ringing;
static uint8_t       s_alarm_ringing_index = 0xFF;

/* ---- 响铃任务 ---- */
static TaskHandle_t      s_tick_task;
static TaskHandle_t      s_ring_task;
static volatile bool     s_ring_stop = true;   /**< true 表示要求当前响铃尽快退出 */
static volatile uint32_t s_ring_generation;    /**< 每次请求响铃自增，用于区分新旧请求 */
static int16_t           s_tone_buf[RING_BURST_SAMPLES]; /**< 静态 PCM，运行期不再分配 */

/* ---- RTC 故障日志的边沿检测（避免每秒刷一条） ---- */
static bool s_rtc_error_logged;
static bool s_rtc_untrusted_logged;

/* ========================================================================= */
/*                              内部工具                                     */
/* ========================================================================= */

/**
 * @brief 取单调时钟（微秒）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转发 esp_timer_get_time() 并转成无符号。
 * 返回哪些值：当前单调微秒数
 */
static uint64_t timer_now_us(void) {
    return (uint64_t)esp_timer_get_time();
}

/**
 * @brief 发布倒计时归零事件
 *
 * @details
 * 传入参数：无
 * 做哪些处理：发布 EVENT_TIMER_COUNTDOWN_DONE（无载荷）。发布失败只告警。
 * 返回哪些值：无
 */
static void publish_countdown_done(void) {
    esp_err_t err = event_bus_publish(EVENT_TIMER_COUNTDOWN_DONE, TIMER_SENDER_ID, NULL, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发布倒计时归零事件失败: %s", esp_err_to_name(err));
    }
}

/**
 * @brief 发布状态变更事件
 *
 * @details
 * 传入参数：
 *   - source: [in] 变化来源
 *   - state: [in] 新状态（timer_run_state_t；闹钟用 1=启用 / 0=停用）
 *   - index: [in] 闹钟索引，非闹钟传 0xFF
 * 做哪些处理：组装 timer_state_event_t 并发布；载荷在栈上，仅发布期间有效。
 * 返回哪些值：无
 */
static void publish_state_change(timer_change_source_t source, uint8_t state, uint8_t index) {
    timer_state_event_t payload;
    payload.source = (uint8_t)source;
    payload.state  = state;
    payload.index  = index;

    esp_err_t err = event_bus_publish(EVENT_TIMER_STATE_CHANGED, TIMER_SENDER_ID,
                                      &payload, sizeof(payload));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发布状态变更事件失败: %s", esp_err_to_name(err));
    }
}

/**
 * @brief 发布闹钟触发/关闭事件
 *
 * @details
 * 传入参数：
 *   - event_id: [in] EVENT_TIMER_ALARM_FIRED 或 EVENT_TIMER_ALARM_DISMISSED
 *   - index: [in] 闹钟索引；越界时按 0xFF 发布
 * 做哪些处理：在锁内取该闹钟的时间快照，锁外发布 timer_alarm_event_t。
 * 返回哪些值：无
 */
static void publish_alarm_event(uint32_t event_id, uint8_t index) {
    timer_alarm_event_t payload;
    payload.index = 0xFF;
    payload.hours = 0;
    payload.minutes = 0;

    portENTER_CRITICAL(&s_lock);
    if (index < TIMER_SERVICE_ALARM_COUNT) {
        payload.index   = index;
        payload.hours   = s_alarms[index].hours;
        payload.minutes = s_alarms[index].minutes;
    }
    portEXIT_CRITICAL(&s_lock);

    esp_err_t err = event_bus_publish(event_id, TIMER_SENDER_ID, &payload, sizeof(payload));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发布闹钟事件 0x%04X 失败: %s", (unsigned)event_id, esp_err_to_name(err));
    }
}

/* ========================================================================= */
/*                              倒计时实现                                    */
/* ========================================================================= */

/**
 * @brief 在锁内计算倒计时状态
 *
 * @details
 * 传入参数：无（调用方必须已持有 s_lock）
 * 做哪些处理：按 running → done → 剩余小于总时长（暂停）→ 空闲的顺序判定。
 * 返回哪些值：timer_run_state_t
 */
static timer_run_state_t countdown_state_locked(void) {
    if (s_cd_running) return TIMER_RUN_STATE_RUNNING;
    if (s_cd_done) return TIMER_RUN_STATE_DONE;
    if (s_cd_remaining_us < s_cd_duration_us) return TIMER_RUN_STATE_PAUSED;
    return TIMER_RUN_STATE_IDLE;
}

/**
 * @brief 取倒计时状态快照
 *
 * @details
 * 传入参数：无
 * 做哪些处理：加锁调用 countdown_state_locked()。
 * 返回哪些值：timer_run_state_t
 */
static timer_run_state_t countdown_state_snapshot(void) {
    portENTER_CRITICAL(&s_lock);
    timer_run_state_t state = countdown_state_locked();
    portEXIT_CRITICAL(&s_lock);
    return state;
}

esp_err_t timer_service_countdown_set(uint32_t seconds) {
    if (!s_initialized) return ESP_ERR_INVALID_STATE;
    if (seconds == 0 || seconds > TIMER_SERVICE_COUNTDOWN_MAX_SEC) {
        return ESP_ERR_INVALID_ARG;
    }

    uint64_t us = (uint64_t)seconds * 1000000ULL;
    portENTER_CRITICAL(&s_lock);
    s_cd_duration_us  = us;
    s_cd_remaining_us = us;
    s_cd_end_us       = 0;
    s_cd_running      = false;
    s_cd_done         = false;
    portEXIT_CRITICAL(&s_lock);

    publish_state_change(TIMER_CHANGE_COUNTDOWN, (uint8_t)TIMER_RUN_STATE_IDLE, 0xFF);
    return ESP_OK;
}

esp_err_t timer_service_countdown_adjust(int32_t delta_seconds) {
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    uint64_t now = timer_now_us();
    int64_t delta_us = (int64_t)delta_seconds * 1000000LL;

    portENTER_CRITICAL(&s_lock);
    int64_t duration = (int64_t)s_cd_duration_us + delta_us;
    if (duration < (int64_t)COUNTDOWN_MIN_US) duration = (int64_t)COUNTDOWN_MIN_US;
    if (duration > (int64_t)COUNTDOWN_MAX_US) duration = (int64_t)COUNTDOWN_MAX_US;
    s_cd_duration_us = (uint64_t)duration;

    int64_t remaining;
    if (s_cd_running) {
        uint64_t left = (now >= s_cd_end_us) ? 0 : (s_cd_end_us - now);
        remaining = (int64_t)left + delta_us;
    } else {
        remaining = (int64_t)s_cd_remaining_us + delta_us;
    }
    if (remaining < 0) remaining = 0;
    if (remaining > duration) remaining = duration;

    s_cd_remaining_us = (uint64_t)remaining;
    if (s_cd_running) {
        s_cd_end_us = now + (uint64_t)remaining;
    }
    /* 重新获得可计时时间后，"已归零"就不再成立；减到 0 时保持原标志，
       由下一个 tick 统一发布归零事件。 */
    if (remaining > 0) {
        s_cd_done = false;
    }
    portEXIT_CRITICAL(&s_lock);

    publish_state_change(TIMER_CHANGE_COUNTDOWN, (uint8_t)countdown_state_snapshot(), 0xFF);
    return ESP_OK;
}

esp_err_t timer_service_countdown_start(void) {
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    uint64_t now = timer_now_us();
    bool changed = false;

    portENTER_CRITICAL(&s_lock);
    if (!s_cd_running) {
        if (s_cd_remaining_us == 0 || s_cd_done) {
            s_cd_remaining_us = s_cd_duration_us;
            s_cd_done = false;
        }
        s_cd_end_us = now + s_cd_remaining_us;
        s_cd_running = true;
        changed = true;
    }
    portEXIT_CRITICAL(&s_lock);

    if (changed) {
        publish_state_change(TIMER_CHANGE_COUNTDOWN, TIMER_RUN_STATE_RUNNING, 0xFF);
    }
    return ESP_OK;
}

esp_err_t timer_service_countdown_pause(void) {
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    uint64_t now = timer_now_us();
    bool changed = false;
    bool reached_zero = false;

    portENTER_CRITICAL(&s_lock);
    if (s_cd_running) {
        uint64_t left = (now >= s_cd_end_us) ? 0 : (s_cd_end_us - now);
        s_cd_remaining_us = left;
        s_cd_running = false;
        changed = true;
        if (left == 0) {
            s_cd_done = true;
            reached_zero = true;
        }
    }
    portEXIT_CRITICAL(&s_lock);

    if (reached_zero) {
        publish_countdown_done();
    }
    if (changed) {
        uint8_t state = reached_zero ? (uint8_t)TIMER_RUN_STATE_DONE
                                     : (uint8_t)countdown_state_snapshot();
        publish_state_change(TIMER_CHANGE_COUNTDOWN, state, 0xFF);
    }
    return ESP_OK;
}

esp_err_t timer_service_countdown_reset(void) {
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    portENTER_CRITICAL(&s_lock);
    s_cd_remaining_us = s_cd_duration_us;
    s_cd_end_us = 0;
    s_cd_running = false;
    s_cd_done = false;
    portEXIT_CRITICAL(&s_lock);

    publish_state_change(TIMER_CHANGE_COUNTDOWN, TIMER_RUN_STATE_IDLE, 0xFF);
    return ESP_OK;
}

uint32_t timer_service_countdown_remaining_ms(void) {
    uint64_t now = timer_now_us();
    uint64_t remaining;

    portENTER_CRITICAL(&s_lock);
    if (s_cd_running) {
        remaining = (now >= s_cd_end_us) ? 0 : (s_cd_end_us - now);
    } else {
        remaining = s_cd_remaining_us;
    }
    portEXIT_CRITICAL(&s_lock);

    return (uint32_t)(remaining / 1000ULL);
}

uint32_t timer_service_countdown_duration_ms(void) {
    portENTER_CRITICAL(&s_lock);
    uint64_t duration = s_cd_duration_us;
    portEXIT_CRITICAL(&s_lock);
    return (uint32_t)(duration / 1000ULL);
}

bool timer_service_countdown_is_running(void) {
    portENTER_CRITICAL(&s_lock);
    bool running = s_cd_running;
    portEXIT_CRITICAL(&s_lock);
    return running;
}

bool timer_service_countdown_is_done(void) {
    portENTER_CRITICAL(&s_lock);
    bool done = s_cd_done;
    portEXIT_CRITICAL(&s_lock);
    return done;
}

/**
 * @brief 周期任务里的倒计时推进
 *
 * @details
 * 传入参数：无
 * 做哪些处理：发现运行中的结束时刻已过，就置为归零并发布事件。
 * 返回哪些值：无
 */
static void countdown_tick(void) {
    uint64_t now = timer_now_us();
    bool fired = false;

    portENTER_CRITICAL(&s_lock);
    if (s_cd_running && now >= s_cd_end_us) {
        s_cd_running = false;
        s_cd_remaining_us = 0;
        s_cd_done = true;
        fired = true;
    }
    portEXIT_CRITICAL(&s_lock);

    if (fired) {
        publish_countdown_done();
    }
}

/* ========================================================================= */
/*                                秒表实现                                    */
/* ========================================================================= */

/**
 * @brief 在锁内计算秒表累计用时
 *
 * @details
 * 传入参数：
 *   - now: [in] 当前单调微秒
 * 做哪些处理：运行中加上本轮已走时间，否则返回固化值。
 * 返回哪些值：累计微秒数（调用方必须已持有 s_lock）
 */
static uint64_t stopwatch_elapsed_locked(uint64_t now) {
    if (s_sw_running) {
        return s_sw_accum_us + (now - s_sw_start_us);
    }
    return s_sw_accum_us;
}

esp_err_t timer_service_stopwatch_start(void) {
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    uint64_t now = timer_now_us();
    bool changed = false;

    portENTER_CRITICAL(&s_lock);
    if (!s_sw_running) {
        s_sw_start_us = now;
        s_sw_running = true;
        s_sw_started = true;
        changed = true;
    }
    portEXIT_CRITICAL(&s_lock);

    if (changed) {
        publish_state_change(TIMER_CHANGE_STOPWATCH, TIMER_RUN_STATE_RUNNING, 0xFF);
    }
    return ESP_OK;
}

esp_err_t timer_service_stopwatch_pause(void) {
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    uint64_t now = timer_now_us();
    bool changed = false;

    portENTER_CRITICAL(&s_lock);
    if (s_sw_running) {
        s_sw_accum_us = stopwatch_elapsed_locked(now);
        s_sw_running = false;
        changed = true;
    }
    portEXIT_CRITICAL(&s_lock);

    if (changed) {
        publish_state_change(TIMER_CHANGE_STOPWATCH, TIMER_RUN_STATE_PAUSED, 0xFF);
    }
    return ESP_OK;
}

esp_err_t timer_service_stopwatch_lap(void) {
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    uint64_t now = timer_now_us();
    bool recorded = false;

    portENTER_CRITICAL(&s_lock);
    if (s_sw_running) {
        uint64_t total_us = stopwatch_elapsed_locked(now);
        uint64_t split_us = (total_us >= s_sw_lap_total_us) ? (total_us - s_sw_lap_total_us) : 0;
        s_sw_lap_total_us = total_us;

        uint32_t split_ms = (uint32_t)(split_us / 1000ULL);
        s_sw_laps[s_sw_lap_head] = split_ms;
        s_sw_lap_head = (s_sw_lap_head + 1u) % TIMER_SERVICE_STOPWATCH_LAP_CAP;
        if (s_sw_lap_count < 0xFFFFFFFFu) {
            s_sw_lap_count++;
        }
        recorded = true;
    }
    portEXIT_CRITICAL(&s_lock);

    /* 计次不改变运行状态，界面靠 getter 轮询圈数即可，这里不额外发事件。 */
    return recorded ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t timer_service_stopwatch_reset(void) {
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    portENTER_CRITICAL(&s_lock);
    s_sw_running = false;
    s_sw_started = false;
    s_sw_accum_us = 0;
    s_sw_start_us = 0;
    s_sw_lap_total_us = 0;
    s_sw_lap_head = 0;
    s_sw_lap_count = 0;
    memset(s_sw_laps, 0, sizeof(s_sw_laps));
    portEXIT_CRITICAL(&s_lock);

    publish_state_change(TIMER_CHANGE_STOPWATCH, TIMER_RUN_STATE_IDLE, 0xFF);
    return ESP_OK;
}

uint32_t timer_service_stopwatch_elapsed_ms(void) {
    uint64_t now = timer_now_us();
    uint64_t elapsed;

    portENTER_CRITICAL(&s_lock);
    elapsed = stopwatch_elapsed_locked(now);
    portEXIT_CRITICAL(&s_lock);

    return (uint32_t)(elapsed / 1000ULL);
}

timer_run_state_t timer_service_stopwatch_get_state(void) {
    portENTER_CRITICAL(&s_lock);
    timer_run_state_t state = s_sw_running ? TIMER_RUN_STATE_RUNNING
                            : (s_sw_started ? TIMER_RUN_STATE_PAUSED : TIMER_RUN_STATE_IDLE);
    portEXIT_CRITICAL(&s_lock);
    return state;
}

uint32_t timer_service_stopwatch_lap_count(void) {
    portENTER_CRITICAL(&s_lock);
    uint32_t count = s_sw_lap_count;
    portEXIT_CRITICAL(&s_lock);
    return count;
}

uint32_t timer_service_stopwatch_get_laps(uint32_t *out_ms, uint32_t max_count) {
    if (out_ms == NULL || max_count == 0) {
        return 0;
    }

    uint32_t written = 0;
    portENTER_CRITICAL(&s_lock);
    uint32_t stored = (s_sw_lap_count < TIMER_SERVICE_STOPWATCH_LAP_CAP)
                          ? s_sw_lap_count
                          : TIMER_SERVICE_STOPWATCH_LAP_CAP;
    uint32_t wanted = (max_count < stored) ? max_count : stored;
    for (uint32_t i = 0; i < wanted; i++) {
        uint32_t index = (s_sw_lap_head + TIMER_SERVICE_STOPWATCH_LAP_CAP - 1u - i)
                         % TIMER_SERVICE_STOPWATCH_LAP_CAP;
        out_ms[i] = s_sw_laps[index];
    }
    written = wanted;
    portEXIT_CRITICAL(&s_lock);

    return written;
}

/* ========================================================================= */
/*                                闹钟实现                                    */
/* ========================================================================= */

/**
 * @brief 把闹钟配置恢复为默认值
 *
 * @details
 * 传入参数：无
 * 做哪些处理：默认 07:00 / 08:00 / 12:00 / 18:00，全部停用。调用方负责加锁。
 * 返回哪些值：无
 */
static void alarm_set_defaults_locked(void) {
    static const uint8_t default_hours[TIMER_SERVICE_ALARM_COUNT]   = {7, 8, 12, 18};
    static const uint8_t default_minutes[TIMER_SERVICE_ALARM_COUNT] = {0, 0, 0, 0};
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        s_alarms[i].hours = default_hours[i];
        s_alarms[i].minutes = default_minutes[i];
        s_alarms[i].enabled = false;
        /* 0 是合法的分钟键（例如 2000-01-01 00:00），用 0xFFFFFFFF 作为
           "还没触发过"的哨兵，避免那条边界上被误判成刚触发过。 */
        s_alarm_last_minute[i] = 0xFFFFFFFFu;
    }
}

/**
 * @brief 从 NVS 读取闹钟配置
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. nvs_flash_init()；需要重建分区时只告警，绝不擦除；
 *   2. 打开命名空间 "settings" 读取 "alarms" blob；
 *   3. magic/version/长度或字段范围不符时保留默认值并告警。
 * 返回哪些值：无
 */
static void alarm_load_from_nvs(void) {
    portENTER_CRITICAL(&s_lock);
    alarm_set_defaults_locked();
    portEXIT_CRITICAL(&s_lock);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 需要重建(%s)，本服务拒绝擦除；闹钟将使用默认值",
                 esp_err_to_name(err));
        return;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "NVS 初始化失败(%s)，闹钟将使用默认值", esp_err_to_name(err));
        return;
    }

    nvs_handle_t handle;
    err = nvs_open(ALARM_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return;   /* 命名空间还没建立，使用默认值 */
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "打开闹钟存储命名空间失败: %s", esp_err_to_name(err));
        return;
    }

    alarm_blob_t blob;
    size_t length = sizeof(blob);
    err = nvs_get_blob(handle, ALARM_NVS_KEY, &blob, &length);
    nvs_close(handle);

    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "读取闹钟配置失败: %s", esp_err_to_name(err));
        return;
    }
    if (length != sizeof(blob) || blob.magic != ALARM_BLOB_MAGIC ||
        blob.version != ALARM_BLOB_VERSION) {
        ESP_LOGW(TAG, "闹钟配置格式不匹配（长度 %u，magic 0x%02X，版本 %u），使用默认值",
                 (unsigned)length, (unsigned)blob.magic, (unsigned)blob.version);
        return;
    }

    bool has_invalid_field = false;
    portENTER_CRITICAL(&s_lock);
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        if (blob.hours[i] > 23 || blob.minutes[i] > 59) {
            has_invalid_field = true;
            continue;
        }
        s_alarms[i].hours = blob.hours[i];
        s_alarms[i].minutes = blob.minutes[i];
        s_alarms[i].enabled = (blob.enabled[i] != 0);
    }
    portEXIT_CRITICAL(&s_lock);

    if (has_invalid_field) {
        ESP_LOGW(TAG, "闹钟配置含越界字段，越界的条目保留默认值");
    }
}

/**
 * @brief 把当前闹钟配置写回 NVS
 *
 * @details
 * 传入参数：无
 * 做哪些处理：在锁内拷出快照，锁外 nvs_set_blob + commit。失败时返回错误码，
 *            内存中的配置不受影响。
 * 返回哪些值：
 *   - ESP_OK: 写入并提交成功
 *   - 其它: NVS 返回的错误码
 */
static esp_err_t alarm_persist(void) {
    alarm_blob_t blob;
    blob.magic = ALARM_BLOB_MAGIC;
    blob.version = ALARM_BLOB_VERSION;

    portENTER_CRITICAL(&s_lock);
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        blob.hours[i] = s_alarms[i].hours;
        blob.minutes[i] = s_alarms[i].minutes;
        blob.enabled[i] = s_alarms[i].enabled ? 1u : 0u;
    }
    portEXIT_CRITICAL(&s_lock);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(ALARM_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "保存闹钟时打开命名空间失败: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_set_blob(handle, ALARM_NVS_KEY, &blob, sizeof(blob));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "保存闹钟配置失败: %s", esp_err_to_name(err));
    }
    return err;
}

uint8_t timer_service_alarm_count(void) {
    return TIMER_SERVICE_ALARM_COUNT;
}

esp_err_t timer_service_alarm_get(uint8_t index, timer_alarm_t *out) {
    if (out == NULL) return ESP_ERR_INVALID_ARG;
    if (index >= TIMER_SERVICE_ALARM_COUNT) return ESP_ERR_INVALID_ARG;
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    portENTER_CRITICAL(&s_lock);
    *out = s_alarms[index];
    portEXIT_CRITICAL(&s_lock);
    return ESP_OK;
}

esp_err_t timer_service_alarm_set(uint8_t index, uint8_t hours, uint8_t minutes, bool enabled) {
    if (index >= TIMER_SERVICE_ALARM_COUNT || hours > 23 || minutes > 59) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    portENTER_CRITICAL(&s_lock);
    s_alarms[index].hours = hours;
    s_alarms[index].minutes = minutes;
    s_alarms[index].enabled = enabled;
    portEXIT_CRITICAL(&s_lock);

    publish_state_change(TIMER_CHANGE_ALARM, enabled ? 1u : 0u, index);
    return alarm_persist();
}

esp_err_t timer_service_alarm_set_enabled(uint8_t index, bool enabled) {
    if (index >= TIMER_SERVICE_ALARM_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    portENTER_CRITICAL(&s_lock);
    s_alarms[index].enabled = enabled;
    portEXIT_CRITICAL(&s_lock);

    publish_state_change(TIMER_CHANGE_ALARM, enabled ? 1u : 0u, index);
    return alarm_persist();
}

esp_err_t timer_service_alarm_adjust(uint8_t index, int16_t delta_minutes) {
    if (index >= TIMER_SERVICE_ALARM_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    portENTER_CRITICAL(&s_lock);
    int32_t total = (int32_t)s_alarms[index].hours * 60 + (int32_t)s_alarms[index].minutes +
                    (int32_t)delta_minutes;
    total %= 24 * 60;
    if (total < 0) total += 24 * 60;
    s_alarms[index].hours = (uint8_t)(total / 60);
    s_alarms[index].minutes = (uint8_t)(total % 60);
    uint8_t state = s_alarms[index].enabled ? 1u : 0u;
    portEXIT_CRITICAL(&s_lock);

    publish_state_change(TIMER_CHANGE_ALARM, state, index);
    return alarm_persist();
}

esp_err_t timer_service_alarm_dismiss(uint8_t index) {
    if (index >= TIMER_SERVICE_ALARM_COUNT && index != 0xFF) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    bool was_ringing;
    uint8_t ringing_index;

    portENTER_CRITICAL(&s_lock);
    was_ringing = s_alarm_ringing;
    ringing_index = s_alarm_ringing_index;
    if (was_ringing) {
        s_alarm_ringing = false;
        s_alarm_ringing_index = 0xFF;
        s_ring_stop = true;   /* 响铃任务最多再写一次 200 ms 的 PCM */
    }
    portEXIT_CRITICAL(&s_lock);

    if (!was_ringing) {
        return ESP_ERR_INVALID_STATE;
    }

    publish_alarm_event(EVENT_TIMER_ALARM_DISMISSED,
                        (index == 0xFF) ? ringing_index : index);
    return ESP_OK;
}

bool timer_service_alarm_is_ringing(void) {
    portENTER_CRITICAL(&s_lock);
    bool ringing = s_alarm_ringing;
    portEXIT_CRITICAL(&s_lock);
    return ringing;
}

/**
 * @brief 请求响铃任务开始播放
 *
 * @details
 * 传入参数：
 *   - index: [in] 触发的闹钟索引
 * 做哪些处理：递增响铃代号、清掉停止标志、置响铃状态，然后唤醒响铃任务。
 *            重复请求不会叠加播放（调用方已检查是否在响）。
 * 返回哪些值：无
 */
static void alarm_request_ring(uint8_t index) {
    portENTER_CRITICAL(&s_lock);
    s_ring_generation++;
    s_ring_stop = false;
    s_alarm_ringing = true;
    s_alarm_ringing_index = index;
    portEXIT_CRITICAL(&s_lock);

    if (s_ring_task != NULL) {
        xTaskNotifyGive(s_ring_task);
    }
}

/**
 * @brief 响铃任务：等通知、开 codec、播一段方波、关 codec
 *
 * @details
 * 传入参数：
 *   - arg: [in] 未使用
 * 做哪些处理：
 *   1. 等待任务通知；
 *   2. audio_hal_acquire() 失败时只告警并清掉响铃状态（界面照常报警）；
 *   3. 分若干次写入静态方波缓冲，每次约 200 ms；
 *   4. 收到停止请求或响铃代号变化时提前退出；
 *   5. 无论成功与否都尝试 audio_hal_release()，并把状态清干净。
 * 返回哪些值：无（任务不返回）
 */
static void timer_ring_task(void *arg) {
    (void)arg;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        portENTER_CRITICAL(&s_lock);
        uint32_t generation = s_ring_generation;
        portEXIT_CRITICAL(&s_lock);

        /* 租约：音乐播放器可能正持有 codec（采样率通常与响铃不同），
           此时 acquire 返回忙，走"只报警不发声"的降级路径。 */
        esp_err_t err = audio_hal_acquire(TIMER_AUDIO_OWNER, RING_SAMPLE_RATE);
        if (err != ESP_OK) {
            /* 降级路径：codec 被占用或 HAL 不可用时只报警不发声。 */
            ESP_LOGW(TAG, "音频 codec 打开失败(%s)，本次闹钟只报警不发声",
                     esp_err_to_name(err));
        } else {
            for (uint32_t burst = 0; burst < RING_BURST_COUNT; burst++) {
                portENTER_CRITICAL(&s_lock);
                bool stop = s_ring_stop || (s_ring_generation != generation);
                portEXIT_CRITICAL(&s_lock);
                if (stop) break;

                err = audio_hal_write(s_tone_buf, sizeof(s_tone_buf), NULL);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "响铃写入失败: %s", esp_err_to_name(err));
                    break;
                }
            }

            /* 只归还自己的租约：音乐播放器还持有通路时 codec 不会被关掉。 */
            esp_err_t close_err = audio_hal_release(TIMER_AUDIO_OWNER);
            if (close_err != ESP_OK) {
                ESP_LOGW(TAG, "响铃结束后归还音频通路失败: %s", esp_err_to_name(close_err));
            }
        }

        portENTER_CRITICAL(&s_lock);
        if (s_ring_generation == generation) {
            s_alarm_ringing = false;
            s_alarm_ringing_index = 0xFF;
            s_ring_stop = true;
        }
        portEXIT_CRITICAL(&s_lock);
    }
}

/**
 * @brief 周期任务里的一秒一次闹钟匹配
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. RTC 未就绪、读取失败、OS 停振（时间不可信）时跳过匹配；
 *   2. 逐项比较时/分并在同一分钟内只触发一次（"分钟键"去重）；
 *   3. 触发时逐项发布 EVENT_TIMER_ALARM_FIRED；若当前没有响铃请求，
 *      再启动一次响铃。
 * 返回哪些值：无
 */
static void alarm_tick(void) {
    if (!rtc_hal_is_ready()) {
        if (!s_rtc_error_logged) {
            ESP_LOGW(TAG, "RTC 未就绪，闹钟不会触发");
            s_rtc_error_logged = true;
        }
        return;
    }

    rtc_time_t time;
    bool oscillator_stopped = false;
    esp_err_t err = rtc_hal_get_time_checked(&time, &oscillator_stopped);
    if (err != ESP_OK) {
        if (!s_rtc_error_logged) {
            ESP_LOGW(TAG, "读取 RTC 时间失败(%s)，闹钟不会触发", esp_err_to_name(err));
            s_rtc_error_logged = true;
        }
        return;
    }
    s_rtc_error_logged = false;

    if (oscillator_stopped) {
        if (!s_rtc_untrusted_logged) {
            ESP_LOGW(TAG, "RTC 时间不可信（晶振停过），闹钟不会触发");
            s_rtc_untrusted_logged = true;
        }
        return;
    }
    s_rtc_untrusted_logged = false;

    /* 字段越界时宁可跳过，也不要拿一个坏时间去匹配闹钟。 */
    if (time.hour > 23 || time.minute > 59 || time.month < 1 || time.month > 12 ||
        time.day < 1 || time.day > 31) {
        return;
    }

    /* "分钟键"用于同一分钟内去重。日期部分按 100 年回绕编码即可：
       它只需要区分相邻的分钟，不需要跨世纪可比。 */
    uint32_t day_key = ((((uint32_t)time.year % 100u) * 12u) + ((uint32_t)time.month - 1u)) * 31u +
                       ((uint32_t)time.day - 1u);
    uint32_t minute_key = day_key * 1440u + (uint32_t)time.hour * 60u + (uint32_t)time.minute;

    uint8_t fired[TIMER_SERVICE_ALARM_COUNT];
    uint8_t fired_count = 0;
    bool need_ring = false;

    portENTER_CRITICAL(&s_lock);
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        if (!s_alarms[i].enabled) continue;
        if (s_alarms[i].hours != time.hour || s_alarms[i].minutes != time.minute) continue;
        if (s_alarm_last_minute[i] == minute_key) continue;

        s_alarm_last_minute[i] = minute_key;
        fired[fired_count++] = i;
    }
    if (fired_count > 0 && !s_alarm_ringing) {
        need_ring = true;
    }
    portEXIT_CRITICAL(&s_lock);

    for (uint8_t i = 0; i < fired_count; i++) {
        publish_alarm_event(EVENT_TIMER_ALARM_FIRED, fired[i]);
    }
    if (need_ring) {
        alarm_request_ring(fired[0]);
    }
}

/**
 * @brief 计时服务周期任务
 *
 * @details
 * 传入参数：
 *   - arg: [in] 未使用
 * 做哪些处理：用 vTaskDelayUntil 固定 200 ms 节拍推进倒计时；每 5 拍
 *            （1 秒）做一次闹钟匹配。
 * 返回哪些值：无（任务不返回）
 */
static void timer_tick_task(void *arg) {
    (void)arg;

    TickType_t last_wake = xTaskGetTickCount();
    uint32_t tick = 0;

    for (;;) {
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(TICK_PERIOD_MS));

        countdown_tick();

        if ((tick % TICK_TICKS_PER_SECOND) == 0) {
            alarm_tick();
        }
        tick++;
    }
}

/**
 * @brief 生成响铃用的方波 PCM
 *
 * @details
 * 传入参数：无
 * 做哪些处理：按相位累加器产生 880 Hz 方波，首尾各做 10 ms 线性淡入淡出，
 *            避免开关音频时的爆音。只写静态缓冲，运行期不再分配内存。
 * 返回哪些值：无
 */
static void tone_generate(void) {
    const uint32_t phase_step = (uint32_t)(((uint64_t)RING_TONE_HZ << 32) / RING_SAMPLE_RATE);
    const uint32_t fade_samples = RING_SAMPLE_RATE / 100u;   /* 10 ms */
    uint32_t phase = 0;

    for (uint32_t i = 0; i < RING_BURST_SAMPLES; i++) {
        phase += phase_step;
        int32_t sample = (phase & 0x80000000u) ? RING_AMPLITUDE : -RING_AMPLITUDE;

        if (i < fade_samples) {
            sample = sample * (int32_t)i / (int32_t)fade_samples;
        } else if (i + fade_samples >= RING_BURST_SAMPLES) {
            uint32_t remaining = RING_BURST_SAMPLES - 1u - i;
            sample = sample * (int32_t)remaining / (int32_t)fade_samples;
        }

        s_tone_buf[i] = (int16_t)sample;
    }
}

/* ========================================================================= */
/*                              初始化入口                                    */
/* ========================================================================= */

esp_err_t timer_service_init(void) {
    if (s_initialized) {
        return ESP_OK;
    }

    /* 静态默认值：倒计时 5 分钟、秒表空闲、闹钟 07:00 起全部停用。 */
    s_cd_duration_us  = (uint64_t)COUNTDOWN_DEFAULT_SEC * 1000000ULL;
    s_cd_remaining_us = s_cd_duration_us;
    s_cd_end_us       = 0;
    s_cd_running      = false;
    s_cd_done         = false;

    s_sw_running      = false;
    s_sw_started      = false;
    s_sw_accum_us     = 0;
    s_sw_start_us     = 0;
    s_sw_lap_head     = 0;
    s_sw_lap_count    = 0;
    s_sw_lap_total_us = 0;
    memset(s_sw_laps, 0, sizeof(s_sw_laps));

    s_alarm_ringing = false;
    s_alarm_ringing_index = 0xFF;
    s_ring_stop = true;

    alarm_load_from_nvs();
    tone_generate();

    if (xTaskCreate(timer_ring_task, "timer_ring", RING_TASK_STACK, NULL,
                    RING_TASK_PRIORITY, &s_ring_task) != pdPASS) {
        /* 没有响铃任务只是听不到声音，报警事件仍然发布，因此不判为初始化失败。 */
        s_ring_task = NULL;
        ESP_LOGW(TAG, "响铃任务创建失败——闹钟将只报警不发声");
    }

    s_initialized = true;

    if (xTaskCreate(timer_tick_task, "timer_tick", TICK_TASK_STACK, NULL,
                    TICK_TASK_PRIORITY, &s_tick_task) != pdPASS) {
        s_initialized = false;
        /* 周期任务起不来，响铃任务也没有意义：回收它，避免留下一个永远不会
           被唤醒的任务。 */
        if (s_ring_task != NULL) {
            vTaskDelete(s_ring_task);
            s_ring_task = NULL;
        }
        ESP_LOGE(TAG, "周期任务创建失败，倒计时/秒表/闹钟不可用");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "计时服务已就绪（倒计时 %u 秒，%u 个闹钟）",
             (unsigned)COUNTDOWN_DEFAULT_SEC, (unsigned)TIMER_SERVICE_ALARM_COUNT);
    return ESP_OK;
}
