/**
 * @file imu_hal.c
 * @brief IMU HAL 接口实现，对接 QMI8658 六轴传感器驱动
 *
 * @details
 * 本层只做接口转接与类型映射，不直接访问 I2C 或寄存器。分层方向为 HAL → Driver，
 * 因此这里包含 imu_qmi8658.h 是允许的；驱动侧不得反向包含 hal_layer 头文件。
 */

#include "hal_layer/imu_hal.h"
#include "imu_qmi8658.h"
#include "esp_log.h"

static const char *TAG = "IMU_HAL";

/**
 * @brief 初始化 IMU 硬件抽象层
 *
 * @details
 * 传入参数：无
 * 做哪些处理：转调 imu_qmi8658_init()，由驱动完成总线探测、软复位与量程配置；
 *            失败原因原样向上返回，不在本层吞掉。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未创建
 *   - ESP_ERR_NOT_FOUND: IMU 无应答
 *   - 其它 esp_err_t: 驱动层 I2C 或配置错误
 */
esp_err_t imu_hal_init(void) {
    ESP_LOGI(TAG, "正在初始化 IMU HAL...");
    return imu_qmi8658_init();
}

/**
 * @brief 读取 IMU 实时六轴数据
 *
 * @details
 * 传入参数：
 *   - data: [out] 输出加速度（m/s²）与角速度（dps）
 * 做哪些处理：校验输出指针后转调 imu_qmi8658_read()，把驱动的六个分量
 *            映射到 imu_data_t 的加速度/陀螺仪字段。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: data 为空指针
 *   - ESP_ERR_INVALID_STATE: IMU 尚未初始化
 *   - ESP_ERR_TIMEOUT: 本次尚无新样本，不是硬件故障
 *   - 其它 esp_err_t: 底层 I2C 传输错误
 */
esp_err_t imu_hal_read(imu_data_t *data) {
    if (data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    return imu_qmi8658_read(&data->accel_x, &data->accel_y, &data->accel_z,
                            &data->gyro_x, &data->gyro_y, &data->gyro_z);
}
