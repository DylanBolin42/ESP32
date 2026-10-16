/**
 * @file ctap2_logflash.h
 * @brief 把日志镜像到 flash 分区，供"USB 没起来"时事后取回
 * @details
 * 为什么还要有这一层：ctap2_logbuf 把日志留在 RAM 里、主机经 CTAPHID 取走，
 * 但这只在 USB 能工作时有意义——而最需要看日志的时刻，恰恰是 USB 起不来的时刻。
 * 那时设备既没有串口控制台（USB PHY 被占），又连不上 CTAPHID，等于完全失明。
 *
 * 镜像分区是**一次性线性写入**的：从分区头部开始顺序写，写满即止。不做环形回绕，
 * 因为读取发生在 ROM 下载模式下、由 esptool 整块读出，线性布局意味着读出来直接
 * 就是按时间排序的完整日志，不需要在脑子里做回绕还原。
 *
 * 读取方法（设备断电重启进下载模式后）：
 *   python -m esptool --chip esp32s3 -p <port> --before no_reset \
 *       read_flash <分区偏移> <分区大小> log.bin
 * 分区偏移见 partitions.csv，也可用 `idf.py partition-table` 打印。
 */

#ifndef CTAP2_LOGFLASH_H
#define CTAP2_LOGFLASH_H

#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 镜像分区名，必须与 partitions.csv 里的名字一致 */
#define CTAP2_LOGFLASH_PARTITION "ctaplog"

/**
 * @brief 心跳行的填充回调
 *
 * @details
 * 传入参数：
 *   - buf: [out] 输出缓冲
 *   - cap: [in] 缓冲容量
 * 做哪些处理：由集成方写入一段描述当前状态的文本（例如 USB 是否已枚举）。
 *
 * 存在的理由：心跳是判断"是应用死了还是只有 USB 死了"的关键证据。但如果把
 * USB 状态直接读进来，ctap2 组件就得认识 usb_hal——那就破坏了分层。改成回调，
 * 由 main 这个组装点提供答案。
 * 返回哪些值：无
 */
typedef void (*ctap2_logflash_status_fn)(char *buf, size_t cap);

/**
 * @brief 启动日志镜像
 *
 * @details
 * 传入参数：
 *   - status: [in] 心跳状态填充回调，可为 NULL
 * 做哪些处理：
 *   1. 找到镜像分区（找不到就如实失败，不静默降级）
 *   2. 擦除整块分区
 *   3. 写入一条含复位原因的启动标记行
 *   4. 建立任务，每 400 ms 把 RAM 日志缓冲里的新内容追加到分区
 * 返回哪些值：
 *   - true: 已启动
 *   - false: 分区不存在或擦除失败
 */
bool ctap2_logflash_start(ctap2_logflash_status_fn status);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_LOGFLASH_H */
