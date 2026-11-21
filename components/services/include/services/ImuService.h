/**
 * @file ImuService.h
 * @brief IMU 数据通道服务接口
 *
 * @details
 * App 层不得直接包含 `hal_layer/` 头文件，因此 IMU 读数必须经由本服务转交。
 * 本服务只负责取数与缓存，**不做任何物理运算或滤波**——重力投影、低通滤波、
 * 动画状态都属于 App 自己的呈现逻辑。
 *
 * 缓存语义：最近一次成功读数会被保留并带上时间戳。下一次读取若只是
 * "暂时没有新样本"（驱动返回 ESP_ERR_TIMEOUT），会返回缓存值并视为成功；
 * 真正的总线错误仍原样返回，同时也会把缓存值填进输出，方便调用方在降级
 * 显示时仍有数据可用。
 */

#ifndef IMU_SERVICE_H
#define IMU_SERVICE_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 一次 IMU 读数
 *
 * @details
 * 加速度单位为 m/s²（已包含重力），角速度单位为度/秒（dps）。
 * timestamp_ms 是本次读数被采样时的毫秒时基（esp_timer，32 位回绕）。
 */
typedef struct {
    float    accel_x;      /**< X 轴加速度，m/s² */
    float    accel_y;      /**< Y 轴加速度，m/s² */
    float    accel_z;      /**< Z 轴加速度，m/s² */
    float    gyro_x;       /**< X 轴角速度，dps */
    float    gyro_y;       /**< Y 轴角速度，dps */
    float    gyro_z;       /**< Z 轴角速度，dps */
    uint32_t timestamp_ms; /**< 采样时刻（毫秒时基） */
} imu_sample_t;

/**
 * @brief 初始化 IMU 数据服务
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转调 imu_hal_init()（驱动侧幂等）。HAL 已在 hal_init_all() 中
 *            尝试过一次，这里再调一次是为了让服务自身也能独立报告可用性。
 *            失败原因原样返回，由 services_init_all() 决定只告警不中止。
 * 返回哪些值：
 *   - ESP_OK: IMU 可用，imu_service_read() 可以取数
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未创建
 *   - ESP_ERR_NOT_FOUND: IMU 芯片无应答
 *   - 其它 esp_err_t: 驱动层初始化错误
 */
esp_err_t imu_service_init(void);

/**
 * @brief 查询 IMU 数据服务是否可用
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回最近一次 imu_service_init() 的结果；不访问 I2C 总线。
 * 返回哪些值：
 *   - true: 服务已成功初始化
 *   - false: 尚未初始化或初始化失败
 */
bool imu_service_is_ready(void);

/**
 * @brief 读取一次 IMU 数据（带最近一次成功读数缓存）
 *
 * @details
 * 传入参数：
 *   - out: [out] 输出读数；含采样时间戳
 * 做哪些处理：
 *   1. 校验输出指针与服务状态；
 *   2. 转调 imu_hal_read()；
 *   3. 成功时更新缓存与时间戳并返回；
 *   4. ESP_ERR_TIMEOUT（本次尚无新样本，不是故障）且已有缓存时，返回缓存
 *      并返回 ESP_OK；没有缓存时原样返回该错误；
 *   5. 其它错误：把缓存值（若有）填进 out 以便降级显示，但错误码原样
 *      返回，且只在错误状态切换时打一条警告，避免 100 Hz 刷屏。
 * 返回哪些值：
 *   - ESP_OK: 输出了一次有效读数（可能是刚刚采样，也可能是缓存）
 *   - ESP_ERR_INVALID_ARG: out 为空
 *   - ESP_ERR_INVALID_STATE: 服务尚未成功初始化
 *   - ESP_ERR_TIMEOUT: 没有任何可用读数
 *   - 其它 esp_err_t: 底层 I2C 传输错误
 */
esp_err_t imu_service_read(imu_sample_t *out);

#ifdef __cplusplus
}
#endif

#endif // IMU_SERVICE_H
