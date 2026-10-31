/**
 * @file ctap2_env.h
 * @brief CTAP2 组件与外部环境的接缝（由集成方注入）
 * @details
 * CTAP2 协议要求认证器做几件它自己无从知道"怎么做"的事：
 *
 *   1. **确认用户在场**（user presence）。可以是按键、触摸屏上的确认按钮、
 *      电容触摸……组件不该知道板子上有什么。若没有这一环，任何人只要能让
 *      浏览器发出请求就能无声地签名，认证器的全部意义就没了。
 *   2. **取得设备主密钥**（MKEK）。它必须持久保存且不可被读出设备，究竟存
 *      在 NVS、eFuse HMAC 块还是安全元件，是硬件决定的。
 *   3. **保存常驻凭据**（resident / discoverable credential）。私钥必须留在
 *      设备上，否则"不输用户名直接登录"的 passkey 在原理上无法实现。
 *
 * 因此本组件把这几件事做成回调：ctap2 不认识 NVS，也不认识 GPIO，只认识
 * 这些函数指针。这样分层约束（App → Service → HAL → Driver → Board）得以
 * 保持——是 main 这个组装点去认识 hal_layer/button_hal 与 nvs_flash，
 * 而不是协议实现去认识它们。
 *
 * **未注入回调时的行为**：用户到场回调缺失时，需要到场才能完成的命令一律
 * 拒绝并返回 CTAP2_ERR_OPERATION_DENIED，绝不"默认放行"。这条是刻意的：
 * 一个忘记注入回调的构建必须是**不可用**的，而不是**无声地不安全**的。
 * 凭据存储同理：未注入时 GetInfo 如实报 rk=false，rk=true 的注册请求被拒，
 * 整个设备退回"无状态认证器"的既有行为。
 */

#ifndef CTAP2_ENV_H
#define CTAP2_ENV_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 主密钥长度（AES-256）。必须与组件内部 CTAP2_MKEK_LEN 一致，由编译期断言保证。 */
#define CTAP2_MASTER_KEY_LEN 32

/** 单次用户到场确认的等待上限（毫秒） */
#define CTAP2_UP_TIMEOUT_MS 30000

/**
 * @brief 用户到场确认的结果
 * @details 区分"拒绝"与"超时"不是为了文案好看：CTAP2 对两者规定了不同的
 *          状态码（OPERATION_DENIED 与 USER_ACTION_TIMEOUT），平台据此决定
 *          是提示用户"你拒绝了"还是"设备没反应"，合并处理会让浏览器给出
 *          错误的解释。
 */
typedef enum {
    CTAP2_UP_CONFIRMED = 0, /**< 用户已确认 */
    CTAP2_UP_DENIED,        /**< 用户明确拒绝 */
    CTAP2_UP_TIMEOUT,       /**< 等待超时，用户未作出反应 */
    CTAP2_UP_CANCELLED,     /**< 主机取消了这次操作（如浏览器里点了"取消"） */
} ctap2_up_result_t;

/**
 * @brief 用户到场请求的操作类型
 *
 * @details
 * 注册与登录对用户是不同的风险——"我要给这个站点造一把新钥匙"与
 * "我要用已有钥匙给这个站点签名"，用户该有的警惕程度不同。
 * 只显示 rpId 会把这个区别抹掉，所以必须把 op 传给集成方。
 */
typedef enum {
    CTAP2_UP_OP_MAKE_CREDENTIAL = 0,  /**< 注册新凭据 */
    CTAP2_UP_OP_GET_ASSERTION,        /**< 登录签名 */
    CTAP2_UP_OP_RESET,                /**< 清空本机常驻凭据（authenticatorReset） */
} ctap2_up_op_t;

/**
 * @brief 用户到场请求的上下文
 *
 * @details
 * 三条约束：
 *   1. 传长度，不传 C 字符串。CBOR 来的字节既不保证 NUL 结尾，也不保证是
 *      合法 UTF-8；当 C 字符串用就是越界读。
 *   2. **指针只在回调返回前有效**；集成方要保留必须自己拷贝。
 *   3. rp_id / user_name 是原始字节，显示前必须由集成方净化。
 */
typedef struct {
    ctap2_up_op_t  op;
    const uint8_t *rp_id;        /**< 不保证 NUL 结尾 */
    size_t         rp_id_len;
    const uint8_t *user_name;    /**< 可为 NULL（GetAssertion 没有用户名） */
    size_t         user_name_len;
    uint32_t       timeout_ms;
} ctap2_up_request_t;

