/**
 * @file ctap2_resident.h
 * @brief 常驻凭据（resident / discoverable credential）的记录格式与封装
 *
 * @details
 * 本组件此前是**无状态**的：凭据私钥加密后塞进凭据 ID 交给平台保存，设备上
 * 不存任何凭据。这让"可发现凭据"（discoverable credential，即 passkey）在原理上
 * 就不可能实现——可发现凭据的定义就是"凭据留在认证器上"。
 *
 * 本文件引入第二条路径，与无状态路径**并存**：
 *
 *   无状态（rk=false）  credID = IV(12) || GCM(priv||rpIdHash) || tag(16)  共 93 字节
 *   常驻  （rk=true）   credID = 标记(1) || 槽位(2) || 随机(13)            共 16 字节
 *
 * 两种格式靠**长度**天然区分（93 vs 16），标记字节只是第二道判据。之所以不给
 * 无状态 ID 加类型前缀，是因为那些 ID 已经存在平台上了——任何格式改动都会让
 * 用户已注册的凭据立刻失效。
 *
 * ## 为什么槽位写在 ID 里
 *
 * 常驻凭据的私钥在 flash 上，取一次要读一条 NVS blob。若 ID 全随机，按 ID 查找
 * 就只能扫全部 64 条；把槽位编进 ID 后是 O(1)。槽位不是秘密（它就是"第几条"），
 * 剩下 13 字节随机是为了 reset 之后槽位被复用时不与旧 ID 混淆——命中之后还要
 * 逐字节比较记录里的 cred_id，见 ctap2_resident_open()。
 *
 * ## 落盘格式（定长头 + 加密载荷）
 *
 * | 偏移 | 长度 | 字段 |
 * | ---: | ---: | :--- |
 * | 0 | 4 | magic `"CRV1"` |
 * | 4 | 1 | 记录格式版本 |
 * | 5 | 1 | flags（bit0 = rk） |
 * | 6 | 2 | 槽位（大端，冗余存放用于自检） |
 * | 8 | 2 | 载荷长度（大端） |
 * | 10 | 16 | cred_id |
 * | 26 | 12 | GCM IV |
 * | 38 | N | 载荷密文 |
 * | 38+N | 16 | GCM 标签 |
 *
 * **加密载荷**（N 最大 277 字节）：
 *
 * | 偏移 | 长度 | 字段 |
 * | ---: | ---: | :--- |
 * | 0 | 32 | 凭据私钥标量 |
 * | 32 | 32 | rpIdHash |
 * | 64 | 2 | alg（大端 int16，ES256 = -7） |
 * | 66 | 1 | flags（预留） |
 * | 67 | 2 | user_id 长度 |
 * | 69 | 2 | user.name 长度 |
 * | 71 | 2 | user.displayName 长度 |
 * | 73 | 4 | sign_count |
 * | 77 | 8 | 创建时刻（无 RTC 时写 0） |
 * | 85 | ≤192 | user_id ‖ name ‖ displayName 的原始字节 |
 *
 * 头 38 字节整体作为 GCM 的 AAD：magic、槽位、cred_id 全部参与认证，改一个字节
 * 就解密失败。
 *
 * **为什么 rpIdHash 放在密文里**：flash 只读泄露时，攻击者连"这台设备注册过
 * 哪些站点"都看不到。代价是可发现凭据枚举时要解密每一条，成本可忽略。
 *
 * **不写 user 明文**同理：账号名往往就是邮箱。
 */

#ifndef CTAP2_RESIDENT_H
#define CTAP2_RESIDENT_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "ctap2_crypto.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 常驻凭据 ID 长度 */
#define CTAP2_RESIDENT_CRED_ID_LEN 16

/** 常驻凭据 ID 首字节标记（无状态 ID 是 93 字节，不会与之混淆） */
#define CTAP2_RESIDENT_CRED_ID_MARKER 0x02

