/**
 * @file resident_test.c
 * @brief 常驻凭据记录格式与 getNextAssertion 状态机的宿主机用例
 *
 * @details
 * 这两块逻辑的共同点是：**输入来自可能被破坏的持久化数据**（NVS 里的字节
 * 可能因为半写、位翻转或外力改写而变成任意值），而且一旦格式判错，后果是
 * "签出别人的凭据"或"永远登不上"。这类缺陷靠上板手点是验不完的。
 *
 * 本文件不需要 ESP32 硬件、不需要 mbedtls、也不进 ESP-IDF 构建系统：
 *   - 编解码是纯逻辑（ctap2_resident_codec.c）；
 *   - 状态机的时钟由调用方传入（ctap2_ga_pending.c）。
 *
 * 除断言之外，还会把构造出的载荷与记录头以 `DUMP` 行打印出来，交给
 * resident_reference.py 用一份独立实现逐字段核对——两套实现同时写错的
 * 概率远低于我对着偏移表数错一格。
 */

#include <stdio.h>
#include <string.h>

#include "ctap2_credential.h"
#include "ctap2_ga_pending.h"
#include "ctap2_resident.h"

static int g_failures;
static int g_checks;

#define CHECK(cond, fmt, ...)                                             \
    do {                                                                  \
        g_checks++;                                                       \
        if (!(cond)) {                                                    \
            g_failures++;                                                 \
            printf("  FAIL  %s:%d  " fmt "\n", __FILE__, __LINE__,        \
                   ##__VA_ARGS__);                                        \
        }                                                                 \
    } while (0)

static void print_hex(const char *label, const uint8_t *p, size_t n) {
    printf("DUMP %s=", label);
    for (size_t i = 0; i < n; i++) {
        printf("%02x", p[i]);
    }
    printf("\n");
}

/* ------------------------------------------------------------------------- */
/*                      凭据 ID 的长度分流                                   */
/* ------------------------------------------------------------------------- */

static void test_classify(void) {
    printf("[用例] 凭据 ID 分类：长度是第一判据\n");

    uint8_t id93[CTAP2_CRED_ID_LEN];
    memset(id93, 0xAA, sizeof(id93));

    uint8_t id16[CTAP2_RESIDENT_CRED_ID_LEN];
    memset(id16, 0x00, sizeof(id16));
    id16[0] = CTAP2_RESIDENT_CRED_ID_MARKER;

    CHECK(ctap2_cred_id_classify(id93, sizeof(id93)) == CTAP2_CRED_KIND_STATELESS,
          "93 字节应为无状态");
    CHECK(ctap2_cred_id_classify(id16, sizeof(id16)) == CTAP2_CRED_KIND_RESIDENT,
          "16 字节且首字节 0x02 应为常驻");

    /* 边界长度：一个字节都不能差，否则会把别的格式当成自己的 */
    CHECK(ctap2_cred_id_classify(id93, 92) == CTAP2_CRED_KIND_INVALID, "92 字节应非法");
    CHECK(ctap2_cred_id_classify(id93, 94) == CTAP2_CRED_KIND_INVALID, "94 字节应非法");
    CHECK(ctap2_cred_id_classify(id16, 15) == CTAP2_CRED_KIND_INVALID, "15 字节应非法");
    CHECK(ctap2_cred_id_classify(id16, 17) == CTAP2_CRED_KIND_INVALID, "17 字节应非法");

    /* 16 字节但标记不对：可能是别的认证器的 ID，必须当成"不认识" */
    id16[0] = 0x03;
    CHECK(ctap2_cred_id_classify(id16, sizeof(id16)) == CTAP2_CRED_KIND_INVALID,
          "标记不符应非法");
    id16[0] = 0x00;
    CHECK(ctap2_cred_id_classify(id16, sizeof(id16)) == CTAP2_CRED_KIND_INVALID,
          "标记为 0 应非法");

    CHECK(ctap2_cred_id_classify(NULL, 16) == CTAP2_CRED_KIND_INVALID, "NULL 应非法");
    CHECK(ctap2_cred_id_classify(id16, 0) == CTAP2_CRED_KIND_INVALID, "0 字节应非法");
}

/* ------------------------------------------------------------------------- */
/*                          常驻 ID 的槽位编解码                              */
/* ------------------------------------------------------------------------- */

static void test_id(void) {
    printf("[用例] 常驻凭据 ID：标记 + 槽位 + 13 字节随机\n");

    uint8_t rnd[CTAP2_RESIDENT_ID_RAND_LEN];
    for (size_t i = 0; i < sizeof(rnd); i++) {
        rnd[i] = (uint8_t)(0xA0 + i);
    }

    uint8_t id[CTAP2_RESIDENT_CRED_ID_LEN];
    ctap2_resident_id_make(55, rnd, id);

    CHECK(id[0] == CTAP2_RESIDENT_CRED_ID_MARKER, "首字节应为标记");
    CHECK(id[1] == 0x00 && id[2] == 0x37, "槽位应为大端 0x0037");
    CHECK(memcmp(id + 3, rnd, sizeof(rnd)) == 0, "随机部分应原样写入");
    print_hex("id", id, sizeof(id));

    uint16_t slot = 0xFFFF;
    CHECK(ctap2_resident_id_slot(id, &slot), "应能取出槽位");
    CHECK(slot == 55, "槽位应为 55");

    /* 槽位越界：0x0040 正好是上限之外（合法范围 0..63） */
    ctap2_resident_id_make(CTAP2_STORE_MAX_SLOTS, rnd, id);
    CHECK(!ctap2_resident_id_slot(id, &slot), "槽位 64 应越界");

    ctap2_resident_id_make(CTAP2_STORE_MAX_SLOTS - 1, rnd, id);
    CHECK(ctap2_resident_id_slot(id, &slot) && slot == CTAP2_STORE_MAX_SLOTS - 1,
          "槽位 63 应合法");

    ctap2_resident_id_make(1, rnd, id);
    id[0] = 0x07;
    CHECK(!ctap2_resident_id_slot(id, &slot), "标记被改后应拒绝");

    CHECK(!ctap2_resident_id_slot(NULL, &slot), "NULL ID 应拒绝");
    CHECK(!ctap2_resident_id_slot(id, NULL), "NULL 输出应拒绝");
}

/* ------------------------------------------------------------------------- */
/*                              载荷编解码                                   */
/* ------------------------------------------------------------------------- */

static void make_cred(ctap2_resident_cred_t *c) {
    memset(c, 0, sizeof(*c));
    for (size_t i = 0; i < CTAP2_P256_SCALAR_LEN; i++) {
        c->priv[i] = (uint8_t)(i + 1);                 /* 0x01..0x20 */
        c->rp_id_hash[i] = (uint8_t)(i + 0x21);        /* 0x21..0x40 */
    }
    c->alg         = (int16_t)-7;
    c->flags       = CTAP2_RESIDENT_FLAG_RK;
    c->sign_count  = 7;

    const uint8_t uid[] = {0x11, 0x22, 0x33, 0x44};
    memcpy(c->user_id, uid, sizeof(uid));
    c->user_id_len = sizeof(uid);

    const char name[] = "alice";
    memcpy(c->user_name, name, sizeof(name) - 1);
    c->user_name_len  = sizeof(name) - 1;
    c->has_user_name  = true;

    const char disp[] = "Alice Wong";
    memcpy(c->user_display_name, disp, sizeof(disp) - 1);
    c->user_display_name_len  = sizeof(disp) - 1;
    c->has_user_display_name  = true;
}

static void test_payload(void) {
    printf("[用例] 载荷：定长前置 + 三个变长串\n");

    ctap2_resident_cred_t c;
    make_cred(&c);

    uint8_t buf[CTAP2_RESIDENT_PAYLOAD_MAX];
    const size_t n = ctap2_resident_payload_build(buf, sizeof(buf), &c);

    const size_t expect_len = CTAP2_RESIDENT_PAYLOAD_FIXED + 4 + 5 + 10;
    CHECK(n == expect_len, "载荷长度应为 %zu，实际 %zu", expect_len, n);

    /* 逐字段核对偏移：写错一格就等于把私钥和 rpIdHash 串位，那是灾难性的 */
    CHECK(memcmp(buf + 0,  c.priv, 32) == 0, "priv 应在偏移 0");
    CHECK(memcmp(buf + 32, c.rp_id_hash, 32) == 0, "rp_id_hash 应在偏移 32");
    CHECK(buf[64] == 0xFF && buf[65] == 0xF9, "alg 应为大端 int16 0xFFF9");
    CHECK(buf[66] == CTAP2_RESIDENT_FLAG_RK, "flags 应在偏移 66");
    CHECK(buf[67] == 0x00 && buf[68] == 0x04, "user_id_len 应为大端 4");
    CHECK(buf[69] == 0x00 && buf[70] == 0x05, "name_len 应为大端 5");
    CHECK(buf[71] == 0x00 && buf[72] == 0x0A, "display_len 应为大端 10");
    CHECK(buf[73] == 0 && buf[74] == 0 && buf[75] == 0 && buf[76] == 7,
          "sign_count 应为大端 7");
    for (size_t i = 77; i < 85; i++) {
        CHECK(buf[i] == 0, "创建时刻当前恒为 0（偏移 %zu）", i);
    }
    CHECK(memcmp(buf + 85, "\x11\x22\x33\x44", 4) == 0, "user_id 应在 85");
    CHECK(memcmp(buf + 89, "alice", 5) == 0, "user_name 应紧随其后");
    CHECK(memcmp(buf + 94, "Alice Wong", 10) == 0, "displayName 应最后");

    print_hex("payload", buf, n);

    /* 往返 */
    ctap2_resident_cred_t back;
    memset(&back, 0, sizeof(back));
    CHECK(ctap2_resident_payload_parse(buf, n, &back), "往返解析应成功");
    CHECK(memcmp(back.priv, c.priv, 32) == 0, "priv 往返一致");
    CHECK(memcmp(back.rp_id_hash, c.rp_id_hash, 32) == 0, "rpIdHash 往返一致");
    CHECK(back.alg == -7, "alg 往返一致");
    CHECK(back.sign_count == 7, "sign_count 往返一致");
    CHECK(back.user_id_len == 4 && memcmp(back.user_id, c.user_id, 4) == 0,
          "user_id 往返一致");
    CHECK(back.has_user_name && back.user_name_len == 5 &&
              memcmp(back.user_name, "alice", 5) == 0,
          "user_name 往返一致");
    CHECK(back.has_user_display_name && back.user_display_name_len == 10 &&
              memcmp(back.user_display_name, "Alice Wong", 10) == 0,
          "displayName 往返一致");

    /* 空字符串：不得被当成"有值但长度为 0" */
    ctap2_resident_cred_t empty;
    make_cred(&empty);
    empty.has_user_name = false;
    empty.has_user_display_name = false;
    const size_t n2 = ctap2_resident_payload_build(buf, sizeof(buf), &empty);
    CHECK(n2 == CTAP2_RESIDENT_PAYLOAD_FIXED + 4, "只有 user_id 时长度应为 89");
    memset(&back, 0, sizeof(back));
    CHECK(ctap2_resident_payload_parse(buf, n2, &back), "空名字载荷应可解析");
    CHECK(!back.has_user_name && !back.has_user_display_name,
          "未存名字时不得声称有名字");

    /* 越界拒绝 */
    CHECK(ctap2_resident_payload_parse(buf, 0, &back) == false, "长度为 0 应拒绝");
    CHECK(ctap2_resident_payload_parse(buf, CTAP2_RESIDENT_PAYLOAD_FIXED - 1, &back) == false,
          "短于定长前置应拒绝");

    /* 长度字段之和小于实际长度：说明格式与我们的理解不一致，必须拒绝而不是硬解析 */
    uint8_t bad[CTAP2_RESIDENT_PAYLOAD_MAX];
    memcpy(bad, buf, n2);
    bad[67] = 0x00; bad[68] = 0x02;   /* 声称 user_id 只有 2 字节 */
    CHECK(ctap2_resident_payload_parse(bad, n2, &back) == false,
          "长度字段不自洽应拒绝");

    /* 单字段超过 64 字节上限 */
    memcpy(bad, buf, n2);
    bad[67] = 0x00; bad[68] = 0x41;   /* 声称 65 字节 */
    CHECK(ctap2_resident_payload_parse(bad, n2, &back) == false,
          "user_id 超过 64 字节应拒绝");

    /* 组装侧也要拒绝超长（不能只靠解析侧守） */
    ctap2_resident_cred_t too_long;
    make_cred(&too_long);
    too_long.user_name_len = CTAP2_RESIDENT_STR_MAX + 1;
    CHECK(ctap2_resident_payload_build(buf, sizeof(buf), &too_long) == 0,
          "组装时超长应返回 0");

    /* 缓冲不足 */
    CHECK(ctap2_resident_payload_build(buf, 10, &c) == 0, "缓冲不足应返回 0");
}

/* ------------------------------------------------------------------------- */
/*                              记录头编解码                                 */
/* ------------------------------------------------------------------------- */

static void test_header(void) {
    printf("[用例] 记录头：magic / 版本 / 槽位 / 长度自洽\n");

    uint8_t cred_id[CTAP2_RESIDENT_CRED_ID_LEN];
    memset(cred_id, 0x5A, sizeof(cred_id));
    uint8_t iv[CTAP2_GCM_IV_LEN];
    memset(iv, 0xC3, sizeof(iv));

    uint8_t hdr[CTAP2_RESIDENT_HDR_LEN];
    CHECK(ctap2_resident_hdr_build(hdr, 3, 104, cred_id, iv), "组装头应成功");

    CHECK(memcmp(hdr, "CRV1", 4) == 0, "magic 应为 CRV1");
    CHECK(hdr[4] == CTAP2_RESIDENT_VERSION, "版本应为 1");
    CHECK(hdr[5] == CTAP2_RESIDENT_FLAG_RK, "flags bit0 应置位");
    CHECK(hdr[6] == 0x00 && hdr[7] == 0x03, "槽位应为大端 3");
    CHECK(hdr[8] == 0x00 && hdr[9] == 104, "载荷长度应为大端 104");
    CHECK(memcmp(hdr + 10, cred_id, 16) == 0, "cred_id 应在偏移 10");
    CHECK(memcmp(hdr + 26, iv, 12) == 0, "IV 应在偏移 26");

    print_hex("hdr", hdr, sizeof(hdr));

    /* 整条记录 = 头 + 载荷 + 标签 */
    uint8_t blob[CTAP2_STORE_RECORD_MAX];
    memset(blob, 0, sizeof(blob));
    const size_t blob_len = ctap2_resident_blob_len(104);
    CHECK(blob_len == CTAP2_RESIDENT_HDR_LEN + 104 + CTAP2_GCM_TAG_LEN,
          "记录长度应为 158，实际 %zu", blob_len);
    memcpy(blob, hdr, sizeof(hdr));

    size_t payload_len = 0;
    const uint8_t *ct = NULL;
    const uint8_t *tag = NULL;
    CHECK(ctap2_resident_hdr_check(blob, blob_len, 3, &payload_len, &ct, &tag),
          "校验应通过");
    CHECK(payload_len == 104, "取出的载荷长度应为 104");
    CHECK(ct == blob + CTAP2_RESIDENT_HDR_LEN, "密文起点应在头之后");
    CHECK(tag == blob + CTAP2_RESIDENT_HDR_LEN + 104, "标签应在密文之后");

    /* 槽位不符：记录被挪到别的格子后必须拒绝，否则 reset 后旧凭据会"复活" */
    CHECK(!ctap2_resident_hdr_check(blob, blob_len, 4, &payload_len, &ct, &tag),
          "槽位不符应拒绝");

    /* magic / 版本被改 */
    uint8_t tmp[CTAP2_STORE_RECORD_MAX];
    memcpy(tmp, blob, blob_len);
    tmp[0] = 'X';
    CHECK(!ctap2_resident_hdr_check(tmp, blob_len, 3, &payload_len, &ct, &tag),
          "magic 被改应拒绝");

    memcpy(tmp, blob, blob_len);
    tmp[4] = 0x02;
    CHECK(!ctap2_resident_hdr_check(tmp, blob_len, 3, &payload_len, &ct, &tag),
          "版本不符应拒绝");

    /* 长度不自洽 */
    CHECK(!ctap2_resident_hdr_check(blob, blob_len - 1, 3, &payload_len, &ct, &tag),
          "记录比声明短应拒绝");
    CHECK(!ctap2_resident_hdr_check(blob, blob_len + 1, 3, &payload_len, &ct, &tag),
          "记录比声明长应拒绝");

    memcpy(tmp, blob, blob_len);
    tmp[8] = 0x00; tmp[9] = 105;
    CHECK(!ctap2_resident_hdr_check(tmp, blob_len, 3, &payload_len, &ct, &tag),
          "载荷长度与实际不符应拒绝");

    /* 短于最小可用长度 */
    CHECK(!ctap2_resident_hdr_check(blob, 10, 3, &payload_len, &ct, &tag),
          "过短的记录应拒绝");

    uint8_t out_id[CTAP2_RESIDENT_CRED_ID_LEN];
    ctap2_resident_hdr_cred_id(blob, out_id);
    CHECK(memcmp(out_id, cred_id, sizeof(cred_id)) == 0, "取出的 cred_id 应一致");

    /* 组装侧拒绝越界槽位与超长载荷 */
    CHECK(!ctap2_resident_hdr_build(hdr, CTAP2_STORE_MAX_SLOTS, 104, cred_id, iv),
          "槽位越界应拒绝");
    CHECK(!ctap2_resident_hdr_build(hdr, 0, CTAP2_RESIDENT_PAYLOAD_MAX + 1, cred_id, iv),
          "载荷超长应拒绝");
    CHECK(ctap2_resident_blob_len(0) == 0, "载荷长度为 0 应返回 0");
    CHECK(ctap2_resident_blob_len(CTAP2_RESIDENT_PAYLOAD_MAX + 1) == 0,
          "载荷超长应返回 0");
}

/* ------------------------------------------------------------------------- */
/*                        getNextAssertion 状态机                            */
/* ------------------------------------------------------------------------- */

static ctap2_ga_pending_t make_pending(uint8_t count) {
    ctap2_ga_pending_t p;
    memset(&p, 0, sizeof(p));
    p.active = true;
    p.count  = count;
    p.next   = 1;                         /* 第 0 条已经随 GetAssertion 返回 */
    p.flags  = 0x01;
    for (uint8_t i = 0; i < count; i++) {
        p.rp_id_hash[i] = i;
        p.client_data_hash[i] = (uint8_t)(0x80 + i);
        memset(p.cred_ids[i], i, 16);
    }
    return p;
}

static void test_pending(void) {
    printf("[用例] getNextAssertion：取尽即失效、超时即失效、越界即失效\n");

    const int64_t t0 = 1000000;

    ctap2_ga_pending_clear();
    uint8_t id[16];
    CHECK(!ctap2_ga_pending_take_next(t0, id), "无状态时取应失败");
    ctap2_ga_pending_t ctx;
    CHECK(!ctap2_ga_pending_get(t0, &ctx), "无状态时读应失败");

    /* 只有一条时不建立状态：平台没有"下一条"可取 */
    ctap2_ga_pending_t p1 = make_pending(1);
    ctap2_ga_pending_arm(&p1, t0);
    CHECK(!ctap2_ga_pending_get(t0, &ctx), "count=1 不应建立待取状态");

    /* count=3，next=1：应当还能取到 ids[1]、ids[2]，然后清空 */
    ctap2_ga_pending_t p3 = make_pending(3);
    ctap2_ga_pending_arm(&p3, t0);

    CHECK(ctap2_ga_pending_get(t0, &ctx), "应能读到待取状态");
    CHECK(ctx.count == 3 && ctx.next == 1, "count/next 应为 3/1");
    CHECK(memcmp(ctx.rp_id_hash, p3.rp_id_hash, 32) == 0, "rpIdHash 应保存下来");
    CHECK(ctx.flags == 0x01, "flags 应保存下来");

    CHECK(ctap2_ga_pending_take_next(t0, id), "应能取到第 1 条");
    CHECK(id[0] == 1, "取的应是 ids[1]");
    CHECK(ctap2_ga_pending_take_next(t0, id), "应能取到第 2 条");
    CHECK(id[0] == 2, "取的应是 ids[2]");

    /* 取完最后一条后必须立即失效：不能让一次结束的操作继续产出签名 */
    CHECK(!ctap2_ga_pending_get(t0, &ctx), "取尽后不应再有待取状态");
    CHECK(!ctap2_ga_pending_take_next(t0, id), "取尽后再取应失败");

    /* 超时 */
    ctap2_ga_pending_arm(&p3, t0);
    CHECK(ctap2_ga_pending_get(t0 + CTAP2_GA_PENDING_TIMEOUT_US - 1, &ctx),
          "超时前一刻仍有效");
    ctap2_ga_pending_arm(&p3, t0);
    CHECK(!ctap2_ga_pending_get(t0 + CTAP2_GA_PENDING_TIMEOUT_US, &ctx),
          "到点即失效");
    CHECK(!ctap2_ga_pending_take_next(t0 + CTAP2_GA_PENDING_TIMEOUT_US, id),
          "超时后取应失败");

    /* 显式清除（对应"收到其它命令"与"主机撤销"两条路径） */
    ctap2_ga_pending_arm(&p3, t0);
    ctap2_ga_pending_clear();
    CHECK(!ctap2_ga_pending_get(t0, &ctx), "清除后应立即失效");

    /* count 超上限 / next 越界：这两种坏状态从建立的那一刻就该被拒 */
    ctap2_ga_pending_t bad = make_pending(3);
    bad.count = CTAP2_MAX_PENDING_ASSERTIONS + 1;
    ctap2_ga_pending_arm(&bad, t0);
    CHECK(!ctap2_ga_pending_get(t0, &ctx), "count 超上限不应建立状态");

    bad = make_pending(3);
    bad.next = 3;
    ctap2_ga_pending_arm(&bad, t0);
    CHECK(!ctap2_ga_pending_get(t0, &ctx), "next 越界不应建立状态");

    /* 重新建立会覆盖旧状态，而不是叠加：否则上一次没取完的凭据会跟着新的
       请求继续被签出来。 */
    ctap2_ga_pending_arm(&p3, t0);
    ctap2_ga_pending_t p2 = make_pending(2);
    ctap2_ga_pending_arm(&p2, t0);
    ctap2_ga_pending_t ctx2;
    CHECK(ctap2_ga_pending_get(t0, &ctx2) && ctx2.count == 2,
          "后一次应覆盖前一次（count 应为 2）");
    CHECK(ctap2_ga_pending_take_next(t0, id), "覆盖后仍可取值");
    CHECK(id[0] == 1, "覆盖后取的应是新状态里的 ids[1]");
    CHECK(!ctap2_ga_pending_get(t0, &ctx2), "count=2 取完一条后应失效");

    ctap2_ga_pending_clear();
}

int main(void) {
    printf("=== 常驻凭据记录格式与 getNextAssertion 状态机 ===\n");

    test_classify();
    test_id();
    test_payload();
    test_header();
    test_pending();

    printf("\n共 %d 项检查，失败 %d 项\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
