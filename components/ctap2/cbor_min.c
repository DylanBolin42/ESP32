/**
 * @file cbor_min.c
 * @brief CTAP2 所需的最小化 CBOR 编解码器实现
 */

#include "ctap2/cbor_min.h"
#include <string.h>

/* ========================================================================= */
/*                            编码器：内部辅助                               */
/* ========================================================================= */

/**
 * @brief 将主类型与数值编码为规范的最小宽度头部字节序列
 *
 * @details
 * 传入参数：
 *   - out: [out] 至少 9 字节的输出缓冲
 *   - major: [in] CBOR 主类型 (0-7)
 *   - v: [in] 待编码的数值
 * 做哪些处理：按 v 的大小选择内联(0-23) / 1 / 2 / 4 / 8 字节附加信息，
 *            保证不会产生非最小的冗长编码。
 * 返回哪些值：
 *   - 写入 out 的字节数 (1 / 2 / 3 / 5 / 9)
 */
static size_t cbor_encode_head(uint8_t *out, uint8_t major, uint64_t v) {
    if (v < 24) {
        out[0] = (uint8_t)((major << 5) | (uint8_t)v);
        return 1;
    }
    if (v <= 0xFFULL) {
        out[0] = (uint8_t)((major << 5) | 24);
        out[1] = (uint8_t)v;
        return 2;
    }
    if (v <= 0xFFFFULL) {
        out[0] = (uint8_t)((major << 5) | 25);
        out[1] = (uint8_t)(v >> 8);
        out[2] = (uint8_t)v;
        return 3;
    }
    if (v <= 0xFFFFFFFFULL) {
        out[0] = (uint8_t)((major << 5) | 26);
        out[1] = (uint8_t)(v >> 24);
        out[2] = (uint8_t)(v >> 16);
        out[3] = (uint8_t)(v >> 8);
        out[4] = (uint8_t)v;
        return 5;
    }
    out[0] = (uint8_t)((major << 5) | 27);
    for (size_t i = 0; i < 8; i++) {
        out[1 + i] = (uint8_t)(v >> (56 - 8 * i));
    }
    return 9;
}

/**
 * @brief 向输出缓冲区追加原始字节
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 *   - p: [in] 数据指针
 *   - n: [in] 字节数
 * 做哪些处理：检查剩余容量后 memcpy；容量不足则置错误位。
 */
static void enc_append(cbor_enc_t *e, const uint8_t *p, size_t n) {
    if (e->err) {
        return;
    }
    if (n > e->cap - e->len) {
        e->err = true;
        return;
    }
    if (n > 0) {
        memcpy(e->buf + e->len, p, n);
        e->len += n;
    }
}

/**
 * @brief 记录"一个完整数据项已写入"
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 * 做哪些处理：为本层容器计数加一；若本层是映射，则翻转 expect_key，
 *            使键/值的交替由编码器自己跟踪，而不是靠调用方自觉。
 */
static void enc_note_item(cbor_enc_t *e) {
    if (e->err || e->depth <= 0) {
        return;
    }
    int d = e->depth - 1;
    e->stack[d].count++;
    if (e->stack[d].is_map) {
        e->stack[d].expect_key = !e->stack[d].expect_key;
    }
}

/**
 * @brief 写入一个标量头部，并在处于映射键位时校验规范序
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 *   - major: [in] CBOR 主类型
 *   - v: [in] 待编码数值
 * 做哪些处理：
 *   1. 若当前处于映射的键位，则对本次编码出的头部字节做严格递增校验
 *      （RFC 7049 §3.9：先比长度，短者在前；同长度再逐字节比较），
 *      违反则置错误位并放弃写入
 *   2. 追加头部字节并记录为一个数据项
 */
