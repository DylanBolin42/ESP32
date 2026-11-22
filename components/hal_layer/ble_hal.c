/**
 * @file ble_hal.c
 * @brief BLE 硬件抽象层实现（NimBLE central）
 *
 * @details
 * NimBLE 头文件只出现在本文件里。扫描/连接回调运行在 NimBLE 主机任务上，
 * 而 getter 由主任务调用，因此内部扫描表、连接状态与连接名全部用
 * portMUX 临界区保护：
 *   - 回调里只做"解析广播 → 更新表/标志"，不调用上层、不发事件；
 *   - Getter 在临界区里把需要的数据 memcpy 给调用方，绝不交出内部指针。
 *
 * 扫描只收录可连接广播（ADV_IND / ADV_DIRECT_IND）。扫描响应（SCAN_RSP）
 * 不可连接，但会带来设备名，因此只用来更新已存在条目的名称与 RSSI。
 */

#include "hal_layer/ble_hal.h"

#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"

#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_hs_id.h"
#include "host/ble_hs_adv.h"
#include "host/util/util.h"
#include "nimble/ble.h"
#include "nimble/hci_common.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"

static const char *TAG = "BLE_HAL";

/** 连接超时：与 Service 的 15 秒节流超时一致，两层各自兜底 */
#define BLE_HAL_CONNECT_TIMEOUT_MS 15000

/** 扫描间隔/窗口，单位 0.625 ms：10 ms 间隔、10 ms 窗口 = 持续扫描 */
#define BLE_HAL_SCAN_ITVL   16
#define BLE_HAL_SCAN_WINDOW 16

/** 扫描响应名称缓存条数。
 *
 * 主动扫描时广播包与扫描响应是两个独立事件，先后顺序不保证。小度音箱这类
 * 设备的名字只放在扫描响应里：如果响应先到、可连接广播后到，名字就会丢，
 * 列表里只剩一个 MAC。这里按地址暂存扫描响应里的名字，等对应的可连接广播
 * 出现（或表满换出条目后）再补上。 */
#define BLE_HAL_PENDING_NAMES 8

/** 内部扫描结果表 */
static ble_hal_device_t s_results[BLE_HAL_MAX_RESULTS];
static size_t           s_result_count;

/** 扫描响应名称缓存（见 BLE_HAL_PENDING_NAMES） */
typedef struct {
    bool    used;
    uint8_t addr[6];
    uint8_t addr_type;
    char    name[BLE_HAL_NAME_MAX];
} ble_hal_pending_name_t;

static ble_hal_pending_name_t s_pending_names[BLE_HAL_PENDING_NAMES];
static uint32_t               s_pending_next;

/** 诊断日志：记录本轮扫描已经打印过摘要的地址，避免每 10 ms 刷一行。 */
#define BLE_HAL_SEEN_LOG 64
typedef struct {
    uint8_t addr[6];
    uint8_t addr_type;
} ble_hal_seen_t;

static ble_hal_seen_t s_seen[BLE_HAL_SEEN_LOG];
static size_t         s_seen_count;

/** 连接状态 */
static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static bool     s_connected;
static bool     s_connecting;
static bool     s_scanning;

/**
 * 扫描代次：每次 start/stop 都自增。
 *
 * @details
 * ble_gap_disc_cancel() 是异步的，上一轮扫描的 DISC_COMPLETE 可能在新的
 * 扫描已经启动之后才到达。把启动时的代次作为回调参数带回来，只有代次
 * 仍然匹配时才允许回调清 s_scanning，避免"刚开扫就被旧回调关掉"。
 */
static uint32_t s_scan_gen;

/** 本机地址类型（同步后由 ble_hs_id_infer_auto 推断） */
static uint8_t s_own_addr_type = BLE_OWN_ADDR_PUBLIC;

/** 发起连接时保存的目标名称，用于连接成功后回填连接名 */
static char s_pending_name[BLE_HAL_NAME_MAX];

/** 当前连接设备的名称 */
static char s_connected_name[BLE_HAL_NAME_MAX];

