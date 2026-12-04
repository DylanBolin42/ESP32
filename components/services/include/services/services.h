/**
 * @file services.h
 * @brief 系统所有 Service 的汇总头文件
 */

#ifndef SERVICES_H
#define SERVICES_H

#include "esp_err.h"
#include "services/DisplayService.h"
#include "services/AudioService.h"
#include "services/BatteryService.h"
#include "services/RTCService.h"
#include "services/ImuService.h"
#include "services/NetworkService.h"
#include "services/USBService.h"
#include "services/NotificationService.h"
#include "services/SettingsService.h"
#include "services/DeviceService.h"
#include "services/BleService.h"
#include "services/ButtonService.h"
#include "services/TimerService.h"
#include "services/MusicService.h"
#include "services/ui_input.h"
#include "services/OTAService.h"
#include "services/UIService.h"
#include "services/PowerService.h"
#include "services/AIService.h"
#include "services/LinuxMonitorService.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 全局初始化所有系统级服务
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：按依赖顺序初始化各个服务（Network, Storage, Display, Security, UI 等）。
 * 返回哪些值：
 *   - ESP_OK: 全局服务初始化成功
 *   - ESP_FAIL: 某个服务初始化失败
 */
esp_err_t services_init_all(void);

#ifdef __cplusplus
}
#endif

#endif // SERVICES_H
