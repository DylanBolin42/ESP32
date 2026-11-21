/**
 * @file pcf85063.c
 * @brief PCF85063 RTC 外部时钟芯片驱动实现
 *
 * @details
 * 寄存器读写与 BCD 转换交给 Waveshare 官方托管组件 `waveshare/pcf85063a`，
 * 本文件只做三件组件不负责的事：
 *   1. 把板级 I2C 总线与芯片地址接到组件上；
 *   2. 读秒寄存器的 OS（Oscillator Stop）位——它表示晶振停过、时间不可信；
 *   3. 把组件的时间结构体与项目自己的 rtc_time_t 互转，并补星期字段。
 *
 * OS 位必须单独读原始寄存器：组件的 get_time_date() 用 0x7F 掩掉了 bit7，
 * 只调它永远看不出"这块表掉过电"。
 */

#include "pcf85063.h"
#include "board.h"
#include "board_config.h"
#include "pcf85063a.h"
#include "esp_check.h"
#include "esp_log.h"

static const char *TAG = "PCF85063_DRV";

/** 秒寄存器 bit7：OS 标志。晶振停止后由硬件置位，写秒寄存器时清除。 */
#define PCF85063_REG_SECONDS    PCF85063A_RTC_SECOND_ADDR
#define PCF85063_OS_BIT         0x80

static pcf85063a_dev_t s_rtc;
static bool            s_ready;
/** 上次读到的晶振状态。true 表示时间不可信，必须由用户或主机重新设置。 */
static bool            s_oscillator_stopped = true;

/**
 * @brief 重新读取 OS 位
 *
 * @details
 * 传入参数：无
 * 做哪些处理：直接读秒寄存器原始值，检查 bit7。
 * 返回哪些值：I2C 传输结果
 */
static esp_err_t refresh_oscillator_flag(void) {
    uint8_t raw = 0;
    esp_err_t err = pcf85063a_read_register(&s_rtc, PCF85063_REG_SECONDS, &raw, 1);
    if (err != ESP_OK) {
        return err;
    }
    s_oscillator_stopped = (raw & PCF85063_OS_BIT) != 0;
    return ESP_OK;
}

/**
 * @brief 判断读回的时间字段是否落在一个合理范围内
 *
 * @details
 * 传入参数：
 *   - t: [in] 待校验的时间
 * 做哪些处理：检查年月日时分秒的上下界，并排除全零（新片/未初始化）。
 * 返回哪些值：
 *   - true: 字段合理
 *   - false: 字段越界
 */
static bool time_fields_valid(const rtc_time_t *t) {
    if (t->year < 2000 || t->year > 2099) return false;
    if (t->month < 1 || t->month > 12) return false;
    if (t->day < 1 || t->day > 31) return false;
    if (t->hour > 23 || t->minute > 59 || t->second > 59) return false;
    return true;
}

/**
 * @brief 由年月日推算星期
 *
 * @details
 * 传入参数：
 *   - year / month / day: [in] 公历日期
 * 做哪些处理：Sakamoto 算法，返回 0=周日 … 6=周六，与 PCF85063 的 dotw 编码一致。
 * 返回哪些值：星期编号
 */
static uint8_t weekday_of(uint16_t year, uint8_t month, uint8_t day) {
    static const uint8_t offsets[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    uint16_t y = (month < 3) ? (uint16_t)(year - 1) : year;
    return (uint8_t)((y + y / 4 - y / 100 + y / 400 + offsets[month - 1] + day) % 7);
}

esp_err_t pcf85063_init(void) {
    if (s_ready) {
        return ESP_OK;
    }

    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (bus == NULL) {
        ESP_LOGE(TAG, "板级 I2C 总线尚未创建");
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = i2c_master_probe(bus, PCF85063_I2C_ADDR, 100);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "0x%02X 无应答: %s", PCF85063_I2C_ADDR, esp_err_to_name(err));
        return ESP_ERR_NOT_FOUND;
    }

    /* 组件的 init 只写 Control_1（清 STOP、选 12.5pF 负载电容）与偏移校准，
       不会复位芯片时序，因此 OS 位在 init 之后仍然可读。
       注意：组件默认写 -13 步偏移（约 -56 ppm，折合每天慢约 5 秒）。这是厂商
       给的初始值，不是实测校准值；要做长期准确的钟，需要用 pcf85063a_set_offset()
       按实机日差重新标定。 */
    ESP_RETURN_ON_ERROR(pcf85063a_init(&s_rtc, bus, PCF85063_I2C_ADDR),
                        TAG, "PCF85063A 初始化失败");
    s_ready = true;

    if (refresh_oscillator_flag() != ESP_OK) {
        ESP_LOGW(TAG, "读取 OS 位失败，按时间不可信处理");
        s_oscillator_stopped = true;
    }

    if (s_oscillator_stopped) {
        ESP_LOGW(TAG, "RTC 晶振停过（OS=1）：时间不可信，需要重新设置");
    } else {
        ESP_LOGI(TAG, "RTC 走时正常（OS=0）");
    }
    return ESP_OK;
}

esp_err_t pcf85063_read_time_checked(rtc_time_t *time, bool *oscillator_stopped) {
    if (time == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }

    pcf85063a_datetime_t dt = {0};
    ESP_RETURN_ON_ERROR(pcf85063a_get_time_date(&s_rtc, &dt), TAG, "读取 RTC 失败");

    time->year   = dt.year;
    time->month  = dt.month;
    time->day    = dt.day;
    time->hour   = dt.hour;
    time->minute = dt.min;
    time->second = dt.sec;

    /* OS 位读失败不该让"取时间"整体失败——时间值本身仍然可能可用，
       只是可信度未知。此时沿用上一次已知状态。 */
    (void)refresh_oscillator_flag();

    bool valid = time_fields_valid(time);
    if (!valid) {
        s_oscillator_stopped = true;
    }
    if (oscillator_stopped != NULL) {
        *oscillator_stopped = s_oscillator_stopped || !valid;
    }
    return ESP_OK;
}

esp_err_t pcf85063_read_time(rtc_time_t *time) {
    return pcf85063_read_time_checked(time, NULL);
}

esp_err_t pcf85063_write_time(const rtc_time_t *time) {
    if (time == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!time_fields_valid(time)) {
        ESP_LOGE(TAG, "拒绝写入越界时间 %04u-%02u-%02u %02u:%02u:%02u",
                 time->year, time->month, time->day,
                 time->hour, time->minute, time->second);
        return ESP_ERR_INVALID_ARG;
    }

    pcf85063a_datetime_t dt = {
        .year  = time->year,
        .month = time->month,
        .day   = time->day,
        .dotw  = weekday_of(time->year, time->month, time->day),
        .hour  = time->hour,
        .min   = time->minute,
        .sec   = time->second,
    };
    ESP_RETURN_ON_ERROR(pcf85063a_set_time_date(&s_rtc, dt), TAG, "写入 RTC 失败");

    /* 写秒寄存器会清 OS 位，但仍以读回结果为准：I2C 写成功不等于芯片接受。 */
    if (refresh_oscillator_flag() != ESP_OK || s_oscillator_stopped) {
        ESP_LOGW(TAG, "时间已写入，但 OS 位仍为 1（写回校验失败）");
    } else {
        ESP_LOGI(TAG, "RTC 时间已设为 %04u-%02u-%02u %02u:%02u:%02u",
                 time->year, time->month, time->day,
                 time->hour, time->minute, time->second);
    }
    return ESP_OK;
}

bool pcf85063_is_ready(void) {
    return s_ready;
}