/** 主机是否已与控制器同步；同步之前不能发起扫描/连接 */
static bool s_synced;

/** 初始化只尝试一次，失败结果保留，避免反复初始化控制器 */
static bool     s_init_attempted;
static esp_err_t s_init_result = ESP_FAIL;

/** 保护上面所有可变状态（回调在 NimBLE 任务，getter 在主任务） */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

/**
 * @brief 把 NimBLE 返回码映射成 esp_err_t
 *
 * @details
 * 传入参数：
 *   - rc: [in] NimBLE 返回码（0 表示成功）
 * 做哪些处理：把"已经在扫描/已被占用"这类可重试状态映射为
 *             ESP_ERR_INVALID_STATE，其余失败统一为 ESP_FAIL。
 * 返回哪些值：映射后的 esp_err_t
 */
static esp_err_t map_hs_error(int rc) {
    if (rc == 0) {
        return ESP_OK;
    }
    if (rc == BLE_HS_EALREADY || rc == BLE_HS_EBUSY || rc == BLE_HS_EDISABLED) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_FAIL;
}

/**
 * @brief 从广播数据里解析设备名
 *
 * @details
 * 传入参数：
 *   - data / len: [in] 广播数据
 *   - out / cap: [out] 名称缓冲
 * 做哪些处理：遍历 AD 结构，优先采用 Complete Local Name（0x09），
 *             没有时退回 Shortened Local Name（0x08）。两种都没有时输出空串。
 * 返回哪些值：无
 */
static void parse_adv_name(const uint8_t *data, uint8_t len, char *out, size_t cap) {
    if (out == NULL || cap == 0) {
        return;
    }
    out[0] = '\0';
    if (data == NULL) {
        return;
    }

    const char *short_name = NULL;
    uint8_t short_len = 0;

    uint8_t pos = 0;
    while (pos + 1 < len) {
        const uint8_t field_len = data[pos];
        if (field_len == 0) {
            break;
        }
        /* field_len 包含类型字节本身；越界说明数据损坏，直接放弃。 */
        if ((uint32_t)pos + 1u + field_len > len) {
            break;
        }
        const uint8_t type = data[pos + 1];
        const uint8_t name_len = (uint8_t)(field_len - 1);
        const char *name = (const char *)&data[pos + 2];

        if (type == BLE_HS_ADV_TYPE_COMP_NAME) {
            /* 完整名称优先级最高，拿到就可以结束。 */
            size_t n = name_len;
            if (n >= cap) {
                n = cap - 1;
            }
            memcpy(out, name, n);
            out[n] = '\0';
            return;
        }
        if (type == BLE_HS_ADV_TYPE_INCOMP_NAME && short_name == NULL) {
            short_name = name;
            short_len = name_len;
        }
        pos = (uint8_t)(pos + field_len + 1);
    }

    if (short_name != NULL) {
        size_t n = short_len;
        if (n >= cap) {
            n = cap - 1;
        }
        memcpy(out, short_name, n);
        out[n] = '\0';
    }
}

/**
 * @brief 按地址在扫描响应名称缓存里查找
 *
 * @details 传入参数：
 *   - addr / addr_type: [in] 目标地址
 * 做哪些处理：线性查找。调用方必须已持有 s_lock。
 * 返回哪些值：名称指针（缓存内部，调用方拷走），未命中返回 NULL
 */
static const char *pending_name_locked(const uint8_t addr[6], uint8_t addr_type) {
    for (size_t i = 0; i < BLE_HAL_PENDING_NAMES; i++) {
        if (s_pending_names[i].used &&
            s_pending_names[i].addr_type == addr_type &&
            memcmp(s_pending_names[i].addr, addr, 6) == 0) {
            return s_pending_names[i].name;
        }
    }
    return NULL;
}

/**
 * @brief 记录一条扫描响应里的名称
 *
 * @details 传入参数：
 *   - addr / addr_type: [in] 来源地址
 *   - name: [in] 非空名称
 * 做哪些处理：同地址已缓存则原位更新，否则按环形顺序占用一个槽位。
 *            调用方必须已持有 s_lock。
 * 返回哪些值：无
 */
