/**
 * @file ctap2.h
 * @brief CTAP2 认证器核心接口（传输无关）
 * @details
 * 本组件的分层位置介于传输层与业务层之间：
 *
 *   usb_hal (TinyUSB/CTAPHID)  ─┐
 *                                ├─→  ctap2_process()  ─→  用户到场回调（ctap2_env.h，由 main/ctap2_glue.c 注入）
 *   串口调试通道 (开发期)        ─┘
 *
 * ctap2_process() 刻意做成纯函数：输入是完整的 CTAP2 请求字节（命令码 + CBOR
 * 参数），输出是状态码 + CBOR 响应。它不碰任何传输、不碰任何全局状态，因此
 * 同一份代码既能在 USB 上跑，也能在串口上跑——这正是本项目"先用串口把密码学
 * 调通、最后一步才切 USB"这一策略得以成立的前提。
 *
 * 本轮实现范围（按共识）：
 *   - authenticatorGetInfo          已实现
 *   - authenticatorMakeCredential   已实现（none attestation，仅 ES256）
 *   - authenticatorGetAssertion     已实现（从 allowList 中挑选本设备签发的凭据）
 *   - clientPIN / reset / getNextAssertion / selection  未实现，返回不支持
 *   - attestation 采用 none（不需要 AAGUID 证书链）
 *   - 仅 ES256 (COSE alg -7, P-256)
 */

#ifndef CTAP2_H
#define CTAP2_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/*                                 CTAP2 命令码                              */
/* ========================================================================= */
#define CTAP2_CMD_MAKE_CREDENTIAL     0x01  /**< authenticatorMakeCredential */
#define CTAP2_CMD_GET_ASSERTION       0x02  /**< authenticatorGetAssertion */
#define CTAP2_CMD_GET_INFO            0x04  /**< authenticatorGetInfo */
#define CTAP2_CMD_CLIENT_PIN          0x06  /**< authenticatorClientPIN (未实现) */
#define CTAP2_CMD_RESET               0x07  /**< authenticatorReset (未实现) */
#define CTAP2_CMD_GET_NEXT_ASSERTION  0x08  /**< authenticatorGetNextAssertion (未实现) */
#define CTAP2_CMD_SELECTION           0x0B  /**< authenticatorSelection (未实现) */

/* ========================================================================= */
/*                                 CTAP 状态码                               */
/*                                                                            */
/* 数值以 CTAP 2.1 规范为准，已用 python-fido2 的 CtapError 枚举逐条核对过。   */
/* 这类常量一旦写错，只会表现为"平台对错误的解释不对"，而不会编译报错，        */
/* 因此核对照抄是必要的：0x19 曾在本文件里被误标为 INVALID_CBOR_TYPE，         */
/* 0x23 被误标为 USER_ACTION_TIMEOUT，两个名字都挂到了错误的数值上。           */
/* ========================================================================= */
#define CTAP2_OK                            0x00  /**< 成功 */
#define CTAP1_ERR_INVALID_COMMAND           0x01  /**< 命令未实现 */
#define CTAP1_ERR_INVALID_PARAMETER         0x02  /**< 参数非法 */
#define CTAP1_ERR_INVALID_LENGTH            0x03  /**< 长度非法 */
#define CTAP1_ERR_INVALID_SEQ               0x04  /**< 消息序号错乱 */
#define CTAP1_ERR_TIMEOUT                   0x05  /**< 超时 */
#define CTAP1_ERR_CHANNEL_BUSY              0x06  /**< 通道忙 */

