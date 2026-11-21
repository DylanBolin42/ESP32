/**
 * @file es8311.h
 * @brief ES8311 音频 Codec 芯片驱动头文件
 * @details 播放/录音通路基于 esp_codec_dev 托管组件：I2S 时钟分频、采样率、
 *          DAC/ADC 增益与外部功放使能均由该组件负责，驱动不手写寄存器序列。
 */

#ifndef ES8311_H
#define ES8311_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 ES8311 音频通路
 *
 * @details
 * 传入参数：无
 * 做哪些处理：检查板级 I2C 总线，建立全双工 I2S 通道（TX 播放 / RX 录音），
 *   创建 esp_codec_dev 的 GPIO、I2C 控制、I2S 数据与 ES8311 codec 设备。
 *   本函数**不会打开 codec**，因此不会使能外部功放，开机时不会产生爆音；
 *   真正出音前需要调用 es8311_open()。重复调用是安全的，已初始化时直接返回 ESP_OK。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功（或此前已初始化）
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未初始化
 *   - ESP_ERR_NO_MEM: GPIO / I2S 数据接口或 esp_codec_dev 设备创建失败
 *   - ESP_FAIL: I2C 控制接口创建失败或 ES8311 无应答
 *   - 其它: I2S 通道创建/初始化或 GPIO 配置失败时原样返回底层错误码
 */
esp_err_t es8311_init(void);

/**
 * @brief 按指定采样率打开 ES8311 播放/录音通路
 *
 * @details
 * 传入参数：
 *   - sample_rate: [in] 采样率（Hz），必须大于 0
 * 做哪些处理：已按同一采样率打开时直接返回。若采样率不同，先关闭 codec
 *   （同时拉低功放），停止并重配 TX/RX I2S 时钟后再重新使能，最后按
 *   16 bit / 单声道打开 codec 并恢复当前音量。功放使能由 esp_codec_dev
 *   的 pa_pin 在 open/close 时控制。
 * 返回哪些值：
 *   - ESP_OK: 打开成功
 *   - ESP_ERR_INVALID_STATE: 驱动尚未初始化
 *   - ESP_ERR_INVALID_ARG: 采样率为 0
 *   - 其它: I2S 重配或 codec 打开失败时返回底层错误码
 */
esp_err_t es8311_open(uint32_t sample_rate);

/**
 * @brief 关闭 ES8311 播放/录音通路
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 esp_codec_dev_close()，由它禁用 codec、拉低功放并停止
 *   I2S 通道。未打开时调用也返回 ESP_OK。
 * 返回哪些值：
 *   - ESP_OK: 关闭成功（或本来就未打开）
 *   - ESP_ERR_INVALID_STATE: 驱动尚未初始化
 *   - 其它: codec 关闭失败时返回底层错误码
 */
esp_err_t es8311_close(void);

/**
 * @brief 写入播放 PCM 数据
 *
 * @details
 * 传入参数：
 *   - data: [in] PCM 数据指针（16 bit 单声道）
 *   - len: [in] 数据字节长度
 *   - bytes_written: [out] 实际写入的字节数；失败时置 0，可为 NULL
 * 做哪些处理：数据交给 esp_codec_dev 写入 I2S TX DMA。只有整段数据写完
 *   （esp_codec_dev_write 返回 ESP_CODEC_DEV_OK）才算成功。
 * 返回哪些值：
 *   - ESP_OK: 整段写入成功
 *   - ESP_ERR_INVALID_STATE: 驱动未初始化或 codec 未打开
 *   - ESP_ERR_INVALID_ARG: data 为 NULL、len 为 0 或超出 int 范围
 *   - 其它: I2S 写入失败/超时，返回底层错误码（通常为 ESP_FAIL）
 */
esp_err_t es8311_write(const void *data, size_t len, size_t *bytes_written);

/**
 * @brief 读取录音 PCM 数据
 *
 * @details
 * 传入参数：
 *   - dest: [out] 接收 PCM 数据的缓冲区
 *   - len: [in] 期望读取的字节长度
 *   - bytes_read: [out] 实际读取的字节数；失败时置 0，可为 NULL
 * 做哪些处理：从 esp_codec_dev 的 I2S RX 通路读取数据。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_STATE: 驱动未初始化或 codec 未打开
 *   - ESP_ERR_INVALID_ARG: dest 为 NULL、len 为 0 或超出 int 范围
 *   - 其它: I2S 读取失败/超时，返回底层错误码（通常为 ESP_FAIL）
 */
esp_err_t es8311_read(void *dest, size_t len, size_t *bytes_read);

/**
 * @brief 设置播放音量级别
 *
 * @details
 * 传入参数：
 *   - volume: [in] 音量级别 (0 - 100)，大于 100 按 100 处理
 * 做哪些处理：保存音量；codec 已打开时通过 esp_codec_dev_set_out_vol()
 *   立即下发，未打开时留到 es8311_open() 后应用。
 * 返回哪些值：
 *   - ESP_OK: 保存成功（已打开时表示也已下发）
 *   - 其它: 下发 codec 失败时返回底层错误码
 */
esp_err_t es8311_set_voice_volume(uint8_t volume);

/**
 * @brief 手动控制外部功放 PA 开关（仅限 codec 未打开时兜底）
 *
 * @details
 * 传入参数：
 *   - enable: [in] 是否开启功放
 * 做哪些处理：直接拉高或拉低 PA_EN 引脚。正常播放路径中功放由
 *   esp_codec_dev 的 pa_pin 随 open/close 自动控制，不应调用本函数；
 *   codec 已打开时调用会返回 ESP_ERR_INVALID_STATE，避免两处同时改同一引脚。
 * 返回哪些值：
 *   - ESP_OK: 控制成功
 *   - ESP_ERR_INVALID_STATE: codec 已打开，功放由 esp_codec_dev 接管
 *   - 其它: GPIO 置位失败时返回底层错误码
 */
esp_err_t es8311_set_pa_enable(bool enable);

/**
 * @brief 查询 ES8311 驱动是否已初始化
 *
 * @details
 * 传入参数：无
 * 做哪些处理：检查内部 codec 设备句柄是否存在。
 * 返回哪些值：
 *   - true: 已初始化（不表示 codec 已打开）
 *   - false: 尚未初始化
 */
bool es8311_is_ready(void);

#ifdef __cplusplus
}
#endif

#endif // ES8311_H
