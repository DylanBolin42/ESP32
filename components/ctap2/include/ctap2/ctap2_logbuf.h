/**
 * @file ctap2_logbuf.h
 * @brief 把 esp_log 的输出留在内存环形缓冲里，供主机经 USB 取回
 * @details
 * 为什么需要它：CTAPHID 一旦启用，USB 口就不再是串口控制台，而本板又没有接
 * UART0 的适配器，于是设备变成"哑"的——出问题时只能从主机侧猜。
 *
 * 这一层把每条 esp_log 同时存一份在内存里，主机通过 CTAPHID 的厂商自定义命令
 * （0x40，Chrome 不会使用这一区段）把它取走。于是调试信息仍然经同一条 USB 线
 * 可达，不需要额外硬件。
 *
 * 缓冲区是**有损**的：写满后丢弃最旧的字节。宁可丢早期的日志，也不要为了
 * 保留全部而阻塞或分配内存——记住日志的路径本身绝不能再出问题。
 */

#ifndef CTAP2_LOGBUF_H
#define CTAP2_LOGBUF_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 环形缓冲容量（字节）。
 *  4 KB 装不下一整段启动日志：中文按 UTF-8 每字 3 字节，一条普通日志就六七十字节，
 *  实测启动段约 40 行，前几行会在取回之前被自己的后续输出挤掉。16 KB 留足余量，
 *  代价只是 12 KB .bss。 */
#define CTAP2_LOGBUF_SIZE 16384

/**
 * @brief 安装日志钩子
 *
 * @details
 * 传入参数：无
 * 做哪些处理：把 esp_log 的 vprintf 换成自己的实现（保留原输出，只是多存一份）。
 *            可重复调用，只有第一次生效。
 * 返回哪些值：无
 */
void ctap2_logbuf_install(void);

/**
 * @brief 取出尚未被读走的日志
 *
 * @details
 * 传入参数：
 *   - out: [out] 输出缓冲
 *   - cap: [in] 缓冲容量
 * 做哪些处理：按写入顺序拷出最多 cap 字节，并把它们标记为已交付（下次不再返回）。
 *            因此这是一个"读取即消费"的接口，主机反复调用即可拿到增量日志。
 * 返回哪些值：
 *   - 实际拷出的字节数；为 0 表示此刻没有新日志
 */
size_t ctap2_logbuf_read(uint8_t *out, size_t cap);

/**
 * @brief 从指定游标处读取日志，但不消费
 *
 * @details
 * 传入参数：
 *   - cursor: [in,out] 读取位置。首次调用前应置 0；函数会把它推进到已读末尾。
 *   - out: [out] 输出缓冲
 *   - cap: [in] 缓冲容量
 * 做哪些处理：与 ctap2_logbuf_read() 的区别在于**不改变"已交付"游标**，
 *            因此可以有第二个消费者（例如把日志镜像到 flash 的那个任务）
 *            与主机取日志互不干扰。
 *            若游标落在已被覆盖的区域，会被抬到仍然保留的最老字节处——
 *            丢掉的日志读不回来，硬读只会得到被覆盖后的垃圾。
 * 返回哪些值：
 *   - 实际拷出的字节数；为 0 表示游标已经追上了写入位置
 */
size_t ctap2_logbuf_peek(uint32_t *cursor, uint8_t *out, size_t cap);

/**
 * @brief 直接写入一段文本（非格式化）
 *
 * @details
 * 传入参数：
 *   - s: [in] 以 NUL 结尾的文本
 * 做哪些处理：逐字节追加进环形缓冲，不经 esp_log。用于在不适合格式化的场合
 *            （例如已经在日志钩子里）补一条记录。
 * 返回哪些值：无
 */
void ctap2_logbuf_write(const char *s);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_LOGBUF_H */
