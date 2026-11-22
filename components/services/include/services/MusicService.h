/**
 * @file MusicService.h
 * @brief microSD 音乐库索引与 MP3 播放服务
 *
 * @details
 * App 层不能包含 `hal_layer/` 或 `drivers/` 头文件，因此 SD 卡与音频硬件
 * 全部经本服务暴露。服务内部有两条独立任务：
 *
 *   - **扫描任务**：递归遍历 `/sdcard`（深度上限 8 层），索引 `.mp3` / `.m4a`，
 *     解析 ID3v1/ID3v2 与 MP4 `moov` 元数据，把结果写进 PSRAM 里的有界数组；
 *   - **播放任务**：用 minimp3 逐帧把 MP3 解成 16 bit PCM，经 `audio_hal_write()`
 *     喂 I2S；采样率变化时重新打开 codec。PCM 缓冲在初始化时一次性分配，
 *     循环里不做 malloc/free。
 *
 * **M4A 只解析元数据，不做 AAC 解码**（见设计文档）。`music_service_play()`
 * 遇到 M4A 会返回 `ESP_ERR_NOT_SUPPORTED`，并在状态里写入
 * `"AAC playback not supported"`，绝不静默失败或播噪音。
 *
 * ## 线程模型
 *
 * 所有对外接口都可以从**任意任务**调用；内部用互斥量保护索引/状态，控制
 * 命令经 FreeRTOS 队列交给播放任务。界面绘制仍必须在主任务
 * （`ui_service_update()` → `AppManager::update()` 路径）完成，这是 App 层
 * 的约束，不是本服务的。
 *
 * 扫描与播放互斥：播放进行中拒绝重新扫描，避免视图下标在播放途中失效；
 * 切换筛选（且筛选条件确实变化）会停止播放，因为“当前第几首”是相对视图的。
 */

#ifndef MUSIC_SERVICE_H
#define MUSIC_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 索引容量上限（条目数）。每条记录约 650 字节，全部放在 PSRAM。 */
#define MUSIC_MAX_TRACKS        2000
/** 路径字段容量（含 NUL）。FAT 长文件名上限 255。 */
#define MUSIC_PATH_MAX          256
/** 标题/艺术家/专辑/文件夹字段容量（含 NUL）。 */
#define MUSIC_FIELD_MAX         96
/** 每种筛选维度最多缓存的去重分组数。
 *  实机 316 首曲目（中文专辑/歌手目录）就超过了 128，扫描日志连续告警
 *  “分组数超过上限 128，后续分组不会出现在筛选列表”。512 覆盖 2000 首的
 *  极端情况；名字表在 PSRAM，3 × 512 × 96 字节约 144 KB。 */
#define MUSIC_MAX_GROUPS        512

/**
 * @brief 曲目文件格式
 */
typedef enum {
    MUSIC_FORMAT_MP3 = 0,  /**< MPEG 音频，可播放 */
    MUSIC_FORMAT_M4A,      /**< MP4 容器，仅解析元数据，不可播放 */
} music_format_t;

/**
 * @brief 播放模式
 */
typedef enum {
    MUSIC_MODE_SEQUENTIAL = 0,  /**< 顺序播放（到末尾回到第一首） */
    MUSIC_MODE_SHUFFLE,         /**< 随机播放 */
    MUSIC_MODE_REPEAT_ONE,      /**< 单曲循环 */
} music_play_mode_t;

/**
 * @brief 索引扫描状态
 */
typedef enum {
    MUSIC_SCAN_IDLE = 0,   /**< 尚未扫描 */
    MUSIC_SCAN_RUNNING,    /**< 正在扫描 */
    MUSIC_SCAN_DONE,       /**< 扫描完成 */
    MUSIC_SCAN_FAILED,     /**< 扫描失败（无卡、根目录不可读等） */
} music_scan_state_t;

/**
 * @brief 播放状态
 */
typedef enum {
    MUSIC_STATE_STOPPED = 0,  /**< 未播放 */
    MUSIC_STATE_PLAYING,      /**< 正在播放 */
    MUSIC_STATE_PAUSED,       /**< 已暂停 */
    MUSIC_STATE_ERROR,        /**< 最近一次播放出现错误，见 error_msg */
} music_playback_state_t;

/**
 * @brief 筛选维度
 */
typedef enum {
    MUSIC_FILTER_ALL = 0,  /**< 不筛选，视图 = 全部曲目 */
    MUSIC_FILTER_ARTIST,   /**< 按艺术家 */
    MUSIC_FILTER_ALBUM,    /**< 按专辑 */
    MUSIC_FILTER_FOLDER,   /**< 按文件夹 */
} music_filter_type_t;

