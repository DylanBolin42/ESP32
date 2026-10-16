/**
 * @file audio_hal.h
 * @brief 音频 Codec (ES8311)、麦克风与扬声器抽象层接口
 */

#ifndef AUDIO_HAL_H
#define AUDIO_HAL_H

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化音频硬件抽象层
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：配置 I2S 总线，初始化 ES8311 Codec 芯片及 PA 功放引脚。
 * 返回哪些值：
 *   - ESP_OK: 音频 HAL 初始化成功
 *   - ESP_FAIL: I2C/I2S 初始化失败
 */
esp_err_t audio_hal_init(void);

/**
 * @brief 写入音频播放 PCM 数据
 * 
 * @details
 * 传入参数：
 *   - data: [in] PCM 播放音频数据指针
 *   - len: [in] 数据字节长度
 *   - bytes_written: [out] 实际成功写入 I2S DMA 缓冲区的字节数
 * 做哪些处理：向 I2S 输出 DMA 传输 PCM 采样点。
 * 返回哪些值：
 *   - ESP_OK: 写入成功
 *   - ESP_ERR_TIMEOUT: 写入超时
 */
esp_err_t audio_hal_write(const void *data, size_t len, size_t *bytes_written);

/**
 * @brief 读取麦克风录音 PCM 数据
 * 
 * @details
 * 传入参数：
 *   - dest: [out] 接收 PCM 数据的目标缓冲区
 *   - len: [in] 预备读取的字节长度
 *   - bytes_read: [out] 实际读取到的字节数
 * 做哪些处理：从 I2S 输入 DMA 接收采样点。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_TIMEOUT: 读取超时
 */
esp_err_t audio_hal_read(void *dest, size_t len, size_t *bytes_read);

/**
 * @brief 设置播放音量
 * 
 * @details
 * 传入参数：
 *   - volume: [in] 音量级别 (0 - 100)
 * 做哪些处理：配置 ES8311 内部 DAC 增益寄存器。
 * 返回哪些值：
 *   - ESP_OK: 修改音量成功
 */
esp_err_t audio_hal_set_volume(uint8_t volume);

#ifdef __cplusplus
}
#endif

#endif // AUDIO_HAL_H
