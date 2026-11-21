/**
 * @file imu_qmi8658.h
 * @brief QMI8658 六轴 IMU 驱动头文件
 *
 * @details
 * 本驱动只负责把 Waveshare 官方托管组件 `waveshare/qmi8658` 接到板级 I2C 总线上，
 * 完成上电后的确定状态配置，并把读数按物理单位交给上层。分层约束为 HAL → Driver，
 * 因此本头文件不包含任何 hal_layer 的头文件。
 */

#ifndef IMU_QMI8658_H
#define IMU_QMI8658_H

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 QMI8658 六轴 IMU
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 取板级 I2C 主总线，总线尚未创建时直接失败；
 *   2. 先探测主地址 0x6B，无应答再探测备用地址 0x6A；
 *   3. 调用托管组件初始化（内含 WHO_AM_I 校验与设备句柄注册）；
 *   4. 软复位（寄存器 0x60 写 0xB0）并等待 20 ms，再写 CTRL1 = 0x60；
 *   5. 配置加速度 ±4g / 250Hz、陀螺仪 ±256dps / 250Hz，
 *      加速度单位 m/s²、陀螺仪单位 dps，最后使能两路传感器。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功，之后即可调用 imu_qmi8658_read()
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未创建
 *   - ESP_ERR_NOT_FOUND: 0x6B 与 0x6A 均无应答（芯片未焊接或未供电）
 *   - 其它 esp_err_t: 由底层 I2C 或托管组件原样向上返回
 */
esp_err_t imu_qmi8658_init(void);

/**
 * @brief 读取一次六轴数据
 *
 * @details
 * 传入参数：
 *   - ax / ay / az: [out] 加速度，单位 m/s²
 *   - gx / gy / gz: [out] 角速度，单位 dps（度/秒）
 * 做哪些处理：检查指针与初始化状态，查询状态寄存器是否已有新样本；
 *            有样本时读取 12 字节原始数据并按当前量程换算后写入输出。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: 六个输出指针中有空指针
 *   - ESP_ERR_INVALID_STATE: 驱动尚未成功初始化
 *   - ESP_ERR_TIMEOUT: 本次尚无新样本（采样率为 250Hz，调用快于采样间隔时正常出现，
 *     不是硬件故障，直接丢弃本次调用即可；本函数不会阻塞等待）
 *   - 其它 esp_err_t: 由底层 I2C 传输原样向上返回
 */
esp_err_t imu_qmi8658_read(float *ax, float *ay, float *az,
                           float *gx, float *gy, float *gz);

/**
 * @brief 查询 IMU 驱动是否已成功初始化
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回初始化成功标志，不访问 I2C 总线，可在任意任务中调用。
 * 返回哪些值：
 *   - true: 已初始化，imu_qmi8658_read() 可用
 *   - false: 尚未初始化或初始化失败
 */
bool imu_qmi8658_ready(void);

#ifdef __cplusplus
}
#endif

#endif // IMU_QMI8658_H
