# 设备主密钥（MKEK）加固 实现计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 让设备主密钥不再以明文形式存在于 flash 中，改由 eFuse 中一枚读保护的密钥块经 HMAC-SHA256 派生出；eFuse 未正确预置时认证器拒绝工作，而不是悄悄降级。

**Architecture:** 新增独立组件 `components/mkek/`，内部分两层：`mkek_policy.c` 是**纯函数策略**（不含任何 ESP-IDF 头，可在主机上跑对抗性用例），`mkek_efuse.c` 是唯一的设备侧后端（读 eFuse 状态、调用 HMAC 外设）。组装点 `main/ctap2_glue.c` 的 `glue_mkek_load()` 从「读 NVS」改为「调用 `mkek_derive()`」——`ctap2` 组件的回调签名与注入方式完全不变，因此协议层 `ctap2_core.c` 的两处载入点一行都不用改。烧写 eFuse 是固件能力之外的、由人显式执行的主机侧仪式。

> 与 spec 的差异：spec §4.4 的文件树是一份草图（`mkek.c` / `priv_include/mkek_backend.h`）。
> 本计划把它落成实际的两层：策略在 `mkek_policy.c` + `priv_include/mkek_policy.h`，
> 设备侧后端在 `mkek_efuse.c`。拆分的**理由**与 spec §4.4 一致（eFuse 在主机上无法模拟，
> 但策略必须可测），只是文件名跟着实际职责走了。spec §4.4 的其余结论不变。

**Tech Stack:** ESP-IDF v5.5（`esp_efuse.h` / `esp_hmac.h`）、ESP32-S3R8、C11、宿主侧 gcc（无框架的断言驱动用例）、FreeRTOS。

**Spec:** `docs/superpowers/specs/2026-10-03-mkek-hardening-design.md`

## Global Constraints

以下取自 spec，逐条适用于**每一个**任务：

- 派生式固定为 `MKEK = HMAC-SHA256(eFuse密钥块, "ctap2-mkek-v1")`。
- eFuse 密钥块固定为 `EFUSE_BLK_KEY5`（即 BLOCK9）；`KEY0`–`KEY2` 留给 Secure Boot v2 与 flash 加密，不得占用。
- purpose 固定为 `ESP_EFUSE_KEY_PURPOSE_HMAC_UP`（数值 8）。
- 派生上下文常量固定为 ASCII `"ctap2-mkek-v1"`，**13 字节**，含版本号。
- 读保护与写保护都必须置位。
- 主密钥长度 32 字节，必须与 `CTAP2_MASTER_KEY_LEN` 一致。
- **失效行为是不可用，不是降级**：密钥块为空 / purpose 不符 / 未设读保护 / HMAC 失败 —— 一律拒绝签发凭据与签名；`GetInfo` 仍须应答。
- **不做**重置能力；**不做**开发态软密钥路径。
- **固件内不得存在任何能烧写 eFuse 的代码路径**（本组件只读 eFuse）。
- 所有文档、日志字符串、代码注释用**简体中文**；导出的 C 函数带中文 Doxygen 块（`@brief` / `@details` / 传入参数 / 做哪些处理 / 返回哪些值 的形状）。
- 分层约束 App → Service → HAL → Driver → Board，无跨层调用。`mkek` 是 Driver 层组件，只被 `main`（组装点）使用。
- 始终检查 `esp_err_t` 返回值并向上传递，不得静默吞掉总线/外设错误。
- 引脚只允许出现在 `components/board/include/board_config.h`（本计划不涉及任何引脚）。

## Review Focus

spec 是一份愿景文档，它没写到的输入不等于允许程序崩掉。以下是 spec 隐含、但没有任何一个任务的单测能覆盖的五种情形，最可能让**用这台设备的人**踩坑，按可能性排序。每条都已在下面某个任务里钉了对应的验证步骤。

1. **未预置的板子刷上新固件。** 期望：启动日志第一条就明确说"认证器不可用"以及**缺哪一步**，并且 `GetInfo` 仍然应答——主机要能看见"设备在、但不可用"，而不是报"找不到认证器"。→ 任务 3。
2. **eFuse 烧了但读保护没烧上**（手工烧写、或将来有人加了 `--no-read-protect`）。期望：拒绝工作并指明"未读保护"，而不是照常派生出一把根密钥能被读出来的 MKEK。→ 任务 1。
3. **NVS 里还留着切换前的明文主密钥。** 期望：它必须被抹掉。只把代码改成派生式、却不清理 flash，加固就是假的，而且那把旧密钥正好能用来伪造它当年签发的那批凭据。→ 任务 3 + 任务 4 的验步骤。
4. **整片 `erase_flash` 后重刷，同一枚凭据仍能登录。** 期望：成功。这是本设计的决定性验收——它同时证明 MKEK 来自 eFuse、且 flash 里不存在决定 MKEK 的秘密。→ 任务 4。
5. **派生上下文常量被改动后，同一枚凭据的登录。** 期望：失败。不做这一步的话，第 4 条有个漏洞：如果代码其实一直用着某个残留在 flash 里的旧值，第 4 条也会通过。→ 任务 4。

---

### Task 1: `mkek` 组件——派生策略与主机侧对抗性用例

交付物：一个可以在宿主机上用普通 gcc 跑起来的策略测试，覆盖全部拒绝路径。eFuse 一旦烧了就不可逆，拿真板子去试"读保护没烧上会怎样"试不起；把策略与后端拆开，是让这些路径**能被测试**的唯一办法。

**Files:**
- Create: `components/mkek/include/mkek/mkek.h`
- Create: `components/mkek/priv_include/mkek_policy.h`
- Create: `components/mkek/mkek_policy.c`
- Create: `components/mkek/host_test/mkek_policy_test.c`
- Create: `components/mkek/host_test/run.sh`
- Create: `components/mkek/CMakeLists.txt`

**Interfaces:**
- Consumes: 无（本任务是起点）
- Produces:
  - `mkek_status_t` 枚举：`MKEK_OK` / `MKEK_ERR_BLOCK_EMPTY` / `MKEK_ERR_WRONG_PURPOSE` / `MKEK_ERR_NOT_READ_PROTECTED` / `MKEK_ERR_HMAC_FAILED` / `MKEK_ERR_NO_BACKEND`
  - `#define MKEK_LEN 32`
  - `const char *mkek_status_str(mkek_status_t st)`
  - `mkek_backend_t` 结构体（`key_block_unused` / `key_purpose` / `key_read_protected` / `hmac_sha256` / `ctx`）
  - `mkek_status_t mkek_policy(const mkek_backend_t *be, uint8_t out[MKEK_LEN])`
  - `#define MKEK_DERIVE_CONTEXT "ctap2-mkek-v1"` 与 `MKEK_DERIVE_CONTEXT_LEN 13`
  - `#define MKEK_EFUSE_PURPOSE_HMAC_UP 8`