static void pending_name_put_locked(const uint8_t addr[6], uint8_t addr_type,
                                    const char *name) {
    ble_hal_pending_name_t *slot = NULL;
    for (size_t i = 0; i < BLE_HAL_PENDING_NAMES; i++) {
        if (s_pending_names[i].used &&
            s_pending_names[i].addr_type == addr_type &&
            memcmp(s_pending_names[i].addr, addr, 6) == 0) {
            slot = &s_pending_names[i];
            break;
        }
    }
    if (slot == NULL) {
        slot = &s_pending_names[s_pending_next % BLE_HAL_PENDING_NAMES];
        s_pending_next++;
        memset(slot, 0, sizeof(*slot));
        slot->used = true;
        memcpy(slot->addr, addr, sizeof(slot->addr));
        slot->addr_type = addr_type;
    }
    strncpy(slot->name, name, sizeof(slot->name) - 1);
    slot->name[sizeof(slot->name) - 1] = '\0';
}

/**
 * @brief 从扫描表里挑一个可以被新设备替换的条目
 *
 * @details 传入参数：无
 * 做哪些处理：优先换出**没有名称**的条目（列表里显示 Unknown 的那些），
 *            同类里挑 RSSI 最弱的；全都有名字时换出 RSSI 最弱的。
 *            扫描表只有固定槽位，先到先得会让密集环境里的具名设备永远进不来
 *            ——小度音箱就是被一堆无名的手机/耳机广播挤出列表的。
 *            调用方必须已持有 s_lock。
 * 返回哪些值：条目的下标；表为空时返回 -1
 */
static int pick_victim_locked(void) {
    int unnamed = -1;
    int weakest = -1;
    for (size_t i = 0; i < s_result_count; i++) {
        const ble_hal_device_t *slot = &s_results[i];
        if (weakest < 0 || slot->rssi < s_results[weakest].rssi) {
            weakest = (int)i;
        }
        if (slot->name[0] == '\0' &&
            (unnamed < 0 || slot->rssi < s_results[unnamed].rssi)) {
            unnamed = (int)i;
        }
    }
    return (unnamed >= 0) ? unnamed : weakest;
}

/**
 * @brief 广播结果排序：有名字的在前，其次可连接的，再按 RSSI 从强到弱
 *
 * @details 传入参数：
 *   - pa / pb: [in] ble_hal_device_t 指针（qsort 比较器）
 * 做哪些处理：只读比较，不修改数据。
 * 返回哪些值：负/零/正，含义同 qsort
 */
static int device_cmp(const void *pa, const void *pb) {
    const ble_hal_device_t *a = (const ble_hal_device_t *)pa;
    const ble_hal_device_t *b = (const ble_hal_device_t *)pb;
    const bool a_named = (a->name[0] != '\0');
    const bool b_named = (b->name[0] != '\0');
    if (a_named != b_named) {
        return a_named ? -1 : 1;
    }
    if (a->connectable != b->connectable) {
        return a->connectable ? -1 : 1;
    }
    if (a->rssi != b->rssi) {
        return (a->rssi > b->rssi) ? -1 : 1;
    }
    return 0;
}

/**
 * @brief 在扫描表里按地址查找条目
 *
 * @details
 * 传入参数：
 *   - addr: [in] 6 字节地址
 *   - addr_type: [in] 地址类型
 * 做哪些处理：线性查找（最多 BLE_HAL_MAX_RESULTS 条）。调用方必须已持有 s_lock。
 * 返回哪些值：条目下标，或 -1（未找到）
 */
