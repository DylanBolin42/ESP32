/**
 * @file imu_hal.h
 * @brief IMU (惯性测量单元，预留) 硬件抽象层接口
 */

#ifndef IMU_HAL_H
#define IMU_HAL_H

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float accel_x, accel_y, accel_z;
    float gyro_x, gyro_y, gyro_z;
} imu_data_t;

/**
 * @brief 初始化 IMU 硬件抽象层
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：探测外接 IMU 芯片及采样率配置（预留桩）。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功 / 预留就绪
 */
esp_err_t imu_hal_init(void);

/**
 * @brief 读取 IMU 实时六轴数据
 * 
 * @details
 * 传入参数：
 *   - data: [out] 输出加速度和陀螺仪测量数据
 * 做哪些处理：读取 IMU 传感器寄存器并转化为物理量单位。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 */
esp_err_t imu_hal_read(imu_data_t *data);

#ifdef __cplusplus
}
#endif

#endif // IMU_HAL_H
