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
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "event_bus.h"
#include "hal_layer/audio_hal.h"
#include "hal_layer/rtc_hal.h"
#include "minimp3_adapter.h"

static const char *TAG = "TIMER_SERVICE";

/* ---- 任务与周期 ---- */
#define TICK_PERIOD_MS          200u                       /**< 状态机推进周期 */
#define TICK_TICKS_PER_SECOND   (1000u / TICK_PERIOD_MS)   /**< 每几拍读一次 RTC */
#define TICK_TASK_STACK         4096u
#define TICK_TASK_PRIORITY      3
/* 响铃任务栈需要 32 KB：minimp3 的 mp3dec_decode_frame() 在栈上放了一个
   mp3dec_scratch_t（约 16 KB），4 KB 栈会直接溢出。与 music_service.c 的
   播放任务同因同解。 */
#define RING_TASK_STACK         (32 * 1024)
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
#define RING_SAMPLE_RATE        16000u                     /**< 方波采样率 */
#define RING_TONE_HZ            880u                       /**< A5，容易听见 */
#define RING_BURST_MS           200u
#define RING_BURST_SAMPLES      ((RING_SAMPLE_RATE * RING_BURST_MS) / 1000u)
#define RING_BURST_COUNT        15u                        /**< 约 3 秒 */
#define RING_AMPLITUDE          6000                       /**< 留出余量，避免削顶 */

/* ---- 自定义铃声 ---- */
/** 播放读缓冲；必须明显大于单帧上限，否则跨缓冲边界的帧会被当成垃圾。 */
#define RING_READ_BUF_BYTES     (8 * 1024)
/** 声道混合后的单声道 PCM 缓冲：一帧最多 1152 个采样点。 */
#define RING_MONO_SAMPLES       1152
/** 音频通路忙时短暂重试：10 次 × 100 ms。 */
#define RING_ACQUIRE_RETRIES    10
#define RING_ACQUIRE_RETRY_MS   100u

/* ---- 持久化 ---- */
#define ALARM_NVS_NAMESPACE     "settings"
#define ALARM_NVS_KEY           "alarms"
#define ALARM_BLOB_MAGIC        0xA5u
#define ALARM_BLOB_VERSION      2u   /**< 当前格式：带 days_mask 与 ringtone */
#define ALARM_BLOB_VERSION_V1   1u   /**< 旧格式：仅 hours/minutes/enabled */

/**
 * @brief 闹钟持久化的旧格式（版本 1，14 字节）
 *
 * @details 没有 magic 之外的填充字节。读取到 14 字节 blob 时按"每天 + 默认
 *          铃声"补齐，见 alarm_load_from_nvs()。
 */
typedef struct {
    uint8_t magic;                              /**< ALARM_BLOB_MAGIC */
    uint8_t version;                            /**< ALARM_BLOB_VERSION_V1 */
    uint8_t hours[TIMER_SERVICE_ALARM_COUNT];   /**< 各闹钟小时 */
    uint8_t minutes[TIMER_SERVICE_ALARM_COUNT]; /**< 各闹钟分钟 */
    uint8_t enabled[TIMER_SERVICE_ALARM_COUNT]; /**< 各闹钟启用标志，0/1 */
} alarm_blob_v1_t;

/**
 * @brief 闹钟持久化的当前格式（版本 2）
 *
 * @details
 * 布局（无填充字节，可以直接作为 blob 读写）：
 *
 * | 偏移 | 大小 | 字段 |
 * | ---: | ---: | :--- |
 * | 0 | 1 | magic = 0xA5 |
 * | 1 | 1 | version = 2 |
 * | 2 | 4 | hours[4] |
 * | 6 | 4 | minutes[4] |
 * | 10 | 4 | enabled[4]（0/1） |
 * | 14 | 4 | days_mask[4]（bit0=周一…bit6=周日，0=每天） |
 * | 18 | 4×MUSIC_PATH_MAX | ringtone[4][MUSIC_PATH_MAX]（空串=方波） |
 *
 * 总大小 18 + 4×256 = 1042 字节。版本 1 的 blob 只有 14 字节，读取时按
 * 长度区分；升级固件不会清空用户已有闹钟。
 */
