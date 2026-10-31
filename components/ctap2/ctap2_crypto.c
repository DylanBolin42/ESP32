/**
 * @file ctap2_crypto.c
 * @brief CTAP2 组件内部密码学原语的 mbedtls 实现
 */

#include "ctap2_crypto.h"

#include <string.h>

#include "esp_log.h"

#include "mbedtls/asn1.h"
#include "mbedtls/asn1write.h"
#include "mbedtls/cipher.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#include "mbedtls/sha256.h"

static const char *TAG = "CTAP2_CRYPTO";

/* ------------------------------------------------------------------------- */
/* 静态上下文                                                                  */
/*                                                                            */
/* 三者都只在这里构造一次并全局复用。P-256 群结构体数百字节、GCM 上下文约 300   */
/* 字节，若在每个调用点局部构造，会把 CTAP2 任务的栈需求显著抬高。            */
/* 单任务假设见头文件说明。                                                    */
/* ------------------------------------------------------------------------- */

static mbedtls_entropy_context  s_entropy;
static mbedtls_ctr_drbg_context s_drbg;
static mbedtls_ecp_group        s_p256;
static mbedtls_gcm_context      s_gcm;

static bool s_ready;

/**
 * @brief 供 mbedtls 回调的随机数函数
 * 直接把 CTR_DRBG 的输出转发出去。
 */
static int drbg_random(void *ctx, unsigned char *out, size_t len) {
    return mbedtls_ctr_drbg_random(ctx, out, len);
}

bool ctap2_crypto_init(void) {
    if (s_ready) {
        return true;
    }

    mbedtls_entropy_init(&s_entropy);
    mbedtls_ctr_drbg_init(&s_drbg);
    mbedtls_ecp_group_init(&s_p256);
    mbedtls_gcm_init(&s_gcm);

    /* 个性化串只影响同一种子下的输出差异，取模块名即可 */
    static const char *kPers = "ctap2-esp32s3";

    int ret = mbedtls_ctr_drbg_seed(&s_drbg, mbedtls_entropy_func, &s_entropy,
                                    (const unsigned char *)kPers, strlen(kPers));
    if (ret != 0) {
        ESP_LOGE(TAG, "CTR_DRBG 播种失败: -0x%04X", (unsigned)-ret);
        return false;
    }

    ret = mbedtls_ecp_group_load(&s_p256, MBEDTLS_ECP_DP_SECP256R1);
    if (ret != 0) {
        ESP_LOGE(TAG, "载入 P-256 曲线失败: -0x%04X", (unsigned)-ret);
        return false;
    }

    s_ready = true;
    ESP_LOGI(TAG, "密码学子系统就绪（CTR_DRBG 已播种，P-256 已载入）");
    return true;
}

/**
 * @brief 由公钥点导出 P-256 的坐标分量
 *
 * @details
 * 传入参数：
 *   - Q: [in] 公钥点
 *   - x / y: [out] 各 32 字节坐标
 * 做哪些处理：用 mbedtls_ecp_point_write_binary 写出非压缩点格式
 *            （0x04 || X(32) || Y(32)），再切出两个坐标分量。
 *
 *            这里刻意**不**直接读 Q 的成员：mbedtls 3.x 用 MBEDTLS_PRIVATE()
 *            把结构体成员改名成 private_X 之类，且明确声明那部分是内部实现。
 *            依赖它会让本文件在 mbedtls 升级时无声地编译失败，改用公开的
 *            序列化接口则与内部布局解耦。
 * 返回哪些值：
 *   - true: 成功
 *   - false: 序列化失败，或输出不是预期的 65 字节非压缩格式
 */
static bool write_pub_coords(const mbedtls_ecp_point *Q,
                             uint8_t x[CTAP2_P256_SCALAR_LEN],
                             uint8_t y[CTAP2_P256_SCALAR_LEN]) {
    uint8_t buf[1 + 2 * CTAP2_P256_SCALAR_LEN];
    size_t  olen = 0;

    if (mbedtls_ecp_point_write_binary(&s_p256, Q, MBEDTLS_ECP_PF_UNCOMPRESSED,
                                       &olen, buf, sizeof(buf)) != 0) {
        return false;
    }

    if (olen != sizeof(buf) || buf[0] != 0x04) {
        ESP_LOGE(TAG, "公钥点序列化结果异常（%zu 字节，首字节 0x%02X）",
                 olen, olen ? buf[0] : 0);
        return false;
    }

    memcpy(x, buf + 1, CTAP2_P256_SCALAR_LEN);
    memcpy(y, buf + 1 + CTAP2_P256_SCALAR_LEN, CTAP2_P256_SCALAR_LEN);
    return true;
}

