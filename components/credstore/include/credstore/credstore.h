/**
 * @file credstore.h
 * @brief 常驻凭据的持久化后端（NVS）
 *
 * @details
 * 本组件只做一件事：把 ctap2 交来的**不透明字节**按槽位存进独立的 NVS 分区
 * `fidocreds`，并能按槽位读回、删除、清空。
 *
 * 三条边界是刻意的：
 *
 *   1. **不认识记录内容**。记录的格式、加解密、完整性校验都在 ctap2 组件里
 *      （见 ctap2_resident.h）。这里只搬字节，所以换存储介质不影响协议层。
 *   2. **不认识 CTAP2**。本组件不包含 ctap2 的任何头文件，协议状态码由
 *      main/ctap2_glue.c 翻译。这样两个组件可以各自独立测试。
 *   3. **用独立分区**。不塞进默认的 `nvs`：那边只有 24 KiB，而且主密钥的
 *      历史清理逻辑依赖它的既有内容，不该被一个每注册一次就写一次的东西搅动。
 *
 * 为什么用 NVS 而不是自建裸分区记录：掉电一致性、磨损均衡、坏块与半写处理
 * 都是 IDF 已经做对的事情。本项目最不该冒的风险就是自己写一份 flash 日志结构。
 * 代价是每条约 32 字节的条目开销与页内碎片，在 512 KiB / 64 条的规模下毫无
 * 影响。
 *
 * **错误码约定**（调用方按这几个值翻译）：
 *   - `ESP_OK`             成功
 *   - `ESP_ERR_NOT_FOUND`  该槽位为空
 *   - `ESP_ERR_NO_MEM`     没有空闲槽位（存储已满）
 *   - `ESP_ERR_INVALID_ARG` 槽位越界或记录超长
 *   - 其余                 NVS 层面的读写失败
 *
 * @note 线程模型：假定调用方串行（当前是 CTAP2 单工作线程）。本组件不加锁。
 */

#ifndef CREDSTORE_H
#define CREDSTORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 槽位总数。必须与 ctap2 侧的 CTAP2_STORE_MAX_SLOTS 一致（由组装点的断言锁住）。 */
#define CREDSTORE_MAX_SLOTS 64u

/** 单条记录的字节上限。必须与 ctap2 侧的 CTAP2_STORE_RECORD_MAX 一致。 */
#define CREDSTORE_RECORD_MAX 352u

/** 分区与命名空间的名称 */
#define CREDSTORE_PARTITION "fidocreds"
#define CREDSTORE_NAMESPACE "cred"

/**
 * @brief 挂载凭据分区并打开命名空间
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. nvs_flash_init_partition("fidocreds")；
 *   2. nvs_open_from_partition(...) 打开命名空间。
 *
 * **分区不可用时绝不自动擦除**：那会静默丢掉用户的全部常驻凭据。此时返回
 * 错误，组装点据此**不注入**存储后端，设备如实降级为"无状态认证器"
 * （GetInfo 报 rk=false），而不是带着一个半坏的存储继续跑。
 * 唯一的恢复手段是用户显式执行 authenticatorReset（见 credstore_erase_all）。
 *
 * 分区不存在（只刷了 app、没刷分区表）也要能走到这里并给出可诊断的错误，
 * 而不是崩溃或反复重启。
 * 返回哪些值：
 *   - ESP_OK: 就绪
 *   - ESP_ERR_NOT_FOUND: 分区表里没有 fidocreds
 *   - 其余: NVS 初始化或打开命名空间失败
 */
esp_err_t credstore_init(void);

/**
 * @brief 查询存储是否已就绪
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回 credstore_init() 是否成功过。
 * 返回哪些值：true = 可以调用其余接口
 */
bool credstore_is_ready(void);