static void enc_scalar(cbor_enc_t *e, uint8_t major, uint64_t v) {
    if (e->err) {
        return;
    }

    if (e->depth > 0) {
        int d = e->depth - 1;
        if (e->stack[d].is_map && e->stack[d].expect_key) {
            uint8_t key[9];
            size_t kn = cbor_encode_head(key, major, v);
            if (e->stack[d].last_key_len > 0) {
                size_t pl = e->stack[d].last_key_len;
                bool ascending = (kn != pl)
                                     ? (kn > pl)
                                     : (memcmp(key, e->stack[d].last_key, kn) > 0);
                if (!ascending) {
                    e->err = true;
                    return;
                }
            }
            memcpy(e->stack[d].last_key, key, kn);
            e->stack[d].last_key_len = kn;
        }
    }

    uint8_t head[9];
    size_t n = cbor_encode_head(head, major, v);
    enc_append(e, head, n);
    enc_note_item(e);
}

/**
 * @brief 开启一个容器
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 *   - is_map: [in] true 开启映射，false 开启数组
 * 做哪些处理：压入新容器层，先写一个"长度 0"的占位头；
 *            实际长度待 enc_close() 时回填。
 */
static void enc_open(cbor_enc_t *e, bool is_map) {
    if (e->err) {
        return;
    }
    if (e->depth >= CBOR_MAX_DEPTH) {
        e->err = true;
        return;
    }

    uint8_t placeholder = (uint8_t)(((is_map ? 5u : 4u) << 5) | 0u);
    size_t off = e->len;
    enc_append(e, &placeholder, 1);
    if (e->err) {
        return;
    }

    e->stack[e->depth].hdr_off     = off;
    e->stack[e->depth].count       = 0;
    e->stack[e->depth].is_map      = is_map;
    e->stack[e->depth].expect_key  = is_map;
    e->stack[e->depth].last_key_len = 0;
    e->depth++;
}

/**
 * @brief 结束一个容器并回填长度头
 *
 * @details
 * 传入参数：
 *   - e: [in,out] 编码器上下文
 * 做哪些处理：
 *   1. 弹出容器层
 *   2. 映射层要求数据项数为偶数（键值成对），且对半得到键值对数量
 *   3. 按实际数量重算最小宽度头部；若比占位头宽，则把已写入的载荷
 *      整体后移后写入
 *   4. 把该容器作为一个数据项记入父层
 */
static void enc_close(cbor_enc_t *e) {
    if (e->err) {
        return;
    }
    if (e->depth <= 0) {
        e->err = true;
        return;
    }

    e->depth--;
    int    d   = e->depth;
    size_t cnt = e->stack[d].count;

    if (e->stack[d].is_map) {
        if ((cnt % 2) != 0) {
            e->err = true;
            return;
        }
        cnt /= 2;
    }

    uint8_t head[9];
    size_t  hn  = cbor_encode_head(head, e->stack[d].is_map ? 5u : 4u, (uint64_t)cnt);
    size_t  off = e->stack[d].hdr_off;

    if (hn == 1) {
        e->buf[off] = head[0];
    } else {
        size_t shift = hn - 1;
        if (shift > e->cap - e->len) {
            e->err = true;
            return;
        }
        memmove(e->buf + off + hn, e->buf + off + 1, e->len - off - 1);
        memcpy(e->buf + off, head, hn);
        e->len += shift;
    }

    enc_note_item(e);
}

/* ========================================================================= */
/*                              编码器：对外接口                             */
/* ========================================================================= */

void cbor_enc_init(cbor_enc_t *e, uint8_t *buf, size_t cap) {
    if (!e) {
        return;
    }
    memset(e, 0, sizeof(*e));
    e->buf = buf;
    e->cap = buf ? cap : 0;
    if (!buf) {
        e->err = true;
    }
}

void cbor_enc_uint(cbor_enc_t *e, uint64_t v) {
    enc_scalar(e, 0, v);
}

void cbor_enc_int(cbor_enc_t *e, int64_t v) {
    if (v >= 0) {
        enc_scalar(e, 0, (uint64_t)v);
    } else {
        /* 写成 -(v+1) 而非 -1-v，避免 v == INT64_MIN 时的有符号溢出 */
        enc_scalar(e, 1, (uint64_t)(-(v + 1)));
    }
}

