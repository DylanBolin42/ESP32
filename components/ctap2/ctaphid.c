/**
 * @file ctaphid.c
 * @brief CTAPHID 传输层实现：分包、重组、通道管理、保活
 */

#include "ctap2/ctaphid.h"
#include "ctap2/ctap2_env.h"
#include "ctap2/ctap2_logbuf.h"
#include "ctap2_crypto.h"       /* 私有头：复用同一套熵源分配通道号 */

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"

static const char *TAG = "CTAPHID";

/** 重组缓冲上限：CTAP2 消息本体 + 1 字节命令码 */
#define CTAPHID_RX_CAP (CTAP2_MAX_MSG_SIZE + 1)

/** 发送缓冲上限：1 字节状态码 + CTAP2 净荷 */
#define CTAPHID_TX_CAP (CTAP2_MAX_MSG_SIZE + 1)

/** 一次厂商日志命令最多回多少字节，超过由主机反复取 */
#define CTAPHID_LOG_CHUNK 1024

/** 保活间隔（毫秒）。规范建议 100 ms 量级：太慢主机会先超时。 */
#define CTAPHID_KEEPALIVE_MS 100

/** 单包发送等待上限。超过就放弃整条响应，避免一个卡住的端点吊死整个任务。 */
#define CTAPHID_SEND_TIMEOUT_MS 200

/** 待处理报文队列深度。主机不会连续猛发，够用即可。 */
#define CTAPHID_REPORT_QUEUE_DEPTH 8

/* ========================================================================= */
/*                                内部状态                                   */
/* ========================================================================= */

/** 一条待处理的 CTAP2 请求 */
typedef struct {
    uint8_t data[CTAPHID_RX_CAP];
    size_t  len;
} ctap_req_t;

/** 一条 CTAP2 响应 */
typedef struct {
    uint8_t status;
    uint8_t data[CTAPHID_TX_CAP];
    size_t  len;
} ctap_resp_t;

/** 分包重组状态 */
typedef struct {
    bool     active;        /**< 正在等续包 */
    uint32_t cid;
    uint8_t  cmd;
    uint16_t bcnt;          /**< 本消息总净荷长度 */
    size_t   got;           /**< 已收字节数 */
    uint8_t  next_seq;      /**< 下一个续包的序号 */
    uint8_t  buf[CTAPHID_RX_CAP];
} ctaphid_rx_t;

static ctaphid_rx_t s_rx;
static uint32_t     s_cid;              /**< 当前分配出去的通道号，0 表示未分配 */
static bool         s_started;
static volatile bool s_cancel;          /**< 主机是否撤销了当前操作 */

static ctap2_hid_write_fn s_hid_write;

static QueueHandle_t s_report_q;        /**< 64 字节一包 */
static QueueHandle_t s_req_q;           /**< 重组后的 CTAP2 请求 */
static QueueHandle_t s_resp_q;          /**< CTAP2 响应 */

/* 下面这几个缓冲刻意做成**静态**而不是栈上局部变量，这是踩过坑之后改的：
 *
 * ctap_req_t(1KB) + ctap_resp_t(1KB) + tx(1KB) 加起来超过 3KB，而 CTAPHID 任务
 * 的栈只有 4KB。C 编译器在函数入口就为整个栈帧预留空间——哪怕某条分支没走到，
 * 那几块也照样占着——于是任务一启动就溢出，被 FreeRTOS 的栈哨兵抓住并 panic。
 * 现象是"设备刚被主机认到就重启"，从主机侧完全看不出与栈有关。
 *
 * 这些缓冲只有一个消费者（CTAPHID 任务自身），做成静态既不占栈，也不引入
 * 共享风险。将来若真要多通道并发，需要重新设计而不是把它们挪回栈上。 */
static uint8_t     s_rep[CTAPHID_PACKET_SIZE];
static ctap_req_t  s_pending;
static ctap_resp_t s_answ;
static uint8_t     s_tx[CTAPHID_TX_CAP];