static int find_result_locked(const uint8_t addr[6], uint8_t addr_type) {
    for (size_t i = 0; i < s_result_count; i++) {
        if (s_results[i].addr_type == addr_type &&
            memcmp(s_results[i].addr, addr, 6) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/**
 * @brief 处理一条广播/扫描响应（地址与类型已归一化）
 *
 * @details
 * 传入参数：
 *   - addr / addr_type: [in] 广播源地址
 *   - rssi: [in] 信号强度
 *   - connectable: [in] 是否可连接广播
 *   - is_scan_rsp: [in] 是否扫描响应
 *   - data / len: [in] 广播数据
 * 做哪些处理：
 *     - 可连接广播：已有地址则更新 RSSI/名称，否则追加；表满时换出
 *       无名条目（见 pick_victim_locked），保证具名设备能进列表；
 *     - 扫描响应：已有条目则更新名称与 RSSI；没有条目就把名称存入
 *       扫描响应名称缓存，等广播出现时补名；
 *     - 每个地址每轮扫描只打印一次广播摘要（长度、是否可连接、解析出的
 *       名称），用于实机对照"设备到底发的是什么包"。
 * 返回哪些值：无
 */
static void handle_adv(const uint8_t addr[6], uint8_t addr_type, int8_t rssi,
                       bool connectable, bool is_scan_rsp,
                       const uint8_t *data, uint8_t len) {
    char name[BLE_HAL_NAME_MAX];
    parse_adv_name(data, len, name, sizeof(name));

    bool log_first_sight = false;
    bool log_name_resolved = false;

    portENTER_CRITICAL(&s_lock);

    /* 诊断日志：本轮扫描里第一次见到这个地址时打印一次。 */
    bool seen = false;
    for (size_t i = 0; i < s_seen_count && i < BLE_HAL_SEEN_LOG; i++) {
        if (s_seen[i].addr_type == addr_type &&
            memcmp(s_seen[i].addr, addr, 6) == 0) {
            seen = true;
            break;
        }
    }
    if (!seen) {
        if (s_seen_count < BLE_HAL_SEEN_LOG) {
            s_seen_count++;
        }
        const size_t slot = (s_seen_count - 1) % BLE_HAL_SEEN_LOG;
        s_seen[slot].addr_type = addr_type;
        memcpy(s_seen[slot].addr, addr, 6);
        log_first_sight = true;
    }

    int index = find_result_locked(addr, addr_type);
    if (index >= 0) {
        ble_hal_device_t *slot = &s_results[index];
        slot->rssi = rssi;
        if (connectable) {
            slot->connectable = true;
        }
        if (name[0] != '\0' && strcmp(slot->name, name) != 0) {
            if (slot->name[0] == '\0') {
                log_name_resolved = true;   /* 从空到有：值得打一行 */
            }
            memcpy(slot->name, name, sizeof(slot->name));
            slot->name[sizeof(slot->name) - 1] = '\0';
        } else if (slot->name[0] == '\0') {
            /* 名字可能早就随扫描响应缓存下来了。 */
            const char *cached = pending_name_locked(addr, addr_type);
            if (cached != NULL) {
                strncpy(slot->name, cached, sizeof(slot->name) - 1);
                slot->name[sizeof(slot->name) - 1] = '\0';
                strncpy(name, cached, sizeof(name) - 1);
                name[sizeof(name) - 1] = '\0';
                log_name_resolved = true;
            }
        }
    } else if (is_scan_rsp) {
        if (name[0] != '\0') {
            pending_name_put_locked(addr, addr_type, name);
        }
    } else {
        int slot_index;
        if (s_result_count < BLE_HAL_MAX_RESULTS) {
            slot_index = (int)s_result_count;
            s_result_count++;
        } else {
            slot_index = pick_victim_locked();
        }
        if (slot_index >= 0) {
            ble_hal_device_t *slot = &s_results[slot_index];
            memset(slot, 0, sizeof(*slot));
            memcpy(slot->addr, addr, sizeof(slot->addr));
            slot->addr_type = addr_type;
            slot->connectable = true;
            slot->rssi = rssi;
            if (name[0] != '\0') {
                memcpy(slot->name, name, sizeof(slot->name));
                slot->name[sizeof(slot->name) - 1] = '\0';
            } else {
                const char *cached = pending_name_locked(addr, addr_type);
                if (cached != NULL) {
                    strncpy(slot->name, cached, sizeof(slot->name) - 1);
                    slot->name[sizeof(slot->name) - 1] = '\0';
                }
            }
        }
    }

    portEXIT_CRITICAL(&s_lock);

    if (log_first_sight) {
        /* 日志放在临界区外：串口输出很慢，不能占着锁。地址按显示顺序打印。 */
        ESP_LOGI(TAG, "广播 %02X:%02X:%02X:%02X:%02X:%02X type=%u rssi=%d conn=%d rsp=%d len=%u name=\"%s\"",
                 (unsigned)addr[5], (unsigned)addr[4], (unsigned)addr[3],
                 (unsigned)addr[2], (unsigned)addr[1], (unsigned)addr[0],
                 (unsigned)addr_type, (int)rssi,
                 (int)(connectable ? 1 : 0), (int)(is_scan_rsp ? 1 : 0),
                 (unsigned)len, name);
    } else if (log_name_resolved) {
        ESP_LOGI(TAG, "名称解析 %02X:%02X:%02X:%02X:%02X:%02X name=\"%s\"",
                 (unsigned)addr[5], (unsigned)addr[4], (unsigned)addr[3],
                 (unsigned)addr[2], (unsigned)addr[1], (unsigned)addr[0], name);
    }
}

/**
 * @brief 处理一条传统（legacy）广播/扫描响应
 *
 * @details 传入参数：
 *   - disc: [in] NimBLE 发现的广播描述
 * 做哪些处理：把 legacy 事件类型翻译成"可连接 / 扫描响应"两个布尔量，
 *            再交给 handle_adv() 统一处理。
 * 返回哪些值：无
 */
static void handle_disc(const struct ble_gap_disc_desc *disc) {
    if (disc == NULL) {
        return;
    }

    const uint8_t type = disc->event_type;
    const bool is_scan_rsp = (type == BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP);
    const bool connectable =
        (type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND || type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND);

    /* 不可连接、也不是扫描响应的广播没有任何用处（只用于日志对照）。 */
    if (!connectable && !is_scan_rsp) {
        handle_adv(disc->addr.val, disc->addr.type, disc->rssi,
                   false, false, disc->data, disc->length_data);
        return;
    }

    handle_adv(disc->addr.val, disc->addr.type, disc->rssi,
               connectable, is_scan_rsp, disc->data, disc->length_data);
}

/**
 * @brief 处理一条扩展（extended）广播/扫描响应
 *
 * @details
 * 传入参数：
 *   - disc: [in] NimBLE 扩展广播描述
 * 做哪些处理：扩展广播把"是否可连接/是否扫描响应"放在 props 位掩码里；
 *            由传统 PDU 包装的扩展报告还会带 legacy_event_type，优先用
 *            它判定。BLE 5 音箱（小度这类）常走这条路径，之前回调完全
 *            忽略 EXT_DISC，所以这类设备永远不出现在列表里。
 * 返回哪些值：无
 * @note 只有打开 CONFIG_BT_NIMBLE_EXT_ADV 时 NimBLE 才会投递 EXT_DISC，
 *       描述结构也只在该配置下定义。
 */
#if MYNEWT_VAL(BLE_EXT_ADV)
static void handle_ext_disc(const struct ble_gap_ext_disc_desc *disc) {
    if (disc == NULL) {
        return;
    }

    bool connectable = (disc->props & BLE_HCI_ADV_CONN_MASK) != 0;
    bool is_scan_rsp = (disc->props & BLE_HCI_ADV_SCAN_RSP_MASK) != 0;

    if (disc->props & BLE_HCI_ADV_LEGACY_MASK) {
        switch (disc->legacy_event_type) {
            case BLE_HCI_ADV_RPT_EVTYPE_ADV_IND:
            case BLE_HCI_ADV_RPT_EVTYPE_DIR_IND:
                connectable = true;
                is_scan_rsp = false;
                break;
            case BLE_HCI_ADV_RPT_EVTYPE_SCAN_RSP:
                connectable = false;
                is_scan_rsp = true;
                break;
            default:
                connectable = false;
                break;
        }
    }

    handle_adv(disc->addr.val, disc->addr.type, disc->rssi,
               connectable, is_scan_rsp, disc->data, disc->length_data);
}
#endif /* MYNEWT_VAL(BLE_EXT_ADV) */

/**
 * @brief NimBLE GAP 事件回调（运行在主机任务）
 *
 * @details
 * 传入参数：
 *   - event: [in] GAP 事件
 *   - arg: [in] 未使用
 * 做哪些处理：分发广播、连接、断开事件；只更新内部状态，不调用上层。
 * 返回哪些值：恒为 0
 */
static int ble_gap_event_cb(struct ble_gap_event *event, void *arg) {
    (void)arg;

    switch (event->type) {
        case BLE_GAP_EVENT_DISC:
            handle_disc(&event->disc);
            break;

        case BLE_GAP_EVENT_EXT_DISC:
#if MYNEWT_VAL(BLE_EXT_ADV)
            handle_ext_disc(&event->ext_disc);
#endif
            break;

        case BLE_GAP_EVENT_DISC_COMPLETE: {
            const uint32_t gen = (uint32_t)(uintptr_t)arg;
            portENTER_CRITICAL(&s_lock);
            if (gen == s_scan_gen) {
                s_scanning = false;
            }
            portEXIT_CRITICAL(&s_lock);
            break;
        }

        case BLE_GAP_EVENT_CONNECT:
            portENTER_CRITICAL(&s_lock);
            s_connecting = false;
            if (event->connect.status == 0) {
                s_connected = true;
                s_conn_handle = event->connect.conn_handle;
                memcpy(s_connected_name, s_pending_name, sizeof(s_connected_name));
            } else {
                s_connected = false;
                s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
                s_connected_name[0] = '\0';
            }
            portEXIT_CRITICAL(&s_lock);
            if (event->connect.status == 0) {
                ESP_LOGI(TAG, "BLE 已连接（句柄 %u）", (unsigned)event->connect.conn_handle);
            } else {
                ESP_LOGW(TAG, "BLE 连接失败，状态码 %d", event->connect.status);
            }
            break;

        case BLE_GAP_EVENT_DISCONNECT:
            portENTER_CRITICAL(&s_lock);
            s_connected = false;
            s_connecting = false;
            s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
            s_connected_name[0] = '\0';
            portEXIT_CRITICAL(&s_lock);
            ESP_LOGI(TAG, "BLE 连接已断开，原因 0x%02X", event->disconnect.reason);
            break;

        default:
            break;
    }

    return 0;
}

/**
 * @brief 主机与控制器同步完成回调
 *
 * @details
 * 传入参数：无
 * 做哪些处理：确保本机有可用地址，推断 own_addr_type，置同步标志。
 * 返回哪些值：无
 */
static void ble_on_sync(void) {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "确保本机 BLE 地址失败: %d", rc);
        return;
    }

    uint8_t addr_type = BLE_OWN_ADDR_PUBLIC;
    rc = ble_hs_id_infer_auto(0, &addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "推断本机 BLE 地址类型失败: %d", rc);
        return;
    }

    portENTER_CRITICAL(&s_lock);
    s_own_addr_type = addr_type;
    s_synced = true;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "NimBLE 主机已同步（own_addr_type=%u）", (unsigned)addr_type);
}

