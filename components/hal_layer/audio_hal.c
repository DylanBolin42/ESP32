/**
 * @file audio_hal.c
 * @brief 音频 HAL 接口实现，对接到底层 ES8311 驱动与 I2S 总线
 * @details 本层只做转发与状态检查；I2S/I2C 的实际配置在 ES8311 驱动中完成。
 */

#include "hal_layer/audio_hal.h"

#include "es8311.h"
#include "esp_log.h"

static const char *TAG = "AUDIO_HAL";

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
esp_err_t audio_hal_open(uint32_t sample_rate)
{
    return es8311_open(sample_rate);
}

/**
 * @brief 关闭音频播放/录音通路
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转发给 ES8311 驱动关闭 codec 并停止 I2S 通道。
 * 返回哪些值：
 *   - ESP_OK: 关闭成功（或本来就未打开）
 *   - ESP_ERR_INVALID_STATE: 音频 HAL 尚未初始化
 *   - 其它: 底层关闭失败的错误码
 */
esp_err_t audio_hal_close(void)
{
    return es8311_close();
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
