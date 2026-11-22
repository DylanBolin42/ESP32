/**
 * @file BleService.h
 * @brief 蓝牙（BLE central）服务接口
 *
 * @details
 * App 层不得包含 hal_layer/ 或 NimBLE 头文件，扫描结果与连接状态因此都经
 * 本服务以普通 C 结构体暴露。本服务负责：
 *   - 在 services_init_all() 里初始化 BLE HAL；
 *   - 维护 OFF / IDLE / SCANNING / CONNECTING / CONNECTED 五态；
 *   - 给 15 秒连接超时兜底（由 ble_service_poll() 每秒节流推进）；
 *   - 连接建立时发布 EVENT_NETWORK_CONNECTED（无载荷）。
 *
 * 线程：getter 可从任意任务调用（内部临界区）；start/stop/connect/disconnect
 * 与 poll 建议只在主任务（App 的 update/onEvent 路径）调用。
 */

#ifndef BLE_SERVICE_H
#define BLE_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 扫描结果最大条目数；与 HAL 的上限一致 */
#define BLE_SERVICE_MAX_DEVICES 16
/** 设备名缓冲长度（含结尾 NUL） */
#define BLE_SERVICE_NAME_MAX    32
/** 连接超时（毫秒）：超过后回到 IDLE */
#define BLE_SERVICE_CONNECT_TIMEOUT_MS 15000
/** 状态轮询节流间隔（毫秒） */
#define BLE_SERVICE_POLL_INTERVAL_MS   1000

/**
 * @brief BLE 服务状态
 */
typedef enum {
    BLE_SERVICE_OFF = 0,   /**< HAL 初始化失败，蓝牙不可用 */
    BLE_SERVICE_IDLE,      /**< 就绪但未扫描/未连接 */
    BLE_SERVICE_SCANNING,  /**< 正在扫描 */
    BLE_SERVICE_CONNECTING,/**< 已发起连接，等待结果 */
    BLE_SERVICE_CONNECTED, /**< 已连接 */
} ble_service_state_t;

/**
 * @brief 一条扫描结果（服务层快照）
 */
typedef struct {
    uint8_t addr[6];      /**< 6 字节地址（小端，addr[0] 为最低位） */
    uint8_t addr_type;    /**< 地址类型 */
    bool    connectable;  /**< 是否可连接 */
    int8_t  rssi;         /**< RSSI（dBm） */
    char    name[BLE_SERVICE_NAME_MAX]; /**< 名称；没有则为空串 */
} ble_service_device_t;

/**
 * @brief 初始化蓝牙服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 调用 ble_hal_init()（幂等；hal_init_all() 已失败时不会重复初始化）；
 *   2. 成功则状态置 IDLE，失败则置 OFF，并记录一次警告。
 * 返回哪些值：
 *   - ESP_OK: 蓝牙可用
 *   - ESP_FAIL: BLE HAL 不可用（设备其余功能不受影响）
 * @note 必须在 hal_init_all() 之后调用。
 */
esp_err_t ble_service_init(void);

/**
 * @brief 推进状态机（连接观察与超时）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：最多每 BLE_SERVICE_POLL_INTERVAL_MS 执行一次：
 *   - HAL 报告已连接而本服务还在 CONNECTING → 进入 CONNECTED 并发布
 *     EVENT_NETWORK_CONNECTED；
 *   - 连接后对端断开 → 回到 IDLE；
 *   - CONNECTING 超过 15 秒仍未连上 → 取消连接、回到 IDLE 并记录原因。
 * 返回哪些值：无
 * @note App 每帧调用即可，节流在本函数内部完成；不要每帧自行判断状态。
 */
void ble_service_poll(void);

/**
 * @brief 读取当前状态
 *
 * @details
 * 传入参数：无
 * 做哪些处理：临界区读一个枚举值，可从任意任务调用。
 * 返回哪些值：当前状态
 */
ble_service_state_t ble_service_get_state(void);

