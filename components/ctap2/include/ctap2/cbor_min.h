/**
 * @file cbor_min.h
 * @brief CTAP2 所需的最小化 CBOR 编解码器
 * @details
 * 只实现 CTAP2 规范实际用到的 CBOR 子集：无符号整数、负整数、字节串、文本串、
 * 数组、映射、布尔与 null。
 *
 * 为什么自实现而不引第三方库（ESP-IDF v5.5 本身不附带任何 CBOR 实现）：
 *   - CTAP2 要求使用规范序（canonical）编码，即所有映射键必须按字节序递增
 *     排列、且必须使用定长（definite length）编码。常见的通用 CBOR 库按调用
 *     顺序输出映射键，用它们仍然必须外挂一层排序与校验逻辑。
 *   - 本实现把"键必须递增"做成编码器的硬约束：cbor_enc_map_end 会校验已在
 *     本层写入的键是否严格递增，违反即置错误位。这样规范要求由类型系统级的
 *     不变量保证，而不是靠调用方自觉。
 *   - 无外部依赖意味着这条最底层的链路可以在宿主机上用 Python 的 cbor2
 *     （或 python-fido2 自带的编解码）直接交叉验证，不需要联网拉组件。
 *
 * 解码侧的策略是"宽进严出"：接受任意键序（Chrome 等客户端按规范发送递增键序，
 * 但不强制校验，以提高互通性），但严格拒绝不定长编码、保留的附加信息取值、
 * 越界的长度声明以及尾随的垃圾数据。
 */

#ifndef CTAP2_CBOR_MIN_H
#define CTAP2_CBOR_MIN_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 编解码器支持的最大嵌套深度 */
#define CBOR_MAX_DEPTH 8

/** 编码器可一次性附着的最大缓冲区（供内部栈使用，非缓冲区大小限制） */
#define CBOR_MAX_ITEMS 64

/* ========================================================================= */
/*                                 编码器                                    */
/* ========================================================================= */

/**
 * @brief CBOR 编码器上下文
 * @details 调用方持有实际缓冲区，编码器只记录写入位置与容器栈。
 *          任一操作失败后 err 置位，后续操作全部变为空操作，因此调用方
 *          只需在最后检查一次 cbor_enc_ok()。
 */
typedef struct {
    uint8_t *buf;                       /**< 调用方提供的输出缓冲区 */
    size_t   cap;                       /**< 输出缓冲区容量（字节） */
    size_t   len;                       /**< 已写入字节数 */
    bool     err;                       /**< 出错标志，置位后所有写入变为空操作 */

    /* 容器栈：用于在定长容器结束时回填长度头 */
    struct {
        size_t  hdr_off;                /**< 长度头在缓冲区中的起始偏移 */
        size_t  count;                  /**< 本层已写入的数据项数量（映射层为键+值） */
        bool    is_map;                 /**< true=映射，false=数组 */
        bool    expect_key;             /**< 映射层：下一个写入项应当是一个键 */
        uint8_t last_key[9];            /**< 本层上一个键的规范编码，用于校验递增 */
        size_t  last_key_len;           /**< 上一个键的编码长度，0 表示尚无键 */
    } stack[CBOR_MAX_DEPTH];
    int      depth;                     /**< 当前嵌套深度 */
} cbor_enc_t;

/**
 * @brief 初始化编码器
 *
 * @details
 * 传入参数：
 *   - e: [out] 编码器上下文
 *   - buf: [in] 调用方提供的输出缓冲区
 *   - cap: [in] 缓冲区容量（字节）
 * 做哪些处理：清零上下文并将输出指针绑定到 buf。
 */
void cbor_enc_init(cbor_enc_t *e, uint8_t *buf, size_t cap);

/**
 * @brief 写入一个无符号整数
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 *   - v: [in] 待写入的值
 * 做哪些处理：按规范的最小宽度选择附加信息编码写入。
 */
void cbor_enc_uint(cbor_enc_t *e, uint64_t v);

/**
 * @brief 写入一个整数（自动选择正/负编码）
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 *   - v: [in] 待写入的有符号值
 * 做哪些处理：v >= 0 走主类型 0，v < 0 走主类型 1（编码 -1-v）。
 */
void cbor_enc_int(cbor_enc_t *e, int64_t v);

/**
 * @brief 写入一个字节串
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 *   - p: [in] 数据指针（n 为 0 时可为 NULL）
 *   - n: [in] 数据长度
 * 做哪些处理：写入主类型 2 的长度头后追加数据。
 */
void cbor_enc_bstr(cbor_enc_t *e, const uint8_t *p, size_t n);

/**
 * @brief 写入一个文本串
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 *   - s: [in] 以 NUL 结尾的 ASCII/UTF-8 字符串（不可为 NULL）
 * 做哪些处理：写入主类型 3 的长度头后追加字符串内容（不含结尾 NUL）。
 */
