/**
 * @file mkek_policy_test.c
 * @brief MKEK 派生策略的宿主侧对抗性用例
 * @details
 * 这些用例针对的是"设备没被正确预置"的各种情形。它们必须在宿主机上跑：
 * eFuse 一旦烧了就不可逆，拿真板子去试"读保护没烧上会怎样"根本试不起。
 * 所以把策略与后端拆开，让所有拒绝路径都能在这里走一遍。
 */

#include <stdio.h>
#include <string.h>

#include "mkek/mkek.h"
#include "mkek_policy.h"

static int s_pass = 0;
static int s_fail = 0;

static void check(const char *name, bool cond) {
    if (cond) {
        s_pass++;
        printf("  PASS  %s\n", name);
    } else {
        s_fail++;
        printf("  FAIL  %s\n", name);
    }
}

/* ========================================================================= */
/*                            可编程的假后端                                 */
/* ========================================================================= */

typedef struct {
    bool unused;
    int  purpose;
    bool read_protected;
    bool hmac_ok;
    int  unused_calls;      /* key_block_unused 被问了几次 */
    /* 记录最后一次传给后端的消息，用来锁住派生上下文常量 */
    uint8_t last_msg[64];
    size_t  last_msg_len;
    /* 后端要"算出"的结果 */
    uint8_t result[32];
} fake_t;

static bool f_unused(void *ctx) {
    ((fake_t *)ctx)->unused_calls++;
    return ((fake_t *)ctx)->unused;
}
static int  f_purpose(void *ctx)        { return ((fake_t *)ctx)->purpose; }
static bool f_read_protected(void *ctx) { return ((fake_t *)ctx)->read_protected; }

static bool f_hmac(void *ctx, const uint8_t *msg, size_t len, uint8_t out[32]) {
    fake_t *f = (fake_t *)ctx;
    f->last_msg_len = (len < sizeof(f->last_msg)) ? len : sizeof(f->last_msg);
    memcpy(f->last_msg, msg, f->last_msg_len);
    if (!f->hmac_ok) {
        return false;
    }
    memcpy(out, f->result, 32);
    return true;
}

static mkek_backend_t make_backend(fake_t *f) {
    mkek_backend_t be;
    be.key_block_unused   = f_unused;
    be.key_purpose        = f_purpose;
    be.key_read_protected = f_read_protected;
    be.hmac_sha256        = f_hmac;
    be.ctx                = f;
    return be;
}

/** 把假后端摆成一台预置正确的设备 */
static void fake_provisioned(fake_t *f) {
    int i;
    memset(f, 0, sizeof(*f));
    f->unused = false;
    f->purpose = MKEK_EFUSE_PURPOSE_HMAC_UP;
    f->read_protected = true;
    f->hmac_ok = true;
    for (i = 0; i < 32; i++) {
        f->result[i] = (uint8_t)(i * 7 + 1);
    }
}

/* ========================================================================= */
/*                                  用例                                     */
/* ========================================================================= */

/** 从未跑过预置仪式：块完全空闲 */
static void case_block_empty(void) {
    fake_t f;
    mkek_backend_t be;
    uint8_t out[32];
    mkek_status_t st;

    printf("[用例] 密钥块为空（从未预置）\n");
    fake_provisioned(&f);
    f.unused = true;
    f.purpose = 0;          /* ESP_EFUSE_KEY_PURPOSE_USER */
    f.read_protected = false;
    be = make_backend(&f);

    memset(out, 0xAA, sizeof(out));
    st = mkek_policy(&be, out);

    check("拒绝", st == MKEK_ERR_BLOCK_EMPTY);
    check("输出未被写入（不留下半个密钥）", out[0] == 0xAA);
    printf("       状态说明: %s\n", mkek_status_str(st));
}

/** 块被别的用途占了（比如有人先烧了 HMAC_DOWN_*）：必须与"空块"区分开 */
static void case_wrong_purpose(void) {
    fake_t f;
    mkek_backend_t be;
    uint8_t out[32];
    mkek_status_t st;

    printf("[用例] 密钥块被其它用途占用（purpose = HMAC_DOWN_DIGITAL_SIGNATURE = 7）\n");
    fake_provisioned(&f);
    f.unused = false;
    f.purpose = 7;
    be = make_backend(&f);

    st = mkek_policy(&be, out);

    check("拒绝", st == MKEK_ERR_WRONG_PURPOSE);
    check("未被误判为空块", st != MKEK_ERR_BLOCK_EMPTY);
}

/** purpose 对了但没读保护：根密钥能被读出，与本设计前提不符，必须拒绝 */
static void case_not_read_protected(void) {
    fake_t f;
    mkek_backend_t be;
    uint8_t out[32];
    mkek_status_t st;

    printf("[用例] purpose 正确但未设读保护（根密钥可被读出）\n");
    fake_provisioned(&f);
    f.read_protected = false;
    be = make_backend(&f);

    st = mkek_policy(&be, out);

    check("拒绝", st == MKEK_ERR_NOT_READ_PROTECTED);
    check("未调用 HMAC 外设", f.last_msg_len == 0);
}