void cbor_enc_bstr(cbor_enc_t *e, const uint8_t *p, size_t n) {
    if (e->err) {
        return;
    }
    if (n > 0 && !p) {
        e->err = true;
        return;
    }
    uint8_t head[9];
    size_t  hn = cbor_encode_head(head, 2, (uint64_t)n);
    enc_append(e, head, hn);
    if (n > 0) {
        enc_append(e, p, n);
    }
    enc_note_item(e);
}

void cbor_enc_tstr(cbor_enc_t *e, const char *s) {
    if (e->err) {
        return;
    }
    if (!s) {
        e->err = true;
        return;
    }
    cbor_enc_tstr_n(e, (const uint8_t *)s, strlen(s));
}

void cbor_enc_tstr_n(cbor_enc_t *e, const uint8_t *p, size_t n) {
    if (e->err) {
        return;
    }
    if (n > 0 && !p) {
        e->err = true;
        return;
    }
    uint8_t head[9];
    size_t  hn = cbor_encode_head(head, 3, (uint64_t)n);
    enc_append(e, head, hn);
    if (n > 0) {
        enc_append(e, p, n);
    }
    enc_note_item(e);
}

void cbor_enc_bool(cbor_enc_t *e, bool b) {
    enc_scalar(e, 7, b ? 21u : 20u);
}

void cbor_enc_null(cbor_enc_t *e) {
    enc_scalar(e, 7, 22u);
}

void cbor_enc_map_begin(cbor_enc_t *e) {
    enc_open(e, true);
}

void cbor_enc_map_end(cbor_enc_t *e) {
    enc_close(e);
}

void cbor_enc_array_begin(cbor_enc_t *e) {
    enc_open(e, false);
}

void cbor_enc_array_end(cbor_enc_t *e) {
    enc_close(e);
}

bool cbor_enc_ok(const cbor_enc_t *e) {
    return (e != NULL) && !e->err && (e->depth == 0);
}

size_t cbor_enc_len(const cbor_enc_t *e) {
    return e ? e->len : 0;
}

/* ========================================================================= */
/*                              解码器：内部辅助                             */
/* ========================================================================= */

/**
 * @brief 读取一个数据项的头部，返回主类型与附加信息数值
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - major: [out] 主类型 (0-7)
 *   - val: [out] 附加信息表示的数值
 * 做哪些处理：读取首字节拆分主类型与附加信息；附加信息 0-23 直接内联，
 *            24/25/26/27 分别再读 1/2/4/8 字节大端整数。
 *            附加信息 28/29/30 为保留值、31 为不定长编码，本实现一律拒绝
 *            （CTAP2 要求使用定长编码）。
 * 返回哪些值：
 *   - true: 解析成功且游标已越过头部
 *   - false: 越界或遇到不支持的编码（同时置错误位）
 */
static bool dec_head(cbor_dec_t *d, uint8_t *major, uint64_t *val) {
    if (d->err) {
        return false;
    }
    if (d->pos >= d->len) {
        d->err = true;
        return false;
    }

    uint8_t  ib = d->buf[d->pos++];
    uint8_t  m  = (uint8_t)(ib >> 5);
    uint8_t  ai = (uint8_t)(ib & 0x1Fu);
    uint64_t v  = 0;
    size_t   need;

    switch (ai) {
        case 24: need = 1; break;
        case 25: need = 2; break;
        case 26: need = 4; break;
        case 27: need = 8; break;
        case 28:
        case 29:
        case 30:
        case 31:
            /* 保留的附加信息取值，以及不定长编码 —— 一律拒绝 */
            d->err = true;
            return false;
        default:
            v = ai;  /* 0..23 内联 */
            *major = m;
            *val   = v;
            return true;
    }

    if (need > d->len - d->pos) {
        d->err = true;
        return false;
    }
    for (size_t i = 0; i < need; i++) {
        v = (v << 8) | d->buf[d->pos + i];
    }
    d->pos += need;

    *major = m;
    *val   = v;
    return true;
}

