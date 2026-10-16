/**
 * @file usb_hal.c
 * @brief USB HAL 实现：用 TinyUSB 暴露一个 FIDO CTAPHID 的 HID 接口
 * @details
 * 描述符是本文件的核心，也是最容易"看起来对、实际不通"的部分：
 *
 *   - 主机（浏览器）靠 **报表描述符里的 Usage Page 0xF1D0 / Usage 0x01**
 *     认出这是一枚 FIDO 认证器，而不是靠接口描述符里的类别字段；
 *   - CTAPHID 的一包固定 64 字节，所以两个中断端点的 wMaxPacketSize 都必须是
 *     64，报文描述符里的 Report Count 也必须是 64；
 *   - IN 与 OUT 端点**都要有**：只有 IN 的话设备能回话却听不到请求，
 *     Chrome 会看到设备但永远连不上。
 *
 * 这些数值错一个，表现都是"设备插上了但浏览器没反应"，所以每条都写了出处。
 */

#include "hal_layer/usb_hal.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_mac.h"

#include "tinyusb.h"
#include "class/hid/hid_device.h"

static const char *TAG = "USB_HAL";

/* ========================================================================= */
/*                                USB 描述符                                  */
/* ========================================================================= */

/* 这两个 VID/PID 只是开发期占位：0x303A 是 Espressif 的厂商号，0x4A01 是本项目
   自选的。正式做产品必须向 USB-IF 申请自己的 VID/PID，并注意 FIDO 认证对
   AAGUID 与厂商信息另有要求。此处显式写明，免得日后被当成"已经合规"。 */
#define USB_VID 0x303A
#define USB_PID 0x4A01

#define HID_ITF_NUM   0
#define EPNUM_HID_IN  0x81
#define EPNUM_HID_OUT 0x02

/**
 * FIDO CTAPHID 的 HID 报表描述符。
 * 常量 0xF1D0 是 FIDO Alliance 的 Usage Page；0x20/0x21 分别是输入/输出报表
 * 的 Usage。整段照抄规范描述，改动任何一个字节都会让浏览器认不出设备。
 */
static const uint8_t s_hid_report_desc[] = {
    0x06, 0xD0, 0xF1,       /* Usage Page (FIDO Alliance)      */
    0x09, 0x01,             /* Usage (CTAPHID)                 */
    0xA1, 0x01,             /* Collection (Application)        */
    0x09, 0x20,             /*   Usage (Input Report Data)     */
    0x15, 0x00,             /*   Logical Minimum (0)           */
    0x26, 0xFF, 0x00,       /*   Logical Maximum (255)         */
    0x75, 0x08,             /*   Report Size (8)               */
    0x95, 0x40,             /*   Report Count (64)             */
    0x81, 0x02,             /*   Input (Data,Var,Abs)          */
    0x09, 0x21,             /*   Usage (Output Report Data)    */
    0x15, 0x00,             /*   Logical Minimum (0)           */
    0x26, 0xFF, 0x00,       /*   Logical Maximum (255)         */
    0x75, 0x08,             /*   Report Size (8)               */
    0x95, 0x40,             /*   Report Count (64)             */
    0x91, 0x02,             /*   Output (Data,Var,Abs)         */
    0xC0,                   /* End Collection                  */
};

/** 配置描述符总长：配置(9) + 接口(9) + HID(9) + 端点 IN(7) + 端点 OUT(7) */
#define CONFIG_DESC_TOTAL_LEN (9 + 9 + 9 + 7 + 7)

static const uint8_t s_config_desc[] = {
    /* 配置描述符 */
    0x09, TUSB_DESC_CONFIGURATION,
    U16_TO_U8S_LE(CONFIG_DESC_TOTAL_LEN),
    0x01,                   /* bNumInterfaces        */
    0x01,                   /* bConfigurationValue   */
    0x00,                   /* iConfiguration        */
    0x80,                   /* bmAttributes: 总线供电 */
    0x32,                   /* bMaxPower: 100 mA     */

    /* 接口描述符：HID，无引导协议 */
    0x09, TUSB_DESC_INTERFACE,
    HID_ITF_NUM,
    0x00,                   /* bAlternateSetting     */
    0x02,                   /* bNumEndpoints: IN+OUT */
    0x03,                   /* bInterfaceClass: HID  */
    0x00,                   /* bInterfaceSubClass    */
    0x00,                   /* bInterfaceProtocol: 无 */
    0x00,                   /* iInterface            */

    /* HID 描述符：声明报表描述符的长度，主机据此来取它 */
    0x09, HID_DESC_TYPE_HID,
    U16_TO_U8S_LE(0x0111),  /* bcdHID         */
    0x00,                   /* bCountryCode   */
    0x01,                   /* bNumDescriptors */
    HID_DESC_TYPE_REPORT,
    U16_TO_U8S_LE(sizeof(s_hid_report_desc)),

    /* 中断端点 IN：设备 → 主机 */
    0x07, TUSB_DESC_ENDPOINT,
    EPNUM_HID_IN, TUSB_XFER_INTERRUPT,
    U16_TO_U8S_LE(USB_HID_REPORT_SIZE),
    0x01,                   /* bInterval: 1 ms */

    /* 中断端点 OUT：主机 → 设备 */
    0x07, TUSB_DESC_ENDPOINT,
    EPNUM_HID_OUT, TUSB_XFER_INTERRUPT,
    U16_TO_U8S_LE(USB_HID_REPORT_SIZE),
    0x01,
};

