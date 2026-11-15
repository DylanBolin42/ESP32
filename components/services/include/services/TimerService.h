/**
 * @file TimerService.h
 * @brief 倒计时 / 秒表 / 闹钟共用的计时服务
 *
 * @details
 * 计时状态放在服务层而不是 App 层，原因很直接：`AppManager::switchToApp()`
 * 在切走界面时会调用旧 App 的 `destroy()`，把 App 的成员变量连同画布一起
 * 丢掉。用户离开倒计时界面去别处转一圈，回来时剩余时间必须还在走；闹钟更
 * 是必须在 App 不存在的时刻也能响。因此：
 *
 * - 计时基准用 `esp_timer_get_time()`（单调微秒），不受 RTC 校时影响；
 * - 服务内部有一个 200 ms 的周期任务推进状态机（0.1 s 显示精度足够），
 *   App 只读状态、不轮询计时，也不在 App 里保存剩余时间；
 * - 闹钟匹配由同一个周期任务每秒读一次 RTC 完成，触发后通过 event_bus
 *   发布 EVENT_TIMER_ALARM_FIRED。
 *
 * ## 事件
 *
 * 事件 ID 定义在 `event_bus.h` 的 0x0070–0x007F 段：
 *
 * | 事件 | 值 | 载荷 |
 * | :--- | ---: | :--- |
 * | `EVENT_TIMER_COUNTDOWN_DONE` | 0x0070 | 无（data 为 NULL） |
 * | `EVENT_TIMER_ALARM_FIRED` | 0x0071 | `timer_alarm_event_t`，data_len = sizeof(该结构) |
 * | `EVENT_TIMER_ALARM_DISMISSED` | 0x0072 | `timer_alarm_event_t`；index 为被关闭的闹钟 |
 * | `EVENT_TIMER_STATE_CHANGED` | 0x0073 | `timer_state_event_t` |
 *
 * event_bus 是同步分发：载荷指针只在 `event_bus_publish()` 调用期间有效，
 * 订阅方必须当场把字段拷走。倒计时/秒表界面不必订阅这些事件——它们每帧
 * 调用 getter 取状态即可；闹钟界面订阅 `EVENT_TIMER_ALARM_FIRED`。
 *
 * ## 响铃与音频通路
 *
 * 响铃由服务内的独立任务用 `audio_hal_open(16000)` + `audio_hal_write()`
 * 播放一段方波，约 3 秒后自动停止并关闭 codec。**降级路径**：`audio_hal_open()`
 * 失败（codec 被别的模块占用、HAL 初始化失败等）时只打日志、不发声，
 * 但 `EVENT_TIMER_ALARM_FIRED` 照常发布，界面照常报警。
 *
 * @note 与音乐播放器分支合并后，两者会争用同一个 ES8311 codec：
 *       `audio_hal` 没有"当前是否已打开"的查询接口，本服务无法区分
 *       "codec 本来是关的" 与 "音乐播放器正占着"，响铃结束时的
 *       `audio_hal_close()` 可能把播放器的通路一起关掉。合并时需要在
 *       audio_hal 上补一个占用/租约机制，而不是在两边各自猜。
 */

#ifndef TIMER_SERVICE_H
#define TIMER_SERVICE_H

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 支持的闹钟个数 */
#define TIMER_SERVICE_ALARM_COUNT       4
/** 秒表分圈环形缓冲容量（超过后覆盖最早的一圈） */
#define TIMER_SERVICE_STOPWATCH_LAP_CAP 32
/** 倒计时允许设置的最长秒数（99:59:59） */
#define TIMER_SERVICE_COUNTDOWN_MAX_SEC 359999u

/**
 * @brief 计时器运行状态（秒表使用；倒计时在事件载荷里也用同一枚举）
 */
typedef enum {
    TIMER_RUN_STATE_IDLE = 0,  /**< 空闲：秒表尚未开始 */
    TIMER_RUN_STATE_RUNNING,   /**< 正在计时 */
    TIMER_RUN_STATE_PAUSED,    /**< 已暂停 */
    TIMER_RUN_STATE_DONE,      /**< 倒计时已归零（仅倒计时会出现） */
} timer_run_state_t;

/**
 * @brief 单个闹钟的配置
 */
typedef struct {
    uint8_t hours;    /**< 小时，0–23 */
    uint8_t minutes;  /**< 分钟，0–59 */
    bool    enabled;  /**< 是否启用匹配 */
} timer_alarm_t;

