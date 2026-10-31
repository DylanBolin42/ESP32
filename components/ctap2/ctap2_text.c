/**
 * @file ctap2_text.c
 * @brief 攻击者可控字符串的约束实现（rpId 字符集校验 + 显示净化）
 *
 * @details
 * 本文件刻意不依赖 ESP-IDF：它必须能在宿主机上编译并跑对抗性用例。
 * 这类函数的输入是攻击者可以构造的，靠上板手点是验不完的。
 */

#include "ctap2/ctap2_text.h"

bool ctap2_rp_id_is_ldh(const uint8_t *rp_id, size_t len) {
    if (rp_id == NULL || len == 0) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        const uint8_t c = rp_id[i];
        const bool ok = (c >= 'A' && c <= 'Z') ||   /* LDH：字母 */
                        (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') ||   /* 数字 */
                        c == '-' ||                 /* Hyphen */
                        c == '.';                   /* 点，域名分隔 */
        if (!ok) {
            return false;
        }
    }
    return true;
}

void ctap2_display_sanitize(const uint8_t *src, size_t len, char *dst, size_t cap,
                            bool *truncated) {
    size_t n = 0;
    if (dst != NULL && cap > 0) {
        if (src != NULL) {
            for (size_t i = 0; i < len && n + 1 < cap; i++) {
                const uint8_t c = src[i];
                /* 可打印 ASCII 原样保留，其余一律换成可见的问号：
                   宁可让用户看到一串问号而觉得"这不对劲"，也不要静默丢弃。 */
                dst[n++] = (c >= 0x20 && c <= 0x7E) ? (char)c : '?';
            }
        }
        dst[n] = '\0';
    }
    if (truncated != NULL) {
        /* 只有真的有字节没能写进去才算截断。
           cap 为 0 时不写任何东西，但也不能声称"截断发生了"以外的结论，
           故按"没写下的字节数 > 0"判定。 */
        *truncated = (len > n);
    }
}
