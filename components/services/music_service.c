/**
 * @file music_service.c
 * @brief microSD 音乐库索引与 MP3 播放服务实现
 *
 * @details
 * 本文件包含两条 FreeRTOS 任务与三块共享数据：
 *
 *   扫描任务 ──写──► 曲目数组 / 视图下标 / 分组缓存 ◄──读── 任意任务（加锁）
 *   播放任务 ──写──► 播放状态（位置、错误）        ◄──读── 任意任务（加锁）
 *
 * 约束：
 *   - 互斥量只保护内存里的索引与状态，**绝不**在持锁期间做文件 I/O 或 I2S 写入；
 *   - 播放循环里不 malloc/free：读缓冲、PCM 缓冲、解码器都在初始化时分配；
 *   - M4A 只解析元数据。播放请求在 music_service_play() 里就被拒绝，播放任务
 *     即使意外拿到 M4A 也会显式报错，不会输出噪音。
 */

#include "services/MusicService.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "event_bus.h"
#include "hal_layer/audio_hal.h"
#include "hal_layer/storage_hal.h"
#include "minimp3_adapter.h"

static const char *TAG = "MUSIC_SVC";

/* ========================================================================= */
/*                              可调参数                                     */
/* ========================================================================= */

/* 扫描任务栈 16 KB：最多 8 层递归目录，每层都有 256 字节路径缓冲，再叠加
   FATFS/VFS 的调用栈与一条约 650 字节的曲目记录。 */
#define MUSIC_SCAN_TASK_STACK       (16 * 1024)
/* 播放任务栈需要 32 KB：minimp3 的 mp3dec_decode_frame() 在栈上放了一个
   mp3dec_scratch_t（实测 16256 字节），16 KB 栈会直接溢出。 */
#define MUSIC_PLAY_TASK_STACK       (32 * 1024)
#define MUSIC_SCAN_TASK_PRIO        3
#define MUSIC_PLAY_TASK_PRIO        5

/** 扫描时递归深度上限（根目录算第 0 层）。 */
#define MUSIC_SCAN_DEPTH_MAX        8
/** 元数据解析用的临时读缓冲（ID3 文本帧 / MP4 data box 都按这个上限截断）。 */
#define MUSIC_SCAN_IO_BYTES         4096
/** 播放读缓冲。必须显著大于单帧上限，否则跨缓冲边界的帧会被误判为垃圾。 */
#define MUSIC_READ_BUF_BYTES        (16 * 1024)
/** 声道混合后的单声道 PCM 缓冲：一帧最多 1152 个采样点。 */
#define MUSIC_MONO_SAMPLES          1152
/** 默认音量。 */
#define MUSIC_DEFAULT_VOLUME        70
/** 音频通路租约的持有者标识（与闹钟响铃共用 codec，见 audio_hal.h）。 */
#define MUSIC_AUDIO_OWNER           "music"
/** 随机播放的避免重复尝试次数。 */
#define MUSIC_SHUFFLE_RETRY         8

typedef enum {
    MUSIC_CMD_PLAY = 0,
    MUSIC_CMD_STOP,
} music_cmd_type_t;

typedef struct {
    uint8_t  type;   /**< music_cmd_type_t */
    uint16_t index;  /**< 目标视图下标（CMD_PLAY 使用） */
} music_cmd_t;

/* ========================================================================= */
/*                              内部状态                                     */
/* ========================================================================= */

static SemaphoreHandle_t s_mutex;
static QueueHandle_t     s_play_q;
static QueueHandle_t     s_scan_q;
static TaskHandle_t      s_scan_task_handle;
static TaskHandle_t      s_play_task_handle;
static bool              s_ready;

/* ---- 索引 ---- */
static music_track_t *s_tracks;      /**< PSRAM：MUSIC_MAX_TRACKS 条记录 */
static uint16_t      *s_view;        /**< PSRAM：当前筛选视图到曲目下标的映射 */
static char          *s_groups;      /**< PSRAM：3 × MUSIC_MAX_GROUPS × MUSIC_FIELD_MAX */
static uint8_t       *s_scan_io;     /**< PSRAM：元数据解析临时缓冲 */
static uint16_t       s_track_count;
static uint16_t       s_view_count;
static uint16_t       s_group_count[3];
static uint32_t       s_group_overflow_logged;
static uint32_t       s_index_overflow_logged;
static uint32_t       s_read_error_count;

static music_scan_state_t s_scan_state;
static char               s_scan_error[64];

static music_filter_type_t s_filter_type;
static char                s_filter_value[MUSIC_FIELD_MAX];

/* ---- 播放 ---- */
static minimp3_adapter_t *s_decoder;
static uint8_t           *s_read_buf;
static int16_t           *s_pcm_stereo;
static int16_t           *s_pcm_mono;
static music_status_t     s_status;
static uint8_t            s_volume;
static uint32_t           s_rng;

/** 事件发送者标识（MusicService） */
#define MUSIC_SENDER_ID 0x0007u

/**
 * @brief 更新播放状态并通知电源服务
 *
 * @details
 * 传入参数：
 *   - state: [in] 新播放状态
 * 做哪些处理：状态真正变化时写入 s_status 并发布 EVENT_POWER_HOLD：
 *            正在播放会阻止深睡（深睡会直接停掉音频），其它状态释放。
 * 返回哪些值：无
 */
static void set_playback_state(music_playback_state_t state) {
    if (s_status.state == state) {
        return;
    }
    s_status.state = state;

    power_hold_event_t payload;
    payload.source = (uint8_t)POWER_HOLD_MUSIC;
    payload.hold   = (state == MUSIC_STATE_PLAYING);
    esp_err_t err = event_bus_publish(EVENT_POWER_HOLD, MUSIC_SENDER_ID,
                                      &payload, sizeof(payload));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "发布深睡暂缓事件失败: %s", esp_err_to_name(err));
    }
}
/**
 * 闹钟触发的"立即停止播放"请求。
 *
 * @details 事件回调可能运行在 TimerService 的任务上，因此回调只做两件事：
 *          置这个标志、往播放队列投递一条 STOP 命令。真正的状态修改、文件
 *          关闭与音频租约归还都在播放任务里完成。标志在每次 play_stream()
 *          开始时清除，避免把"上一次空闲时收到的请求"误用到下一次播放。
 */
static volatile bool      s_alarm_stop_requested;

/* ========================================================================= */
/*                              小工具                                       */
/* ========================================================================= */

static void lock_state(void)
{
    if (s_mutex != NULL) {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
    }
}

static void unlock_state(void)
{
    if (s_mutex != NULL) {
        xSemaphoreGive(s_mutex);
    }
}

/**
 * @brief EVENT_TIMER_ALARM_FIRED 的回调：让音乐给闹钟让出音频通路
 *
 * @details
 * 传入参数：
 *   - event_msg: [in] 事件消息（只关心闹钟触发）
 *   - user_ctx: [in] 未使用
 * 做哪些处理：**不在回调里直接停任务或操作 codec**——回调运行在 TimerService
 *            的任务上。这里只置一个停止标志，并往播放队列投递一条 STOP 命令；
 *            播放任务会在下一帧检查它，退出播放循环并归还音频租约。
 *            闹钟关闭后音乐不会自动恢复。
 * 返回哪些值：无
 */
static void on_timer_alarm_fired(const event_message_t *event_msg, void *user_ctx)
{
    (void)user_ctx;
    if (event_msg == NULL || event_msg->event_id != EVENT_TIMER_ALARM_FIRED) {
        return;
    }

    s_alarm_stop_requested = true;
    if (s_play_q != NULL) {
        music_cmd_t cmd = {
            .type = MUSIC_CMD_STOP,
            .index = 0,
        };
        (void)xQueueSend(s_play_q, &cmd, 0);
    }
}

/**
 * @brief 把字符串拷贝到定长缓冲并保证 NUL 结尾
 *
 * @details
 * 传入参数：
 *   - dst: [out] 目标缓冲
 *   - cap: [in] 目标缓冲字节数
 *   - src: [in] 源字符串，可为 NULL
 * 做哪些处理：超出容量时截断；不使用 strncpy，避免 GCC 的截断告警。
 * 返回哪些值：无
 */