bool ctap2_random_bytes(uint8_t *out, size_t n) {
    if (!s_ready || (!out && n)) {
        return false;
    }
    return mbedtls_ctr_drbg_random(&s_drbg, out, n) == 0;
}

bool ctap2_sha256(const uint8_t *data, size_t len, uint8_t out[CTAP2_SHA256_LEN]) {
    if (!data || !out) {
        return false;
    }
    return mbedtls_sha256(data, len, out, 0) == 0;
}

bool ctap2_p256_keygen(uint8_t priv[CTAP2_P256_SCALAR_LEN],
                       uint8_t x[CTAP2_P256_SCALAR_LEN],
                       uint8_t y[CTAP2_P256_SCALAR_LEN]) {
    if (!s_ready || !priv || !x || !y) {
        return false;
    }

    mbedtls_mpi d;
    mbedtls_ecp_point Q;
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);

    bool ok = false;
    int ret = mbedtls_ecp_gen_privkey(&s_p256, &d, drbg_random, &s_drbg);
    if (ret != 0) {
        ESP_LOGE(TAG, "生成私钥失败: -0x%04X", (unsigned)-ret);
        goto out;
    }

    /* P 传 NULL 之外，这里显式使用基点 G：priv·G 即公钥 */
    ret = mbedtls_ecp_mul(&s_p256, &Q, &d, &s_p256.G, drbg_random, &s_drbg);
    if (ret != 0) {
        ESP_LOGE(TAG, "计算公钥点失败: -0x%04X", (unsigned)-ret);
        goto out;
    }

    if (mbedtls_mpi_write_binary(&d, priv, CTAP2_P256_SCALAR_LEN) != 0) {
        ESP_LOGE(TAG, "导出私钥标量失败");
        goto out;
    }

    if (!write_pub_coords(&Q, x, y)) {
        ESP_LOGE(TAG, "导出公钥坐标失败");
        goto out;
    }

    ok = true;

out:
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&Q);
    return ok;
}

bool ctap2_p256_pubkey(const uint8_t priv[CTAP2_P256_SCALAR_LEN],
                       uint8_t x[CTAP2_P256_SCALAR_LEN],
                       uint8_t y[CTAP2_P256_SCALAR_LEN]) {
    if (!s_ready || !priv || !x || !y) {
        return false;
    }

    mbedtls_mpi d;
    mbedtls_ecp_point Q;
    mbedtls_mpi_init(&d);
    mbedtls_ecp_point_init(&Q);

    bool ok = false;

    if (mbedtls_mpi_read_binary(&d, priv, CTAP2_P256_SCALAR_LEN) != 0) {
        goto out;
    }

    /* 凭据 ID 里的私钥来自外部输入（解密所得），必须先校验其合法性，
       否则后续运算可能落在未定义输入上 */
    if (mbedtls_ecp_check_privkey(&s_p256, &d) != 0) {
        ESP_LOGW(TAG, "私钥标量非法（超出 [1, n-1]）");
        goto out;
    }

    if (mbedtls_ecp_mul(&s_p256, &Q, &d, &s_p256.G, drbg_random, &s_drbg) != 0) {
        goto out;
    }

    if (!write_pub_coords(&Q, x, y)) {
        goto out;
    }

    ok = true;

out:
    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&Q);
    return ok;
}