/**
 * @brief 闹钟事件的载荷（EVENT_TIMER_ALARM_FIRED / EVENT_TIMER_ALARM_DISMISSED）
 *
 * @note 结构里没有填充字节，data_len 恒为 3。指针只在发布期间有效。
 */
typedef struct {
    uint8_t index;    /**< 闹钟索引，0 – TIMER_SERVICE_ALARM_COUNT-1 */
    uint8_t hours;    /**< 触发时该闹钟的小时 */
    uint8_t minutes;  /**< 触发时该闹钟的分钟 */
} timer_alarm_event_t;

/**
 * @brief 状态变更事件的来源
 */
typedef enum {
    TIMER_CHANGE_COUNTDOWN = 0,  /**< 倒计时状态变化 */
    TIMER_CHANGE_STOPWATCH,      /**< 秒表状态变化 */
    TIMER_CHANGE_ALARM,          /**< 闹钟配置变化（启停/调整） */
} timer_change_source_t;

/**
 * @brief 状态变更事件的载荷（EVENT_TIMER_STATE_CHANGED）
 *
 * @note 指针只在发布期间有效，订阅方需当场拷贝。
 */
typedef struct {
    uint8_t source;  /**< timer_change_source_t */
    uint8_t state;   /**< timer_run_state_t；闹钟来源时为 1=启用、0=停用 */
    uint8_t index;   /**< 闹钟索引；非闹钟来源时为 0xFF */
} timer_state_event_t;

/**
 * @brief 初始化计时服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 从 NVS（命名空间 "settings"，键 "alarms"）读取最多 4 个闹钟配置；
 *      键不存在或内容非法时使用默认值（07:00 / 08:00 / 12:00 / 18:00，
 *      全部停用）。读取失败只告警，服务仍以默认值工作；
 *   2. 生成响铃用的方波 PCM 缓冲区（静态缓冲，不动态分配）；
 *   3. 创建 200 ms 周期任务与响铃任务。
 * 返回哪些值：
 *   - ESP_OK: 周期任务已启动（响铃任务失败只告警，闹钟仍会发布事件）
 *   - ESP_FAIL: 周期任务创建失败
 * @note 重复调用无副作用。读取 NVS 前会调用 nvs_flash_init()，但**绝不**
 *       调用 nvs_flash_erase()：NVS 里还有与凭据相关的状态，擦除是其他
 *       模块的决定。因此本服务不 include SettingsService.h（服务之间只
 *      通过 event_bus 通信），只与它共用同一个 NVS 命名空间。
 */
esp_err_t timer_service_init(void);

/* ========================================================================= */
/*                                倒计时                                     */
/* ========================================================================= */

/**
 * @brief 设置倒计时时长并停在起点
 *
 * @details
 * 传入参数：
 *   - seconds: [in] 时长秒数，1 – TIMER_SERVICE_COUNTDOWN_MAX_SEC
 * 做哪些处理：把配置时长与剩余时间都设为 seconds，停止计时并清除"已归零"
 *            标志。默认时长是 300 秒（5 分钟）。
 * 返回哪些值：
 *   - ESP_OK: 设置成功
 *   - ESP_ERR_INVALID_ARG: seconds 为 0 或超过上限
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 */
esp_err_t timer_service_countdown_set(uint32_t seconds);

/**
 * @brief 在当前剩余时间上增减
 *
 * @details
 * 传入参数：
 *   - delta_seconds: [in] 增减秒数，可为负；界面上的 +1min / +10s / −10s
 *                     分别传 60 / 10 / -10
 * 做哪些处理：
 *   - 配置时长与剩余时间同时按 delta 调整，结果限制在
 *     [1, TIMER_SERVICE_COUNTDOWN_MAX_SEC] 秒；
 *   - 正在计时时同步平移结束时刻，不会因为按了 +10s 而跳一下；
 *   - 已归零（TIMER_RUN_STATE_DONE）时按下正向增量会重新得到可计时时间，
 *     并清除"已归零"标志；
 *   - 剩余时间被减到 0 时保持"已归零"状态，不做特殊处理。
 * 返回哪些值：
 *   - ESP_OK: 调整成功
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 */
esp_err_t timer_service_countdown_adjust(int32_t delta_seconds);

/**
 * @brief 开始或继续倒计时
 *
 * @details
 * 传入参数：无
 * 做哪些处理：已在计时则直接返回；剩余时间为 0（已归零或刚启动）时先
 *            重新装载配置时长，再从当前时刻开始计时。计时期间以
 *            esp_timer_get_time() 为唯一基准。
 * 返回哪些值：
 *   - ESP_OK: 已开始计时
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 */
esp_err_t timer_service_countdown_start(void);