static void copy_text(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    if (src == NULL) {
        src = "";
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void trim_text(char *s)
{
    if (s == NULL) {
        return;
    }
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t') {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, len - start + 1);
    }
}

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint64_t be64(const uint8_t *p)
{
    return ((uint64_t)be32(p) << 32) | (uint64_t)be32(p + 4);
}

/** ID3v2 的同步安全整数（每字节只用 7 bit）。 */
static uint32_t syncsafe32(const uint8_t *p)
{
    return ((uint32_t)(p[0] & 0x7F) << 21) |
           ((uint32_t)(p[1] & 0x7F) << 14) |
           ((uint32_t)(p[2] & 0x7F) << 7) |
           (uint32_t)(p[3] & 0x7F);
}

static uint32_t next_random(void)
{
    s_rng = s_rng * 1664525u + 1013904223u;
    return s_rng;
}

static bool has_ext_ci(const char *name, const char *ext)
{
    size_t nl = strlen(name);
    size_t el = strlen(ext);
    if (nl < el) {
        return false;
    }
    return strcasecmp(name + nl - el, ext) == 0;
}

/**
 * @brief 把任意编码的元数据文本净化成可打印 ASCII
 *
 * @details
 * 传入参数：
 *   - src: [in] 原始字节
 *   - len: [in] 字节数
 *   - encoding: [in] ID3 文本编码：0=ISO-8859-1，1=UTF-16 带 BOM，
 *               2=UTF-16BE，3=UTF-8；MP4 文本固定按 UTF-8 传 3
 *   - out: [out] 输出缓冲
 *   - out_cap: [in] 输出缓冲字节数
 * 做哪些处理：只保留 0x20-0x7E 的 ASCII。界面没有 CJK 字形，中文等字符
 *            直接丢弃；若结果为空，调用方会退化成文件名或 Unknown。
 * 返回哪些值：无
 */
static void sanitize_text(const uint8_t *src, size_t len, int encoding,
                          char *out, size_t out_cap)
{
    if (out == NULL || out_cap == 0) {
        return;
    }
    size_t o = 0;

    if (src == NULL) {
        out[0] = '\0';
        return;
    }

    if (encoding == 0 || encoding == 3) {
        for (size_t i = 0; i < len; i++) {
            uint8_t c = src[i];
            if (c == '\0') {
                break;
            }
            /* UTF-8 的多字节序列全部跳过；ASCII 直接保留。
               ISO-8859-1 的 0x80 以上同样不属于可显示字形，一并丢弃。 */
            if (c >= 0x20 && c < 0x7F && o + 1 < out_cap) {
                out[o++] = (char)c;
            }
        }
    } else {
        bool big_endian = (encoding == 2);
        size_t i = 0;
        if (encoding == 1 && len >= 2) {
            if (src[0] == 0xFF && src[1] == 0xFE) {
                big_endian = false;
                i = 2;
            } else if (src[0] == 0xFE && src[1] == 0xFF) {
                big_endian = true;
                i = 2;
            }
        }
        for (; i + 1 < len; i += 2) {
            uint16_t u = big_endian
                             ? (uint16_t)(((uint16_t)src[i] << 8) | src[i + 1])
                             : (uint16_t)(((uint16_t)src[i + 1] << 8) | src[i]);
            if (u == 0) {
                break;
            }
            if (u >= 0x20 && u < 0x7F && o + 1 < out_cap) {
                out[o++] = (char)u;
            }
        }
    }

    out[o] = '\0';
    trim_text(out);
}

/**
 * @brief 用文件名（去掉扩展名）作为标题兜底
 */
static void title_from_filename(const char *name, char *out, size_t out_cap)
{
    char stem[MUSIC_PATH_MAX];
    copy_text(stem, sizeof(stem), name);
    char *dot = strrchr(stem, '.');
    if (dot != NULL && dot != stem) {
        *dot = '\0';
    }

    char sanitized[MUSIC_FIELD_MAX];
    sanitize_text((const uint8_t *)stem, strlen(stem), 3,
                  sanitized, sizeof(sanitized));
    copy_text(out, out_cap, sanitized[0] != '\0' ? sanitized : "Unknown");
}

/* ========================================================================= */
/*                          MP3 元数据解析                                   */
/* ========================================================================= */

/** ID3v1 风格流派表（0-79，够覆盖绝大多数文件）。 */
static const char *const s_genres[] = {
    "Blues", "Classic Rock", "Country", "Dance", "Disco", "Funk", "Grunge",
    "Hip-Hop", "Jazz", "Metal", "New Age", "Oldies", "Other", "Pop", "R&B",
    "Rap", "Reggae", "Rock", "Techno", "Industrial", "Alternative", "Ska",
    "Death Metal", "Pranks", "Techno-Industrial", "Folk", "Ambient",
    "Trip-Hop", "Vocal", "Jazz+Funk", "Fusion", "Trance", "Classical",
    "Instrumental", "Acid", "House", "Game", "Sound Clip", "Gospel", "Noise",
    "Alternative Rock", "Bass", "Soul", "Punk", "Space", "Meditative",
    "Instrumental Pop", "Instrumental Rock", "Ethnic", "Gothic", "Darkwave",
    "Techno-Industrial", "Electronic", "Pop-Folk", "Eurodance", "Dream",
    "Southern Rock", "Comedy", "Cult", "Gangsta", "Top 40", "Christian Rap",
    "Pop/Funk", "Jungle", "Native American", "Cabaret", "New Wave",
    "Psychedelic", "Rave", "Showtunes", "Trailer", "Lo-Fi", "Tribal",
    "Acid Punk", "Acid Jazz", "Polka", "Retro", "Musical", "Rock & Roll",
    "Hard Rock",
};

static const char *genre_name(uint16_t index)
{
    if (index >= (uint16_t)(sizeof(s_genres) / sizeof(s_genres[0]))) {
        return NULL;
    }
    return s_genres[index];
}

static bool frame_id_is(const char *id, const char *long_id, const char *short_id)
{
    if (strcmp(id, long_id) == 0) {
        return true;
    }
    return (short_id != NULL) && (strcmp(id, short_id) == 0);
}

/**
 * @brief 处理一个 ID3v2 文本帧
 *
 * @details
 * 传入参数：
 *   - id: [in] 帧 ID（v2.2 三字符，v2.3/2.4 四字符）
 *   - payload: [in] 帧数据（首字节为文本编码）
 *   - len: [in] 帧数据长度
 *   - track: [in,out] 结果记录
 *   - has_tlen: [out] 是否读到了合法的 TLEN
 * 做哪些处理：TIT2/TPE1/TALB 净化后写入；TLEN 解析成毫秒时长。
 * 返回哪些值：无
 */
static void handle_id3_frame(const char *id, const uint8_t *payload, size_t len,
                             music_track_t *track, bool *has_tlen)
{
    if (payload == NULL || len == 0) {
        return;
    }
    int encoding = payload[0];
    if (encoding < 0 || encoding > 3) {
        encoding = 0;
    }

    if (frame_id_is(id, "TIT2", "TT2") ||
        frame_id_is(id, "TPE1", "TP1") ||
        frame_id_is(id, "TALB", "TAL")) {
        char tmp[MUSIC_FIELD_MAX];
        sanitize_text(payload + 1, len - 1, encoding, tmp, sizeof(tmp));
        if (tmp[0] == '\0') {
            return;
        }
        if (frame_id_is(id, "TIT2", "TT2")) {
            copy_text(track->title, sizeof(track->title), tmp);
        } else if (frame_id_is(id, "TPE1", "TP1")) {
            copy_text(track->artist, sizeof(track->artist), tmp);
        } else {
            copy_text(track->album, sizeof(track->album), tmp);
        }
    } else if (frame_id_is(id, "TLEN", "TLE")) {
        char tmp[MUSIC_FIELD_MAX];
        sanitize_text(payload + 1, len - 1, encoding, tmp, sizeof(tmp));
        if (tmp[0] == '\0') {
            return;
        }
        unsigned long ms = strtoul(tmp, NULL, 10);
        if (ms > 0 && ms <= 24ul * 60ul * 60ul * 1000ul) {
            track->duration_ms = (uint32_t)ms;
            *has_tlen = true;
        }
    }
}

/**
 * @brief 解析 ID3v2 标签（TIT2/TPE1/TALB/TLEN）
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 *   - track: [in,out] 结果记录
 *   - has_tlen: [out] 是否读到 TLEN
 * 做哪些处理：
 *   1. 读 10 字节头，非 ID3 则回到文件开头；
 *   2. 支持 v2.2（6 字节帧头、3 字节长度）与 v2.3/v2.4（10 字节帧头，
 *      v2.3 长度大端、v2.4 同步安全整数）；
 *   3. 跳过扩展头；最后把文件指针移到音频数据起点。
 * 返回哪些值：ID3v2 标签的总字节数（没有标签时为 0）
 */
static long parse_id3v2(FILE *f, music_track_t *track, bool *has_tlen)
{
    uint8_t hdr[10];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        rewind(f);
        return 0;
    }
    if (memcmp(hdr, "ID3", 3) != 0) {
        rewind(f);
        return 0;
    }

    uint8_t major = hdr[3];
    uint8_t flags = hdr[5];
    uint32_t tag_size = syncsafe32(hdr + 6);
    long tag_end = 10L + (long)tag_size;
    long audio_start = tag_end;
    if (major == 4 && (flags & 0x10) != 0) {
        audio_start += 10;  /* v2.4 footer */
    }

    long pos = 10;
    if (major == 3 && (flags & 0x40) != 0) {
        uint8_t ext[4];
        if (fseek(f, 10, SEEK_SET) == 0 && fread(ext, 1, 4, f) == 4) {
            pos += 4 + (long)be32(ext);
        }
    } else if (major == 4 && (flags & 0x40) != 0) {
        uint8_t ext[4];
        if (fseek(f, 10, SEEK_SET) == 0 && fread(ext, 1, 4, f) == 4) {
            pos += (long)syncsafe32(ext);
        }
    }

    size_t header_len = (major == 2) ? 6 : 10;
    while (pos + (long)header_len <= tag_end) {
        uint8_t fh[10];
        if (fseek(f, pos, SEEK_SET) != 0) {
            break;
        }
        if (fread(fh, 1, header_len, f) != header_len) {
            break;
        }

        char id[5] = {0};
        uint32_t frame_size = 0;
        if (major == 2) {
            memcpy(id, fh, 3);
            frame_size = ((uint32_t)fh[3] << 16) | ((uint32_t)fh[4] << 8) | fh[5];
        } else {
            memcpy(id, fh, 4);
            frame_size = (major == 4) ? syncsafe32(fh + 4) : be32(fh + 4);
        }

        if (id[0] == '\0' || frame_size == 0) {
            break;
        }
        pos += (long)header_len;
        if (pos + (long)frame_size > tag_end) {
            break;  /* 帧长度越界：标签损坏，停止解析 */
        }

        size_t to_read = frame_size;
        if (to_read > MUSIC_SCAN_IO_BYTES) {
            to_read = MUSIC_SCAN_IO_BYTES;
        }
        if (to_read > 0 && fread(s_scan_io, 1, to_read, f) == to_read) {
            handle_id3_frame(id, s_scan_io, to_read, track, has_tlen);
        }
        pos += (long)frame_size;
    }

    if (fseek(f, audio_start, SEEK_SET) != 0) {
        rewind(f);
        return 0;
    }
    return audio_start;
}

/**
 * @brief 解析文件末尾的 ID3v1 标签
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 *   - file_size: [in] 文件字节数
 *   - track: [in,out] 结果记录；只在字段为空时填入
 * 做哪些处理：检查最后 128 字节是否以 "TAG" 开头，按固定偏移取
 *            标题(30)/艺术家(30)/专辑(30)。文本按 ISO-8859-1 净化。
 * 返回哪些值：
 *   - true: 存在 ID3v1 标签
 *   - false: 不存在或读取失败
 */
