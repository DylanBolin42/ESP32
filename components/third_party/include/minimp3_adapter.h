/**
 * @file minimp3_adapter.h
 * @brief minimp3（CC0，单头文件 MP3 解码器）的薄适配层
 *
 * @details
 * 第三方源码放在 `components/third_party/minimp3/minimp3.h`，**保持原样不改**。
 * 本适配层负责两件事：
 *   1. 在 .c 里定义 `MINIMP3_IMPLEMENTATION`，避免实现被每个包含者重复展开；
 *   2. 把 minimp3 的 `mp3dec_t` 藏进不透明句柄，并放到 PSRAM 里（该结构
 *      ~6 KB，且只被解码任务访问，不参与 DMA）。
 *
 * 使用约定：
 *   - 一个 `minimp3_adapter_t` 同一时刻只能被**一个任务**使用；
 *   - `minimp3_adapter_decode()` 是纯帧级接口，本层不做文件 I/O、不做 ID3
 *     跳过，也不做声道转换——这些由调用方按播放格式决定；
 *   - 输出 PCM 是 16 bit 交错格式（单声道时即为单声道），调用方需要提供
 *     至少 `MINIMP3_ADAPTER_MAX_SAMPLES` 个 `int16_t` 的容量（2304）。
 */

#ifndef MINIMP3_ADAPTER_H
#define MINIMP3_ADAPTER_H

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 单帧最多可能输出的交错采样点数量（int16_t 个数）
 *
 * @details
 * MPEG1 Layer III 一帧最多 1152 个采样点/声道、双声道交错，即 2304。
 * 调用方按这个值分配 PCM 缓冲，就不会因声道数变化而溢出。
 */
#define MINIMP3_ADAPTER_MAX_SAMPLES (1152 * 2)

/**
 * @brief 解码器不透明句柄
 */
typedef struct minimp3_adapter minimp3_adapter_t;

/**
 * @brief 单帧解码结果
 */
typedef struct {
    int samples;      /**< 每声道采样点数；0 表示本次没有解出完整帧 */
    int channels;     /**< 声道数 1 或 2；未解出时为 0 */
    int sample_rate;  /**< 采样率（Hz）；未解出时为 0 */
    int consumed;     /**< 本次应从输入缓冲区头部丢弃的字节数；
                           0 表示缓冲区里还没有完整帧，需要更多数据 */
} minimp3_decode_result_t;

/**
 * @brief 创建一个 MP3 解码器实例
 *
 * @details
 * 传入参数：
 *   - out: [out] 成功时写入解码器句柄
 * 做哪些处理：在 PSRAM 里分配 `mp3dec_t` 并调用 mp3dec_init() 初始化。
 * 返回哪些值：
 *   - ESP_OK: 创建成功
 *   - ESP_ERR_INVALID_ARG: out 为空
 *   - ESP_ERR_NO_MEM: PSRAM 分配失败
 */
esp_err_t minimp3_adapter_create(minimp3_adapter_t **out);

/**
 * @brief 销毁解码器实例
 *
 * @details
 * 传入参数：
 *   - adapter: [in] 解码器句柄，可为 NULL（此时直接返回）
 * 做哪些处理：释放 PSRAM。
 * 返回哪些值：无
 */
void minimp3_adapter_destroy(minimp3_adapter_t *adapter);

/**
 * @brief 复位解码器状态
 *
 * @details
 * 传入参数：
 *   - adapter: [in] 解码器句柄
 * 做哪些处理：清空帧间重叠与比特池状态，切换到新文件或解码出错后调用。
 * 返回哪些值：无
 */
void minimp3_adapter_reset(minimp3_adapter_t *adapter);

/**
 * @brief 尝试从一段 MP3 字节流里解出一帧
 *
 * @details
 * 传入参数：
 *   - adapter: [in] 解码器句柄
 *   - data: [in] MP3 字节流起点
 *   - data_len: [in] 可用字节数
 *   - pcm: [out] PCM 输出缓冲（16 bit，交错）
 *   - pcm_capacity_samples: [in] 输出缓冲可容纳的 int16_t 个数，
 *                              必须 ≥ MINIMP3_ADAPTER_MAX_SAMPLES（2304）
 *   - result: [out] 本帧信息与应消费的输入字节数
 * 做哪些处理：调用 mp3dec_decode_frame()。帧前的垃圾字节会体现在
 *            `result->consumed` 里；`samples == 0 && consumed == 0` 表示
 *            缓冲里还没有完整帧，调用方应读入更多数据。
 * 返回哪些值：
 *   - ESP_OK: 调用完成（是否解出帧看 result->samples）
 *   - ESP_ERR_INVALID_ARG: 句柄或参数无效
 *   - ESP_ERR_INVALID_SIZE: 输出缓冲小于单帧上限
 */
esp_err_t minimp3_adapter_decode(minimp3_adapter_t *adapter,
                                 const uint8_t *data, size_t data_len,
                                 int16_t *pcm, size_t pcm_capacity_samples,
                                 minimp3_decode_result_t *result);

#ifdef __cplusplus
}
#endif

#endif // MINIMP3_ADAPTER_H
