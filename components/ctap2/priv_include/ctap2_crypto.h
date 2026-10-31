/**
 * @file ctap2_crypto.h
 * @brief CTAP2 组件内部使用的密码学原语封装
 * @details
 * 这是组件的**私有**接口（位于 priv_include/，不在 INCLUDE_DIRS 中），
 * 只有本组件的 .c 文件可以包含它。之所以要做这一层封装：
 *
 *   1. mbedtls 的调用序列冗长且容易漏掉 init/free 配对、漏检返回值。这里把
 *      每个原语收敛成一个"成败明确"的函数，调用方只看到 true/false。
 *   2. CTAP2/WebAuthn 对**编码格式**有自己的要求，而 mbedtls 给的是通用结果：
 *        - ECDSA 签名必须是裸的 r||s（各 32 字节），不是 DER SEQUENCE；
 *        - 公钥要按 COSE_Key 映射编码，不是 X.509 SubjectPublicKeyInfo。
 *      把这类格式转换关在这一层，上层就不会写错。
 *
 * 线程模型：本组件假定 CTAP2 的处理发生在**单个任务**中（当前是串口调试任务，
 * 将来是 TinyUSB 回调任务）。因此 P-256 群、DRBG 与 GCM 上下文都做成静态的，
 * 避免每次调用在栈上重新构造这些较大的结构（P-256 群结构体数百字节，加上
 * GCM 上下文，逐个调用点构造会显著抬高任务栈需求）。若将来需要并发处理多条
 * 通道，必须在此处补锁。
 */

#ifndef CTAP2_CRYPTO_H
#define CTAP2_CRYPTO_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** SHA-256 摘要长度 */
#define CTAP2_SHA256_LEN 32

/** P-256 标量（私钥 / 坐标分量）长度 */
#define CTAP2_P256_SCALAR_LEN 32

/** ECDSA P-256 签名的最大长度。
 *
 * WebAuthn/CTAP2 的 ES256 断言签名是 **DER 编码的 ECDSA-Sig-Value**
 * （SEQUENCE { INTEGER r, INTEGER s }），不是 r||s 裸拼接。长度可变：
 * 两个整数各需 32 字节加类型与长度字节，最坏情况 72 字节，留些余量取 80。
 *
 * 这里曾经写错过：早期实现发的是裸 r||s，理由是"CTAP2 规定裸格式"。
 * 实测两个彼此独立的服务器库（Duo 的 webauthn、Yubico 的 python-fido2）都把
 * 签名直接交给 cryptography 的 verify()，而后者只收 DER——于是注册成功、
 * 登录时服务器一律报 "Could not verify authentication signature"。
 * 我们的自测当时之所以没抓住，是因为测试里加了一次 raw->DER 转换，还把它
 * 注释成"迁就库的限制"——判断反了。 */
#define CTAP2_P256_SIG_LEN 80

/** AES-256-GCM 的 IV 长度（CTAP2 凭据包装固定使用 96 位） */
#define CTAP2_GCM_IV_LEN 12

/** AES-256-GCM 的认证标签长度（128 位） */
#define CTAP2_GCM_TAG_LEN 16

/** 主密钥（MKEK）长度：AES-256 */
#define CTAP2_MKEK_LEN 32

/**
 * @brief 初始化密码学子系统
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 初始化熵源与 CTR_DRBG 并以固定个性化串播种
 *   2. 载入 P-256 曲线参数（只做一次，之后全局复用）
 * 返回哪些值：
 *   - true: 初始化成功，或此前已成功初始化过（幂等）
 *   - false: mbedtls 返回错误；此时所有依赖随机数的操作都会失败，
 *            上层会以 CTAP2_ERR_PROCESSING 拒绝请求，而不会退化成假数据
 */
bool ctap2_crypto_init(void);

/**
 * @brief 取密码学安全的随机字节
 *
 * @details
 * 传入参数：
 *   - out: [out] 输出缓冲区
 *   - n: [in] 需要的字节数
 * 做哪些处理：从 CTR_DRBG 取 n 字节。
 * 返回哪些值：
 *   - true: 成功
 *   - false: 尚未初始化或 DRBG 出错
 */
bool ctap2_random_bytes(uint8_t *out, size_t n);

/**
 * @brief 计算 SHA-256 摘要
 *
 * @details
 * 传入参数：
 *   - data: [in] 输入数据
 *   - len: [in] 输入长度
 *   - out: [out] 32 字节摘要
 * 做哪些处理：调用 mbedtls_sha256 计算单次摘要。
 * 返回哪些值：
 *   - true: 成功
 *   - false: mbedtls 报错（正常参数下不会发生）
 */
bool ctap2_sha256(const uint8_t *data, size_t len, uint8_t out[CTAP2_SHA256_LEN]);

/**
 * @brief 生成一对 P-256 密钥
 *
 * @details
 * 传入参数：
 *   - priv: [out] 32 字节私钥标量
 *   - x: [out] 32 字节公钥 X 坐标
 *   - y: [out] 32 字节公钥 Y 坐标
 * 做哪些处理：用 DRBG 生成合法私钥标量，再算出对应的公钥点并取出坐标。
 * 返回哪些值：
 *   - true: 成功
 *   - false: 尚未初始化或 mbedtls 报错
 */
