/**
 * @file SecurityService.h
 * @brief 安全服务抽象接口
 * @details 负责 FIDO2, OpenPGP, TOTP, Secure Boot 等安全功能的抽象定义。
 *          底层通过适配器隔离 pico-fido2，通过事件总线与 UI 和硬件驱动解耦。
 */

#ifndef SECURITY_SERVICE_H
#define SECURITY_SERVICE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 安全确认请求数据载荷
 */
typedef struct {
    char prompt_msg[64];    /**< 显示给用户的交互确认提示词 */
    uint32_t timeout_ms;    /**< 用户确认超时时间 (ms) */
} security_confirm_req_t;

/**
 * @brief 初始化安全服务
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：注册对 EVENT_KEY_PRESSED 按键事件的监听，配置底层 pico-fido2 适配器桩。
 * 返回哪些值：
 *   - ESP_OK: 安全服务初始化成功
 */
esp_err_t security_init(void);

/**
 * @brief 发起人机安全二次确认请求
 * 
 * @details
 * 传入参数：
 *   - prompt_msg: [in] 显示给用户的安全提示信息
 *   - timeout_ms: [in] 确认超时时间 (毫秒)
 * 做哪些处理：发布 EVENT_SECURITY_CONFIRM 事件至 EventBus，等待按键完成确认。
 * 返回哪些值：
 *   - ESP_OK: 已成功发起安全确认请求
 */
esp_err_t security_confirm(const char *prompt_msg, uint32_t timeout_ms);

/**
 * @brief 数字签名摘要
 * 
 * @details
 * 传入参数：
 *   - challenge: [in] 待感应/签名的挑战随机数
 *   - challenge_len: [in] 挑战字节长度
 *   - sig_out: [out] 输出的签名缓冲区
 *   - sig_len: [in,out] 签名长度指针
 * 做哪些处理：调用内部底层安全模块导出密钥计算摘要签名。
 * 返回哪些值：
 *   - ESP_OK: 签名成功
 */
esp_err_t security_sign(const uint8_t *challenge, size_t challenge_len, uint8_t *sig_out, size_t *sig_len);

/**
 * @brief 重置抹除安全秘钥与凭据
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：重置 pico-fido 内部认证条目及安全区。
 * 返回哪些值：
 *   - ESP_OK: 成功重置
 */
esp_err_t security_reset(void);

#ifdef __cplusplus
}
#endif

#endif // SECURITY_SERVICE_H
