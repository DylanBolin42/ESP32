/**
 * @file es8311.c
 * @brief ES8311 音频 Codec 芯片驱动实现
 * @details 通过 esp_codec_dev 托管组件搭建真实的播放/录音通路：
 *          - 数据通路：I2S0 全双工（TX 播放 / RX 录音）
 *          - 控制通路：板级 I2C 总线（0x18 / 7 位地址）
 *          时钟分频、采样率、DAC/ADC 增益和外部功放使能都由 esp_codec_dev
 *          在 open/close 时负责，这里不手写 ES8311 寄存器序列。
 */

#include "es8311.h"

#include <limits.h>
#include <stddef.h>

#include "board.h"
#include "board_config.h"

#include "driver/gpio.h"
#include "driver/i2s_common.h"
#include "driver/i2s_std.h"

#include "esp_check.h"
#include "esp_log.h"

#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"

static const char *TAG = "ES8311_DRV";

/* 首次打开前的占位采样率：I2S 通道初始化时需要一组合法时钟参数，
   真正的采样率由 es8311_open() 传入并在那里重新配置。 */
#define ES8311_DEFAULT_SAMPLE_RATE  16000

/* 默认播放音量（0 - 100）。 */
#define ES8311_DEFAULT_VOLUME       70

/* esp_codec_dev 设备句柄与它依赖的各层接口。 */
static esp_codec_dev_handle_t s_dev;
static const audio_codec_if_t *s_codec_if;
static const audio_codec_ctrl_if_t *s_ctrl_if;
static const audio_codec_data_if_t *s_data_if;
static const audio_codec_gpio_if_t *s_gpio_if;

/* I2S 全双工通道句柄。 */
static i2s_chan_handle_t s_tx_handle;
static i2s_chan_handle_t s_rx_handle;

/* 当前运行状态：是否已 open、当前采样率、保存的音量。 */
static bool s_opened;
static uint32_t s_sample_rate;
static uint8_t s_volume = ES8311_DEFAULT_VOLUME;

/**
 * @brief 将 esp_codec_dev 返回值收敛为 esp_err_t
 *
 * @details
 * 传入参数：
 *   - ret: [in] esp_codec_dev_* 接口的返回值
 * 做哪些处理：负值本身与 esp_err_t 编号一致（如 ESP_CODEC_DEV_DRV_ERR = ESP_FAIL），
 *   原样返回；ESP_CODEC_DEV_WRITE_FAIL / ESP_CODEC_DEV_READ_FAIL 等正数没有
 *   对应的 esp_err_t，统一收敛为 ESP_FAIL。
 * 返回哪些值：
 *   - ret < 0: 原样返回
 *   - ret >= 0: ESP_FAIL
 */
static esp_err_t es8311_map_error(int ret)
{
    return (ret < 0) ? (esp_err_t)ret : ESP_FAIL;
}

/**
 * @brief 释放初始化过程中已创建的资源
 *
 * @details
 * 传入参数：无
 * 做哪些处理：按依赖的反序删除 esp_codec_dev 设备、codec/控制/数据/GPIO 接口
 *   以及 I2S 通道。仅用于 es8311_init() 的失败回滚；删除阶段的失败只记录日志，
 *   不覆盖已经确定的初始化错误码。
 * 返回哪些值：无
 */
