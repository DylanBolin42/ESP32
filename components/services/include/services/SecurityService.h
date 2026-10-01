/**
 * @file SecurityService.h
 * @brief 安全服务抽象接口 (Phase 5 扩充版)
 * @details 负责 FIDO2, OpenPGP, TOTP, Secure Boot 等安全功能的抽象定义。
 *          底层通过 pico_fido_adapter 适配器隔离 pico-fido2，
 *          通过 EventBus 与 UI (UIService) 和硬件按键驱动 (Button HAL) 完全解耦。
 */

#ifndef SECURITY_SERVICE_H
#define SECURITY_SERVICE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "esp_err.h"
#include "pico_fido_adapter.h"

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
 * 做哪些处理：注册对 EVENT_KEY_PRESSED 按键事件的监听，初始化 pico_fido_adapter。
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
 * @brief FIDO2 凭据生成 (Make Credential) 综合安全接口
 *
 * @details
 * 传入参数：
 *   - rp_id: [in] Relying Party 域名标识（如 "github.com"）
 *   - user_id: [in] 用户标识字节数组
 *   - user_id_len: [in] 用户标识长度
 *   - challenge: [in] 32 字节 Challenge
 *   - out_cred: [out] 凭据输出接收缓冲区指针
 * 做哪些处理：
 *   1. 触发 EVENT_SECURITY_CONFIRM 广播，提示用户按键确认
 *   2. 人机确认通过后，调用 pico_fido_adapter_make_credential 生成凭据
 *   3. 凭据被加密存储于 storage_hal 中
 * 返回哪些值：
 *   - ESP_OK: 凭据创建成功
 *   - ESP_ERR_NOT_FINISHED: 等待人机按键确认中或已超时
 */
esp_err_t security_fido2_make_credential(const char *rp_id,
                                          const uint8_t *user_id, size_t user_id_len,
                                          const uint8_t challenge[FIDO2_CHALLENGE_MAX_LEN],
                                          fido2_credential_t *out_cred);

/**
 * @brief FIDO2 身份断言签名 (Get Assertion) 综合安全接口
 *
 * @details
 * 传入参数：
 *   - rp_id: [in] Relying Party 域名标识
 *   - cred_id: [in] 凭据 ID
 *   - cred_id_len: [in] 凭据 ID 长度
 *   - client_data_hash: [in] 32 字节 Client Data Hash
 *   - out_assertion: [out] 签名断言结果输出指针
 * 做哪些处理：
 *   1. 触发 EVENT_SECURITY_CONFIRM 广播，请求用户点击物理键授权
 *   2. 授权通过后，调用 pico_fido_adapter_get_assertion 计算断言与 ECDSA 签名
 * 返回哪些值：
 *   - ESP_OK: 凭据验证与签名成功
 *   - ESP_ERR_TIMEOUT: 用户未按键或已超时
 */
esp_err_t security_fido2_get_assertion(const char *rp_id,
                                        const uint8_t *cred_id, size_t cred_id_len,
                                        const uint8_t client_data_hash[FIDO2_CHALLENGE_MAX_LEN],
                                        fido2_assertion_t *out_assertion);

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
