/**
 * @file cbor_host_test.c
 * @brief 宿主侧 CBOR 编解码交叉验证工具（与 Python 的 cbor2 对拍）
 * @details
 * cbor_min.c 是整条 FIDO2 链路的地基：它错了，后面全是错的，而且错误会以
 * “浏览器只说一句操作失败”的形式表现出来，极难定位。因此在上板之前先把它
 * 拿到宿主机上跑，用独立的实现（Python cbor2）做对拍。
 *
 * 用法：
 *   cbor_host_test enc <用例名>   编码该用例，输出十六进制
 *   cbor_host_test dec <十六进制> 解码并输出规范化文本形式
 *   cbor_host_test neg <十六进制> 尝试完整解析，输出 OK 或 REJECT
 *
 * 规范化文本形式（供 Python 侧比对）：
 *   无符号整数 u<十进制>
 *   负整数     n<十进制>       （实际值，如 -1）
 *   字节串     b<十六进制>e
 *   文本串     t<UTF-8>e
 *   布尔       T / F
 *   null       Z
 *   数组       [ 元素... ]
 *   映射       { 键 值 键 值... }
 */

#include "ctap2/cbor_min.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================= */
/*                              十六进制辅助                                 */
/* ========================================================================= */

static int hex_nib(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/**
 * @brief 将十六进制字符串解码为字节数组
 * 返回解码出的字节数；输入非法或超出容量时返回 (size_t)-1。
 */
static size_t unhex(const char *s, uint8_t *out, size_t cap) {
    size_t n = 0;
    while (s[0] != '\0' && s[1] != '\0') {
        int hi = hex_nib((unsigned char)s[0]);
        int lo = hex_nib((unsigned char)s[1]);
        if (hi < 0 || lo < 0 || n >= cap) {
            return (size_t)-1;
        }
        out[n++] = (uint8_t)((hi << 4) | lo);
        s += 2;
    }
    return (s[0] == '\0') ? n : (size_t)-1;
}

static void print_hex(const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        printf("%02x", p[i]);
    }
}

/* ========================================================================= */
/*                                 编码用例                                  */
/* ========================================================================= */

/** authenticatorGetInfo 响应的形状：整数键、数组、嵌套映射 */
static void case_getinfo(cbor_enc_t *e) {
    static const uint8_t aaguid[16] = {
        0x45, 0x53, 0x50, 0x33, 0x2d, 0x53, 0x33, 0x50,
        0x61, 0x73, 0x73, 0x6b, 0x65, 0x79, 0x21, 0x00
    };

    cbor_enc_map_begin(e);

    cbor_enc_uint(e, 1);
    cbor_enc_array_begin(e);
    cbor_enc_tstr(e, "FIDO_2_0");
    cbor_enc_tstr(e, "U2F_V2");
    cbor_enc_array_end(e);

    cbor_enc_uint(e, 3);
    cbor_enc_bstr(e, aaguid, sizeof(aaguid));

    cbor_enc_uint(e, 4);
    /* 选项映射用文本键。规范序（RFC 7049 §3.9）先比长度再比字节：
       "rk"/"up"/"uv" 同为 2 字节，字节序 rk < up < uv，故此处即为规范序。 */
    cbor_enc_map_begin(e);
    cbor_enc_tstr(e, "rk"); cbor_enc_bool(e, false);
    cbor_enc_tstr(e, "up"); cbor_enc_bool(e, true);
    cbor_enc_tstr(e, "uv"); cbor_enc_bool(e, false);
    cbor_enc_map_end(e);

    cbor_enc_map_end(e);
}

/** COSE 公钥的形状：整数键，含负键，最易暴露键序校验的边界 */
static void case_cose(cbor_enc_t *e) {
    uint8_t x[32];
    uint8_t y[32];
    for (size_t i = 0; i < 32; i++) {
        x[i] = (uint8_t)(0xA0 + i);
        y[i] = (uint8_t)(0x50 + i);
    }

    cbor_enc_map_begin(e);
    cbor_enc_int(e, 1);  cbor_enc_int(e, 2);   /* kty: EC2   */
    cbor_enc_int(e, 3);  cbor_enc_int(e, -7);  /* alg: ES256 */
    cbor_enc_int(e, -1); cbor_enc_int(e, 1);   /* crv: P-256 */
    cbor_enc_int(e, -2); cbor_enc_bstr(e, x, sizeof(x));
    cbor_enc_int(e, -3); cbor_enc_bstr(e, y, sizeof(y));
    cbor_enc_map_end(e);
}

/** 长字节串：触发 2 字节长度头 */
static void case_long(cbor_enc_t *e) {
    uint8_t buf[300];
    for (size_t i = 0; i < sizeof(buf); i++) {
        buf[i] = (uint8_t)i;
    }
    cbor_enc_bstr(e, buf, sizeof(buf));
}