/**
 * @brief 分配一个空闲槽位（只查询，不预留）
 *
 * @details
 * 传入参数：
 *   - out_slot: [out] 编号最小的空闲槽位
 * 做哪些处理：从 0 开始逐个试读，返回第一个没有记录的槽位。
 *
 * 只查询不预留是安全的：CTAP2 的请求是串行处理的，从"查到"到"写入"之间
 * 不会有第二个请求插进来。
 * 返回哪些值：
 *   - ESP_OK: 成功
 *   - ESP_ERR_NO_MEM: 64 个槽位全满
 *   - 其余: 读写失败
 */
esp_err_t credstore_alloc_slot(uint16_t *out_slot);

/**
 * @brief 写入并提交一条记录
 *
 * @details
 * 传入参数：
 *   - slot: [in] 槽位号
 *   - blob / len: [in] 记录字节
 * 做哪些处理：nvs_set_blob + nvs_commit。
 *
 * **返回 ESP_OK 即代表已经落盘**，不是写进缓存。调用方（MakeCredential）
 * 只有在拿到 ESP_OK 之后才会把凭据 ID 回给平台；否则平台会存下一个设备上
 * 根本不存在的凭据，直到下次登录才暴露。
 * 返回哪些值：
 *   - ESP_OK: 已落盘
 *   - ESP_ERR_INVALID_ARG: 槽位越界或 len 非法
 *   - 其余: NVS 写入失败
 */
esp_err_t credstore_put(uint16_t slot, const uint8_t *blob, size_t len);

/**
 * @brief 读取指定槽位的记录
 *
 * @details
 * 传入参数：
 *   - slot: [in] 槽位号
 *   - out / cap: [out] 输出缓冲及容量
 *   - out_len: [out] 实际长度
 * 做哪些处理：先取长度再读内容；长度超出 cap 时返回 ESP_ERR_INVALID_SIZE，
 *            **不做部分读取**（半条记录对上层毫无意义）。
 * 返回哪些值：
 *   - ESP_OK: 成功
 *   - ESP_ERR_NOT_FOUND: 该槽位为空
 *   - ESP_ERR_INVALID_SIZE: 记录比 out 缓冲大
 *   - 其余: 读写失败
 */
esp_err_t credstore_get(uint16_t slot, uint8_t *out, size_t cap, size_t *out_len);

/**
 * @brief 删除指定槽位的记录
 *
 * @details
 * 传入参数：
 *   - slot: [in] 槽位号
 * 做哪些处理：nvs_erase_key + nvs_commit。
 * 返回哪些值：
 *   - ESP_OK: 已删除
 *   - ESP_ERR_NOT_FOUND: 该槽位本来就空
 *   - 其余: 写入失败
 */
esp_err_t credstore_remove(uint16_t slot);

/**
 * @brief 清空全部记录（authenticatorReset 的底层）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：**擦除整个 fidocreds 分区再重建**（不做逐键删除）。
 *
 * 为什么不分情况处理：
 *   - 逐键删除无法做到全有或全无。中途失败时已删的键留在页缓存里，会被
 *     下一次普通 commit 顺带落盘，造成"设备上没有、平台仍持有"的永久不一致；
 *   - 存储没能挂载时（分区损坏 / 版本不符）逐键路径根本走不到，而那正是
 *     reset 唯一能救回来的场景。
 * 分区只存常驻凭据，整块擦除不波及别的东西。这是唯一"允许擦除"的路径，
 * 而且必须由用户在主机上显式发起 reset 才会走到——credstore_init() 绝不会
 * 替用户做这个决定。
 *
 * 失败时存储保持"未就绪"（`credstore_is_ready()` 返回 false），再次 reset
 * 会从头重试整个流程，因此不存在"擦了一半"的中间态。
 * 返回哪些值：
 *   - ESP_OK: 已清空，可以立即写入
 *   - 其余: 擦除或重建失败
 */
esp_err_t credstore_erase_all(void);

#ifdef __cplusplus
}
#endif

#endif /* CREDSTORE_H */