/**
 * @brief 主机复位回调（致命错误后由 NimBLE 调用）
 *
 * @details
 * 传入参数：
 *   - reason: [in] 复位原因
 * 做哪些处理：放弃同步/连接/扫描状态，避免上层看到"假连接"。
 * 返回哪些值：无
 */
static void ble_on_reset(int reason) {
    portENTER_CRITICAL(&s_lock);
    s_synced = false;
    s_connected = false;
    s_connecting = false;
    s_scanning = false;
    s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
    s_connected_name[0] = '\0';
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGW(TAG, "NimBLE 主机复位，原因 %d", reason);
}

/**
 * @brief NimBLE 主机任务入口
 *
 * @details
 * 传入参数：
 *   - param: [in] 未使用
 * 做哪些处理：运行 NimBLE 事件循环，退出时释放任务资源。
 * 返回哪些值：无
 */
static void ble_host_task(void *param) {
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t ble_hal_init(void) {
    if (s_init_attempted) {
        return s_init_result;
    }
    s_init_attempted = true;

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init 失败: %s", esp_err_to_name(err));
        s_init_result = ESP_FAIL;
        return s_init_result;
    }

    ble_hs_cfg.sync_cb = ble_on_sync;
    ble_hs_cfg.reset_cb = ble_on_reset;

    nimble_port_freertos_init(ble_host_task);

    s_init_result = ESP_OK;
    ESP_LOGI(TAG, "BLE HAL 已初始化（NimBLE central，最多 %d 条扫描结果）",
             BLE_HAL_MAX_RESULTS);
    return s_init_result;
}

