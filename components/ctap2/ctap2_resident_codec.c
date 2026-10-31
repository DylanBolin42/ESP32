/**
 * @file ctap2_resident_codec.c
 * @brief 常驻凭据记录格式的编解码（纯逻辑）
 *
 * @details
 * 本文件刻意不依赖 ESP-IDF，也不依赖 mbedtls：它必须能在宿主机上编译并跑
 * 对抗性用例。记录格式的边界检查（长度字段、槽位、magic、版本）是攻击者
 * 可以影响的输入面——NVS 里的字节可能因为半写、位翻转或被外力改写而变成
 * 任意值，靠上板手点是验不完的。
 */

#include "ctap2_resident.h"

/* 分类函数需要知道无状态凭据 ID 的长度（93），那个常量定义在这里。
   这是本文件对无状态格式唯一的依赖——它只读常量，不调用任何封装/解封函数。 */
#include "ctap2_credential.h"

#include <string.h>

/* 记录头内的固定偏移 */
#define HDR_OFF_MAGIC       0u
#define HDR_OFF_VERSION     4u
#define HDR_OFF_FLAGS       5u
#define HDR_OFF_SLOT        6u
#define HDR_OFF_PAYLOAD_LEN 8u
#define HDR_OFF_CRED_ID     10u
#define HDR_OFF_IV          26u

/* 载荷内的固定偏移 */
#define PLAIN_OFF_PRIV        0u
#define PLAIN_OFF_RP_HASH     32u
#define PLAIN_OFF_ALG         64u
#define PLAIN_OFF_FLAGS       66u
#define PLAIN_OFF_USER_ID_LEN 67u
#define PLAIN_OFF_NAME_LEN    69u
#define PLAIN_OFF_DISP_LEN    71u
#define PLAIN_OFF_SIGN_COUNT  73u
#define PLAIN_OFF_CREATED     77u
#define PLAIN_OFF_STRINGS     85u

_Static_assert(PLAIN_OFF_STRINGS == CTAP2_RESIDENT_PAYLOAD_FIXED,
               "载荷定长前置长度与头文件不一致");
_Static_assert(HDR_OFF_IV + CTAP2_GCM_IV_LEN == CTAP2_RESIDENT_HDR_LEN,
               "记录头偏移与头文件声明的长度不一致");

/* 大端读写。这两个小工具在本文件内出现很多次，单独抽出来避免写错字节序。 */
static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}

static uint16_t get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFF);
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

ctap2_cred_kind_t ctap2_cred_id_classify(const uint8_t *id, size_t len) {
    if (id == NULL) {
        return CTAP2_CRED_KIND_INVALID;
    }
    /* 长度是第一判据：93 字节的串不可能被解释成 16 字节的常驻 ID，
       反之亦然。标记字节只是第二道保险，用来挡住"恰好 16 字节但不是我们
       发的"这种输入。 */
    if (len == CTAP2_CRED_ID_LEN) {
        return CTAP2_CRED_KIND_STATELESS;
    }
    if (len == CTAP2_RESIDENT_CRED_ID_LEN && id[0] == CTAP2_RESIDENT_CRED_ID_MARKER) {
        return CTAP2_CRED_KIND_RESIDENT;
    }
    return CTAP2_CRED_KIND_INVALID;
}

void ctap2_resident_id_make(uint16_t slot,
                            const uint8_t rnd[CTAP2_RESIDENT_ID_RAND_LEN],
                            uint8_t out[CTAP2_RESIDENT_CRED_ID_LEN]) {
    if (out == NULL) {
        return;
    }
    out[0] = CTAP2_RESIDENT_CRED_ID_MARKER;
    put_be16(out + 1, slot);
    if (rnd != NULL) {
        memcpy(out + 3, rnd, CTAP2_RESIDENT_ID_RAND_LEN);
    } else {
        memset(out + 3, 0, CTAP2_RESIDENT_ID_RAND_LEN);
    }
}

bool ctap2_resident_id_slot(const uint8_t id[CTAP2_RESIDENT_CRED_ID_LEN],
                            uint16_t *out_slot) {
    if (id == NULL || out_slot == NULL) {
        return false;
    }
    if (id[0] != CTAP2_RESIDENT_CRED_ID_MARKER) {
        return false;
    }
    const uint16_t slot = get_be16(id + 1);
    if (slot >= CTAP2_STORE_MAX_SLOTS) {
        return false;
    }
    *out_slot = slot;
    return true;
}

