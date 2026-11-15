/**
 * @file sdcard.h
 * @brief microSD 卡驱动接口（1-bit SDMMC + FATFS）
 *
 * @details
 * 板上 microSD 走 SDMMC 外设而不是 SPI：CMD=GPIO1、CLK=GPIO2、D0=GPIO3，
 * 没有独立的卡检测脚，也没有片选线。驱动只挂载文件系统，不负责格式化。
 */

#ifndef SDCARD_H
#define SDCARD_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 挂载 microSD 卡并把 FATFS 注册到挂载点
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   - 按 1-bit SDMMC 配置主机与插槽（板上只接了 D0，其余数据脚为 NC）；
 *   - 调用 esp_vfs_fat_sdmmc_mount() 把卡挂到 BOARD_SD_MOUNT_POINT；
 *   - format_if_mount_failed 固定为 false，挂载失败时绝不格式化用户卡；
 *   - 重复调用是幂等的（已挂载时直接返回 ESP_OK），方便上层“确保已挂载”。
 * 返回哪些值：
 *   - ESP_OK: 挂载成功，或此前已经挂载
 *   - ESP_ERR_TIMEOUT / ESP_FAIL 等: 无卡、卡不可读或文件系统无法识别
 *                                 （具体错误码来自 SDMMC/FATFS 底层）
 */
esp_err_t sdcard_mount(void);

/**
 * @brief 卸载 microSD 卡并释放 SDMMC 资源
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 esp_vfs_fat_sdcard_unmount() 注销 FATFS 与 VFS，成功后清空内部卡句柄。
 *             未挂载时直接返回 ESP_OK（幂等）。
 * 返回哪些值：
 *   - ESP_OK: 卸载成功，或此前本来就没有挂载
 *   - 其它: 卸载失败；此时保留卡句柄，调用方可以重试
 */
esp_err_t sdcard_unmount(void);

/**
 * @brief 查询 SD 卡当前是否已挂载
 *
 * @details
 * 传入参数：无
 * 做哪些处理：检查内部卡句柄是否有效。
 * 返回哪些值：
 *   - true: 已挂载且句柄有效
 *   - false: 未挂载或挂载失败
 */
bool sdcard_is_mounted(void);

/**
 * @brief 获取 SD 卡 FATFS 挂载点
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回板级配置里的挂载路径常量。
 * 返回哪些值：
 *   - 非空: 挂载点字符串（静态常量，调用方不得释放）
 */
const char *sdcard_mount_point(void);

#ifdef __cplusplus
}
#endif

#endif // SDCARD_H
