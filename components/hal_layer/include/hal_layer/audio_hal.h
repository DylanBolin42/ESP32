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
 *   需要播放或录音时再调用 audio_hal_acquire()。
 * 返回哪些值：
 *   - ESP_OK: 音频 HAL 初始化成功（或此前已初始化）
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未初始化
 *   - ESP_ERR_NO_MEM: GPIO / I2S 数据接口或 esp_codec_dev 设备创建失败
 *   - ESP_FAIL: I2C 控制接口创建失败或 ES8311 无应答
 *   - 其它: GPIO/I2S 初始化失败时返回底层错误码
 */
esp_err_t audio_hal_init(void);

/**
 * @brief 申请独占/共享使用音频通路（带租约，必须与 audio_hal_release 配对）
 *
 * @details
 * 设备上同时存在两个音频使用方：音乐播放器与闹钟响铃。裸的 open/close 会让
 * 先结束的一方把另一方正在使用的 codec 关掉（闹钟响 3 秒后 close，音乐就哑了）。
 * 因此打开通路必须走租约：
 *
 *   - 没有使用方时：按 sample_rate 打开 codec，登记 owner；
 *   - 已有使用方且采样率相同：共享同一条通路，引用计数 +1；
 *   - 已有使用方但采样率不同：返回 ESP_ERR_INVALID_STATE（忙），
 *     调用方应降级（闹钟跳过响铃、播放器暂不开始），而不是抢占；
 *   - 同一个 owner 重复申请：引用计数 +1；若它是唯一使用方，允许改变采样率
 *     （关闭后按新采样率重开）。
 *
 * 传入参数：
 *   - owner: [in] 使用方标识（如 "music" / "alarm"），按字符串比较，必须非空
 *   - sample_rate: [in] 采样率（Hz），必须大于 0
 * 返回哪些值：
 *   - ESP_OK: 已持有通路（调用方随后可以 write/read）
 *   - ESP_ERR_INVALID_ARG: owner 为空或采样率为 0
 *   - ESP_ERR_INVALID_STATE: HAL 未初始化，或通路被采样率不同的使用方占用
 *   - 其它: codec 打开失败的底层错误码
 * @note 可从任意任务调用；本函数内部加锁。
 */
esp_err_t audio_hal_acquire(const char *owner, uint32_t sample_rate);

/**
 * @brief 归还音频通路租约
 *
 * @details
 * 传入参数：
 *   - owner: [in] 申请时使用的标识
 * 做哪些处理：引用计数 -1；计数归零且没有其它使用方时关闭 codec 并拉低功放。
 *            计数未归零时保持通路打开，另一方的播放不受影响。
 * 返回哪些值：
 *   - ESP_OK: 已归还
 *   - ESP_ERR_INVALID_ARG: owner 为空
 *   - ESP_ERR_NOT_FOUND: 该 owner 并未持有租约
 *   - 其它: 关闭 codec 失败时的底层错误码（租约仍已释放）
 * @note 可从任意任务调用；本函数内部加锁。
 */
esp_err_t audio_hal_release(const char *owner);

/**
 * @brief 查询当前是否有使用方持有音频通路
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读取引用计数，不访问硬件。
 * 返回哪些值：
 *   - true: 至少一个使用方持有租约（codec 已打开）
 *   - false: 没有使用方（codec 已关闭）
 */
bool audio_hal_is_open(void);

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