> **写代码前必读的一条。** 判断"这个密钥块是否已预置"，**不能**用 `esp_efuse_block_is_empty()`。它经由读保护过滤去读块内容，而读保护生效后块内容会被读成**全零**——于是这个函数会把一台**预置完全正确**的设备报成"空块"，结果是每一台做对了的设备都被判定为未预置。正确的判据是 **purpose 字段**：它不在被保护的块里，读保护前后都能正确读出。设备侧对应 `esp_efuse_key_block_unused()`（它先查 purpose，因此没这个问题）。下面的策略就是按这个判据写的。

- [ ] **Step 1: 写公开头 `components/mkek/include/mkek/mkek.h`**

```c
/**
 * @file mkek.h
 * @brief 设备主密钥（MKEK）的派生接口
 * @details
 * 主密钥是这台设备的根身份：无状态凭据的私钥全部以它为密钥加密后放进凭据 ID
 * （见 components/ctap2/priv_include/ctap2_credential.h）。它一旦泄露，攻击者
 * 可以为任意站点伪造任意凭据，且是追溯性的——所有历史凭据都由同一把 MKEK 包出。
 *
 * 因此本模块不让主密钥以任何形式落在 flash 上：它由 eFuse 中一枚读保护的密钥块
 * 派生出。eFuse 密钥原文连本设备固件都读不回——读保护生效后，只有 HMAC 外设
 * 能用它运算，固件拿到的只是运算结果。
 *
 * **未完成预置时，本模块不是"退化成弱密钥"，而是拒绝出密钥。** 见 mkek_status_t。
 */

#ifndef MKEK_H
#define MKEK_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 主密钥长度（AES-256）。必须与 CTAP2_MASTER_KEY_LEN 一致。 */
#define MKEK_LEN 32

/**
 * @brief 派生主密钥的结果
 * @details 每个失败值都对应一种"设备没被正确预置"的具体情形。分开而不是合并成
 *          一个 false，是因为预置仪式由人执行、可能只做对一半；启动日志必须能
 *          直接指出漏了哪一步，否则现场只能靠猜。
 */
typedef enum {
    MKEK_OK = 0,                 /**< 派生成功，out 中为 32 字节主密钥 */
    MKEK_ERR_BLOCK_EMPTY,        /**< eFuse 密钥块为空——尚未执行预置仪式 */
    MKEK_ERR_WRONG_PURPOSE,      /**< 密钥块被其它用途占用，不是 HMAC_UP */
    MKEK_ERR_NOT_READ_PROTECTED, /**< purpose 正确，但密钥块未设读保护 */
    MKEK_ERR_HMAC_FAILED,        /**< HMAC 外设运算失败 */
    MKEK_ERR_NO_BACKEND,         /**< 未注入后端（实现缺陷，非设备状态） */
} mkek_status_t;

/**
 * @brief 由 eFuse 派生设备主密钥
 *
 * @details
 * 传入参数：
 *   - out: [out] 32 字节输出缓冲
 * 做哪些处理：
 *   1. 校验 eFuse 密钥块的 purpose 为 HMAC_UP、且已设读保护
 *   2. 以常量上下文 "ctap2-mkek-v1" 调用 HMAC 外设的 upstream 模式
 * 返回哪些值：
 *   - MKEK_OK: 成功，out 已填入主密钥
 *   - MKEK_ERR_BLOCK_EMPTY / MKEK_ERR_WRONG_PURPOSE / MKEK_ERR_NOT_READ_PROTECTED:
 *       设备未正确预置。调用方**必须拒绝服务**，不得改用其它密钥。
 *   - MKEK_ERR_HMAC_FAILED: HMAC 运算失败，out 已被清零
 * @note 刻意不做缓存：每次请求重新派生，主密钥不在 RAM 中长期驻留。
 */
mkek_status_t mkek_derive(uint8_t out[MKEK_LEN]);

/**
 * @brief 把派生结果渲染成可读的说明
 *
 * @details
 * 传入参数：
 *   - st: [in] mkek_derive() 的返回值
 * 做哪些处理：返回一句可直接进日志的中文说明。
 * 返回哪些值：
 *   - 指向静态常量字符串的指针，调用方不得释放
 */
const char *mkek_status_str(mkek_status_t st);

#ifdef __cplusplus
}
#endif

#endif /* MKEK_H */
```

- [ ] **Step 2: 写内部头 `components/mkek/priv_include/mkek_policy.h`**

```c
/**
 * @file mkek_policy.h
 * @brief MKEK 派生策略与可注入后端（内部头，不对其它组件开放）
 * @details
 * eFuse 在主机上无法模拟，但**策略**——缺失即拒绝、purpose 校验、读保护校验——
 * 才是最需要测试的部分。所以把它和后端拆开：策略是纯函数，后端可注入，于是
 * 对抗性用例可以在主机上跑（沿用 ctap2 组件 host_test 的做法）。
 *
 * 本文件与 mkek_policy.c **不得**包含任何 ESP-IDF 头，否则主机测试编译不过。
 * 这不是洁癖：它让"策略层偷偷依赖了硬件"这件事在构建时就暴露。
 */

#ifndef MKEK_POLICY_H
#define MKEK_POLICY_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "mkek/mkek.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 派生上下文常量（ASCII，含版本号，13 字节，不含结尾 NUL） */
#define MKEK_DERIVE_CONTEXT     "ctap2-mkek-v1"
#define MKEK_DERIVE_CONTEXT_LEN 13

/**
 * @brief ESP32-S3 eFuse 密钥块 purpose 中"HMAC 上行"的取值
 * @details 与 ESP_EFUSE_KEY_PURPOSE_HMAC_UP 一致，其值由 mkek_efuse.c 中的
 *          编译期断言锁住。这里重复写一遍数值，是为了让策略层不必包含 IDF 头。
 */
#define MKEK_EFUSE_PURPOSE_HMAC_UP 8

/**
 * @brief eFuse 与 HMAC 外设的抽象后端
 * @details 四个函数对应设备侧的四个事实来源。策略只经由它们判断，不认识 eFuse。
 * @note ctx 由实现方自行解释，策略层只负责原样透传。
 */
typedef struct {
    /**
     * 密钥块是否完全空闲（内容全零、未读写保护、purpose = USER）。
     * 设备侧对应 esp_efuse_key_block_unused()。
     *
     * **不要用 esp_efuse_block_is_empty() 代替它。** 那个函数经过读保护过滤去读
     * 块内容，已读保护的密钥块会被读成全零，于是它会把"已正确预置"报成"空块"，
     * 结果是每一台预置好的设备都被判定为未预置。它先查 purpose，因此不受影响。
     */
    bool (*key_block_unused)(void *ctx);

    /** 密钥块当前的 purpose 数值。设备侧对应 esp_efuse_get_key_purpose()。 */
    int (*key_purpose)(void *ctx);

    /** 密钥块是否已设读保护。设备侧对应 esp_efuse_get_key_dis_read()。 */
    bool (*key_read_protected)(void *ctx);

    /** 用密钥块做 HMAC-SHA256。设备侧对应 esp_hmac_calculate()。 */
    bool (*hmac_sha256)(void *ctx, const uint8_t *msg, size_t msg_len, uint8_t out[32]);

    /** 透传给上述回调的上下文，可为 NULL */
    void *ctx;
} mkek_backend_t;

/**
 * @brief 派生主密钥前对 eFuse 状态的判定（纯函数）
 *
 * @details
 * 传入参数：
 *   - be: [in] eFuse/HMAC 后端；任一函数指针为 NULL 即视为不可用
 *   - out: [out] 32 字节输出缓冲
 * 做哪些处理：
 *   1. 后端完整性检查
 *   2. purpose 判定：为 HMAC_UP 则继续；否则再区分"块为空"与"被别的用途占用"
 *   3. purpose 正确时校验读保护，未设则拒绝
 *   4. 以 MKEK_DERIVE_CONTEXT 为消息调用后端做 HMAC-SHA256
 * 返回哪些值：
 *   - MKEK_OK: 成功
 *   - MKEK_ERR_NO_BACKEND: 后端不完整
 *   - MKEK_ERR_BLOCK_EMPTY / MKEK_ERR_WRONG_PURPOSE: purpose 不是 HMAC_UP
 *   - MKEK_ERR_NOT_READ_PROTECTED: purpose 正确但未读保护
 *   - MKEK_ERR_HMAC_FAILED: HMAC 失败，out 已清零
 */
mkek_status_t mkek_policy(const mkek_backend_t *be, uint8_t out[MKEK_LEN]);

#ifdef __cplusplus
}
#endif

#endif /* MKEK_POLICY_H */
```

