/**
 * @file ctap2_ga_pending.h
 * @brief authenticatorGetNextAssertion 的状态机
 *
 * @details
 * 可发现凭据（discoverable credential）让平台在**不知道用户名**的情况下登录：
 * GetAssertion 的 allowList 为空，设备把该 rp 下的所有常驻凭据列出来，先返回
 * 第一条，并附上 numberOfCredentials。平台若发现不是想要的账号，就发
 * authenticatorGetNextAssertion(0x08) 取下一批。
 *
 * 本文件就是那台"还剩几条、下一条是谁"的状态机。它只有一条约束要守：
 * **待取状态必须尽快失效**。一条过期的 pending 会让一次早已结束的操作还能
 * 继续产出签名，所以下面四种情况缺一不可：
 *
 *   1. 取完最后一条 → 立即清空；
 *   2. 收到任何其它 CTAP2 命令 → 由 ctap2_process() 入口清空；
 *   3. 主机撤销（CTAPHID_CANCEL）或重新 INIT → 由 ctaphid.c 调
 *      ctap2_abort_pending() 清空；
 *   4. 超时（CTAP2_GA_PENDING_TIMEOUT_US）→ 本文件自行判定。
 *
 * 为什么可以用静态变量：CTAPHID 层保证同一时刻只有一个在途请求
 * （ctaphid.c 的 s_req_q 深度为 1，且用 xQueueOverwrite 投递），而
 * ctap2_process() 只在单个工作线程里被调用。若将来允许多通道并发，这里必须
 * 改成按通道分配并加锁。
 *
 * 本文件不依赖 ESP-IDF：时间由调用方以微秒传给两个状态迁移函数，因此
 * 状态机可以在宿主机上把"超时"这件事真实地跑到，而不是靠等待。
 */

#ifndef CTAP2_GA_PENDING_H
#define CTAP2_GA_PENDING_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 一次 GetAssertion 最多向下带出多少条待取断言 */
#define CTAP2_MAX_PENDING_ASSERTIONS 8

/** 待取状态的存活时间（微秒）。与用户到场的超时同量级。 */
#define CTAP2_GA_PENDING_TIMEOUT_US (30 * 1000 * 1000)

/** 待取状态的内容 */
typedef struct {
    bool     active;                              /**< 是否有待取状态 */
    int64_t  deadline_us;                         /**< 过期时刻 */
    uint8_t  rp_id_hash[32];                      /**< 本次请求的 rpIdHash */
    uint8_t  client_data_hash[32];                /**< 本次请求的 clientDataHash */
    uint8_t  flags;                               /**< 首条断言的 UP/UV 标志位，后续沿用 */
    uint8_t  count;                               /**< 总数 */
    uint8_t  next;                                /**< 下一条的下标 */
    uint8_t  cred_ids[CTAP2_MAX_PENDING_ASSERTIONS][16]; /**< 各条的常驻凭据 ID */
} ctap2_ga_pending_t;

/**
 * @brief 建立一个待取状态
 *
 * @details
 * 传入参数：
 *   - p:      [in] 待取状态（active / deadline_us 由本函数填）
 *   - now_us: [in] 当前时刻（微秒）
 * 做哪些处理：拷贝进静态区并设置 deadline = now + 超时。count 为 0 或 1 时
 *            直接清空——只有一条时平台没有"下一条"可取。
 * 返回哪些值：无
 */
void ctap2_ga_pending_arm(const ctap2_ga_pending_t *p, int64_t now_us);

/**
 * @brief 取走下一条待取凭据
 *
 * @details
 * 传入参数：
 *   - now_us:     [in] 当前时刻（微秒）
 *   - out_cred_id: [out] 16 字节常驻凭据 ID
 * 做哪些处理：
 *   1. 无待取状态或已超时 → 返回 false（超时的同时清空）；
 *   2. 取出第 next 条并递增 next；
 *   3. 若这是最后一条，取出后立即清空——不能让平台在取完之后再拿到一条。
 * 返回哪些值：
 *   - true:  out_cred_id 有效
 *   - false: 没有可取的
 */
bool ctap2_ga_pending_take_next(int64_t now_us,
                                uint8_t out_cred_id[16]);

/**
 * @brief 读取待取状态的上下文（rpIdHash / clientDataHash / flags）
 *
 * @details
 * 传入参数：
 *   - now_us: [in] 当前时刻（微秒）
 *   - out:    [out] 拷贝出的状态
 * 做哪些处理：超时则先清空再返回 false。
 * 返回哪些值：
 *   - true:  有待取状态
 *   - false: 没有（或刚过期）
 */
bool ctap2_ga_pending_get(int64_t now_us, ctap2_ga_pending_t *out);

/**
 * @brief 清空待取状态
 *
 * @details
 * 传入参数：无
 * 做哪些处理：清零整个静态状态（含 cred_ids，它们是凭据标识）。
 * 返回哪些值：无
 */
void ctap2_ga_pending_clear(void);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_GA_PENDING_H */