/**
 * @brief 用户到场确认回调
 *
 * @details
 * 传入参数：
 *   - req: [in] 本次请求的上下文（见上方三条约束）
 * 做哪些处理：由集成方实现。应当阻塞直到用户确认、明确拒绝或超时。
 *            实现**不得**在用户无动作时返回"确认"。
 * 返回哪些值：
 *   - CTAP2_UP_CONFIRMED: 用户确认
 *   - CTAP2_UP_DENIED: 用户拒绝
 *   - CTAP2_UP_TIMEOUT: 超过 req->timeout_ms 仍无动作
 *   - CTAP2_UP_CANCELLED: 主机撤销了本次请求
 */
typedef ctap2_up_result_t (*ctap2_user_presence_fn)(const ctap2_up_request_t *req);

/**
 * @brief 主密钥载入回调
 *
 * @details
 * 传入参数：
 *   - out: [out] 32 字节输出缓冲
 * 做哪些处理：由集成方从自己的持久化介质中读出主密钥。
 * 返回哪些值：
 *   - true: 成功读出 32 字节
 *   - false: 主密钥不可用（设备未完成预置，或读取失败）。
 *            返回 false 时上层会以 CTAP2_ERR_PROCESSING 拒绝请求。
 */
typedef bool (*ctap2_mkek_load_fn)(uint8_t out[CTAP2_MASTER_KEY_LEN]);

/**
 * @brief 注入用户到场确认回调
 *
 * @details
 * 传入参数：
 *   - fn: [in] 回调函数；传 NULL 表示摘除
 * 做哪些处理：记录回调指针。应在处理任何 CTAP2 请求之前调用。
 */
void ctap2_set_user_presence_handler(ctap2_user_presence_fn fn);

/**
 * @brief 注入主密钥载入回调
 *
 * @details
 * 传入参数：
 *   - fn: [in] 回调函数；传 NULL 表示摘除
 * 做哪些处理：记录回调指针。应在处理任何 CTAP2 请求之前调用。
 */
void ctap2_set_master_key_loader(ctap2_mkek_load_fn fn);

/* ========================================================================= */
/*                    常驻凭据存储（可发现凭据 / passkey）                     */
/* ========================================================================= */

/**
 * @brief 常驻凭据槽位总数
 *
 * 满了即向平台返回 CTAP2_ERR_KEY_STORE_FULL，**绝不驱逐旧凭据**：静默丢掉一个
 * 别人正在用的 passkey，比让用户看到"存储已满、请先清理"要糟糕得多。
 * 同样的值在 ctap2_resident.h 里有一份，由编译期断言锁住一致。
 */
#define CTAP2_ENV_MAX_SLOTS 64u

/** 单条记录（含头部与 GCM 标签）的缓冲区上限 */
#define CTAP2_ENV_RECORD_MAX 352u

/**
 * @brief 存储后端的操作结果
 * @details 用枚举而不是 esp_err_t：ctap2 不认识 ESP-IDF。集成方在适配函数里
 *          把 esp_err_t 翻译成这里的取值，翻译表写在 main/ctap2_glue.c。
 */
typedef enum {
    CTAP2_STORE_OK = 0,        /**< 成功 */
    CTAP2_STORE_NOT_FOUND,     /**< 该槽位没有记录 */
    CTAP2_STORE_FULL,          /**< 没有空闲槽位 */
    CTAP2_STORE_IO_ERROR,      /**< 底层读写失败 */
    CTAP2_STORE_INVALID_ARG,   /**< 参数非法（槽位越界、记录过长等） */
} ctap2_store_status_t;

/**
 * @brief 一条待写入/已读出的记录
 * @details blob 是**不透明字节**：格式由 ctap2 自己定义并在本组件内加解密，
 *          存储后端既不理解也不需要校验它的内容。这样后端可以换成任意介质
 *          而不影响协议层。
 */
typedef struct {
    uint16_t slot;
    uint16_t len;
    uint8_t  blob[CTAP2_ENV_RECORD_MAX];
} ctap2_store_record_t;

/**
 * @brief 常驻凭据存储的后端接口
 *
 * @details
 * 语义约定（实现方必须遵守，否则协议层会给出错误的结论）：
 *   - `alloc_slot` 只**查询**，不预留。调用时返回当前编号最小的空闲槽位。
 *     单任务执行下"查到就用"是安全的（本组件假定同一时刻只有一个 CTAP2 请求
 *     在处理中）。
 *   - `put` 必须原子：要么整条记录可被后续 `get` 读到，要么完全看不到。
 *     掉电发生在中途时，允许"新记录不在"，**不允许**"读到半条记录"。
 *   - `put` 返回成功即代表已经落盘（含 commit），而不是写进了缓存。
 *     这一条是安全要求：MakeCredential 只有在 put 成功之后才向平台返回
 *     凭据 ID，否则平台会存下一个设备上根本不存在的凭据。
 *   - `get` 读不到时必须返回 NOT_FOUND，而不是 IO_ERROR。
 *   - `erase_all` 用于 authenticatorReset；擦除后 alloc_slot 应能重新给出 0 号槽。
 *     **必须做到全有或全无**：部分擦除后再被后续 commit 顺带落盘，会让设备与
 *     平台的视图永久不一致（设备上没有，平台仍持有句柄）。
 *   - `is_usable`（可选）在**每次用到存储时**被查询，而不是只在注入时问一次。
 *     后端挂载失败时仍然可以注入，此时它返回 false：协议层据此报 `rk:false`
 *     并拒绝常驻凭据注册，但 **authenticatorReset 依然能到达 `erase_all`**。
 *     少了这一条，降级态下 reset 会回 OK 却什么都没擦——而文档又把 reset
 *     说成唯一的恢复手段。
 */