static void es8311_release_partial(void)
{
    if (s_dev != NULL) {
        esp_codec_dev_delete(s_dev);
        s_dev = NULL;
    }
    if (s_codec_if != NULL) {
        if (audio_codec_delete_codec_if(s_codec_if) != 0) {
            ESP_LOGW(TAG, "回滚时释放 codec 接口失败");
        }
        s_codec_if = NULL;
    }
    if (s_ctrl_if != NULL) {
        if (audio_codec_delete_ctrl_if(s_ctrl_if) != 0) {
            ESP_LOGW(TAG, "回滚时释放 I2C 控制接口失败");
        }
        s_ctrl_if = NULL;
    }
    if (s_data_if != NULL) {
        if (audio_codec_delete_data_if(s_data_if) != 0) {
            ESP_LOGW(TAG, "回滚时释放 I2S 数据接口失败");
        }
        s_data_if = NULL;
    }
    if (s_gpio_if != NULL) {
        if (audio_codec_delete_gpio_if(s_gpio_if) != 0) {
            ESP_LOGW(TAG, "回滚时释放 GPIO 接口失败");
        }
        s_gpio_if = NULL;
    }
    if (s_rx_handle != NULL) {
        esp_err_t ret = i2s_del_channel(s_rx_handle);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "回滚时删除 I2S RX 通道失败: %s", esp_err_to_name(ret));
        }
        s_rx_handle = NULL;
    }
    if (s_tx_handle != NULL) {
        esp_err_t ret = i2s_del_channel(s_tx_handle);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "回滚时删除 I2S TX 通道失败: %s", esp_err_to_name(ret));
        }
        s_tx_handle = NULL;
    }
    s_opened = false;
    s_sample_rate = 0;
}

/**
 * @brief 初始化 ES8311 音频通路（不打开 codec）
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 检查板级 I2C 总线句柄；
 *   2. 把 PA_EN 配成输出并明确拉低，保证 init 阶段功放关闭；
 *   3. 创建全双工 I2S 通道并初始化标准模式（MCLK/BCLK/LRCK/DOUT/DIN）；
 *   4. 依次创建 GPIO、I2S 数据、I2C 控制和 ES8311 codec 接口与设备。
 *   本函数只建立通路，不调用 esp_codec_dev_open()，因此开机不会出爆音。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功（或此前已初始化）
 *   - ESP_ERR_INVALID_STATE: 板级 I2C 总线尚未初始化
 *   - ESP_ERR_NO_MEM: codec 接口或设备创建失败
 *   - 其它: GPIO/I2S 底层错误码原样返回
 */