size_t ctap2_resident_payload_build(uint8_t *out, size_t cap,
                                    const ctap2_resident_cred_t *c) {
    if (out == NULL || c == NULL) {
        return 0;
    }
    if (c->user_id_len > CTAP2_RESIDENT_STR_MAX ||
        c->user_name_len > CTAP2_RESIDENT_STR_MAX ||
        c->user_display_name_len > CTAP2_RESIDENT_STR_MAX) {
        return 0;
    }

    const size_t total = CTAP2_RESIDENT_PAYLOAD_FIXED + (size_t)c->user_id_len +
                         c->user_name_len + c->user_display_name_len;
    if (cap < total) {
        return 0;
    }

    memcpy(out + PLAIN_OFF_PRIV, c->priv, CTAP2_P256_SCALAR_LEN);
    memcpy(out + PLAIN_OFF_RP_HASH, c->rp_id_hash, CTAP2_SHA256_LEN);
    put_be16(out + PLAIN_OFF_ALG, (uint16_t)c->alg);
    out[PLAIN_OFF_FLAGS] = c->flags;
    put_be16(out + PLAIN_OFF_USER_ID_LEN, c->user_id_len);
    put_be16(out + PLAIN_OFF_NAME_LEN, c->has_user_name ? c->user_name_len : 0);
    put_be16(out + PLAIN_OFF_DISP_LEN,
             c->has_user_display_name ? c->user_display_name_len : 0);
    put_be32(out + PLAIN_OFF_SIGN_COUNT, c->sign_count);
    /* 创建时刻：本板没有可用的 RTC，恒写 0。留着字段是为了将来做凭据管理
       时能按注册时间排序；现在它不参与任何判断。 */
    memset(out + PLAIN_OFF_CREATED, 0, 8);

    size_t n = PLAIN_OFF_STRINGS;
    memcpy(out + n, c->user_id, c->user_id_len); n += c->user_id_len;
    if (c->has_user_name) {
        memcpy(out + n, c->user_name, c->user_name_len); n += c->user_name_len;
    }
    if (c->has_user_display_name) {
        memcpy(out + n, c->user_display_name, c->user_display_name_len);
        n += c->user_display_name_len;
    }

    return n;
}

bool ctap2_resident_payload_parse(const uint8_t *p, size_t len,
                                  ctap2_resident_cred_t *c) {
    if (p == NULL || c == NULL) {
        return false;
    }
    if (len < CTAP2_RESIDENT_PAYLOAD_FIXED || len > CTAP2_RESIDENT_PAYLOAD_MAX) {
        return false;
    }

    const uint16_t uid_len  = get_be16(p + PLAIN_OFF_USER_ID_LEN);
    const uint16_t name_len = get_be16(p + PLAIN_OFF_NAME_LEN);
    const uint16_t disp_len = get_be16(p + PLAIN_OFF_DISP_LEN);

    /* 先检查每个字段本身的上限，再检查三者之和是否恰好等于 len。
       用减法而不是加法避免 size_t 溢出（uint16 三者相加最大 192K，不会溢出
       size_t，但"恰好相等"这个条件必须一并满足，否则就是格式不符）。 */
    if (uid_len > CTAP2_RESIDENT_STR_MAX || name_len > CTAP2_RESIDENT_STR_MAX ||
        disp_len > CTAP2_RESIDENT_STR_MAX) {
        return false;
    }
    if (CTAP2_RESIDENT_PAYLOAD_FIXED + (size_t)uid_len + name_len + disp_len != len) {
        return false;
    }

    /* 保持调用方已填好的 cred_id 不动：它来自记录头，已被 AAD 保护。 */
    memcpy(c->priv, p + PLAIN_OFF_PRIV, CTAP2_P256_SCALAR_LEN);
    memcpy(c->rp_id_hash, p + PLAIN_OFF_RP_HASH, CTAP2_SHA256_LEN);
    c->alg   = (int16_t)get_be16(p + PLAIN_OFF_ALG);
    c->flags = p[PLAIN_OFF_FLAGS];
    c->sign_count = get_be32(p + PLAIN_OFF_SIGN_COUNT);

    size_t n = PLAIN_OFF_STRINGS;

    c->user_id_len = uid_len;
    memset(c->user_id, 0, sizeof(c->user_id));
    if (uid_len > 0) {
        memcpy(c->user_id, p + n, uid_len);
        n += uid_len;
    }

    c->has_user_name  = (name_len > 0);
    c->user_name_len  = name_len;
    memset(c->user_name, 0, sizeof(c->user_name));
    if (name_len > 0) {
        memcpy(c->user_name, p + n, name_len);
        n += name_len;
    }

    c->has_user_display_name = (disp_len > 0);
    c->user_display_name_len = disp_len;
    memset(c->user_display_name, 0, sizeof(c->user_display_name));
    if (disp_len > 0) {
        memcpy(c->user_display_name, p + n, disp_len);
    }

    return true;
}