- [ ] **Step 3: 写失败用例 `components/mkek/host_test/mkek_policy_test.c`**

```c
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
```

- [ ] **Step 4: 写 `components/mkek/host_test/run.sh`**

```bash
#!/bin/bash
# 在宿主机上编译并运行 mkek 派生策略的对抗性用例。
# 不需要 ESP32 硬件，也不进入 ESP-IDF 构建系统——策略层刻意不包含任何 IDF 头，
# 所以只要它还能被普通 gcc 编出来，就说明"策略没有偷偷依赖硬件"这件事仍然成立。

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MKEK_DIR="$(dirname "$HERE")"

CC="${CC:-gcc}"

echo "=== 编译 mkek 策略与用例（宿主 $($CC --version | head -1)）==="
"$CC" -std=c11 -Wall -Wextra -Werror -O1 -g \
    -I "$MKEK_DIR/include" \
    -I "$MKEK_DIR/priv_include" \
    -o "$HERE/mkek_policy_test" \
    "$HERE/mkek_policy_test.c" \
    "$MKEK_DIR/mkek_policy.c"

echo "=== 运行 ==="
"$HERE/mkek_policy_test"
```

- [ ] **Step 5: 加执行位并运行，确认失败**

Run:
```bash
cd /home/bolin/Projects/ESP32/components/mkek/host_test
chmod +x run.sh
./run.sh
```
Expected: FAIL —— 链接错误，`mkek_policy` 与 `mkek_status_str` 未定义（`mkek_policy.c` 还没写）。此时**不应该**有任何测试被报告为通过。

- [ ] **Step 6: 写实现 `components/mkek/mkek_policy.c`**

```c
/**
 * @file mkek_policy.c
 * @brief MKEK 派生策略（纯函数，不依赖 ESP-IDF）
 */

#include <string.h>

#include "mkek/mkek.h"
#include "mkek_policy.h"

/* 上下文常量的长度必须与宏一致：它是"改了就让全部旧凭据失效"的那一个值，
   写错长度会让设备用一段截断或越界的内存做派生，且症状要到换版本时才出现。 */
_Static_assert(sizeof(MKEK_DERIVE_CONTEXT) - 1 == MKEK_DERIVE_CONTEXT_LEN,
               "MKEK_DERIVE_CONTEXT 的长度与 MKEK_DERIVE_CONTEXT_LEN 不一致");

mkek_status_t mkek_policy(const mkek_backend_t *be, uint8_t out[MKEK_LEN]) {
    if (be == NULL || be->key_block_unused == NULL || be->key_purpose == NULL ||
        be->key_read_protected == NULL || be->hmac_sha256 == NULL) {
        return MKEK_ERR_NO_BACKEND;
    }

    /* 先看 purpose，而不是先看块内容。
       原因见 mkek_policy.h 中 key_block_unused 的注释：读保护会过滤块内容，
       用内容判断"是否预置"在预置成功的设备上恰好是错的。purpose 字段不在被
       保护的块里，读保护前后都能正确读出，是唯一可靠的判据。 */
    if (be->key_purpose(be->ctx) != MKEK_EFUSE_PURPOSE_HMAC_UP) {
        /* 块完全空闲 = 从没跑过预置仪式；否则是被别的用途占了。
           两者对现场的含义完全不同（一个去烧，一个去换块），必须分开报。 */
        return be->key_block_unused(be->ctx) ? MKEK_ERR_BLOCK_EMPTY
                                             : MKEK_ERR_WRONG_PURPOSE;
    }

    if (!be->key_read_protected(be->ctx)) {
        return MKEK_ERR_NOT_READ_PROTECTED;
    }

    if (!be->hmac_sha256(be->ctx, (const uint8_t *)MKEK_DERIVE_CONTEXT,
                         MKEK_DERIVE_CONTEXT_LEN, out)) {
        memset(out, 0, MKEK_LEN);
        return MKEK_ERR_HMAC_FAILED;
    }

    return MKEK_OK;
}

const char *mkek_status_str(mkek_status_t st) {
    switch (st) {
    case MKEK_OK:
        return "主密钥已由 eFuse 派生";
    case MKEK_ERR_BLOCK_EMPTY:
        return "eFuse 密钥块为空（尚未执行预置仪式）→ 认证器不可用";
    case MKEK_ERR_WRONG_PURPOSE:
        return "eFuse 密钥块被其它用途占用（purpose 不是 HMAC_UP）→ 认证器不可用";
    case MKEK_ERR_NOT_READ_PROTECTED:
        return "eFuse 密钥块未设读保护（根密钥可被读出）→ 认证器不可用";
    case MKEK_ERR_HMAC_FAILED:
        return "HMAC 外设运算失败 → 认证器不可用";
    case MKEK_ERR_NO_BACKEND:
        return "未注入 eFuse 后端（实现缺陷）→ 认证器不可用";
    default:
        return "未知的主密钥派生状态 → 认证器不可用";
    }
}
```

- [ ] **Step 7: 运行用例，确认全部通过**

Run:
```bash
cd /home/bolin/Projects/ESP32/components/mkek/host_test && ./run.sh
```
Expected: PASS —— 打印 `通过 17，失败 0`，退出码 0。

- [ ] **Step 8: 写 `components/mkek/CMakeLists.txt`**

此刻**只**列 `mkek_policy.c`，让组件在任务 1 结束时就是可构建的；`mkek_efuse.c` 由任务 2 加进来。

```cmake
idf_component_register(
    SRCS "mkek_policy.c"
    INCLUDE_DIRS "include"
    # priv_include 里的 mkek_policy.h 是本组件的实现细节：它暴露的是"策略 + 可注入
    # 后端"，直接调用会绕过 mkek_derive() 的设备侧后端绑定。
    PRIV_INCLUDE_DIRS "priv_include"
    # 本文件（策略层）刻意不需要任何 IDF 组件，见 mkek_policy.c 顶部说明。
    # 设备侧后端所需的 efuse / esp_hw_support 由任务 2 加进来。
)
```

