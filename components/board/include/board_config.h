/**
 * @file board_config.h
 * @brief Waveshare ESP32-S3-Touch-AMOLED-1.8 板级硬件管脚与总线定义
 * @details 统一管理板载 I2C、I2S、QSPI 显示屏总线及 GPIO 引脚映射。
 */

#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

#ifdef __cplusplus
extern "C" {
#endif

/* ========================================================================= */
/*                              I2C 主总线配置                                */
/* ========================================================================= */
#define BOARD_I2C_PORT              0           /**< 主 I2C 控制器编号 */
/* 2026-10-24 实机扫描确认（0x08-0x77）：0x18 ES8311、0x20 TCA9554、
   0x34 AXP2101、0x51 PCF85063、0x6B QMI8658 均有应答。
   触摸控制器 FT3168 在 0x38，但**必须先由 TCA9554 的 0/1/2 脚拉高**
   （tca9554_init，见 components/drivers/tca9554.c），否则整颗芯片不应答。 */
#define BOARD_I2C_SDA_PIN           15          /**< I2C SDA 引脚（触摸、IMU、RTC、PMIC 共用） */
#define BOARD_I2C_SCL_PIN           14          /**< I2C SCL 引脚 */
#define BOARD_I2C_FREQ_HZ           400000      /**< I2C 传输速率 (400kHz Fast Mode) */

/* I2C 从机设备地址定义 */
#define AXP2101_I2C_ADDR            0x34        /**< AXP2101 PMIC 器件地址 */
#define PCF85063_I2C_ADDR           0x51        /**< PCF85063 RTC 器件地址 */
#define ES8311_I2C_ADDR             0x18        /**< ES8311 音频 Codec 器件地址 */
#define QMI8658_I2C_ADDR            0x6B        /**< QMI8658 六轴 IMU 器件地址（SA0 拉高） */
#define BOARD_TOUCH_I2C_ADDR        0x38        /**< FT3168 触摸控制器地址（需 TCA9554 先上电） */

/* ========================================================================= */
/*                            AMOLED 屏幕总线配置                             */
/* ========================================================================= */
#define BOARD_LCD_WIDTH             368         /**< AMOLED 屏幕宽度 (像素) */
#define BOARD_LCD_HEIGHT            448         /**< AMOLED 屏幕高度 (像素) */
/* 引脚取自厂商示例仓库的 pin_config.h（examples/arduino/libraries/Mylibrary）。
   此前这里的值与 I2S 定义互相冲突（同一批 GPIO 被同时定义成 QSPI 和 I2S），
   是错的——不要拿它当依据，实机点亮才算确认。 */
#define BOARD_LCD_CS_PIN            12          /**< 屏幕 SPI/QSPI 片选 CS 引脚 */
#define BOARD_LCD_PCLK_PIN          11          /**< 屏幕 SPI 时钟 SCLK 引脚 */
#define BOARD_LCD_DATA0_PIN         4           /**< 屏幕 QSPI Data 0 引脚 */
#define BOARD_LCD_DATA1_PIN         5           /**< 屏幕 QSPI Data 1 引脚 */
#define BOARD_LCD_DATA2_PIN         6           /**< 屏幕 QSPI Data 2 引脚 */
#define BOARD_LCD_DATA3_PIN         7           /**< 屏幕 QSPI Data 3 引脚 */
#define BOARD_LCD_RST_PIN           (-1)        /**< 面板无独立复位脚，初始化走软件复位 */

/* ========================================================================= */
/*                          ES8311 音频 Codec / I2S 配置                      */
/* ========================================================================= */
#define BOARD_I2S_PORT              0           /**< I2S 控制器编号 */
#define BOARD_I2S_MCLK_PIN          16          /**< I2S 主时钟 MCLK 引脚 */
#define BOARD_I2S_BCLK_PIN          9           /**< I2S 位时钟 BCLK 引脚 */
#define BOARD_I2S_LRCK_PIN          45          /**< I2S 左右声道选择 LRCK/WS 引脚 */
/* DOUT/DIN 与官方 BSP（Waveshare-ESP32-components/bsp/esp32_s3_touch_amoled_1_8/
   include/bsp/esp32_s3_touch_amoled_1_8.h 的 BSP_I2S_DOUT / BSP_I2S_DSIN）一致：
   DOUT=8、DIN=10。本仓库此前把两者写反了，因为播放通路一直是桩
   （audio_hal_write 直接丢弃数据）所以从未暴露。 */
#define BOARD_I2S_DOUT_PIN          8           /**< I2S 扬声器数据输出 DOUT 引脚 */
#define BOARD_I2S_DIN_PIN           10          /**< I2S 麦克风数据输入 DIN 引脚 */
#define BOARD_PA_EN_PIN             46          /**< 外部功放使能 PA_EN 引脚 */

/* ========================================================================= */
/*                            microSD（1-bit SDMMC）                          */
/* ========================================================================= */
/* 引脚取自官方 BSP 的 BSP_SD_CLK / BSP_SD_CMD / BSP_SD_D0。板上没有独立卡检测脚
   （官方 BSP 用 SDMMC_SLOT_NO_CD），也没有片选线——不是 SPI 接法。
   只接 D0 所以是 1-bit 模式，不是 4-bit。 */
#define BOARD_SD_CMD_PIN            1           /**< SDMMC CMD 引脚 */
#define BOARD_SD_CLK_PIN            2           /**< SDMMC CLK 引脚 */
#define BOARD_SD_D0_PIN             3           /**< SDMMC D0 引脚 */
#define BOARD_SD_MOUNT_POINT        "/sdcard"   /**< FatFS 挂载点 */

/* ========================================================================= */
/*                               物理按键与中断                               */
/* ========================================================================= */
#define BOARD_BOOT_BTN_PIN          0           /**< BOOT 按键 GPIO 引脚 (低电平有效) */
#define BOARD_TOUCH_INT_PIN         21          /**< FT3168/CST820 触摸中断引脚 */

#ifdef __cplusplus
}
#endif

#endif // BOARD_CONFIG_H