bool ctap2_p256_keygen(uint8_t priv[CTAP2_P256_SCALAR_LEN],
                       uint8_t x[CTAP2_P256_SCALAR_LEN],
                       uint8_t y[CTAP2_P256_SCALAR_LEN]);

/**
 * @brief 由私钥推出公钥坐标
 *
 * @details
 * 传入参数：
 *   - priv: [in] 32 字节私钥标量
 *   - x: [out] 32 字节公钥 X 坐标
 *   - y: [out] 32 字节公钥 Y 坐标
 * 做哪些处理：计算 priv·G 并取出坐标。GetAssertion 需要凭据 ID 解出私钥后
 *            重建公钥，故此处与 keygen 分开提供。
 * 返回哪些值：
 *   - true: 成功
 *   - false: 私钥取值非法或尚未初始化
 */
bool ctap2_p256_pubkey(const uint8_t priv[CTAP2_P256_SCALAR_LEN],
                       uint8_t x[CTAP2_P256_SCALAR_LEN],
                       uint8_t y[CTAP2_P256_SCALAR_LEN]);

/**
 * @brief 对摘要做 ECDSA P-256 签名
 *
 * @details
 * 传入参数：
 *   - priv: [in] 32 字节私钥标量
 *   - hash: [in] 32 字节待签摘要（调用方已完成哈希，本函数不再哈希）
 *   - sig: [out] 输出缓冲，容量至少 CTAP2_P256_SIG_LEN
 *   - sig_len: [out] 实际写入的字节数（DER 长度可变，70~72）
 * 做哪些处理：
 *   1. 调用 mbedtls_ecdsa_sign 得到 MPI 形式的 r 与 s
 *   2. 用 mbedtls 的 ASN.1 写出工具编码成 DER 的 ECDSA-Sig-Value
 *      （SEQUENCE { INTEGER r, INTEGER s }），这些工具是**从缓冲区尾部向前写**
 *      的，所以下面是从 s 开始、再写 r、最后套长度与 SEQUENCE 标签。
 *   为什么是 DER 而不是裸 r||s：见 CTAP2_P256_SIG_LEN 处的说明。
 * 返回哪些值：
 *   - true: 成功
 *   - false: 尚未初始化、签名失败或缓冲不足
 */
bool ctap2_p256_sign(const uint8_t priv[CTAP2_P256_SCALAR_LEN],
                     const uint8_t hash[CTAP2_SHA256_LEN],
                     uint8_t *sig, size_t *sig_len);

/**
 * @brief AES-256-GCM 加密
 *
 * @details
 * 传入参数：
 *   - key: [in] 32 字节密钥
 *   - iv: [in] 12 字节 IV
 *   - pt: [in] 明文
 *   - pt_len: [in] 明文长度
 *   - ct: [out] 密文输出，长度与明文相同
 *   - tag: [out] 16 字节认证标签
 * 做哪些处理：使用 mbedtls_gcm_crypt_and_tag 一次性完成加密与打标签。
 * 返回哪些值：
 *   - true: 成功
 *   - false: 参数非法或 mbedtls 报错
 */
bool ctap2_aes256_gcm_encrypt(const uint8_t key[CTAP2_MKEK_LEN],
                              const uint8_t iv[CTAP2_GCM_IV_LEN],
                              const uint8_t *pt, size_t pt_len,
                              uint8_t *ct, uint8_t tag[CTAP2_GCM_TAG_LEN]);

/**
 * @brief AES-256-GCM 认证解密
 *
 * @details
 * 传入参数：
 *   - key: [in] 32 字节密钥
 *   - iv: [in] 12 字节 IV
 *   - ct: [in] 密文
 *   - ct_len: [in] 密文长度
 *   - tag: [in] 16 字节认证标签
 *   - pt: [out] 明文输出，长度与密文相同
 * 做哪些处理：使用 mbedtls_gcm_auth_decrypt 解密并校验标签。
 *            认证失败即返回 false——对本认证器而言，这意味着凭据 ID
 *            不是自己签发的（或已被篡改），是安全判定而非普通错误。
 * 返回哪些值：
 *   - true: 解密且认证通过
 *   - false: 标签校验失败或参数非法
 */
bool ctap2_aes256_gcm_decrypt(const uint8_t key[CTAP2_MKEK_LEN],
                              const uint8_t iv[CTAP2_GCM_IV_LEN],
                              const uint8_t *ct, size_t ct_len,
                              const uint8_t tag[CTAP2_GCM_TAG_LEN],
                              uint8_t *pt);