typedef struct {
    uint8_t magic;                                 /**< ALARM_BLOB_MAGIC */
    uint8_t version;                               /**< ALARM_BLOB_VERSION */
    uint8_t hours[TIMER_SERVICE_ALARM_COUNT];      /**< 各闹钟小时 */
    uint8_t minutes[TIMER_SERVICE_ALARM_COUNT];    /**< 各闹钟分钟 */
    uint8_t enabled[TIMER_SERVICE_ALARM_COUNT];    /**< 各闹钟启用标志，0/1 */
    uint8_t days_mask[TIMER_SERVICE_ALARM_COUNT];  /**< 重复规则位掩码 */
    char    ringtone[TIMER_SERVICE_ALARM_COUNT][MUSIC_PATH_MAX]; /**< 铃声路径 */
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

/* ---- 自定义铃声（初始化时一次性分配，响铃路径里不再 malloc） ---- */
static minimp3_adapter_t *s_ring_decoder;      /**< NULL 表示自定义铃声不可用 */
static uint8_t           *s_ring_read_buf;     /**< PSRAM 读缓冲 */
static int16_t           *s_ring_pcm_stereo;   /**< PSRAM 交错 PCM */
static int16_t           *s_ring_pcm_mono;     /**< PSRAM 单声道 PCM */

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

static void publish_power_hold(power_hold_source_t source, bool hold);
static bool timer_state_holds(timer_run_state_t state);
static bool any_alarm_enabled(void);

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

    /* 计时任务在跑时深睡会把它停掉；闹钟启用时深睡会错过响铃。 */
    switch (source) {
    case TIMER_CHANGE_COUNTDOWN:
        publish_power_hold(POWER_HOLD_TIMER_COUNTDOWN,
                           timer_state_holds((timer_run_state_t)state));
        break;
    case TIMER_CHANGE_STOPWATCH:
        publish_power_hold(POWER_HOLD_TIMER_STOPWATCH,
                           timer_state_holds((timer_run_state_t)state));
        break;
    case TIMER_CHANGE_ALARM:
        publish_power_hold(POWER_HOLD_TIMER_ALARM, any_alarm_enabled());
        break;
    default:
        break;
    }
}

/**
 * @brief 通知 PowerService 是否允许深睡
 *
 * @details
 * 传入参数：
 *   - source: [in] 暂缓来源（闹钟启用 / 倒计时 / 秒表）
 *   - hold: [in] true 表示有计时任务在跑，暂缓深睡
 * 做哪些处理：发布 EVENT_POWER_HOLD。失败只告警——最坏结果是深睡提前发生，
 *            不会影响计时功能本身。
 * 返回哪些值：无
 */
static void publish_power_hold(power_hold_source_t source, bool hold) {
    power_hold_event_t payload;
    payload.source = (uint8_t)source;
    payload.hold   = hold;
    esp_err_t err = event_bus_publish(EVENT_POWER_HOLD, TIMER_SENDER_ID,
                                      &payload, sizeof(payload));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发布深睡暂缓事件失败: %s", esp_err_to_name(err));
    }
}

/** 计时状态是否意味着"还有事没做完"：运行中或暂停都算。 */
static bool timer_state_holds(timer_run_state_t state) {
    return state == TIMER_RUN_STATE_RUNNING || state == TIMER_RUN_STATE_PAUSED;
}

/** 是否至少有一个闹钟启用；启用中的闹钟会因深睡而错过。 */
static bool any_alarm_enabled(void) {
    for (size_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        if (s_alarms[i].enabled) {
            return true;
        }
    }
    return false;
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
 * 做哪些处理：默认 07:00 / 08:00 / 12:00 / 18:00，全部停用；重复规则
 *            为"每天"（days_mask = 0），铃声为内置方波（空串）。调用方
 *            负责加锁。
 * 返回哪些值：无
 */
static void alarm_set_defaults_locked(void) {
    static const uint8_t default_hours[TIMER_SERVICE_ALARM_COUNT]   = {7, 8, 12, 18};
    static const uint8_t default_minutes[TIMER_SERVICE_ALARM_COUNT] = {0, 0, 0, 0};
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        s_alarms[i].hours = default_hours[i];
        s_alarms[i].minutes = default_minutes[i];
        s_alarms[i].enabled = false;
        s_alarms[i].days_mask = 0;
        s_alarms[i].ringtone[0] = '\0';
        /* 0 是合法的分钟键（例如 2000-01-01 00:00），用 0xFFFFFFFF 作为
           "还没触发过"的哨兵，避免那条边界上被误判成刚触发过。 */
        s_alarm_last_minute[i] = 0xFFFFFFFFu;
    }
}