typedef struct {
    /**
     * @brief 分配一个空闲槽位（只查询不预留）
     * 返回 CTAP2_STORE_FULL 表示存储已满。
     */
    ctap2_store_status_t (*alloc_slot)(void *ctx, uint16_t *out_slot);

    /** @brief 写入并提交一条记录 */
    ctap2_store_status_t (*put)(void *ctx, const ctap2_store_record_t *rec);

    /** @brief 读出指定槽位的记录 */
    ctap2_store_status_t (*get)(void *ctx, uint16_t slot, ctap2_store_record_t *out);

    /** @brief 删除指定槽位的记录 */
    ctap2_store_status_t (*remove)(void *ctx, uint16_t slot);

    /** @brief 清空全部记录（authenticatorReset 用） */
    ctap2_store_status_t (*erase_all)(void *ctx);

    /**
     * @brief 后端当前是否可用（可选，为 NULL 时视为始终可用）
     *
     * @details 分区挂载失败、需要重建等情况下返回 false。协议层每次要用存储
     *          都会问一次，因此后端恢复（例如 reset 重建了分区）之后无需重启
     *          即可重新可用。
     */
    bool (*is_usable)(void *ctx);

    /** @brief 实现方的私有上下文，原样回传 */
    void *ctx;
} ctap2_cred_store_t;

/**
 * @brief 注入常驻凭据存储后端
 *
 * @details
 * 传入参数：
 *   - store: [in] 后端接口；传 NULL 表示摘除
 * 做哪些处理：**整份拷贝**结构体（集成方常在函数里构造局部适配器，只存指针会
 *            立刻悬空）。缺少任何一个必选方法时按未注入处理并记录错误——
 *            一个半截的后端只会在运行期变成空指针调用。
 *
 * **不可用时的效果**（`is_usable` 返回 false，或从未注入）——这是刻意设计的
 * 降级路径，不是"功能缺失"：
 *   - GetInfo 的 options 报 `rk: false`；
 *   - `options.rk == true` 的 MakeCredential 返回 CTAP2_ERR_UNSUPPORTED_OPTION；
 *   - GetAssertion 的 allowList 为空时返回 CTAP2_ERR_NO_CREDENTIALS。
 * 也就是说设备退回"无状态认证器"，与引入常驻凭据之前的行为**逐字节一致**。
 * 但 `authenticatorReset` 仍会调用 `erase_all`：见接口说明里对 `is_usable` 的注解。
 *
 * 应在处理任何 CTAP2 请求之前调用。
 */
void ctap2_set_credential_store(const ctap2_cred_store_t *store);

/* ========================================================================= */
/*                      CTAPHID 传输帧的发送出口（可选）                      */
/* ========================================================================= */

/** CTAPHID 固定报文长度：USB HID 中断端点一包 64 字节，无处可改 */
#define CTAP2_HID_REPORT_SIZE 64

/**
 * @brief CTAPHID 报文的发送回调
 *
 * @details
 * 传入参数：
 *   - report: [in] 恰好 CTAP2_HID_REPORT_SIZE 字节的一包报文
 *   - timeout_ms: [in] 等待发送端点可用的上限
 * 做哪些处理：由集成方把这一包交给 USB HID 中断端点发出。因为端点一次只能
 *            挂一包，发送方必须**阻塞等待上一包发完**再发下一包，所以这里
 *            需要一个超时而不是"尽力而为"——不然 CTAPHID 的分包会静默丢包，
 *            表现为主机侧随机收到半条消息，极难定位。
 *            超时后返回 false，调用方会放弃本次响应（主机随后超时重试）。
 * 返回哪些值：
 *   - true: 已提交发送
 *   - false: 超时或 USB 未就绪
 */
typedef bool (*ctap2_hid_write_fn)(const uint8_t *report, uint32_t timeout_ms);

/**
 * @brief 注入 CTAPHID 报文发送回调
 *
 * @details
 * 传入参数：
 *   - fn: [in] 回调函数；传 NULL 表示摘除
 * 做哪些处理：记录回调指针。未注入时 CTAPHID 层会拒绝启动而不是空转。
 */
void ctap2_set_hid_writer(ctap2_hid_write_fn fn);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_ENV_H */
