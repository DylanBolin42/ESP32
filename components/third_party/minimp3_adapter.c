/**
 * @file minimp3_adapter.c
 * @brief minimp3 薄适配层实现
 *
 * @details
 * 这是**唯一**定义 `MINIMP3_IMPLEMENTATION` 的编译单元。第三方头文件本身
 * `components/third_party/minimp3/minimp3.h` 保持上游原样，不做任何修改。
 *
 * ESP32-S3 是 Xtensa 架构，没有 SSE / NEON，定义 `MINIMP3_NO_SIMD` 让
 * minimp3 走纯 C 路径，避免它尝试包含不存在的 SIMD 头。
 */

#include "minimp3_adapter.h"

#include <limits.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#include "minimp3.h"

static const char *TAG = "MINIMP3_ADPT";

struct minimp3_adapter {
    mp3dec_t dec;  /**< minimp3 解码器状态（约 6 KB） */
};

esp_err_t minimp3_adapter_create(minimp3_adapter_t **out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;

    /* mp3dec_t 只被解码任务读写，不进 DMA，放 PSRAM 释放内部 RAM。 */
    minimp3_adapter_t *adapter = (minimp3_adapter_t *)heap_caps_calloc(
        1, sizeof(minimp3_adapter_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (adapter == NULL) {
        ESP_LOGE(TAG, "解码器分配失败（%u 字节 PSRAM）",
                 (unsigned)sizeof(minimp3_adapter_t));
        return ESP_ERR_NO_MEM;
    }

    mp3dec_init(&adapter->dec);
    *out = adapter;
    return ESP_OK;
}

void minimp3_adapter_destroy(minimp3_adapter_t *adapter)
{
    if (adapter == NULL) {
        return;
    }
    heap_caps_free(adapter);
}

void minimp3_adapter_reset(minimp3_adapter_t *adapter)
{
    if (adapter == NULL) {
        return;
    }
    mp3dec_init(&adapter->dec);
}

esp_err_t minimp3_adapter_decode(minimp3_adapter_t *adapter,
                                 const uint8_t *data, size_t data_len,
                                 int16_t *pcm, size_t pcm_capacity_samples,
                                 minimp3_decode_result_t *result)
{
    if (adapter == NULL || data == NULL || pcm == NULL || result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pcm_capacity_samples < MINIMP3_ADAPTER_MAX_SAMPLES) {
        ESP_LOGE(TAG, "PCM 缓冲不足：%u < %u",
                 (unsigned)pcm_capacity_samples,
                 (unsigned)MINIMP3_ADAPTER_MAX_SAMPLES);
        return ESP_ERR_INVALID_SIZE;
    }
    if (data_len > (size_t)INT_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(result, 0, sizeof(*result));
    if (data_len == 0) {
        return ESP_OK;
    }

    mp3dec_frame_info_t info;
    memset(&info, 0, sizeof(info));

    int samples = mp3dec_decode_frame(&adapter->dec, data, (int)data_len,
                                      (mp3d_sample_t *)pcm, &info);

    result->samples = samples;
    result->channels = info.channels;
    result->sample_rate = info.hz;
    result->consumed = info.frame_bytes;
    return ESP_OK;
}