- [ ] **Step 9: 确认整个工程仍然能构建**

Run:
```bash
cd /home/bolin/Projects/ESP32 && . /home/bolin/esp/esp-idf/export.sh >/dev/null && idf.py build
```
Expected: 构建成功。新组件还不被任何人引用，但 IDF 会一并编译它。

- [ ] **Step 10: 提交**

```bash
cd /home/bolin/Projects/ESP32
git add components/mkek/
git commit -m "feat(mkek): add master key derivation policy with host-side tests

策略层不包含任何 ESP-IDF 头，因此全部拒绝路径都能在主机上跑：
块为空、purpose 不符、未读保护、HMAC 失败、后端不完整。

判据刻意用 purpose 而不是块内容：esp_efuse_block_is_empty() 经过读保护
过滤，会把已正确预置的块读成全零、报成空块——即每一台做对了的设备都被
判成未预置。后端接口因而只暴露 purpose 与 read-protected，不暴露块内容。

其中一条用例专门钉住这一点：purpose 正确时策略不得去问"块内容是否为空"。
已用变异测试确认它有牙——把判定改成"先看内容再看 purpose"，只有这一条报
FAIL，其余 16 条照过。

Co-Authored-By: Claude <noreply@anthropic.com>"
```

---

### Task 2: 设备侧 eFuse 后端

交付物：`mkek_derive()` 接上真实的 eFuse 与 HMAC 外设。这是整个组件里唯一认识 ESP-IDF、也是唯一碰 eFuse 的地方——而且**只读不写**。

**Files:**
- Create: `components/mkek/mkek_efuse.c`
- Modify: `components/mkek/CMakeLists.txt`

**Interfaces:**
- Consumes: 任务 1 的 `mkek_policy()`、`mkek_backend_t`、`MKEK_EFUSE_PURPOSE_HMAC_UP`、`MKEK_DERIVE_CONTEXT_LEN`
- Produces: `mkek_status_t mkek_derive(uint8_t out[MKEK_LEN])`（任务 3 在组装点调用它）

- [ ] **Step 1: 写 `components/mkek/mkek_efuse.c`**

```c
/**
 * @file mkek_efuse.c
 * @brief 设备侧后端：把 MKEK 策略接到 ESP32-S3 的 eFuse 与 HMAC 外设上
 * @details
 * 本文件是整个 mkek 组件里唯一认识 ESP-IDF 的地方，也是唯一能碰 eFuse 的地方。
 * 策略在 mkek_policy.c 里，不依赖 IDF，因此可以在主机上跑对抗性用例。
 *
 * **本文件只读 eFuse，不写 eFuse。** 烧写是显式的主机侧仪式
 * （见 docs/mkek-provisioning.md）：不可逆的动作必须落在固件的能力范围之外。
 */

#include "esp_efuse.h"
#include "esp_hmac.h"
#include "esp_log.h"

#include "mkek/mkek.h"
#include "mkek_policy.h"

static const char *TAG = "MKEK";

/* purpose 数值在策略层重复写了一遍（为了让策略不包含 IDF 头）。
   两处必须一致，否则策略会把预置好的块判成"用途不符"。用编译期断言锁住。 */
_Static_assert(MKEK_EFUSE_PURPOSE_HMAC_UP == ESP_EFUSE_KEY_PURPOSE_HMAC_UP,
               "策略层与 ESP-IDF 的 HMAC_UP purpose 取值不一致");

/* 块号同样在两处各写了一遍（EFUSE_BLK_KEY5 与 HMAC_KEY5）。它们分属两个不同的
   枚举，靠"都是 5"这层关系对应着。锁住它，否则将来单独挪动其中一个会让固件
   对着 A 块查 purpose、却拿 B 块做 HMAC。 */
_Static_assert(HMAC_KEY5 == EFUSE_BLK_KEY5 - EFUSE_BLK_KEY0,
               "HMAC_KEY5 与 EFUSE_BLK_KEY5 不再指向同一个密钥块");

/** 本设计固定使用的 eFuse 密钥块。KEY0–KEY2 留给 Secure Boot v2 与 flash 加密。 */
#define MKEK_EFUSE_BLOCK EFUSE_BLK_KEY5

static bool be_block_unused(void *ctx) {
    (void)ctx;
    /* 用 key_block_unused 而不是 block_is_empty：后者经过读保护过滤读内容，
       会把已预置的块读成全零而谎报"空"。见 mkek_policy.h 的说明。 */
    return esp_efuse_key_block_unused(MKEK_EFUSE_BLOCK);
}

static int be_purpose(void *ctx) {
    (void)ctx;
    return (int)esp_efuse_get_key_purpose(MKEK_EFUSE_BLOCK);
}

static bool be_read_protected(void *ctx) {
    (void)ctx;
    return esp_efuse_get_key_dis_read(MKEK_EFUSE_BLOCK);
}

static bool be_hmac_sha256(void *ctx, const uint8_t *msg, size_t msg_len, uint8_t out[32]) {
    (void)ctx;
    /* upstream 模式：密钥原文留在 eFuse 里由外设自己取用，固件只拿到 HMAC 结果。
       这正是"读保护之后固件也读不回根密钥、但派生照常"得以成立的机制。 */
    esp_err_t err = esp_hmac_calculate(HMAC_KEY5, msg, msg_len, out);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hmac_calculate 失败: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

static const mkek_backend_t s_efuse_backend = {
    .key_block_unused   = be_block_unused,
    .key_purpose        = be_purpose,
    .key_read_protected = be_read_protected,
    .hmac_sha256        = be_hmac_sha256,
    .ctx                = NULL,
};

mkek_status_t mkek_derive(uint8_t out[MKEK_LEN]) {
    return mkek_policy(&s_efuse_backend, out);
}
```

- [ ] **Step 2: 更新 `components/mkek/CMakeLists.txt`**

```cmake
idf_component_register(
    SRCS "mkek_policy.c" "mkek_efuse.c"
    INCLUDE_DIRS "include"
    # priv_include 里的 mkek_policy.h 是本组件的实现细节：它暴露的是"策略 + 可注入
    # 后端"，直接调用会绕过 mkek_derive() 的设备侧后端绑定。
    PRIV_INCLUDE_DIRS "priv_include"
    # efuse：读密钥块状态（purpose、读保护位）。必须显式列出——esp_hw_support
    #   只把 efuse 作为私有依赖，不会把它传递给本组件。
    # esp_hw_support：HMAC 外设（esp_hmac_calculate，upstream 模式）
    REQUIRES efuse esp_hw_support
)
```

- [ ] **Step 3: 构建，确认编译期断言与 API 用法都对**

Run:
```bash
cd /home/bolin/Projects/ESP32 && . /home/bolin/esp/esp-idf/export.sh >/dev/null && idf.py build
```
Expected: 构建成功。若 `MKEK_EFUSE_PURPOSE_HMAC_UP` 或 `HMAC_KEY5` 的对应关系写错，这里会以编译期断言的报错停下来，而不是等到设备上才表现为"用途不符"。

