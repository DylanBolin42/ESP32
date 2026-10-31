/**
 * @file ctap2_core.c
 * @brief CTAP2 认证器核心实现（传输无关）
 */

#include "ctap2/ctap2.h"
#include "ctap2/ctap2_env.h"
#include "ctap2/cbor_min.h"
#include "ctap2/ctap2_text.h"

#include "ctap2_credential.h"   /* 私有头：无状态凭据 ID */

#include <string.h>

#include "esp_log.h"

static const char *TAG = "CTAP2";

/* 公开头里的主密钥长度与内部定义必须一致。用编译期断言锁住，
   否则将来单独改动其中一处会变成运行期的静默内存越界。 */
_Static_assert(CTAP2_MASTER_KEY_LEN == CTAP2_MKEK_LEN,
               "CTAP2_MASTER_KEY_LEN 与 CTAP2_MKEK_LEN 不一致");

/* ========================================================================= */
/*                          由集成方注入的运行环境                            */
/* ========================================================================= */

static ctap2_user_presence_fn s_up_fn;
static ctap2_mkek_load_fn     s_mkek_load_fn;

void ctap2_set_user_presence_handler(ctap2_user_presence_fn fn) {
    s_up_fn = fn;
}

void ctap2_set_master_key_loader(ctap2_mkek_load_fn fn) {
    s_mkek_load_fn = fn;
}

bool ctap2_init(void) {
    return ctap2_crypto_init();
}

/**
 * @brief 本认证器的 AAGUID
 * @details ASCII "ESP3-S3Passkey!\0"，仅作设备型号标识。
 *          使用 none attestation 时它不参与任何信任链。
 */
const uint8_t ctap2_aaguid[16] = {
    0x45, 0x53, 0x50, 0x33, 0x2D, 0x53, 0x33, 0x50,
    0x61, 0x73, 0x73, 0x6B, 0x65, 0x79, 0x21, 0x00
};

/* ========================================================================= */
/*                                 小工具                                    */
/* ========================================================================= */

/**
 * @brief 比较 CBOR 文本串与 C 字符串是否相等
 * 解码器给出的文本串不带结尾 NUL，故不能直接用 strcmp。
 */
static bool tstr_eq(const uint8_t *p, size_t n, const char *s) {
    size_t sl = strlen(s);
    return n == sl && memcmp(p, s, n) == 0;
}

/**
 * @brief 把用户到场结果翻译成 CTAP2 状态码
 */
static uint8_t up_result_to_status(ctap2_up_result_t up) {
    switch (up) {
        case CTAP2_UP_CONFIRMED: return CTAP2_OK;
        case CTAP2_UP_TIMEOUT:   return CTAP2_ERR_USER_ACTION_TIMEOUT;
        /* 主机侧撤销与"用户拒绝"是两回事：前者是平台自己放弃的，报成
           OPERATION_DENIED 会让浏览器显示"用户拒绝了这次操作"，把一次超时/取消
           说成用户主动拒绝，是错误归因。 */
        case CTAP2_UP_CANCELLED: return CTAP2_ERR_KEEPALIVE_CANCEL;
        case CTAP2_UP_DENIED:
        default:                 return CTAP2_ERR_OPERATION_DENIED;
    }
}

/* ========================================================================= */
/*                        authenticatorGetInfo (0x04)                        */
/* ========================================================================= */

/**
 * @brief 应答 authenticatorGetInfo
 *
 * @details
 * 传入参数：
 *   - resp: [out] 输出缓冲区
 *   - cap: [in] 输出缓冲区容量
 *   - out_len: [out] 写入长度
 * 做哪些处理：构造 GetInfo 响应映射。字段与取值理由：
 *   - 0x01 versions ["FIDO_2_0"]：只声明 FIDO2。不声明 U2F_V2 是刻意的——
 *     声明它会让平台尝试走 CTAP1/U2F 路径去调 authenticatorSelection，而本实现
 *     没有 U2F 层。
 *   - 0x03 aaguid：设备标识。
 *   - 0x04 options {"rk": false, "up": true}：不声明 clientPin（未实现），
 *     不声明 uv（避免被平台当成自带用户验证的设备而绕过宿主 PIN）。
 *   - 0x05 maxMsgSize：告知平台本实现接受的净荷上限。
 *   - 0x09 transports ["usb"]：当前真实可用的传输。
 *   - 0x0A algorithms [{"alg":ES256, "type":"public-key"}]：只支持 ES256。
 *     注意这里用的是**字符串键**（WebAuthn 的 PublicKeyCredentialParameters），
 *     不是 COSE_Key 的整数键——具体原因见该字段的编码处。
 * 返回哪些值：
 *   - CTAP2_OK: 成功
 *   - CTAP2_ERR_PROCESSING: 输出缓冲区不足（几乎不可能，GetInfo 响应很小）
 */
static uint8_t ctap2_cmd_get_info(uint8_t *resp, size_t cap, size_t *out_len) {
    cbor_enc_t e;
    cbor_enc_init(&e, resp, cap);

    cbor_enc_map_begin(&e);

    cbor_enc_uint(&e, 0x01);                /* versions */
    cbor_enc_array_begin(&e);
    cbor_enc_tstr(&e, "FIDO_2_0");
    cbor_enc_array_end(&e);

    cbor_enc_uint(&e, 0x03);                /* aaguid */
    cbor_enc_bstr(&e, ctap2_aaguid, sizeof(ctap2_aaguid));

    cbor_enc_uint(&e, 0x04);                /* options */
    cbor_enc_map_begin(&e);
    /* 规范序要求键递增：rk(0x72,0x6b) < up(0x75,0x70) */
    cbor_enc_tstr(&e, "rk"); cbor_enc_bool(&e, false);
    cbor_enc_tstr(&e, "up"); cbor_enc_bool(&e, true);
    cbor_enc_map_end(&e);

    cbor_enc_uint(&e, 0x05);                /* maxMsgSize */
    cbor_enc_uint(&e, CTAP2_MAX_MSG_SIZE);

    cbor_enc_uint(&e, 0x09);                /* transports */
    cbor_enc_array_begin(&e);
    cbor_enc_tstr(&e, "usb");
    cbor_enc_array_end(&e);

    cbor_enc_uint(&e, 0x0A);                /* algorithms */
    cbor_enc_array_begin(&e);
    cbor_enc_map_begin(&e);
    /* 这里是全文件唯一一处**不用 COSE_Key 整数键**的地方，而且踩过坑：
       GetInfo 的 algorithms 是 WebAuthn 的 PublicKeyCredentialParameters，
       用字符串键 "alg" / "type"；写成 COSE 的 {1:2, 3:-7} 会让 Chrome 的
       ReadCTAPGetInfoResponse 解析失败（它强求 "type" 键存在），进而把**整个**
       GetInfo 响应丢掉，最终判定"这台设备只支持 U2F"，注册直接失败。

       最难受的是这个错误在客户端侧很难被发现：python-fido2 解析这段是宽容的，
       本仓库自己的测试当时也特意容忍了两种键形，两边都把它盖住了。
       规范序要求 "alg"(4 字节) 在 "type"(5 字节) 之前。 */
    cbor_enc_tstr(&e, "alg");  cbor_enc_int(&e, COSE_ALG_ES256);
    cbor_enc_tstr(&e, "type"); cbor_enc_tstr(&e, "public-key");
    cbor_enc_map_end(&e);
    cbor_enc_array_end(&e);

    cbor_enc_map_end(&e);

    if (!cbor_enc_ok(&e)) {
        return CTAP2_ERR_PROCESSING;
    }
    *out_len = cbor_enc_len(&e);
    return CTAP2_OK;
}

