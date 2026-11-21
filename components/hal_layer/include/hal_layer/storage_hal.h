/**
 * @file storage_hal.h
 * @brief 存储底层硬件抽象接口（microSD / FATFS）
 *
 * @details
 * 当前实现覆盖板载 microSD：1-bit SDMMC + FATFS，挂载点与引脚来自 board_config.h。
 * 没有插卡是正常状态，HAL 初始化不会因此失败。
 */

#ifndef STORAGE_HAL_H
#define STORAGE_HAL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化存储 HAL 驱动
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转调 sdcard_mount() 挂载 microSD 卡上的 FATFS。
 *             本机主职责是 FIDO2 认证器，**没有插卡是正常状态**：
 *             挂载失败只打一条警告，仍返回 ESP_OK，不阻止后续启动流程。
 * 返回哪些值：
 *   - ESP_OK: 初始化完成（无论 SD 卡是否可用）
 */
esp_err_t storage_hal_init(void);

/**
 * @brief 挂载 microSD 卡
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转调 sdcard_mount()。已挂载时幂等返回成功。
 * 返回哪些值：
 *   - ESP_OK: 挂载成功，或此前已经挂载
 *   - 其它: SDMMC/FATFS 挂载失败（无卡时常见超时或失败）
 */
esp_err_t storage_hal_mount(void);

/**
 * @brief 卸载 microSD 卡
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转调 sdcard_unmount()，注销 FATFS 与 VFS 并释放 SDMMC 资源。
 * 返回哪些值：
 *   - ESP_OK: 卸载成功，或此前本来就没有挂载
 *   - 其它: 卸载失败，卡句柄保留以便重试
 */
esp_err_t storage_hal_unmount(void);

/**
 * @brief 查询存储（microSD）当前是否可用
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转调 sdcard_is_mounted()。
 * 返回哪些值：
 *   - true: SD 卡已挂载，可以走标准文件 API
 *   - false: 未挂载；上层应提示“未检测到 SD 卡”，而不是把它当成致命错误
 */
bool storage_hal_is_ready(void);

/**
 * @brief 获取 SD 卡 FATFS 挂载点
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转调 sdcard_mount_point()。
 * 返回哪些值：
 *   - 非空: 挂载点字符串（静态常量，调用方不得释放）
 */
const char *storage_hal_mount_point(void);

#ifdef __cplusplus
}
#endif

#endif // STORAGE_HAL_H