#define CTAP2_ERR_CBOR_UNEXPECTED_TYPE      0x11  /**< CBOR 类型不符 */
#define CTAP2_ERR_INVALID_CBOR              0x12  /**< CBOR 结构非法 */
#define CTAP2_ERR_MISSING_PARAMETER         0x14  /**< 缺少必需参数 */
#define CTAP2_ERR_LIMIT_EXCEEDED            0x15  /**< 超出容量上限 */
#define CTAP2_ERR_CREDENTIAL_EXCLUDED       0x19  /**< 凭据已在 excludeList 中 */
#define CTAP2_ERR_PROCESSING                0x21  /**< 内部处理失败 */
#define CTAP2_ERR_INVALID_CREDENTIAL        0x22  /**< 凭据 ID 非法 */
#define CTAP2_ERR_USER_ACTION_PENDING       0x23  /**< 正在等待用户动作 */
#define CTAP2_ERR_UNSUPPORTED_ALGORITHM     0x26  /**< 不支持的算法 */
#define CTAP2_ERR_OPERATION_DENIED          0x27  /**< 用户拒绝 */
#define CTAP2_ERR_KEY_STORE_FULL            0x28  /**< 常驻凭据存储已满 */
#define CTAP2_ERR_UNSUPPORTED_OPTION        0x2B  /**< 不支持的选项 */
#define CTAP2_ERR_INVALID_OPTION            0x2C  /**< 选项取值非法 */
#define CTAP2_ERR_KEEPALIVE_CANCEL          0x2D  /**< 被取消 */
#define CTAP2_ERR_NO_CREDENTIALS            0x2E  /**< 无可匹配凭据 */
#define CTAP2_ERR_USER_ACTION_TIMEOUT       0x2F  /**< 等待用户到场超时 */
#define CTAP2_ERR_NOT_ALLOWED               0x30  /**< 当前状态下不允许 */
#define CTAP2_ERR_PIN_INVALID               0x31  /**< PIN 错误 */
#define CTAP2_ERR_REQUEST_TOO_LARGE         0x39  /**< 请求过大 */
#define CTAP2_ERR_UP_REQUIRED               0x3B  /**< 需要用户到场 */

/** 本实现接受的 CTAP2 请求/响应净荷上限 */
#define CTAP2_MAX_MSG_SIZE  1024

/** COSE 算法标识：ES256（ECDSA over P-256 with SHA-256） */
#define COSE_ALG_ES256      (-7)

/**
 * @brief 本认证器的 AAGUID
 * @details 采用 attestation "none" 时，AAGUID 不参与信任链，仅用于标识设备型号。
 *          这里用一个可读的自定义值：ASCII "ESP3-S3Passkey!\0"。
 */
extern const uint8_t ctap2_aaguid[16];

/**
 * @brief 初始化 CTAP2 子系统
 *
 * @details
 * 传入参数：无
 * 做哪些处理：初始化密码学子系统（熵源、DRBG、P-256 曲线）。幂等，可重复调用。
 *            必须在处理任何需要密码学的命令之前调用；GetInfo 不依赖它，
 *            但 MakeCredential / GetAssertion 会。
 *            未初始化时这些命令返回 CTAP2_ERR_PROCESSING，**不会**退化成
 *            使用固定或可预测的密钥。
 * 返回哪些值：
 *   - true: 就绪
 *   - false: 初始化失败，或此前初始化已失败
 */
bool ctap2_init(void);

/**
 * @brief CTAP2 核心分发入口
 *
 * @details
 * 传入参数：
 *   - req: [in] 完整请求：第 1 字节为命令码，其后为 CBOR 编码的参数
 *   - req_len: [in] 请求字节数（含命令码）
 *   - resp: [out] 响应缓冲区，写入的是纯 CBOR 净荷（不含状态码字节）
 *   - resp_cap: [in] 响应缓冲区容量
 *   - resp_len: [out] 实际写入的净荷长度
 * 做哪些处理：
 *   1. 校验入参并取出命令码
 *   2. 按命令码分派到各命令的实现
 *   3. 各命令实现只负责往 resp 写 CBOR 净荷
 * 返回哪些值：
 *   - CTAP2_OK: 处理成功，resp/resp_len 有效
 *   - CTAP1_ERR_INVALID_LENGTH: 请求长度为 0 或与命令不符
 *   - CTAP1_ERR_INVALID_COMMAND: 命令未实现
 *   - 其余 CTAP2_ERR_*: 见各命令实现
 */
uint8_t ctap2_process(const uint8_t *req, size_t req_len,
                      uint8_t *resp, size_t resp_cap, size_t *resp_len);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_H */