bool ctap2_p256_sign(const uint8_t priv[CTAP2_P256_SCALAR_LEN],
                     const uint8_t hash[CTAP2_SHA256_LEN],
                     uint8_t *sig, size_t *sig_len) {
    if (!s_ready || !priv || !hash || !sig || !sig_len) {
        return false;
    }

    mbedtls_mpi d, r, s;
    mbedtls_mpi_init(&d);
    mbedtls_mpi_init(&r);
    mbedtls_mpi_init(&s);

    bool ok = false;

    if (mbedtls_mpi_read_binary(&d, priv, CTAP2_P256_SCALAR_LEN) != 0 ||
        mbedtls_ecp_check_privkey(&s_p256, &d) != 0) {
        ESP_LOGW(TAG, "签名私钥非法");
        goto out;
    }

    if (mbedtls_ecdsa_sign(&s_p256, &r, &s, &d, hash, CTAP2_SHA256_LEN,
                           drbg_random, &s_drbg) != 0) {
        ESP_LOGE(TAG, "ECDSA 签名失败");
        goto out;
    }

    /* 编码成 DER 的 ECDSA-Sig-Value：SEQUENCE { INTEGER r, INTEGER s }。
       mbedtls 的 asn1 写出函数是**从缓冲区尾部向前写**的，所以顺序反过来：
       先写 s，再写 r，最后补上 SEQUENCE 的长度与标签。 */
    unsigned char  der[CTAP2_P256_SIG_LEN];
    unsigned char *p   = der + sizeof(der);
    size_t         len = 0;

    int n = mbedtls_asn1_write_mpi(&p, der, &s);
    if (n < 0) { ESP_LOGE(TAG, "DER 写出 s 失败: -0x%04X", (unsigned)-n); goto out; }
    len += (size_t)n;

    n = mbedtls_asn1_write_mpi(&p, der, &r);
    if (n < 0) { ESP_LOGE(TAG, "DER 写出 r 失败: -0x%04X", (unsigned)-n); goto out; }
    len += (size_t)n;

    n = mbedtls_asn1_write_len(&p, der, len);
    if (n < 0) { ESP_LOGE(TAG, "DER 写出长度失败: -0x%04X", (unsigned)-n); goto out; }
    len += (size_t)n;

    n = mbedtls_asn1_write_tag(&p, der,
                              MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE);
    if (n < 0) { ESP_LOGE(TAG, "DER 写出 SEQUENCE 标签失败: -0x%04X", (unsigned)-n); goto out; }
    len += (size_t)n;

    memcpy(sig, p, len);
    *sig_len = len;

    ok = true;

out:
    mbedtls_mpi_free(&d);
    mbedtls_mpi_free(&r);
    mbedtls_mpi_free(&s);
    return ok;
}

bool ctap2_aes256_gcm_encrypt(const uint8_t key[CTAP2_MKEK_LEN],
                              const uint8_t iv[CTAP2_GCM_IV_LEN],
                              const uint8_t *pt, size_t pt_len,
                              uint8_t *ct, uint8_t tag[CTAP2_GCM_TAG_LEN]) {
    if (!key || !iv || !pt || !ct || !tag) {
        return false;
    }

    if (mbedtls_gcm_setkey(&s_gcm, MBEDTLS_CIPHER_ID_AES, key,
                           CTAP2_MKEK_LEN * 8) != 0) {
        ESP_LOGE(TAG, "GCM 设置密钥失败");
        return false;
    }

    /* 无附加认证数据：凭据 ID 的完整性已由 GCM 标签本身保证 */
    if (mbedtls_gcm_crypt_and_tag(&s_gcm, MBEDTLS_GCM_ENCRYPT, pt_len,
                                  iv, CTAP2_GCM_IV_LEN,
                                  NULL, 0,
                                  pt, ct,
                                  CTAP2_GCM_TAG_LEN, tag) != 0) {
        ESP_LOGE(TAG, "GCM 加密失败");
        return false;
    }

    return true;
}

bool ctap2_aes256_gcm_decrypt(const uint8_t key[CTAP2_MKEK_LEN],
                              const uint8_t iv[CTAP2_GCM_IV_LEN],
                              const uint8_t *ct, size_t ct_len,
                              const uint8_t tag[CTAP2_GCM_TAG_LEN],
                              uint8_t *pt) {
    if (!key || !iv || !ct || !tag || !pt) {
        return false;
    }

    if (mbedtls_gcm_setkey(&s_gcm, MBEDTLS_CIPHER_ID_AES, key,
                           CTAP2_MKEK_LEN * 8) != 0) {
        ESP_LOGE(TAG, "GCM 设置密钥失败");
        return false;
    }

    int ret = mbedtls_gcm_auth_decrypt(&s_gcm, ct_len,
                                       iv, CTAP2_GCM_IV_LEN,
                                       NULL, 0,
                                       tag, CTAP2_GCM_TAG_LEN,
                                       ct, pt);
    if (ret != 0) {
        /* 认证失败是预期内的正常路径：平台上可能送来别的认证器签发的
           凭据 ID，或送来被篡改的字节。此处不当作内部错误打日志刷屏，
           由调用方翻译成 CTAP2_ERR_INVALID_CREDENTIAL。 */
        return false;
    }

    return true;
}

bool ctap2_aes256_gcm_encrypt_aad(const uint8_t key[CTAP2_MKEK_LEN],
                                  const uint8_t iv[CTAP2_GCM_IV_LEN],
                                  const uint8_t *aad, size_t aad_len,
                                  const uint8_t *pt, size_t pt_len,
                                  uint8_t *ct, uint8_t tag[CTAP2_GCM_TAG_LEN]) {
    if (!key || !iv || !pt || !ct || !tag) {
        return false;
    }
    if (aad == NULL && aad_len != 0) {
        return false;
    }

    if (mbedtls_gcm_setkey(&s_gcm, MBEDTLS_CIPHER_ID_AES, key,
                           CTAP2_MKEK_LEN * 8) != 0) {
        ESP_LOGE(TAG, "GCM 设置密钥失败");
        return false;
    }

    if (mbedtls_gcm_crypt_and_tag(&s_gcm, MBEDTLS_GCM_ENCRYPT, pt_len,
                                  iv, CTAP2_GCM_IV_LEN,
                                  aad, aad_len,
                                  pt, ct,
                                  CTAP2_GCM_TAG_LEN, tag) != 0) {
        ESP_LOGE(TAG, "GCM 加密（带 AAD）失败");
        return false;
    }

    return true;
}