/**
 * @brief 读取一个字符串类数据项的载荷
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - want_major: [in] 期望的主类型（2=字节串，3=文本串）
 *   - p: [out] 指向输入缓冲区内部的载荷指针
 *   - n: [out] 载荷长度
 * 做哪些处理：校验主类型与长度是否越界，然后前移游标。
 *            载荷不拷贝，其生命周期与输入缓冲区一致。
 * 返回哪些值：
 *   - true: 成功
 *   - false: 主类型不符或长度越界
 */
static bool dec_string(cbor_dec_t *d, uint8_t want_major,
                       const uint8_t **p, size_t *n) {
    if (!d || d->err) {
        return false;
    }
    uint8_t  m;
    uint64_t v;
    if (!dec_head(d, &m, &v)) {
        return false;
    }
    if (m != want_major) {
        d->err = true;
        return false;
    }
    if (v > (uint64_t)(d->len - d->pos)) {
        d->err = true;
        return false;
    }
    if (p) {
        *p = d->buf + d->pos;
    }
    if (n) {
        *n = (size_t)v;
    }
    d->pos += (size_t)v;
    return true;
}

/**
 * @brief 读取一个容器（数组/映射）的元素数量
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - want_major: [in] 期望的主类型（4=数组，5=映射）
 *   - count: [out] 元素数量（映射为键值对数量）
 * 做哪些处理：校验主类型，并拒绝超过 CBOR_MAX_ITEMS 的容器声明，
 *            避免畸形输入导致的长循环。
 * 返回哪些值：
 *   - true: 成功
 *   - false: 主类型不符或声称的元素数量过大
 */
static bool dec_container(cbor_dec_t *d, uint8_t want_major, size_t *count) {
    if (!d || d->err) {
        return false;
    }
    uint8_t  m;
    uint64_t v;
    if (!dec_head(d, &m, &v)) {
        return false;
    }
    if (m != want_major) {
        d->err = true;
        return false;
    }
    if (v > CBOR_MAX_ITEMS) {
        d->err = true;
        return false;
    }
    if (count) {
        *count = (size_t)v;
    }
    return true;
}

/**
 * @brief 递归跳过一个完整数据项
 *
 * @details
 * 传入参数：
 *   - d: [in,out] 解码器上下文
 *   - depth: [in] 当前递归深度
 * 做哪些处理：按主类型分派；字符串类需要长度越界校验，
 *            容器类逐项递归，标量类直接消费头部即完成。
 * 返回哪些值：
 *   - true: 跳过成功
 *   - false: 编码非法或超出嵌套深度上限
 */
static bool skip_item(cbor_dec_t *d, int depth) {
    if (!d || d->err) {
        return false;
    }
    if (depth > CBOR_MAX_DEPTH) {
        d->err = true;
        return false;
    }

    uint8_t  m;
    uint64_t v;
    if (!dec_head(d, &m, &v)) {
        return false;
    }

    switch (m) {
        case 0:
        case 1:
            return true;

        case 2:
        case 3:
            if (v > (uint64_t)(d->len - d->pos)) {
                d->err = true;
                return false;
            }
            d->pos += (size_t)v;
            return true;

        case 4:
            if (v > CBOR_MAX_ITEMS) {
                d->err = true;
                return false;
            }
            for (uint64_t i = 0; i < v; i++) {
                if (!skip_item(d, depth + 1)) {
                    return false;
                }
            }
            return true;

        case 5:
            if (v > CBOR_MAX_ITEMS) {
                d->err = true;
                return false;
            }
            for (uint64_t i = 0; i < v; i++) {
                if (!skip_item(d, depth + 1)) {  /* 键 */
                    return false;
                }
                if (!skip_item(d, depth + 1)) {  /* 值 */
                    return false;
                }
            }
            return true;

        case 7:
            if (v == 20 || v == 21 || v == 22) {
                return true;
            }
            d->err = true;
            return false;

        default:
            /* 主类型 6（语义标签）：CTAP2 不使用 */
            d->err = true;
            return false;
    }
}

/* ========================================================================= */
/*                              解码器：对外接口                             */
/* ========================================================================= */

void cbor_dec_init(cbor_dec_t *d, const uint8_t *buf, size_t len) {
    if (!d) {
        return;
    }
    memset(d, 0, sizeof(*d));
    d->buf = buf;
    d->len = buf ? len : 0;
    if (!buf) {
        d->err = true;
    }
}