static bool parse_id3v1(FILE *f, long file_size, music_track_t *track)
{
    if (file_size < 128) {
        return false;
    }
    uint8_t buf[128];
    if (fseek(f, file_size - 128, SEEK_SET) != 0) {
        return false;
    }
    if (fread(buf, 1, sizeof(buf), f) != sizeof(buf)) {
        return false;
    }
    if (memcmp(buf, "TAG", 3) != 0) {
        return false;
    }

    char tmp[MUSIC_FIELD_MAX];
    if (track->title[0] == '\0') {
        sanitize_text(buf + 3, 30, 0, tmp, sizeof(tmp));
        if (tmp[0] != '\0') {
            copy_text(track->title, sizeof(track->title), tmp);
        }
    }
    if (track->artist[0] == '\0') {
        sanitize_text(buf + 33, 30, 0, tmp, sizeof(tmp));
        if (tmp[0] != '\0') {
            copy_text(track->artist, sizeof(track->artist), tmp);
        }
    }
    if (track->album[0] == '\0') {
        sanitize_text(buf + 63, 30, 0, tmp, sizeof(tmp));
        if (tmp[0] != '\0') {
            copy_text(track->album, sizeof(track->album), tmp);
        }
    }
    if (track->genre[0] == '\0') {
        const char *genre = genre_name(buf[127]);
        if (genre != NULL) {
            copy_text(track->genre, sizeof(track->genre), genre);
        }
    }
    return true;
}

/**
 * @brief 从 MP3 帧头取码率与采样率
 *
 * @details
 * 传入参数：
 *   - p: [in] 至少 4 字节的候选帧头
 *   - bitrate_kbps: [out] 码率（kbps）
 *   - sample_rate: [out] 采样率（Hz）
 * 做哪些处理：只识别 Layer III；校验同步字、版本、码率与采样率索引。
 * 返回哪些值：
 *   - true: 合法帧头
 *   - false: 不是
 */
static bool parse_mp3_frame_header(const uint8_t *p, uint32_t *bitrate_kbps,
                                   uint32_t *sample_rate)
{
    static const uint16_t bitrate_mpeg1[16] = {
        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0,
    };
    static const uint16_t bitrate_mpeg2[16] = {
        0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0,
    };
    static const uint32_t rates[3][3] = {
        {44100, 48000, 32000},  /* MPEG1 */
        {22050, 24000, 16000},  /* MPEG2 */
        {11025, 12000, 8000},   /* MPEG2.5 */
    };

    if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0) {
        return false;
    }
    int version = (p[1] >> 3) & 0x03;   /* 0=2.5, 1=保留, 2=2, 3=1 */
    int layer = (p[1] >> 1) & 0x03;     /* 1=Layer III */
    if (version == 1 || layer != 1) {
        return false;
    }
    int br_index = (p[2] >> 4) & 0x0F;
    int sr_index = (p[2] >> 2) & 0x03;
    if (br_index == 0 || br_index == 15 || sr_index == 3) {
        return false;
    }

    int vi = (version == 3) ? 0 : ((version == 2) ? 1 : 2);
    *bitrate_kbps = (vi == 0) ? bitrate_mpeg1[br_index] : bitrate_mpeg2[br_index];
    *sample_rate = rates[vi][sr_index];
    return (*bitrate_kbps > 0 && *sample_rate > 0);
}

/**
 * @brief 在音频数据起点附近找第一个合法 MP3 帧头
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 *   - start: [in] 音频数据起点
 *   - file_size: [in] 文件字节数
 *   - bitrate_kbps: [out] 首个帧的码率
 *   - sample_rate: [out] 首个帧的采样率（Hz）
 *   - frame_off: [out] 首个帧的文件偏移（用于读 Xing/VBRI 头）
 * 做哪些处理：最多扫描 4 KB，跳过标签之间的填充字节。
 * 返回哪些值：
 *   - true: 找到
 *   - false: 没找到
 */
static bool find_first_mp3_frame(FILE *f, long start, long file_size,
                                 uint32_t *bitrate_kbps, uint32_t *sample_rate,
                                 long *frame_off)
{
    if (start < 0 || start >= file_size) {
        return false;
    }
    if (fseek(f, start, SEEK_SET) != 0) {
        return false;
    }
    size_t want = (size_t)(file_size - start);
    if (want > MUSIC_SCAN_IO_BYTES) {
        want = MUSIC_SCAN_IO_BYTES;
    }
    if (want < 4) {
        return false;
    }
    size_t got = fread(s_scan_io, 1, want, f);
    if (got < 4) {
        return false;
    }
    for (size_t i = 0; i + 4 <= got; i++) {
        uint32_t srate = 0;
        if (parse_mp3_frame_header(s_scan_io + i, bitrate_kbps, &srate)) {
            if (sample_rate != NULL) {
                *sample_rate = srate;
            }
            if (frame_off != NULL) {
                *frame_off = start + (long)i;
            }
            return true;
        }
    }
    return false;
}

/**
 * @brief 从 Xing/Info/VBRI 头取精确时长
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 *   - frame_off: [in] 第一个 MP3 帧（通常就是 Xing/Info 帧）的文件偏移
 *   - sample_rate: [in] 该帧的采样率（Hz）
 *   - duration_ms: [out] 解析出的时长（毫秒）
 * 做哪些处理：
 *   1. 按 MPEG 版本与声道模式跳过帧头后的边信息，定位 Xing/Info 标签；
 *   2. flags 含 FRAMES 位时读帧数，按每帧采样数换算成毫秒；
 *   3. 没有 Xing 时按固定偏移 36 上的 VBRI 头取帧数。
 * 返回哪些值：
 *   - true: 拿到帧数并算出时长
 *   - false: 没有 VBR 头，或帧数字段不可用（调用方退回码率估算）
 */
static bool mp3_duration_from_vbr_header(FILE *f, long frame_off,
                                         uint32_t sample_rate,
                                         uint32_t *duration_ms)
{
    uint8_t h[64];
    if (fseek(f, frame_off, SEEK_SET) != 0 ||
        fread(h, 1, sizeof(h), f) != sizeof(h)) {
        return false;
    }

    /* 帧头之后是边信息，长度由版本和声道模式决定：MPEG1 单声道 17 字节、
     * 立体声 32 字节；MPEG2/2.5 分别是 9 与 17 字节。Xing/Info 紧随其后。 */
    int version = (h[1] >> 3) & 0x03;   /* 3=MPEG1, 2=MPEG2, 0=MPEG2.5 */
    bool mono = ((h[3] >> 6) & 0x03) == 3;
    size_t side_info = (version == 3) ? (mono ? 17u : 32u) : (mono ? 9u : 17u);
    size_t tag_off = 4 + side_info;
    if (tag_off + 12 > sizeof(h)) {
        return false;
    }

    uint32_t frames = 0;
    if (memcmp(h + tag_off, "Xing", 4) == 0 || memcmp(h + tag_off, "Info", 4) == 0) {
        uint32_t flags = be32(h + tag_off + 4);
        if ((flags & 0x00000001u) == 0) {
            return false;
        }
        frames = be32(h + tag_off + 8);
    } else if (memcmp(h + 36, "VBRI", 4) == 0) {
        frames = be32(h + 36 + 14);
    } else {
        return false;
    }

    if (frames == 0 || sample_rate == 0) {
        return false;
    }
    uint32_t samples_per_frame = (version == 3) ? 1152u : 576u;
    uint64_t ms = (uint64_t)frames * samples_per_frame * 1000u / sample_rate;
    if (ms == 0 || ms > 0xFFFFFFFFull) {
        return false;
    }
    *duration_ms = (uint32_t)ms;
    return true;
}

/**
 * @brief 解析 MP3 文件的元数据与时长
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 *   - file_size: [in] 文件字节数
 *   - track: [in,out] 记录（path/folder/format 已填好）
 *   - name: [in] 文件名，用于标题兜底
 * 做哪些处理：ID3v2 → ID3v1 → 文件名；时长优先用 Xing/Info/VBRI 头里的
 *            帧数，其次 ID3 的 TLEN，否则按首个帧的码率与音频数据字节数估算。
 *            缺字段的艺术家/专辑填 Unknown。
 * 返回哪些值：无
 */
static void scan_mp3_file(FILE *f, long file_size, music_track_t *track,
                          const char *name)
{
    bool has_tlen = false;
    long audio_start = parse_id3v2(f, track, &has_tlen);
    bool has_v1 = parse_id3v1(f, file_size, track);

    if (track->title[0] == '\0') {
        title_from_filename(name, track->title, sizeof(track->title));
    }
    if (track->artist[0] == '\0') {
        copy_text(track->artist, sizeof(track->artist), "Unknown Artist");
    }
    if (track->album[0] == '\0') {
        copy_text(track->album, sizeof(track->album), "Unknown Album");
    }

    uint32_t bitrate = 0;
    uint32_t sample_rate = 0;
    long frame_off = -1;
    bool has_frame = find_first_mp3_frame(f, audio_start, file_size, &bitrate,
                                          &sample_rate, &frame_off);
    uint32_t vbr_ms = 0;
    if (has_frame &&
        mp3_duration_from_vbr_header(f, frame_off, sample_rate, &vbr_ms)) {
        /* Xing/Info/VBRI 头里的帧数是精确值，优先于 ID3 的 TLEN：TLEN 常缺失，
         * 而且 VBR 文件的第一个帧就是 Xing 头帧，它声明的码率往往是最低档
         * （如 32 kbps），拿它当整首的平均码率会把时长放大好几倍。 */
        track->duration_ms = vbr_ms;
    } else if (track->duration_ms == 0) {
        long audio_bytes = file_size - audio_start;
        if (has_v1) {
            audio_bytes -= 128;
        }
        if (has_frame && audio_bytes > 0 && bitrate > 0) {
            /* 码率单位是 kbps：字节数 × 8 / kbps 正好得到毫秒。 */
            uint64_t ms = (uint64_t)audio_bytes * 8u / (uint64_t)bitrate;
            if (ms > 0 && ms <= 0xFFFFFFFFull) {
                track->duration_ms = (uint32_t)ms;
            }
        }
    }
}