esp_err_t ble_hal_start_scan(void) {
    if (!s_init_attempted || s_init_result != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_lock);
    if (!s_synced) {
        portEXIT_CRITICAL(&s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_scanning) {
        portEXIT_CRITICAL(&s_lock);
        return ESP_OK;
    }
    /* 新一次扫描从空表开始；上一次的结果不再代表当前环境。 */
    s_result_count = 0;
    memset(s_pending_names, 0, sizeof(s_pending_names));
    s_pending_next = 0;
    s_seen_count = 0;
    s_scanning = true;
    const uint32_t scan_gen = ++s_scan_gen;
    const uint8_t own_addr_type = s_own_addr_type;
    portEXIT_CRITICAL(&s_lock);

    struct ble_gap_disc_params params;
    memset(&params, 0, sizeof(params));
    params.itvl = BLE_HAL_SCAN_ITVL;
    params.window = BLE_HAL_SCAN_WINDOW;
    params.filter_policy = 0;
    params.limited = 0;
    params.passive = 0;            /* 主动扫描：需要扫描响应里的设备名 */
    params.filter_duplicates = 0;  /* 去重由本文件完成，控制器过滤会挡掉扫描响应 */
    params.disable_observer_mode = 0;

    int rc = ble_gap_disc(own_addr_type, 0, &params, ble_gap_event_cb,
                          (void *)(uintptr_t)scan_gen);
    if (rc != 0) {
        portENTER_CRITICAL(&s_lock);
        s_scanning = false;
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGW(TAG, "启动 BLE 扫描失败: %d", rc);
        return map_hs_error(rc);
    }

    ESP_LOGI(TAG, "BLE 扫描已启动");
    return ESP_OK;
}

esp_err_t ble_hal_stop_scan(void) {
    if (!s_init_attempted || s_init_result != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_lock);
    const bool was_scanning = s_scanning;
    portEXIT_CRITICAL(&s_lock);
    if (!was_scanning) {
        return ESP_OK;
    }

    int rc = ble_gap_disc_cancel();
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "停止 BLE 扫描失败: %d", rc);
        return map_hs_error(rc);
    }

    /* 让上一轮尚未到达的 DISC_COMPLETE 失效，再清状态。 */
    portENTER_CRITICAL(&s_lock);
    s_scan_gen++;
    s_scanning = false;
    const size_t result_count = s_result_count;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "BLE 扫描已停止，共 %u 条结果", (unsigned)result_count);
    return ESP_OK;
}

