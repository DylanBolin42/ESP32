/**
 * @file usb_hal.h
 * @brief USB OTG 硬件抽象层：把本机做成一个 CTAPHID 认证器设备
 * @details
 * 本层只做一件事：让主机看见一个符合 FIDO 规范的 USB HID 接口，并把它的
 * 中断端点搬进搬出。分包、通道、保活那些协议语义在 ctap2/ctaphid.c 里，
 * 不在这里——HAL 不该认识 CTAP 的命令码。
 *
 * **一次性的取舍**：ESP32-S3 只有一个 USB PHY，GPIO19/20 上的
 * USB-Serial-JTAG 控制器与 USB-OTG 控制器互斥。调用本模块意味着放弃串口
 * 控制台，之后设备日志只能靠 CTAPHID 的厂商自定义命令取回
 * （见 ctap2_logbuf.h）。这也正是本模块不放进 hal_init_all() 的原因：
 * 它是带副作用的传输选择，不是一个可以无条件初始化的外设。
 */

#ifndef USB_HAL_H
#define USB_HAL_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** CTAPHID 报文长度：USB HID 中断端点一包就是 64 字节 */
#define USB_HID_REPORT_SIZE 64

/**
 * @brief 收到一包 USB HID 报文的回调
 *
 * @details
 * 传入参数：
 *   - report: [in] 报文内容，长度恰为 USB_HID_REPORT_SIZE
 *   - len: [in] 字节数
 * 做哪些处理：由集成方实现。**必须立即拷贝走并尽快返回**：本回调运行在
 *            TinyUSB 的任务里，在这里做重活会把整个 USB 栈拖住。
 * 返回哪些值：无
 */
typedef void (*usb_hid_report_fn)(const uint8_t *report, size_t len);

/**
 * @brief 安装 TinyUSB 设备驱动并暴露 CTAPHID 所需的 HID 接口
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 用本文件内置的设备描述符、配置描述符与 FIDO HID 报表描述符安装驱动
 *   2. 由 esp_tinyusb 建立 USB 事件任务
 * 返回哪些值：
 *   - ESP_OK: 安装成功
 *   - 其它: tinyusb_driver_install 的失败码
 */
esp_err_t usb_hal_init(void);

/**
 * @brief 注册上行报文回调
 *
 * @details
 * 传入参数：
 *   - fn: [in] 回调函数；传 NULL 表示摘除
 * 做哪些处理：记录指针。可在 usb_hal_init() 前后任意时刻调用。
 * 返回哪些值：无
 */
void usb_hal_set_report_handler(usb_hid_report_fn fn);

/**
 * @brief 发送一包 USB HID 报文
 *
 * @details
 * 传入参数：
 *   - report: [in] 恰好 USB_HID_REPORT_SIZE 字节
 *   - timeout_ms: [in] 等待发送端点空闲的上限
 * 做哪些处理：轮询端点是否空闲，空闲则提交发送。中断端点一次只能挂一包，
 *            所以这里必须等待而不是丢弃——丢一包会让主机收到半条 CTAPHID
 *            消息，表现为难以定位的随机失败。
 * 返回哪些值：
 *   - true: 已提交
 *   - false: 超时、未枚举，或底层提交失败
 */
bool usb_hal_hid_send(const uint8_t *report, uint32_t timeout_ms);

/**
 * @brief 查询 USB 是否已被主机枚举
 *
 * @details
 * 传入参数：无
 * 做哪些处理：读取挂载标志。
 * 返回哪些值：
 *   - true: 已配置（SET_CONFIGURATION 之后）
 *   - false: 未插入主机或尚未枚举完成
 */
bool usb_hal_hid_mounted(void);

#ifdef __cplusplus
}
#endif

#endif // USB_HAL_H
