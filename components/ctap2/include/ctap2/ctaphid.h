/**
 * @file ctaphid.h
 * @brief CTAPHID 传输层：把 USB HID 上的 64 字节包还原成 CTAP2 消息
 * @details
 * 分层位置：
 *
 *   usb_hal (TinyUSB HID) ──64 字节包──→ ctaphid ──CTAP2 消息──→ ctap2_process()
 *
 * CTAPHID 是 CTAP2 与 CTAP1 共用的**传输**协议，解决的是"USB HID 中断端点一次
 * 只能搬 64 字节"这一件事：长消息被切成一个初始化包加若干续包，本层负责重组与
 * 分包。它不理解消息内容，也不碰硬件——收发两端都由集成方注入（见 ctap2_env.h
 * 的 ctap2_hid_write_fn，以及下面的 ctaphid_on_report）。
 *
 * 为什么不在 HAL 里做：HAL 只管"把 64 字节搬进搬出"，而分包的顺序、序号、
 * 通道号这些是协议语义。把它们混进 HAL 会让 HAL 依赖 CTAP2 的命令码。
 */

#ifndef CTAPHID_H
#define CTAPHID_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "ctap2/ctap2.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/*                              协议常量                                     */
/* ========================================================================= */

/** 一包固定 64 字节——USB HID 中断端点的报文长度，协议层面没有商量的余地 */
#define CTAPHID_PACKET_SIZE 64

/** 初始化包的数据区长度：64 - CID(4) - CMD(1) - BCNT(2) */
#define CTAPHID_INIT_DATA_SIZE 57

/** 续包的数据区长度：64 - CID(4) - SEQ(1) */
#define CTAPHID_CONT_DATA_SIZE 59

/* 命令码 */
#define CTAPHID_CMD_PING      0x01  /**< 回显，用于测链路 */
#define CTAPHID_CMD_MSG       0x03  /**< CTAP1/U2F 消息（本实现不支持） */
#define CTAPHID_CMD_LOCK      0x04  /**< 通道锁（不支持） */
#define CTAPHID_CMD_INIT      0x06  /**< 通道分配 */
#define CTAPHID_CMD_WINK      0x08  /**< 闪烁提示（不支持） */
#define CTAPHID_CMD_CBOR      0x10  /**< CTAP2 消息 */
#define CTAPHID_CMD_CANCEL    0x11  /**< 撤销当前请求 */
#define CTAPHID_CMD_KEEPALIVE 0x3B  /**< 保活（仅设备→主机） */
#define CTAPHID_CMD_ERROR     0x3F  /**< 错误（仅设备→主机） */
#define CTAPHID_CMD_VENDOR_LOG 0x40 /**< 厂商自定义：取回设备日志（见下） */

/* 初始化包的 CMD 字段带这一位；续包的第 5 字节是序号，不带 */
#define CTAPHID_TYPE_INIT 0x80

/* KEEPALIVE 的状态字节 */
#define CTAPHID_STATUS_PROCESSING 0x01  /**< 正在处理 */
#define CTAPHID_STATUS_UPNEEDED   0x02  /**< 正在等用户碰一下设备 */

/* CTAPHID_ERROR 携带的错误码。
   注意它们与 CTAP1 的错误码是同一套数值——这是规范刻意的复用，客户端拿到
   CTAPHID_ERROR 后直接当作 CTAP 状态码处理（python-fido2 就是这么做的）。
   因此这里只给名字，不另立数值体系，免得将来有人"顺手"把它们改成另一套。 */
#define CTAPHID_ERR_INVALID_CMD     0x01 /**< 命令不支持 */
#define CTAPHID_ERR_INVALID_PAR     0x02 /**< 参数非法 */
#define CTAPHID_ERR_INVALID_LEN     0x03 /**< 长度非法 */
#define CTAPHID_ERR_INVALID_SEQ     0x04 /**< 序号错乱 */
#define CTAPHID_ERR_MSG_TIMEOUT     0x05 /**< 消息超时 */
#define CTAPHID_ERR_CHANNEL_BUSY    0x06 /**< 通道忙 */
#define CTAPHID_ERR_LOCK_REQUIRED   0x0A /**< 需要先加锁 */
#define CTAPHID_ERR_INVALID_CHANNEL 0x0B /**< 通道号无效 */
#define CTAPHID_ERR_OTHER           0x7F /**< 其它 */

/* 能力位，写在 INIT 响应里 */
#define CTAPHID_CAPABILITY_CBOR 0x04

/* 广播通道号：只用于 INIT */
#define CTAPHID_BROADCAST_CID 0xFFFFFFFFu

/* CTAPHID 自己的协议版本 */
#define CTAPHID_PROTOCOL_VERSION 2

/**
 * @brief 启动 CTAPHID 传输层
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 校验集成方是否已注入报文发送回调（未注入则拒绝启动）
 *   2. 建立两对队列与两个任务：一个做分包重组，一个跑 ctap2_process
 * 返回哪些值：
 *   - true: 已启动（重复调用只生效一次）
 *   - false: 未注入 ctap2_hid_write_fn，或任务创建失败
 */
bool ctaphid_start(void);

/**
 * @brief 交给 CTAPHID 一包来自 USB HID 的报文
 *
 * @details
 * 传入参数：
 *   - report: [in] 一包报文
 *   - len: [in] 字节数，必须等于 CTAPHID_PACKET_SIZE
 * 做哪些处理：仅入队后立即返回，不做任何解析。
 *
 * 之所以只入队：本函数由 TinyUSB 的任务调用，在它的回调里做重组+调用
 * ctap2_process（可能阻塞 30 秒等按键）会把整个 USB 栈拖死。解析全部放到
 * CTAPHID 自己的任务里做。
 * 返回哪些值：无
 */
void ctaphid_on_report(const uint8_t *report, size_t len);

/**
 * @brief 查询主机是否撤销了当前操作
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读取撤销标志。该标志在每次收到新的 CBOR 请求时清零，在收到
 *            CTAPHID_CANCEL 时置位。
 *
 * 存在的理由：ctap2_process() 会阻塞最多 30 秒等用户按按键，而浏览器里用户
 * 一点"取消"，主机就会发 CTAPHID_CANCEL。用户到场回调轮询本函数后可以立刻
 * 放弃，不必让用户白等满 30 秒。
 * 返回哪些值：
 *   - true: 主机已撤销
 *   - false: 未撤销
 */
bool ctaphid_cancel_requested(void);

#ifdef __cplusplus
}
#endif

#endif /* CTAPHID_H */