void cbor_enc_tstr(cbor_enc_t *e, const char *s);

/**
 * @brief 写入一个文本串（按长度，不要求 NUL 结尾）
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 *   - p: [in] 文本字节（n 为 0 时可为 NULL）
 *   - n: [in] 字节数
 * 做哪些处理：与 cbor_enc_tstr 相同，但不扫描 NUL 结尾。
 *
 * 需要它的地方是"原样回给平台"的数据：user.name / user.displayName 是平台
 * 注册时送来的字节，可能含内嵌 NUL，也不保证在我们这边有结尾符。用 strlen
 * 会把它们截短，用本函数才能一字不差地写回去。
 */
void cbor_enc_tstr_n(cbor_enc_t *e, const uint8_t *p, size_t n);

/**
 * @brief 写入一个布尔值
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 *   - b: [in] 布尔值
 * 做哪些处理：写入主类型 7 的 0xF4 / 0xF5。
 */
void cbor_enc_bool(cbor_enc_t *e, bool b);

/**
 * @brief 写入 null
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 * 做哪些处理：写入主类型 7 的 0xF6。
 */
void cbor_enc_null(cbor_enc_t *e);

/**
 * @brief 开启一个映射容器
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 * 做哪些处理：压入一个新容器层，长度头先写占位字节，
 *            待 cbor_enc_map_end 时按实际键值对数量回填。
 */
void cbor_enc_map_begin(cbor_enc_t *e);

/**
 * @brief 结束一个映射容器
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 * 做哪些处理：
 *   1. 弹出容器层，按实际条目数回填长度头（必要时 memmove 后移载荷）
 *   2. 校验本层所有整数键是否严格递增（规范序要求），违反则置错误位
 *   3. 若本层是外层映射的"值"，则不参与键序校验
 * 返回哪些值：
 *   - 无返回值，错误通过 cbor_enc_ok() 查询
 */
void cbor_enc_map_end(cbor_enc_t *e);

/**
 * @brief 开启一个数组容器
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 * 做哪些处理：压入一个新容器层，长度头先写占位字节。
 */
void cbor_enc_array_begin(cbor_enc_t *e);

/**
 * @brief 结束一个数组容器
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 * 做哪些处理：弹出容器层并按实际元素数回填长度头。
 */
void cbor_enc_array_end(cbor_enc_t *e);

/**
 * @brief 查询编码器是否处于成功状态
 *
 * @details
 * 传入参数：
 *   - e: [in] 编码器上下文
 * 做哪些处理：同时检查错误标志与容器栈是否已完全闭合。
 * 返回哪些值：
 *   - true: 编码成功且所有容器已闭合
 *   - false: 发生过错误，或仍有未闭合的容器
 */
bool cbor_enc_ok(const cbor_enc_t *e);

/**
 * @brief 取编码结果长度
 *
 * @details
 * 传入参数：
 *   - e: [in] 编码器上下文
 * 做哪些处理：返回已写入字节数（仅在 cbor_enc_ok() 为真时有意义）。
 * 返回哪些值：
 *   - 已写入的字节数
 */
size_t cbor_enc_len(const cbor_enc_t *e);

/* ========================================================================= */
/*                                 解码器                                    */
/* ========================================================================= */

/** CBOR 数据项的主类型 */
typedef enum {
    CBOR_T_UINT  = 0,   /**< 无符号整数（主类型 0） */
    CBOR_T_NEGINT,      /**< 负整数（主类型 1） */
    CBOR_T_BSTR,        /**< 字节串（主类型 2） */
    CBOR_T_TSTR,        /**< 文本串（主类型 3） */
    CBOR_T_ARRAY,       /**< 数组（主类型 4） */
    CBOR_T_MAP,         /**< 映射（主类型 5） */
    CBOR_T_BOOL,        /**< 布尔（主类型 7，取值 20/21） */
    CBOR_T_NULL,        /**< null（主类型 7，取值 22） */
    CBOR_T_ERR,         /**< 解析错误或已到达末尾 */
} cbor_type_t;

/**
 * @brief CBOR 解码器上下文
 * @details 只做前向游标，不构造 DOM。CTAP2 的请求结构是已知的固定模式，
 *          顺序读取即可，同时天然完成结构校验。出错后 err 置位，后续读取
 *          全部失败，调用方只需在最后检查 cbor_dec_done()。
 */
typedef struct {
    const uint8_t *buf;     /**< 输入缓冲区 */
    size_t         len;     /**< 输入长度 */
    size_t         pos;     /**< 当前读取位置 */
    bool           err;     /**< 出错标志 */
} cbor_dec_t;

