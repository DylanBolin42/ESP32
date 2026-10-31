/**
 * @file ctap2_text.h
 * @brief 攻击者可控字符串的约束：rpId 字符集校验与显示净化
 *
 * @details
 * rpId 与 user.name 都是**平台传来的、攻击者可以影响的串**，而我们要拿它们
 * 给用户做安全判断（"你看到的就是你签的"）。因此这两类串在进入任何"给人看"
 * 或"参与签名"的路径之前，必须先被约束成我们完全理解的形状。
 *
 * 本模块提供两道互相独立的防线，对应设计文档第 7.3 节的「双保险」：
 *
 *   1. ctap2_rp_id_is_ldh()    —— 协议层：不合格的 rpId 直接拒绝整个请求；
 *   2. ctap2_display_sanitize() —— 显示层：把任何字节映射成可显示的 ASCII。
 *
 * 两者都不做"静默修正"：拒绝就是拒绝，替换必须看得见（'?'），截断必须置标志。
 */

#ifndef CTAP2_TEXT_H
#define CTAP2_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 判断 rpId 是否只由 LDH 字符集构成
 *
 * @details
 * 传入参数：
 *   - rp_id: [in] 原始字节（不要求 NUL 结尾）
 *   - len:   [in] 字节数
 * 做哪些处理：
 *   逐字节检查是否属于 `A-Z` `a-z` `0-9` `-` `.`。**只做字符集检查**，
 *   不判断域名语义（不校验 `..`、首尾点、标签长度、IDN 的 `xn--` 前缀）。
 *   之所以只查字符集：多余的语义校验会扩大与真实站点的互操作风险，
 *   而规范外的额外拒绝每多一条，就多一种"合法站点注册不上"的可能。
 * 返回哪些值：
 *   - true:  全部字节都在 LDH 集合内，且 len > 0
 *   - false: 含集合外字节，或 rp_id 为 NULL，或 len 为 0
 *
 * @note 这是**超出 CTAP2 规范要求**的主动约束（规范并不要求认证器校验 rpId
 *       的域名合法性）。若某站点因此注册失败，第一件事是放宽本函数，而不是
 *       去查密码学。
 */
bool ctap2_rp_id_is_ldh(const uint8_t *rp_id, size_t len);

/**
 * @brief 把任意字节净化成可安全显示的 ASCII
 *
 * @details
 * 传入参数：
 *   - src:       [in] 原始字节（可含 NUL、控制字符、非 ASCII、bidi 控制符；可为 NULL）
 *   - len:       [in] 字节数（以长度为准，不把 src 当 C 字符串）
 *   - dst:       [out] 输出缓冲
 *   - cap:       [in] 输出缓冲容量（含末尾 NUL）
 *   - truncated: [out] 是否因容量不足而被截断
 * 做哪些处理：
 *   1. 0x20–0x7E（可打印 ASCII）原样拷贝；
 *   2. 其余字节一律替换为 `'?'`——**不静默丢弃**。夹带的 `\x00`、U+202E 的
 *      三个字节等都会变成看得见的问号，用户因此能察觉"这串不对劲"；
 *   3. 写满 cap-1 字节后以 NUL 收尾，并把 *truncated 置 true。
 * 返回哪些值：无（结果通过 dst / truncated 传出）
 *
 * @note 该函数只约束"显示什么"，不改变"签什么"。真正保证两者一致的是
 *       ctap2_rp_id_is_ldh() 在协议层的拒绝。
 */
void ctap2_display_sanitize(const uint8_t *src, size_t len, char *dst, size_t cap,
                            bool *truncated);

#ifdef __cplusplus
}
#endif

#endif // CTAP2_TEXT_H