- [ ] **Step 4: 确认主机用例仍然通过**

策略层没被改动，但确认一遍任务的边界是干净的。

Run:
```bash
cd /home/bolin/Projects/ESP32/components/mkek/host_test && ./run.sh
```
Expected: PASS —— `通过 17，失败 0`。

- [ ] **Step 5: 提交**

```bash
cd /home/bolin/Projects/ESP32
git add components/mkek/
git commit -m "feat(mkek): add the on-device eFuse and HMAC backend

只读 eFuse，不写：烧写是不可逆动作，刻意落在固件能力之外。

用两条编译期断言锁住两处"各写了一遍"的对应关系：策略层为了让主机测试
不包含 IDF 头而复写的 purpose 数值，以及 HMAC_KEY5 与 EFUSE_BLK_KEY5
分属两个枚举、靠"都是 5"对应的那层关系。

Co-Authored-By: Claude <noreply@anthropic.com>"
```

---

### Task 3: 组装点改由 eFuse 派生，并删除首次供给路径

交付物：设备启动时主密钥来自 eFuse；NVS 里的旧明文密钥被抹掉；`ctap2_provision_master_key()` 及其唯一调用者一并消失，不留死代码。这是唯一改到协议层所在组件（`components/ctap2/`）的任务，而且只删一个失去意义的生成函数——主密钥的**载入路径**一行不动。

**Files:**
- Modify: `main/ctap2_glue.c`（改 `glue_mkek_load`、删 `glue_mkek_save`、新增 `glue_mkek_erase_legacy`、改 `ctap2_glue_init`）
- Modify: `main/CMakeLists.txt`（REQUIRES 加 `mkek`）
- Modify: `components/ctap2/include/ctap2/ctap2_env.h`（删 `ctap2_provision_master_key` 声明，并修掉第 79 行指向它的那句注释）
- Modify: `components/ctap2/ctap2_core.c`（删 `:38` 的实现）

**Interfaces:**
- Consumes: `mkek_derive()`、`mkek_status_str()`、`MKEK_LEN`（任务 1、2）
- Produces: 无新增对外接口；`ctap2_glue_init()` 的签名与语义有一个**有意**的变化——设备未预置时它返回 `ESP_OK` 而不是 `ESP_FAIL`（理由见 Step 5 的注释）

- [ ] **Step 1: 在 `main/ctap2_glue.c` 里换掉头文件与常量**

把开头的 include 区改成（新增 `mkek/mkek.h`，其余不变）：

```c
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "ctap2/ctap2.h"
#include "ctap2/ctap2_env.h"
#include "ctap2/ctaphid.h"

#include "hal_layer/button_hal.h"

#include "mkek/mkek.h"
```

并把 NVS 键名常量那段改成（**保留** `CTAP2_NVS_KEY_MKEK`：它仍然要用来擦除旧密钥）：

```c
/** NVS 命名空间与键名。主密钥自本版本起由 eFuse 派生，这里的键只用于清除历史遗留的明文密钥。 */
#define CTAP2_NVS_NAMESPACE "ctap2"
#define CTAP2_NVS_KEY_MKEK  "mkek"

/* 两个组件各自定义了一份主密钥长度常量。锁住它们一致，否则 mkek_derive() 写满
   32 字节、而 ctap2 按另一个长度去读，会是运行期的静默越界。 */
_Static_assert(MKEK_LEN == CTAP2_MASTER_KEY_LEN,
               "MKEK_LEN 与 CTAP2_MASTER_KEY_LEN 不一致");
```

- [ ] **Step 2: 用 `mkek_derive()` 重写 `glue_mkek_load()`，并删掉 `glue_mkek_save()`**

把 `main/ctap2_glue.c` 中 `glue_mkek_load()` 与 `glue_mkek_save()` **整体**替换为下面两个函数（`glue_mkek_save` 删除，不留）：

```c
/**
 * @brief 取得设备主密钥（由 eFuse 派生）
 *
 * @details
 * 传入参数：
 *   - out: [out] 32 字节输出缓冲
 * 做哪些处理：调用 mkek_derive()。派生失败时清零输出并返回 false。
 * @note 刻意不在这里打日志：本函数每次 MakeCredential / GetAssertion 都会被调用，
 *       在这里打印会把日志刷屏。设备是否预置好，由 ctap2_glue_init() 在启动时
 *       打印一次。返回 false 时 ctap2 会以 CTAP2_ERR_PROCESSING 拒绝请求。
 * 返回哪些值：
 *   - true: 成功取得 32 字节主密钥
 *   - false: 设备未正确预置（块为空 / purpose 不符 / 未读保护）或 HMAC 失败
 */
static bool glue_mkek_load(uint8_t out[CTAP2_MASTER_KEY_LEN]) {
    if (mkek_derive(out) != MKEK_OK) {
        memset(out, 0, CTAP2_MASTER_KEY_LEN);
        return false;
    }
    return true;
}

/**
 * @brief 清除历史遗留在 NVS 中的明文主密钥
 *
 * @details
 * 传入参数：无
 * 做哪些处理：打开命名空间，无条件尝试擦除 "mkek" 键并提交。
 * 返回哪些值：无
 * @note 这一步不能漏。旧明文密钥若继续躺在 flash 里，加固就是假的——而且它
 *       正好可以用来伪造那批由它签发的旧凭据。"拒绝服务"并不能让已经泄露的
 *       密钥变安全，所以本函数在 eFuse 是否预置之前就被调用。
 *       幂等：键不存在时什么也不做，成本可忽略，因此每次启动都跑。
 */
static void glue_mkek_erase_legacy(void) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(CTAP2_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGD(TAG, "NVS 命名空间尚未建立，无历史明文密钥可清除");
        return;
    } else if (err != ESP_OK) {
        ESP_LOGE(TAG, "无法打开 NVS 命名空间以清除历史明文主密钥: %s —— flash 中可能仍留有明文主密钥",
                 esp_err_to_name(err));
        return;
    }

    err = nvs_erase_key(h, CTAP2_NVS_KEY_MKEK);
    if (err == ESP_OK) {
        err = nvs_commit(h);
        if (err == ESP_OK) {
            ESP_LOGW(TAG, "已清除 NVS 中的历史明文主密钥");
        } else {
            ESP_LOGE(TAG, "清除历史明文主密钥失败: %s —— flash 中可能仍留有明文主密钥",
                     esp_err_to_name(err));
        }
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        /* 本设备本来就没有明文密钥（新设备，或此前已清除过）。 */
    } else {
        ESP_LOGE(TAG, "清除历史明文主密钥失败: %s —— flash 中可能仍留有明文主密钥",
                 esp_err_to_name(err));
    }
    nvs_close(h);
}
```

- [ ] **Step 3: 重写 `ctap2_glue_init()`**

替换整个函数：