/**
 * @brief 从 NVS 读取闹钟配置（兼容版本 1 旧格式）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. nvs_flash_init()；需要重建分区时只告警，绝不擦除；
 *   2. 打开命名空间 "settings"，先查询 "alarms" blob 的长度；
 *   3. 长度 15（版本 1）→ 读取旧字段，重复规则补"每天"、铃声补空串；
 *      长度 1042（版本 2）→ 读取完整字段；其它长度/版本保留默认值；
 *   4. 逐字段校验，越界的条目保留默认值。
 * 返回哪些值：无
 * @note 升级固件时**绝不能**因为格式变化就把用户已有闹钟清空：旧数据里
 *       没有的信息用安全默认值补齐，而不是整体丢弃。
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

    /* 先查长度：版本 1 与版本 2 的 blob 大小不同，不能读进同一个结构体。 */
    size_t length = 0;
    err = nvs_get_blob(handle, ALARM_NVS_KEY, NULL, &length);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(handle);
        return;
    }
    if (err != ESP_OK) {
        nvs_close(handle);
        ESP_LOGW(TAG, "查询闹钟配置长度失败: %s", esp_err_to_name(err));
        return;
    }

    /* ---- 版本 1：旧格式，补齐重复规则与铃声 ---- */
    if (length == sizeof(alarm_blob_v1_t)) {
        alarm_blob_v1_t old;
        size_t want = sizeof(old);
        err = nvs_get_blob(handle, ALARM_NVS_KEY, &old, &want);
        nvs_close(handle);

        if (err != ESP_OK || want != sizeof(old) ||
            old.magic != ALARM_BLOB_MAGIC || old.version != ALARM_BLOB_VERSION_V1) {
            ESP_LOGW(TAG, "旧版闹钟配置内容不匹配，使用默认值");
            return;
        }

        bool has_invalid_field = false;
        portENTER_CRITICAL(&s_lock);
        for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
            if (old.hours[i] > 23 || old.minutes[i] > 59) {
                has_invalid_field = true;
                continue;
            }
            s_alarms[i].hours    = old.hours[i];
            s_alarms[i].minutes  = old.minutes[i];
            s_alarms[i].enabled  = (old.enabled[i] != 0);
            s_alarms[i].days_mask = 0;   /* 旧数据没有这个概念：按每天解释 */
            s_alarms[i].ringtone[0] = '\0';  /* 旧数据没有铃声：默认方波 */
        }
        portEXIT_CRITICAL(&s_lock);

        ESP_LOGI(TAG, "闹钟配置从版本 1 升级：重复规则按每天、铃声按默认补齐");
        if (has_invalid_field) {
            ESP_LOGW(TAG, "旧版闹钟配置含越界字段，越界的条目保留默认值");
        }
        return;
    }

    if (length != sizeof(alarm_blob_t)) {
        nvs_close(handle);
        ESP_LOGW(TAG, "闹钟配置长度未知（%u 字节），使用默认值", (unsigned)length);
        return;
    }

    /* ---- 版本 2：当前格式 ---- */
    alarm_blob_t blob;
    size_t want = sizeof(blob);
    err = nvs_get_blob(handle, ALARM_NVS_KEY, &blob, &want);
    nvs_close(handle);

    if (err != ESP_OK || want != sizeof(blob) || blob.magic != ALARM_BLOB_MAGIC) {
        ESP_LOGW(TAG, "读取闹钟配置失败或内容不匹配，使用默认值");
        return;
    }
    if (blob.version != ALARM_BLOB_VERSION) {
        /* 未知版本：不猜测字段含义，保留默认值而不是读出一组乱码时间。 */
        ESP_LOGW(TAG, "闹钟配置版本未知（%u），使用默认值", (unsigned)blob.version);
        return;
    }

    /* 铃声字段可能来自被截断/损坏的 blob：强制最后 1 字节为 NUL，
       保证 strcmp/fopen 不会越过字段边界。 */
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        blob.ringtone[i][MUSIC_PATH_MAX - 1] = '\0';
    }

    bool has_invalid_field = false;
    portENTER_CRITICAL(&s_lock);
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        if (blob.hours[i] > 23 || blob.minutes[i] > 59) {
            has_invalid_field = true;
            continue;
        }
        s_alarms[i].hours    = blob.hours[i];
        s_alarms[i].minutes  = blob.minutes[i];
        s_alarms[i].enabled  = (blob.enabled[i] != 0);
        s_alarms[i].days_mask = (uint8_t)(blob.days_mask[i] & 0x7Fu);
        memcpy(s_alarms[i].ringtone, blob.ringtone[i], MUSIC_PATH_MAX);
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
    memset(&blob, 0, sizeof(blob));   /* 未使用的高位/填充保持确定的 0 */
    blob.magic = ALARM_BLOB_MAGIC;
    blob.version = ALARM_BLOB_VERSION;

    portENTER_CRITICAL(&s_lock);
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        blob.hours[i] = s_alarms[i].hours;
        blob.minutes[i] = s_alarms[i].minutes;
        blob.enabled[i] = s_alarms[i].enabled ? 1u : 0u;
        blob.days_mask[i] = (uint8_t)(s_alarms[i].days_mask & 0x7Fu);
        memcpy(blob.ringtone[i], s_alarms[i].ringtone, MUSIC_PATH_MAX);
    }
    portEXIT_CRITICAL(&s_lock);

    /* 内存里的路径在写入前已经保证 NUL 结尾；这里再兜一次底，避免任何一个
       损坏的字段让 blob 里出现无终止的字符串。 */
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        blob.ringtone[i][MUSIC_PATH_MAX - 1] = '\0';
    }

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

    /* 老接口只负责时间与启停：先取出当前的重复规则与铃声原样传下去，
       避免调用方为了改一个时间被悄悄重置成"每天 + 默认铃声"。 */
    uint8_t days_mask;
    char ringtone[MUSIC_PATH_MAX];
    portENTER_CRITICAL(&s_lock);
    days_mask = s_alarms[index].days_mask;
    memcpy(ringtone, s_alarms[index].ringtone, MUSIC_PATH_MAX);
    portEXIT_CRITICAL(&s_lock);
    ringtone[MUSIC_PATH_MAX - 1] = '\0';

    return timer_service_alarm_set_extended(index, hours, minutes, enabled,
                                            days_mask, ringtone);
}