/* ========================================================================= */
/*                                  发送                                     */
/* ========================================================================= */

/**
 * @brief 把一条 CTAPHID 消息分包发出
 *
 * @details
 * 传入参数：
 *   - cid: [in] 通道号
 *   - cmd: [in] 命令码（函数内部负责补上 TYPE_INIT 位）
 *   - payload: [in] 净荷，可为 NULL（长度须为 0）
 *   - len: [in] 净荷长度
 * 做哪些处理：先发一个初始化包（含总长度），再按 59 字节切续包，序号从 0 递增。
 *            任何一包发送失败即整体放弃——发一半的消息对主机来说和没发一样，
 *            而继续硬发只会让主机把后续包当成另一条消息的开头。
 * 返回哪些值：无
 */
static void ctaphid_send(uint32_t cid, uint8_t cmd, const uint8_t *payload, size_t len) {
    if (!s_hid_write) {
        return;
    }

    uint8_t pkt[CTAPHID_PACKET_SIZE];

    pkt[0] = (uint8_t)(cid >> 24);
    pkt[1] = (uint8_t)(cid >> 16);
    pkt[2] = (uint8_t)(cid >> 8);
    pkt[3] = (uint8_t)(cid);
    pkt[4] = (uint8_t)(cmd | CTAPHID_TYPE_INIT);
    pkt[5] = (uint8_t)(len >> 8);
    pkt[6] = (uint8_t)(len & 0xFF);

    size_t first = (len > CTAPHID_INIT_DATA_SIZE) ? CTAPHID_INIT_DATA_SIZE : len;
    memset(pkt + 7, 0, CTAPHID_PACKET_SIZE - 7);
    if (first) {
        memcpy(pkt + 7, payload, first);
    }
    if (!s_hid_write(pkt, CTAPHID_SEND_TIMEOUT_MS)) {
        ESP_LOGW(TAG, "初始化包发送失败（cmd=0x%02X 长度=%zu）", cmd, len);
        return;
    }

    size_t  off = first;
    uint8_t seq = 0;
    while (off < len) {
        size_t n = len - off;
        if (n > CTAPHID_CONT_DATA_SIZE) {
            n = CTAPHID_CONT_DATA_SIZE;
        }
        pkt[0] = (uint8_t)(cid >> 24);
        pkt[1] = (uint8_t)(cid >> 16);
        pkt[2] = (uint8_t)(cid >> 8);
        pkt[3] = (uint8_t)(cid);
        pkt[4] = seq++;
        memset(pkt + 5, 0, CTAPHID_PACKET_SIZE - 5);
        memcpy(pkt + 5, payload + off, n);

        if (!s_hid_write(pkt, CTAPHID_SEND_TIMEOUT_MS)) {
            ESP_LOGW(TAG, "续包发送失败（seq=%u）", (unsigned)(seq - 1));
            return;
        }
        off += n;
    }
}

/**
 * @brief 发一条 CTAPHID_ERROR
 */
static void ctaphid_send_error(uint32_t cid, uint8_t err) {
    ESP_LOGW(TAG, "回复 CTAPHID_ERROR，错误码 0x%02X", err);
    ctaphid_send(cid, CTAPHID_CMD_ERROR, &err, 1);
}

/* ========================================================================= */
/*                                命令处理                                   */
/* ========================================================================= */

/**
 * @brief 分配一个新的通道号
 *
 * @details 用组件的 DRBG 而不是 esp_random，是为了让设备上所有随机来源同源，
 *          便于审计。拒绝 0 与广播值：前者不是合法通道，后者专用于 INIT。
 */
