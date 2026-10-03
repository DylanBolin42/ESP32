/**
 * @file mkek_policy.h
 * @brief MKEK 派生策略与可注入后端（内部头，不对其它组件开放）
 * @details
 * eFuse 在主机上无法模拟，但**策略**——缺失即拒绝、purpose 校验、读保护校验——
 * 才是最需要测试的部分。所以把它和后端拆开：策略是纯函数，后端可注入，于是
 * 对抗性用例可以在主机上跑（沿用 ctap2 组件 host_test 的做法）。
 *
 * 本文件与 mkek_policy.c **不得**包含任何 ESP-IDF 头，否则主机测试编译不过。
 * 这不是洁癖：它让"策略层偷偷依赖了硬件"这件事在构建时就暴露。
 */

#ifndef MKEK_POLICY_H
#define MKEK_POLICY_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "mkek/mkek.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 派生上下文常量（ASCII，含版本号，13 字节，不含结尾 NUL） */
#define MKEK_DERIVE_CONTEXT     "ctap2-mkek-v1"
#define MKEK_DERIVE_CONTEXT_LEN 13

/**
 * @brief ESP32-S3 eFuse 密钥块 purpose 中"HMAC 上行"的取值
 * @details 与 ESP_EFUSE_KEY_PURPOSE_HMAC_UP 一致，其值由 mkek_efuse.c 中的
 *          编译期断言锁住。这里重复写一遍数值，是为了让策略层不必包含 IDF 头。
 */
#define MKEK_EFUSE_PURPOSE_HMAC_UP 8

/**
 * @brief eFuse 与 HMAC 外设的抽象后端
 * @details 四个函数对应设备侧的四个事实来源。策略只经由它们判断，不认识 eFuse。
 * @note ctx 由实现方自行解释，策略层只负责原样透传。
 */
typedef struct {
    /**
     * 密钥块是否完全空闲（内容全零、未读写保护、purpose = USER）。
     * 设备侧对应 esp_efuse_key_block_unused()。
     *
     * **不要用 esp_efuse_block_is_empty() 代替它。** 那个函数经过读保护过滤去读
     * 块内容，已读保护的密钥块会被读成全零，于是它会把"已正确预置"报成"空块"，
     * 结果是每一台预置好的设备都被判定为未预置。它先查 purpose，因此不受影响。
     */
    bool (*key_block_unused)(void *ctx);

    /** 密钥块当前的 purpose 数值。设备侧对应 esp_efuse_get_key_purpose()。 */
    int (*key_purpose)(void *ctx);

    /** 密钥块是否已设读保护。设备侧对应 esp_efuse_get_key_dis_read()。 */
    bool (*key_read_protected)(void *ctx);

    /** 用密钥块做 HMAC-SHA256。设备侧对应 esp_hmac_calculate()。 */
    bool (*hmac_sha256)(void *ctx, const uint8_t *msg, size_t msg_len, uint8_t out[32]);

    /** 透传给上述回调的上下文，可为 NULL */
    void *ctx;
} mkek_backend_t;

/**
 * @brief 派生主密钥前对 eFuse 状态的判定（纯函数）
 *
 * @details
 * 传入参数：
 *   - be: [in] eFuse/HMAC 后端；任一函数指针为 NULL 即视为不可用
 *   - out: [out] 32 字节输出缓冲
 * 做哪些处理：
 *   1. 后端完整性检查
 *   2. purpose 判定：为 HMAC_UP 则继续；否则再区分"块为空"与"被别的用途占用"
 *   3. purpose 正确时校验读保护，未设则拒绝
 *   4. 以 MKEK_DERIVE_CONTEXT 为消息调用后端做 HMAC-SHA256
 * 返回哪些值：
 *   - MKEK_OK: 成功
 *   - MKEK_ERR_NO_BACKEND: 后端不完整
 *   - MKEK_ERR_BLOCK_EMPTY / MKEK_ERR_WRONG_PURPOSE: purpose 不是 HMAC_UP
 *   - MKEK_ERR_NOT_READ_PROTECTED: purpose 正确但未读保护
 *   - MKEK_ERR_HMAC_FAILED: HMAC 失败，out 已清零
 */
mkek_status_t mkek_policy(const mkek_backend_t *be, uint8_t out[MKEK_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* MKEK_POLICY_H */