static const tusb_desc_device_t s_dev_desc = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,
    .bDeviceClass       = 0x00,     /* 类别在接口上声明 */
    .bDeviceSubClass    = 0x00,
    .bDeviceProtocol    = 0x00,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USB_VID,
    .idProduct          = USB_PID,
    .bcdDevice          = 0x0100,
    .iManufacturer      = 0x01,
    .iProduct           = 0x02,
    .iSerialNumber      = 0x03,
    .bNumConfigurations = 0x01,
};

/** 序列号缓冲：内容在 usb_hal_init() 里由芯片 MAC 生成 */
static char s_serial[16];

/* 下标 0 是语言 ID，esp_tinyusb 会把它当成两字节的语言标识，不是字符串 */
static const char s_str_lang[2] = { 0x09, 0x04 };   /* en-US */

static const char *s_string_desc[] = {
    s_str_lang,
    "Espressif",
    "ESP32-S3 Passkey",
    s_serial,
};

static const tinyusb_config_t s_tusb_cfg = {
    .device_descriptor        = &s_dev_desc,
    .string_descriptor        = s_string_desc,
    .string_descriptor_count  = (int)(sizeof(s_string_desc) / sizeof(s_string_desc[0])),
    .external_phy             = false,
    .configuration_descriptor = s_config_desc,
    .self_powered             = false,
    .vbus_monitor_io          = -1,
};

/* ========================================================================= */
/*                                运行状态                                   */
/* ========================================================================= */

static usb_hid_report_fn s_report_fn;
static volatile bool      s_mounted;
static bool               s_inited;

/* ========================================================================= */
/*                            TinyUSB 回调                                   */
/* ========================================================================= */

/** 返回 FIDO HID 报表描述符。主机取它来判断"这是不是一枚安全密钥"。 */
uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance) {
    (void)instance;
    return s_hid_report_desc;
}

/**
 * 应答 HID GET_REPORT。
 * FIDO 的 CTAPHID 不使用控制传输读数据（一切走中断 OUT 端点），但主机会在
 * 枚举后探测性地读一次，实现为空会让 TinyUSB 断言失败，故回一段零。
 */
uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen) {
    (void)instance; (void)report_id; (void)report_type;
    memset(buffer, 0, reqlen);
    return reqlen;
}

/**
 * HID 中断 OUT 端点收到数据时的入口。
 * TinyUSB 对中断端点的数据也是从这里交付的（见 hid_device.c 的 hidd_xfer_cb），
 * 而不是另开一个回调。buffer 是端点内部缓冲，回调返回后可能被复用，所以这里
 * 必须由 s_report_fn 立即拷走。
 */
void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize) {
    (void)instance; (void)report_id;
    if (report_type != HID_REPORT_TYPE_OUTPUT) {
        return;
    }
    if (s_report_fn) {
        s_report_fn(buffer, bufsize);
    }
}

void tud_mount_cb(void) {
    s_mounted = true;
    ESP_LOGI(TAG, "USB 已被主机枚举");
}

void tud_umount_cb(void) {
    s_mounted = false;
    ESP_LOGW(TAG, "USB 已从主机断开");
}

/* ========================================================================= */
/*                                对外接口                                   */
/* ========================================================================= */

esp_err_t usb_hal_init(void) {
    if (s_inited) {
        return ESP_OK;
    }

    /* 序列号取自芯片 MAC，而不是写死。主机与浏览器会按序列号区分设备；写死会
       让两块板子在上位机看来是同一台，缓存凭据时互相串味。
       取失败不中止——序列号只是标识，不是功能前提。 */
    uint8_t mac[6] = { 0 };
    if (esp_read_mac(mac, ESP_MAC_BASE) == ESP_OK) {
        snprintf(s_serial, sizeof(s_serial), "%02x%02x%02x%02x%02x%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        ESP_LOGW(TAG, "读取 MAC 失败，序列号退化为固定值");
        snprintf(s_serial, sizeof(s_serial), "esp32s3unknown");
    }

    /* 这两条日志把安装过程夹在中间，是为了在"卡死"时能一眼分辨层次：
       只有"开始"没有"返回"，说明卡在 tinyusb_driver_install 里（其中包含
       usb_new_phy、描述符配置、tusb_init 三步，前一步成功与否由它自己的日志
       体现）；两条都在，说明 USB 栈本身没问题，问题在更上层。 */
    ESP_LOGI(TAG, "开始安装 TinyUSB 驱动");

    esp_err_t err = tinyusb_driver_install(&s_tusb_cfg);

    ESP_LOGI(TAG, "tinyusb_driver_install 返回 %s", esp_err_to_name(err));
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "TinyUSB 驱动安装失败: %s", esp_err_to_name(err));
        return err;
    }

    s_inited = true;
    ESP_LOGI(TAG, "TinyUSB 已启动（VID:PID = %04X:%04X，序列号 %s）",
             USB_VID, USB_PID, s_serial);
    return ESP_OK;
}

void usb_hal_set_report_handler(usb_hid_report_fn fn) {
    s_report_fn = fn;
}

bool usb_hal_hid_mounted(void) {
    return s_mounted;
}

bool usb_hal_hid_send(const uint8_t *report, uint32_t timeout_ms) {
    if (!report || !s_inited) {
        return false;
    }
    /* 未枚举时直接失败：让它在这里空转 timeout_ms 毫无意义，主机根本没在听。 */
    if (!s_mounted) {
        return false;
    }

    TickType_t start = xTaskGetTickCount();
    for (;;) {
        /* 中断端点一次只能挂一包，tud_hid_ready() 为真才轮到我们发 */
        if (tud_hid_ready() && tud_hid_report(0, report, USB_HID_REPORT_SIZE)) {
            return true;
        }
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(timeout_ms)) {
            return false;
        }
        vTaskDelay(1);
    }
}