/* ========================================================================= */
/*                    authenticatorMakeCredential (0x01)                     */
/* ========================================================================= */

/** rp.id 的长度上限。规范未设硬上限，此处取足以容纳任何合法域名的大小。 */
#define MC_RP_ID_MAX 256

/** user.id 的长度上限，CTAP2 规范定为 64 字节 */
#define MC_USER_ID_MAX 64

/** 组装出的 authData 上限。实测约 228 字节，留足余量。 */
#define MC_AUTH_DATA_MAX 512

/**
 * @brief MakeCredential 请求的解析结果
 * @details 只保留本实现真正会用到的字段。解析采用"指针指向原缓冲区"的方式，
 *          不做拷贝——请求缓冲区在整个命令处理期间都有效。
 */
typedef struct {
    const uint8_t *client_data_hash;
    size_t         client_data_hash_len;
    const uint8_t *rp_id;
    size_t         rp_id_len;
    const uint8_t *user_id;
    size_t         user_id_len;
    const uint8_t *user_name;       /**< user.name，可显示给用户 */
    size_t         user_name_len;

    bool           has_client_data_hash;
    bool           has_rp_id;
    bool           has_user_id;
    bool           has_user_name;
    bool           has_params;
    bool           es256_ok;        /**< pubKeyCredParams 中含 ES256 */

    bool           rk_requested;    /**< options.rk == true */
    bool           uv_requested;    /**< options.uv == true */
    bool           up_false;        /**< options.up 被显式置为 false */
    bool           pin_present;     /**< 出现了 pinAuth（本实现不支持 PIN） */

    size_t         exclude_off;     /**< excludeList 在请求体中的偏移 */
    bool           has_exclude;
} mc_params_t;

/**
 * @brief 解析 rp 映射，取出 id 字段
 */
