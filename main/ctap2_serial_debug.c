/**
 * @file ctap2_serial_debug.c
 * @brief 开发期串口调试通道：把 CTAP2 核心暴露在控制台串口上
 * @details
 * 存在的理由：一旦 USB 口交给 TinyUSB 去做 CTAPHID，串口日志就没了，而这正是
 * 密码学最需要被观察的时刻。因此先让 CTAP2 核心跑在串口上，用宿主机的
 * python-fido2（一个独立的、符合规范的客户端库）把它完整驱动一遍，最后一步
 * 才把同一个 ctap2_process() 挂到 USB 传输上。
 *
 * 行协议（全部为 ASCII，故不受控制台行编辑与日志交错影响）：
 *   宿主 → 设备：  ">> " + <请求的十六进制> + 换行
 *   设备 → 宿主：  "<< " + <状态码与响应的十六进制> + 换行
 *   保活探测：      ">> PING"  →  "<< PONG"
 *
 * 请求与响应都使用不同前缀，因此即使控制台把我们的输入回显回来，宿主机也不会
 * 把回显误当成响应；同时 ESP_LOG 的输出行会被宿主机的解析器直接忽略。
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "ctap2/ctap2.h"
#include "hal_layer/button_hal.h"

static const char *TAG = "CTAP2_SERIAL";

/** 单次 read 的暂存区大小 */
#define LINE_RX_CHUNK 64

/** 半行在这么久内没有新字节到来，就认为这一行已经结束（毫秒） */
#define LINE_IDLE_MS 300

/** 单行文本上限：十六进制是 2 字符/字节，故 2*(MAX_MSG_SIZE+1) 足矣，留足余量 */
#define LINE_CAP (2 * (CTAP2_MAX_MSG_SIZE + 1) + 16)

static char    s_line[LINE_CAP];
static uint8_t s_req[CTAP2_MAX_MSG_SIZE + 1];
static uint8_t s_resp[CTAP2_MAX_MSG_SIZE + 1];

/**
 * @brief 将十六进制字符转为半字节值
 * 返回 0-15，非法字符返回 -1。
 */
