/**
 * @file pico_fido_adapter.cpp
 * @brief pico-fido2 C++ 模块适配器实现
 * @details 屏蔽 pico-fido2 内部 CTAP2 命令、CBOR 编解码及 mbedtls ECC 算法细节。
 */

#include <cstring>
#include "pico_fido_adapter.h"
#include "esp_log.h"
#include "esp_random.h"

static const char *TAG = "PICO_FIDO_ADAPTER";

static bool s_adapter_initialized = false;
static uint32_t s_global_sign_counter = 1;

esp_err_t pico_fido_adapter_init(void) {
    ESP_LOGI(TAG, "Initializing pico-fido2 Adapter (Crypto Context & Storage HAL Placeholder)");
    
    /*
     * 真实 pico-fido2 接入预留：
     * ctap_init();
     * authenticator_init();
     */
    
    s_adapter_initialized = true;
    ESP_LOGI(TAG, "pico-fido2 Adapter initialized successfully");
    return ESP_OK;
}

esp_err_t pico_fido_adapter_make_credential(const char *rp_id,
                                             const uint8_t *user_id, size_t user_id_len,
                                             const uint8_t challenge[FIDO2_CHALLENGE_MAX_LEN],
                                             fido2_credential_t *out_cred) {
    if (!rp_id || !user_id || !challenge || !out_cred) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_adapter_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "[MakeCredential] RP ID: '%s', UserID Length: %zu", rp_id, user_id_len);

    memset(out_cred, 0, sizeof(fido2_credential_t));

    // 填充凭据 ID (模拟生成 16 字节凭据 ID)
    out_cred->credential_id_len = 16;
    esp_fill_random(out_cred->credential_id, out_cred->credential_id_len);

    // 模拟填充 uncompressed ECC P-256 公钥 Header 0x04
    out_cred->public_key_len = 65;
    out_cred->public_key[0] = 0x04;
    esp_fill_random(out_cred->public_key + 1, 64);

    out_cred->sign_counter = s_global_sign_counter;

    ESP_LOGI(TAG, "[MakeCredential] Success! Credential ID created, Sign Counter: %ld",
             (long)out_cred->sign_counter);

    /*
     * 真实 pico-fido2 接入预留：
     * ctap_make_credential_req_t req;
     * ctap_make_credential(&req, out_cred);
     */

    return ESP_OK;
}

esp_err_t pico_fido_adapter_get_assertion(const char *rp_id,
                                           const uint8_t *cred_id, size_t cred_id_len,
                                           const uint8_t client_data_hash[FIDO2_CHALLENGE_MAX_LEN],
                                           fido2_assertion_t *out_assertion) {
    if (!rp_id || !cred_id || !client_data_hash || !out_assertion) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_adapter_initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "[GetAssertion] RP ID: '%s', Credential ID length: %zu", rp_id, cred_id_len);

    memset(out_assertion, 0, sizeof(fido2_assertion_t));

    s_global_sign_counter++;
    out_assertion->sign_counter = s_global_sign_counter;

    // 模拟填充 DER 格式 ECDSA 签名 (DER r+s 通常为 70-72 字节)
    out_assertion->signature_len = 70;
    out_assertion->signature[0] = 0x30; // DER Sequence
    out_assertion->signature[1] = 0x44; // Length
    esp_fill_random(out_assertion->signature + 2, 68);

    // 模拟 Authenticator Data (37 字节)
    esp_fill_random(out_assertion->authenticator_data, 37);

    ESP_LOGI(TAG, "[GetAssertion] Assertion Signed! Updated Sign Counter: %ld",
             (long)out_assertion->sign_counter);

    /*
     * 真实 pico-fido2 接入预留：
     * ctap_get_assertion_req_t req;
     * ctap_get_assertion(&req, out_assertion);
     */

    return ESP_OK;
}
