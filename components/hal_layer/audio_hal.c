/**
 * @file audio_hal.c
 * @brief 音频 HAL 接口实现，对接到底层 ES8311 驱动与 I2S 总线
 * @details 本层只做转发与状态检查；I2S/I2C 的实际配置在 ES8311 驱动中完成。
 */

#include "hal_layer/audio_hal.h"

#include "es8311.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>

static const char *TAG = "AUDIO_HAL";

/* ========================================================================= */
/*                     音频通路租约（谁在用 codec）                           */
/* ========================================================================= */

/** 最多同时登记的使用方数量（当前是音乐播放器 + 闹钟响铃）。 */
#define AUDIO_HAL_MAX_OWNERS    4
/** owner 标识的最大长度（含结尾 NUL）。 */
#define AUDIO_HAL_OWNER_MAX     16

typedef struct {
    char     owner[AUDIO_HAL_OWNER_MAX];
    uint32_t refs;      /**< 该 owner 的引用计数；0 表示槽位空闲 */
} audio_hal_owner_t;

static audio_hal_owner_t s_owners[AUDIO_HAL_MAX_OWNERS];
/** 当前 codec 实际打开的采样率；0 表示通路未打开。 */
static uint32_t s_open_rate;
/** 保护 s_owners / s_open_rate 的互斥量（音乐播放任务与闹钟任务并发访问）。 */
static SemaphoreHandle_t s_lock;

/**
 * @brief 惰性创建互斥量
 *
 * @details
 * 传入参数：无
 * 做哪些处理：首次调用时创建递归安全（不递归）的互斥量；已创建直接返回。
 * 返回哪些值：
 *   - ESP_OK: 互斥量可用
 *   - ESP_ERR_NO_MEM: 创建失败
 */