/** 30 项的映射：条目数越过 23 时长度头需要从 1 字节增长为 2 字节，
 *  这是编码器里唯一会 memmove 已有载荷的路径，必须被覆盖。 */
static void case_bigmap(cbor_enc_t *e) {
    cbor_enc_map_begin(e);
    for (uint64_t k = 0; k < 30; k++) {
        cbor_enc_uint(e, k);
        cbor_enc_uint(e, k * 100);
    }
    cbor_enc_map_end(e);
}

/** 数组同样触发长度头增长 */
static void case_bigarray(cbor_enc_t *e) {
    cbor_enc_array_begin(e);
    for (uint64_t k = 0; k < 30; k++) {
        cbor_enc_uint(e, k);
    }
    cbor_enc_array_end(e);
}

/* ========================================================================= */
/*                                 解码输出                                  */
/* ========================================================================= */

static void dump(cbor_dec_t *d, int depth) {
    if (depth > 12) {
        printf("!");
        return;
    }

    cbor_type_t t = cbor_peek(d);
    switch (t) {
        case CBOR_T_UINT: {
            uint64_t v = 0;
            cbor_read_uint(d, &v);
            printf("u%llu", (unsigned long long)v);
            break;
        }
        case CBOR_T_NEGINT: {
            int64_t v = 0;
            cbor_read_int(d, &v);
            printf("n%lld", (long long)v);
            break;
        }
        case CBOR_T_BSTR: {
            const uint8_t *p = NULL;
            size_t n = 0;
            cbor_read_bstr(d, &p, &n);
            printf("b");
            print_hex(p, n);
            printf("e");
            break;
        }
        case CBOR_T_TSTR: {
            const uint8_t *p = NULL;
            size_t n = 0;
            cbor_read_tstr(d, &p, &n);
            printf("t%.*se", (int)n, (const char *)p);
            break;
        }
        case CBOR_T_BOOL: {
            bool b = false;
            cbor_read_bool(d, &b);
            printf("%s", b ? "T" : "F");
            break;
        }
        case CBOR_T_NULL: {
            cbor_read_null(d);
            printf("Z");
            break;
        }
        case CBOR_T_ARRAY: {
            size_t n = 0;
            if (!cbor_read_array(d, &n)) {
                printf("!");
                return;
            }
            printf("[");
            for (size_t i = 0; i < n; i++) {
                dump(d, depth + 1);
            }
            printf("]");
            break;
        }
        case CBOR_T_MAP: {
            size_t n = 0;
            if (!cbor_read_map(d, &n)) {
                printf("!");
                return;
            }
            printf("{");
            for (size_t i = 0; i < n; i++) {
                dump(d, depth + 1);  /* 键 */
                dump(d, depth + 1);  /* 值 */
            }
            printf("}");
            break;
        }
        default:
            printf("!");
            return;
    }
}

/* ========================================================================= */
/*                                   入口                                    */
/* ========================================================================= */

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "用法: %s enc <用例名> | dec <hex> | neg <hex>\n", argv[0]);
        return 2;
    }

    const char *cmd = argv[1];

    if (strcmp(cmd, "enc") == 0) {
        if (argc < 3) {
            return 2;
        }

        static uint8_t buf[4096];
        cbor_enc_t e;
        cbor_enc_init(&e, buf, sizeof(buf));

        const char *name = argv[2];
        if (strcmp(name, "getinfo") == 0)       case_getinfo(&e);
        else if (strcmp(name, "cose") == 0)     case_cose(&e);
        else if (strcmp(name, "long") == 0)     case_long(&e);
        else if (strcmp(name, "bigmap") == 0)   case_bigmap(&e);
        else if (strcmp(name, "bigarray") == 0) case_bigarray(&e);
        else {
            fprintf(stderr, "未知用例: %s\n", name);
            return 2;
        }

        if (!cbor_enc_ok(&e)) {
            printf("ENC_ERROR\n");
            return 1;
        }
        print_hex(buf, cbor_enc_len(&e));
        printf("\n");
        return 0;
    }

    if (strcmp(cmd, "dec") == 0 || strcmp(cmd, "neg") == 0) {
        if (argc < 3) {
            return 2;
        }

        static uint8_t buf[8192];
        size_t n = unhex(argv[2], buf, sizeof(buf));
        if (n == (size_t)-1) {
            printf("BAD_INPUT\n");
            return 1;
        }

        cbor_dec_t d;
        cbor_dec_init(&d, buf, n);
        dump(&d, 0);

        if (strcmp(cmd, "neg") == 0) {
            printf(" %s\n", cbor_dec_done(&d) ? "OK" : "REJECT");
        } else {
            printf(" %s\n", cbor_dec_done(&d) ? "" : "TRAILING_OR_ERROR");
        }
        return 0;
    }

    fprintf(stderr, "未知命令: %s\n", cmd);
    return 2;
}