esp_err_t ble_hal_connect(const uint8_t addr[6], uint8_t addr_type) {
    if (addr == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_init_attempted || s_init_result != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_lock);
    if (!s_synced) {
        portEXIT_CRITICAL(&s_lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_connected || s_connecting) {
        portEXIT_CRITICAL(&s_lock);
        return ESP_ERR_INVALID_STATE;
    }

    s_pending_name[0] = '\0';
    const int index = find_result_locked(addr, addr_type);
    if (index >= 0) {
        memcpy(s_pending_name, s_results[index].name, sizeof(s_pending_name));
    }
    s_connecting = true;
    const uint8_t own_addr_type = s_own_addr_type;
    portEXIT_CRITICAL(&s_lock);

    ble_addr_t peer;
    memset(&peer, 0, sizeof(peer));
    peer.type = addr_type;
    memcpy(peer.val, addr, sizeof(peer.val));

    struct ble_gap_conn_params params;
    memset(&params, 0, sizeof(params));
    params.scan_itvl = 0x0010;           /* 10 ms */
    params.scan_window = 0x0010;         /* 10 ms */
    params.itvl_min = 0x0018;            /* 30 ms */
    params.itvl_max = 0x0028;            /* 50 ms */
    params.latency = 0;
    params.supervision_timeout = 0x01F4; /* 500 × 10 ms = 5 s */
    params.min_ce_len = 0;
    params.max_ce_len = 0;

    int rc = ble_gap_connect(own_addr_type, &peer, BLE_HAL_CONNECT_TIMEOUT_MS,
                             &params, ble_gap_event_cb, NULL);
    if (rc != 0) {
        portENTER_CRITICAL(&s_lock);
        s_connecting = false;
        portEXIT_CRITICAL(&s_lock);
        ESP_LOGW(TAG, "发起 BLE 连接失败: %d", rc);
        return map_hs_error(rc);
    }

    ESP_LOGI(TAG, "正在连接 BLE 设备（地址类型 %u）", (unsigned)addr_type);
    return ESP_OK;
}

esp_err_t ble_hal_disconnect(void) {
    if (!s_init_attempted || s_init_result != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_lock);
    const bool connected = s_connected;
    const bool connecting = s_connecting;
    const uint16_t handle = s_conn_handle;
    s_connected = false;
    s_connecting = false;
    s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
    s_connected_name[0] = '\0';
    portEXIT_CRITICAL(&s_lock);

    int rc = 0;
    if (connected) {
        rc = ble_gap_terminate(handle, BLE_ERR_REM_USER_CONN_TERM);
    } else if (connecting) {
        rc = ble_gap_conn_cancel();
    } else {
        return ESP_OK;
    }

    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "断开 BLE 连接失败: %d", rc);
        return map_hs_error(rc);
    }

    ESP_LOGI(TAG, "已请求断开 BLE 连接");
    return ESP_OK;
}

