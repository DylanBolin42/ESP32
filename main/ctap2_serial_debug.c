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

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#include "ctap2/ctap2.h"

static const char *TAG = "CTAP2_SERIAL";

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
        if (fgets(s_line, sizeof(s_line), stdin) == NULL) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        /* 去掉行尾 CR/LF */
        size_t len = strlen(s_line);
        while (len > 0 && (s_line[len - 1] == '\n' || s_line[len - 1] == '\r')) {
            s_line[--len] = '\0';
        }

        if (strncmp(s_line, ">> ", 3) != 0) {
            continue;                       /* 回显、日志、空行 —— 忽略 */
        }

        if (strcmp(s_line + 3, "PING") == 0) {
            fputs("<< PONG\r\n", stdout);
            fflush(stdout);
            continue;
        }

        size_t req_len = hex_decode(s_line + 3, s_req, sizeof(s_req));
        if (req_len == (size_t)-1) {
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
    /* 栈需求不大：所有缓冲区都是静态的，栈上只有调用帧 */
    xTaskCreate(ctap2_serial_task, "ctap2_serial", 4096, NULL, 4, NULL);
}