static uint8_t mc_parse_rp(cbor_dec_t *d, mc_params_t *p) {
    size_t n;
    if (cbor_peek(d) != CBOR_T_MAP) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
    if (!cbor_read_map(d, &n))      return CTAP2_ERR_INVALID_CBOR;

    for (size_t i = 0; i < n; i++) {
        const uint8_t *k; size_t klen;
        if (cbor_peek(d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
        if (!cbor_read_tstr(d, &k, &klen)) return CTAP2_ERR_INVALID_CBOR;

        if (tstr_eq(k, klen, "id")) {
            if (cbor_peek(d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
            if (!cbor_read_tstr(d, &p->rp_id, &p->rp_id_len)) return CTAP2_ERR_INVALID_CBOR;
            p->has_rp_id = true;
        } else {
            /* name / icon：本实现不使用，但仍须合法跳过 */
            if (!cbor_skip(d)) return CTAP2_ERR_INVALID_CBOR;
        }
    }
    return CTAP2_OK;
}

/**
 * @brief 解析 user 映射，取出 id 字段
 */
static uint8_t mc_parse_user(cbor_dec_t *d, mc_params_t *p) {
    size_t n;
    if (cbor_peek(d) != CBOR_T_MAP) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
    if (!cbor_read_map(d, &n))      return CTAP2_ERR_INVALID_CBOR;

    for (size_t i = 0; i < n; i++) {
        const uint8_t *k; size_t klen;
        if (cbor_peek(d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
        if (!cbor_read_tstr(d, &k, &klen)) return CTAP2_ERR_INVALID_CBOR;

        if (tstr_eq(k, klen, "id")) {
            if (cbor_peek(d) != CBOR_T_BSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
            if (!cbor_read_bstr(d, &p->user_id, &p->user_id_len)) return CTAP2_ERR_INVALID_CBOR;
            p->has_user_id = true;
        } else if (tstr_eq(k, klen, "name")) {
            /* user.name 是要显示给用户看的账号名；非文本则按结构非法处理，
               不做"尽力而为"的猜测。 */
            if (cbor_peek(d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
            if (!cbor_read_tstr(d, &p->user_name, &p->user_name_len)) return CTAP2_ERR_INVALID_CBOR;
            p->has_user_name = true;
        } else {
            /* displayName / icon */
            if (!cbor_skip(d)) return CTAP2_ERR_INVALID_CBOR;
        }
    }
    return CTAP2_OK;
}

/**
 * @brief 解析 pubKeyCredParams，判断是否支持 ES256
 * @details 只需要"存在一个 type=public-key 且 alg=-7 的条目"即为可支持；
 *          条目顺序不影响判定，与规范一致。
 */
static uint8_t mc_parse_params(cbor_dec_t *d, mc_params_t *p) {
    size_t n;
    if (cbor_peek(d) != CBOR_T_ARRAY) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
    if (!cbor_read_array(d, &n))      return CTAP2_ERR_INVALID_CBOR;

    p->has_params = true;

    for (size_t i = 0; i < n; i++) {
        size_t m;
        if (cbor_peek(d) != CBOR_T_MAP) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
        if (!cbor_read_map(d, &m))      return CTAP2_ERR_INVALID_CBOR;

        bool    is_public_key = false;
        bool    has_alg = false;
        int64_t alg = 0;

        for (size_t j = 0; j < m; j++) {
            const uint8_t *k; size_t klen;
            if (cbor_peek(d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
            if (!cbor_read_tstr(d, &k, &klen)) return CTAP2_ERR_INVALID_CBOR;

            if (tstr_eq(k, klen, "alg")) {
                if (cbor_peek(d) != CBOR_T_NEGINT && cbor_peek(d) != CBOR_T_UINT) {
                    return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
                }
                if (!cbor_read_int(d, &alg)) return CTAP2_ERR_INVALID_CBOR;
                has_alg = true;
            } else if (tstr_eq(k, klen, "type")) {
                const uint8_t *t; size_t tl;
                if (cbor_peek(d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
                if (!cbor_read_tstr(d, &t, &tl)) return CTAP2_ERR_INVALID_CBOR;
                is_public_key = tstr_eq(t, tl, "public-key");
            } else {
                if (!cbor_skip(d)) return CTAP2_ERR_INVALID_CBOR;
            }
        }

        if (is_public_key && has_alg && alg == COSE_ALG_ES256) {
            p->es256_ok = true;
        }
    }
    return CTAP2_OK;
}

/**
 * @brief 解析 options 映射，记录 rk / uv 的取值
 */
static uint8_t mc_parse_options(cbor_dec_t *d, mc_params_t *p) {
    size_t n;
    if (cbor_peek(d) != CBOR_T_MAP) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
    if (!cbor_read_map(d, &n))      return CTAP2_ERR_INVALID_CBOR;

    for (size_t i = 0; i < n; i++) {
        const uint8_t *k; size_t klen;
        if (cbor_peek(d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
        if (!cbor_read_tstr(d, &k, &klen)) return CTAP2_ERR_INVALID_CBOR;

        /* 未知选项的值不一定是布尔，先按类型分流再决定是否记录 */
        if (cbor_peek(d) != CBOR_T_BOOL) {
            if (!cbor_skip(d)) return CTAP2_ERR_INVALID_CBOR;
            continue;
        }

        bool v = false;
        if (!cbor_read_bool(d, &v)) return CTAP2_ERR_INVALID_CBOR;

        if (tstr_eq(k, klen, "rk")) {
            p->rk_requested = v;
        } else if (tstr_eq(k, klen, "uv")) {
            p->uv_requested = v;
        } else if (tstr_eq(k, klen, "up")) {
            p->up_false = !v;
        }
    }
    return CTAP2_OK;
}

/**
 * @brief 解析 MakeCredential 的完整请求
 *
 * @details
 * 传入参数：
 *   - body: [in] 命令字节之后的 CBOR 请求体
 *   - body_len: [in] 请求体长度
 *   - p: [out] 解析结果
 * 做哪些处理：顺序读取顶层映射的每个键值对。excludeList 只记下偏移不做解析，
 *            因为它需要等到 rp.id 已知（用于比对 rpIdHash）之后才能判定。
 * 返回哪些值：
 *   - CTAP2_OK: 解析成功
 *   - CTAP2_ERR_INVALID_CBOR / CTAP2_ERR_CBOR_UNEXPECTED_TYPE: 结构或类型不符
 */
static uint8_t mc_parse(const uint8_t *body, size_t body_len, mc_params_t *p) {
    memset(p, 0, sizeof(*p));

    cbor_dec_t d;
    cbor_dec_init(&d, body, body_len);

    size_t n;
    if (cbor_peek(&d) != CBOR_T_MAP) return CTAP2_ERR_INVALID_CBOR;
    if (!cbor_read_map(&d, &n))      return CTAP2_ERR_INVALID_CBOR;

    for (size_t i = 0; i < n; i++) {
        uint64_t key;
        /* 顶层键一定是无符号整数 0x01..0x09；文本键属于结构非法 */
        if (cbor_peek(&d) != CBOR_T_UINT) return CTAP2_ERR_INVALID_CBOR;
        if (!cbor_read_uint(&d, &key))    return CTAP2_ERR_INVALID_CBOR;

        switch (key) {
            case 0x01:  /* clientDataHash */
                if (cbor_peek(&d) != CBOR_T_BSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
                if (!cbor_read_bstr(&d, &p->client_data_hash, &p->client_data_hash_len)) {
                    return CTAP2_ERR_INVALID_CBOR;
                }
                p->has_client_data_hash = true;
                break;

            case 0x02: {
                uint8_t st = mc_parse_rp(&d, p);
                if (st != CTAP2_OK) return st;
                break;
            }

            case 0x03: {
                uint8_t st = mc_parse_user(&d, p);
                if (st != CTAP2_OK) return st;
                break;
            }

            case 0x04: {
                uint8_t st = mc_parse_params(&d, p);
                if (st != CTAP2_OK) return st;
                break;
            }

            case 0x05:  /* excludeList：记偏移，稍后单独校验 */
                p->exclude_off = d.pos;
                p->has_exclude = true;
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;

            case 0x06:  /* extensions：本实现不支持任何扩展，按规范忽略即可 */
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;

            case 0x07: {
                uint8_t st = mc_parse_options(&d, p);
                if (st != CTAP2_OK) return st;
                break;
            }

            case 0x08:  /* pinAuth */
                p->pin_present = true;
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;

            case 0x09:  /* pinProtocol */
                if (cbor_peek(&d) != CBOR_T_UINT) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;

            default:
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;
        }
    }

    /* 拒绝尾随垃圾数据：多出来的字节意味着我们对结构理解错了 */
    if (!cbor_dec_done(&d)) return CTAP2_ERR_INVALID_CBOR;
    return CTAP2_OK;
}

/**
 * @brief 校验 excludeList，判断其中是否有本设备签发的凭据
 *
 * @details
 * 传入参数：
 *   - body / body_len: [in] 请求体
 *   - p: [in] 解析结果（用其 exclude_off）
 *   - mkek: [in] 主密钥
 *   - rp_hash: [in] 本次请求 rp.id 的 SHA-256
 * 做哪些处理：逐个取出描述符的 id 字段，尝试用主密钥解封。解封成功且其中的
 *            rpIdHash 与本次一致，即说明该凭据就是本设备为同一 rp 签发的，
 *            此时必须返回 CREDENTIAL_EXCLUDED，否则平台会重复注册同一账号。
 *            解封失败是绝大多数情况——那是别的认证器签发的凭据 ID——正常跳过。
 * 返回哪些值：
 *   - CTAP2_OK: 未发现匹配的凭据
 *   - CTAP2_ERR_CREDENTIAL_EXCLUDED: 发现匹配
 *   - 其余: 结构非法
 */
static uint8_t mc_check_exclude(const uint8_t *body, size_t body_len,
                                const mc_params_t *p,
                                const uint8_t mkek[CTAP2_MKEK_LEN],
                                const uint8_t rp_hash[CTAP2_SHA256_LEN]) {
    if (!p->has_exclude) {
        return CTAP2_OK;
    }

    cbor_dec_t d;
    cbor_dec_init(&d, body + p->exclude_off, body_len - p->exclude_off);

    size_t n;
    if (cbor_peek(&d) != CBOR_T_ARRAY) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
    if (!cbor_read_array(&d, &n))      return CTAP2_ERR_INVALID_CBOR;

    for (size_t i = 0; i < n; i++) {
        size_t m;
        if (cbor_peek(&d) != CBOR_T_MAP) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
        if (!cbor_read_map(&d, &m))      return CTAP2_ERR_INVALID_CBOR;

        for (size_t j = 0; j < m; j++) {
            const uint8_t *k; size_t klen;
            if (cbor_peek(&d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
            if (!cbor_read_tstr(&d, &k, &klen)) return CTAP2_ERR_INVALID_CBOR;

            if (tstr_eq(k, klen, "id")) {
                const uint8_t *cid; size_t clen;
                if (cbor_peek(&d) != CBOR_T_BSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
                if (!cbor_read_bstr(&d, &cid, &clen)) return CTAP2_ERR_INVALID_CBOR;

                uint8_t priv[CTAP2_P256_SCALAR_LEN];
                uint8_t rp_of_cred[CTAP2_SHA256_LEN];

                if (ctap2_cred_id_open(mkek, cid, clen, priv, rp_of_cred)) {
                    bool same_rp = (memcmp(rp_of_cred, rp_hash, CTAP2_SHA256_LEN) == 0);
                    memset(priv, 0, sizeof(priv));
                    if (same_rp) {
                        ESP_LOGI(TAG, "excludeList 命中：该 rp 的凭据已存在于本设备");
                        return CTAP2_ERR_CREDENTIAL_EXCLUDED;
                    }
                }
            } else {
                /* type / transports */
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
            }
        }
    }
    return CTAP2_OK;
}

/**
 * @brief 组装 authData
 *
 * @details
 * 传入参数：
 *   - rp_hash: [in] rp.id 的 SHA-256
 *   - cred_id / cred_id_len: [in] 凭据 ID
 *   - x / y: [in] 公钥坐标
 *   - out / cap: [out] 输出缓冲区及其容量
 *   - out_len: [out] 实际长度
 * 做哪些处理：按 CTAP2 规定依次写入：
 *   rpIdHash(32) || flags(1) || signCount(4, 大端) || aaguid(16)
 *   || credIdLen(2, 大端) || credId || COSE 公钥
 *   flags 取 0x41：bit0 UP 置位（已确认用户到场），bit6 AT 置位（含凭据数据）。
 *   不置 bit2 UV —— 本设备不做用户验证，不声明自己做了。
 *   signCount 恒为 0，原因见 ctap2_credential.h 的说明（无状态设计不维护计数器）。
 * 返回哪些值：
 *   - CTAP2_OK: 成功
 *   - CTAP2_ERR_PROCESSING: 缓冲区不足或 CBOR 编码失败
 */
static uint8_t mc_build_auth_data(const uint8_t rp_hash[CTAP2_SHA256_LEN],
                                  const uint8_t *cred_id, size_t cred_id_len,
                                  const uint8_t x[CTAP2_P256_SCALAR_LEN],
                                  const uint8_t y[CTAP2_P256_SCALAR_LEN],
                                  uint8_t *out, size_t cap, size_t *out_len) {
    size_t n = 0;

    if (cap < 32 + 1 + 4 + 16 + 2 + cred_id_len + 80) {
        return CTAP2_ERR_PROCESSING;
    }

    memcpy(out + n, rp_hash, CTAP2_SHA256_LEN);          n += CTAP2_SHA256_LEN;

    out[n++] = 0x41;                                     /* UP | AT */

    out[n++] = 0x00;                                     /* signCount = 0，大端 */
    out[n++] = 0x00;
    out[n++] = 0x00;
    out[n++] = 0x00;

    memcpy(out + n, ctap2_aaguid, sizeof(ctap2_aaguid)); n += sizeof(ctap2_aaguid);

    out[n++] = (uint8_t)(cred_id_len >> 8);              /* credIdLen，大端 */
    out[n++] = (uint8_t)(cred_id_len & 0xFF);

    memcpy(out + n, cred_id, cred_id_len);               n += cred_id_len;

    /* COSE_Key：规范序要求键按编码字节递增，即 1, 3, -1, -2, -3 */
    cbor_enc_t ce;
    cbor_enc_init(&ce, out + n, cap - n);
    cbor_enc_map_begin(&ce);
    cbor_enc_int(&ce, 1);  cbor_enc_int(&ce, 2);    /* kty: EC2        */
    cbor_enc_int(&ce, 3);  cbor_enc_int(&ce, COSE_ALG_ES256);  /* alg: ES256 */
    cbor_enc_int(&ce, -1); cbor_enc_int(&ce, 1);    /* crv: P-256      */
    cbor_enc_int(&ce, -2); cbor_enc_bstr(&ce, x, CTAP2_P256_SCALAR_LEN);
    cbor_enc_int(&ce, -3); cbor_enc_bstr(&ce, y, CTAP2_P256_SCALAR_LEN);
    cbor_enc_map_end(&ce);

    if (!cbor_enc_ok(&ce)) {
        return CTAP2_ERR_PROCESSING;
    }
    n += cbor_enc_len(&ce);

    *out_len = n;
    return CTAP2_OK;
}

/**
 * @brief 处理 authenticatorMakeCredential
 *
 * @details
 * 传入参数：
 *   - body / body_len: [in] 命令字节之后的 CBOR 请求体
 *   - resp / cap: [out] 输出缓冲区及其容量
 *   - out_len: [out] 净荷长度
 * 做哪些处理：
 *   1. 解析请求并校验必需字段与取值范围
 *   2. 校验算法（仅 ES256）、选项（不支持 rk 与 uv）与 PIN 相关字段
 *   3. 载入主密钥，计算 rpIdHash
 *   4. 校验 excludeList
 *   5. 请求用户到场确认（按键），超时或拒绝即中止
 *   6. 生成 P-256 密钥，把私钥封进凭据 ID
 *   7. 组装 authData 并输出 none attestation 响应
 * 返回哪些值：
 *   - CTAP2_OK: 成功
 *   - CTAP2_ERR_MISSING_PARAMETER: 缺少必需字段
 *   - CTAP1_ERR_INVALID_PARAMETER: 字段取值超出允许范围
 *   - CTAP2_ERR_UNSUPPORTED_ALGORITHM: 平台未列出 ES256
 *   - CTAP2_ERR_UNSUPPORTED_OPTION: 请求常驻凭据(rk)或带 pinAuth
 *   - CTAP2_ERR_INVALID_OPTION: 请求 uv=true
 *   - CTAP2_ERR_UP_REQUIRED: 请求 up=false，请平台改用 up=true 重试
 *   - CTAP2_ERR_CREDENTIAL_EXCLUDED: 该 rp 的凭据已存在
 *   - CTAP2_ERR_OPERATION_DENIED: 用户拒绝，或未注入到场回调
 *   - CTAP2_ERR_USER_ACTION_TIMEOUT: 等待用户到场超时
 *   - CTAP2_ERR_PROCESSING: 主密钥不可用、随机数不可用或编码失败
 */
static uint8_t ctap2_cmd_make_credential(const uint8_t *body, size_t body_len,
                                         uint8_t *resp, size_t cap, size_t *out_len) {
    mc_params_t p;
    uint8_t     mkek[CTAP2_MKEK_LEN];
    uint8_t     priv[CTAP2_P256_SCALAR_LEN];
    uint8_t     rp_hash[CTAP2_SHA256_LEN];
    uint8_t     cred_id[CTAP2_CRED_ID_LEN];
    uint8_t     auth_data[MC_AUTH_DATA_MAX];

    uint8_t st;

    memset(mkek, 0, sizeof(mkek));
    memset(priv, 0, sizeof(priv));

    /* ---- 1. 解析与必需字段 ---- */
    st = mc_parse(body, body_len, &p);
    if (st != CTAP2_OK) {
        return st;
    }

    if (!p.has_client_data_hash || !p.has_rp_id ||
        !p.has_user_id || !p.has_params) {
        ESP_LOGW(TAG, "缺少必需参数 (cdh=%d rp=%d user=%d params=%d)",
                 p.has_client_data_hash, p.has_rp_id, p.has_user_id, p.has_params);
        return CTAP2_ERR_MISSING_PARAMETER;
    }

    if (p.client_data_hash_len != CTAP2_SHA256_LEN) {
        ESP_LOGW(TAG, "clientDataHash 长度应为 32，实际 %zu", p.client_data_hash_len);
        return CTAP1_ERR_INVALID_PARAMETER;
    }
    if (p.rp_id_len == 0 || p.rp_id_len > MC_RP_ID_MAX) {
        ESP_LOGW(TAG, "rp.id 长度非法: %zu", p.rp_id_len);
        return CTAP1_ERR_INVALID_PARAMETER;
    }
    /* 设计文档 7.3 第一道防线：rpId 只允许 LDH 字符集，集合外字节直接拒绝。
       这条是**超出 CTAP2 规范**的主动约束——规范不要求认证器校验域名合法性。
       拒绝的理由是：rpId 会被摆到屏幕上让用户做安全判断，若它含有 `\x00`、
       bidi 控制符或非 ASCII 同形字，显示出来的串与实际参与签名的串就不一致，
       「你看到的 = 你签的」随之归零。放宽本策略只需改这一处（连同 getAssertion 的对应处）。 */
    if (!ctap2_rp_id_is_ldh(p.rp_id, p.rp_id_len)) {
        ESP_LOGW(TAG, "rp.id 含非 LDH 字符，拒绝（长度 %zu）", p.rp_id_len);
        return CTAP2_ERR_INVALID_CBOR;
    }
    if (p.user_id_len == 0 || p.user_id_len > MC_USER_ID_MAX) {
        ESP_LOGW(TAG, "user.id 长度非法: %zu", p.user_id_len);
        return CTAP1_ERR_INVALID_PARAMETER;
    }

    /* ---- 2. 算法、选项与 PIN ---- */
    if (!p.es256_ok) {
        ESP_LOGW(TAG, "pubKeyCredParams 中不含 ES256，拒绝");
        return CTAP2_ERR_UNSUPPORTED_ALGORITHM;
    }
    if (p.rk_requested) {
        /* 无状态设计不做常驻凭据 */
        ESP_LOGW(TAG, "平台请求常驻凭据(rk)，本实现不支持");
        return CTAP2_ERR_UNSUPPORTED_OPTION;
    }
    if (p.uv_requested) {
        /* 本设备不做用户验证，不能假装做了 */
        ESP_LOGW(TAG, "平台请求用户验证(uv)，本实现不支持");
        return CTAP2_ERR_INVALID_OPTION;
    }
    if (p.up_false) {
        /* 平台请求不要测试用户到场。本实现从不放弃用户到场，但这里**不能**回
           INVALID_OPTION：CTAP 2.1 为这种情况专门定义了 CTAP2_ERR_UP_REQUIRED，
           含义是"我确实需要用户到场，请改用 up=true 重试"。
           差别是实打实的——Chrome 的条件式 UI 与能力探测都会发 up=false 的请求，
           回 INVALID_OPTION 会被它当成"这个选项不认识"而走进错误分支（实测表现
           为注册/登录随机失败、或按键提示不出现），回 UP_REQUIRED 它才会干净地
           退回到需要按键的正常流程。 */
        ESP_LOGI(TAG, "平台请求不做用户到场(up=false)，回复 UP_REQUIRED 请其改用 up=true");
        return CTAP2_ERR_UP_REQUIRED;
    }
    if (p.pin_present) {
        ESP_LOGW(TAG, "请求带 pinAuth，但本实现未声明 clientPin");
        return CTAP2_ERR_UNSUPPORTED_OPTION;
    }

    /* ---- 3. 主密钥与 rpIdHash ---- */
    if (!s_mkek_load_fn || !s_mkek_load_fn(mkek)) {
        ESP_LOGE(TAG, "主密钥不可用：集成方是否已注入载入回调并完成首次供给？");
        return CTAP2_ERR_PROCESSING;
    }

    if (!ctap2_sha256(p.rp_id, p.rp_id_len, rp_hash)) {
        memset(mkek, 0, sizeof(mkek));
        return CTAP2_ERR_PROCESSING;
    }

    /* ---- 4. excludeList ---- */
    st = mc_check_exclude(body, body_len, &p, mkek, rp_hash);
    if (st != CTAP2_OK) {
        memset(mkek, 0, sizeof(mkek));
        return st;
    }

    /* ---- 5. 用户到场 ---- */
    /* 回调缺失时必须拒绝而不是放行：忘记注入回调的构建应当是"不可用"，
       而不是"无声地不安全"。 */
    if (!s_up_fn) {
        memset(mkek, 0, sizeof(mkek));
        ESP_LOGE(TAG, "未注入用户到场回调，拒绝签发凭据");
        return CTAP2_ERR_OPERATION_DENIED;
    }

    ESP_LOGI(TAG, "等待用户确认（BOOT 键），最长 %d ms", CTAP2_UP_TIMEOUT_MS);
    const ctap2_up_request_t up_req = {
        .op           = CTAP2_UP_OP_MAKE_CREDENTIAL,
        .rp_id        = p.rp_id,
        .rp_id_len    = p.rp_id_len,
        .user_name    = p.has_user_name ? p.user_name : NULL,
        .user_name_len = p.has_user_name ? p.user_name_len : 0,
        .timeout_ms   = CTAP2_UP_TIMEOUT_MS,
    };
    st = up_result_to_status(s_up_fn(&up_req));
    if (st != CTAP2_OK) {
        memset(mkek, 0, sizeof(mkek));
        ESP_LOGW(TAG, "用户未确认，状态码 0x%02X", st);
        return st;
    }

    /* ---- 6. 生成密钥并封装凭据 ID ---- */
    uint8_t x[CTAP2_P256_SCALAR_LEN];
    uint8_t y[CTAP2_P256_SCALAR_LEN];

    if (!ctap2_p256_keygen(priv, x, y)) {
        memset(mkek, 0, sizeof(mkek));
        return CTAP2_ERR_PROCESSING;
    }

    bool wrapped = ctap2_cred_id_create(mkek, priv, rp_hash, cred_id);

    /* 主密钥与私钥的明文到此为止，后续路径不再需要 */
    memset(mkek, 0, sizeof(mkek));
    memset(priv, 0, sizeof(priv));

    if (!wrapped) {
        return CTAP2_ERR_PROCESSING;
    }

    /* ---- 7. authData 与响应 ---- */
    size_t ad_len = 0;
    st = mc_build_auth_data(rp_hash, cred_id, sizeof(cred_id), x, y,
                            auth_data, sizeof(auth_data), &ad_len);
    if (st != CTAP2_OK) {
        ESP_LOGE(TAG, "组装 authData 失败");
        return st;
    }

    cbor_enc_t e;
    cbor_enc_init(&e, resp, cap);
    cbor_enc_map_begin(&e);
    cbor_enc_uint(&e, 0x01); cbor_enc_tstr(&e, "none");   /* fmt：none attestation */
    cbor_enc_uint(&e, 0x02); cbor_enc_bstr(&e, auth_data, ad_len);
    cbor_enc_uint(&e, 0x03); cbor_enc_map_begin(&e);      /* attStmt：none 时为空映射 */
    cbor_enc_map_end(&e);
    cbor_enc_map_end(&e);

    if (!cbor_enc_ok(&e)) {
        ESP_LOGE(TAG, "组装 MakeCredential 响应失败（缓冲区 %zu 字节）", cap);
        return CTAP2_ERR_PROCESSING;
    }

    *out_len = cbor_enc_len(&e);
    ESP_LOGI(TAG, "已签发凭据：rp='%.*s' 凭据 ID %d 字节",
             (int)p.rp_id_len, (const char *)p.rp_id, (int)sizeof(cred_id));
    return CTAP2_OK;
}

/* ========================================================================= */
/*                      authenticatorGetAssertion (0x02)                     */
/* ========================================================================= */

/** rpId 的长度上限，与 MakeCredential 保持同一取值 */
#define GA_RP_ID_MAX 256

/** 断言用 authData 上限：rpIdHash(32) + flags(1) + signCount(4)，留足余量 */
#define GA_AUTH_DATA_MAX 64

/** 签名输入上限：authData 接上 clientDataHash */
#define GA_SIGN_INPUT_MAX (GA_AUTH_DATA_MAX + CTAP2_SHA256_LEN)

/**
 * @brief GetAssertion 请求的解析结果
 * @details 与 mc_params_t 同样是"指针指向原缓冲区"，不做拷贝——请求缓冲区在
 *          整个命令处理期间都有效。
 */
typedef struct {
    const uint8_t *client_data_hash;
    size_t         client_data_hash_len;
    const uint8_t *rp_id;
    size_t         rp_id_len;

    bool           has_client_data_hash;
    bool           has_rp_id;

    size_t         allow_off;             /**< allowList 在请求体中的偏移 */
    bool           has_allow;

    bool           up_false;              /**< options.up 被显式置为 false */
    bool           uv_requested;          /**< options.uv == true */
    bool           pin_present;           /**< 出现了 pinAuth */
    bool           pin_protocol_present;  /**< 出现了 pinProtocol */
} ga_params_t;

/**
 * @brief 解析 GetAssertion 的 options 映射
 *
 * @details
 * 传入参数：
 *   - d: [in] 解码器，位置在 options 的值上
 *   - p: [out] 解析结果
 * 做哪些处理：只关心 up 与 uv。rk 在本实现里没有意义（它表示"想用可发现
 *            凭据"，而设备的可发现凭据数量恒为 0），按未知键跳过。
 *            未知选项的值不一定是布尔，故先按类型分流再决定是否记录。
 * 返回哪些值：
 *   - CTAP2_OK: 解析成功
 *   - CTAP2_ERR_CBOR_UNEXPECTED_TYPE / CTAP2_ERR_INVALID_CBOR: 结构非法
 */
static uint8_t ga_parse_options(cbor_dec_t *d, ga_params_t *p) {
    size_t n;
    if (cbor_peek(d) != CBOR_T_MAP) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
    if (!cbor_read_map(d, &n))      return CTAP2_ERR_INVALID_CBOR;

    for (size_t i = 0; i < n; i++) {
        const uint8_t *k; size_t klen;
        if (cbor_peek(d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
        if (!cbor_read_tstr(d, &k, &klen)) return CTAP2_ERR_INVALID_CBOR;

        if (cbor_peek(d) != CBOR_T_BOOL) {
            if (!cbor_skip(d)) return CTAP2_ERR_INVALID_CBOR;
            continue;
        }

        bool v = false;
        if (!cbor_read_bool(d, &v)) return CTAP2_ERR_INVALID_CBOR;

        if (tstr_eq(k, klen, "up")) {
            p->up_false = !v;
        } else if (tstr_eq(k, klen, "uv")) {
            p->uv_requested = v;
        }
    }
    return CTAP2_OK;
}

/**
 * @brief 解析 GetAssertion 的完整请求
 *
 * @details
 * 传入参数：
 *   - body / body_len: [in] 命令字节之后的 CBOR 请求体
 *   - p: [out] 解析结果
 * 做哪些处理：顺序读取顶层映射的每个键值对。allowList 只记下偏移不做解析，
 *            因为它需要等到 rpIdHash 算出来之后才能判定其中哪一条属于本设备。
 * 返回哪些值：
 *   - CTAP2_OK: 解析成功
 *   - CTAP2_ERR_INVALID_CBOR / CTAP2_ERR_CBOR_UNEXPECTED_TYPE: 结构或类型不符
 */
static uint8_t ga_parse(const uint8_t *body, size_t body_len, ga_params_t *p) {
    memset(p, 0, sizeof(*p));

    cbor_dec_t d;
    cbor_dec_init(&d, body, body_len);

    size_t n;
    if (cbor_peek(&d) != CBOR_T_MAP) return CTAP2_ERR_INVALID_CBOR;
    if (!cbor_read_map(&d, &n))      return CTAP2_ERR_INVALID_CBOR;

    for (size_t i = 0; i < n; i++) {
        uint64_t key;
        if (cbor_peek(&d) != CBOR_T_UINT) return CTAP2_ERR_INVALID_CBOR;
        if (!cbor_read_uint(&d, &key))    return CTAP2_ERR_INVALID_CBOR;

        switch (key) {
            case 0x01:  /* rpId */
                if (cbor_peek(&d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
                if (!cbor_read_tstr(&d, &p->rp_id, &p->rp_id_len)) {
                    return CTAP2_ERR_INVALID_CBOR;
                }
                p->has_rp_id = true;
                break;

            case 0x02:  /* clientDataHash */
                if (cbor_peek(&d) != CBOR_T_BSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
                if (!cbor_read_bstr(&d, &p->client_data_hash, &p->client_data_hash_len)) {
                    return CTAP2_ERR_INVALID_CBOR;
                }
                p->has_client_data_hash = true;
                break;

            case 0x03:  /* allowList：记偏移，稍后单独挑选 */
                p->allow_off = d.pos;
                p->has_allow = true;
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;

            case 0x04:  /* extensions：不支持任何扩展，按规范忽略 */
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;

            case 0x05: {
                uint8_t st = ga_parse_options(&d, p);
                if (st != CTAP2_OK) return st;
                break;
            }

            case 0x06:  /* pinAuth */
                p->pin_present = true;
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;

            case 0x07:  /* pinProtocol */
                p->pin_protocol_present = true;
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;

            default:
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
                break;
        }
    }

    if (!cbor_dec_done(&d)) return CTAP2_ERR_INVALID_CBOR;
    return CTAP2_OK;
}

/**
 * @brief 从 allowList 中挑出一条属于本设备的凭据
 *
 * @details
 * 传入参数：
 *   - body / body_len: [in] 请求体
 *   - p: [in] 解析结果（用其 allow_off / has_allow）
 *   - mkek: [in] 主密钥
 *   - rp_hash: [in] 本次请求 rpId 的 SHA-256
 *   - out_cid / out_cid_len: [out] 选中凭据的 ID（指向原缓冲区，不做拷贝）
 *   - out_priv: [out] 该凭据的私钥标量
 * 做哪些处理：按顺序逐个取出描述符的 id 字段并尝试解封。
 *            - 解封失败：该凭据不是本设备签发的（绝大多数情况），跳过；
 *            - 解封成功但 rpIdHash 不符：是别的 rp 的凭据，跳过——这条检查
 *              正是把 rpIdHash 封进凭据 ID 的意义所在，它挡住了"把 A 站的
 *              凭据 ID 拿到 B 站去用"这种挪用；
 *            - 解封成功且 rpIdHash 相符：即选中，返回第一个命中项。
 *            取第一个而不是最后一个，是为了让同一次请求的选结果可复现。
 *
 *            allowList 缺失或为空都返回 NO_CREDENTIALS：这两种情况在规范里
 *            都表示"用本设备上该 rp 的任意可发现凭据"，而本实现不做常驻凭据
 *            （GetInfo 里 rk=false），设备上根本不存在可枚举的凭据。这里如实
 *            回答"没有"，而不是随便挑一条。
 * 返回哪些值：
 *   - CTAP2_OK: 选中，out_* 有效
 *   - CTAP2_ERR_NO_CREDENTIALS: 没有属于本设备且匹配该 rp 的凭据
 *   - 其余: 结构非法
 */
static uint8_t ga_select_credential(const uint8_t *body, size_t body_len,
                                    const ga_params_t *p,
                                    const uint8_t mkek[CTAP2_MKEK_LEN],
                                    const uint8_t rp_hash[CTAP2_SHA256_LEN],
                                    const uint8_t **out_cid, size_t *out_cid_len,
                                    uint8_t out_priv[CTAP2_P256_SCALAR_LEN]) {
    if (!p->has_allow) {
        return CTAP2_ERR_NO_CREDENTIALS;
    }

    cbor_dec_t d;
    cbor_dec_init(&d, body + p->allow_off, body_len - p->allow_off);

    size_t n;
    if (cbor_peek(&d) != CBOR_T_ARRAY) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
    if (!cbor_read_array(&d, &n))      return CTAP2_ERR_INVALID_CBOR;

    for (size_t i = 0; i < n; i++) {
        size_t m;
        if (cbor_peek(&d) != CBOR_T_MAP) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
        if (!cbor_read_map(&d, &m))      return CTAP2_ERR_INVALID_CBOR;

        for (size_t j = 0; j < m; j++) {
            const uint8_t *k; size_t klen;
            if (cbor_peek(&d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
            if (!cbor_read_tstr(&d, &k, &klen)) return CTAP2_ERR_INVALID_CBOR;

            if (tstr_eq(k, klen, "id")) {
                const uint8_t *cid; size_t clen;
                if (cbor_peek(&d) != CBOR_T_BSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
                if (!cbor_read_bstr(&d, &cid, &clen)) return CTAP2_ERR_INVALID_CBOR;

                uint8_t priv[CTAP2_P256_SCALAR_LEN];
                uint8_t rp_of_cred[CTAP2_SHA256_LEN];

                if (ctap2_cred_id_open(mkek, cid, clen, priv, rp_of_cred)) {
                    if (memcmp(rp_of_cred, rp_hash, CTAP2_SHA256_LEN) == 0) {
                        memcpy(out_priv, priv, CTAP2_P256_SCALAR_LEN);
                        *out_cid     = cid;
                        *out_cid_len = clen;
                        memset(priv, 0, sizeof(priv));
                        return CTAP2_OK;
                    }
                    ESP_LOGW(TAG, "allowList 中有本设备签发但属于其它 rp 的凭据，跳过");
                }
                memset(priv, 0, sizeof(priv));
            } else {
                /* type / transports */
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
            }
        }
    }

    return CTAP2_ERR_NO_CREDENTIALS;
}

/**
 * @brief 组装断言用的 authData
 *
 * @details
 * 传入参数：
 *   - rp_hash: [in] rpId 的 SHA-256
 *   - out / cap: [out] 输出缓冲区及其容量
 *   - out_len: [out] 实际长度
 * 做哪些处理：按 CTAP2 规定依次写入 rpIdHash(32) || flags(1) || signCount(4, 大端)。
 *   flags 取 0x01，即只置 UP 位。与 MakeCredential 的差别在于断言不带凭据数据，
 *   故 AT 位必须为 0、后面也不跟 aaguid 与 COSE 公钥——公钥平台早就在注册时存下了。
 *   signCount 同样恒为 0，原因见 ctap2_credential.h 的说明。
 * 返回哪些值：
 *   - CTAP2_OK: 成功
 *   - CTAP2_ERR_PROCESSING: 缓冲区不足
 */
static uint8_t ga_build_auth_data(const uint8_t rp_hash[CTAP2_SHA256_LEN],
                                  uint8_t *out, size_t cap, size_t *out_len) {
    if (cap < CTAP2_SHA256_LEN + 1 + 4) {
        return CTAP2_ERR_PROCESSING;
    }

    size_t n = 0;
    memcpy(out + n, rp_hash, CTAP2_SHA256_LEN); n += CTAP2_SHA256_LEN;

    out[n++] = 0x01;                            /* UP */
    out[n++] = 0x00;                            /* signCount = 0，大端 */
    out[n++] = 0x00;
    out[n++] = 0x00;
    out[n++] = 0x00;

    *out_len = n;
    return CTAP2_OK;
}

/**
 * @brief 处理 authenticatorGetAssertion
 *
 * @details
 * 传入参数：
 *   - body / body_len: [in] 命令字节之后的 CBOR 请求体
 *   - resp / cap: [out] 输出缓冲区及其容量
 *   - out_len: [out] 净荷长度
 * 做哪些处理：
 *   1. 解析请求并校验必需字段与取值范围
 *   2. 校验 PIN 相关字段与选项
 *   3. 载入主密钥，计算 rpIdHash
 *   4. 在 allowList 中挑选属于本设备且属于该 rp 的凭据（顺便解出私钥）
 *   5. 请求用户到场确认（按键），超时或拒绝即中止
 *   6. 组装 authData，对 SHA-256(authData || clientDataHash) 做 ECDSA 签名
 *   7. 输出 credential / authData / signature 三项
 *
 * 两处刻意的取舍：
 *   - options.up 显式置为 false 时返回 CTAP2_ERR_UP_REQUIRED 而不是照办。
 *     规范允许认证器不做用户到场测试，但"不按一下就能拿到签名"意味着平台上
 *     任何一个网页都能静默调用本设备。本实现从不放弃用户到场，因此选择拒绝，
 *     让平台改用 up=true 重试，而不是悄悄降级。与本文件其它地方的原则一致：
 *     宁可返回错误，也不退化成更弱的安全语义。
 *     选用 UP_REQUIRED 而非 INVALID_OPTION 有实际后果，见该分支处的说明。
 *   - 响应里不带 user 与 numberOfCredentials。前者是因为无状态设计根本不存
 *     用户信息（非可发现凭据场景下平台本来就自己知道用户是谁），后者只对
 *     可发现凭据有意义。两者都是可选字段。
 * 返回哪些值：
 *   - CTAP2_OK: 成功
 *   - CTAP2_ERR_MISSING_PARAMETER: 缺少 rpId / clientDataHash，或有 pinProtocol 无 pinAuth
 *   - CTAP1_ERR_INVALID_PARAMETER: 字段取值超出允许范围
 *   - CTAP2_ERR_UNSUPPORTED_OPTION: 请求带 pinAuth，但本实现未声明 clientPin
 *   - CTAP2_ERR_INVALID_OPTION: 请求 uv=true
 *   - CTAP2_ERR_UP_REQUIRED: 请求 up=false，请平台改用 up=true 重试
 *   - CTAP2_ERR_NO_CREDENTIALS: allowList 中没有本设备为该 rp 签发的凭据
 *   - CTAP2_ERR_OPERATION_DENIED: 用户拒绝，或未注入到场回调
 *   - CTAP2_ERR_USER_ACTION_TIMEOUT: 等待用户到场超时
 *   - CTAP2_ERR_PROCESSING: 主密钥不可用、签名失败或编码失败
 */
static uint8_t ctap2_cmd_get_assertion(const uint8_t *body, size_t body_len,
                                       uint8_t *resp, size_t cap, size_t *out_len) {
    ga_params_t p;
    uint8_t     mkek[CTAP2_MKEK_LEN];
    uint8_t     priv[CTAP2_P256_SCALAR_LEN];
    uint8_t     rp_hash[CTAP2_SHA256_LEN];
    uint8_t     auth_data[GA_AUTH_DATA_MAX];
    uint8_t     to_sign[GA_SIGN_INPUT_MAX];
    uint8_t     digest[CTAP2_SHA256_LEN];
    uint8_t     sig[CTAP2_P256_SIG_LEN];   /* DER 长度可变，故另外记长度 */
    size_t      sig_len = 0;

    const uint8_t *cid     = NULL;
    size_t         cid_len = 0;

    memset(mkek, 0, sizeof(mkek));
    memset(priv, 0, sizeof(priv));
    memset(sig, 0, sizeof(sig));

    /* ---- 1. 解析与必需字段 ---- */
    uint8_t st = ga_parse(body, body_len, &p);
    if (st != CTAP2_OK) {
        return st;
    }

    if (!p.has_rp_id || !p.has_client_data_hash) {
        ESP_LOGW(TAG, "缺少必需参数 (rp=%d cdh=%d)", p.has_rp_id, p.has_client_data_hash);
        return CTAP2_ERR_MISSING_PARAMETER;
    }
    if (p.client_data_hash_len != CTAP2_SHA256_LEN) {
        ESP_LOGW(TAG, "clientDataHash 长度应为 32，实际 %zu", p.client_data_hash_len);
        return CTAP1_ERR_INVALID_PARAMETER;
    }
    if (p.rp_id_len == 0 || p.rp_id_len > GA_RP_ID_MAX) {
        ESP_LOGW(TAG, "rpId 长度非法: %zu", p.rp_id_len);
        return CTAP1_ERR_INVALID_PARAMETER;
    }
    /* 与 makeCredential 同一条策略（见该处注释）：非 LDH 字节直接拒绝。 */
    if (!ctap2_rp_id_is_ldh(p.rp_id, p.rp_id_len)) {
        ESP_LOGW(TAG, "rpId 含非 LDH 字符，拒绝（长度 %zu）", p.rp_id_len);
        return CTAP2_ERR_INVALID_CBOR;
    }

    /* ---- 2. PIN 与选项 ---- */
    if (p.pin_present) {
        ESP_LOGW(TAG, "请求带 pinAuth，但本实现未声明 clientPin");
        return CTAP2_ERR_UNSUPPORTED_OPTION;
    }
    if (p.pin_protocol_present) {
        ESP_LOGW(TAG, "请求带 pinProtocol 却无 pinAuth");
        return CTAP2_ERR_MISSING_PARAMETER;
    }
    if (p.uv_requested) {
        ESP_LOGW(TAG, "平台请求用户验证(uv)，本实现不支持");
        return CTAP2_ERR_INVALID_OPTION;
    }
    if (p.up_false) {
        /* 与 MakeCredential 同理：回 UP_REQUIRED 而不是 INVALID_OPTION。
           这一条尤其要紧——Chrome 的条件式 UI（自动填充里的通行密钥列表）正是
           用 up=false 的 GetAssertion 来问"这台设备里有没有可用的凭据"，
           回错状态码会让整条登录流程走进错误分支。 */
        ESP_LOGI(TAG, "平台请求不做用户到场(up=false)，回复 UP_REQUIRED 请其改用 up=true");
        return CTAP2_ERR_UP_REQUIRED;
    }

    /* ---- 3. 主密钥与 rpIdHash ---- */
    if (!s_mkek_load_fn || !s_mkek_load_fn(mkek)) {
        ESP_LOGE(TAG, "主密钥不可用：集成方是否已注入载入回调并完成首次供给？");
        return CTAP2_ERR_PROCESSING;
    }

    if (!ctap2_sha256(p.rp_id, p.rp_id_len, rp_hash)) {
        memset(mkek, 0, sizeof(mkek));
        return CTAP2_ERR_PROCESSING;
    }

    /* ---- 4. 挑选凭据（同时解出私钥）---- */
    st = ga_select_credential(body, body_len, &p, mkek, rp_hash,
                              &cid, &cid_len, priv);
    memset(mkek, 0, sizeof(mkek));
    if (st != CTAP2_OK) {
        memset(priv, 0, sizeof(priv));
        /* 只对"确实没有"这一种情况打这条日志：结构非法的返回码另有含义，
           混在同一句话里会让人以为请求格式没问题。 */
        if (st == CTAP2_ERR_NO_CREDENTIALS) {
            ESP_LOGW(TAG, "无可匹配凭据（allowList 中无本设备为该 rp 签发的凭据）");
        }
        return st;
    }

    /* ---- 5. 用户到场 ---- */
    /* 与 MakeCredential 同理：回调缺失必须拒绝而不是放行 */
    if (!s_up_fn) {
        memset(priv, 0, sizeof(priv));
        ESP_LOGE(TAG, "未注入用户到场回调，拒绝签名");
        return CTAP2_ERR_OPERATION_DENIED;
    }

    ESP_LOGI(TAG, "等待用户确认（BOOT 键），最长 %d ms", CTAP2_UP_TIMEOUT_MS);
    const ctap2_up_request_t up_req = {
        .op            = CTAP2_UP_OP_GET_ASSERTION,
        .rp_id         = p.rp_id,
        .rp_id_len     = p.rp_id_len,
        .user_name     = NULL,      /* GetAssertion 的请求里没有用户名 */
        .user_name_len = 0,
        .timeout_ms    = CTAP2_UP_TIMEOUT_MS,
    };
    st = up_result_to_status(s_up_fn(&up_req));
    if (st != CTAP2_OK) {
        memset(priv, 0, sizeof(priv));
        ESP_LOGW(TAG, "用户未确认，状态码 0x%02X", st);
        return st;
    }

    /* ---- 6. authData 与签名 ---- */
    size_t ad_len = 0;
    st = ga_build_auth_data(rp_hash, auth_data, sizeof(auth_data), &ad_len);
    if (st != CTAP2_OK) {
        memset(priv, 0, sizeof(priv));
        return st;
    }

    memcpy(to_sign, auth_data, ad_len);
    memcpy(to_sign + ad_len, p.client_data_hash, CTAP2_SHA256_LEN);

    bool ok = ctap2_sha256(to_sign, ad_len + CTAP2_SHA256_LEN, digest);
    memset(to_sign, 0, ad_len + CTAP2_SHA256_LEN);
    if (!ok) {
        memset(priv, 0, sizeof(priv));
        return CTAP2_ERR_PROCESSING;
    }

    bool signed_ok = ctap2_p256_sign(priv, digest, sig, &sig_len);

    /* 私钥的明文到此为止，后续路径不再需要 */
    memset(priv, 0, sizeof(priv));
    memset(digest, 0, sizeof(digest));

    if (!signed_ok) {
        ESP_LOGE(TAG, "ECDSA 签名失败");
        return CTAP2_ERR_PROCESSING;
    }

    /* ---- 7. 响应 ---- */
    cbor_enc_t e;
    cbor_enc_init(&e, resp, cap);
    cbor_enc_map_begin(&e);

    cbor_enc_uint(&e, 0x01);                            /* credential */
    cbor_enc_map_begin(&e);
    /* 规范序按"编码后字节序"排：'id'(3 字节) 在 'type'(5 字节) 之前 */
    cbor_enc_tstr(&e, "id");   cbor_enc_bstr(&e, cid, cid_len);
    cbor_enc_tstr(&e, "type"); cbor_enc_tstr(&e, "public-key");
    cbor_enc_map_end(&e);

    cbor_enc_uint(&e, 0x02); cbor_enc_bstr(&e, auth_data, ad_len);
    cbor_enc_uint(&e, 0x03); cbor_enc_bstr(&e, sig, sig_len);

    cbor_enc_map_end(&e);

    if (!cbor_enc_ok(&e)) {
        ESP_LOGE(TAG, "组装 GetAssertion 响应失败（缓冲区 %zu 字节）", cap);
        return CTAP2_ERR_PROCESSING;
    }

    *out_len = cbor_enc_len(&e);
    ESP_LOGI(TAG, "已生成断言：rp='%.*s' 凭据 %zu 字节 签名 %zu 字节(DER)",
             (int)p.rp_id_len, (const char *)p.rp_id, cid_len, sig_len);
    return CTAP2_OK;
}

/* ========================================================================= */
/*                                命令分发                                   */
/* ========================================================================= */

uint8_t ctap2_process(const uint8_t *req, size_t req_len,
                      uint8_t *resp, size_t resp_cap, size_t *resp_len) {
    if (!req || !resp || !resp_len || req_len < 1) {
        return CTAP1_ERR_INVALID_LENGTH;
    }

    const uint8_t  cmd  = req[0];
    const uint8_t *body = req + 1;
    size_t         body_len = req_len - 1;  /* GetInfo 分支会归一化它 */

    *resp_len = 0;

    switch (cmd) {
        case CTAP2_CMD_GET_INFO:
            /* 规范规定 GetInfo 无参数。容忍部分客户端发送的空映射，其余一律拒绝。 */
            if (body_len == 1 && body[0] == 0xA0) {
                body_len = 0;
            }
            if (body_len != 0) {
                return CTAP1_ERR_INVALID_LENGTH;
            }
            return ctap2_cmd_get_info(resp, resp_cap, resp_len);

        case CTAP2_CMD_MAKE_CREDENTIAL:
            if (body_len == 0) {
                return CTAP1_ERR_INVALID_LENGTH;
            }
            return ctap2_cmd_make_credential(body, body_len, resp, resp_cap, resp_len);

        case CTAP2_CMD_GET_ASSERTION:
            if (body_len == 0) {
                return CTAP1_ERR_INVALID_LENGTH;
            }
            return ctap2_cmd_get_assertion(body, body_len, resp, resp_cap, resp_len);

        case CTAP2_CMD_CLIENT_PIN:
        case CTAP2_CMD_RESET:
        case CTAP2_CMD_GET_NEXT_ASSERTION:
        case CTAP2_CMD_SELECTION:
            /* 明确不在本轮范围内 */
            return CTAP1_ERR_INVALID_COMMAND;

        default:
            return CTAP1_ERR_INVALID_COMMAND;
    }
}