/** ID 中随机部分的长度：16 - 标记(1) - 槽位(2) */
#define CTAP2_RESIDENT_ID_RAND_LEN 13

/** 常驻凭据槽位总数。满了即返回 CTAP2_ERR_KEY_STORE_FULL，绝不驱逐旧凭据。 */
#define CTAP2_STORE_MAX_SLOTS 64u

/** 单条记录（含头与标签）的缓冲区上限：38 + 277 + 16 = 331，取整到 352 */
#define CTAP2_STORE_RECORD_MAX 352u

/** user.id / user.name / user.displayName 各自的字节上限（CTAP2 规范） */
#define CTAP2_RESIDENT_STR_MAX 64u

/** 记录头长度（同时是 GCM 的 AAD 长度） */
#define CTAP2_RESIDENT_HDR_LEN 38u

/** 载荷中的定长前置部分长度，其后紧跟三个变长串 */
#define CTAP2_RESIDENT_PAYLOAD_FIXED 85u

/** 载荷长度上限 */
#define CTAP2_RESIDENT_PAYLOAD_MAX \
    (CTAP2_RESIDENT_PAYLOAD_FIXED + 3u * CTAP2_RESIDENT_STR_MAX)

/** magic 的内容 */
#define CTAP2_RESIDENT_MAGIC "CRV1"

/** 记录格式版本 */
#define CTAP2_RESIDENT_VERSION 0x01

/** 记录头 flags 的 bit0：本记录是常驻凭据（当前恒置位，留给将来） */
#define CTAP2_RESIDENT_FLAG_RK 0x01

/**
 * @brief 凭据 ID 的种类
 * @details 判定顺序是先长度后标记：长度是第一判据，因为它不可能被伪造——
 *          93 字节的串塞不进 16 字节的常驻 ID，反之亦然。
 */
typedef enum {
    CTAP2_CRED_KIND_INVALID = 0, /**< 长度与标记都不匹配，调用方应跳过 */
    CTAP2_CRED_KIND_STATELESS,   /**< 93 字节，自包含的无状态凭据 */
    CTAP2_CRED_KIND_RESIDENT,    /**< 16 字节且首字节为标记 */
} ctap2_cred_kind_t;

/**
 * @brief 一条常驻凭据的内容（已解密）
 * @details 三个字符串用 char 数组而不是指针：它们来自我们自己的存储，
 *          生命周期与结构体绑定，调用方不需要再管释放。
 *          字符串**不保证**是合法 UTF-8——那是平台注册时给的原样字节，
 *          我们只负责原样回给平台（见 ctap2_resident.h 顶部说明）。
 */
typedef struct {
    uint8_t  priv[CTAP2_P256_SCALAR_LEN];
    uint8_t  rp_id_hash[CTAP2_SHA256_LEN];
    uint8_t  cred_id[CTAP2_RESIDENT_CRED_ID_LEN];
    int16_t  alg;
    uint8_t  flags;

    uint8_t  user_id[CTAP2_RESIDENT_STR_MAX];
    uint16_t user_id_len;

    uint8_t  user_name[CTAP2_RESIDENT_STR_MAX];
    uint16_t user_name_len;
    bool     has_user_name;

    uint8_t  user_display_name[CTAP2_RESIDENT_STR_MAX];
    uint16_t user_display_name_len;
    bool     has_user_display_name;

    uint32_t sign_count;
} ctap2_resident_cred_t;

/* ========================================================================= */
/*                     编解码（纯逻辑，不依赖 IDF 与 mbedtls）                */
/* ========================================================================= */

/**
 * @brief 判断凭据 ID 的种类
 *
 * @details
 * 传入参数：
 *   - id:  [in] 凭据 ID 字节（可为 NULL）
 *   - len: [in] 字节数
 * 做哪些处理：
 *   - 长度 == 93 → 无状态；
 *   - 长度 == 16 且 id[0] == 0x02 → 常驻；
 *   - 其余 → 非法（调用方跳过，不报错：allowList 里混着别的认证器的 ID 是常态）。
 * 返回哪些值：种类枚举
 */