esp_err_t timer_service_alarm_set_extended(uint8_t index, uint8_t hours, uint8_t minutes,
                                           bool enabled, uint8_t days_mask,
                                           const char *ringtone_path) {
    if (index >= TIMER_SERVICE_ALARM_COUNT || hours > 23 || minutes > 59) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_initialized) return ESP_ERR_INVALID_STATE;

    /* 路径必须能完整放进固定字段。超长路径直接拒绝，而不是截断成一个
       看起来合法、实际指向别的文件的路径。 */
    if (ringtone_path != NULL && strnlen(ringtone_path, MUSIC_PATH_MAX) >= MUSIC_PATH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&s_lock);
    s_alarms[index].hours = hours;
    s_alarms[index].minutes = minutes;
    s_alarms[index].enabled = enabled;
    s_alarms[index].days_mask = (uint8_t)(days_mask & 0x7Fu);
    if (ringtone_path == NULL || ringtone_path[0] == '\0') {
        s_alarms[index].ringtone[0] = '\0';
    } else {
        size_t length = strlen(ringtone_path);
        memcpy(s_alarms[index].ringtone, ringtone_path, length + 1u);
    }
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

uint8_t timer_service_alarm_ringing_index(void) {
    portENTER_CRITICAL(&s_lock);
    uint8_t index = s_alarm_ringing ? s_alarm_ringing_index : 0xFFu;
    portEXIT_CRITICAL(&s_lock);
    return index;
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
 * @brief 判断当前响铃请求是否已被关闭或被新请求取代
 *
 * @details
 * 传入参数：
 *   - generation: [in] 本任务开始处理时的响铃代号
 * 做哪些处理：在锁内同时检查停止标志与代号。
 * 返回哪些值：
 *   - true: 应尽快退出
 *   - false: 继续播放
 */
static bool ring_request_cancelled(uint32_t generation) {
    portENTER_CRITICAL(&s_lock);
    bool cancelled = s_ring_stop || (s_ring_generation != generation);
    portEXIT_CRITICAL(&s_lock);
    return cancelled;
}

/**
 * @brief 带短暂重试地申请音频通路
 *
 * @details
 * 传入参数：
 *   - sample_rate: [in] 采样率（Hz）
 *   - generation: [in] 响铃代号，用于在重试期间响应 Dismiss
 * 做哪些处理：最多尝试 RING_ACQUIRE_RETRIES 次、每次间隔
 *            RING_ACQUIRE_RETRY_MS；等待期间若请求被取消立即返回。
 *            重试是为了给音乐播放器一点时间收到 EVENT_TIMER_ALARM_FIRED
 *            并归还租约，而不是一看到"忙"就直接放弃发声。
 * 返回哪些值：
 *   - ESP_OK: 已持有通路
 *   - ESP_ERR_INVALID_STATE: 请求在等待期间被取消
 *   - 其它: 最后一次 audio_hal_acquire() 的错误码
 */
static esp_err_t ring_acquire_with_retry(uint32_t sample_rate, uint32_t generation) {
    esp_err_t err = ESP_FAIL;

    for (int attempt = 0; attempt < RING_ACQUIRE_RETRIES; attempt++) {
        if (ring_request_cancelled(generation)) {
            return ESP_ERR_INVALID_STATE;
        }
        err = audio_hal_acquire(TIMER_AUDIO_OWNER, sample_rate);
        if (err == ESP_OK) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(RING_ACQUIRE_RETRY_MS));
    }
    return err;
}