/**
 * @brief 初始化解码器
 *
 * @details
 * 传入参数：
 *   - d: [out] 解码器上下文
 *   - buf: [in] 输入缓冲区（不可为 NULL）
 *   - len: [in] 输入长度
 * 做哪些处理：绑定缓冲区并清零游标与错误标志。
 */
void cbor_dec_init(cbor_dec_t *d, const uint8_t *buf, size_t len);

/**
 * @brief 预读下一个数据项的主类型（不移动游标）
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 * 做哪些处理：读取主类型字节并分类，不推进游标。
 * 返回哪些值：
 *   - 数据项类型；越界或编码非法时返回 CBOR_T_ERR 并置错误位
 */
cbor_type_t cbor_peek(cbor_dec_t *d);

/**
 * @brief 读取一个无符号整数
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - out: [out] 读取到的值
 * 做哪些处理：仅接受主类型 0，且拒绝不定长与保留的附加信息取值。
 * 返回哪些值：
 *   - true: 读取成功
 *   - false: 类型不符或编码非法（同时置错误位）
 */
bool cbor_read_uint(cbor_dec_t *d, uint64_t *out);

/**
 * @brief 读取一个整数（主类型 0 或 1）
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - out: [out] 读取到的有符号值
 * 做哪些处理：主类型 0 直接返回，主类型 1 返回 -1-v。
 * 返回哪些值：
 *   - true: 读取成功
 *   - false: 类型不符或编码非法
 */
bool cbor_read_int(cbor_dec_t *d, int64_t *out);

/**
 * @brief 读取一个字节串
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - p: [out] 指向缓冲区内部数据的指针（不拷贝，生命周期同输入缓冲区）
 *   - n: [out] 数据长度
 * 做哪些处理：校验长度头不会越界，然后移动游标越过数据。
 * 返回哪些值：
 *   - true: 读取成功
 *   - false: 类型不符或长度越界
 */
bool cbor_read_bstr(cbor_dec_t *d, const uint8_t **p, size_t *n);

/**
 * @brief 读取一个文本串
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - p: [out] 指向缓冲区内部数据的指针（不拷贝，未保证 NUL 结尾）
 *   - n: [out] 字符串长度（不含任何结尾符）
 * 做哪些处理：校验长度头不会越界，然后移动游标越过数据。
 * 返回哪些值：
 *   - true: 读取成功
 *   - false: 类型不符或长度越界
 */
bool cbor_read_tstr(cbor_dec_t *d, const uint8_t **p, size_t *n);

/**
 * @brief 读取一个映射的长度头
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - count: [out] 映射中键值对的数量
 * 做哪些处理：仅接受主类型 5 且必须为定长编码。
 * 返回哪些值：
 *   - true: 读取成功
 *   - false: 类型不符或为不定长编码
 */
bool cbor_read_map(cbor_dec_t *d, size_t *count);

/**
 * @brief 读取一个数组的长度头
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - count: [out] 数组中元素的数量
 * 做哪些处理：仅接受主类型 4 且必须为定长编码。
 * 返回哪些值：
 *   - true: 读取成功
 *   - false: 类型不符或为不定长编码
 */
bool cbor_read_array(cbor_dec_t *d, size_t *count);

/**
 * @brief 读取一个布尔值
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - out: [out] 读取到的布尔值
 * 做哪些处理：仅接受主类型 7 的 20（false）/21（true）。
 * 返回哪些值：
 *   - true: 读取成功
 *   - false: 类型不符
 */
bool cbor_read_bool(cbor_dec_t *d, bool *out);

/**
 * @brief 读取 null
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 * 做哪些处理：仅接受主类型 7 的 22。
 * 返回哪些值：
 *   - true: 读取成功
 *   - false: 类型不符
 */
bool cbor_read_null(cbor_dec_t *d);

/**
 * @brief 跳过当前数据项（含任意嵌套结构）
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 * 做哪些处理：递归下降越过一个完整的数据项，用于忽略 CTAP2 请求中
 *            本实现尚未支持的可选字段。递归深度上限为 CBOR_MAX_DEPTH。
 * 返回哪些值：
 *   - true: 跳过成功
 *   - false: 编码非法或超出嵌套深度上限
 */
bool cbor_skip(cbor_dec_t *d);

/**
 * @brief 判断解码是否完整且成功
 *
 * @details
 * 传入参数：
 *   - d: [in] 解码器上下文
 * 做哪些处理：要求无错误标志且游标恰好位于缓冲区末尾（拒绝尾随垃圾数据）。
 * 返回哪些值：
 *   - true: 全部内容已正确消费完毕
 *   - false: 发生过错误，或仍有未消费的数据
 */
bool cbor_dec_done(const cbor_dec_t *d);

#ifdef __cplusplus
}
#endif

#endif /* CTAP2_CBOR_MIN_H */
