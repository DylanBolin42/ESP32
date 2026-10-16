/**
 * @file ctap2_usb_glue.c
 * @brief 把 CTAPHID 传输层接到 USB HAL 上，让本机成为一枚 USB 认证器
 * @details
 * 与 ctap2_glue.c 同一个角色：ctap2 组件刻意不认识 USB，usb_hal 刻意不认识
 * CTAP；两边都只暴露函数指针，由 main 这个组装点把它们接起来。
 *
 * 接线一共两条，方向相反：
 *
 *   ctaphid ──ctap2_hid_write_fn──→ usb_hal_hid_send()      设备 → 主机
 *   usb_hal ──usb_hid_report_fn───→ ctaphid_on_report()      主机 → 设备
 *
 * 顺序不可颠倒：上行回调必须在 usb_hal_init() 之前注册好。主机一枚举完就可能
 * 立刻发 INIT，注册晚一步就会丢掉第一条消息，而表现是"浏览器里要拔插一次才
 * 认得"这种很难复现的现象。
 */

#include "ctap2/ctaphid.h"
#include "ctap2/ctap2_env.h"
#include "ctap2/ctap2_logbuf.h"

#include "hal_layer/usb_hal.h"

#include <stdio.h>
#include <stddef.h>

#include "esp_log.h"

static const char *TAG = "CTAP2_USB";

/**
 * @brief CTAPHID 的发包出口
 *
 * @details
 * 传入参数：
 *   - report: [in] 64 字节一包
 *   - timeout_ms: [in] 等待端点空闲的上限
 * 做哪些处理：直接转给 USB HAL。这一层看起来多余，但它把"CTAPHID 依赖 USB"
 *            这件事限制在 main 里：换一条传输（例如将来的 BLE）只需要另写一个
 *            这样的胶水文件，ctap2 组件一行都不用改。
 * 返回哪些值：
 *   - true: 已提交发送
 *   - false: 超时或 USB 未就绪
 */
static bool glue_hid_write(const uint8_t *report, uint32_t timeout_ms) {
    return usb_hal_hid_send(report, timeout_ms);
}

/**
 * @brief 给日志镜像的心跳行填充当前 USB 状态
 *
 * @details
 * 传入参数：
 *   - buf: [out] 输出缓冲
 *   - cap: [in] 缓冲容量
 * 做哪些处理：写入一句人类可读的状态。心跳是区分"应用死了"与"只有 USB 死了"
 *            的关键证据——如果 flash 里的心跳一直在增长、而 USB 状态始终是
 *            "未枚举"，那就说明应用活着、问题出在 USB 这一层，排查方向完全不同。
 * 返回哪些值：无
 */
void ctap2_usb_status(char *buf, size_t cap) {
    snprintf(buf, cap, "USB已枚举=%s", usb_hal_hid_mounted() ? "是" : "否");
}

/**
 * @brief 启动 USB 认证器
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 注入 CTAPHID 的发包出口
 *   2. 把 USB HAL 的上行回调指向 CTAPHID
 *   3. 安装 TinyUSB 驱动并启动 CTAPHID 任务
 * @note 调用本函数会**永久接管 USB 口**，串口控制台从此不可用。日志改由
 *       ctap2_logbuf 缓冲，主机通过 CTAPHID 的厂商命令 0x40 取回。
 * 返回哪些值：
 *   - ESP_OK: 已启动
 *   - 其它: USB 驱动安装失败，或 CTAPHID 启动失败（例如发包出口没接上）
 */
esp_err_t ctap2_usb_start(void) {
    ctap2_set_hid_writer(glue_hid_write);
    usb_hal_set_report_handler(ctaphid_on_report);

    esp_err_t err = usb_hal_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB HAL 初始化失败，本设备将不会出现在主机上");
        return err;
    }

    if (!ctaphid_start()) {
        ESP_LOGE(TAG, "CTAPHID 启动失败");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "USB 认证器已就绪：等待主机 CHROME/系统 的 CTAPHID 握手");
    return ESP_OK;
}