/**
 * @brief AES-256-GCM 加密（带附加认证数据）
 *
 * @details
 * 传入参数：
 *   - key:     [in] 32 字节密钥
 *   - iv:      [in] 12 字节 IV
 *   - aad / aad_len: [in] 附加认证数据（不加密但参与认证）
 *   - pt / pt_len:   [in] 明文
 *   - ct:      [out] 密文输出，长度与明文相同
 *   - tag:     [out] 16 字节认证标签
 * 做哪些处理：与 ctap2_aes256_gcm_encrypt 相同，只是把 aad 也纳入认证范围。
 * 返回哪些值：
 *   - true:  成功
 *   - false: 参数非法或 mbedtls 报错
 *
 * @note 单独提供而不是给现有两个函数加参数，是为了让无状态凭据那条路径的
 *       调用点一字不改——它已经在平台上产生了实际数据，签名变了就得一起改
 *       凭据 ID 的封装代码，而那是本项目最不该动的文件。
 */
bool ctap2_aes256_gcm_encrypt_aad(const uint8_t key[CTAP2_MKEK_LEN],
                                  const uint8_t iv[CTAP2_GCM_IV_LEN],
                                  const uint8_t *aad, size_t aad_len,
                                  const uint8_t *pt, size_t pt_len,
                                  uint8_t *ct, uint8_t tag[CTAP2_GCM_TAG_LEN]);

/**
 * @brief AES-256-GCM 认证解密（带附加认证数据）
 *
 * @details
 * 传入参数：
 *   - key / iv: [in] 密钥与 IV
 *   - aad / aad_len: [in] 附加认证数据
 *   - ct / ct_len:   [in] 密文
 *   - tag:     [in] 16 字节标签
 *   - pt:      [out] 明文输出
 * 做哪些处理：aad 与密文一起参与认证；任何一方被改动都会失败。
 * 返回哪些值：
 *   - true:  解密且认证通过
 *   - false: 认证失败或参数非法
 */
bool ctap2_aes256_gcm_decrypt_aad(const uint8_t key[CTAP2_MKEK_LEN],
                                  const uint8_t iv[CTAP2_GCM_IV_LEN],
                                  const uint8_t *aad, size_t aad_len,
                                  const uint8_t *ct, size_t ct_len,
                                  const uint8_t tag[CTAP2_GCM_TAG_LEN],
                                  uint8_t *pt);

/**
 * @brief 计算 HMAC-SHA256
 *
 * @details
 * 传入参数：
 *   - key / key_len: [in] 密钥（长度可为 0 到 任意，HMAC 会自行处理长短密钥）
 *   - msg / msg_len: [in] 消息
 *   - out: [out] 32 字节输出
 * 做哪些处理：调用 mbedtls_md_hmac。
 * 返回哪些值：
 *   - true:  成功
 *   - false: 参数非法或 mbedtls 报错
 */
bool ctap2_hmac_sha256(const uint8_t *key, size_t key_len,
                       const uint8_t *msg, size_t msg_len,
                       uint8_t out[CTAP2_SHA256_LEN]);

/**
 * @brief HKDF-SHA256（RFC 5869），输出不超过 32 字节
 *
 * @details
 * 传入参数：
 *   - ikm / ikm_len:   [in] 输入密钥材料
 *   - salt / salt_len: [in] 盐
 *   - info / info_len: [in] 上下文/应用信息（长度 ≤ 64）
 *   - out / out_len:   [out] 输出（out_len ≤ 32）
 * 做哪些处理：
 *   1. Extract：PRK = HMAC-SHA256(key = salt, msg = ikm)
 *   2. Expand ：out = HMAC-SHA256(key = PRK, msg = info || 0x01)
 *   由于 out_len ≤ 32，Expand 只需要一个块，不需要循环。
 * 返回哪些值：
 *   - true:  成功
 *   - false: 参数非法（out_len 为 0 或 > 32，info_len > 64）或 HMAC 失败
 *
 * @note IDF 默认未启用 CONFIG_MBEDTLS_HKDF_C，但 MBEDTLS_MD_C 是无条件开启的，
 *       所以这里用 mbedtls_md_hmac 自己拼，不为一个 KDF 去改 sdkconfig。
 */
bool ctap2_hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                       const uint8_t *salt, size_t salt_len,
                       const uint8_t *info, size_t info_len,
                       uint8_t *out, size_t out_len);

/**
 * @brief 常数时间比较
 *
 * @details
 * 传入参数：
 *   - a / b: [in] 待比较的两段字节
 *   - n:     [in] 长度
 * 做哪些处理：逐字节异或后按位或，**不提前返回**。比较密钥、PIN 摘要、
 *            认证标签时必须用它，普通 memcmp 会从耗时上泄漏"前几个字节对了"。
 * 返回哪些值：
 *   - true:  两段相等
 *   - false: 不等，或任一指针为 NULL
 */
bool ctap2_consttime_eq(const uint8_t *a, const uint8_t *b, size_t n);

/**
 * @brief 安全清零
 *
 * @details
 * 传入参数：
 *   - p: [in,out] 待清零的缓冲（可为 NULL）
 *   - n: [in] 字节数
 * 做哪些处理：用 volatile 写逐字节清零，并加编译屏障。普通的 memset 在
 *            编译器判定"这块内存之后不再被读取"时**允许被优化掉**，
 *            私钥、PIN、pinToken 的清零不能依赖它。
 * 返回哪些值：无
 */
void ctap2_secure_zero(void *p, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_CRYPTO_H */