```c
/**
 * @brief 初始化 CTAP2 子系统并将其接到本板环境
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 初始化 NVS（必要时擦除并重建）
 *   2. 清除历史遗留在 NVS 中的明文主密钥
 *   3. 初始化 CTAP2 的密码学子系统
 *   4. 注入用户到场与主密钥载入两个回调
 *   5. 试派生一次主密钥，把结论打进启动日志
 * 返回哪些值：
 *   - ESP_OK: 接线完成。注意：**设备未预置时也返回 ESP_OK**（理由见下）
 *   - ESP_FAIL: NVS 或密码学初始化失败
 *
 * @note 未预置为什么不算失败：那不是接线坏了，是"设备尚未完成预置"这一种可诊断
 *       的运行状态。返回 ESP_FAIL 会让调用方以为环境有问题而去查接线，而实际上
 *       接线是好的、缺的是那枚 eFuse 密钥。此时认证器会拒绝签发凭据与签名
 *       （由 glue_mkek_load 返回 false 实现），但 GetInfo 仍然应答，好让主机看得见
 *       设备存在、也让失败可被诊断。
 */
esp_err_t ctap2_glue_init(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* 说清楚会丢什么。此前这里只写"需要重建"，而紧接着的失败会被另一句
           "首次启动：生成新的主密钥"解释掉——那句话在撒谎：真实发生的是本设备
           此前签发的每一个 passkey 全部失效。现在主密钥来自 eFuse，NVS 重建不再
           影响凭据有效性，但这条日志仍然要说清楚，否则下次换成别的东西存 NVS 时
           又会踩同一个坑。 */
        ESP_LOGW(TAG, "NVS 分区需要重建(%s)，其中保存的内容将被清空",
                 esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 初始化失败: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }

    /* 放在 eFuse 判定之前：明文密钥留着就还能用，拒绝服务并不能让它变安全。 */
    glue_mkek_erase_legacy();

    if (!ctap2_init()) {
        ESP_LOGE(TAG, "CTAP2 密码学初始化失败");
        return ESP_FAIL;
    }

    ctap2_set_user_presence_handler(glue_user_presence);
    ctap2_set_master_key_loader(glue_mkek_load);

    /* 启动时试派生一次并打印结论：让"设备没预置好"在第一条日志里就看得见，
       而不是等浏览器报"操作失败"再回头翻日志。 */
    uint8_t mkek[MKEK_LEN];
    mkek_status_t st = mkek_derive(mkek);
    memset(mkek, 0, sizeof(mkek));

    if (st != MKEK_OK) {
        ESP_LOGE(TAG, "%s", mkek_status_str(st));
        ESP_LOGE(TAG, "GetInfo 仍会应答（让主机看得见设备存在），"
                      "但 MakeCredential / GetAssertion 一律拒绝");
        return ESP_OK;
    }

    ESP_LOGI(TAG, "%s", mkek_status_str(st));
    ESP_LOGI(TAG, "CTAP2 已接入本板环境（用户到场=BOOT 键，主密钥=eFuse 派生）");
    return ESP_OK;
}
```

- [ ] **Step 4: 删除 `ctap2_provision_master_key()`**

`components/ctap2/include/ctap2/ctap2_env.h`：

1. 删掉第 79 行那句指向它的注释。把 `ctap2_mkek_load_fn` 的 Doxygen 返回说明改成：

```c
 * 返回哪些值：
 *   - true: 成功读出 32 字节
 *   - false: 主密钥不可用（设备未完成预置，或读取失败）。
 *            返回 false 时上层会以 CTAP2_ERR_PROCESSING 拒绝请求。
```

2. 删掉整个 `ctap2_provision_master_key` 的声明块（连同它的 Doxygen 注释），即从 `/**\n * @brief 生成一枚新的设备主密钥` 到 `bool ctap2_provision_master_key(uint8_t out[CTAP2_MASTER_KEY_LEN]);` 为止。

`components/ctap2/ctap2_core.c`：删掉这三行

```c
bool ctap2_provision_master_key(uint8_t out[CTAP2_MASTER_KEY_LEN]) {
    return ctap2_random_bytes(out, CTAP2_MASTER_KEY_LEN);
}
```

- [ ] **Step 5: 给 `main/CMakeLists.txt` 的 REQUIRES 加上 `mkek`**

```cmake
idf_component_register(
    SRCS "main.cpp" "ctap2_serial_debug.c" "ctap2_glue.c" "ctap2_usb_glue.c"
    INCLUDE_DIRS "."
    REQUIRES board hal_layer event_bus services app_framework apps ctap2 mkek nvs_flash
)
```

- [ ] **Step 6: 确认没有残留引用**

Run:
```bash
cd /home/bolin/Projects/ESP32 && grep -rn "ctap2_provision_master_key\|glue_mkek_save" --include='*.c' --include='*.h' --include='*.cpp' .
```
Expected: 无输出，退出码 1。有任何一行都是漏改。

- [ ] **Step 7: 构建**

Run:
```bash
cd /home/bolin/Projects/ESP32 && . /home/bolin/esp/esp-idf/export.sh >/dev/null && idf.py build
```
Expected: 构建成功。

- [ ] **Step 8: 在未烧 eFuse 的板子上刷入，验证拒绝行为（对应 Review Focus 第 1 条）**

**这一步刻意排在烧 eFuse 之前**：它同时验证了"未预置即拒绝"这条策略，而且**不用任何不可逆操作就能验证**。若这一步就是通过的，说明策略是对的，烧 eFuse 才有意义。

分两遍做，因为两种构建的观测手段完全不同。

**8a. 串口模式（默认配置）——直接看日志**

```bash
cd /home/bolin/Projects/ESP32
. /home/bolin/esp/esp-idf/export.sh
idf.py -p /dev/ttyACM0 flash monitor
```

Expected: 启动日志中出现

```
E (xxxx) MKEK: eFuse 密钥块为空（尚未执行预置仪式）→ 认证器不可用
E (xxxx) CTAP2_GLUE: GetInfo 仍会应答（让主机看得见设备存在），但 MakeCredential / GetAssertion 一律拒绝
```

且**不出现**任何形如"首次启动：生成新的主密钥"的日志。

串口模式没有任何 CTAPHID，所以这一遍只验证日志与拒绝行为。

**8b. USB HID 模式——验证 `GetInfo` 仍然应答**

```bash
cd /home/bolin/Projects/ESP32
. /home/bolin/esp/esp-idf/export.sh
idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hid" -p /dev/ttyACM0 flash
```

**注意：HID 模式下没有串口控制台**（USB PHY 被 TinyUSB 占用，而 UART0 没有接适配器），
所以**不要**用 `idf.py monitor` 去看日志——那样只会看到一片空白，很容易被误判成"设备没启动"。
日志要从另外两条通道取，先试第一条：

```bash
cd /home/bolin/Projects/ESP32
. /home/bolin/esp/esp-idf/export.sh
python components/ctap2/host_test/ctaphid_client.py --log
```
Expected: 打印出与 8a 相同的两行拒日志。

若 USB 没能枚举、上面这条取不到日志，退到第二条通道（不需要设备能工作）：先把设备打到
ROM 下载模式（长按 PWR 6 秒关机 → 按住 BOOT → 点按 PWR 开机 → 松 BOOT），然后

```bash
tools/read-ctaplog.sh /dev/ttyACM0
```

