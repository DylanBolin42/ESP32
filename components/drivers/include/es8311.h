/**
 * @file es8311.h
 * @brief ES8311 音频 Codec 芯片驱动头文件
 */

#ifndef ES8311_H
#define ES8311_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 ES8311 Codec 芯片
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：通过 I2C 设置 ES8311 内部 Clock 生成器、DAC 增益、ADC 麦克风偏置及 PA 使能引脚。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 *   - ESP_ERR_NOT_FOUND: 器件不存在
 */
esp_err_t es8311_init(void);

/**
 * @brief 设置播放音量级别
 * 
 * @details
 * 传入参数：
 *   - volume: [in] 音量级别 (0 - 100)
 * 做哪些处理：计算对应的 DAC 衰减增益并写入 0x32 寄存器。
 * 返回哪些值：
 *   - ESP_OK: 设置成功
 */
esp_err_t es8311_set_voice_volume(uint8_t volume);

/**
 * @brief 控制外部功放 PA 开关
 * 
 * @details
 * 传入参数：
 *   - enable: [in] 是否开启功放
 * 做哪些处理：拉高或拉低 GPIO 46 (PA_EN) 引脚。
 * 返回哪些值：
 *   - ESP_OK: 控制成功
 */
esp_err_t es8311_set_pa_enable(bool enable);

#ifdef __cplusplus
}
#endif

#endif // ES8311_H