size_t ctap2_resident_blob_len(size_t payload_len) {
    if (payload_len < CTAP2_RESIDENT_PAYLOAD_FIXED ||
        payload_len > CTAP2_RESIDENT_PAYLOAD_MAX) {
        return 0;
    }
    return CTAP2_RESIDENT_HDR_LEN + payload_len + CTAP2_GCM_TAG_LEN;
}

bool ctap2_resident_hdr_build(uint8_t out[CTAP2_RESIDENT_HDR_LEN],
                              uint16_t slot, size_t payload_len,
                              const uint8_t cred_id[CTAP2_RESIDENT_CRED_ID_LEN],
                              const uint8_t iv[CTAP2_GCM_IV_LEN]) {
    if (out == NULL || cred_id == NULL || iv == NULL) {
        return false;
    }
    if (slot >= CTAP2_STORE_MAX_SLOTS) {
        return false;
    }
    if (payload_len > CTAP2_RESIDENT_PAYLOAD_MAX) {
        return false;
    }

    memcpy(out + HDR_OFF_MAGIC, CTAP2_RESIDENT_MAGIC, 4);
    out[HDR_OFF_VERSION] = CTAP2_RESIDENT_VERSION;
    out[HDR_OFF_FLAGS]   = CTAP2_RESIDENT_FLAG_RK;
    put_be16(out + HDR_OFF_SLOT, slot);
    put_be16(out + HDR_OFF_PAYLOAD_LEN, (uint16_t)payload_len);
    memcpy(out + HDR_OFF_CRED_ID, cred_id, CTAP2_RESIDENT_CRED_ID_LEN);
    memcpy(out + HDR_OFF_IV, iv, CTAP2_GCM_IV_LEN);
    return true;
}

bool ctap2_resident_hdr_check(const uint8_t *blob, size_t blob_len,
                              uint16_t exp_slot, size_t *out_payload_len,
                              const uint8_t **out_ct, const uint8_t **out_tag) {
    if (blob == NULL || out_payload_len == NULL || out_ct == NULL ||
        out_tag == NULL) {
        return false;
    }
    if (blob_len < CTAP2_RESIDENT_HDR_LEN + CTAP2_RESIDENT_PAYLOAD_FIXED +
                       CTAP2_GCM_TAG_LEN) {
        return false;
    }
    if (memcmp(blob + HDR_OFF_MAGIC, CTAP2_RESIDENT_MAGIC, 4) != 0) {
        return false;
    }
    if (blob[HDR_OFF_VERSION] != CTAP2_RESIDENT_VERSION) {
        return false;
    }
    /* 槽位必须与"这条记录被读到的那一格"一致。记录被搬到别的槽位后，
       头里的槽位与期望值不符即拒绝——否则旧凭据可能在槽位复用后"复活"。 */
    if (get_be16(blob + HDR_OFF_SLOT) != exp_slot) {
        return false;
    }

    const size_t payload_len = get_be16(blob + HDR_OFF_PAYLOAD_LEN);
    if (ctap2_resident_blob_len(payload_len) != blob_len) {
        return false;
    }

    *out_payload_len = payload_len;
    *out_ct  = blob + CTAP2_RESIDENT_HDR_LEN;
    *out_tag = blob + CTAP2_RESIDENT_HDR_LEN + payload_len;
    return true;
}

void ctap2_resident_hdr_cred_id(const uint8_t *blob,
                                uint8_t out[CTAP2_RESIDENT_CRED_ID_LEN]) {
    if (blob == NULL || out == NULL) {
        return;
    }
    memcpy(out, blob + HDR_OFF_CRED_ID, CTAP2_RESIDENT_CRED_ID_LEN);
}
