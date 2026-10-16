/**
 * @file ctap2_logflash.c
 * @brief 日志镜像到 flash 分区的实现
 */

#include "ctap2/ctap2_logflash.h"
#include "ctap2/ctap2_logbuf.h"

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_partition.h"
#include "esp_system.h"

static const char *TAG = "LOGFLASH";

/** 把 RAM 日志追写到 flash 的周期。
 *
 * 定成 50 ms 而不是更"合理"的几百毫秒，是因为要抓的正是**卡死前的最后几行**：
 * 上一轮用 400 ms，日志停在一行表格中间，无法判断那之后还发生过什么——
 * 到底是卡在打印，还是打印之后又走了一段才卡住，完全分不出来。
 * 诊断期多写一点 flash 完全值得；确认稳定后可以调回去。 */
#define FLUSH_PERIOD_MS 50

/** 心跳周期。心跳用来证明"应用还活着"，是区分"应用死了"与"只有 USB 死了"的关键。 */
#define HEARTBEAT_PERIOD_MS 2000

/** 单次搬运的字节数 */
#define FLUSH_CHUNK 256

static const esp_partition_t        *s_part;
static ctap2_logflash_status_fn      s_status;
static size_t                        s_written;   /**< 已写入分区的字节数 */
static uint32_t                      s_cursor;    /**< 已镜像的日志位置 */
static uint32_t                      s_fail;      /**< 写入失败次数 */

/**
 * @brief 往分区尾部追加一段字节
 * @details 写满即止。失败时只累加计数——这里绝不能调用 ESP_LOGx：
 *          日志会回流到同一个缓冲，而缓冲正是本函数要消费的东西，会自我放大。
 */
static void raw_append(const void *data, size_t len) {
    if (!s_part || len == 0) {
        return;
    }
    if (s_written + len > s_part->size) {
        return;                                 /* 分区写满，静默停止 */
    }
    if (esp_partition_write(s_part, s_written, data, len) != ESP_OK) {
        s_fail++;
        return;
    }
    s_written += len;
}

/**
 * @brief 写入一条包含复位原因与运行时间的心跳
 *
 * @details 心跳直接写分区，**不经过日志缓冲**。理由：如果应用已经卡死到
 *          连日志都写不进来，我们仍然想知道"卡死发生在第几秒"，而经缓冲的
 *          心跳同样会丢。
 */
static void write_heartbeat(void) {
    char    line[192];
    char    status[96] = "";
    uint32_t ms = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    if (s_status) {
        s_status(status, sizeof(status));
    }

    int n = snprintf(line, sizeof(line),
                     "[%8u ms] 心跳 %s 已写=%u 写失败=%u\n",
                     (unsigned)ms, status, (unsigned)s_written, (unsigned)s_fail);
    if (n > 0) {
        raw_append(line, (size_t)n);
    }
}

static void logflash_task(void *arg) {
    (void)arg;

    /* 启动标记单独一条，含复位原因。复位原因能直接区分"上电/软件复位/看门狗复位/
       异常复位"，是判断"是不是在反复重启"的第一手证据。 */
    static const char *const reason_name[] = {
        "未知", "上电", "外部", "软件", "异常/看门狗", "中断看门狗",
        "任务看门狗", "其它看门狗", "深度睡眠", " brownout", "SDIO",
    };
    esp_reset_reason_t rr = esp_reset_reason();
    char    head[128];
    int     hn = snprintf(head, sizeof(head), "\n===== 启动，复位原因: %s (%d) =====\n",
                          (rr < sizeof(reason_name) / sizeof(reason_name[0]))
                              ? reason_name[rr] : "?",
                          (int)rr);
    if (hn > 0) {
        raw_append(head, (size_t)hn);
    }

    TickType_t last_hb = xTaskGetTickCount();

    while (1) {
        uint8_t buf[FLUSH_CHUNK];
        size_t  n = ctap2_logbuf_peek(&s_cursor, buf, sizeof(buf));
        if (n) {
            raw_append(buf, n);
            continue;                           /* 把积压一次搬完 */
        }

        if (xTaskGetTickCount() - last_hb >= pdMS_TO_TICKS(HEARTBEAT_PERIOD_MS)) {
            write_heartbeat();
            last_hb = xTaskGetTickCount();
        }

        vTaskDelay(pdMS_TO_TICKS(FLUSH_PERIOD_MS));
    }
}

bool ctap2_logflash_start(ctap2_logflash_status_fn status) {
    s_status = status;

    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                      (esp_partition_subtype_t)0x40,
                                      CTAP2_LOGFLASH_PARTITION);
    if (!s_part) {
        ESP_LOGE(TAG, "找不到日志分区 '%s'，请检查 partitions.csv", CTAP2_LOGFLASH_PARTITION);
        return false;
    }

    /* 擦除的代价是 flash cache 停摆几十毫秒，所以只做一次，之后全部走纯写入
       （分区是空的，不需要再擦）。 */
    esp_err_t err = esp_partition_erase_range(s_part, 0, s_part->size);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "擦除日志分区失败: %s", esp_err_to_name(err));
        return false;
    }

    s_written = 0;
    s_cursor  = 0;
    s_fail    = 0;

    /* 4KB 而非更小：本任务会调 esp_partition_write，而底层 SPI flash 操作本身
       也要吃栈。栈不够的表现是"日志镜像是空的"——一件看不出原因的事，
       所以宁可给宽一点。 */
    if (xTaskCreate(logflash_task, "logflash", 4096, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "日志镜像任务创建失败");
        return false;
    }

    ESP_LOGI(TAG, "日志镜像已启动（分区 '%s'，%u 字节，偏移 0x%x）",
             CTAP2_LOGFLASH_PARTITION, (unsigned)s_part->size, (unsigned)s_part->address);
    return true;
}