/**
 * @brief 归还响铃租约，失败只告警
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 audio_hal_release(TIMER_AUDIO_OWNER)。只归还自己的
 *            租约：音乐播放器仍持有通路时 codec 不会被关掉。
 * 返回哪些值：无
 */
static void ring_release(void) {
    esp_err_t err = audio_hal_release(TIMER_AUDIO_OWNER);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "响铃结束后归还音频通路失败: %s", esp_err_to_name(err));
    }
}

/**
 * @brief 播放内置方波（默认铃声/回退路径）
 *
 * @details
 * 传入参数：
 *   - generation: [in] 响铃代号
 * 做哪些处理：按 16 kHz 申请通路，分 15 次写入静态方波缓冲（约 3 秒），
 *            每次写入前检查是否被取消；结束后归还租约。申请失败时只告警：
 *            界面照常报警，只是没有声音。
 * 返回哪些值：无
 */
static void ring_play_tone(uint32_t generation) {
    esp_err_t err = ring_acquire_with_retry(RING_SAMPLE_RATE, generation);
    if (err == ESP_ERR_INVALID_STATE) {
        return;   /* 用户已经关闭，不必再补声音 */
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "音频 codec 打开失败(%s)，本次闹钟只报警不发声",
                 esp_err_to_name(err));
        return;
    }

    for (uint32_t burst = 0; burst < RING_BURST_COUNT; burst++) {
        if (ring_request_cancelled(generation)) {
            break;
        }
        err = audio_hal_write(s_tone_buf, sizeof(s_tone_buf), NULL);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "响铃写入失败: %s", esp_err_to_name(err));
            break;
        }
    }

    ring_release();
}

/**
 * @brief 跳过 MP3 文件开头的 ID3v2 标签
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 * 做哪些处理：读 10 字节头；是 ID3 就按同步安全整数解析标签长度并定位到
 *            音频数据起点（v2.4 还要算上可选 footer）；否则回到文件开头。
 * 返回哪些值：音频数据起点（字节偏移），失败时返回 0（已 rewind）
 */
static long ring_skip_id3v2(FILE *f) {
    uint8_t hdr[10];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        rewind(f);
        return 0;
    }
    if (memcmp(hdr, "ID3", 3) != 0) {
        rewind(f);
        return 0;
    }

    uint32_t tag_size = ((uint32_t)(hdr[6] & 0x7Fu) << 21) |
                        ((uint32_t)(hdr[7] & 0x7Fu) << 14) |
                        ((uint32_t)(hdr[8] & 0x7Fu) << 7) |
                        (uint32_t)(hdr[9] & 0x7Fu);
    long start = 10L + (long)tag_size;
    if (hdr[3] == 4 && (hdr[5] & 0x10u) != 0) {
        start += 10;   /* ID3v2.4 footer */
    }
    if (fseek(f, start, SEEK_SET) != 0) {
        rewind(f);
        return 0;
    }
    return start;
}