esp_err_t es8311_init(void)
{
    if (s_dev != NULL) {
        ESP_LOGD(TAG, "ES8311 已初始化，跳过重复初始化");
        return ESP_OK;
    }

    i2c_master_bus_handle_t i2c_bus = board_i2c_bus();
    ESP_RETURN_ON_FALSE(i2c_bus != NULL, ESP_ERR_INVALID_STATE, TAG,
                        "板级 I2C 总线尚未初始化，无法访问 ES8311");

    /* PA_EN 先配成输出并拉低：init 阶段不打开 codec，功放必须保持关闭。 */
    gpio_config_t pa_cfg = {
        .pin_bit_mask = 1ULL << BOARD_PA_EN_PIN,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&pa_cfg), TAG, "配置 PA_EN 引脚失败");
    ESP_RETURN_ON_ERROR(gpio_set_level((gpio_num_t)BOARD_PA_EN_PIN, 0), TAG,
                        "拉低 PA_EN 引脚失败");

    /* 1. 建立全双工 I2S 通道。auto_clear 保证没有数据时 TX 自动补零，
          避免 DMA 中残留的旧帧被反复播放。 */
    i2s_chan_config_t chan_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(BOARD_I2S_PORT, I2S_ROLE_MASTER);
    chan_cfg.auto_clear = true;
    esp_err_t ret = i2s_new_channel(&chan_cfg, &s_tx_handle, &s_rx_handle);
    if (ret != ESP_OK) {
        s_tx_handle = NULL;
        s_rx_handle = NULL;
        ESP_LOGE(TAG, "创建 I2S 通道失败: %s", esp_err_to_name(ret));
        return ret;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(ES8311_DEFAULT_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIP_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                       I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = (gpio_num_t)BOARD_I2S_MCLK_PIN,
            .bclk = (gpio_num_t)BOARD_I2S_BCLK_PIN,
            .ws = (gpio_num_t)BOARD_I2S_LRCK_PIN,
            .dout = (gpio_num_t)BOARD_I2S_DOUT_PIN,
            .din = (gpio_num_t)BOARD_I2S_DIN_PIN,
            .invert_flags = {
                .mclk_inv = 0,
                .bclk_inv = 0,
                .ws_inv = 0,
            },
        },
    };
    ret = i2s_channel_init_std_mode(s_tx_handle, &std_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "初始化 I2S TX 通道失败: %s", esp_err_to_name(ret));
        goto fail;
    }
    ret = i2s_channel_init_std_mode(s_rx_handle, &std_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "初始化 I2S RX 通道失败: %s", esp_err_to_name(ret));
        goto fail;
    }

    /* 2. 建立 esp_codec_dev 所需的各层接口。 */
    s_gpio_if = audio_codec_new_gpio();
    if (s_gpio_if == NULL) {
        ESP_LOGE(TAG, "创建 codec GPIO 接口失败");
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = BOARD_I2S_PORT,
        .rx_handle = s_rx_handle,
        .tx_handle = s_tx_handle,
    };
    s_data_if = audio_codec_new_i2s_data(&i2s_cfg);
    if (s_data_if == NULL) {
        ESP_LOGE(TAG, "创建 I2S 数据接口失败");
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = BOARD_I2C_PORT,
        /* esp_codec_dev 的 I2C 控制接口把 addr 当 8 位地址、内部会右移一位
           （见 audio_codec_ctrl_i2c.c 的 device_address = addr >> 1）。
           ES8311_I2C_ADDR 是 7 位地址 0x18，因此这里左移得到 0x30。 */
        .addr = (uint8_t)(ES8311_I2C_ADDR << 1),
        .bus_handle = i2c_bus,
    };
    s_ctrl_if = audio_codec_new_i2c_ctrl(&i2c_cfg);
    if (s_ctrl_if == NULL) {
        /* 该接口返回 NULL 既可能是内存分配失败，也可能是把设备挂到
           板级 I2C 总线失败，无法进一步区分，统一按 ESP_FAIL 上报。 */
        ESP_LOGE(TAG, "创建 I2C 控制接口失败（内存不足或 I2C 设备挂载失败）");
        ret = ESP_FAIL;
        goto fail;
    }

    es8311_codec_cfg_t codec_cfg = {
        .ctrl_if = s_ctrl_if,
        .gpio_if = s_gpio_if,
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin = BOARD_PA_EN_PIN,
        .pa_reverted = false,
        .master_mode = false,  /* ESP32-S3 输出 BCLK/LRCK/MCLK，ES8311 做从机 */
        .use_mclk = true,
        .digital_mic = false,
        .invert_mclk = false,
        .invert_sclk = false,
        .hw_gain = {
            .pa_voltage = 5.0f,
            .codec_dac_voltage = 3.3f,
        },
    };
    s_codec_if = es8311_codec_new(&codec_cfg);
    if (s_codec_if == NULL) {
        /* es8311_codec_new() 在构造时就会写 ES8311 的初始化寄存器；
           返回 NULL 可能是内存不足，也可能是 I2C 无应答/寄存器写入失败。 */
        ESP_LOGE(TAG, "创建 ES8311 codec 接口失败（内存不足或 I2C 无应答）");
        ret = ESP_FAIL;
        goto fail;
    }

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT,
        .codec_if = s_codec_if,
        .data_if = s_data_if,
    };
    s_dev = esp_codec_dev_new(&dev_cfg);
    if (s_dev == NULL) {
        ESP_LOGE(TAG, "创建 esp_codec_dev 设备失败");
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }

    s_opened = false;
    s_sample_rate = 0;
    ESP_LOGI(TAG, "ES8311 初始化完成（I2C 0x%02X，未打开 codec，功放保持关闭）",
             ES8311_I2C_ADDR);
    return ESP_OK;

fail:
    es8311_release_partial();
    return ret;
}

/**
 * @brief 按指定采样率打开 ES8311 播放/录音通路
 *
 * @details
 * 传入参数：
 *   - sample_rate: [in] 采样率（Hz）
 * 做哪些处理：已按同一采样率打开则直接返回；采样率变化时先关闭 codec，
 *   停止并重配 TX/RX 的 I2S 时钟后重新使能，最后按 16 bit 单声道打开 codec
 *   并恢复当前音量。功放由 esp_codec_dev 的 pa_pin 在 open/close 时控制。
 * 返回哪些值：
 *   - ESP_OK: 打开成功
 *   - ESP_ERR_INVALID_STATE: 驱动尚未初始化
 *   - ESP_ERR_INVALID_ARG: 采样率为 0
 *   - 其它: I2S 或 codec 操作失败时返回底层错误码
 */
