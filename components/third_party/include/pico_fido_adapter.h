/**
 * @file pico_fido_adapter.h
 * @brief pico-fido2 C++ 模块适配器头文件
 * @details 负责隔离 pico-fido2/CTAP2 密码学库实现细节。
 *          为 SecurityService 提供统一的 FIDO2 凭据生成与断言签名抽象接口。
 *          上层应用与服务层禁止包含 pico-fido2 原生头文件。
 */

#ifndef PICO_FIDO_ADAPTER_H
#define PICO_FIDO_ADAPTER_H

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define FIDO2_CREDENTIAL_ID_MAX_LEN  64
#define FIDO2_PUBLIC_KEY_MAX_LEN     65  /* Uncompressed EC point P-256 */
#define FIDO2_SIGNATURE_MAX_LEN      72  /* ASN.1 DER encoded ECDSA signature */
#define FIDO2_CHALLENGE_MAX_LEN       32

/**
 * @brief FIDO2 凭据结构体
 */
typedef struct {
    uint8_t  credential_id[FIDO2_CREDENTIAL_ID_MAX_LEN];  /**< 凭据 ID */
    size_t   credential_id_len;                           /**< 凭据 ID 长度 */
    uint8_t  public_key[FIDO2_PUBLIC_KEY_MAX_LEN];        /**< 公钥 (P-256) */
    size_t   public_key_len;                              /**< 公钥长度 */
    uint32_t sign_counter;                                /**< 签名计数器 */
} fido2_credential_t;

/**
 * @brief FIDO2 断言/认证结果结构体
 */
typedef struct {
    uint8_t  signature[FIDO2_SIGNATURE_MAX_LEN];         /**< ECDSA 签名 */
    size_t   signature_len;                               /**< 签名长度 */
    uint32_t sign_counter;                                /**< 更新后的签名计数 */
    uint8_t  authenticator_data[37];                      /**< Authenticator Data 字节数组 */
} fido2_assertion_t;

/**
 * @brief 初始化 pico-fido2 密码学适配层
 *
 * @details
 * 传入参数：无
 * 做哪些处理：初始化 mbedtls/ECC 密码学引擎环境，配置 HMAC 密钥种子。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t pico_fido_adapter_init(void);

/**
 * @brief 生成新的 FIDO2 凭据 (MakeCredential)
 *
 * @details
 * 传入参数：
 *   - rp_id: [in] Relying Party 域名标识（如 "example.com"）
 *   - user_id: [in] 用户标识字节数组
 *   - user_id_len: [in] 用户标识长度
 *   - challenge: [in] 32字节 Challenge 哈希
 *   - out_cred: [out] 生成的凭据结果接收指针
 * 做哪些处理：生成 ECC P-256 密钥对，使用 Master Key 导出 Handle 并保存凭据句柄。
 * 返回哪些值：
 *   - ESP_OK: 凭据创建成功
 *   - ESP_ERR_INVALID_ARG: 参数为空
 */
esp_err_t pico_fido_adapter_make_credential(const char *rp_id,
                                             const uint8_t *user_id, size_t user_id_len,
                                             const uint8_t challenge[FIDO2_CHALLENGE_MAX_LEN],
                                             fido2_credential_t *out_cred);

/**
 * @brief 验证并执行 FIDO2 身份断言签名 (GetAssertion)
 *
 * @details
 * 传入参数：
 *   - rp_id: [in] Relying Party 域名标识
 *   - cred_id: [in] 申请验证的凭据 ID
 *   - cred_id_len: [in] 凭据 ID 长度
 *   - client_data_hash: [in] 32字节 Client Data Hash
 *   - out_assertion: [out] 导出断言签名结果结构体指针
 * 做哪些处理：寻找对应密钥，自增 sign_counter，使用私钥对 AuthData+Hash 签名。
 * 返回哪些值：
 *   - ESP_OK: 签名认证成功
 *   - ESP_ERR_NOT_FOUND: 凭据未找到
 */
esp_err_t pico_fido_adapter_get_assertion(const char *rp_id,
                                           const uint8_t *cred_id, size_t cred_id_len,
                                           const uint8_t client_data_hash[FIDO2_CHALLENGE_MAX_LEN],
                                           fido2_assertion_t *out_assertion);

#ifdef __cplusplus
}
#endif

#endif // PICO_FIDO_ADAPTER_H
