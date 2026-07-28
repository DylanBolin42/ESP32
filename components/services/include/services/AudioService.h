/**
 * @file AudioService.h
 * @brief 音频管理服务接口
 */

#ifndef AUDIO_SERVICE_H
#define AUDIO_SERVICE_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t audio_service_init(void);
esp_err_t audio_service_play_sound(const char *sound_id);

#ifdef __cplusplus
}
#endif

#endif // AUDIO_SERVICE_H