esp_err_t es8311_open(uint32_t sample_rate)
{
    ESP_RETURN_ON_FALSE(s_dev != NULL, ESP_ERR_INVALID_STATE, TAG,
                        "ES8311 尚未初始化");
    ESP_RETURN_ON_FALSE(sample_rate > 0, ESP_ERR_INVALID_ARG, TAG,
                        "采样率不能为 0");

    if (s_opened && s_sample_rate == sample_rate) {
        ESP_LOGD(TAG, "codec 已按 %lu Hz 打开，直接返回",
                 (unsigned long)sample_rate);
        return ESP_OK;
    }

    if (s_opened) {
        /* 采样率变化：先关 codec（同时拉低功放），再停通道、重配时钟、
           重新使能，最后按新采样率重新打开。 */
        int cret = esp_codec_dev_close(s_dev);
        s_opened = false;
        if (cret != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "切换采样率前关闭 codec 失败: %d", cret);
            return es8311_map_error(cret);
        }

        /* esp_codec_dev_close 已经停过通道，这里重复 disable 会返回
           ESP_ERR_INVALID_STATE，表示通道本来就没在运行，属正常情况。 */
        esp_err_t err = i2s_channel_disable(s_tx_handle);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "停止 I2S TX 通道失败: %s", esp_err_to_name(err));
            return err;
        }
        err = i2s_channel_disable(s_rx_handle);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "停止 I2S RX 通道失败: %s", esp_err_to_name(err));
            return err;
        }

        i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);
        err = i2s_channel_reconfig_std_clock(s_tx_handle, &clk_cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "重配 I2S TX 时钟失败: %s", esp_err_to_name(err));
            return err;
        }
        err = i2s_channel_reconfig_std_clock(s_rx_handle, &clk_cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "重配 I2S RX 时钟失败: %s", esp_err_to_name(err));
            return err;
        }
        err = i2s_channel_enable(s_tx_handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "使能 I2S TX 通道失败: %s", esp_err_to_name(err));
            return err;
        }
        err = i2s_channel_enable(s_rx_handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "使能 I2S RX 通道失败: %s", esp_err_to_name(err));
            esp_err_t rb = i2s_channel_disable(s_tx_handle);
            if (rb != ESP_OK && rb != ESP_ERR_INVALID_STATE) {
                ESP_LOGW(TAG, "回滚时停止 I2S TX 通道失败: %s",
                         esp_err_to_name(rb));
            }
            return err;
        }
    }

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .channel = 1,
        .channel_mask = 0,
        .sample_rate = sample_rate,
        .mclk_multiple = 256,
    };
    int ret = esp_codec_dev_open(s_dev, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "打开 codec 失败（%lu Hz）: %d",
                 (unsigned long)sample_rate, ret);
        /* 库在部分失败路径上已经置了 opened 标志，关闭一次让下次可以重试。 */
        int cret = esp_codec_dev_close(s_dev);
        if (cret != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "打开失败后回滚关闭 codec 失败: %d", cret);
        }
        return es8311_map_error(ret);
    }

    int vret = esp_codec_dev_set_out_vol(s_dev, (int)s_volume);
    if (vret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "打开后恢复播放音量失败: %d", vret);
        int cret = esp_codec_dev_close(s_dev);
        if (cret != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "音量恢复失败后关闭 codec 也失败: %d", cret);
        }
        return es8311_map_error(vret);
    }

    s_opened = true;
    s_sample_rate = sample_rate;
    ESP_LOGI(TAG, "ES8311 已打开：%lu Hz / 16 bit / 单声道",
             (unsigned long)sample_rate);
    return ESP_OK;
}