/**
 * @brief 一条曲目索引记录
 *
 * @details
 * title/artist/album/folder 都已净化成**可打印 ASCII**：界面只启用拉丁字形，
 * 非 ASCII 字符在 LVGL 上会显示为空白。标题若元数据与文件名都没有可用 ASCII，
 * 会退化为 `"Unknown"`。artist/album 缺失时分别为 `"Unknown Artist"` /
 * `"Unknown Album"`，folder 缺失时为 `"Root"`。
 */
typedef struct {
    char     path[MUSIC_PATH_MAX];   /**< 完整路径，可直接 fopen */
    char     title[MUSIC_FIELD_MAX]; /**< 标题 */
    char     artist[MUSIC_FIELD_MAX];/**< 艺术家 */
    char     album[MUSIC_FIELD_MAX]; /**< 专辑 */
    char     genre[MUSIC_FIELD_MAX]; /**< 流派（ID3v1 流派号 / MP4 gnre），可空 */
    char     folder[MUSIC_FIELD_MAX];/**< 相对挂载点的文件夹（根为 "Root"） */
    uint32_t duration_ms;            /**< 时长（毫秒），0 表示未知 */
    uint16_t track_no;               /**< 音轨号，0 表示未知 */
    uint8_t  format;                 /**< music_format_t */
    uint8_t  reserved;               /**< 对齐保留 */
} music_track_t;

/**
 * @brief 索引扫描状态快照
 */
typedef struct {
    music_scan_state_t state;      /**< 扫描状态 */
    bool               sd_ready;   /**< SD 卡当前是否已挂载 */
    uint16_t           track_count;/**< 已索引曲目总数 */
    uint16_t           view_count; /**< 当前筛选视图里的曲目数 */
    char               last_error[64]; /**< 失败原因（ASCII，可直接显示） */
} music_scan_status_t;

/**
 * @brief 播放状态快照
 */
typedef struct {
    music_playback_state_t state;      /**< 播放状态 */
    music_play_mode_t      mode;       /**< 播放模式 */
    uint16_t               view_index; /**< 当前曲目在**当前视图**中的下标 */
    uint16_t               view_count; /**< 当前视图曲目数 */
    uint32_t               position_ms;/**< 当前播放位置（毫秒） */
    uint32_t               duration_ms;/**< 当前曲目时长（毫秒），0 未知 */
    uint8_t                volume;     /**< 音量 0-100 */
    char                   error_msg[64]; /**< 最近一次错误的 ASCII 说明，空串表示无 */
    music_track_t          track;      /**< 当前（或最近一首）曲目快照 */
} music_status_t;

/**
 * @brief 初始化音乐服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 在 PSRAM 里分配索引数组、视图下标数组、分组缓存与解码缓冲；
 *   2. 创建互斥量、两个命令队列与扫描/播放任务；
 *   3. 初始化播放/扫描状态（音量缓存取默认值，**不在这里下发音量**）；
 *   4. 启动首次扫描。**没插 SD 卡是正常状态**：扫描进入 FAILED 并记录
 *      `"No SD card"`，本函数仍返回 ESP_OK，设备照常启动。
 * 返回哪些值：
 *   - ESP_OK: 服务可用（无论 SD 卡是否存在）
 *   - ESP_ERR_NO_MEM: PSRAM 分配失败
 *   - ESP_ERR_INVALID_STATE: 互斥量/队列/任务创建失败
 *   - 其它: 内部错误
 * @note 本服务不碰 NVS：音量持久化归控制中心的 ControlApp（键 `volume`）。
 *       开机音量由 DeviceService 按用户保存值下发，这里再写一次会覆盖它。
 */
esp_err_t music_service_init(void);

/**
 * @brief 请求重新扫描 SD 卡
 *
 * @details
 * 传入参数：无
 * 做哪些处理：SD 卡未挂载时先尝试重新挂载；把扫描状态置为 RUNNING 并向
 *            扫描任务投递一次请求。已有请求在排队时返回 `ESP_ERR_INVALID_STATE`。
 * 返回哪些值：
 *   - ESP_OK: 请求已投递
 *   - ESP_ERR_INVALID_STATE: 服务未初始化、正在扫描或正在播放
 *   - 其它: 队列发送失败的错误码
 * @note 播放中拒绝重扫：扫描会重写索引，正在播放的“当前第几首”会失去意义。
 */
esp_err_t music_service_start_scan(void);

/**
 * @brief 读取索引扫描状态
 *
 * @details
 * 传入参数：
 *   - out: [out] 状态快照
 * 做哪些处理：加锁拷贝当前扫描状态与计数。
 * 返回哪些值：无
 * @note 可从任意任务调用；服务未初始化时把 state 置为 MUSIC_SCAN_FAILED。
 */
