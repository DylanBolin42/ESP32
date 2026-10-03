/**
 * @file mkek_policy.c
 * @brief MKEK 派生策略（纯函数，不依赖 ESP-IDF）
 */

#include <string.h>

#include "mkek/mkek.h"
#include "mkek_policy.h"

/* 上下文常量的长度必须与宏一致：它是"改了就让全部旧凭据失效"的那一个值，
   写错长度会让设备用一段截断或越界的内存做派生，且症状要到换版本时才出现。 */
_Static_assert(sizeof(MKEK_DERIVE_CONTEXT) - 1 == MKEK_DERIVE_CONTEXT_LEN,
               "MKEK_DERIVE_CONTEXT 的长度与 MKEK_DERIVE_CONTEXT_LEN 不一致");

mkek_status_t mkek_policy(const mkek_backend_t *be, uint8_t out[MKEK_LEN]) {
    if (be == NULL || be->key_block_unused == NULL || be->key_purpose == NULL ||
        be->key_read_protected == NULL || be->hmac_sha256 == NULL) {
        return MKEK_ERR_NO_BACKEND;
    }

    /* 先看 purpose，而不是先看块内容。
       原因见 mkek_policy.h 中 key_block_unused 的注释：读保护会过滤块内容，
       用内容判断"是否预置"在预置成功的设备上恰好是错的。purpose 字段不在被
       保护的块里，读保护前后都能正确读出，是唯一可靠的判据。 */
    if (be->key_purpose(be->ctx) != MKEK_EFUSE_PURPOSE_HMAC_UP) {
        /* 块完全空闲 = 从没跑过预置仪式；否则是被别的用途占了。
           两者对现场的含义完全不同（一个去烧，一个去换块），必须分开报。 */
        return be->key_block_unused(be->ctx) ? MKEK_ERR_BLOCK_EMPTY
                                             : MKEK_ERR_WRONG_PURPOSE;
    }

    if (!be->key_read_protected(be->ctx)) {
        return MKEK_ERR_NOT_READ_PROTECTED;
    }

    if (!be->hmac_sha256(be->ctx, (const uint8_t *)MKEK_DERIVE_CONTEXT,
                         MKEK_DERIVE_CONTEXT_LEN, out)) {
        memset(out, 0, MKEK_LEN);
        return MKEK_ERR_HMAC_FAILED;
    }

    return MKEK_OK;
}

const char *mkek_status_str(mkek_status_t st) {
    switch (st) {
    case MKEK_OK:
        return "主密钥已由 eFuse 派生";
    case MKEK_ERR_BLOCK_EMPTY:
        return "eFuse 密钥块为空（尚未执行预置仪式）→ 认证器不可用";
    case MKEK_ERR_WRONG_PURPOSE:
        return "eFuse 密钥块被其它用途占用（purpose 不是 HMAC_UP）→ 认证器不可用";
    case MKEK_ERR_NOT_READ_PROTECTED:
        return "eFuse 密钥块未设读保护（根密钥可被读出）→ 认证器不可用";
    case MKEK_ERR_HMAC_FAILED:
        return "HMAC 外设运算失败 → 认证器不可用";
    case MKEK_ERR_NO_BACKEND:
        return "未注入 eFuse 后端（实现缺陷）→ 认证器不可用";
    default:
        return "未知的主密钥派生状态 → 认证器不可用";
    }
}
