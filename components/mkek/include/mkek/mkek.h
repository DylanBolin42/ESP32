/**
 * @file mkek.h
 * @brief 设备主密钥（MKEK）的派生接口
 * @details
 * 主密钥是这台设备的根身份：无状态凭据的私钥全部以它为密钥加密后放进凭据 ID
 * （见 components/ctap2/priv_include/ctap2_credential.h）。它一旦泄露，攻击者
 * 可以为任意站点伪造任意凭据，且是追溯性的——所有历史凭据都由同一把 MKEK 包出。
 *
 * 因此本模块不让主密钥以任何形式落在 flash 上：它由 eFuse 中一枚读保护的密钥块
 * 派生出。eFuse 密钥原文连本设备固件都读不回——读保护生效后，只有 HMAC 外设
 * 能用它运算，固件拿到的只是运算结果。
 *
 * **未完成预置时，本模块不是"退化成弱密钥"，而是拒绝出密钥。** 见 mkek_status_t。
 */

#ifndef MKEK_H
#define MKEK_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 主密钥长度（AES-256）。必须与 CTAP2_MASTER_KEY_LEN 一致。 */
#define MKEK_LEN 32

/**
 * @brief 派生主密钥的结果
 * @details 每个失败值都对应一种"设备没被正确预置"的具体情形。分开而不是合并成
 *          一个 false，是因为预置仪式由人执行、可能只做对一半；启动日志必须能
 *          直接指出漏了哪一步，否则现场只能靠猜。
 */
typedef enum {
    MKEK_OK = 0,                 /**< 派生成功，out 中为 32 字节主密钥 */
    MKEK_ERR_BLOCK_EMPTY,        /**< eFuse 密钥块为空——尚未执行预置仪式 */
    MKEK_ERR_WRONG_PURPOSE,      /**< 密钥块被其它用途占用，不是 HMAC_UP */
    MKEK_ERR_NOT_READ_PROTECTED, /**< purpose 正确，但密钥块未设读保护 */
    MKEK_ERR_HMAC_FAILED,        /**< HMAC 外设运算失败 */
    MKEK_ERR_NO_BACKEND,         /**< 未注入后端（实现缺陷，非设备状态） */
} mkek_status_t;

/**
 * @brief 由 eFuse 派生设备主密钥
 *
 * @details
 * 传入参数：
 *   - out: [out] 32 字节输出缓冲
 * 做哪些处理：
 *   1. 校验 eFuse 密钥块的 purpose 为 HMAC_UP、且已设读保护
 *   2. 以常量上下文 "ctap2-mkek-v1" 调用 HMAC 外设的 upstream 模式
 * 返回哪些值：
 *   - MKEK_OK: 成功，out 已填入主密钥
 *   - MKEK_ERR_BLOCK_EMPTY / MKEK_ERR_WRONG_PURPOSE / MKEK_ERR_NOT_READ_PROTECTED:
 *       设备未正确预置。调用方**必须拒绝服务**，不得改用其它密钥。
 *   - MKEK_ERR_HMAC_FAILED: HMAC 运算失败，out 已被清零
 * @note 刻意不做缓存：每次请求重新派生，主密钥不在 RAM 中长期驻留。
 */
mkek_status_t mkek_derive(uint8_t out[MKEK_LEN]);

/**
 * @brief 把派生结果渲染成可读的说明
 *
 * @details
 * 传入参数：
 *   - st: [in] mkek_derive() 的返回值
 * 做哪些处理：返回一句可直接进日志的中文说明。
 * 返回哪些值：
 *   - 指向静态常量字符串的指针，调用方不得释放
 */
const char *mkek_status_str(mkek_status_t st);

#ifdef __cplusplus
}
#endif

#endif /* MKEK_H */