void music_service_get_scan_status(music_scan_status_t *out);

/**
 * @brief 按当前视图下标取一条曲目
 *
 * @details
 * 传入参数：
 *   - view_index: [in] 当前筛选视图中的下标（不筛选时即全局下标）
 *   - out: [out] 曲目快照
 * 做哪些处理：加锁把记录整条拷贝出来，调用方拿到的指针不会随后续扫描失效。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: out 为空
 *   - ESP_ERR_INVALID_STATE: 服务未初始化
 *   - ESP_ERR_INVALID_SIZE: 下标超出当前视图
 */
esp_err_t music_service_get_track(uint16_t view_index, music_track_t *out);

/**
 * @brief 按完整路径查找曲目标题
 *
 * @details
 * 传入参数：
 *   - path: [in] 曲目的完整路径（例如闹钟里保存的铃声路径）
 *   - out: [out] 标题输出缓冲
 *   - out_len: [in] 输出缓冲字节数
 * 做哪些处理：在**全部已索引曲目**里按路径精确匹配（不受当前筛选视图影响），
 *            命中时把 title 拷贝出来。找不到时 out 置空串。
 *            调用方通常只在配置变化时调用，不是每帧路径。
 * 返回哪些值：
 *   - ESP_OK: 找到并写入标题
 *   - ESP_ERR_INVALID_ARG: path/out 为空或 out_len 为 0
 *   - ESP_ERR_INVALID_STATE: 服务未初始化
 *   - ESP_ERR_NOT_FOUND: 索引里没有这条路径
 */
esp_err_t music_service_get_title_by_path(const char *path, char *out, size_t out_len);

/**
 * @brief 设置筛选条件
 *
 * @details
 * 传入参数：
 *   - type: [in] 筛选维度；MUSIC_FILTER_ALL 表示清除筛选
 *   - value: [in] 分组值（艺术家/专辑/文件夹名）；type 为 ALL 时忽略
 * 做哪些处理：重建视图下标数组（不复制曲目记录）。如果筛选条件确实变化，
 *            停止播放并把视图翻到第一页所需的状态（页数由 App 自己维护）。
 * 返回哪些值：
 *   - ESP_OK: 设置成功
 *   - ESP_ERR_INVALID_ARG: type 非法，或非 ALL 时 value 为空
 *   - ESP_ERR_INVALID_STATE: 服务未初始化
 */
esp_err_t music_service_set_filter(music_filter_type_t type, const char *value);

/**
 * @brief 读取当前筛选维度与分组值
 *
 * @details
 * 传入参数：
 *   - value_out: [out] 分组值输出缓冲，可为 NULL
 *   - value_len: [in] 输出缓冲字节数
 * 做哪些处理：加锁拷贝筛选维度与值（ALL 时值为空串）。
 * 返回哪些值：当前筛选维度
 */
music_filter_type_t music_service_get_filter(char *value_out, size_t value_len);

/**
 * @brief 取某一筛选维度下的去重分组数
 *
 * @details
 * 传入参数：
 *   - type: [in] 筛选维度（MUSIC_FILTER_ALL 返回 0）
 * 做哪些处理：返回扫描完成时构建的缓存分组数。非 ALL 维度互不影响。
 * 返回哪些值：分组数量
 */
uint16_t music_service_get_group_count(music_filter_type_t type);

/**
 * @brief 取一个分组名
 *
 * @details
 * 传入参数：
 *   - type: [in] 筛选维度
 *   - group_index: [in] 分组下标
 *   - out: [out] 输出缓冲
 *   - out_len: [in] 缓冲字节数
 * 做哪些处理：加锁拷贝分组名并保证 NUL 结尾。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: 参数无效
 *   - ESP_ERR_INVALID_STATE: 维度为 ALL 或服务未初始化
 *   - ESP_ERR_INVALID_SIZE: 下标超出分组数
 */
esp_err_t music_service_get_group_name(music_filter_type_t type, uint16_t group_index,
                                       char *out, size_t out_len);

/**
 * @brief 播放视图中的某一首
 *
 * @details
 * 传入参数：
 *   - view_index: [in] 当前筛选视图中的下标
 * 做哪些处理：校验下标与格式后把播放命令投递给播放任务。MP3 立即返回
 *            ESP_OK 并进入播放（打开文件/解码在任务里异步进行，失败会把
 *            状态置为 MUSIC_STATE_ERROR 并写入 error_msg）。M4A 不解码：
 *            返回 ESP_ERR_NOT_SUPPORTED，并在状态里写入
 *            `"AAC playback not supported"`。
 * 返回哪些值：
 *   - ESP_OK: 播放命令已接受
 *   - ESP_ERR_INVALID_ARG: 参数无效
 *   - ESP_ERR_INVALID_STATE: 服务不可用 / 视图为空
 *   - ESP_ERR_INVALID_SIZE: 下标超出当前视图
 *   - ESP_ERR_NOT_SUPPORTED: 该格式（M4A/AAC）暂不支持播放
 *   - 其它: 命令队列发送失败
 */