/**
 * @brief 关闭 ES8311 播放/录音通路
 *
 * @details
 * 传入参数：无
 * 做哪些处理：调用 esp_codec_dev_close()，由它禁用 codec、拉低功放并停止
 *   I2S 通道；随后清除本驱动的打开状态与采样率记录。
 * 返回哪些值：
 *   - ESP_OK: 关闭成功（未打开时同样返回 ESP_OK）
 *   - ESP_ERR_INVALID_STATE: 驱动尚未初始化
 *   - 其它: codec 关闭失败时返回底层错误码
 */
esp_err_t es8311_close(void)
{
    ESP_RETURN_ON_FALSE(s_dev != NULL, ESP_ERR_INVALID_STATE, TAG,
                        "ES8311 尚未初始化");

    int ret = esp_codec_dev_close(s_dev);
    s_opened = false;
    s_sample_rate = 0;
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "关闭 codec 失败: %d", ret);
        return es8311_map_error(ret);
    }
    ESP_LOGI(TAG, "ES8311 已关闭，功放已拉低");
    return ESP_OK;
}

/**
 * @brief 写入播放 PCM 数据
 *
 * @details
 * 传入参数：
 *   - data: [in] PCM 数据指针
 *   - len: [in] 数据字节长度
 *   - bytes_written: [out] 实际写入字节数，可为 NULL
 * 做哪些处理：检查打开状态后交由 esp_codec_dev 写入 I2S TX DMA；
 *   esp_codec_dev_write 返回 ESP_CODEC_DEV_OK 才映射为 ESP_OK。
 * 返回哪些值：
 *   - ESP_OK: 整段写入成功
 *   - ESP_ERR_INVALID_STATE: 未初始化或 codec 未打开
 *   - ESP_ERR_INVALID_ARG: 参数无效
 *   - 其它: 底层写入失败/超时的错误码
 */
esp_err_t es8311_write(const void *data, size_t len, size_t *bytes_written)
{
    if (bytes_written != NULL) {
        *bytes_written = 0;
    }
    ESP_RETURN_ON_FALSE(s_dev != NULL, ESP_ERR_INVALID_STATE, TAG,
                        "ES8311 尚未初始化");
    ESP_RETURN_ON_FALSE(s_opened, ESP_ERR_INVALID_STATE, TAG,
                        "codec 未打开，不能写入 PCM");
    ESP_RETURN_ON_FALSE(data != NULL && len > 0, ESP_ERR_INVALID_ARG, TAG,
                        "PCM 写入参数无效");
    ESP_RETURN_ON_FALSE(len <= (size_t)INT_MAX, ESP_ERR_INVALID_ARG, TAG,
                        "PCM 写入长度超出单次上限");

    /* esp_codec_dev_write 的参数不是 const；ES8311 使用硬件音量，
       不会像软件音量那样原地改写缓冲区，这里的强制转换是安全的。 */
    int ret = esp_codec_dev_write(s_dev, (void *)data, (int)len);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "写入 PCM 失败: %d", ret);
        return es8311_map_error(ret);
    }

    /* esp_codec_dev 只在整段数据写完后返回 OK，超时会返回错误，
       所以成功时实际写入量就是 len。 */
    if (bytes_written != NULL) {
        *bytes_written = len;
    }
    return ESP_OK;
}

/**
 * @brief 读取录音 PCM 数据
 *
 * @details
 * 传入参数：
 *   - dest: [out] 接收缓冲区
 *   - len: [in] 期望读取的字节长度
 *   - bytes_read: [out] 实际读取字节数，可为 NULL
 * 做哪些处理：检查打开状态后交由 esp_codec_dev 从 I2S RX 通路读取；
 *   esp_codec_dev_read 返回 ESP_CODEC_DEV_OK 才映射为 ESP_OK。
 * 返回哪些值：
 *   - ESP_OK: 读取成功
 *   - ESP_ERR_INVALID_STATE: 未初始化或 codec 未打开
 *   - ESP_ERR_INVALID_ARG: 参数无效
 *   - 其它: 底层读取失败/超时的错误码
 */