/** 一切正常 */
static void case_ok(void) {
    fake_t f;
    mkek_backend_t be;
    uint8_t out[32];
    mkek_status_t st;
    bool same = true;
    int i;

    printf("[用例] 预置正确\n");
    fake_provisioned(&f);
    be = make_backend(&f);

    memset(out, 0, sizeof(out));
    st = mkek_policy(&be, out);

    check("成功", st == MKEK_OK);
    for (i = 0; i < 32; i++) {
        if (out[i] != f.result[i]) {
            same = false;
        }
    }
    check("输出原样透传后端的 32 字节", same);

    /* 派生上下文是"改了就让全部旧凭据失效"的那一个值。锁住它的内容与长度，
       因为改动它的后果（所有已注册的 passkey 失效）在设备上完全看不出来。 */
    check("上下文长度 = 13", f.last_msg_len == MKEK_DERIVE_CONTEXT_LEN);
    check("上下文内容 = \"ctap2-mkek-v1\"",
          f.last_msg_len == 13 && memcmp(f.last_msg, "ctap2-mkek-v1", 13) == 0);
}

/**
 * 已读保护的块，内容读回全零，但 purpose 是 HMAC_UP：必须判为已预置。
 * 这条专门钉住那个很自然的写法错误——用 esp_efuse_block_is_empty() 判断"是否
 * 预置"。假后端在这里把"块内容"建模成不可见，只提供 unused=false 这个事实。
 */
static void case_read_protected_reads_as_zero(void) {
    fake_t f;
    mkek_backend_t be;
    uint8_t out[32];
    mkek_status_t st;

    printf("[用例] 已读保护的块（内容读回全零）必须判为已预置\n");
    fake_provisioned(&f);
    f.unused = false;
    be = make_backend(&f);

    st = mkek_policy(&be, out);

    check("判为已预置并成功派生", st == MKEK_OK);
    /* 真正的钉子：purpose 已经是 HMAC_UP 时，策略**不得**去问"块内容是否为空"。
       因为在这台设备上那个问题的答案是不可信的——读保护会把内容过滤成全零。
       一旦有人把判定改成"先看内容再看 purpose"，这条就会失败。（已实测：
       注入那种写法后，只有这一条报 FAIL。） */
    check("未依据块内容做判断", f.unused_calls == 0);
}

/** HMAC 外设失败 */
static void case_hmac_fails(void) {
    fake_t f;
    mkek_backend_t be;
    uint8_t out[32];
    mkek_status_t st;
    bool zeroed = true;
    int i;

    printf("[用例] HMAC 外设运算失败\n");
    fake_provisioned(&f);
    f.hmac_ok = false;
    be = make_backend(&f);

    memset(out, 0xAA, sizeof(out));
    st = mkek_policy(&be, out);

    check("拒绝", st == MKEK_ERR_HMAC_FAILED);
    for (i = 0; i < 32; i++) {
        if (out[i] != 0) {
            zeroed = false;
        }
    }
    check("输出已清零", zeroed);
}

/** 后端不完整是编码缺陷，不是设备状态，必须与"未预置"区分 */
static void case_incomplete_backend(void) {
    fake_t f;
    mkek_backend_t be;
    uint8_t out[32];

    printf("[用例] 后端不完整（实现缺陷）\n");
    fake_provisioned(&f);
    be = make_backend(&f);
    be.hmac_sha256 = NULL;

    check("缺函数的后端被拒绝", mkek_policy(&be, out) == MKEK_ERR_NO_BACKEND);
    check("NULL 后端被拒绝", mkek_policy(NULL, out) == MKEK_ERR_NO_BACKEND);
}

/** 策略层重复写了一遍 purpose 数值，在这里独立钉一次 */
static void case_purpose_constant(void) {
    printf("[用例] HMAC_UP purpose 取值\n");
    /* 8 是 ESP32-S3 的 ESP_EFUSE_KEY_PURPOSE_HMAC_UP。设备侧由 mkek_efuse.c 的
       编译期断言再钉一次，两处都错才会漏掉。 */
    check("MKEK_EFUSE_PURPOSE_HMAC_UP == 8", MKEK_EFUSE_PURPOSE_HMAC_UP == 8);
}

int main(void) {
    printf("=== MKEK 派生策略 宿主侧用例 ===\n");
    case_block_empty();
    case_wrong_purpose();
    case_not_read_protected();
    case_ok();
    case_read_protected_reads_as_zero();
    case_hmac_fails();
    case_incomplete_backend();
    case_purpose_constant();

    printf("\n通过 %d，失败 %d\n", s_pass, s_fail);
    return (s_fail == 0) ? 0 : 1;
}