/**
 * @brief 用 minimp3 播放一个自定义 MP3 铃声
 *
 * @details
 * 传入参数：
 *   - path: [in] MP3 完整路径
 *   - generation: [in] 响铃代号
 * 做哪些处理：
 *   1. 打开文件、跳过 ID3v2、复位解码器；
 *   2. 逐帧解码，按**文件头里的采样率**申请音频通路（10 次 × 100 ms 重试）；
 *   3. 双声道混成单声道后写入 I2S；
 *   4. 任何路径都归还租约；读缓冲与 PCM 缓冲在初始化时分配，这里不 malloc。
 * 返回哪些值：
 *   - ESP_OK: 正常播到文件末尾
 *   - ESP_ERR_INVALID_STATE: 用户在播放途中关闭了闹钟（不要回退方波）
 *   - ESP_ERR_NOT_FOUND: 文件打不开
 *   - 其它: 解码/音频写入失败的错误码（调用方回退到方波）
 */
static esp_err_t ring_play_file(const char *path, uint32_t generation) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    (void)ring_skip_id3v2(f);
    minimp3_adapter_reset(s_ring_decoder);

    size_t buf_len = 0;
    size_t buf_pos = 0;
    bool eof = false;
    bool played_any = false;
    uint32_t opened_rate = 0;
    esp_err_t result = ESP_OK;

    for (;;) {
        if (ring_request_cancelled(generation)) {
            result = ESP_ERR_INVALID_STATE;
            break;
        }

        /* ---- 补数据：把未消费的尾巴移到缓冲头 ---- */
        if (!eof) {
            if (buf_pos > 0) {
                memmove(s_ring_read_buf, s_ring_read_buf + buf_pos, buf_len - buf_pos);
                buf_len -= buf_pos;
                buf_pos = 0;
            }
            if (buf_len < RING_READ_BUF_BYTES) {
                size_t space = RING_READ_BUF_BYTES - buf_len;
                size_t got = fread(s_ring_read_buf + buf_len, 1, space, f);
                if (got < space) {
                    if (ferror(f)) {
                        result = ESP_FAIL;
                        break;
                    }
                    eof = true;
                }
                buf_len += got;
            }
        }

        if (buf_pos >= buf_len) {
            break;   /* 正常播完 */
        }

        minimp3_decode_result_t decoded;
        esp_err_t derr = minimp3_adapter_decode(s_ring_decoder,
                                                s_ring_read_buf + buf_pos,
                                                buf_len - buf_pos,
                                                s_ring_pcm_stereo,
                                                MINIMP3_ADAPTER_MAX_SAMPLES,
                                                &decoded);
        if (derr != ESP_OK) {
            result = derr;
            break;
        }

        if (decoded.consumed == 0) {
            if (eof) {
                break;
            }
            /* 缓冲里找不到完整帧：按垃圾字节处理，逐字节重新同步。 */
            buf_pos++;
            continue;
        }
        buf_pos += (size_t)decoded.consumed;

        if (decoded.samples <= 0) {
            continue;
        }
        if (decoded.channels <= 0 || decoded.channels > 2 || decoded.sample_rate <= 0) {
            continue;
        }

        if (opened_rate == 0) {
            esp_err_t aerr = ring_acquire_with_retry((uint32_t)decoded.sample_rate,
                                                     generation);
            if (aerr != ESP_OK) {
                result = aerr;
                break;
            }
            opened_rate = (uint32_t)decoded.sample_rate;
            ESP_LOGI(TAG, "自定义铃声按 %lu Hz 打开音频通路",
                     (unsigned long)opened_rate);
        }
        /* 同一 MP3 流的采样率应当恒定；万一变化，不重开 codec，继续按已打开
           的采样率输出，最多音高略有偏差，但不会打断报警。 */

        int samples = decoded.samples;
        int channels = decoded.channels;
        if (channels == 2) {
            for (int i = 0; i < samples; i++) {
                int32_t left = s_ring_pcm_stereo[2 * i];
                int32_t right = s_ring_pcm_stereo[2 * i + 1];
                s_ring_pcm_mono[i] = (int16_t)((left + right) / 2);
            }
        } else {
            memcpy(s_ring_pcm_mono, s_ring_pcm_stereo, (size_t)samples * sizeof(int16_t));
        }

        size_t bytes = (size_t)samples * sizeof(int16_t);
        size_t written = 0;
        esp_err_t werr = audio_hal_write(s_ring_pcm_mono, bytes, &written);
        if (werr != ESP_OK || written != bytes) {
            result = (werr != ESP_OK) ? werr : ESP_FAIL;
            break;
        }
        played_any = true;
    }

    if (fclose(f) != 0) {
        ESP_LOGW(TAG, "关闭铃声文件失败: %s", path);
    }
    if (opened_rate != 0) {
        ring_release();
    }
    /* 整个文件一帧都没解出来 = 不是可播放的 MP3（或内容损坏）：让调用方
       回退到方波，而不是静默地"播完了"。 */
    if (result == ESP_OK && !played_any) {
        result = ESP_ERR_NOT_SUPPORTED;
    }
    return result;
}