esp_err_t music_service_play(uint16_t view_index);

/**
 * @brief 暂停播放
 *
 * @details
 * 传入参数：无
 * 做哪些处理：状态为 PLAYING 时置 PAUSED；播放任务在当前帧写完后停止送数据，
 *            codec 保持打开（I2S 自动补零，不会出爆音）。
 * 返回哪些值：
 *   - ESP_OK: 已暂停（或本来就在暂停）
 *   - ESP_ERR_INVALID_STATE: 服务未初始化或当前没有在播放
 */
esp_err_t music_service_pause(void);

/**
 * @brief 从暂停处继续播放
 *
 * @details
 * 传入参数：无
 * 做哪些处理：状态为 PAUSED 时置 PLAYING，播放任务从缓冲区里的下一帧继续。
 * 返回哪些值：
 *   - ESP_OK: 已继续（或本来就在播放）
 *   - ESP_ERR_INVALID_STATE: 服务未初始化或当前没有暂停中的播放
 */
esp_err_t music_service_resume(void);

/**
 * @brief 下一首（按当前播放模式）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：顺序模式取下一首（末尾回到第一首）；随机模式随机取一首；
 *            单曲循环保持当前曲目。播放中/暂停中都会重新打开文件并继续播放。
 * 返回哪些值：
 *   - ESP_OK: 已切换
 *   - ESP_ERR_INVALID_STATE: 服务不可用或视图为空
 */
esp_err_t music_service_next(void);

/**
 * @brief 上一首（按当前播放模式）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：顺序模式取上一首（第一首回到最后一首）；随机模式随机取一首；
 *            单曲循环保持当前曲目。
 * 返回哪些值：同 music_service_next()
 */
esp_err_t music_service_prev(void);

/**
 * @brief 停止播放
 *
 * @details
 * 传入参数：无
 * 做哪些处理：状态置 STOPPED，并向播放任务投递停止命令；播放任务关闭文件与
 *            codec 后回到空闲。可以从任意任务调用。
 * 返回哪些值：
 *   - ESP_OK: 已请求停止
 *   - ESP_ERR_INVALID_STATE: 服务未初始化
 */
esp_err_t music_service_stop(void);

/**
 * @brief 设置播放模式
 *
 * @details
 * 传入参数：
 *   - mode: [in] 顺序 / 随机 / 单曲循环
 * 做哪些处理：加锁更新状态；立即影响下一次自然切歌与 next/prev。
 * 返回哪些值：
 *   - ESP_OK: 设置成功
 *   - ESP_ERR_INVALID_ARG: mode 非法
 *   - ESP_ERR_INVALID_STATE: 服务未初始化
 */
esp_err_t music_service_set_mode(music_play_mode_t mode);

/**
 * @brief 读取当前播放模式
 *
 * @details
 * 传入参数：无
 * 做哪些处理：加锁读取。
 * 返回哪些值：当前模式；服务未初始化时返回 MUSIC_MODE_SEQUENTIAL
 */
music_play_mode_t music_service_get_mode(void);

/**
 * @brief 设置音量
 *
 * @details
 * 传入参数：
 *   - volume: [in] 0-100，大于 100 按 100 处理
 * 做哪些处理：调用 `audio_hal_set_volume()` 立即下发给 codec，**不写 NVS**。
 *            持久化归控制中心的 ControlApp（键 `volume`）；本服务只负责发声。
 * 返回哪些值：
 *   - ESP_OK: 已生效
 *   - ESP_ERR_INVALID_STATE: 服务未初始化
 *   - 其它: 音频 HAL 下发出错时的底层错误码
 */
esp_err_t music_service_set_volume(uint8_t volume);

/**
 * @brief 读取当前音量
 *
 * @details
 * 传入参数：无
 * 做哪些处理：加锁读取。
 * 返回哪些值：音量 0-100；服务未初始化时返回 0
 */
uint8_t music_service_get_volume(void);

/**
 * @brief 读取播放状态快照
 *
 * @details
 * 传入参数：
 *   - out: [out] 状态快照（含当前曲目元数据）
 * 做哪些处理：加锁整块拷贝，耗时只取决于一次结构体复制，适合每帧调用。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: out 为空
 *   - ESP_ERR_INVALID_STATE: 服务未初始化
 */
esp_err_t music_service_get_status(music_status_t *out);

#ifdef __cplusplus
}
#endif

#endif // MUSIC_SERVICE_H
