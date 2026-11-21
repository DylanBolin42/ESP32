/**
 * @file imu_qmi8658.c
 * @brief QMI8658 六轴 IMU 驱动实现
 *
 * @details
 * 寄存器读写、量程/ODR 编码与单位换算交给 Waveshare 官方托管组件 `waveshare/qmi8658`
 * （见 components/drivers/idf_component.yml）。本文件只做组件不负责的事：
 *   1. 把板级 I2C 总线接进来，并在主地址无应答时回退到备用地址；
 *   2. 上电后执行一次软复位，让寄存器离开未知状态，再做确定性配置；
 *   3. 把"没有新样本"表达成 ESP_ERR_TIMEOUT，而不是阻塞等待或当作故障。
 */

#include "imu_qmi8658.h"
#include "board.h"
#include "board_config.h"
#include "qmi8658.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "IMU_QMI8658";

/**
 * 数据手册中的 RESET 寄存器。托管组件没有导出对应枚举，官方示例也是以裸地址写入，
 * 因此这里保留一个具名常量，避免在调用处出现魔法数字。
 */
#define QMI8658_RESET_REG       0x60
/** 写入 RESET 寄存器的软复位命令值。 */
#define QMI8658_RESET_CMD       0xB0
/** 软复位后等待芯片内部状态机稳定的时间。 */
#define QMI8658_RESET_DELAY_MS  20
/** I2C 探测超时（毫秒）。 */
#define QMI8658_PROBE_TIMEOUT_MS 100

/** 托管组件的设备实例，生命周期与驱动一致。 */
static qmi8658_dev_t s_imu;
/** 实际应答的从机地址，仅用于日志与排查。 */
static uint8_t       s_addr;
/** 初始化成功标志：为 false 时 read() 返回 ESP_ERR_INVALID_STATE。 */
static bool          s_ready;

/**
 * @brief 初始化 QMI8658 六轴 IMU
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 取板级 I2C 主总线，为空则返回 ESP_ERR_INVALID_STATE；
 *   2. 先探测主地址 0x6B，失败再探测备用地址 0x6A，两者都无应答返回 ESP_ERR_NOT_FOUND；
 *   3. 调用 qmi8658_init() 注册设备并校验 WHO_AM_I；
 *   4. 软复位（0x60 = 0xB0）、延时 20 ms，再写 CTRL1 = 0x60 退出掉电/复位状态；
 *   5. 设置加速度 ±4g / 250Hz、陀螺仪 ±256dps / 250Hz，单位 m/s² 与 dps；
 *   6. 使能加速度与陀螺仪，置就绪标志并记录实际地址。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功；重复调用直接返回成功
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未创建
 *   - ESP_ERR_NOT_FOUND: 两个候选地址均无应答
 *   - 其它 esp_err_t: 底层 I2C 或托管组件的错误原样向上传播
 */
