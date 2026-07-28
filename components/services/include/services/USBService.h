/**
 * @file USBService.h
 * @brief USB 服务抽象接口
 * @details 未来预留支持 TinyUSB, HID, CCID (用于 FIDO2/Smartcard), CDC (虚拟串口), Vendor 协议栈接口。
 */

#ifndef USB_SERVICE_H
#define USB_SERVICE_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    USB_MODE_CDC = 0,
    USB_MODE_HID = 1,
    USB_MODE_CCID = 2,
    USB_MODE_VENDOR = 3,
} usb_mode_t;

/**
 * @brief 初始化 USB 服务
 * 
 * @details
 * 传入参数：无
 * 做哪些处理：配置 TinyUSB 描述符及协议栈回调（预留桩）。
 * 返回哪些值：
 *   - ESP_OK: 初始化成功
 */
esp_err_t usb_service_init(void);

/**
 * @brief 切换 USB 工作模式
 * 
 * @details
 * 传入参数：
 *   - mode: [in] 目标 USB 模式枚举 (CDC, HID, CCID, VENDOR)
 * 做哪些处理：重新加载 USB 描述符并复位 USB 总线。
 * 返回哪些值：
 *   - ESP_OK: 切换成功
 */
esp_err_t usb_service_set_mode(usb_mode_t mode);

#ifdef __cplusplus
}
#endif

#endif // USB_SERVICE_H