/**
 * @brief 暂停倒计时
 *
 * @details
 * 传入参数：无
 * 做哪些处理：把"结束时刻 − 当前时刻"固化为剩余时间；未在计时时无副作用。
 * 返回哪些值：
 *   - ESP_OK: 已暂停（或本来就没在计时）
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 */
esp_err_t timer_service_countdown_pause(void);

/**
 * @brief 复位倒计时到配置时长并停止
 *
 * @details
 * 传入参数：无
 * 做哪些处理：剩余时间回到配置时长，停止计时并清除"已归零"标志。
 * 返回哪些值：
 *   - ESP_OK: 复位成功
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 * @note 界面在归零后一直显示 "Time's up"，直到调用本函数。
 */
esp_err_t timer_service_countdown_reset(void);

/**
 * @brief 取倒计时剩余时间
 *
 * @details
 * 传入参数：无
 * 做哪些处理：正在计时时按当前时刻现算；暂停/空闲时返回固化值。
 * 返回哪些值：剩余毫秒数，已归零时为 0
 */
uint32_t timer_service_countdown_remaining_ms(void);

/**
 * @brief 取倒计时配置时长
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回最近一次 set/adjust 后的总时长。
 * 返回哪些值：配置时长毫秒数
 */
uint32_t timer_service_countdown_duration_ms(void);

/**
 * @brief 查询倒计时是否正在走
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读内部状态。
 * 返回哪些值：
 *   - true: 正在计时
 *   - false: 暂停、空闲或已归零
 */
bool timer_service_countdown_is_running(void);

/**
 * @brief 查询倒计时是否已归零
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读"已归零"标志。该标志只在 reset / set / adjust 正向 /
 *            start 重新装载时清除。
 * 返回哪些值：
 *   - true: 已归零（界面应显示 "Time's up"）
 *   - false: 未归零
 */
bool timer_service_countdown_is_done(void);

/* ========================================================================= */
/*                                 秒表                                      */
/* ========================================================================= */

/**
 * @brief 启动或继续秒表
 *
 * @details
 * 传入参数：无
 * 做哪些处理：已在走则无副作用；空闲/暂停时从当前累计值继续。
 * 返回哪些值：
 *   - ESP_OK: 已启动
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 */
esp_err_t timer_service_stopwatch_start(void);

/**
 * @brief 暂停秒表
 *
 * @details
 * 传入参数：无
 * 做哪些处理：把当前累计时间固化；未在走时无副作用。
 * 返回哪些值：
 *   - ESP_OK: 已暂停（或本来就没在走）
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 */
esp_err_t timer_service_stopwatch_pause(void);

/**
 * @brief 记录一圈
 *
 * @details
 * 传入参数：无
 * 做哪些处理：计算距上一圈的用时并写入环形缓冲（容量 32 圈，超过后覆盖
 *            最早的一圈）。只在**正在计时**时有意义。
 * 返回哪些值：
 *   - ESP_OK: 已记录
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化，或秒表不在计时状态
 */
esp_err_t timer_service_stopwatch_lap(void);

/**
 * @brief 复位秒表
 *
 * @details
 * 传入参数：无
 * 做哪些处理：累计时间归零、清空分圈、状态回到空闲。
 * 返回哪些值：
 *   - ESP_OK: 复位成功
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 */
esp_err_t timer_service_stopwatch_reset(void);

/**
 * @brief 取秒表当前累计用时
 *
 * @details
 * 传入参数：无
 * 做哪些处理：正在走时按当前时刻现算，否则返回固化值。
 * 返回哪些值：累计毫秒数（uint32，约 49 天回绕）
 */
uint32_t timer_service_stopwatch_elapsed_ms(void);

/**
 * @brief 取秒表运行状态
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读内部状态。
 * 返回哪些值：
 *   - TIMER_RUN_STATE_IDLE: 尚未开始
 *   - TIMER_RUN_STATE_RUNNING: 正在计时
 *   - TIMER_RUN_STATE_PAUSED: 已暂停
 */
timer_run_state_t timer_service_stopwatch_get_state(void);

/**
 * @brief 取累计分圈数
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回自上次复位以来的总圈数；它可能大于环形缓冲容量 32。
 * 返回哪些值：分圈总数
 */
uint32_t timer_service_stopwatch_lap_count(void);

/**
 * @brief 取最近的分圈用时
 *
 * @details
 * 传入参数：
 *   - out_ms: [out] 输出缓冲，按**从新到旧**排列，out_ms[0] 是最新一圈
 *   - max_count: [in] 输出缓冲能容纳的圈数
 * 做哪些处理：把环形缓冲里最多 min(max_count, 32) 圈复制到调用方缓冲。
 * 返回哪些值：实际写入 out_ms 的圈数；参数无效时返回 0
 */