esp_err_t imu_qmi8658_init(void) {
    if (s_ready) {
        return ESP_OK;
    }

    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "板级 I2C 总线尚未创建");
        return ESP_ERR_INVALID_STATE;
    }

    /* 先探测再初始化：地址无应答时给出明确的 NOT_FOUND，
       而不是把组件的 I2C 读写失败混成普通错误。 */
    uint8_t addr = QMI8658_I2C_ADDR;
    esp_err_t err = i2c_master_probe(bus, addr, QMI8658_PROBE_TIMEOUT_MS);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "0x%02X 无应答（%s），尝试备用地址 0x%02X",
                 addr, esp_err_to_name(err), QMI8658_ADDRESS_LOW);
        addr = QMI8658_ADDRESS_LOW;
        err = i2c_master_probe(bus, addr, QMI8658_PROBE_TIMEOUT_MS);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "0x%02X 与 0x%02X 均无应答: %s",
                     QMI8658_I2C_ADDR, QMI8658_ADDRESS_LOW, esp_err_to_name(err));
            return ESP_ERR_NOT_FOUND;
        }
    }

    ESP_RETURN_ON_ERROR(qmi8658_init(&s_imu, bus, addr), TAG,
                        "QMI8658 组件初始化失败（地址 0x%02X）", addr);

    /* 组件初始化会写一组默认量程，但新片或异常复位后寄存器仍可能停在未知状态。
       先软复位把芯片拉回确定初值，再按本项目的量程重新配置。 */
    ESP_RETURN_ON_ERROR(qmi8658_write_register(&s_imu, QMI8658_RESET_REG, QMI8658_RESET_CMD),
                        TAG, "QMI8658 软复位写入失败");
    vTaskDelay(pdMS_TO_TICKS(QMI8658_RESET_DELAY_MS));

    ESP_RETURN_ON_ERROR(qmi8658_write_register(&s_imu, QMI8658_CTRL1, 0x60), TAG,
                        "QMI8658 CTRL1 配置失败");
    ESP_RETURN_ON_ERROR(qmi8658_set_accel_range(&s_imu, QMI8658_ACCEL_RANGE_4G), TAG,
                        "设置加速度量程 ±4g 失败");
    ESP_RETURN_ON_ERROR(qmi8658_set_accel_odr(&s_imu, QMI8658_ACCEL_ODR_250HZ), TAG,
                        "设置加速度采样率 250Hz 失败");
    ESP_RETURN_ON_ERROR(qmi8658_set_gyro_range(&s_imu, QMI8658_GYRO_RANGE_256DPS), TAG,
                        "设置陀螺仪量程 ±256dps 失败");
    ESP_RETURN_ON_ERROR(qmi8658_set_gyro_odr(&s_imu, QMI8658_GYRO_ODR_250HZ), TAG,
                        "设置陀螺仪采样率 250Hz 失败");

    /* 单位设置只改组件内部换算标志，不访问总线，不会失败。 */
    qmi8658_set_accel_unit_mps2(&s_imu, true);
    qmi8658_set_gyro_unit_dps(&s_imu, true);

    ESP_RETURN_ON_ERROR(qmi8658_enable_sensors(&s_imu,
                                               QMI8658_ENABLE_ACCEL | QMI8658_ENABLE_GYRO),
                        TAG, "使能加速度/陀螺仪失败");

    s_addr  = addr;
    s_ready = true;
    ESP_LOGI(TAG, "QMI8658 初始化完成（地址 0x%02X，加速度 ±4g / 250Hz，陀螺仪 ±256dps / 250Hz）",
             s_addr);
    return ESP_OK;
}

/**
 * @brief 读取一次六轴数据
 *
 * @details
 * 传入参数：
 *   - ax / ay / az: [out] 加速度，单位 m/s²
 *   - gx / gy / gz: [out] 角速度，单位 dps
 * 做哪些处理：先校验指针与初始化状态；查询 STATUS0 是否已有新样本；
 *            无样本直接返回 ESP_ERR_TIMEOUT（不阻塞）；有样本时读 12 字节原始数据，
 *            由组件按当前量程与单位换算后写入六个输出。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_ARG: 六个输出指针中有空指针
 *   - ESP_ERR_INVALID_STATE: 驱动尚未成功初始化
 *   - ESP_ERR_TIMEOUT: 本次无新样本（250Hz 采样，调用快于采样间隔时的正常结果）
 *   - 其它 esp_err_t: 底层 I2C 传输错误原样向上传播
 */
esp_err_t imu_qmi8658_read(float *ax, float *ay, float *az,
                           float *gx, float *gy, float *gz) {
    if (ax == NULL || ay == NULL || az == NULL ||
        gx == NULL || gy == NULL || gz == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    bool ready = false;
    ESP_RETURN_ON_ERROR(qmi8658_is_data_ready(&s_imu, &ready), TAG,
                        "读取数据就绪状态失败");
    if (!ready) {
        return ESP_ERR_TIMEOUT;
    }

    qmi8658_data_t data = {0};
    ESP_RETURN_ON_ERROR(qmi8658_read_sensor_data(&s_imu, &data), TAG,
                        "读取六轴数据失败");

    *ax = data.accelX;
    *ay = data.accelY;
    *az = data.accelZ;
    *gx = data.gyroX;
    *gy = data.gyroY;
    *gz = data.gyroZ;
    return ESP_OK;
}

/**
 * @brief 查询 IMU 驱动是否已成功初始化
 *
 * @details
 * 传入参数：无
 * 做哪些处理：返回初始化成功标志，不访问 I2C 总线。
 * 返回哪些值：
 *   - true: 已初始化
 *   - false: 尚未初始化或初始化失败
 */
bool imu_qmi8658_ready(void) {
    return s_ready;
}