/**
 * @brief 响铃任务：等通知、播放自定义 MP3 或方波
 *
 * @details
 * 传入参数：
 *   - arg: [in] 未使用
 * 做哪些处理：
 *   1. 等待任务通知；
 *   2. 在锁内快照当前闹钟的铃声路径；
 *   3. 路径非空且解码器/缓冲可用时播放 MP3；文件打不开、解码失败或
 *      通路申请失败时回退到方波，并写清回退原因；
 *   4. 收到停止请求或响铃代号变化时提前退出；
 *   5. **不清除 s_alarm_ringing**：闹钟保持"等待用户关闭"状态，声音播完
 *      后 Dismiss 仍然有效。
 * 返回哪些值：无（任务不返回）
 */
static void timer_ring_task(void *arg) {
    (void)arg;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        uint32_t generation;
        char ringtone[MUSIC_PATH_MAX];
        portENTER_CRITICAL(&s_lock);
        generation = s_ring_generation;
        if (s_alarm_ringing_index < TIMER_SERVICE_ALARM_COUNT) {
            memcpy(ringtone, s_alarms[s_alarm_ringing_index].ringtone, MUSIC_PATH_MAX);
        } else {
            ringtone[0] = '\0';
        }
        portEXIT_CRITICAL(&s_lock);
        ringtone[MUSIC_PATH_MAX - 1] = '\0';

        bool custom_handled = false;

        if (ringtone[0] != '\0') {
            if (s_ring_decoder == NULL || s_ring_read_buf == NULL ||
                s_ring_pcm_stereo == NULL || s_ring_pcm_mono == NULL) {
                ESP_LOGW(TAG, "自定义铃声不可用（解码器/缓冲未初始化），回退到方波");
            } else {
                esp_err_t err = ring_play_file(ringtone, generation);
                if (err == ESP_OK) {
                    custom_handled = true;
                } else if (err == ESP_ERR_INVALID_STATE) {
                    custom_handled = true;   /* 用户已关闭，不要再补方波 */
                } else {
                    ESP_LOGW(TAG, "自定义铃声播放失败(%s)，回退到方波: %s",
                             esp_err_to_name(err), ringtone);
                }
            }
        }

        if (!custom_handled && !ring_request_cancelled(generation)) {
            ring_play_tone(generation);
        }
    }
}

/**
 * @brief 由年月日推算星期（0=周一 … 6=周日）
 *
 * @details
 * 传入参数：
 *   - year: [in] 公历年份（HAL 已保证 2000–2099）
 *   - month: [in] 月 1–12
 *   - day: [in] 日 1–31
 * 做哪些处理：
 *   1. 用 Sakamoto 算法算出 0=周日 … 6=周六（与 PCF85063 的 dotw 编码一致）；
 *   2. 旋转成 0=周一 … 6=周日，与 days_mask 的 bit 编号对齐。
 *   星期完全由日期决定，**不读 RTC 的星期寄存器**（rtc_time_t 里也没有这个
 *   字段）：多一个寄存器就多一个可能不一致的真相源。
 * 返回哪些值：0=周一 … 6=周日
 */
static uint8_t weekday_monday0(uint16_t year, uint8_t month, uint8_t day) {
    static const uint8_t offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    uint16_t y = (month < 3) ? (uint16_t)(year - 1u) : year;
    uint32_t sunday0 = (uint32_t)y + (uint32_t)(y / 4u) - (uint32_t)(y / 100u) +
                       (uint32_t)(y / 400u) + (uint32_t)offsets[month - 1u] +
                       (uint32_t)day;
    sunday0 %= 7u;
    return (uint8_t)((sunday0 + 6u) % 7u);
}