static uint32_t ctaphid_alloc_cid(void) {
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) {
        if (!ctap2_random_bytes((uint8_t *)&v, sizeof(v))) {
            break;
        }
        if (v != 0 && v != CTAPHID_BROADCAST_CID) {
            return v;
        }
    }
    /* 熵源不可用时也必须给一个通道，否则设备完全不可用；退化成基于计数与
       时间的值。这里不是安全边界——通道号只是 USB 上的多路复用标识，不参与
       任何密码学运算。 */
    static uint32_t fallback;
    ESP_LOGW(TAG, "DRBG 不可用，通道号退化为非随机值");
    do {
        fallback++;
        v = 0x43000000u ^ (fallback * 2654435761u);
    } while (v == 0 || v == CTAPHID_BROADCAST_CID);
    return v;
}

/**
 * @brief 处理 CTAPHID_INIT：分配通道
 *
 * @details
 * 传入参数：
 *   - cid: [in] 收到 INIT 的通道（通常是广播）
 *   - p / len: [in] 净荷，规范规定是 8 字节 nonce
 * 做哪些处理：在**原通道**上应答（不是新通道），内容为
 *             nonce(8) || 新 CID(4) || 协议版本(1) || 设备版本(3) || 能力位(1)。
 *             重复 INIT 会换发新通道号并作废旧通道——这是规范要求的行为，
 *             主机正是靠它从"上一次会话残留"里恢复。
 * 返回哪些值：无
 */
static void ctaphid_handle_init(uint32_t cid, const uint8_t *p, size_t len) {
    if (len != 8) {
        ctaphid_send_error(cid, CTAPHID_ERR_INVALID_LEN);
        return;
    }

    uint32_t new_cid = ctaphid_alloc_cid();
    s_cid = new_cid;

    /* 新通道建立时把重组状态清干净，避免上一次会话的半条消息串进来 */
    s_rx.active = false;
    s_cancel    = false;

    /* 换通道意味着主机开始了一次全新的会话：上一次登录留下的"待取下一条
       断言"绝不能跨会话存活，否则一个已经结束的操作还能继续产出签名。 */
    ctap2_abort_pending();

    uint8_t resp[17];
    memcpy(resp, p, 8);                         /* nonce 原样回送 */
    resp[8]  = (uint8_t)(new_cid >> 24);
    resp[9]  = (uint8_t)(new_cid >> 16);
    resp[10] = (uint8_t)(new_cid >> 8);
    resp[11] = (uint8_t)(new_cid);
    resp[12] = CTAPHID_PROTOCOL_VERSION;
    resp[13] = 1;                               /* 设备版本主 */
    resp[14] = 0;                               /* 设备版本次 */
    resp[15] = 0;                               /* 设备版本修订 */
    resp[16] = CTAPHID_CAPABILITY_CBOR;         /* 只声明 CBOR */

    ctaphid_send(cid, CTAPHID_CMD_INIT, resp, sizeof(resp));

    ESP_LOGI(TAG, "分配通道号 0x%08X", (unsigned)new_cid);
}

/**
 * @brief 处理一条已完整收到的 CTAPHID 消息
 *
 * @details
 * 传入参数：
 *   - cid: [in] 通道号
 *   - cmd: [in] 命令码（已去掉 TYPE_INIT 位）
 *   - p / len: [in] 净荷
 * 做哪些处理：按命令码分派。CBOR 命令会转交给工作线程（见 ctaphid_task 里的
 *            等待逻辑），其余命令在此就地应答。
 * 返回哪些值：无
 */