/* ========================================================================= */
/*                          M4A 元数据解析                                   */
/* ========================================================================= */

typedef struct {
    char     type[5];   /**< box 类型，可能含 0xA9（©） */
    uint64_t payload;   /**< box 负载起点 */
    uint64_t end;       /**< box 结束位置（不含） */
} mp4_box_t;

/**
 * @brief 读取一个 MP4 box 头
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 *   - off: [in] 当前偏移
 *   - limit: [in] 父 box 结束位置
 *   - box: [out] box 描述
 * 做哪些处理：支持 32 位 size、size==1 时的 64 位 largesize、size==0 表示
 *            延伸到父 box 末尾。只读 8/16 字节头，随后调用方按 size 跳转，
 *            **绝不会把 mdat 的大块数据读进内存**。
 * 返回哪些值：
 *   - true: 读到合法 box
 *   - false: 到达末尾或 box 头损坏
 */
static bool read_mp4_box(FILE *f, uint64_t off, uint64_t limit, mp4_box_t *box)
{
    if (box == NULL || off + 8 > limit) {
        return false;
    }
    uint8_t hdr[16];
    if (fseek(f, (long)off, SEEK_SET) != 0) {
        return false;
    }
    if (fread(hdr, 1, 8, f) != 8) {
        return false;
    }

    uint64_t size = be32(hdr);
    memcpy(box->type, hdr + 4, 4);
    box->type[4] = '\0';
    uint64_t header_len = 8;

    if (size == 1) {
        if (off + 16 > limit || fread(hdr, 1, 8, f) != 8) {
            return false;
        }
        size = be64(hdr);
        header_len = 16;
    } else if (size == 0) {
        size = limit - off;
    }

    if (size < header_len || off + size > limit) {
        return false;
    }
    box->payload = off + header_len;
    box->end = off + size;
    return true;
}

/**
 * @brief 从一个 box 的负载区里找 `data` 子 box 并解析
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 *   - item_type: [in] ilst 条目类型（©nam/©ART/©alb/gnre/trkn）
 *   - payload: [in] 条目负载起点
 *   - end: [in] 条目结束位置
 *   - track: [in,out] 结果记录
 * 做哪些处理：读取最多 MUSIC_SCAN_IO_BYTES 字节；文本按 UTF-8 净化，
 *            gnre 查 ID3v1 流派表，trkn 取第 3-4 字节作为音轨号。
 * 返回哪些值：无
 */
static void parse_ilst_item(FILE *f, const char *item_type, uint64_t payload,
                            uint64_t end, music_track_t *track)
{
    uint64_t off = payload;
    while (off + 8 <= end) {
        mp4_box_t child;
        if (!read_mp4_box(f, off, end, &child)) {
            return;
        }
        if (memcmp(child.type, "data", 4) != 0) {
            off = child.end;
            continue;
        }

        uint64_t avail = child.end - child.payload;
        size_t want = (avail > MUSIC_SCAN_IO_BYTES) ? MUSIC_SCAN_IO_BYTES
                                                   : (size_t)avail;
        if (want < 8) {
            return;
        }
        if (fseek(f, (long)child.payload, SEEK_SET) != 0) {
            return;
        }
        if (fread(s_scan_io, 1, want, f) != want) {
            return;
        }

        /* 前 4 字节是 version+flags（低 24 位为数据类型），接着 4 字节 locale。 */
        const uint8_t *data = s_scan_io + 8;
        size_t data_len = want - 8;

        if (memcmp(item_type, "\xA9" "nam", 4) == 0 ||
            memcmp(item_type, "\xA9" "ART", 4) == 0 ||
            memcmp(item_type, "\xA9" "alb", 4) == 0) {
            char tmp[MUSIC_FIELD_MAX];
            sanitize_text(data, data_len, 3, tmp, sizeof(tmp));
            if (tmp[0] != '\0') {
                if (memcmp(item_type, "\xA9" "nam", 4) == 0) {
                    copy_text(track->title, sizeof(track->title), tmp);
                } else if (memcmp(item_type, "\xA9" "ART", 4) == 0) {
                    copy_text(track->artist, sizeof(track->artist), tmp);
                } else {
                    copy_text(track->album, sizeof(track->album), tmp);
                }
            }
        } else if (memcmp(item_type, "gnre", 4) == 0) {
            if (data_len >= 2) {
                uint16_t idx = be16(data);
                /* gnre 存的是 ID3v1 流派号 + 1 */
                const char *genre = (idx > 0) ? genre_name((uint16_t)(idx - 1)) : NULL;
                if (genre != NULL && track->genre[0] == '\0') {
                    copy_text(track->genre, sizeof(track->genre), genre);
                }
            }
        } else if (memcmp(item_type, "trkn", 4) == 0) {
            if (data_len >= 4) {
                track->track_no = be16(data + 2);
            }
        }
        return;
    }
}

/**
 * @brief 解析 ilst 列表
 */
static void parse_ilst(FILE *f, uint64_t payload, uint64_t end,
                       music_track_t *track)
{
    uint64_t off = payload;
    while (off + 8 <= end) {
        mp4_box_t item;
        if (!read_mp4_box(f, off, end, &item)) {
            return;
        }
        if (memcmp(item.type, "\xA9" "nam", 4) == 0 ||
            memcmp(item.type, "\xA9" "ART", 4) == 0 ||
            memcmp(item.type, "\xA9" "alb", 4) == 0 ||
            memcmp(item.type, "gnre", 4) == 0 ||
            memcmp(item.type, "trkn", 4) == 0) {
            parse_ilst_item(f, item.type, item.payload, item.end, track);
        }
        off = item.end;
    }
}

/**
 * @brief 解析 meta box（FullBox：先跳过 4 字节 version/flags）
 */
static void parse_meta(FILE *f, uint64_t payload, uint64_t end,
                       music_track_t *track)
{
    uint64_t off = payload + 4;
    while (off + 8 <= end) {
        mp4_box_t child;
        if (!read_mp4_box(f, off, end, &child)) {
            return;
        }
        if (memcmp(child.type, "ilst", 4) == 0) {
            parse_ilst(f, child.payload, child.end, track);
        }
        off = child.end;
    }
}

/**
 * @brief 解析 udta box
 */
static void parse_udta(FILE *f, uint64_t payload, uint64_t end,
                       music_track_t *track)
{
    uint64_t off = payload;
    while (off + 8 <= end) {
        mp4_box_t child;
        if (!read_mp4_box(f, off, end, &child)) {
            return;
        }
        if (memcmp(child.type, "meta", 4) == 0) {
            parse_meta(f, child.payload, child.end, track);
        }
        off = child.end;
    }
}

/**
 * @brief 解析 moov box：mvhd 取时长，udta/meta/ilst 取元数据
 */
static void parse_moov(FILE *f, uint64_t payload, uint64_t end,
                       music_track_t *track)
{
    uint64_t off = payload;
    while (off + 8 <= end) {
        mp4_box_t child;
        if (!read_mp4_box(f, off, end, &child)) {
            return;
        }
        if (memcmp(child.type, "mvhd", 4) == 0) {
            uint8_t buf[32];
            uint64_t avail = child.end - child.payload;
            size_t want = (avail > sizeof(buf)) ? sizeof(buf) : (size_t)avail;
            if (want >= 20 && fseek(f, (long)child.payload, SEEK_SET) == 0 &&
                fread(buf, 1, want, f) == want) {
                uint32_t timescale = 0;
                uint64_t duration = 0;
                if (buf[0] == 1 && want >= 32) {
                    timescale = be32(buf + 20);
                    duration = be64(buf + 24);
                } else if (want >= 20) {
                    timescale = be32(buf + 12);
                    duration = be32(buf + 16);
                }
                if (timescale > 0 && duration > 0) {
                    uint64_t ms = duration * 1000u / timescale;
                    if (ms > 0 && ms <= 0xFFFFFFFFull) {
                        track->duration_ms = (uint32_t)ms;
                    }
                }
            }
        } else if (memcmp(child.type, "udta", 4) == 0) {
            parse_udta(f, child.payload, child.end, track);
        }
        off = child.end;
    }
}

/**
 * @brief 解析 M4A 文件的元数据（不碰 mdat，不解码 AAC）
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 *   - file_size: [in] 文件字节数
 *   - track: [in,out] 记录
 *   - name: [in] 文件名，用于标题兜底
 * 做哪些处理：遍历顶层 box，遇到 moov 才递归；其余（尤其 mdat）只按 size 跳过。
 * 返回哪些值：无
 */
static void scan_m4a_file(FILE *f, long file_size, music_track_t *track,
                          const char *name)
{
    uint64_t limit = (uint64_t)file_size;
    uint64_t off = 0;

    while (off + 8 <= limit) {
        mp4_box_t box;
        if (!read_mp4_box(f, off, limit, &box)) {
            break;
        }
        if (memcmp(box.type, "moov", 4) == 0) {
            parse_moov(f, box.payload, box.end, track);
        }
        off = box.end;
    }

    if (track->title[0] == '\0') {
        title_from_filename(name, track->title, sizeof(track->title));
    }
    if (track->artist[0] == '\0') {
        copy_text(track->artist, sizeof(track->artist), "Unknown Artist");
    }
    if (track->album[0] == '\0') {
        copy_text(track->album, sizeof(track->album), "Unknown Album");
    }
}

/* ========================================================================= */
/*                              索引与筛选                                   */
/* ========================================================================= */

static int group_slot(music_filter_type_t type)
{
    switch (type) {
        case MUSIC_FILTER_ARTIST: return 0;
        case MUSIC_FILTER_ALBUM:  return 1;
        case MUSIC_FILTER_FOLDER: return 2;
        default:                  return -1;
    }
}

static char *group_at(int slot, uint16_t index)
{
    return s_groups + ((size_t)slot * MUSIC_MAX_GROUPS + index) * MUSIC_FIELD_MAX;
}