/**
 * @brief 开始扫描
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   - OFF/未同步：返回错误；
 *   - 已在扫描：直接返回 ESP_OK；
 *   - CONNECTING/CONNECTED：拒绝（先断开）；
 *   - 否则清空 HAL 结果表并启动扫描。
 * 返回哪些值：
 *   - ESP_OK: 已进入 SCANNING
 *   - ESP_ERR_INVALID_STATE: 当前状态或 HAL 未就绪
 *   - 其它: HAL 返回的错误码
 */
esp_err_t ble_service_start_scan(void);

/**
 * @brief 停止扫描
 *
 * @details
 * 传入参数：无
 * 做哪些处理：非 SCANNING 时直接返回 ESP_OK；否则停止 HAL 扫描并回 IDLE。
 * 返回哪些值：
 *   - ESP_OK: 已停止
 *   - 其它: HAL 返回的错误码
 */
esp_err_t ble_service_stop_scan(void);

/**
 * @brief 连接扫描列表中的一台设备
 *
 * @details
 * 传入参数：
 *   - device: [in] 来自 ble_service_get_scan_results() 快照的条目
 * 做哪些处理：
 *   1. 若正在扫描则先停止；
 *   2. 按地址发起连接，状态进入 CONNECTING，记录起始时刻；
 *   3. 连接结果由 ble_service_poll() 观察。
 * 返回哪些值：
 *   - ESP_OK: 已发起连接
 *   - ESP_ERR_INVALID_ARG: device 为空
 *   - ESP_ERR_INVALID_STATE: 当前已在连接/已连接，或 HAL 未就绪
 *   - 其它: HAL 返回的错误码
 */
esp_err_t ble_service_connect(const ble_service_device_t *device);

/**
 * @brief 断开连接或取消正在进行的连接
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 HAL 断开，状态回 IDLE；本来就没有连接时直接返回成功。
 * 返回哪些值：
 *   - ESP_OK: 已断开（或本来就没有连接）
 *   - 其它: HAL 返回的错误码
 */
esp_err_t ble_service_disconnect(void);

/**
 * @brief 复制一份扫描结果快照
 *
 * @details
 * 传入参数：
 *   - out: [out] 结果数组
 *   - capacity: [in] 数组容量
 *   - out_count: [out] 实际写入条目数
 * 做哪些处理：从 HAL 取快照并转换成服务层结构体，不向 App 暴露 HAL 类型。
 * 返回哪些值：
 *   - ESP_OK: 快照已复制（可能为 0 条）
 *   - ESP_ERR_INVALID_ARG: out 或 out_count 为空
 *   - 其它: HAL 返回的错误码
 */
esp_err_t ble_service_get_scan_results(ble_service_device_t *out, size_t capacity,
                                       size_t *out_count);

/**
 * @brief 读取当前连接设备的名称
 *
 * @details
 * 传入参数：
 *   - buf / capacity: [out] 输出缓冲与容量
 * 做哪些处理：转发 HAL 的连接名；未连接时返回错误并把 buf 置空串。
 * 返回哪些值：
 *   - ESP_OK: 已连接，buf 已填写（可能是空串）
 *   - ESP_ERR_INVALID_ARG: 参数非法
 *   - ESP_ERR_INVALID_STATE: 当前未连接
 */
esp_err_t ble_service_get_connected_name(char *buf, size_t capacity);

/**
 * @brief 取当前状态对应的短文本（界面用）
 *
 * @details
 * 传入参数：
 *   - buf / capacity: [out] 输出缓冲与容量
 * 做哪些处理：写入英文短状态："Off" / "Idle" / "Scanning" /
 *             "Connecting..." / "Connected"。
 * 返回哪些值：
 *   - ESP_OK: 写入成功
 *   - ESP_ERR_INVALID_ARG: buf 为空或容量为 0
 */
esp_err_t ble_service_get_status_text(char *buf, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif // BLE_SERVICE_H