然后确认 `GetInfo` 仍然应答（**用 ESP-IDF 的 Python 环境**，`fido2` 装在那里，系统 `python3` 里没有）：

```bash
cd /home/bolin/Projects/ESP32
. /home/bolin/esp/esp-idf/export.sh
python -c "
from fido2.hid import CtapHidDevice
from fido2.ctap2 import Ctap2
dev = next(CtapHidDevice.list_devices())
info = Ctap2(dev).info
print('GetInfo OK:', info.versions, info.aaguid.hex())
"
```
Expected: 打印出 `GetInfo OK: ['FIDO_2_0', ...] 455350332d5333506173736b65792100`。
不是抛 `ValueError: No usable device found` —— 那说明设备根本没被认成认证器，是另一个问题。

- [ ] **Step 9: 确认历史明文密钥已被清除（对应 Review Focus 第 3 条）**

Run（把 nvs 分区从 flash 里读出来，用 IDF 自带的工具列键）：
```bash
cd /home/bolin/Projects/ESP32
. /home/bolin/esp/esp-idf/export.sh >/dev/null
python -m esptool --chip esp32s3 -p /dev/ttyACM0 read_flash 0x9000 0x6000 /tmp/nvs_dump.bin
python "$IDF_PATH/components/nvs_flash/nvs_partition_tool/nvs_tool.py" /tmp/nvs_dump.bin
rm -f /tmp/nvs_dump.bin
```
Expected: 键列表里**没有** `ctap2` 命名空间下的 `mkek` 条目。

如果这一步的偏移量不对（分区表可能不同），先用 `idf.py partition-table` 确认 `nvs` 分区的偏移与长度，再重跑。

**不要**用"固件日志说它擦过了"来代替这一步——那正是本仓库反复踩到的"设备自证"。必须从 flash 镜像上直接看。

- [ ] **Step 10: 提交**

```bash
cd /home/bolin/Projects/ESP32
git add main/ctap2_glue.c main/CMakeLists.txt components/ctap2/include/ctap2/ctap2_env.h components/ctap2/ctap2_core.c
git commit -m "feat(mkek): derive the master key from eFuse, erase the legacy plaintext key

组装点换掉载入实现即可——ctap2 组件的回调签名与注入方式不变，协议层两处
载入点一行未动。这正是 ctap2_env.h 那句自我约束（"不认识 NVS，也不认识
GPIO"）换来的。

清除 NVS 中历史明文密钥这一步不能漏：密钥留着就还能用，而它正好能伪造
那批由它签发的旧凭据——"拒绝服务"并不能让已经泄露的密钥变安全。所以它在
eFuse 判定之前执行，且每次启动都跑（幂等）。

顺带删掉 ctap2_provision_master_key()：主密钥从此永远由 eFuse 派生，不再
有"随机生成一枚"这回事。已核实其唯一调用者就是这里要删的首次供给分支。
留在那里"以备将来"，就是本仓库刚在显示那一路拆掉的那类东西。

设备未预置时返回 ESP_OK 而不是 ESP_FAIL：那不是接线坏了，是一种可诊断的
运行状态，GetInfo 仍须应答，好让主机看得见设备存在。

Co-Authored-By: Claude <noreply@anthropic.com>"
```

---

### Task 4: 预置仪式文档与顺序验收手册

交付物：一份被人（不是被固件）执行的预置手册，以及本设计的完整验收流程。从这一步起，仓库里有唯一一处写明了"这枚 eFuse 到底怎么烧"。

**Files:**
- Create: `docs/mkek-provisioning.md`

**Interfaces:**
- Consumes: 任务 1–3 的全部产物
- Produces: 无代码接口

- [ ] **Step 1: 写 `docs/mkek-provisioning.md`**

````markdown
# 设备主密钥（MKEK）预置仪式

本文件描述如何为一台 ESP32-S3-Touch-AMOLED-1.8 烧入主密钥所需的 eFuse 密钥块。

**这几条命令一经执行就不可撤销。** 请先通读全文，再按顺序执行。

设计依据见 `docs/superpowers/specs/2026-10-03-mkek-hardening-design.md`。

---

## 1. 这是在做什么

固件不保存主密钥，而是每次请求时由 eFuse 中一枚 256 位密钥派生：

```
MKEK = HMAC-SHA256(eFuse BLOCK_KEY5, "ctap2-mkek-v1")
```

密钥块设 `HMAC_UP` 用途并加**读保护**。读保护生效后，**连本设备固件也读不回那 32 字节**——
只有 HMAC 外设能拿它做运算。所以 flash 里没有任何秘密，读走 flash 得不到伪造凭据的能力。

固件只读 eFuse，不写。烧写必须由人在这台主机上显式执行——不可逆的动作刻意落在固件的能力范围之外。

## 2. 前置条件

```bash
. /home/bolin/esp/esp-idf/export.sh
ESPEFUSE="$IDF_PATH/components/esptool_py/esptool/espefuse.py"
PORT=/dev/ttyACM0
```

先确认固件已经**在未烧 eFuse 的状态下刷过并验证过拒绝行为**（见实现计划任务 3 第 8 步）。
顺序不能颠倒：先证明它会拒绝，再烧。烧完就再也回不到"未预置"状态了。

## 3. 仪式

### 3.1 记录当前状态

```bash
python "$ESPEFUSE" --chip esp32s3 -p $PORT summary > efuse-before-$(date +%Y%m%d-%H%M%S).txt
```

存档。事后要能证明烧之前这块是什么样。

### 3.2 确认 BLOCK_KEY5 空闲

```bash
python "$ESPEFUSE" --chip esp32s3 -p $PORT summary | grep -i "BLOCK_KEY5\|KEY_PURPOSE_5"
```

期望：该块内容全零，`KEY_PURPOSE_5` 为 `USER`。
若已被占用，**停下来**——不要覆盖，本设计固定用 KEY5 是为了给 Secure Boot v2 与 flash 加密留出 KEY0–KEY2。

### 3.3 生成密钥

`espefuse burn_key` 只接受文件路径（不支持管道），所以密钥必须先落盘：

```bash
umask 077
openssl rand 32 > /tmp/mkek-key.bin
```

### 3.4 烧写

```bash
python "$ESPEFUSE" --chip esp32s3 -p $PORT burn_key BLOCK_KEY5 /tmp/mkek-key.bin HMAC_UP
```

`burn_key` **默认同时加读保护与写保护**（关掉要显式写 `--no-read-protect` / `--no-write-protect`）。
两个保护位都必须保留默认值，不要关掉任何一个：

- 关掉读保护 → 根密钥可被固件读出，与本设计的前提直接冲突，固件会拒绝工作。
- 关掉写保护 → 密钥块可被覆写。

命令会要求确认，会打印 `This is an irreversible operation.` 之后等待输入。看清块号与用途再确认。

### 3.5 销毁宿主机上的密钥副本

```bash
shred -u /tmp/mkek-key.bin
```

确认 `/tmp/mkek-key.bin` 已不存在。

### 3.6 复核

```bash
python "$ESPEFUSE" --chip esp32s3 -p $PORT summary | grep -i "BLOCK_KEY5\|KEY_PURPOSE_5\|RD_DIS\|WR_DIS"
```