/** 调用方必须持锁。 */
static void add_group_locked(int slot, const char *value)
{
    if (slot < 0 || value == NULL || value[0] == '\0') {
        return;
    }
    for (uint16_t i = 0; i < s_group_count[slot]; i++) {
        if (strcmp(group_at(slot, i), value) == 0) {
            return;
        }
    }
    if (s_group_count[slot] >= MUSIC_MAX_GROUPS) {
        if (s_group_overflow_logged < 3) {
            s_group_overflow_logged++;
            ESP_LOGW(TAG, "分组数超过上限 %d，后续分组不会出现在筛选列表",
                     MUSIC_MAX_GROUPS);
        }
        return;
    }
    copy_text(group_at(slot, s_group_count[slot]), MUSIC_FIELD_MAX, value);
    s_group_count[slot]++;
}

/** 调用方必须持锁。 */
static bool track_matches_filter_locked(const music_track_t *track)
{
    switch (s_filter_type) {
        case MUSIC_FILTER_ARTIST:
            return strcmp(track->artist, s_filter_value) == 0;
        case MUSIC_FILTER_ALBUM:
            return strcmp(track->album, s_filter_value) == 0;
        case MUSIC_FILTER_FOLDER:
            return strcmp(track->folder, s_filter_value) == 0;
        case MUSIC_FILTER_ALL:
        default:
            return true;
    }
}

/** 调用方必须持锁。 */
static void rebuild_view_locked(void)
{
    uint16_t count = 0;
    for (uint16_t i = 0; i < s_track_count && count < MUSIC_MAX_TRACKS; i++) {
        if (track_matches_filter_locked(&s_tracks[i])) {
            s_view[count++] = i;
        }
    }
    s_view_count = count;
}

/** 调用方必须持锁。 */
static void build_groups_locked(void)
{
    s_group_count[0] = 0;
    s_group_count[1] = 0;
    s_group_count[2] = 0;
    s_group_overflow_logged = 0;

    for (uint16_t i = 0; i < s_track_count; i++) {
        add_group_locked(0, s_tracks[i].artist);
        add_group_locked(1, s_tracks[i].album);
        add_group_locked(2, s_tracks[i].folder);
    }
}

static int compare_track_path(const void *a, const void *b)
{
    const music_track_t *ta = (const music_track_t *)a;
    const music_track_t *tb = (const music_track_t *)b;
    return strcmp(ta->path, tb->path);
}

/**
 * @brief 从挂载点推导用于筛选的文件夹名
 *
 * @details
 * 传入参数：
 *   - root: [in] 挂载点（如 "/sdcard"）
 *   - dir: [in] 文件所在目录
 *   - out: [out] 输出缓冲
 *   - out_cap: [in] 缓冲字节数
 * 做哪些处理：去掉挂载点前缀与开头斜杠；根目录记为 "Root"。
 * 返回哪些值：无
 */
static void make_folder_name(const char *root, const char *dir,
                             char *out, size_t out_cap)
{
    if (root == NULL || dir == NULL) {
        copy_text(out, out_cap, "Root");
        return;
    }
    const char *rel = dir;
    size_t root_len = strlen(root);
    if (root_len > 0 && strncmp(dir, root, root_len) == 0) {
        rel = dir + root_len;
    }
    while (*rel == '/') {
        rel++;
    }
    copy_text(out, out_cap, (*rel == '\0') ? "Root" : rel);
}

/**
 * @brief 索引一个候选文件
 *
 * @details
 * 传入参数：
 *   - path: [in] 完整路径
 *   - dir: [in] 所在目录
 *   - name: [in] 文件名
 *   - size: [in] 文件字节数
 * 做哪些处理：根据扩展名选择解析器，读完元数据后在锁内追加到索引。
 *            打不开或读失败会记日志并计入扫描错误数，不会被静默跳过。
 * 返回哪些值：无
 */
static void index_file(const char *path, const char *dir, const char *name,
                       long long size)
{
    /* newlib 的 fseek 只接受 long（xtensa 上 32 位）；超过 2 GB 的文件
       无法安全定位，明确跳过并记录，而不是截断偏移读错数据。 */
    if (size <= 0 || size > (long long)LONG_MAX) {
        s_read_error_count++;
        if (s_read_error_count <= 3) {
            ESP_LOGW(TAG, "文件大小不可用（%lld），跳过: %s", size, path);
        }
        return;
    }

    music_track_t track;
    memset(&track, 0, sizeof(track));
    copy_text(track.path, sizeof(track.path), path);
    make_folder_name(storage_hal_mount_point(), dir, track.folder,
                     sizeof(track.folder));

    bool is_m4a = has_ext_ci(name, ".m4a");
    track.format = is_m4a ? MUSIC_FORMAT_M4A : MUSIC_FORMAT_MP3;

    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        s_read_error_count++;
        if (s_read_error_count <= 3) {
            ESP_LOGW(TAG, "打不开文件（%s）: %s", strerror(errno), path);
        }
        return;
    }

    if (is_m4a) {
        scan_m4a_file(f, (long)size, &track, name);
    } else {
        scan_mp3_file(f, (long)size, &track, name);
    }
    if (fclose(f) != 0) {
        ESP_LOGW(TAG, "关闭文件失败: %s", path);
    }

    lock_state();
    bool added = false;
    uint16_t indexed = 0;
    if (s_track_count < MUSIC_MAX_TRACKS) {
        s_tracks[s_track_count++] = track;
        indexed = s_track_count;
        added = true;
    } else if (s_index_overflow_logged < 2) {
        s_index_overflow_logged++;
        ESP_LOGW(TAG, "曲目数超过上限 %d，多余文件不会进入索引", MUSIC_MAX_TRACKS);
    }
    unlock_state();

    /* 日志放在锁外：串口输出慢，不能占着状态锁。 */
    if (added && (indexed % 50) == 0) {
        ESP_LOGI(TAG, "扫描进度：已索引 %u 条", (unsigned)indexed);
    }
}

/**
 * @brief 递归扫描一个目录
 *
 * @details
 * 传入参数：
 *   - dir: [in] 目录路径
 *   - depth: [in] 当前深度
 * 做哪些处理：跳过 "." / ".."；目录在深度上限内递归；`.mp3` / `.m4a`
 *            （大小写不敏感）交给 index_file()。目录打不开时记录错误。
 * 返回哪些值：
 *   - ESP_OK: 至少成功打开了本目录
 *   - 其它: opendir 失败
 */
static esp_err_t scan_directory(const char *dir, int depth)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        ESP_LOGW(TAG, "打不开目录（%s）: %s", strerror(errno), dir);
        if (depth == 0) {
            return ESP_FAIL;
        }
        return ESP_OK;
    }

    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        if (entry->d_name[0] == '\0' ||
            (entry->d_name[0] == '.' &&
             (entry->d_name[1] == '\0' ||
              (entry->d_name[1] == '.' && entry->d_name[2] == '\0')))) {
            continue;
        }

        char path[MUSIC_PATH_MAX];
        int written;
        size_t dir_len = strlen(dir);
        if (dir_len > 0 && dir[dir_len - 1] == '/') {
            written = snprintf(path, sizeof(path), "%s%s", dir, entry->d_name);
        } else {
            written = snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
        }
        if (written < 0 || (size_t)written >= sizeof(path)) {
            ESP_LOGW(TAG, "路径过长，跳过: %s/%s", dir, entry->d_name);
            continue;
        }

        struct stat st;
        if (stat(path, &st) != 0) {
            s_read_error_count++;
            if (s_read_error_count <= 3) {
                ESP_LOGW(TAG, "stat 失败（%s）: %s", strerror(errno), path);
            }
            continue;
        }

        if (S_ISDIR(st.st_mode)) {
            if (depth < MUSIC_SCAN_DEPTH_MAX) {
                (void)scan_directory(path, depth + 1);
            } else {
                ESP_LOGW(TAG, "目录深度超过 %d 层，跳过: %s",
                         MUSIC_SCAN_DEPTH_MAX, path);
            }
        } else if (S_ISREG(st.st_mode) &&
                   (has_ext_ci(entry->d_name, ".mp3") ||
                    has_ext_ci(entry->d_name, ".m4a"))) {
            index_file(path, dir, entry->d_name, (long long)st.st_size);
        }
    }

    if (closedir(d) != 0) {
        ESP_LOGW(TAG, "关闭目录失败: %s", dir);
    }
    return ESP_OK;
}

/**
 * @brief 执行一次完整扫描（只在扫描任务里调用）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：必要时尝试重新挂载 SD；清空旧索引；递归扫描；排序；
 *            重建视图与分组缓存；发布完成/失败状态。
 * 返回哪些值：无
 */
static void run_scan(void)
{
    if (!storage_hal_is_ready()) {
        esp_err_t err = storage_hal_mount();
        if (err != ESP_OK) {
            lock_state();
            s_scan_state = MUSIC_SCAN_FAILED;
            copy_text(s_scan_error, sizeof(s_scan_error), "No SD card");
            unlock_state();
            ESP_LOGW(TAG, "扫描失败：无 SD 卡（%s）", esp_err_to_name(err));
            return;
        }
    }

    const char *root = storage_hal_mount_point();
    if (root == NULL || root[0] == '\0') {
        lock_state();
        s_scan_state = MUSIC_SCAN_FAILED;
        copy_text(s_scan_error, sizeof(s_scan_error), "No SD card");
        unlock_state();
        return;
    }

    lock_state();
    s_track_count = 0;
    s_view_count = 0;
    s_group_count[0] = 0;
    s_group_count[1] = 0;
    s_group_count[2] = 0;
    s_read_error_count = 0;
    s_index_overflow_logged = 0;
    s_group_overflow_logged = 0;
    s_scan_error[0] = '\0';
    unlock_state();

    ESP_LOGI(TAG, "开始扫描 SD 卡：%s", root);

    esp_err_t err = scan_directory(root, 0);

    lock_state();
    if (err != ESP_OK) {
        s_scan_state = MUSIC_SCAN_FAILED;
        copy_text(s_scan_error, sizeof(s_scan_error), "Cannot read SD card");
        uint16_t count = s_track_count;
        unlock_state();
        ESP_LOGE(TAG, "扫描失败：根目录不可读，已索引 %u 条", (unsigned)count);
        return;
    }

    if (s_track_count > 1) {
        qsort(s_tracks, s_track_count, sizeof(music_track_t), compare_track_path);
    }
    rebuild_view_locked();
    build_groups_locked();
    if (s_read_error_count > 0) {
        (void)snprintf(s_scan_error, sizeof(s_scan_error), "%u files unreadable",
                       (unsigned)s_read_error_count);
    }
    s_scan_state = MUSIC_SCAN_DONE;
    uint16_t total = s_track_count;
    uint16_t view = s_view_count;
    unlock_state();

    ESP_LOGI(TAG, "扫描完成：%u 条曲目（当前视图 %u 条）",
             (unsigned)total, (unsigned)view);
}

