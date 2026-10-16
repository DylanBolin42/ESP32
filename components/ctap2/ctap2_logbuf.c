/**
 * @file ctap2_logbuf.c
 * @brief 日志环形缓冲的实现
 */

#include "ctap2/ctap2_logbuf.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "esp_log.h"

/* 三个单调递增的计数器，而不是 head/tail 两个下标。
   用下标就得反复判断"绕回来了没有"，是这类代码出错的常见来源；单调计数器
   配合取模寻址，环形回绕由无符号溢出自然处理，判断只剩下减法比较。

   注意：这里的计数器会溢出（uint32_t，8 GiB 日志之后）。无符号减法在回绕时
   结果依然正确，所以溢出不是缺陷。 */
static char     s_buf[CTAP2_LOGBUF_SIZE];
static uint32_t s_written;   /**< 累计写入字节数 */
static uint32_t s_sent;      /**< 累计已交付给主机的字节数 */
static uint32_t s_oldest;    /**< 仍保留的最老字节的累计序号 */

static portMUX_TYPE  s_lock = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_orig;

/**
 * @brief 追加一个字节（调用方必须已持有 s_lock）
 */
static void logbuf_push(char c) {
    s_buf[s_written % CTAP2_LOGBUF_SIZE] = c;
    s_written++;

    /* 写满则丢弃最旧的字节 */
    if (s_written - s_oldest > CTAP2_LOGBUF_SIZE) {
        s_oldest = s_written - CTAP2_LOGBUF_SIZE;
    }
    /* 被丢弃的部分若还没交付给主机，就永远交付不了了，把交付游标推上去，
       否则主机下次会读到一段被覆盖过的垃圾。 */
    if (s_sent < s_oldest) {
        s_sent = s_oldest;
    }
}

/**
 * @brief esp_log 的输出钩子
 *
 * @details
 * 传入参数：
 *   - fmt: [in] 格式串
 *   - ap:  [in] 参数表
 * 做哪些处理：先格式化到栈上小缓冲（截断也不影响日志可用性），存一份进环形
 *            缓冲，然后原样转发给原来的输出端。
 * @note 本函数**绝不能**自己调用 ESP_LOGx——那会递归回自己。因此任何内部
 *       异常都只能静默吞掉。
 * 返回哪些值：原输出端的返回值
 */
static int log_hook(const char *fmt, va_list ap) {
    char    tmp[256];
    va_list ap2;

    va_copy(ap2, ap);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap2);
    va_end(ap2);

    if (n > 0) {
        size_t len = (size_t)n;
        if (len > sizeof(tmp) - 1) {
            len = sizeof(tmp) - 1;      /* 被截断，只存留得下的部分 */
        }
        /* 必须用 SAFE 版本：esp_log 允许在中断上下文里被调用（IDF 的
           ESP_EARLY_LOGx 就会这么做）。用普通的 portENTER_CRITICAL 在 ISR 里
           会触发断言并复位，而这条路径恰恰是 USB 中断最活跃时最容易被踩到的，
           表现出来就是"一插上就重启"。 */
        portENTER_CRITICAL_SAFE(&s_lock);
        for (size_t i = 0; i < len; i++) {
            logbuf_push(tmp[i]);
        }
        portEXIT_CRITICAL_SAFE(&s_lock);
    }

    /* 原样转发。没接 UART 适配器时这段输出没人看，但保留它不花代价，
       一旦接上就多一条独立的观测手段。 */
    return s_orig ? s_orig(fmt, ap) : 0;
}

void ctap2_logbuf_install(void) {
    if (s_orig) {
        return;                         /* 幂等：已经装过了 */
    }
    s_orig = esp_log_set_vprintf(log_hook);
}

void ctap2_logbuf_write(const char *s) {
    if (!s) {
        return;
    }
    portENTER_CRITICAL_SAFE(&s_lock);
    for (const char *p = s; *p; p++) {
        logbuf_push(*p);
    }
    portEXIT_CRITICAL_SAFE(&s_lock);
}

size_t ctap2_logbuf_peek(uint32_t *cursor, uint8_t *out, size_t cap) {
    if (!cursor || !out || cap == 0) {
        return 0;
    }

    portENTER_CRITICAL_SAFE(&s_lock);

    /* 游标落在已被丢弃的区间：抬到仍保留的最老字节。丢掉的读不回来，
       硬读只会拿到被后续日志覆盖过的内容。 */
    if (*cursor < s_oldest) {
        *cursor = s_oldest;
    }

    size_t n = 0;
    if (*cursor < s_written) {
        n = (size_t)(s_written - *cursor);
        if (n > cap) {
            n = cap;
        }
        for (size_t i = 0; i < n; i++) {
            out[i] = (uint8_t)s_buf[(*cursor + i) % CTAP2_LOGBUF_SIZE];
        }
        *cursor += (uint32_t)n;
    }

    portEXIT_CRITICAL_SAFE(&s_lock);
    return n;
}

size_t ctap2_logbuf_read(uint8_t *out, size_t cap) {
    if (!out || cap == 0) {
        return 0;
    }

    portENTER_CRITICAL_SAFE(&s_lock);
    uint32_t pending = s_written - s_sent;
    if (pending > cap) {
        pending = (uint32_t)cap;
    }
    for (uint32_t i = 0; i < pending; i++) {
        out[i] = (uint8_t)s_buf[(s_sent + i) % CTAP2_LOGBUF_SIZE];
    }
    s_sent += pending;
    portEXIT_CRITICAL_SAFE(&s_lock);

    return (size_t)pending;
}