期望：
- `KEY_PURPOSE_5` = `HMAC_UP`
- `BLOCK_KEY5` 的读保护位已置（通常显示为 `RD_DIS: 1` 或该块的 `read_protection` 为 enabled）
- 该块的写保护位已置

再断电重上电（**不是**重新刷写），观察启动日志。

## 4. 验收

### 4.1 正常工作

固件要用 **USB HID 模式**构建（CTAPHID 与浏览器都需要它）：

```bash
. /home/bolin/esp/esp-idf/export.sh
idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hid" -p $PORT flash
```

**HID 模式下没有串口控制台**——不要用 `idf.py monitor`，那样只会看到空白。断电重上电后，
用下面任一条通道取启动日志：

```bash
python components/ctap2/host_test/ctaphid_client.py --log     # USB 能枚举时
tools/read-ctaplog.sh $PORT                                    # 需要 ROM 下载模式
```

应出现：

```
I (xxxx) MKEK: 主密钥已由 eFuse 派生
I (xxxx) CTAP2_GLUE: CTAP2 已接入本板环境（用户到场=BOOT 键，主密钥=eFuse 派生）
```

然后在 webauthn.io 上注册 + 登录。
**注意**：切换到派生式之后 MKEK 变了，此前注册的凭据**全部失效**（浏览器会显示为认不出的凭据），需要重新注册。这是预期行为，不是缺陷。

### 4.2 决定性验收：全片擦除后仍能登录

1. 擦掉整片 flash（NVS、分区表、固件全没了）：
   ```bash
   python -m esptool --chip esp32s3 -p $PORT erase_flash
   ```
2. 重新刷入固件（**同样要带 HID 配置**）：
   ```bash
   idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hid" -p $PORT flash
   ```
3. 用**同一枚凭据**在 webauthn.io 上登录。

必须成功。这一条同时证明两件事：主密钥确实来自 eFuse；flash 里确实不存在任何决定主密钥的秘密。
**这是本设计要的那一条**，其余验收都是它的辅助。

### 4.3 反向验收：改常量必须改变主密钥

不做这一步的话，4.2 有个漏洞：如果代码其实一直用着某个残留在 flash 里的旧值，4.2 也会通过。

1. 改一个字节：把 `components/mkek/priv_include/mkek_policy.h` 里的
   `#define MKEK_DERIVE_CONTEXT "ctap2-mkek-v1"` 改成 `"ctap2-mkek-v2"`。
   只改这一个字符，`MKEK_DERIVE_CONTEXT_LEN` 保持 13（新串同样 13 字节，
   所以编译期断言仍然成立，改动是静默生效的——这正是它危险的地方）。
2. 重刷（带 HID 配置：`idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.hid" -p $PORT flash`），
   用同一枚凭据登录，**必须失败**。
3. 改回 `"ctap2-mkek-v1"`，重刷，确认登录恢复。

顺带确认宿主侧用例仍然通过（它锁住了上下文的内容与长度）：
```bash
cd components/mkek/host_test && ./run.sh
```
第 2 步改动后这条用例**应当失败**，改回后应当恢复——这也是一条便宜的交叉印证。

### 4.4 确认 flash 中无明文密钥

见实现计划任务 3 第 9 步。该步骤在本仪式完成后应再跑一次。

## 5. 残余风险（必读）

### 5.1 能写 flash 的攻击者可以取走 MKEK

**eFuse 保护的是「密钥不被读出」，不是「密钥不被使用」。** HMAC 外设对任何在这颗芯片上
运行的固件都是开放的。能写 flash 的攻击者可以刷入自己的固件，在其中调用 `esp_hmac_calculate()`
把派生出的 MKEK 通过 USB 直接吐出来。

本设计针对的威胁模型是**防物理读取**（拆下 flash 读、或用 `esptool read_flash`），在这个模型下是达标的。
但同一个能拿到板子的人通常也能写 flash，所以这条必须摆在明面上。

要堵死它需要 **Secure Boot**（只运行签名固件）。那是叠加的，不改变本设计；它自身也不可逆，
因此没有顺手带进来。要加则单独设计。

### 5.2 密钥无法备份，损坏即永久失效

读保护之后连我们自己也读不回那 32 字节，因此无法备份。该块若损坏，全部凭据将永久不可用。

### 5.3 本设计不防「拿到设备后直接使用它」

本设备没有 PIN，用户到场仅靠 BOOT 键。因此拿到设备的人可以为任意已注册站点完成签名。
PIN / 生物识别是另一个子系统，不在本次范围内。
````

- [ ] **Step 2: 在 README 里指一下这份文档**

`README.md` 目前没有提到主密钥。找到硬件/架构说明所在的位置，在其后追加一节：

```markdown
## 设备主密钥（MKEK）

主密钥不落盘，由 eFuse 中一枚读保护的密钥块派生：

```
MKEK = HMAC-SHA256(eFuse BLOCK_KEY5, "ctap2-mkek-v1")
```

**未完成预置的设备会拒绝签发凭据与签名**（`GetInfo` 仍会应答，便于诊断）。
预置仪式与验收流程见 [`docs/mkek-provisioning.md`](docs/mkek-provisioning.md)，
设计依据见 [`docs/superpowers/specs/2026-10-03-mkek-hardening-design.md`](docs/superpowers/specs/2026-10-03-mkek-hardening-design.md)。
```

- [ ] **Step 3: 通读一遍，确认没有占位符**

Run:
```bash
cd /home/bolin/Projects/ESP32 && grep -n "TBD\|TODO\|待定\|???\|以后再定" docs/mkek-provisioning.md
```
Expected: 无输出，退出码 1。

- [ ] **Step 4: 提交**

```bash
cd /home/bolin/Projects/ESP32
git add docs/mkek-provisioning.md README.md
git commit -m "docs(mkek): add the provisioning ceremony and acceptance runbook

烧写不可逆，所以仪式写成给人和给主机执行的显式步骤，固件里不存在任何
能烧 eFuse 的代码路径。验收的关键顺序是先刷固件证明它拒绝（不用任何
不可逆操作就能验证策略），再烧。

验收里两条是重点：erase_flash 全片擦除后同一凭据仍能登录（同时证明 MKEK
来自 eFuse、flash 里不存在决定它的秘密）；改一个字节的派生常量必须导致
登录失败（否则前者可能被"一直在用残留旧值"蒙混过去）。

Co-Authored-By: Claude <noreply@anthropic.com>"
```

---

## 待人工执行的两件事

这两件事本计划**不做**，因为它们不可逆、且需要物理接触设备。任务 3 Step 8 通过之后、任务 4 完成之后，由人决定何时执行：

1. **执行预置仪式**（`docs/mkek-provisioning.md` 第 3 节）——烧写 eFuse。
2. **跑完验收 4.2 / 4.3 / 4.4**——决定性验收、反向验收、确认 flash 中无明文密钥。

烧写之前，先完成"未烧 eFuse 的板子上刷入并确认拒绝"这一步。它不用任何不可逆操作就能验证策略是对的。
