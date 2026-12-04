/**
 * @file amoled_panel.h
 * @brief AMOLED 面板（CO5300 / SH8601 兼容）QSPI 显示驱动头文件
 */

#ifndef AMOLED_PANEL_H
#define AMOLED_PANEL_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 显示刷新区域结构体
 *
 * @details
 * 本类型定义在驱动层而非 HAL 层。分层约束为 HAL → Driver（HAL 在上、驱动在下），
 * 驱动不得反向包含 hal_layer 的头文件。HAL 侧通过 display_hal.h 间接获得本类型。
 * x2 / y2 为闭区间坐标。
 */
typedef struct {
    uint16_t x1;    /**< 起始 X 坐标 */
    uint16_t y1;    /**< 起始 Y 坐标 */
    uint16_t x2;    /**< 结束 X 坐标（含） */
    uint16_t y2;    /**< 结束 Y 坐标（含） */
} display_area_t;

/**
 * @brief 初始化 AMOLED QSPI 显示屏
 *
 * @details
 * 传入参数：无
 * 做哪些处理：配置 QSPI 总线 (CS, SCLK, D0-D3)、创建面板 IO、按厂商序列
 *            初始化 CO5300 控制器并点亮面板。
 * 返回哪些值：
 *   - ESP_OK: 屏端初始化成功
 *   - 其它: SPI 总线、面板 IO 或面板驱动返回的错误码
 */
esp_err_t amoled_panel_init(void);

/**
 * @brief 通过 QSPI DMA 传送帧缓存区数据到 AMOLED
 *
 * @details
 * 传入参数：
 *   - area: [in] 目标刷屏矩形坐标区域指针（x2 / y2 为闭区间）
 *   - color_map: [in] RGB565 像素内存指针，**须已按 SPI 发送序做字节交换**
 *                 （即每个像素经 SPI_SWAP_DATA_TX 处理）
 * 做哪些处理：发送列/页地址指令并开启 QSPI DMA 块数据传送。
 * 返回哪些值：
 *   - ESP_OK: 数据传送完成
 *   - ESP_ERR_INVALID_STATE: 面板尚未初始化
 *   - ESP_ERR_INVALID_ARG: 指针为空、区域非法或边界非偶数
 */
esp_err_t amoled_panel_flush_area(const display_area_t *area, const uint16_t *color_map);

/**
 * @brief 用单一颜色填满整屏
 *
 * @details
 * 传入参数：
 *   - color: [in] RGB565 颜色值（函数内部会做字节交换）
 * 做哪些处理：逐行把该颜色推给面板。用于 bring-up 阶段确认 QSPI 通路与
 *            面板初始化是否成功，LVGL 接入后由真正的 UI 取代。
 * 返回哪些值：
 *   - ESP_OK: 整屏填充完成
 *   - ESP_ERR_INVALID_STATE: 面板尚未初始化
 *   - 其它: 底层 DMA 传送返回的错误码
 */
esp_err_t amoled_panel_fill(uint16_t color);

/**
 * @brief 设置屏幕亮度
 *
 * @details
 * 传入参数：
 *   - brightness: [in] 亮度百分比 (0 - 100)，超过 100 按 100 处理
 * 做哪些处理：换算成 0x00-0xFF 后发送控制器亮度命令 (0x51)。
 * 返回哪些值：
 *   - ESP_OK: 修改成功
 *   - ESP_ERR_INVALID_STATE: 面板尚未初始化
 *   - 其它: 命令发送失败的错误码
 */
esp_err_t amoled_panel_set_brightness(uint8_t brightness);

/**
 * @brief 打开或关闭 AMOLED 面板显示
 *
 * @details
 * 传入参数：
 *   - on: [in] true 唤醒面板，false 让面板进入睡眠
 * 做哪些处理：
 *   - false：亮度归 0 → 发 0x28（display off）→ 发 0x10（sleep in）。
 *     不切 DCDC1，触摸控制器与扩展器继续供电，否则深睡唤醒源也会断电。
 *   - true：发 0x11（sleep out）→ 等待 120 ms → 发 0x29（display on）→
 *     恢复进入熄屏前的亮度。
 * 返回哪些值：
 *   - ESP_OK: 命令发送成功
 *   - ESP_ERR_INVALID_STATE: 面板尚未初始化
 *   - 其它: 面板 IO 返回的错误码
 */
esp_err_t amoled_panel_set_power(bool on);

#ifdef __cplusplus
}
#endif

#endif // AMOLED_PANEL_H
