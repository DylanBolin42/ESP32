/**
 * @file AIService.h
 * @brief AI Client 服务接口
 * @details ESP32 不负责云端模型推理，仅作为端侧打通 HTTP / WebSocket 流式音频与屏幕交互。
 */

#ifndef AI_SERVICE_H
#define AI_SERVICE_H

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t ai_service_init(void);
esp_err_t ai_service_send_audio_stream(const void *pcm_data, size_t len);
esp_err_t ai_service_cancel_request(void);

#ifdef __cplusplus
}
#endif

#endif // AI_SERVICE_H