/* ========================================================================= */
/*                              播放任务                                     */
/* ========================================================================= */

/** 取按当前模式计算出的下一首/上一首视图下标；count==0 时返回 0。 */
static uint16_t pick_next_index(uint16_t current, bool forward)
{
    lock_state();
    uint16_t count = s_view_count;
    music_play_mode_t mode = s_status.mode;
    unlock_state();

    if (count == 0) {
        return 0;
    }
    if (current >= count) {
        current = 0;
    }

    switch (mode) {
        case MUSIC_MODE_REPEAT_ONE:
            return current;
        case MUSIC_MODE_SHUFFLE: {
            if (count == 1) {
                return 0;
            }
            uint16_t candidate = current;
            for (int i = 0; i < MUSIC_SHUFFLE_RETRY && candidate == current; i++) {
                candidate = (uint16_t)(next_random() % count);
            }
            if (candidate == current) {
                candidate = (uint16_t)((current + 1) % count);
            }
            return candidate;
        }
        case MUSIC_MODE_SEQUENTIAL:
        default:
            if (forward) {
                return (uint16_t)((current + 1) % count);
            }
            return (current == 0) ? (uint16_t)(count - 1) : (uint16_t)(current - 1);
    }
}

/** 记录一次播放错误并停止。 */
static void set_play_error(const char *message)
{
    lock_state();
    set_playback_state(MUSIC_STATE_ERROR);
    copy_text(s_status.error_msg, sizeof(s_status.error_msg), message);
    unlock_state();
    ESP_LOGE(TAG, "播放错误: %s", message);
}

/**
 * @brief 跳过 ID3v2 标签，返回音频数据起点
 *
 * @details
 * 传入参数：
 *   - f: [in] 已打开的文件
 * 做哪些处理：读 10 字节头；是 ID3 就把文件指针移到标签之后（含 v2.4
 *            可选 footer）；否则回到文件开头。
 * 返回哪些值：音频数据起点（字节偏移）
 */
static long skip_id3v2(FILE *f)
{
    uint8_t hdr[10];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
        rewind(f);
        return 0;
    }
    if (memcmp(hdr, "ID3", 3) != 0) {
        rewind(f);
        return 0;
    }
    long start = 10L + (long)syncsafe32(hdr + 6);
    if (hdr[3] == 4 && (hdr[5] & 0x10) != 0) {
        start += 10;
    }
    if (fseek(f, start, SEEK_SET) != 0) {
        rewind(f);
        return 0;
    }
    return start;
}

/**
 * @brief 播放一整个视图序列，直到停止/出错
 *
 * @details
 * 传入参数：
 *   - start_index: [in] 起始视图下标
 * 做哪些处理：每首歌依次打开文件、跳 ID3、逐帧解码、混成单声道、写 I2S；
 *            每帧检查控制命令与暂停/停止状态；自然播完按模式切下一首。
 *            读缓冲、PCM 缓冲、解码器全部复用，循环里没有动态分配。
 * 返回哪些值：无
 */
static void play_stream(uint16_t start_index)
{
    uint16_t index = start_index;
    uint32_t opened_rate = 0;
    FILE *file = NULL;

    /* 上一次空闲期间收到的闹钟请求不应误伤这一次用户主动发起的播放；
       真正需要停止的请求还会以 STOP 命令的形式留在队列里。 */
    s_alarm_stop_requested = false;

    for (;;) {
        /* 闹钟触发：回调只置标志/投递命令，这里是真正停下并归还租约的地方。 */
        if (s_alarm_stop_requested) {
            s_alarm_stop_requested = false;
            lock_state();
            set_playback_state(MUSIC_STATE_STOPPED);
            s_status.error_msg[0] = '\0';
            unlock_state();
            goto cleanup;
        }

        /* ---- 取目标曲目 ---- */
        music_track_t track;
        music_playback_state_t state;

        lock_state();
        state = s_status.state;
        if (state == MUSIC_STATE_STOPPED) {
            unlock_state();
            goto cleanup;
        }
        if (s_view_count == 0) {
            set_playback_state(MUSIC_STATE_STOPPED);
            unlock_state();
            goto cleanup;
        }
        if (index >= s_view_count) {
            index = 0;
        }
        track = s_tracks[s_view[index]];
        s_status.view_index = index;
        s_status.track = track;
        s_status.position_ms = 0;
        s_status.duration_ms = track.duration_ms;
        s_status.error_msg[0] = '\0';
        unlock_state();

        if (track.format != MUSIC_FORMAT_MP3) {
            /* 正常路径在 music_service_play() 就被拦下；这里是最后一道闸门。 */
            set_play_error("AAC playback not supported");
            goto cleanup;
        }

        file = fopen(track.path, "rb");
        if (file == NULL) {
            set_play_error("Cannot open file");
            goto cleanup;
        }
        (void)skip_id3v2(file);
        minimp3_adapter_reset(s_decoder);

        size_t buf_len = 0;
        size_t buf_pos = 0;
        bool eof = false;
        uint64_t sample_acc = 0;
        uint32_t current_rate = 0;
        uint32_t junk_bytes = 0;
        bool auto_advance = false;

        for (;;) {
            /* ---- 控制命令：后到的命令覆盖先到的 ---- */
            music_cmd_t cmd;
            bool want_stop = false;
            bool want_restart = false;
            while (xQueueReceive(s_play_q, &cmd, 0) == pdTRUE) {
                if (cmd.type == MUSIC_CMD_STOP) {
                    want_stop = true;
                    want_restart = false;
                } else {
                    index = cmd.index;
                    want_restart = true;
                    want_stop = false;
                }
            }
            if (want_stop) {
                /* 普通 Stop 已经由 music_service_stop() 改过状态；闹钟回调
                   投递的 STOP 没有这一步，因此在这里统一落状态，保证界面
                   看到的是 STOPPED 而不是残留的 PLAYING。 */
                lock_state();
                set_playback_state(MUSIC_STATE_STOPPED);
                s_status.error_msg[0] = '\0';
                unlock_state();
                goto cleanup;
            }
            if (want_restart) {
                /* 外部指定了新的下标，直接重开；不再按模式前进。 */
                break;
            }

            lock_state();
            state = s_status.state;
            unlock_state();
            if (state == MUSIC_STATE_STOPPED) {
                goto cleanup;
            }
            if (state == MUSIC_STATE_PAUSED) {
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }

            /* ---- 补数据 ---- */
            if (!eof) {
                if (buf_pos > 0) {
                    memmove(s_read_buf, s_read_buf + buf_pos, buf_len - buf_pos);
                    buf_len -= buf_pos;
                    buf_pos = 0;
                }
                if (buf_len < MUSIC_READ_BUF_BYTES) {
                    size_t space = MUSIC_READ_BUF_BYTES - buf_len;
                    size_t got = fread(s_read_buf + buf_len, 1, space, file);
                    if (got < space) {
                        if (ferror(file)) {
                            set_play_error("SD read failed");
                            goto cleanup;
                        }
                        /* 普通文件的短读只出现在 EOF：把剩余不完整帧留给结束分支。 */
                        eof = true;
                    }
                    buf_len += got;
                }
            }

            if (buf_pos >= buf_len) {
                /* 自然播完一首 */
                auto_advance = true;
                break;
            }

            /* ---- 解码一帧 ---- */
            minimp3_decode_result_t result;
            esp_err_t derr = minimp3_adapter_decode(
                s_decoder, s_read_buf + buf_pos, buf_len - buf_pos,
                s_pcm_stereo, MINIMP3_ADAPTER_MAX_SAMPLES, &result);
            if (derr != ESP_OK) {
                set_play_error("MP3 decode failed");
                goto cleanup;
            }

            if (result.consumed == 0) {
                if (eof) {
                    auto_advance = true;
                    break;
                }
                /* 16 KB 里都找不到完整帧：按垃圾字节处理，逐字节重新同步。 */
                buf_pos++;
                junk_bytes++;
                if (junk_bytes > 256 * 1024) {
                    set_play_error("MP3 stream unreadable");
                    goto cleanup;
                }
                continue;
            }

            buf_pos += (size_t)result.consumed;
            if (result.samples <= 0) {
                continue;
            }
            if (result.channels <= 0 || result.channels > 2 ||
                result.sample_rate <= 0) {
                continue;
            }

            uint32_t rate = (uint32_t)result.sample_rate;
            if (opened_rate != rate) {
                /* 租约：与闹钟响铃共享 codec。采样率冲突时 acquire 返回忙，
                   这里按"设备暂不可用"收尾，而不是强行抢占。 */
                esp_err_t aerr = audio_hal_acquire(MUSIC_AUDIO_OWNER, rate);
                if (aerr != ESP_OK) {
                    set_play_error("Audio device unavailable");
                    goto cleanup;
                }
                opened_rate = rate;
                ESP_LOGI(TAG, "音频通路已按 %lu Hz 打开", (unsigned long)rate);
            }

            int samples = result.samples;
            int channels = result.channels;
            if (channels == 2) {
                for (int i = 0; i < samples; i++) {
                    int32_t l = s_pcm_stereo[2 * i];
                    int32_t r = s_pcm_stereo[2 * i + 1];
                    s_pcm_mono[i] = (int16_t)((l + r) / 2);
                }
            } else {
                memcpy(s_pcm_mono, s_pcm_stereo, (size_t)samples * sizeof(int16_t));
            }

            size_t bytes = (size_t)samples * sizeof(int16_t);
            size_t written = 0;
            esp_err_t werr = audio_hal_write(s_pcm_mono, bytes, &written);
            if (werr != ESP_OK || written != bytes) {
                set_play_error("Audio write failed");
                goto cleanup;
            }

            current_rate = rate;
            sample_acc += (uint64_t)samples;
            uint32_t pos_ms = (uint32_t)((sample_acc * 1000u) / current_rate);
            lock_state();
            s_status.position_ms = pos_ms;
            unlock_state();
        }

        if (fclose(file) != 0) {
            ESP_LOGW(TAG, "关闭播放文件失败: %s", track.path);
        }
        file = NULL;

        lock_state();
        state = s_status.state;
        unlock_state();
        if (state == MUSIC_STATE_STOPPED) {
            goto cleanup;
        }
        if (auto_advance) {
            index = pick_next_index(index, true);
        }
        /* auto_advance == false 时是外部命令改写了 index，下一轮直接采用。 */
    }

cleanup:
    if (file != NULL) {
        if (fclose(file) != 0) {
            ESP_LOGW(TAG, "关闭播放文件失败");
        }
    }
    if (opened_rate != 0) {
        /* 归还租约：若闹钟或其它使用方仍持有通路，codec 不会真的关闭。 */
        esp_err_t cerr = audio_hal_release(MUSIC_AUDIO_OWNER);
        if (cerr != ESP_OK) {
            ESP_LOGW(TAG, "归还音频通路失败: %s", esp_err_to_name(cerr));
        }
    }
}