ctap2_cred_kind_t ctap2_cred_id_classify(const uint8_t *id, size_t len);

/**
 * @brief 生成一个常驻凭据 ID
 *
 * @details
 * 传入参数：
 *   - slot: [in] 槽位号（0 .. CTAP2_STORE_MAX_SLOTS-1）
 *   - rnd:  [in] CTAP2_RESIDENT_ID_RAND_LEN 字节随机数
 *   - out:  [out] 16 字节输出
 * 做哪些处理：标记 || 槽位(大端) || 随机。
 * 返回哪些值：无
 */
void ctap2_resident_id_make(uint16_t slot,
                            const uint8_t rnd[CTAP2_RESIDENT_ID_RAND_LEN],
                            uint8_t out[CTAP2_RESIDENT_CRED_ID_LEN]);

/**
 * @brief 从常驻凭据 ID 中取出槽位
 *
 * @details
 * 传入参数：
 *   - id:       [in] 16 字节 ID
 *   - out_slot: [out] 槽位号
 * 做哪些处理：校验标记与槽位范围。
 * 返回哪些值：
 *   - true:  是本实现的常驻 ID，槽位有效
 *   - false: 标记不符或槽位越界
 */
bool ctap2_resident_id_slot(const uint8_t id[CTAP2_RESIDENT_CRED_ID_LEN],
                            uint16_t *out_slot);

/**
 * @brief 组装加密载荷（明文）
 *
 * @details
 * 传入参数：
 *   - out: [out] 输出缓冲
 *   - cap: [in] 容量
 *   - c:   [in] 凭据内容
 * 做哪些处理：按定长前置 + 三个变长串写出。长度字段全部大端。
 * 返回哪些值：
 *   - > 0: 写入的字节数
 *   - 0:   容量不足或字符串超长（调用方应返回 CTAP2_ERR_PROCESSING）
 */
size_t ctap2_resident_payload_build(uint8_t *out, size_t cap,
                                    const ctap2_resident_cred_t *c);

/**
 * @brief 解析解密后的载荷
 *
 * @details
 * 传入参数：
 *   - p:   [in] 明文
 *   - len: [in] 长度
 *   - c:   [out] 解析结果（cred_id 由调用方从记录头填入，本函数不动它）
 * 做哪些处理：校验各长度字段之和恰好等于 len，任何越界都判失败。
 *            **不接受**"长度字段之和小于 len"的输入：多余字节说明记录格式
 *            与我们的理解不一致，这种时候硬解析只会更糟。
 * 返回哪些值：
 *   - true:  解析成功
 *   - false: 格式非法
 */
bool ctap2_resident_payload_parse(const uint8_t *p, size_t len,
                                  ctap2_resident_cred_t *c);

/**
 * @brief 计算整条记录的字节数
 *
 * @details
 * 传入参数：
 *   - payload_len: [in] 载荷长度
 * 做哪些处理：头 + 载荷 + 标签。
 * 返回哪些值：记录总长；载荷长度超限时返回 0
 */
size_t ctap2_resident_blob_len(size_t payload_len);

/**
 * @brief 组装记录头（38 字节，即 GCM 的 AAD）
 *
 * @details
 * 传入参数：
 *   - out:         [out] 至少 CTAP2_RESIDENT_HDR_LEN 字节
 *   - slot:        [in] 槽位
 *   - payload_len: [in] 载荷长度
 *   - cred_id:     [in] 16 字节 ID
 *   - iv:          [in] 12 字节 GCM IV
 * 做哪些处理：写 magic / 版本 / flags / 槽位 / 载荷长度 / cred_id / IV。
 * 返回哪些值：
 *   - true:  成功
 *   - false: 载荷长度超出可编码范围
 */
