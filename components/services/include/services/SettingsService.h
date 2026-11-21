/**
 * @file SettingsService.h
 * @brief 系统配置参数存储服务
 * @details 基于 NVS（命名空间 "settings"）持久化少量键值对。
 *          字符串用 nvs_set_str/nvs_get_str，字节配置用 nvs_set_u8/nvs_get_u8。
 */

#ifndef SETTINGS_SERVICE_H
#define SETTINGS_SERVICE_H

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化设置存储服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 nvs_flash_init()，然后以读写方式打开 "settings"
 *            命名空间确认可用。若 NVS 返回 ESP_ERR_NVS_NO_FREE_PAGES 或
 *            ESP_ERR_NVS_NEW_VERSION_FOUND，**只记录错误并返回失败**。
 *            绝不调用 nvs_flash_erase()：NVS 里还有由 eFuse 派生的凭据
 *            相关状态，擦掉会静默毁掉设备身份。
 * 返回哪些值：
 *   - ESP_OK: 设置存储可用
 *   - ESP_ERR_NVS_NO_FREE_PAGES / ESP_ERR_NVS_NEW_VERSION_FOUND: 分区需要
 *     人工处理，本服务拒绝自动擦除
 *   - 其它: NVS 初始化或命名空间打开失败的错误码
 */
esp_err_t settings_service_init(void);

/**
 * @brief 读取一个字符串设置
 *
 * @details
 * 传入参数：
 *   - key: [in] 键名
 *   - out_buf: [out] 输出缓冲（NUL 结尾）
 *   - buf_len: [in] 输出缓冲字节数
 * 做哪些处理：nvs_get_str() 读取并保证 NUL 结尾。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_NOT_FOUND: 键不存在
 *   - ESP_ERR_INVALID_ARG: 参数为空或 buf_len 为 0
 *   - ESP_ERR_NVS_INVALID_LENGTH: 输出缓冲太小
 *   - ESP_ERR_INVALID_STATE: 服务尚未成功初始化
 *   - 其它: NVS 返回的错误码
 */
esp_err_t settings_service_get_string(const char *key, char *out_buf, size_t buf_len);

/**
 * @brief 写入一个字符串设置并提交
 *
 * @details
 * 传入参数：
 *   - key: [in] 键名
 *   - value: [in] NUL 结尾的字符串
 * 做哪些处理：nvs_set_str() 后立即 nvs_commit()。
 * 返回哪些值：
 *   - ESP_OK: 写入并提交成功
 *   - ESP_ERR_INVALID_ARG: key 或 value 为空
 *   - ESP_ERR_INVALID_STATE: 服务尚未成功初始化
 *   - 其它: NVS 返回的错误码
 */
esp_err_t settings_service_set_string(const char *key, const char *value);

/**
 * @brief 读取一个 u8 设置
 *
 * @details
 * 传入参数：
 *   - key: [in] 键名
 *   - out: [out] 读到的值；键不存在时写入 default_value
 *   - default_value: [in] 键不存在时使用的默认值
 * 做哪些处理：nvs_get_u8() 读取；键不存在时输出默认值并视为成功。
 * 返回哪些值：
 *   - ESP_OK: 读到值，或键不存在而使用了默认值
 *   - ESP_ERR_INVALID_ARG: key 或 out 为空
 *   - ESP_ERR_INVALID_STATE: 服务尚未成功初始化（out 仍会被写入默认值）
 *   - 其它: NVS 返回的错误码
 */
esp_err_t settings_service_get_u8(const char *key, uint8_t *out, uint8_t default_value);

/**
 * @brief 写入一个 u8 设置并提交
 *
 * @details
 * 传入参数：
 *   - key: [in] 键名
 *   - value: [in] 要保存的值
 * 做哪些处理：nvs_set_u8() 后立即 nvs_commit()。
 * 返回哪些值：
 *   - ESP_OK: 写入并提交成功
 *   - ESP_ERR_INVALID_ARG: key 为空
 *   - ESP_ERR_INVALID_STATE: 服务尚未成功初始化
 *   - 其它: NVS 返回的错误码
 */
esp_err_t settings_service_set_u8(const char *key, uint8_t value);

#ifdef __cplusplus
}
#endif

#endif // SETTINGS_SERVICE_H
