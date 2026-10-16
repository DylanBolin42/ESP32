/**
 * @file ctap2_credential.h
 * @brief 无状态凭据 ID 的封装与解封
 * @details
 * 本认证器不保存任何凭据数据库（GetInfo 里 rk=false）。相反，它把凭据私钥
 * **加密后放进凭据 ID 本身**交给平台保管，下次断言时再解出来：
 *
 *     credID = IV(12) || AES-256-GCM(MKEK, 版本(1) || 私钥(32) || rpIdHash(32)) || Tag(16)
 *
 * 等式右边一共 93 字节。这样做的取舍：
 *
 *   - 不需要凭据存储分区，也不存在"存储被读空"这种攻击面；
 *   - 设备上没有可枚举的凭据，注册信息全在平台一侧；
 *   - 代价是 signCount 恒为 0。原因不是偷懒：签名计数器要跨断言递增，就必须
 *     在设备上持久化，而这个设计恰恰没有持久化的地方——凭据 ID 由平台原样
 *     保存，认证器无法在断言时改写它。WebAuthn 明确允许签名计数器恒为 0
 *     （视作"该认证器不维护计数器"），依赖计数器检测克隆的中继方会看到 0。
 *     若将来需要真实计数器，必须引入持久化存储，届时此格式需并行升级，
 *     因此明文首字节保留了版本号。
 *
 * rpIdHash 一并封进密文，使得断言时无需平台提供 rpId 就能校验"这个凭据
 * 确实是签发给该 rp 的"，也让凭据 ID 无法被跨站点挪用到另一个 rp 上。
 */

#ifndef CTAP2_CREDENTIAL_H
#define CTAP2_CREDENTIAL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "ctap2_crypto.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 凭据 ID 明文格式的版本号，占明文首字节，便于日后换格式而不误读旧凭据 */
#define CTAP2_CRED_VERSION 0x01

/** 明文长度：版本(1) + 私钥(32) + rpIdHash(32) */
#define CTAP2_CRED_PLAINTEXT_LEN (1 + CTAP2_P256_SCALAR_LEN + CTAP2_SHA256_LEN)

/** 凭据 ID 总长度：IV + 密文 + 标签 */
#define CTAP2_CRED_ID_LEN \
    (CTAP2_GCM_IV_LEN + CTAP2_CRED_PLAINTEXT_LEN + CTAP2_GCM_TAG_LEN)

/**
 * @brief 生成一个凭据 ID
 *
 * @details
 * 传入参数：
 *   - mkek: [in] 32 字节主密钥（KEK），来自设备主密钥存储
 *   - priv: [in] 32 字节凭据私钥标量
 *   - rp_id_hash: [in] 32 字节 rp.id 的 SHA-256
 *   - out: [out] 93 字节凭据 ID 输出
 * 做哪些处理：
 *   1. 取 12 字节随机 IV（每次不同，故同一私钥也不会产出相同密文）
 *   2. 按 版本 || 私钥 || rpIdHash 组装明文
 *   3. AES-256-GCM 加密并附 16 字节标签
 *   4. 按 IV || 密文 || 标签顺序写出
 * 返回哪些值：
 *   - true: 成功
 *   - false: 随机数不可用或加密失败（上层转 CTAP2_ERR_PROCESSING）
 */
bool ctap2_cred_id_create(const uint8_t mkek[CTAP2_MKEK_LEN],
                          const uint8_t priv[CTAP2_P256_SCALAR_LEN],
                          const uint8_t rp_id_hash[CTAP2_SHA256_LEN],
                          uint8_t out[CTAP2_CRED_ID_LEN]);

/**
 * @brief 解封一个凭据 ID
 *
 * @details
 * 传入参数：
 *   - mkek: [in] 32 字节主密钥
 *   - cred_id: [in] 待解封的凭据 ID 字节
 *   - len: [in] 字节数，必须等于 CTAP2_CRED_ID_LEN
 *   - priv: [out] 32 字节凭据私钥
 *   - rp_id_hash: [out] 32 字节 rpIdHash
 * 做哪些处理：
 *   1. 校验长度
 *   2. GCM 认证解密；标签不匹配即失败
 *   3. 校验明文首字节的版本号
 * 返回哪些值：
 *   - true: 解封成功，且该凭据确由本设备签发
 *   - false: 长度不符、版本不符或认证失败。**认证失败即代表该凭据不是
 *            本设备签发的**（主密钥不同或字节被改），调用方应返回
 *            CTAP2_ERR_INVALID_CREDENTIAL 而不是内部错误。
 */
bool ctap2_cred_id_open(const uint8_t mkek[CTAP2_MKEK_LEN],
                        const uint8_t *cred_id, size_t len,
                        uint8_t priv[CTAP2_P256_SCALAR_LEN],
                        uint8_t rp_id_hash[CTAP2_SHA256_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_CREDENTIAL_H */
