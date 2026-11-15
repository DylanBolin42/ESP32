/**
 * @file audio_hal.h
 * @brief 音频 Codec (ES8311)、麦克风与扬声器抽象层接口
 * @details 上层只通过本接口访问音频硬件；HAL 把调用转发给 ES8311 驱动，
 *          不直接操作 I2S/I2C/GPIO。
 */

#ifndef AUDIO_HAL_H
#define AUDIO_HAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化音频硬件抽象层
 *
 * @details
 * 传入参数：无
 * 做哪些处理：建立全双工 I2S 通道并创建 ES8311 codec 设备。
 *   本函数**不打开 codec**，因此不会使能外部功放、开机不会出爆音；
 *   需要播放或录音时再调用 audio_hal_open()。
 * 返回哪些值：
 *   - ESP_OK: 音频 HAL 初始化成功（或此前已初始化）
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未初始化
 *   - ESP_ERR_NO_MEM: GPIO / I2S 数据接口或 esp_codec_dev 设备创建失败
 *   - ESP_FAIL: I2C 控制接口创建失败或 ES8311 无应答
 *   - 其它: GPIO/I2S 初始化失败时返回底层错误码
 */
esp_err_t audio_hal_init(void);

/**
 * @brief 按指定采样率打开音频播放/录音通路
 *
 * @details
 * 传入参数：
 *   - sample_rate: [in] 采样率（Hz），必须大于 0
 * 做哪些处理：转发给 ES8311 驱动打开 codec；采样率变化时先关闭再重配
 *   I2S 时钟，功放由 codec 的 open/close 控制。重复以同一采样率调用是安全的。
 * 返回哪些值：
 *   - ESP_OK: 打开成功
 *   - ESP_ERR_INVALID_STATE: 音频 HAL 尚未初始化
 *   - ESP_ERR_INVALID_ARG: 采样率为 0
 *   - 其它: I2S 重配或 codec 打开失败时返回底层错误码
 */
esp_err_t audio_hal_open(uint32_t sample_rate);

/**
 * @brief 关闭音频播放/录音通路
 *
 * @details
 * 传入参数：无
 * 做哪些处理：关闭 codec、拉低功放并停止 I2S 通道。未打开时调用也返回 ESP_OK。
 * 返回哪些值：
 *   - ESP_OK: 关闭成功（或本来就未打开）
 *   - ESP_ERR_INVALID_STATE: 音频 HAL 尚未初始化
 *   - 其它: codec 关闭失败时返回底层错误码
 */
esp_err_t audio_hal_close(void);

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
bool audio_hal_is_ready(void);

/**
 * @brief 写入音频播放 PCM 数据
 *
 * @details
 * 传入参数：
 *   - data: [in] PCM 播放音频数据指针（16 bit 单声道）
 *   - len: [in] 数据字节长度
 *   - bytes_written: [out] 实际成功写入的字节数；失败时置 0，可为 NULL
 * 做哪些处理：调用 ES8311 驱动把数据写入 I2S TX DMA，只有整段写完才返回成功；
 *   不再像旧桩实现那样丢弃数据后假装成功。
 * 返回哪些值：
 *   - ESP_OK: 整段写入成功
 *   - ESP_ERR_INVALID_STATE: 音频 HAL 未初始化或 codec 未打开
 *   - ESP_ERR_INVALID_ARG: data 为 NULL、len 为 0 或超出单次上限
 *   - ESP_FAIL: I2S 写入失败或超时
 */
esp_err_t audio_hal_write(const void *data, size_t len, size_t *bytes_written);

/**
 * @brief 读取麦克风录音 PCM 数据
 *
 * @details
 * 传入参数：
 *   - dest: [out] 接收 PCM 数据的目标缓冲区
 *   - len: [in] 预备读取的字节长度
 *   - bytes_read: [out] 实际读取到的字节数；失败时置 0，可为 NULL
 * 做哪些处理：调用 ES8311 驱动从 I2S RX DMA 读取采样点。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_STATE: 音频 HAL 未初始化或 codec 未打开
 *   - ESP_ERR_INVALID_ARG: dest 为 NULL、len 为 0 或超出单次上限
 *   - ESP_FAIL: I2S 读取失败或超时
 */
esp_err_t audio_hal_read(void *dest, size_t len, size_t *bytes_read);

/**
 * @brief 设置播放音量
 *
 * @details
 * 传入参数：
 *   - volume: [in] 音量级别 (0 - 100)，大于 100 按 100 处理
 * 做哪些处理：保存音量；codec 已打开时通过 ES8311 驱动立即下发，
 *   未打开时留到下次 open 后应用。
 * 返回哪些值：
 *   - ESP_OK: 修改音量成功（已打开时表示也已下发）
 *   - 其它: 下发 codec 失败时返回底层错误码
 */
esp_err_t audio_hal_set_volume(uint8_t volume);

#ifdef __cplusplus
}
#endif

#endif // AUDIO_HAL_H