cbor_type_t cbor_peek(cbor_dec_t *d) {
    if (!d || d->err) {
        return CBOR_T_ERR;
    }

    size_t      save_pos = d->pos;
    cbor_type_t t        = CBOR_T_ERR;

    uint8_t  m;
    uint64_t v;
    if (dec_head(d, &m, &v)) {
        switch (m) {
            case 0: t = CBOR_T_UINT;   break;
            case 1: t = CBOR_T_NEGINT; break;
            case 2: t = CBOR_T_BSTR;   break;
            case 3: t = CBOR_T_TSTR;   break;
            case 4: t = CBOR_T_ARRAY;  break;
            case 5: t = CBOR_T_MAP;    break;
            case 7:
                if (v == 20 || v == 21) {
                    t = CBOR_T_BOOL;
                } else if (v == 22) {
                    t = CBOR_T_NULL;
                }
                break;
            default:
                break;
        }
    }

    d->pos = save_pos;
    if (t == CBOR_T_ERR) {
        /* 解析不出下一个数据项，对本解码器的所有调用方都是错误。
           CTAP2 的读取模式永远是"按容器声明的数量取固定个数据项"，
           不存在"正常地读到头"这种情形；若在这里把错误标志恢复掉，
           一个只声明了键、没有值的截断映射就会被误判为合法输入。 */
        d->err = true;
    }
    return t;
}

bool cbor_read_uint(cbor_dec_t *d, uint64_t *out) {
    if (!d || d->err) {
        return false;
    }
    uint8_t  m;
    uint64_t v;
    if (!dec_head(d, &m, &v)) {
        return false;
    }
    if (m != 0) {
        d->err = true;
        return false;
    }
    if (out) {
        *out = v;
    }
    return true;
}

bool cbor_read_int(cbor_dec_t *d, int64_t *out) {
    if (!d || d->err) {
        return false;
    }
    uint8_t  m;
    uint64_t v;
    if (!dec_head(d, &m, &v)) {
        return false;
    }
    if (m == 0) {
        if (v > (uint64_t)INT64_MAX) {
            d->err = true;
            return false;
        }
        if (out) {
            *out = (int64_t)v;
        }
        return true;
    }
    if (m == 1) {
        if (v > (uint64_t)INT64_MAX) {
            d->err = true;
            return false;
        }
        if (out) {
            *out = -1 - (int64_t)v;
        }
        return true;
    }
    d->err = true;
    return false;
}

bool cbor_read_bstr(cbor_dec_t *d, const uint8_t **p, size_t *n) {
    return dec_string(d, 2, p, n);
}

bool cbor_read_tstr(cbor_dec_t *d, const uint8_t **p, size_t *n) {
    return dec_string(d, 3, p, n);
}

bool cbor_read_map(cbor_dec_t *d, size_t *count) {
    return dec_container(d, 5, count);
}

bool cbor_read_array(cbor_dec_t *d, size_t *count) {
    return dec_container(d, 4, count);
}

bool cbor_read_bool(cbor_dec_t *d, bool *out) {
    if (!d || d->err) {
        return false;
    }
    uint8_t  m;
    uint64_t v;
    if (!dec_head(d, &m, &v)) {
        return false;
    }
    if (m != 7 || (v != 20 && v != 21)) {
        d->err = true;
        return false;
    }
    if (out) {
        *out = (v == 21);
    }
    return true;
}

bool cbor_read_null(cbor_dec_t *d) {
    if (!d || d->err) {
        return false;
    }
    uint8_t  m;
    uint64_t v;
    if (!dec_head(d, &m, &v)) {
        return false;
    }
    if (m != 7 || v != 22) {
        d->err = true;
        return false;
    }
    return true;
}

bool cbor_skip(cbor_dec_t *d) {
    return skip_item(d, 0);
}

bool cbor_dec_done(const cbor_dec_t *d) {
    return (d != NULL) && !d->err && (d->pos == d->len);
}