/**
 * @brief 周期任务里的一秒一次闹钟匹配
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. RTC 未就绪、读取失败、OS 停振（时间不可信）时跳过匹配；
 *   2. 由年月日推算星期，逐项检查小时/分钟、启用标志与 days_mask
 *      （0 视为每天）；
 *   3. 同一分钟内只触发一次（"分钟键"去重）；
 *   4. 触发时逐项发布 EVENT_TIMER_ALARM_FIRED；若当前没有响铃请求，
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

    /* 星期由日期现算，bit0=周一 … bit6=周日，与 days_mask 的编码一致。 */
    uint8_t weekday_bit = (uint8_t)(1u << weekday_monday0(time.year, time.month, time.day));

    uint8_t fired[TIMER_SERVICE_ALARM_COUNT];
    uint8_t fired_count = 0;
    bool need_ring = false;

    portENTER_CRITICAL(&s_lock);
    for (uint8_t i = 0; i < TIMER_SERVICE_ALARM_COUNT; i++) {
        if (!s_alarms[i].enabled) continue;
        if (s_alarms[i].hours != time.hour || s_alarms[i].minutes != time.minute) continue;
        /* days_mask == 0 表示每天；否则当天对应的 bit 必须置位。 */
        if (s_alarms[i].days_mask != 0 &&
            (s_alarms[i].days_mask & weekday_bit) == 0) continue;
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

    /* 自定义铃声的解码器与缓冲：一次性分配，响铃路径里不再 malloc。
       任何一步失败都只让"自定义铃声"降级为方波，闹钟本身不受影响。 */
    s_ring_decoder = NULL;
    s_ring_read_buf = NULL;
    s_ring_pcm_stereo = NULL;
    s_ring_pcm_mono = NULL;
    esp_err_t ring_decoder_err = minimp3_adapter_create(&s_ring_decoder);
    if (ring_decoder_err == ESP_OK) {
        s_ring_read_buf = (uint8_t *)heap_caps_malloc(
            RING_READ_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_ring_pcm_stereo = (int16_t *)heap_caps_malloc(
            (size_t)MINIMP3_ADAPTER_MAX_SAMPLES * sizeof(int16_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_ring_pcm_mono = (int16_t *)heap_caps_malloc(
            (size_t)RING_MONO_SAMPLES * sizeof(int16_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (ring_decoder_err != ESP_OK || s_ring_read_buf == NULL ||
        s_ring_pcm_stereo == NULL || s_ring_pcm_mono == NULL) {
        ESP_LOGW(TAG, "自定义铃声资源分配失败，所有闹钟将使用内置方波");
        heap_caps_free(s_ring_read_buf);
        heap_caps_free(s_ring_pcm_stereo);
        heap_caps_free(s_ring_pcm_mono);
        s_ring_read_buf = NULL;
        s_ring_pcm_stereo = NULL;
        s_ring_pcm_mono = NULL;
        if (s_ring_decoder != NULL) {
            minimp3_adapter_destroy(s_ring_decoder);
            s_ring_decoder = NULL;
        }
    }

    if (xTaskCreate(timer_ring_task, "timer_ring", RING_TASK_STACK, NULL,
                    RING_TASK_PRIORITY, &s_ring_task) != pdPASS) {
        /* 没有响铃任务只是听不到声音，报警事件仍然发布，因此不判为初始化失败。 */
        s_ring_task = NULL;
        ESP_LOGW(TAG, "响铃任务创建失败——闹钟将只报警不发声（栈 %u 字节；内部内存空闲 %u，最大连续块 %u）",
                 (unsigned)RING_TASK_STACK,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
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

    /* 把启动时从 NVS 读到的闹钟状态告诉 PowerService：有闹钟启用就不深睡。
       倒计时/秒表此时必为空闲，不必发布。 */
    publish_power_hold(POWER_HOLD_TIMER_ALARM, any_alarm_enabled());

    ESP_LOGI(TAG, "计时服务已就绪（倒计时 %u 秒，%u 个闹钟，自定义铃声%s）",
             (unsigned)COUNTDOWN_DEFAULT_SEC, (unsigned)TIMER_SERVICE_ALARM_COUNT,
             (s_ring_decoder != NULL) ? "可用" : "不可用");
    return ESP_OK;
}