bool ble_hal_is_connected(void) {
    portENTER_CRITICAL(&s_lock);
    const bool connected = s_connected;
    portEXIT_CRITICAL(&s_lock);
    return connected;
}

bool ble_hal_is_connecting(void) {
    portENTER_CRITICAL(&s_lock);
    const bool connecting = s_connecting;
    portEXIT_CRITICAL(&s_lock);
    return connecting;
}

esp_err_t ble_hal_get_connected_name(char *buf, size_t capacity) {
    if (buf == NULL || capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&s_lock);
    const bool connected = s_connected;
    if (connected) {
        size_t n = strnlen(s_connected_name, sizeof(s_connected_name) - 1);
        if (n >= capacity) {
            n = capacity - 1;
        }
        memcpy(buf, s_connected_name, n);
        buf[n] = '\0';
    }
    portEXIT_CRITICAL(&s_lock);

    return connected ? ESP_OK : ESP_ERR_INVALID_STATE;
}

esp_err_t ble_hal_get_scan_results(ble_hal_device_t *out, size_t capacity,
                                   size_t *out_count) {
    if (out == NULL || out_count == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_init_attempted || s_init_result != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }

    portENTER_CRITICAL(&s_lock);
    size_t n = s_result_count;
    if (n > capacity) {
        n = capacity;
    }
    memcpy(out, s_results, n * sizeof(s_results[0]));
    portEXIT_CRITICAL(&s_lock);

    /* 复制出来之后再排序：qsort 不能放在临界区里做。具名设备排前面，
       否则固定槽位里的无名广播会把有用的条目挤出可见的 5 行。 */
    qsort(out, n, sizeof(out[0]), device_cmp);

    *out_count = n;
    return ESP_OK;
}