bool ctap2_aes256_gcm_decrypt_aad(const uint8_t key[CTAP2_MKEK_LEN],
                                  const uint8_t iv[CTAP2_GCM_IV_LEN],
                                  const uint8_t *aad, size_t aad_len,
                                  const uint8_t *ct, size_t ct_len,
                                  const uint8_t tag[CTAP2_GCM_TAG_LEN],
                                  uint8_t *pt) {
    if (!key || !iv || !ct || !tag || !pt) {
        return false;
    }
    if (aad == NULL && aad_len != 0) {
        return false;
    }

    if (mbedtls_gcm_setkey(&s_gcm, MBEDTLS_CIPHER_ID_AES, key,
                           CTAP2_MKEK_LEN * 8) != 0) {
        ESP_LOGE(TAG, "GCM 设置密钥失败");
        return false;
    }

    if (mbedtls_gcm_auth_decrypt(&s_gcm, ct_len,
                                 iv, CTAP2_GCM_IV_LEN,
                                 aad, aad_len,
                                 tag, CTAP2_GCM_TAG_LEN,
                                 ct, pt) != 0) {
        /* 认证失败是正常拒绝路径（记录被篡改或主密钥已变），不刷日志 */
        return false;
    }

    return true;
}

bool ctap2_hmac_sha256(const uint8_t *key, size_t key_len,
                       const uint8_t *msg, size_t msg_len,
                       uint8_t out[CTAP2_SHA256_LEN]) {
    if (!key || !out) {
        return false;
    }
    if (msg == NULL && msg_len != 0) {
        return false;
    }

    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md == NULL) {
        ESP_LOGE(TAG, "取 SHA-256 的 mbedtls_md_info 失败");
        return false;
    }

    return mbedtls_md_hmac(md, key, key_len, msg, msg_len, out) == 0;
}

bool ctap2_hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                       const uint8_t *salt, size_t salt_len,
                       const uint8_t *info, size_t info_len,
                       uint8_t *out, size_t out_len) {
    /* info 的上限 64 是跟着本文件里那条单块 Expand 的实现走的：把所有 info
       拷进栈上固定的 65 字节缓冲，最后一个字节留给计数器 0x01。 */
    if (!ikm || !salt || !out || out_len == 0 || out_len > CTAP2_SHA256_LEN) {
        return false;
    }
    if (info == NULL && info_len != 0) {
        return false;
    }
    if (info_len > 64) {
        return false;
    }

    uint8_t prk[CTAP2_SHA256_LEN];
    uint8_t t[CTAP2_SHA256_LEN];
    uint8_t msg[65];

    /* Extract：盐当 HMAC 的密钥，输入密钥材料当消息 */
    if (!ctap2_hmac_sha256(salt, salt_len, ikm, ikm_len, prk)) {
        return false;
    }

    if (info_len > 0) {
        memcpy(msg, info, info_len);
    }
    msg[info_len] = 0x01;   /* Expand 的块计数器 */

    const bool ok = ctap2_hmac_sha256(prk, sizeof(prk), msg, info_len + 1, t);

    ctap2_secure_zero(prk, sizeof(prk));
    ctap2_secure_zero(msg, sizeof(msg));

    if (!ok) {
        return false;
    }

    memcpy(out, t, out_len);
    ctap2_secure_zero(t, sizeof(t));
    return true;
}

bool ctap2_consttime_eq(const uint8_t *a, const uint8_t *b, size_t n) {
    if (a == NULL || b == NULL) {
        return false;
    }
    uint8_t diff = 0;
    for (size_t i = 0; i < n; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

void ctap2_secure_zero(void *p, size_t n) {
    if (p == NULL) {
        return;
    }
    /* volatile 让编译器不能把这段循环判定为死存储而删掉；末尾的编译屏障
       阻止它把后续读操作重排到清零之前。 */
    volatile uint8_t *v = (volatile uint8_t *)p;
    while (n-- > 0) {
        *v++ = 0;
    }
    __asm__ __volatile__("" : : "r"(p) : "memory");
}
