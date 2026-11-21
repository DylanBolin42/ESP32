/**
 * @file ble_hal.h
 * @brief 蓝牙低功耗（BLE）硬件抽象层接口
 *
 * @details
 * 本文件是**唯一**允许包含 NimBLE 头文件的边界：`ble_hal.c` 内部直接使用
 * `ble_gap_*` 等 NimBLE API，对外只暴露普通 C 结构体与 esp_err_t。
 * Service 与 App 层因此不依赖 NimBLE 的类型与生命周期。
 *
 * 当前能力：作为 central 角色扫描可连接外设、连接一条地址、断开。
 * 扫描结果由 HAL 自己维护（去重、最多 16 条），通过快照接口拷给上层——
 * 内部表由 NimBLE 主机任务写入、主任务读取，两者之间用临界区保护。
 */

#ifndef BLE_HAL_H
#define BLE_HAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 扫描结果最大条目数（界面列表也按这个上限分配快照） */
#define BLE_HAL_MAX_RESULTS 16
/** 设备名缓冲长度（含结尾 NUL）；GAP 名称通常不超过 29 字节 */
#define BLE_HAL_NAME_MAX    32

/**
 * @brief 一条扫描结果
 *
 * @details 地址按 NimBLE 的小端顺序保存（addr[0] 是最低位），显示时需反向。
 */
typedef struct {
    uint8_t addr[6];      /**< 6 字节 BLE 地址（小端） */
    uint8_t addr_type;    /**< 地址类型（BLE_ADDR_PUBLIC / BLE_ADDR_RANDOM） */
    bool    connectable;  /**< 广播是否可连接；本 HAL 只收录可连接设备 */
    int8_t  rssi;         /**< 最近一次广播/扫描响应的 RSSI（dBm） */
    char    name[BLE_HAL_NAME_MAX]; /**< 名称；没有则为空串 */
} ble_hal_device_t;

/**
 * @brief 初始化 BLE 控制器与 NimBLE 主机
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 调用 nimble_port_init() 初始化控制器和主机；
 *   2. 挂接主机同步/复位回调，启动 NimBLE FreeRTOS 主机任务；
 *   3. 重复调用无副作用，首次失败的结果会被记住，不会反复重试。
 * 返回哪些值：
 *   - ESP_OK: 已初始化（或此前已成功初始化）
 *   - ESP_FAIL: 控制器/主机初始化失败，后续所有接口返回 ESP_ERR_INVALID_STATE
 * @note 初始化是异步的：返回 ESP_OK 时主机可能尚未与控制器同步，
 *       此时 ble_hal_start_scan() / ble_hal_connect() 会返回
 *       ESP_ERR_INVALID_STATE，稍后重试即可。
 */
esp_err_t ble_hal_init(void);

/**
 * @brief 开始扫描可连接的 BLE 外设
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 清空上一次的扫描结果；
 *   2. 用主动扫描（active scan）接收广播与扫描响应，这样能拿到设备名；
 *   3. 在 NimBLE 回调里按地址去重，只收录可连接广播，最多 16 条。
 * 返回哪些值：
 *   - ESP_OK: 扫描已启动（或本来就在扫描）
 *   - ESP_ERR_INVALID_STATE: HAL 未初始化，或主机尚未同步
 *   - ESP_FAIL: NimBLE 启动扫描失败
 */
esp_err_t ble_hal_start_scan(void);

/**
 * @brief 停止扫描
 *
 * @details
 * 传入参数：无
 * 做哪些处理：取消进行中的发现流程；已经停止时直接返回成功。
 * 返回哪些值：
 *   - ESP_OK: 已停止（或本来就没在扫描）
 *   - ESP_ERR_INVALID_STATE: HAL 未初始化
 *   - ESP_FAIL: NimBLE 取消失败
 */
esp_err_t ble_hal_stop_scan(void);

/**
 * @brief 连接一个扫描到的地址
 *
 * @details
 * 传入参数：
 *   - addr: [in] 6 字节地址（小端，来自 ble_hal_device_t.addr）
 *   - addr_type: [in] 地址类型（来自 ble_hal_device_t.addr_type）
 * 做哪些处理：保存目标地址与名称，调用 ble_gap_connect() 发起连接；
 *             超时时间固定 15 秒，由 NimBLE 与 Service 两层共同兜底。
 * 返回哪些值：
 *   - ESP_OK: 连接流程已发起，结果通过 ble_hal_is_connected() 观察
 *   - ESP_ERR_INVALID_ARG: addr 为空
 *   - ESP_ERR_INVALID_STATE: HAL 未初始化/未同步，或已有连接/正在连接
 *   - ESP_FAIL: NimBLE 发起连接失败
 */
esp_err_t ble_hal_connect(const uint8_t addr[6], uint8_t addr_type);

/**
 * @brief 断开连接，或取消正在进行的连接
 *
 * @details
 * 传入参数：无
 * 做哪些处理：已连接时调用 ble_gap_terminate()；正在连接时调用
 *             ble_gap_conn_cancel()。两种状态都不存在时直接返回成功。
 * 返回哪些值：
 *   - ESP_OK: 已发出断开/取消请求（或本来就没有连接）
 *   - ESP_ERR_INVALID_STATE: HAL 未初始化
 *   - ESP_FAIL: NimBLE 调用失败
 */
esp_err_t ble_hal_disconnect(void);

/**
 * @brief 查询当前是否已建立连接
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读取内部连接状态（临界区保护），不访问 NimBLE。
 * 返回哪些值：
 *   - true: 已连接
 *   - false: 未连接或正在连接
 */
bool ble_hal_is_connected(void);

/**
 * @brief 查询当前是否正在建立连接
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读取内部标志（临界区保护）。连接尝试结束（成功或失败）后
 *             本函数返回 false；成功时 ble_hal_is_connected() 同时为 true。
 * 返回哪些值：
 *   - true: 已发起连接、等待结果
 *   - false: 没有正在进行的连接尝试
 */
bool ble_hal_is_connecting(void);

/**
 * @brief 读取当前连接设备的名称
 *
 * @details
 * 传入参数：
 *   - buf / capacity: [out] 输出缓冲与容量
 * 做哪些处理：拷贝连接时从扫描表里记下的名称（可能为空串）。
 * 返回哪些值：
 *   - ESP_OK: 已连接，buf 已填写（可能是空串）
 *   - ESP_ERR_INVALID_ARG: buf 为空或容量为 0
 *   - ESP_ERR_INVALID_STATE: 当前未连接
 */
esp_err_t ble_hal_get_connected_name(char *buf, size_t capacity);

/**
 * @brief 复制一份扫描结果快照
 *
 * @details
 * 传入参数：
 *   - out: [out] 结果数组
 *   - capacity: [in] out 能容纳的条目数
 *   - out_count: [out] 实际写入的条目数（不超过 capacity）
 * 做哪些处理：在临界区内把内部结果表 memcpy 到调用方缓冲，不交出内部指针。
 *             结果按发现顺序排列，同一地址只保留一条（后续广播更新 RSSI/名称）。
 * 返回哪些值：
 *   - ESP_OK: 快照已复制（结果可能为 0 条）
 *   - ESP_ERR_INVALID_ARG: out 或 out_count 为空
 *   - ESP_ERR_INVALID_STATE: HAL 未初始化
 */
esp_err_t ble_hal_get_scan_results(ble_hal_device_t *out, size_t capacity,
                                   size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif // BLE_HAL_H