static void playback_task(void *arg)
{
    (void)arg;
    music_cmd_t cmd;
    for (;;) {
        if (xQueueReceive(s_play_q, &cmd, portMAX_DELAY) == pdTRUE) {
            if (cmd.type == MUSIC_CMD_PLAY) {
                play_stream(cmd.index);
            }
        }
    }
}

static void scan_task(void *arg)
{
    (void)arg;
    uint8_t cmd;
    for (;;) {
        if (xQueueReceive(s_scan_q, &cmd, portMAX_DELAY) == pdTRUE) {
            run_scan();
        }
    }
}

/* ========================================================================= */
/*                              对外接口                                     */
/* ========================================================================= */

esp_err_t music_service_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }

    esp_err_t init_err = ESP_ERR_NO_MEM;

    s_mutex = xSemaphoreCreateMutex();
    s_play_q = xQueueCreate(4, sizeof(music_cmd_t));
    s_scan_q = xQueueCreate(1, sizeof(uint8_t));
    if (s_mutex == NULL || s_play_q == NULL || s_scan_q == NULL) {
        ESP_LOGE(TAG, "互斥量或队列创建失败");
        init_err = ESP_ERR_INVALID_STATE;
        goto fail;
    }

    s_tracks = (music_track_t *)heap_caps_calloc(
        MUSIC_MAX_TRACKS, sizeof(music_track_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_view = (uint16_t *)heap_caps_malloc(
        (size_t)MUSIC_MAX_TRACKS * sizeof(uint16_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_groups = (char *)heap_caps_calloc(
        (size_t)3 * MUSIC_MAX_GROUPS, MUSIC_FIELD_MAX,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_scan_io = (uint8_t *)heap_caps_malloc(
        MUSIC_SCAN_IO_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_read_buf = (uint8_t *)heap_caps_malloc(
        MUSIC_READ_BUF_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_pcm_stereo = (int16_t *)heap_caps_malloc(
        (size_t)MINIMP3_ADAPTER_MAX_SAMPLES * sizeof(int16_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_pcm_mono = (int16_t *)heap_caps_malloc(
        (size_t)MUSIC_MONO_SAMPLES * sizeof(int16_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (s_tracks == NULL || s_view == NULL || s_groups == NULL ||
        s_scan_io == NULL || s_read_buf == NULL || s_pcm_stereo == NULL ||
        s_pcm_mono == NULL) {
        ESP_LOGE(TAG, "PSRAM 缓冲分配失败（索引需要约 %u KB）",
                 (unsigned)((MUSIC_MAX_TRACKS * sizeof(music_track_t)) / 1024));
        goto fail;
    }

    esp_err_t derr = minimp3_adapter_create(&s_decoder);
    if (derr != ESP_OK) {
        ESP_LOGE(TAG, "MP3 解码器创建失败: %s", esp_err_to_name(derr));
        goto fail;
    }

    if (xTaskCreate(scan_task, "music_scan", MUSIC_SCAN_TASK_STACK, NULL,
                    MUSIC_SCAN_TASK_PRIO, &s_scan_task_handle) != pdPASS) {
        ESP_LOGE(TAG, "扫描任务创建失败");
        s_scan_task_handle = NULL;
        init_err = ESP_ERR_INVALID_STATE;
        goto fail;
    }
    if (xTaskCreate(playback_task, "music_play", MUSIC_PLAY_TASK_STACK, NULL,
                    MUSIC_PLAY_TASK_PRIO, &s_play_task_handle) != pdPASS) {
        ESP_LOGE(TAG, "播放任务创建失败（栈 %u 字节；内部内存空闲 %u，最大连续块 %u）",
                 (unsigned)MUSIC_PLAY_TASK_STACK,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        s_play_task_handle = NULL;
        init_err = ESP_ERR_INVALID_STATE;
        goto fail;
    }

    s_filter_type = MUSIC_FILTER_ALL;
    s_filter_value[0] = '\0';
    s_scan_state = MUSIC_SCAN_IDLE;
    s_scan_error[0] = '\0';
    s_alarm_stop_requested = false;
    memset(&s_status, 0, sizeof(s_status));
    set_playback_state(MUSIC_STATE_STOPPED);
    s_status.mode = MUSIC_MODE_SEQUENTIAL;
    s_rng = (uint32_t)(esp_timer_get_time() & 0xFFFFFFFFu) ^ 0x9E3779B9u;

    /* 音量只有一个真相源：硬件。持久化归控制中心的 ControlApp（键 `volume`），
       本服务不读也不写 NVS——否则同一个硬件值会有两个键、两个缓存。
       开机也不在这里下发音量：DeviceService 已经按用户保存的值下发过，
       这里再写一次默认值会把用户的设置悄悄改掉。 */
    s_volume = MUSIC_DEFAULT_VOLUME;
    s_status.volume = s_volume;

    s_ready = true;

    /* 闹钟触发时主动停止播放并归还音频租约（服务之间只通过 event_bus
       通信，这里不 include TimerService.h）。订阅失败只影响"闹钟响时音乐
       还在播"这一种冲突，因此只告警。 */
    esp_err_t sub_err = event_bus_subscribe(EVENT_TIMER_ALARM_FIRED,
                                            on_timer_alarm_fired, NULL);
    if (sub_err != ESP_OK) {
        ESP_LOGW(TAG, "订阅闹钟触发事件失败: %s——闹钟响时音乐不会自动停止",
                 esp_err_to_name(sub_err));
    }

    esp_err_t scan_err = music_service_start_scan();
    if (scan_err != ESP_OK) {
        ESP_LOGW(TAG, "启动首次扫描失败: %s", esp_err_to_name(scan_err));
    }

    ESP_LOGI(TAG, "音乐服务已初始化（索引上限 %d）", MUSIC_MAX_TRACKS);
    return ESP_OK;

fail:
    /* 先删任务再删它们等待的队列：反序会让阻塞在队列上的任务访问已释放内存。 */
    if (s_play_task_handle != NULL) {
        vTaskDelete(s_play_task_handle);
        s_play_task_handle = NULL;
    }
    if (s_scan_task_handle != NULL) {
        vTaskDelete(s_scan_task_handle);
        s_scan_task_handle = NULL;
    }
    if (s_mutex != NULL) {
        vSemaphoreDelete(s_mutex);
        s_mutex = NULL;
    }
    if (s_play_q != NULL) {
        vQueueDelete(s_play_q);
        s_play_q = NULL;
    }
    if (s_scan_q != NULL) {
        vQueueDelete(s_scan_q);
        s_scan_q = NULL;
    }
    heap_caps_free(s_tracks);
    heap_caps_free(s_view);
    heap_caps_free(s_groups);
    heap_caps_free(s_scan_io);
    heap_caps_free(s_read_buf);
    heap_caps_free(s_pcm_stereo);
    heap_caps_free(s_pcm_mono);
    s_tracks = NULL;
    s_view = NULL;
    s_groups = NULL;
    s_scan_io = NULL;
    s_read_buf = NULL;
    s_pcm_stereo = NULL;
    s_pcm_mono = NULL;
    if (s_decoder != NULL) {
        minimp3_adapter_destroy(s_decoder);
        s_decoder = NULL;
    }
    return init_err;
}

esp_err_t music_service_start_scan(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    lock_state();
    music_playback_state_t state = s_status.state;
    if (state == MUSIC_STATE_PLAYING || state == MUSIC_STATE_PAUSED) {
        unlock_state();
        return ESP_ERR_INVALID_STATE;
    }
    if (s_scan_state == MUSIC_SCAN_RUNNING) {
        unlock_state();
        return ESP_ERR_INVALID_STATE;
    }
    s_scan_state = MUSIC_SCAN_RUNNING;
    s_scan_error[0] = '\0';
    unlock_state();

    uint8_t cmd = 1;
    if (xQueueSend(s_scan_q, &cmd, 0) != pdTRUE) {
        lock_state();
        s_scan_state = MUSIC_SCAN_FAILED;
        copy_text(s_scan_error, sizeof(s_scan_error), "Scan already queued");
        unlock_state();
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

void music_service_get_scan_status(music_scan_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!s_ready) {
        out->state = MUSIC_SCAN_FAILED;
        out->sd_ready = false;
        return;
    }

    lock_state();
    out->state = s_scan_state;
    out->track_count = s_track_count;
    out->view_count = s_view_count;
    copy_text(out->last_error, sizeof(out->last_error), s_scan_error);
    unlock_state();
    out->sd_ready = storage_hal_is_ready();
}

esp_err_t music_service_get_track(uint16_t view_index, music_track_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    lock_state();
    if (view_index >= s_view_count) {
        unlock_state();
        return ESP_ERR_INVALID_SIZE;
    }
    *out = s_tracks[s_view[view_index]];
    unlock_state();
    return ESP_OK;
}

esp_err_t music_service_get_title_by_path(const char *path, char *out, size_t out_len)
{
    if (path == NULL || path[0] == '\0' || out == NULL || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    /* 全量索引（不只是当前筛选视图）：闹钟保存的铃声可能落在一个已经被
       筛掉的专辑里，但那不影响按路径找到它的标题。 */
    esp_err_t result = ESP_ERR_NOT_FOUND;
    lock_state();
    for (uint16_t i = 0; i < s_track_count; i++) {
        if (strcmp(s_tracks[i].path, path) == 0) {
            copy_text(out, out_len, s_tracks[i].title);
            result = ESP_OK;
            break;
        }
    }
    unlock_state();
    return result;
}

esp_err_t music_service_set_filter(music_filter_type_t type, const char *value)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (type != MUSIC_FILTER_ALL && (value == NULL || value[0] == '\0')) {
        return ESP_ERR_INVALID_ARG;
    }
    if (type != MUSIC_FILTER_ALL &&
        type != MUSIC_FILTER_ARTIST &&
        type != MUSIC_FILTER_ALBUM &&
        type != MUSIC_FILTER_FOLDER) {
        return ESP_ERR_INVALID_ARG;
    }

    bool changed = false;
    lock_state();
    if (type != s_filter_type ||
        (type != MUSIC_FILTER_ALL && strcmp(value, s_filter_value) != 0)) {
        changed = true;
        s_filter_type = type;
        if (type == MUSIC_FILTER_ALL) {
            s_filter_value[0] = '\0';
        } else {
            copy_text(s_filter_value, sizeof(s_filter_value), value);
        }
        rebuild_view_locked();
    }
    bool was_playing = (s_status.state == MUSIC_STATE_PLAYING ||
                        s_status.state == MUSIC_STATE_PAUSED);
    unlock_state();

    if (changed && was_playing) {
        /* 视图下标被重建，“当前第几首”失去意义，明确停下。 */
        esp_err_t serr = music_service_stop();
        if (serr != ESP_OK) {
            ESP_LOGW(TAG, "切换筛选后停止播放失败: %s", esp_err_to_name(serr));
        }
    }
    return ESP_OK;
}

music_filter_type_t music_service_get_filter(char *value_out, size_t value_len)
{
    music_filter_type_t type = MUSIC_FILTER_ALL;
    if (value_out != NULL && value_len > 0) {
        value_out[0] = '\0';
    }
    if (!s_ready) {
        return type;
    }

    lock_state();
    type = s_filter_type;
    if (value_out != NULL && value_len > 0) {
        copy_text(value_out, value_len, s_filter_value);
    }
    unlock_state();
    return type;
}

uint16_t music_service_get_group_count(music_filter_type_t type)
{
    int slot = group_slot(type);
    if (slot < 0 || !s_ready) {
        return 0;
    }
    lock_state();
    uint16_t count = s_group_count[slot];
    unlock_state();
    return count;
}

esp_err_t music_service_get_group_name(music_filter_type_t type, uint16_t group_index,
                                       char *out, size_t out_len)
{
    if (out == NULL || out_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';
    int slot = group_slot(type);
    if (slot < 0) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    lock_state();
    if (group_index >= s_group_count[slot]) {
        unlock_state();
        return ESP_ERR_INVALID_SIZE;
    }
    copy_text(out, out_len, group_at(slot, group_index));
    unlock_state();
    return ESP_OK;
}

esp_err_t music_service_play(uint16_t view_index)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    lock_state();
    if (view_index >= s_view_count) {
        unlock_state();
        return ESP_ERR_INVALID_SIZE;
    }
    music_track_t track = s_tracks[s_view[view_index]];
    unlock_state();

    if (track.format != MUSIC_FORMAT_MP3) {
        lock_state();
        s_status.error_msg[0] = '\0';
        copy_text(s_status.error_msg, sizeof(s_status.error_msg),
                  "AAC playback not supported");
        unlock_state();
        ESP_LOGW(TAG, "拒绝播放 M4A（AAC 解码未实现）: %s", track.path);
        return ESP_ERR_NOT_SUPPORTED;
    }

    lock_state();
    music_status_t previous = s_status;
    set_playback_state(MUSIC_STATE_PLAYING);
    s_status.view_index = view_index;
    s_status.view_count = s_view_count;
    s_status.track = track;
    s_status.position_ms = 0;
    s_status.duration_ms = track.duration_ms;
    s_status.error_msg[0] = '\0';
    unlock_state();

    music_cmd_t cmd = {
        .type = MUSIC_CMD_PLAY,
        .index = view_index,
    };
    if (xQueueSend(s_play_q, &cmd, 0) != pdTRUE) {
        lock_state();
        s_status = previous;
        copy_text(s_status.error_msg, sizeof(s_status.error_msg),
                  "Playback queue full");
        unlock_state();
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t music_service_pause(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    lock_state();
    if (s_status.state == MUSIC_STATE_PAUSED) {
        unlock_state();
        return ESP_OK;
    }
    if (s_status.state != MUSIC_STATE_PLAYING) {
        unlock_state();
        return ESP_ERR_INVALID_STATE;
    }
    set_playback_state(MUSIC_STATE_PAUSED);
    unlock_state();
    return ESP_OK;
}

esp_err_t music_service_resume(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    lock_state();
    if (s_status.state == MUSIC_STATE_PLAYING) {
        unlock_state();
        return ESP_OK;
    }
    if (s_status.state != MUSIC_STATE_PAUSED) {
        unlock_state();
        return ESP_ERR_INVALID_STATE;
    }
    set_playback_state(MUSIC_STATE_PLAYING);
    unlock_state();
    return ESP_OK;
}

/**
 * @brief 切歌（next/prev 共用的内部实现）
 *
 * @details
 * 传入参数：
 *   - forward: [in] true=下一首，false=上一首
 * 做哪些处理：停止状态下从视图首/尾开始；其余状态按播放模式计算目标，
 *            把状态置为 PLAYING 并投递播放命令。
 * 返回哪些值：
 *   - ESP_OK: 已切换
 *   - ESP_ERR_INVALID_STATE: 服务不可用、视图为空或队列满
 */
static esp_err_t switch_track(bool forward)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    uint16_t target = 0;
    lock_state();
    uint16_t view_count = s_view_count;
    if (view_count == 0) {
        unlock_state();
        return ESP_ERR_INVALID_STATE;
    }
    uint16_t current = s_status.view_index;
    music_playback_state_t state = s_status.state;
    bool stopped = (state == MUSIC_STATE_STOPPED || state == MUSIC_STATE_ERROR);
    unlock_state();

    if (stopped) {
        target = forward ? 0 : (uint16_t)(view_count - 1);
    } else {
        target = pick_next_index(current, forward);
    }

    music_track_t track;
    esp_err_t terr = music_service_get_track(target, &track);
    if (terr != ESP_OK) {
        return terr;
    }
    if (track.format != MUSIC_FORMAT_MP3) {
        lock_state();
        copy_text(s_status.error_msg, sizeof(s_status.error_msg),
                  "AAC playback not supported");
        unlock_state();
        return ESP_ERR_NOT_SUPPORTED;
    }

    lock_state();
    music_status_t previous = s_status;
    set_playback_state(MUSIC_STATE_PLAYING);
    s_status.view_index = target;
    s_status.track = track;
    s_status.position_ms = 0;
    s_status.duration_ms = track.duration_ms;
    s_status.error_msg[0] = '\0';
    unlock_state();

    music_cmd_t cmd = {
        .type = MUSIC_CMD_PLAY,
        .index = target,
    };
    if (xQueueSend(s_play_q, &cmd, 0) != pdTRUE) {
        lock_state();
        s_status = previous;
        unlock_state();
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

esp_err_t music_service_next(void)
{
    return switch_track(true);
}

esp_err_t music_service_prev(void)
{
    return switch_track(false);
}

esp_err_t music_service_stop(void)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    lock_state();
    set_playback_state(MUSIC_STATE_STOPPED);
    s_status.error_msg[0] = '\0';
    unlock_state();

    music_cmd_t cmd = {
        .type = MUSIC_CMD_STOP,
        .index = 0,
    };
    (void)xQueueSend(s_play_q, &cmd, 0);
    return ESP_OK;
}

esp_err_t music_service_set_mode(music_play_mode_t mode)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (mode != MUSIC_MODE_SEQUENTIAL && mode != MUSIC_MODE_SHUFFLE &&
        mode != MUSIC_MODE_REPEAT_ONE) {
        return ESP_ERR_INVALID_ARG;
    }
    lock_state();
    s_status.mode = mode;
    unlock_state();
    return ESP_OK;
}

music_play_mode_t music_service_get_mode(void)
{
    if (!s_ready) {
        return MUSIC_MODE_SEQUENTIAL;
    }
    lock_state();
    music_play_mode_t mode = s_status.mode;
    unlock_state();
    return mode;
}

esp_err_t music_service_set_volume(uint8_t volume)
{
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (volume > 100) {
        volume = 100;
    }

    lock_state();
    s_volume = volume;
    s_status.volume = volume;
    unlock_state();

    /* 只下发，不落盘：持久化归控制中心的 ControlApp（键 `volume`），
       否则同一个硬件值会有两个键互相覆盖。 */
    return audio_hal_set_volume(volume);
}

uint8_t music_service_get_volume(void)
{
    if (!s_ready) {
        return 0;
    }
    lock_state();
    uint8_t volume = s_volume;
    unlock_state();
    return volume;
}

esp_err_t music_service_get_status(music_status_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    lock_state();
    *out = s_status;
    out->view_count = s_view_count;
    out->volume = s_volume;
    unlock_state();
    return ESP_OK;
}