static int hex_nib(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/**
 * @brief 解析十六进制字符串为字节数组
 * 返回字节数；含非法字符或长度为奇数或超出容量时返回 (size_t)-1。
 */
static size_t hex_decode(const char *s, uint8_t *out, size_t cap) {
    size_t n = 0;
    while (*s != '\0') {
        if (s[1] == '\0') return (size_t)-1;         /* 奇数个字符 */
        int hi = hex_nib(s[0]);
        int lo = hex_nib(s[1]);
        if (hi < 0 || lo < 0) return (size_t)-1;
        if (n >= cap) return (size_t)-1;
        out[n++] = (uint8_t)((hi << 4) | lo);
        s += 2;
    }
    return n;
}

/**
 * @brief 从 stdin 读入一整行
 *
 * @details
 * 传入参数：
 *   - dst: [out] 输出缓冲
 *   - cap: [in] 缓冲容量
 * 做哪些处理：反复调用 read() 累积字节，直到遇到换行、缓冲区将满，
 *            或半行在 LINE_IDLE_MS 内再无新字节。
 *
 * 为什么不用 fgets()：本板的主控制台是 USB-Serial-JTAG，其 VFS 的读是
 * **非阻塞**的（见 esp-idf 的 usb_serial_jtag_vfs.c：注释原文为
 * "The default implementation does not honor this flag, all reads are
 * non-blocking"）。端口一时没有数据时，read 立刻返回 -1/EWOULDBLOCK 或
 * 短读；而 fgets 会把短读当成行结束，于是长请求会被从中间截断——超过约
 * 70 个字符的请求行都解不出合法十六进制，正是这个原因。
 * 这里的语义是"读到换行为止"，短读只代表"这一瞬间没有更多数据"，
 * 因此可以安全地继续等。
 * 返回哪些值：
 *   - 读到的字节数（不含行尾换行；可能为 0 表示这一段没有输入）
 */
static size_t read_line(char *dst, size_t cap) {
    size_t     n = 0;
    TickType_t last_rx = xTaskGetTickCount();

    while (n + 1 < cap) {
        uint8_t chunk[LINE_RX_CHUNK];
        int     r = read(STDIN_FILENO, chunk, sizeof(chunk));

        if (r > 0) {
            last_rx = xTaskGetTickCount();
            for (int i = 0; i < r; i++) {
                if (chunk[i] == '\n') {
                    dst[n] = '\0';
                    return n;
                }
                /* 该 VFS 默认已做 CRLF 归一化，这里再挡一道以防改动配置 */
                if (chunk[i] != '\r' && n + 1 < cap) {
                    dst[n++] = (char)chunk[i];
                }
            }
            continue;
        }

        /* r <= 0：只是此刻没有数据。已经收到半行且迟迟没有后续，才收尾。 */
        if (n > 0 && (xTaskGetTickCount() - last_rx) > pdMS_TO_TICKS(LINE_IDLE_MS)) {
            break;
        }
        vTaskDelay(1);
    }

    dst[n] = '\0';
    return n;
}

/**
 * @brief 以 "<< " 前缀输出十六进制响应
 */
static void emit_hex(const uint8_t *p, size_t n) {
    fputs("<< ", stdout);
    for (size_t i = 0; i < n; i++) {
        printf("%02x", p[i]);
    }
    fputs("\r\n", stdout);
    fflush(stdout);
}

/**
 * @brief 串口调试通道主循环
 *
 * @details
 * 传入参数：
 *   - arg: [in] 未使用
 * 做哪些处理：逐行读取控制台输入；对以 ">> " 开头的行解析十六进制并调用
 *            ctap2_process，随后以 "<< " 前缀回写"状态码 + CBOR 响应"；
 *            其余行（含控制台回显与自身日志）一律忽略。
 * 返回哪些值：无（任务永不返回）
 */
static void ctap2_serial_task(void *arg) {
    (void)arg;

    ESP_LOGI(TAG, "串口 CTAP2 调试通道已就绪（等待 '>> <hex>' 行）");

    while (1) {
        size_t len = read_line(s_line, sizeof(s_line));
        if (len == 0) {
            continue;
        }

        if (strncmp(s_line, ">> ", 3) != 0) {
            continue;                       /* 回显、日志、空行 —— 忽略 */
        }

        if (strcmp(s_line + 3, "PING") == 0) {
            fputs("<< PONG\r\n", stdout);
            fflush(stdout);
            continue;
        }

        /* 按键查询：回 01 表示按下、00 表示未按下。
           与 CTAP2 无关，纯粹为了能把"用户到场"这条链路单独验通。 */
        if (strcmp(s_line + 3, "BTN") == 0) {
            emit_hex((const uint8_t[]){
                         button_hal_is_pressed(BUTTON_BOOT) ? 0x01 : 0x00}, 1);
            continue;
        }

        /* 引脚扫描：回 6 字节位图，第 N 位为 1 表示 GPIO N 读到低电平。
           用途是定位外部信号（例如按键）实际接在哪根引脚上——本仓库的
           board_config.h 与官方引脚表不一致，只能实测。
           注意：它会把这些引脚统统改成带上拉输入，I2C/屏幕等在此之后不可用，
           属于一次性 bring-up 工具。 */
        if (strcmp(s_line + 3, "SCAN") == 0) {
            ESP_LOGW(TAG, "引脚扫描中：会把 GPIO 临时改成输入，此后 I2C/屏幕不再可用");
            uint8_t bmp[6] = {0};
            for (int pin = 0; pin <= 47; pin++) {
                bool low = false;
                if (button_hal_probe_pin(pin, &low) == ESP_OK && low) {
                    bmp[pin / 8] |= (uint8_t)(1u << (pin % 8));
                }
            }
            emit_hex(bmp, sizeof(bmp));
            continue;
        }

        size_t req_len = hex_decode(s_line + 3, s_req, sizeof(s_req));
        if (req_len == (size_t)-1) {
            /* 发出这条日志的原因：hex 解码失败与 CTAP2 层拒绝都会返回裸的
               0x03，从宿主侧无法区分。把实际收到的内容打出来，才能在
               "是链路丢了字节"和"是请求本身有问题"之间做出判断。 */
            size_t got = strlen(s_line + 3);
            ESP_LOGW(TAG, "十六进制解码失败：收到 %u 字符%s",
                     (unsigned)got, got ? "（前 96 字符如下）" : "（空行）");
            if (got) {
                ESP_LOGW(TAG, "  实际内容: %.96s", s_line + 3);
            }
            emit_hex((const uint8_t[]){CTAP1_ERR_INVALID_LENGTH}, 1);
            continue;
        }

        size_t  payload_len = 0;
        uint8_t status = ctap2_process(s_req, req_len,
                                       s_resp + 1, sizeof(s_resp) - 1,
                                       &payload_len);

        s_resp[0] = status;
        emit_hex(s_resp, payload_len + 1);
    }
}

/**
 * @brief 启动串口 CTAP2 调试通道
 *
 * @details
 * 传入参数：无
 * 做哪些处理：创建一个优先级低于主循环的任务并常驻，负责串口行协议的收发。
 * 返回哪些值：无
 */
void ctap2_serial_debug_start(void) {
    /* 8KB 而非更小：收发缓冲区都是静态的，但 MakeCredential 会把 authData、
       凭据 ID、CBOR 编码器上下文留在栈上，mbedtls 的 ECP/GCM 也各有上下文。
       实测余量充足；若将来在更深的任务里调用 ctap2_process()，需重新核算。 */
    xTaskCreate(ctap2_serial_task, "ctap2_serial", 8192, NULL, 4, NULL);
}