static void ctaphid_dispatch(uint32_t cid, uint8_t cmd, const uint8_t *p, size_t len) {
    /* 把每一条收到的命令都记下来。排查"主机说收到的状态码我们根本没发过"这类
       问题时，没有这份流水就只能靠猜——而主机侧只看得见它自己那一半。
       唯独取日志这条命令要降到 DEBUG：它读走的正是日志本身，若也按 INFO 记，
       每取一轮就多一条新日志，4096 字节的缓冲（约 60 行）会被自己的噪声填满，
       客户端永远取不完。 */
    if (cmd == CTAPHID_CMD_VENDOR_LOG) {
        ESP_LOGD(TAG, "收到 CTAPHID 命令 0x%02X，净荷 %zu 字节", cmd, len);
    } else {
        ESP_LOGI(TAG, "收到 CTAPHID 命令 0x%02X，净荷 %zu 字节", cmd, len);
    }

    switch (cmd) {
        case CTAPHID_CMD_INIT:
            ctaphid_handle_init(cid, p, len);
            break;

        case CTAPHID_CMD_PING:
            /* 原样回显。这是主机的链路自检，必须一字不差。 */
            ctaphid_send(cid, CTAPHID_CMD_PING, p, len);
            break;

        case CTAPHID_CMD_MSG:
            /* CTAP1/U2F。本实现没有 U2F 层，也刻意不在 GetInfo 里声明 U2F_V2，
               如实回"不支持"，而不是假装收到了一条坏消息。 */
            ctaphid_send_error(cid, CTAPHID_ERR_INVALID_CMD);
            break;

        case CTAPHID_CMD_CANCEL:
            /* 有在途请求时才会走到这里（在途时由 ctaphid_wait_result 接管），
               所以此刻没有可撤销的东西——但上一次登录的待取断言仍在，清掉。 */
            ctap2_abort_pending();
            ctaphid_send_error(cid, CTAPHID_ERR_INVALID_CMD);
            break;

        case CTAPHID_CMD_VENDOR_LOG: {
            /* 厂商自定义命令：把内存里的日志取走。
               存在的理由见 ctap2_logbuf.h——切到 USB 之后串口控制台就没了，
               没有这条命令就完全看不见设备内部发生了什么。 */
            static uint8_t logbuf[CTAPHID_LOG_CHUNK];
            size_t n = ctap2_logbuf_read(logbuf, sizeof(logbuf));
            ctaphid_send(cid, CTAPHID_CMD_VENDOR_LOG, logbuf, n);
            break;
        }

        /* CTAPHID_CMD_CBOR 不在这里处理：它需要投给工作线程并在此期间维持保活，
           由 ctaphid_task 直接负责（见那里的注释）。放在这里会多占一层 1KB 的
           栈帧，而本函数正是从栈紧张的那个任务里调用的。 */

        default:
            ctaphid_send_error(cid, CTAPHID_ERR_INVALID_CMD);
            break;
    }
}

/* ========================================================================= */
/*                              收包与重组                                   */
/* ========================================================================= */

/**
 * @brief 从队列取一包报文并推进重组状态
 *
 * @details
 * 传入参数：
 *   - r: [in] 64 字节报文
 *   - busy: [in] 当前是否有 CTAP2 请求在途
 *   - out_dispatch: [out] 若凑齐一条消息，这里给出命令码，由调用方决定怎么处理
 * 做哪些处理：
 *   - 在途时（busy）只认 CTAPHID_CANCEL，其余一律丢弃：此时主机本就不该发
 *     别的东西，而把一条完整消息塞进重组缓冲只会覆盖正在用的状态。
 *   - 非在途时做正常的初始化包/续包重组。
 * 返回哪些值：
 *   - true: 凑齐了一条消息，cmd/cid/payload 有效
 *   - false: 还没有
 */