static esp_err_t ensure_lock(void)
{
    if (s_lock != NULL) {
        return ESP_OK;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        ESP_LOGE(TAG, "创建音频租约互斥量失败");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

/**
 * @brief 统计当前持有的使用方个数（不含引用计数）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：数出 refs > 0 的槽位数。调用方必须已持有 s_lock。
 * 返回哪些值：使用方个数
 */
static int owner_count_locked(void)
{
    int n = 0;
    for (int i = 0; i < AUDIO_HAL_MAX_OWNERS; i++) {
        if (s_owners[i].refs > 0) {
            n++;
        }
    }
    return n;
}

/**
 * @brief 查找 owner 的登记槽位
 *
 * @details
 * 传入参数：
 *   - owner: [in] 使用方标识
 * 做哪些处理：线性查找 refs > 0 且名称匹配的槽位。调用方必须已持有 s_lock。
 * 返回哪些值：
 *   - 非 NULL: 已登记的槽位
 *   - NULL: 该 owner 尚未登记
 */
static audio_hal_owner_t *find_owner_locked(const char *owner)
{
    for (int i = 0; i < AUDIO_HAL_MAX_OWNERS; i++) {
        if (s_owners[i].refs > 0 && strncmp(s_owners[i].owner, owner,
                                            AUDIO_HAL_OWNER_MAX) == 0) {
            return &s_owners[i];
        }
    }
    return NULL;
}

/**
 * @brief 初始化音频硬件抽象层
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 ES8311 驱动建立 I2S 通道与 codec 设备。
 *   本函数不打开 codec，功放保持关闭，因此开机不会出爆音。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功（或此前已初始化）
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未初始化
 *   - ESP_ERR_NO_MEM: GPIO / I2S 数据接口或 esp_codec_dev 设备创建失败
 *   - ESP_FAIL: I2C 控制接口创建失败或 ES8311 无应答
 *   - 其它: GPIO/I2S 初始化失败时返回底层错误码
 */
esp_err_t audio_hal_init(void)
{
    ESP_LOGI(TAG, "正在初始化音频 HAL（只建立通路，不打开 codec）...");
    return es8311_init();
}

/**
 * @brief 按指定采样率打开音频播放/录音通路
 *
 * @details
 * 传入参数：
 *   - sample_rate: [in] 采样率（Hz）
 * 做哪些处理：转发给 ES8311 驱动；采样率变化时由驱动关闭后重配。
 * 返回哪些值：
 *   - ESP_OK: 打开成功
 *   - ESP_ERR_INVALID_STATE: 音频 HAL 尚未初始化
 *   - ESP_ERR_INVALID_ARG: 采样率为 0
 *   - 其它: 底层打开失败的错误码
 */
esp_err_t audio_hal_acquire(const char *owner, uint32_t sample_rate)
{
    if (owner == NULL || owner[0] == '\0' || sample_rate == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!es8311_is_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ensure_lock();
    if (err != ESP_OK) {
        return err;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);

    audio_hal_owner_t *entry = find_owner_locked(owner);
    const int holders = owner_count_locked();

    if (entry != NULL) {
        /* 同一使用方再次申请：采样率不同且它是唯一使用方时重开 codec；
           还有别的使用方时不允许改采样率，否则会把别人正在播的流打断。 */
        if (s_open_rate != sample_rate) {
            if (holders > 1) {
                xSemaphoreGive(s_lock);
                ESP_LOGW(TAG, "%s 申请 %lu Hz 失败：通路正被其它使用方以 %lu Hz 占用",
                         owner, (unsigned long)sample_rate, (unsigned long)s_open_rate);
                return ESP_ERR_INVALID_STATE;
            }
            err = es8311_open(sample_rate);
            if (err != ESP_OK) {
                xSemaphoreGive(s_lock);
                ESP_LOGE(TAG, "按 %lu Hz 重开 codec 失败: %s",
                         (unsigned long)sample_rate, esp_err_to_name(err));
                return err;
            }
            s_open_rate = sample_rate;
        }
        entry->refs++;
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }

    if (s_open_rate == 0) {
        err = es8311_open(sample_rate);
        if (err != ESP_OK) {
            xSemaphoreGive(s_lock);
            ESP_LOGE(TAG, "打开 codec（%lu Hz）失败: %s",
                     (unsigned long)sample_rate, esp_err_to_name(err));
            return err;
        }
        s_open_rate = sample_rate;
    } else if (s_open_rate != sample_rate) {
        xSemaphoreGive(s_lock);
        ESP_LOGW(TAG, "%s 申请 %lu Hz 被拒绝：通路正以 %lu Hz 打开",
                 owner, (unsigned long)sample_rate, (unsigned long)s_open_rate);
        return ESP_ERR_INVALID_STATE;
    }

    int slot = -1;
    for (int i = 0; i < AUDIO_HAL_MAX_OWNERS; i++) {
        if (s_owners[i].refs == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        /* 槽位满：把刚打开的通路还回去，避免留下没人负责的 codec。 */
        if (owner_count_locked() == 0) {
            esp_err_t cerr = es8311_close();
            if (cerr != ESP_OK) {
                ESP_LOGW(TAG, "回滚关闭 codec 失败: %s", esp_err_to_name(cerr));
            }
            s_open_rate = 0;
        }
        xSemaphoreGive(s_lock);
        ESP_LOGE(TAG, "音频使用方已满（上限 %d），拒绝 %s", AUDIO_HAL_MAX_OWNERS, owner);
        return ESP_ERR_NO_MEM;
    }

    strncpy(s_owners[slot].owner, owner, AUDIO_HAL_OWNER_MAX - 1);
    s_owners[slot].owner[AUDIO_HAL_OWNER_MAX - 1] = '\0';
    s_owners[slot].refs = 1;

    xSemaphoreGive(s_lock);
    ESP_LOGD(TAG, "%s 获得音频通路（%lu Hz）", owner, (unsigned long)sample_rate);
    return ESP_OK;
}

esp_err_t audio_hal_release(const char *owner)
{
    if (owner == NULL || owner[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ensure_lock();
    if (err != ESP_OK) {
        return err;
    }

    xSemaphoreTake(s_lock, portMAX_DELAY);

    audio_hal_owner_t *entry = find_owner_locked(owner);
    if (entry == NULL) {
        xSemaphoreGive(s_lock);
        return ESP_ERR_NOT_FOUND;
    }

    entry->refs--;
    if (entry->refs > 0) {
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }
    entry->refs = 0;
    entry->owner[0] = '\0';

    /* 最后一个使用方退出才真正关闭 codec。 */
    if (owner_count_locked() != 0) {
        xSemaphoreGive(s_lock);
        return ESP_OK;
    }

    err = es8311_close();
    s_open_rate = 0;
    xSemaphoreGive(s_lock);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "关闭 codec 失败: %s", esp_err_to_name(err));
    }
    ESP_LOGD(TAG, "%s 已归还音频通路", owner);
    return err;
}

bool audio_hal_is_open(void)
{
    if (s_lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    bool open = (s_open_rate != 0);
    xSemaphoreGive(s_lock);
    return open;
}

/**
 * @brief 查询音频 HAL 是否已初始化
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转发 ES8311 驱动的初始化状态查询。
 * 返回哪些值：
 *   - true: 已初始化（不表示 codec 已打开）
 *   - false: 尚未初始化
 */
bool audio_hal_is_ready(void)
{
    return es8311_is_ready();
}

/**
 * @brief 写入音频播放 PCM 数据
 *
 * @details
 * 传入参数：
 *   - data: [in] PCM 播放音频数据指针
 *   - len: [in] 数据字节长度
 *   - bytes_written: [out] 实际成功写入的字节数，可为 NULL
 * 做哪些处理：把参数原样交给 ES8311 驱动，真实返回驱动结果，
 *   不再丢弃数据后假装写入成功。
 * 返回哪些值：
 *   - ESP_OK: 整段写入成功
 *   - ESP_ERR_INVALID_STATE: 音频 HAL 未初始化或 codec 未打开
 *   - ESP_ERR_INVALID_ARG: 参数无效
 *   - 其它: 底层写入失败/超时的错误码
 */
esp_err_t audio_hal_write(const void *data, size_t len, size_t *bytes_written)
{
    return es8311_write(data, len, bytes_written);
}

/**
 * @brief 读取麦克风录音 PCM 数据
 *
 * @details
 * 传入参数：
 *   - dest: [out] 接收 PCM 数据的目标缓冲区
 *   - len: [in] 预备读取的字节长度
 *   - bytes_read: [out] 实际读取到的字节数，可为 NULL
 * 做哪些处理：把参数原样交给 ES8311 驱动，真实返回驱动结果。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_STATE: 音频 HAL 未初始化或 codec 未打开
 *   - ESP_ERR_INVALID_ARG: 参数无效
 *   - 其它: 底层读取失败/超时的错误码
 */
esp_err_t audio_hal_read(void *dest, size_t len, size_t *bytes_read)
{
    return es8311_read(dest, len, bytes_read);
}

/**
 * @brief 设置播放音量
 *
 * @details
 * 传入参数：
 *   - volume: [in] 音量级别 (0 - 100)，大于 100 按 100 处理
 * 做哪些处理：转发给 ES8311 驱动保存并在 codec 已打开时立即下发。
 * 返回哪些值：
 *   - ESP_OK: 修改音量成功（已打开时表示也已下发）
 *   - 其它: 下发 codec 失败时返回底层错误码
 */
esp_err_t audio_hal_set_volume(uint8_t volume)
{
    return es8311_set_voice_volume(volume);
}
