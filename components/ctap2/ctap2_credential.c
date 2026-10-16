/**
 * @file ctap2_credential.c
 * @brief 无状态凭据 ID 的封装与解封实现
 */

#include "ctap2_credential.h"

#include <string.h>

#include "esp_log.h"

static const char *TAG = "CTAP2_CRED";

bool ctap2_cred_id_create(const uint8_t mkek[CTAP2_MKEK_LEN],
                          const uint8_t priv[CTAP2_P256_SCALAR_LEN],
                          const uint8_t rp_id_hash[CTAP2_SHA256_LEN],
                          uint8_t out[CTAP2_CRED_ID_LEN]) {
    if (!mkek || !priv || !rp_id_hash || !out) {
        return false;
    }

    uint8_t plain[CTAP2_CRED_PLAINTEXT_LEN];
    plain[0] = CTAP2_CRED_VERSION;
    memcpy(plain + 1, priv, CTAP2_P256_SCALAR_LEN);
    memcpy(plain + 1 + CTAP2_P256_SCALAR_LEN, rp_id_hash, CTAP2_SHA256_LEN);

    uint8_t *iv  = out;
    uint8_t *ct  = out + CTAP2_GCM_IV_LEN;
    uint8_t *tag = out + CTAP2_GCM_IV_LEN + CTAP2_CRED_PLAINTEXT_LEN;

    /* 每次重新生成的 IV 都必须不同：GCM 在同一密钥下重用 IV 会直接泄露
       明文异或关系并破坏认证性，这里依赖 DRBG 而不是任何计数器。 */
    if (!ctap2_random_bytes(iv, CTAP2_GCM_IV_LEN)) {
        ESP_LOGE(TAG, "取随机 IV 失败");
        /* 明文含私钥，失败路径上不能留在栈里 */
        memset(plain, 0, sizeof(plain));
        return false;
    }

    bool ok = ctap2_aes256_gcm_encrypt(mkek, iv, plain, sizeof(plain), ct, tag);

    memset(plain, 0, sizeof(plain));

    if (!ok) {
        ESP_LOGE(TAG, "凭据 ID 封装失败");
        memset(out, 0, CTAP2_CRED_ID_LEN);
    }
    return ok;
}

bool ctap2_cred_id_open(const uint8_t mkek[CTAP2_MKEK_LEN],
                        const uint8_t *cred_id, size_t len,
                        uint8_t priv[CTAP2_P256_SCALAR_LEN],
                        uint8_t rp_id_hash[CTAP2_SHA256_LEN]) {
    if (!mkek || !cred_id || !priv || !rp_id_hash) {
        return false;
    }

    if (len != CTAP2_CRED_ID_LEN) {
        ESP_LOGW(TAG, "凭据 ID 长度不符: %zu != %d", len, (int)CTAP2_CRED_ID_LEN);
        return false;
    }

    const uint8_t *iv  = cred_id;
    const uint8_t *ct  = cred_id + CTAP2_GCM_IV_LEN;
    const uint8_t *tag = cred_id + CTAP2_GCM_IV_LEN + CTAP2_CRED_PLAINTEXT_LEN;

    uint8_t plain[CTAP2_CRED_PLAINTEXT_LEN];

    if (!ctap2_aes256_gcm_decrypt(mkek, iv, ct, CTAP2_CRED_PLAINTEXT_LEN, tag,
                                  plain)) {
        /* 认证失败：不是本设备签发的，或字节被改动过。属于正常拒绝路径。 */
        return false;
    }

    if (plain[0] != CTAP2_CRED_VERSION) {
        ESP_LOGW(TAG, "凭据 ID 版本不支持: 0x%02X", plain[0]);
        memset(plain, 0, sizeof(plain));
        return false;
    }

    memcpy(priv, plain + 1, CTAP2_P256_SCALAR_LEN);
    memcpy(rp_id_hash, plain + 1 + CTAP2_P256_SCALAR_LEN, CTAP2_SHA256_LEN);

    memset(plain, 0, sizeof(plain));
    return true;
}
