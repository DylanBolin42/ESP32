/**
 * @file ctap2_env.h
 * @brief CTAP2 组件与外部环境的接缝（由集成方注入）
 * @details
 * CTAP2 协议要求认证器做两件它自己无从知道"怎么做"的事：
 *
 *   1. **确认用户在场**（user presence）。可以是按键、触摸屏上的确认按钮、
 *      电容触摸……组件不该知道板子上有什么。若没有这一环，任何人只要能让
 *      浏览器发出请求就能无声地签名，认证器的全部意义就没了。
 *   2. **取得设备主密钥**（MKEK）。它必须持久保存且不可被读出设备，究竟存
 *      在 NVS、eFuse HMAC 块还是安全元件，是硬件决定的。
 *
 * 因此本组件把这两件事做成回调：ctap2 不认识 NVS，也不认识 GPIO，只认识
 * 这两个函数指针。这样分层约束（App → Service → HAL → Driver → Board）得以
 * 保持——是 main 这个组装点去认识 hal_layer/button_hal 与 nvs_flash，
 * 而不是协议实现去认识它们。
 *
 * **未注入回调时的行为**：用户到场回调缺失时，需要到场才能完成的命令一律
 * 拒绝并返回 CTAP2_ERR_OPERATION_DENIED，绝不"默认放行"。这条是刻意的：
 * 一个忘记注入回调的构建必须是**不可用**的，而不是**无声地不安全**的。
 */

#ifndef CTAP2_ENV_H
#define CTAP2_ENV_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 主密钥长度（AES-256）。必须与组件内部 CTAP2_MKEK_LEN 一致，由编译期断言保证。 */
#define CTAP2_MASTER_KEY_LEN 32

/** 单次用户到场确认的等待上限（毫秒） */
#define CTAP2_UP_TIMEOUT_MS 30000

/**
 * @brief 用户到场确认的结果
 * @details 区分"拒绝"与"超时"不是为了文案好看：CTAP2 对两者规定了不同的
 *          状态码（OPERATION_DENIED 与 USER_ACTION_TIMEOUT），平台据此决定
 *          是提示用户"你拒绝了"还是"设备没反应"，合并处理会让浏览器给出
 *          错误的解释。
 */
typedef enum {
    CTAP2_UP_CONFIRMED = 0, /**< 用户已确认 */
    CTAP2_UP_DENIED,        /**< 用户明确拒绝 */
    CTAP2_UP_TIMEOUT,       /**< 等待超时，用户未作出反应 */
    CTAP2_UP_CANCELLED,     /**< 主机取消了这次操作（如浏览器里点了"取消"） */
} ctap2_up_result_t;

/**
 * @brief 用户到场确认回调
 *
 * @details
 * 传入参数：
 *   - timeout_ms: [in] 最长等待时间（毫秒）
 * 做哪些处理：由集成方实现。应当阻塞直到用户确认、明确拒绝或超时。
 *            实现**不得**在用户无动作时返回"确认"。
 * 返回哪些值：
 *   - CTAP2_UP_CONFIRMED: 用户确认
 *   - CTAP2_UP_DENIED: 用户拒绝
 *   - CTAP2_UP_TIMEOUT: 超过 timeout_ms 仍无动作
 */
typedef ctap2_up_result_t (*ctap2_user_presence_fn)(uint32_t timeout_ms);

/**
 * @brief 主密钥载入回调
 *
 * @details
 * 传入参数：
 *   - out: [out] 32 字节输出缓冲
 * 做哪些处理：由集成方从自己的持久化介质中读出主密钥。
 * 返回哪些值：
 *   - true: 成功读出 32 字节
 *   - false: 尚未写入过主密钥（首次启动），或读取失败。
 *            返回 false 时上层会以 CTAP2_ERR_PROCESSING 拒绝请求，
 *            集成方应先用 ctap2_provision_master_key() 生成并持久化。
 */
typedef bool (*ctap2_mkek_load_fn)(uint8_t out[CTAP2_MASTER_KEY_LEN]);

/**
 * @brief 注入用户到场确认回调
 *
 * @details
 * 传入参数：
 *   - fn: [in] 回调函数；传 NULL 表示摘除
 * 做哪些处理：记录回调指针。应在处理任何 CTAP2 请求之前调用。
 */
void ctap2_set_user_presence_handler(ctap2_user_presence_fn fn);

/**
 * @brief 注入主密钥载入回调
 *
 * @details
 * 传入参数：
 *   - fn: [in] 回调函数；传 NULL 表示摘除
 * 做哪些处理：记录回调指针。应在处理任何 CTAP2 请求之前调用。
 */
void ctap2_set_master_key_loader(ctap2_mkek_load_fn fn);

/* ========================================================================= */
/*                      CTAPHID 传输帧的发送出口（可选）                      */
/* ========================================================================= */

/** CTAPHID 固定报文长度：USB HID 中断端点一包 64 字节，无处可改 */
#define CTAP2_HID_REPORT_SIZE 64

/**
 * @brief CTAPHID 报文的发送回调
 *
 * @details
 * 传入参数：
 *   - report: [in] 恰好 CTAP2_HID_REPORT_SIZE 字节的一包报文
 *   - timeout_ms: [in] 等待发送端点可用的上限
 * 做哪些处理：由集成方把这一包交给 USB HID 中断端点发出。因为端点一次只能
 *            挂一包，发送方必须**阻塞等待上一包发完**再发下一包，所以这里
 *            需要一个超时而不是"尽力而为"——不然 CTAPHID 的分包会静默丢包，
 *            表现为主机侧随机收到半条消息，极难定位。
 *            超时后返回 false，调用方会放弃本次响应（主机随后超时重试）。
 * 返回哪些值：
 *   - true: 已提交发送
 *   - false: 超时或 USB 未就绪
 */
typedef bool (*ctap2_hid_write_fn)(const uint8_t *report, uint32_t timeout_ms);

/**
 * @brief 注入 CTAPHID 报文发送回调
 *
 * @details
 * 传入参数：
 *   - fn: [in] 回调函数；传 NULL 表示摘除
 * 做哪些处理：记录回调指针。未注入时 CTAPHID 层会拒绝启动而不是空转。
 */
void ctap2_set_hid_writer(ctap2_hid_write_fn fn);

/**
 * @brief 生成一枚新的设备主密钥
 *
 * @details
 * 传入参数：
 *   - out: [out] 32 字节输出缓冲
 * 做哪些处理：从组件的 DRBG 取 32 字节随机数。**生成后必须由集成方持久化**，
 *            本函数不落盘。之所以由组件提供而不让集成方自己调 esp_fill_random，
 *            是为了让设备上的所有密钥材料同源，便于审计"随机数从哪来"。
 * 返回哪些值：
 *   - true: 成功
 *   - false: 密码学子系统尚未初始化
 */
bool ctap2_provision_master_key(uint8_t out[CTAP2_MASTER_KEY_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_ENV_H */
