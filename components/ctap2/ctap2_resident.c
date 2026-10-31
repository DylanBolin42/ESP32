/**
 * @file ctap2_resident.c
 * @brief 常驻凭据记录的加密落盘与解密读取
 *
 * @details
 * 本文件负责"密码学那一半"：由设备主密钥派生一把**只用于常驻凭据存储**的
 * 密钥，再用它做 GCM 封装。格式本身在 ctap2_resident_codec.c 里，那个文件
 * 是纯逻辑、可在宿主机上跑对抗性用例。
 *
 * ## 为什么必须另派生一把密钥
 *
 * 无状态路径的凭据 ID 是 `GCM(MKEK, 版本||私钥||rpIdHash)`，密钥就是裸 MKEK。
 * 若常驻记录也直接用 MKEK，两条路径就在同一密钥下加密两种不同结构的数据。
 * 这在密码学上不是"一定被攻破"，但它把两条互不相干的信任链拴在了一起——
 * 任何一侧将来需要换密钥或换格式，另一侧都会跟着失效。
 *
 * 所以这里用 HKDF-SHA256 做域分离：
 *
 *     PRK       = HMAC-SHA256(key = 盐, msg = MKEK)
 *     vault_key = HMAC-SHA256(key = PRK, msg = info || 0x01)
 *
 * 这是 RFC 5869 的 Extract + 单块 Expand（L = 32）。IDF 默认没开
 * CONFIG_MBEDTLS_HKDF_C，但 MBEDTLS_MD_C 是无条件开启的，用 mbedtls_md_hmac
 * 自己拼出来即可，不必为此改 sdkconfig。
 *
 * **无状态路径一行不改**：ctap2_credential.c 仍然直接用裸 MKEK。平台上已经
 * 存着的那批 93 字节凭据 ID 因此继续有效。
 */

#include "ctap2_resident.h"

#include <string.h>

#include "esp_log.h"

static const char *TAG = "CTAP2_RESIDENT";

/** HKDF 的盐与 info。两者都是域分离常量，一旦上线不可更改。 */
static const char k_vault_salt[] = "ESP32-PK-CRED-VAULT-SALT-v1";
static const char k_vault_info[] = "ESP32-PK-CRED-VAULT-KEY-v1";

/**
 * @brief 由主密钥派生常驻凭据存储专用密钥
 *
 * @details
 * 传入参数：
 *   - mkek: [in] 32 字节主密钥
 *   - out:  [out] 32 字节输出
 * 做哪些处理：HKDF-SHA256 的 Extract + 单块 Expand，见文件头说明。
 * 返回哪些值：
 *   - true:  成功
 *   - false: HMAC 失败（参数非法或 mbedtls 未就绪）
 */
static bool derive_vault_key(const uint8_t mkek[CTAP2_MKEK_LEN],
                            uint8_t out[CTAP2_MKEK_LEN]) {
    return ctap2_hkdf_sha256(mkek, CTAP2_MKEK_LEN,
                             (const uint8_t *)k_vault_salt, sizeof(k_vault_salt) - 1,
                             (const uint8_t *)k_vault_info, sizeof(k_vault_info) - 1,
                             out, CTAP2_MKEK_LEN);
}

