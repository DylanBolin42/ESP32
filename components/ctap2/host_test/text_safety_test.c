/**
 * @file text_safety_test.c
 * @brief rpId 字符集校验与显示净化的宿主对抗性用例
 *
 * @details
 * 对应设计文档第 7.3 节的「双保险」与第 8.2 节验收项 A。
 * 这些用例必须在宿主机上跑：输入是**攻击者可以构造的**，
 * 上板手点既覆盖不全，也没法复现。
 *
 * 每条用例都写清"为什么期望这个结果"，而不是只断言一个布尔值——
 * 将来有人想放宽策略时，得先读懂这里防的是什么。
 */

#include <stdio.h>
#include <string.h>

#include "ctap2/ctap2_text.h"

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

/** @brief 把一段字节净化到固定缓冲，返回是否与期望串一致 */
static bool sanitize_equals(const uint8_t *src, size_t len, size_t cap,
                            const char *expect, bool expect_truncated) {
    char out[128];
    bool truncated = !expect_truncated;   /* 先反向填，验证函数确实会写这个标志 */
    memset(out, 0xAA, sizeof(out));
    ctap2_display_sanitize(src, len, out, cap, &truncated);
    return strcmp(out, expect) == 0 && truncated == expect_truncated;
}

int main(void) {
    /* ===================================================================== */
    /*  第一道防线：协议层只接受 LDH 字符集                                     */
    /* ===================================================================== */
    printf("[用例] 合法 rpId 必须通过\n");
    check("普通域名 webauthn.io",
          ctap2_rp_id_is_ldh((const uint8_t *)"webauthn.io", 11));
    check("多级域名 login.microsoftonline.com",
          ctap2_rp_id_is_ldh((const uint8_t *)"login.microsoftonline.com", 25));
    check("大写字母 EXAMPLE.COM",
          ctap2_rp_id_is_ldh((const uint8_t *)"EXAMPLE.COM", 11));
    check("连字符与数字 a1-b2.test",
          ctap2_rp_id_is_ldh((const uint8_t *)"a1-b2.test", 10));
    check("IDN 的 ASCII 形式 xn--fiqs8s.cn",
          ctap2_rp_id_is_ldh((const uint8_t *)"xn--fiqs8s.cn", 13));
    check("单字符 a", ctap2_rp_id_is_ldh((const uint8_t *)"a", 1));

    printf("[用例] 攻击形状必须被拒绝\n");
    /* NUL 夹带：C 字符串渲染只看到 evil.com，实际签名的是整串。
       若不拒绝，屏上显示的与实际签的就不是同一个东西。 */
    check("NUL 夹带 evil.com\\x00github.com",
          !ctap2_rp_id_is_ldh((const uint8_t *)"evil.com\x00github.com", 19));
    /* U+202E RIGHT-TO-LEFT OVERRIDE：在支持双向文本的渲染器里，显示的字符顺序
       与字节顺序相反，用户读到的域名是反的。 */
    check("bidi 控制符 U+202E",
          !ctap2_rp_id_is_ldh((const uint8_t *)"evil.com\xE2\x80\xAE", 11));
    check("非 ASCII（中文）",
          !ctap2_rp_id_is_ldh((const uint8_t *)"\xE4\xB8\xAD\xE6\x96\x87.com", 10));
    check("下划线 web_authn.io（LDH 之外的常见误写）",
          !ctap2_rp_id_is_ldh((const uint8_t *)"web_authn.io", 12));
    check("空格 webauthn .io",
          !ctap2_rp_id_is_ldh((const uint8_t *)"webauthn .io", 12));
    check("带端口 webauthn.io:443",
          !ctap2_rp_id_is_ldh((const uint8_t *)"webauthn.io:443", 15));
    check("控制字符开头 \\x01evil.com",
          !ctap2_rp_id_is_ldh((const uint8_t *)"\x01evil.com", 10));
    check("斜杠 evil.com/path",
          !ctap2_rp_id_is_ldh((const uint8_t *)"evil.com/path", 13));

    printf("[用例] 边界：空值与纯字符集语义\n");
    check("空串被拒绝（没有 rpId 无法判断去向）",
          !ctap2_rp_id_is_ldh((const uint8_t *)"", 0));
    check("NULL 被拒绝", !ctap2_rp_id_is_ldh(NULL, 0));
    /* 下面两条说明本函数只做字符集检查，不做域名语义检查：
       "-" 与 ".." 都是合法的 LDH 字节序列，虽然都不是可解析的域名。
       这是有意的取舍——规范外的额外拒绝每多一条，就多一种合法站点注册不上。 */
    check("仅字符集：\"-\" 通过（非域名语义校验）",
          ctap2_rp_id_is_ldh((const uint8_t *)"-", 1));
    check("仅含点 \"..\" 通过（非域名语义校验）",
          ctap2_rp_id_is_ldh((const uint8_t *)"..", 2));

    /* ===================================================================== */
    /*  第二道防线：显示净化（即使第一道被放宽，也不该静默骗人）                 */
    /* ===================================================================== */
    printf("[用例] 可打印 ASCII 原样保留\n");
    check("普通域名原样", sanitize_equals((const uint8_t *)"webauthn.io", 11, 64,
                                          "webauthn.io", false));
    check("空串得到空串", sanitize_equals((const uint8_t *)"", 0, 64, "", false));
    check("NULL 源得到空串", sanitize_equals(NULL, 0, 64, "", false));
    check("仅含点 \"....\" 原样",
          sanitize_equals((const uint8_t *)"....", 4, 64, "....", false));

    printf("[用例] 危险字节必须变成看得见的问号，不能静默丢弃\n");
    /* 若把 \x00 当字符串终止符处理，显示会是 "evil.com"，看不出后半截还在。 */
    check("NUL 夹带显示为 evil.com?github.com",
          sanitize_equals((const uint8_t *)"evil.com\x00github.com", 19, 64,
                          "evil.com?github.com", false));
    check("bidi U+202E 三个字节显示为三个问号",
          sanitize_equals((const uint8_t *)"evil.com\xE2\x80\xAE", 11, 64,
                          "evil.com???", false));
    check("中文字节显示为问号",
          sanitize_equals((const uint8_t *)"\xE4\xB8\xAD\xE6\x96\x87", 6, 64,
                          "??????", false));
    check("换行与制表符显示为问号",
          sanitize_equals((const uint8_t *)"a\nb\tc", 5, 64, "a?b?c", false));

    printf("[用例] 可打印边界 0x1F / 0x20 / 0x7E / 0x7F\n");
    check("0x1F 是控制字符 → '?'",
          sanitize_equals((const uint8_t *)(const void *)"\x1F", 1, 64, "?", false));
    check("0x20 空格原样",
          sanitize_equals((const uint8_t *)(const void *)"\x20", 1, 64, " ", false));
    check("0x7E '~' 原样",
          sanitize_equals((const uint8_t *)(const void *)"\x7E", 1, 64, "~", false));
    check("0x7F DEL 是控制字符 → '?'",
          sanitize_equals((const uint8_t *)(const void *)"\x7F", 1, 64, "?", false));

    printf("[用例] 截断必须被标记出来\n");
    {
        /* 200 字节的 a 塞进 16 字节缓冲：只能写 15 个字符加 NUL，
           并且必须报告截断——界面据此加省略号，不能让用户以为看到的是全名。 */
        uint8_t long_src[200];
        memset(long_src, 'a', sizeof(long_src));
        char out[16];
        bool truncated = false;
        ctap2_display_sanitize(long_src, sizeof(long_src), out, sizeof(out), &truncated);
        check("超长串被截到 cap-1 且 truncated=true",
              strlen(out) == 15 && truncated);
    }
    {
        /* 恰好装满：len == cap-1 时不应报告截断 */
        char out[8];
        bool truncated = true;
        ctap2_display_sanitize((const uint8_t *)"1234567", 7, out, sizeof(out), &truncated);
        check("恰好填满缓冲不报告截断",
              strcmp(out, "1234567") == 0 && !truncated);
    }
    {
        char out[8];
        bool truncated = false;
        ctap2_display_sanitize((const uint8_t *)"12345678", 8, out, sizeof(out), &truncated);
        check("多一个字节即报告截断",
              strcmp(out, "1234567") == 0 && truncated);
    }
    {
        /* cap == 1 只能写下 NUL */
        char out[1] = {0x55};
        bool truncated = false;
        ctap2_display_sanitize((const uint8_t *)"abc", 3, out, sizeof(out), &truncated);
        check("cap=1 只写 NUL 且报告截断", out[0] == '\0' && truncated);
    }
    {
        /* cap == 0：一个字节都不该写 */
        char out[1] = {0x55};
        bool truncated = false;
        ctap2_display_sanitize((const uint8_t *)"abc", 3, out, 0, &truncated);
        check("cap=0 不写任何字节且不声称未截断", out[0] == 0x55 && truncated);
    }

    /* ===================================================================== */
    /*  两道防线合起来：同一条攻击串，第一道拒绝，第二道兜底                      */
    /* ===================================================================== */
    printf("[用例] 双保险协同\n");
    {
        const uint8_t attack[] = "evil.com\x00github.com";
        const size_t attack_len = 19;
        check("攻击串在协议层被拒绝（根本到不了界面）",
              !ctap2_rp_id_is_ldh(attack, attack_len));
        check("即使到了界面，显示也与字节一致（'?' 让差异可见）",
              sanitize_equals(attack, attack_len, 64, "evil.com?github.com", false));
    }

    printf("通过 %d，失败 %d\n", s_pass, s_fail);
    return s_fail == 0 ? 0 : 1;
}