esp_err_t es8311_read(void *dest, size_t len, size_t *bytes_read)
{
    if (bytes_read != NULL) {
        *bytes_read = 0;
    }
    ESP_RETURN_ON_FALSE(s_dev != NULL, ESP_ERR_INVALID_STATE, TAG,
                        "ES8311 尚未初始化");
    ESP_RETURN_ON_FALSE(s_opened, ESP_ERR_INVALID_STATE, TAG,
                        "codec 未打开，不能读取 PCM");
    ESP_RETURN_ON_FALSE(dest != NULL && len > 0, ESP_ERR_INVALID_ARG, TAG,
                        "PCM 读取参数无效");
    ESP_RETURN_ON_FALSE(len <= (size_t)INT_MAX, ESP_ERR_INVALID_ARG, TAG,
                        "PCM 读取长度超出单次上限");

    int ret = esp_codec_dev_read(s_dev, dest, (int)len);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "读取 PCM 失败: %d", ret);
        return es8311_map_error(ret);
    }

    /* 与写路径一致：库只在整段读完后返回 OK。 */
    if (bytes_read != NULL) {
        *bytes_read = len;
    }
    return ESP_OK;
}

/**
 * @brief 设置播放音量级别
 *
 * @details
 * 传入参数：
 *   - volume: [in] 音量级别 (0 - 100)，大于 100 按 100 处理
 * 做哪些处理：保存到静态变量；codec 已打开时立即通过
 *   esp_codec_dev_set_out_vol() 下发，未打开时留到 open 后应用。
 * 返回哪些值：
 *   - ESP_OK: 保存成功（已打开时表示也已下发成功）
 *   - 其它: 下发 codec 失败时返回底层错误码
 */
esp_err_t es8311_set_voice_volume(uint8_t volume)
{
    if (volume > 100) {
        volume = 100;
    }
    s_volume = volume;

    if (s_dev != NULL && s_opened) {
        int ret = esp_codec_dev_set_out_vol(s_dev, (int)volume);
        if (ret != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "设置播放音量失败: %d", ret);
            return es8311_map_error(ret);
        }
    }

    ESP_LOGD(TAG, "播放音量设为 %u%%（%s）", (unsigned)volume,
             (s_dev != NULL && s_opened) ? "已下发 codec" : "待打开后应用");
    return ESP_OK;
}

/**
 * @brief 手动控制外部功放 PA 开关（仅限 codec 未打开时兜底）
 *
 * @details
 * 传入参数：
 *   - enable: [in] 是否开启功放
 * 做哪些处理：正常情况下功放由 esp_codec_dev 的 pa_pin 随 open/close 自动控制；
 *   本函数只在 codec 未打开时直接操作 PA_EN 引脚，codec 已打开时拒绝执行，
 *   避免两处同时改同一引脚。
 * 返回哪些值：
 *   - ESP_OK: 控制成功
 *   - ESP_ERR_INVALID_STATE: codec 已打开，功放由 esp_codec_dev 接管
 *   - 其它: GPIO 置位失败时返回底层错误码
 */
esp_err_t es8311_set_pa_enable(bool enable)
{
    ESP_RETURN_ON_FALSE(!s_opened, ESP_ERR_INVALID_STATE, TAG,
                        "codec 已打开，功放由 esp_codec_dev 控制，"
                        "不能用手动接口切换");

    esp_err_t ret = gpio_set_level((gpio_num_t)BOARD_PA_EN_PIN, enable ? 1 : 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "设置 PA_EN 电平失败: %s", esp_err_to_name(ret));
        return ret;
    }
    ESP_LOGD(TAG, "手动设置外部功放使能 = %d（仅限 codec 未打开时）",
             enable ? 1 : 0);
    return ESP_OK;
}

/**
 * @brief 查询 ES8311 驱动是否已初始化
 *
 * @details
 * 传入参数：无
 * 做哪些处理：检查内部 codec 设备句柄是否已创建。
 * 返回哪些值：
 *   - true: 已初始化（不表示 codec 已打开）
 *   - false: 尚未初始化
 */
bool es8311_is_ready(void)
{
    return s_dev != NULL;
}