uint32_t timer_service_stopwatch_get_laps(uint32_t *out_ms, uint32_t max_count);

/* ========================================================================= */
/*                                 闹钟                                      */
/* ========================================================================= */

/**
 * @brief 取支持的闹钟个数
 *
 * @details
 * 传入参数：无
 * 做哪些处理：固定返回 TIMER_SERVICE_ALARM_COUNT（4）。
 * 返回哪些值：闹钟个数
 */
uint8_t timer_service_alarm_count(void);

/**
 * @brief 读取一个闹钟的配置
 *
 * @details
 * 传入参数：
 *   - index: [in] 闹钟索引，0 – TIMER_SERVICE_ALARM_COUNT-1
 *   - out: [out] 输出配置
 * 做哪些处理：拷贝内部配置，调用方拿到的是快照。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: index 越界或 out 为空
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 */
esp_err_t timer_service_alarm_get(uint8_t index, timer_alarm_t *out);

/**
 * @brief 写入一个闹钟的配置并持久化
 *
 * @details
 * 传入参数：
 *   - index: [in] 闹钟索引
 *   - hours: [in] 小时 0–23
 *   - minutes: [in] 分钟 0–59
 *   - enabled: [in] 是否启用
 * 做哪些处理：先更新内存中的配置，再把全部闹钟写回 NVS。NVS 写入失败时
 *            内存配置已经生效，返回错误码供调用方提示"无法持久化"。
 * 返回哪些值：
 *   - ESP_OK: 写入并持久化成功
 *   - ESP_ERR_INVALID_ARG: index / hours / minutes 越界
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 *   - 其它: NVS 写入失败的错误码（内存配置仍然生效）
 */
esp_err_t timer_service_alarm_set(uint8_t index, uint8_t hours, uint8_t minutes, bool enabled);

/**
 * @brief 切换一个闹钟的启用状态并持久化
 *
 * @details
 * 传入参数：
 *   - index: [in] 闹钟索引
 *   - enabled: [in] 新的启用状态
 * 做哪些处理：保留原时间，只改 enabled，然后持久化。
 * 返回哪些值：
 *   - ESP_OK: 修改并持久化成功
 *   - ESP_ERR_INVALID_ARG: index 越界
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 *   - 其它: NVS 写入失败的错误码（内存配置仍然生效）
 */
esp_err_t timer_service_alarm_set_enabled(uint8_t index, bool enabled);

/**
 * @brief 按分钟增减闹钟时间并持久化
 *
 * @details
 * 传入参数：
 *   - index: [in] 闹钟索引
 *   - delta_minutes: [in] 增减分钟数，可为负；小时按钮传 ±60，分钟按钮传 ±1
 * 做哪些处理：在 24 小时制上按分钟回绕（例如 00:05 减 10 分钟得到 23:55），
 *            保留启用状态，然后持久化。
 * 返回哪些值：
 *   - ESP_OK: 修改并持久化成功
 *   - ESP_ERR_INVALID_ARG: index 越界
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化
 *   - 其它: NVS 写入失败的错误码（内存配置仍然生效）
 */
esp_err_t timer_service_alarm_adjust(uint8_t index, int16_t delta_minutes);

/**
 * @brief 关闭正在响的闹钟
 *
 * @details
 * 传入参数：
 *   - index: [in] 要关闭的闹钟索引；传 0xFF 表示关闭当前响铃（不关心是谁）
 * 做哪些处理：停止响铃任务（它最多再写 200 ms 的 PCM 就会退出并关闭
 *            codec），发布 EVENT_TIMER_ALARM_DISMISSED。已触发的闹钟在
 *            当前这一分钟内不会再次触发。
 * 返回哪些值：
 *   - ESP_OK: 已请求停止
 *   - ESP_ERR_INVALID_ARG: index 越界且不是 0xFF
 *   - ESP_ERR_INVALID_STATE: 服务尚未初始化，或当前没有闹钟在响
 */
esp_err_t timer_service_alarm_dismiss(uint8_t index);

/**
 * @brief 查询是否有闹钟正在响
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读响铃标志。codec 打开失败时该标志会保持 false——界面据此
 *            仍然显示报警页，但用户听不到声音。
 * 返回哪些值：
 *   - true: 响铃中
 *   - false: 没有响铃
 */
bool timer_service_alarm_is_ringing(void);

#ifdef __cplusplus
}
#endif

#endif // TIMER_SERVICE_H