static bool ctaphid_consume_report(const uint8_t *r, bool busy,
                                   uint32_t *out_cid, uint8_t *out_cmd,
                                   const uint8_t **out_p, size_t *out_len) {
    uint32_t cid = ((uint32_t)r[0] << 24) | ((uint32_t)r[1] << 16) |
                   ((uint32_t)r[2] << 8) | (uint32_t)r[3];

    if (busy) {
        /* 在途：只挑 CANCEL */
        if (cid == s_cid && (r[4] & CTAPHID_TYPE_INIT) &&
            (r[4] & ~CTAPHID_TYPE_INIT) == CTAPHID_CMD_CANCEL) {
            s_cancel = true;
            /* 主机放弃的不只是正在跑的这一条，也包括上一次登录留下的待取
               断言——撤销就是"我不要了"，没有选择性撤销这回事。 */
            ctap2_abort_pending();
            ESP_LOGI(TAG, "收到主机的撤销请求");
            ctaphid_send_error(cid, CTAP2_ERR_KEEPALIVE_CANCEL);
        }
        return false;
    }

    if (s_rx.active) {
        /* 期待续包 */
        if (cid != s_rx.cid) {
            return false;                       /* 别的通道的包，与本状态无关 */
        }
        if (r[4] != s_rx.next_seq) {
            ESP_LOGW(TAG, "续包序号错乱：期望 %u 收到 %u",
                     (unsigned)s_rx.next_seq, (unsigned)r[4]);
            ctaphid_send_error(cid, CTAPHID_ERR_INVALID_SEQ);
            s_rx.active = false;
            return false;
        }
        s_rx.next_seq++;

        size_t want = s_rx.bcnt - s_rx.got;
        size_t take = (want > CTAPHID_CONT_DATA_SIZE) ? CTAPHID_CONT_DATA_SIZE : want;
        memcpy(s_rx.buf + s_rx.got, r + 5, take);
        s_rx.got += take;

        if (s_rx.got >= s_rx.bcnt) {
            s_rx.active = false;
            *out_cid = s_rx.cid;
            *out_cmd = s_rx.cmd;
            *out_p   = s_rx.buf;
            *out_len = s_rx.bcnt;
            return true;
        }
        return false;
    }

    /* 期待初始化包 */
    if (cid == CTAPHID_BROADCAST_CID) {
        /* 广播只用于 INIT。其余命令走广播一律拒绝，因为主机没有办法区分
           "设备没听见"和"设备听见了但不做"，静默丢弃会让它挂到超时。 */
        uint8_t cmd = r[4] & ~CTAPHID_TYPE_INIT;
        if (cmd == CTAPHID_CMD_INIT) {
            uint16_t bcnt = ((uint16_t)r[5] << 8) | r[6];
            if (bcnt > CTAPHID_INIT_DATA_SIZE || bcnt != 8) {
                ctaphid_send_error(cid, CTAPHID_ERR_INVALID_LEN);
                return false;
            }
            ctaphid_handle_init(cid, r + 7, bcnt);
        } else {
            ctaphid_send_error(cid, CTAPHID_ERR_INVALID_CHANNEL);
        }
        return false;
    }

    if (cid == 0 || cid != s_cid) {
        /* 不是分配给本设备的通道。规范要求静默丢弃：这条消息属于上一个会话或
           另一台设备，回错误反而会打断主机正在进行的握手。 */
        return false;
    }

    uint8_t cmd = r[4] & ~CTAPHID_TYPE_INIT;
    if (!(r[4] & CTAPHID_TYPE_INIT)) {
        /* 本通道上的续包，但当前没有在途消息 —— 序号状态已丢，无法对接 */
        ctaphid_send_error(cid, CTAPHID_ERR_INVALID_SEQ);
        return false;
    }

    uint16_t bcnt = ((uint16_t)r[5] << 8) | r[6];
    if (bcnt > CTAPHID_RX_CAP) {
        ESP_LOGW(TAG, "请求过长：%u 字节，上限 %d", (unsigned)bcnt, CTAPHID_RX_CAP);
        ctaphid_send_error(cid, CTAPHID_ERR_INVALID_LEN);
        return false;
    }

    size_t take = (bcnt > CTAPHID_INIT_DATA_SIZE) ? CTAPHID_INIT_DATA_SIZE : bcnt;
    memcpy(s_rx.buf, r + 7, take);
    s_rx.cid      = cid;
    s_rx.cmd      = cmd;
    s_rx.bcnt     = bcnt;
    s_rx.got      = take;
    s_rx.next_seq = 0;

    if (s_rx.got >= s_rx.bcnt) {
        s_rx.active = false;
        *out_cid = cid;
        *out_cmd = cmd;
        *out_p   = s_rx.buf;
        *out_len = bcnt;
        return true;
    }

    s_rx.active = true;
    return false;
}

/* ========================================================================= */
/*                                  任务                                     */
/* ========================================================================= */