bool ctap2_resident_hdr_build(uint8_t out[CTAP2_RESIDENT_HDR_LEN],
                              uint16_t slot, size_t payload_len,
                              const uint8_t cred_id[CTAP2_RESIDENT_CRED_ID_LEN],
                              const uint8_t iv[CTAP2_GCM_IV_LEN]);

/**
 * @brief 校验记录头
 *
 * @details
 * 传入参数：
 *   - blob:      [in] 整条记录
 *   - blob_len:  [in] 记录长度
 *   - exp_slot:  [in] 期望的槽位（来自 ID 或枚举位置）
 *   - out_payload_len: [out] 载荷长度
 *   - out_ct:    [out] 密文起点
 *   - out_tag:   [out] 标签起点
 * 做哪些处理：
 *   1. 长度至少能容纳头 + 最小载荷 + 标签；
 *   2. magic 与版本匹配；
 *   3. 头里的槽位与 exp_slot 一致（防止记录被挪到别的槽位后仍被接受）；
 *   4. 头里的载荷长度与 blob_len 自洽。
 * 返回哪些值：
 *   - true:  通过（此时才值得去做 GCM 解密）
 *   - false: 任何一项不符
 */
bool ctap2_resident_hdr_check(const uint8_t *blob, size_t blob_len,
                              uint16_t exp_slot, size_t *out_payload_len,
                              const uint8_t **out_ct, const uint8_t **out_tag);

/**
 * @brief 取出记录头里的 cred_id
 *
 * @details
 * 传入参数：
 *   - blob: [in] 整条记录（长度至少 CTAP2_RESIDENT_HDR_LEN）
 *   - out:  [out] 16 字节
 * 做哪些处理：纯拷贝。cred_id 在头里，已被 AAD 保护。
 * 返回哪些值：无
 */
void ctap2_resident_hdr_cred_id(const uint8_t *blob,
                                uint8_t out[CTAP2_RESIDENT_CRED_ID_LEN]);

/* ========================================================================= */
/*                        封装 / 解封（需要主密钥）                           */
/* ========================================================================= */

/**
 * @brief 把一条凭据加密成可直接写入存储的记录
 *
 * @details
 * 传入参数：
 *   - mkek: [in] 32 字节设备主密钥
 *   - slot: [in] 槽位
 *   - c:    [in,out] 凭据内容。会**填入** c->cred_id（若调用方已填则沿用）；
 *                   c->priv 在返回前被清零
 *   - blob / cap: [out] 输出缓冲及容量
 *   - blob_len:   [out] 实际记录长度
 * 做哪些处理：
 *   1. 由 MKEK 派生落盘专用密钥（与无状态路径的密钥在密码学上分离）；
 *   2. 取随机 IV；
 *   3. 组装载荷，GCM 加密，头部作为 AAD；
 *   4. 清零中间缓冲。
 * 返回哪些值：
 *   - true:  成功
 *   - false: 随机数不可用、载荷超长、缓冲不足或加密失败
 */
bool ctap2_resident_seal(const uint8_t mkek[CTAP2_MKEK_LEN], uint16_t slot,
                         ctap2_resident_cred_t *c,
                         uint8_t *blob, size_t cap, size_t *blob_len);

/**
 * @brief 解密一条记录
 *
 * @details
 * 传入参数：
 *   - mkek:     [in] 32 字节设备主密钥
 *   - blob / blob_len: [in] 记录
 *   - exp_slot: [in] 期望槽位
 *   - c:        [out] 解密结果（含 cred_id、私钥、用户信息）
 * 做哪些处理：
 *   1. 校验记录头；
 *   2. GCM 认证解密（失败即说明记录被篡改或主密钥变了）；
 *   3. 解析载荷。
 * 返回哪些值：
 *   - true:  成功
 *   - false: 记录损坏、被篡改，或不是本设备主密钥封装的
 */
bool ctap2_resident_open(const uint8_t mkek[CTAP2_MKEK_LEN],
                         const uint8_t *blob, size_t blob_len,
                         uint16_t exp_slot, ctap2_resident_cred_t *c);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_RESIDENT_H */