bool ctap2_resident_seal(const uint8_t mkek[CTAP2_MKEK_LEN], uint16_t slot,
                         ctap2_resident_cred_t *c,
                         uint8_t *blob, size_t cap, size_t *blob_len) {
    if (mkek == NULL || c == NULL || blob == NULL || blob_len == NULL) {
        return false;
    }
    if (slot >= CTAP2_STORE_MAX_SLOTS) {
        return false;
    }

    uint8_t vault_key[CTAP2_MKEK_LEN];
    uint8_t payload[CTAP2_RESIDENT_PAYLOAD_MAX];
    uint8_t iv[CTAP2_GCM_IV_LEN];

    bool ok = false;

    if (!derive_vault_key(mkek, vault_key)) {
        ESP_LOGE(TAG, "派生存储密钥失败");
        return false;
    }

    const size_t payload_len = ctap2_resident_payload_build(payload, sizeof(payload), c);
    if (payload_len == 0) {
        ESP_LOGE(TAG, "组装凭据载荷失败（字符串超长或字段非法）");
        goto out;
    }

    const size_t total = ctap2_resident_blob_len(payload_len);
    if (total == 0 || cap < total) {
        ESP_LOGE(TAG, "记录缓冲不足：需要 %zu 字节，可用 %zu", total, cap);
        goto out;
    }

    /* 每次写入都换 IV：同一把密钥下重用 GCM 的 IV 会直接泄露明文异或关系
       并破坏认证性。这里依赖 DRBG 而不是任何计数器。 */
    if (!ctap2_random_bytes(iv, sizeof(iv))) {
        ESP_LOGE(TAG, "取随机 IV 失败");
        goto out;
    }

    if (!ctap2_resident_hdr_build(blob, slot, payload_len, c->cred_id, iv)) {
        ESP_LOGE(TAG, "组装记录头失败");
        goto out;
    }

    uint8_t *ct  = blob + CTAP2_RESIDENT_HDR_LEN;
    uint8_t *tag = ct + payload_len;

    /* 记录头整体作为 AAD：magic、槽位、cred_id 全部参与认证 */
    if (!ctap2_aes256_gcm_encrypt_aad(vault_key, iv,
                                      blob, CTAP2_RESIDENT_HDR_LEN,
                                      payload, payload_len, ct, tag)) {
        ESP_LOGE(TAG, "凭据记录加密失败");
        memset(blob, 0, total);
        goto out;
    }

    *blob_len = total;
    ok = true;

out:
    ctap2_secure_zero(vault_key, sizeof(vault_key));
    ctap2_secure_zero(payload, sizeof(payload));
    ctap2_secure_zero(iv, sizeof(iv));
    /* 私钥的明文到此为止：封装成功之后调用方不再需要它 */
    ctap2_secure_zero(c->priv, sizeof(c->priv));
    return ok;
}

bool ctap2_resident_open(const uint8_t mkek[CTAP2_MKEK_LEN],
                         const uint8_t *blob, size_t blob_len,
                         uint16_t exp_slot, ctap2_resident_cred_t *c) {
    if (mkek == NULL || blob == NULL || c == NULL) {
        return false;
    }

    uint8_t vault_key[CTAP2_MKEK_LEN];
    uint8_t payload[CTAP2_RESIDENT_PAYLOAD_MAX];

    size_t          payload_len = 0;
    const uint8_t  *ct  = NULL;
    const uint8_t  *tag = NULL;

    bool ok = false;

    if (!ctap2_resident_hdr_check(blob, blob_len, exp_slot, &payload_len,
                                  &ct, &tag)) {
        /* 记录损坏、版本不符，或槽位与读取位置不一致。属于正常拒绝路径：
           NVS 里的字节可能因为半写而残缺，调用方应当跳过这一条。 */
        return false;
    }

    if (!derive_vault_key(mkek, vault_key)) {
        ESP_LOGE(TAG, "派生存储密钥失败");
        return false;
    }

    const uint8_t *iv = blob + (CTAP2_RESIDENT_HDR_LEN - CTAP2_GCM_IV_LEN);

    if (!ctap2_aes256_gcm_decrypt_aad(vault_key, iv,
                                      blob, CTAP2_RESIDENT_HDR_LEN,
                                      ct, payload_len, tag, payload)) {
        /* 认证失败：记录被篡改，或主密钥已变。不当作内部错误刷日志。 */
        goto out;
    }

    /* cred_id 来自记录头（已被 AAD 保护），先填入再解析载荷：
       载荷里不再重复存一份，省 16 字节且不存在"两份不一致"的可能。 */
    ctap2_resident_hdr_cred_id(blob, c->cred_id);

    if (!ctap2_resident_payload_parse(payload, payload_len, c)) {
        ESP_LOGW(TAG, "凭据载荷格式非法（%zu 字节）", payload_len);
        goto out;
    }

    ok = true;

out:
    ctap2_secure_zero(vault_key, sizeof(vault_key));
    ctap2_secure_zero(payload, sizeof(payload));
    return ok;
}