/**
 * @brief CTAP2 工作线程：调用 ctap2_process
 *
 * @details
 * 单独一个线程的理由：ctap2_process 会阻塞最多 30 秒等用户按按键。若在
 * CTAPHID 任务里直接调用，这 30 秒内既发不出保活、也收不到撤销，主机会先超时。
 * 拆开之后，CTAPHID 任务负责"陪主机聊天"，工作线程只管算。
 */
static void ctap_worker_task(void *arg) {
    (void)arg;
    /* 与 CTAPHID 任务同理，缓冲放静态而不是栈上：本任务还要再往下调
       ctap2_process()，而那个函数自己就要吃掉好几 KB（authData、凭据 ID、
       CBOR 编码器上下文，加上 mbedtls 的 ECP/GCM 上下文）。 */
    static ctap_req_t  req;
    static ctap_resp_t resp;

    while (1) {
        if (xQueueReceive(s_req_q, &req, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        resp.status = ctap2_process(req.data, req.len,
                                    resp.data, sizeof(resp.data), &resp.len);
        xQueueOverwrite(s_resp_q, &resp);
    }
}

/**
 * @brief 等待工作线程出结果，期间维持与主机的联络
 *
 * @details
 * 传入参数：
 *   - out: [out] CTAP2 响应
 * 做哪些处理：
 *   1. 每 CTAPHID_KEEPALIVE_MS 发一次 KEEPALIVE，状态取 UPNEEDED（正等用户
 *      碰设备）。不发保活的话，主机在浏览器里显示几秒后就会判定设备无响应。
 *   2. 轮询报文队列，把 CANCEL 挑出来置位撤销标志：用户在场回调正每 20 ms
 *      轮询 ctaphid_cancel_requested()，于是用户一点"取消"就能立刻结束等待，
 *      而不是白等到 30 秒超时。
 * 返回哪些值：无（一定等到结果）
 */
static void ctaphid_wait_result(ctap_resp_t *out) {
    TickType_t last_ka = xTaskGetTickCount();

    while (1) {
        if (xQueueReceive(s_resp_q, out, 0) == pdTRUE) {
            return;
        }

        uint8_t rep[CTAPHID_PACKET_SIZE];
        if (xQueueReceive(s_report_q, rep, pdMS_TO_TICKS(20)) == pdTRUE) {
            uint32_t cid; uint8_t cmd; const uint8_t *p; size_t len;
            (void)ctaphid_consume_report(rep, true, &cid, &cmd, &p, &len);
            continue;                           /* 不计入保活计时 */
        }

        if (xTaskGetTickCount() - last_ka >= pdMS_TO_TICKS(CTAPHID_KEEPALIVE_MS)) {
            uint8_t st = CTAPHID_STATUS_UPNEEDED;
            ctaphid_send(s_cid, CTAPHID_CMD_KEEPALIVE, &st, 1);
            last_ka = xTaskGetTickCount();
        }
    }
}

/**
 * @brief CTAPHID 主任务：从队列取包、重组、分派、应答
 */
static void ctaphid_task(void *arg) {
    (void)arg;

    ESP_LOGI(TAG, "CTAPHID 传输层就绪（等待主机 INIT）");

    while (1) {
        if (xQueueReceive(s_report_q, s_rep, portMAX_DELAY) != pdTRUE) {
            continue;
        }

        uint32_t       cid;
        uint8_t        cmd;
        const uint8_t *p;
        size_t         len;

        if (!ctaphid_consume_report(s_rep, false, &cid, &cmd, &p, &len)) {
            continue;
        }

        if (cmd != CTAPHID_CMD_CBOR) {
            ctaphid_dispatch(cid, cmd, p, len);
            continue;
        }

        if (len == 0) {
            ctaphid_send_error(cid, CTAPHID_ERR_INVALID_LEN);
            continue;
        }

        ESP_LOGI(TAG, "收到 CBOR 命令 0x%02X，净荷 %zu 字节", p[0], len);

        /* CBOR：投给工作线程，然后一边保活一边等 */
        s_pending.len = len;
        memcpy(s_pending.data, p, len);
        s_cancel = false;
        xQueueOverwrite(s_req_q, &s_pending);

        ctaphid_wait_result(&s_answ);

        /* 响应净荷 = 状态码 || CTAP2 数据 */
        s_tx[0] = s_answ.status;
        if (s_answ.len) {
            memcpy(s_tx + 1, s_answ.data, s_answ.len);
        }
        ctaphid_send(s_cid, CTAPHID_CMD_CBOR, s_tx, s_answ.len + 1);

        /* 把剩余栈量打出来。栈溢出在这次 bring-up 里真实发生过，而且从主机侧
           完全看不出来；每次请求报一次余量，等于给这条隐形的线装了个示数。 */
        if (s_answ.status == CTAP2_OK) {
            ESP_LOGI(TAG, "已应答 CTAP2 请求，净荷 %zu 字节（CTAPHID 任务剩余栈 %u 字）",
                     s_answ.len, (unsigned)uxTaskGetStackHighWaterMark(NULL));
        } else {
            ESP_LOGW(TAG, "CTAP2 请求返回状态 0x%02X（CTAPHID 任务剩余栈 %u 字）",
                     s_answ.status, (unsigned)uxTaskGetStackHighWaterMark(NULL));
        }
    }
}

/* ========================================================================= */
/*                                对外接口                                   */
/* ========================================================================= */

void ctap2_set_hid_writer(ctap2_hid_write_fn fn) {
    s_hid_write = fn;
}

bool ctaphid_start(void) {
    if (s_started) {
        return true;
    }
    if (!s_hid_write) {
        /* 没有发送出口就启动毫无意义，只会让主机连上却收不到任何应答。
           如实拒绝，让集成方在装配阶段就发现漏了接线。 */
        ESP_LOGE(TAG, "未注入 ctap2_hid_write_fn，拒绝启动 CTAPHID");
        return false;
    }

    s_report_q = xQueueCreate(CTAPHID_REPORT_QUEUE_DEPTH, CTAPHID_PACKET_SIZE);
    s_req_q    = xQueueCreate(1, sizeof(ctap_req_t));
    s_resp_q   = xQueueCreate(1, sizeof(ctap_resp_t));
    if (!s_report_q || !s_req_q || !s_resp_q) {
        ESP_LOGE(TAG, "队列创建失败");
        return false;
    }

    /* 栈大小不是随手写的：
       - 工作线程 12KB：ctap2_process 自己就要吃掉好几 KB（authData、凭据 ID、
         常驻凭据记录与载荷、CBOR 编码器上下文，加上 mbedtls 的 ECP/GCM 上下文）。
         接入常驻凭据后单帧又多了约 900 字节（记录 + 解密载荷 + 槽位扫描），
         原来的 10KB 余量收窄，故提到 12KB。改动后请继续看 high-water-mark 日志。
       - CTAPHID 任务 4KB：它的几个大缓冲已经改成静态（见文件上方 s_rep 那段的
         说明），剩下的局部变量都很小，4KB 足够。 */
    if (xTaskCreate(ctap_worker_task, "ctap_worker", 12288, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "工作线程创建失败");
        return false;
    }
    if (xTaskCreate(ctaphid_task, "ctaphid", 4096, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "CTAPHID 任务创建失败");
        return false;
    }

    s_started = true;
    return true;
}

void ctaphid_on_report(const uint8_t *report, size_t len) {
    if (!s_report_q || len != CTAPHID_PACKET_SIZE) {
        return;
    }
    /* 入队失败（队列满）只能丢弃：这里跑在 TinyUSB 的任务里，阻塞等待会
       把整个 USB 栈拖住，代价远大于丢一包。 */
    (void)xQueueSend(s_report_q, report, 0);
}

bool ctaphid_cancel_requested(void) {
    return s_cancel;
}
