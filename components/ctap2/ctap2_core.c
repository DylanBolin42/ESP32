/**
 * @file ctap2_core.c
 * @brief CTAP2 认证器核心实现（传输无关）
 */

#include "ctap2/ctap2.h"
#include "ctap2/ctap2_env.h"
#include "ctap2/cbor_min.h"
#include "ctap2/ctap2_text.h"

#include "ctap2_credential.h"   /* 私有头：无状态凭据 ID */
#include "ctap2_resident.h"     /* 私有头：常驻凭据记录格式与封装 */
#include "ctap2_ga_pending.h"   /* 私有头：getNextAssertion 状态机 */

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "CTAP2";

/* 公开头里的主密钥长度与内部定义必须一致。用编译期断言锁住，
   否则将来单独改动其中一处会变成运行期的静默内存越界。 */
_Static_assert(CTAP2_MASTER_KEY_LEN == CTAP2_MKEK_LEN,
               "CTAP2_MASTER_KEY_LEN 与 CTAP2_MKEK_LEN 不一致");

/* 槽位上限在两个头文件里各有一份：一份是协议层的度量（ctap2_resident.h），
   一份写在注入接口里（ctap2_env.h，集成方只看得到它）。锁住一致。 */
_Static_assert(CTAP2_ENV_MAX_SLOTS == CTAP2_STORE_MAX_SLOTS,
               "CTAP2_ENV_MAX_SLOTS 与 CTAP2_STORE_MAX_SLOTS 不一致");
_Static_assert(CTAP2_ENV_RECORD_MAX == CTAP2_STORE_RECORD_MAX,
               "CTAP2_ENV_RECORD_MAX 与 CTAP2_STORE_RECORD_MAX 不一致");

/* ========================================================================= */
/*                          由集成方注入的运行环境                            */
/* ========================================================================= */

static ctap2_user_presence_fn s_up_fn;
static ctap2_mkek_load_fn     s_mkek_load_fn;

/* 常驻凭据后端。整份结构体拷贝下来而不是只存指针：集成方常常是在函数里
   构造一个局部适配器再传进来，只存指针会立刻悬空。结构体本身只有几个指针，
   拷贝成本可以忽略。 */
static ctap2_cred_store_t s_cred_store;
static bool               s_has_cred_store;

/**
 * @brief 存储后端当前是否真的能用
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   - 从未注入 → 不可用；
 *   - 后端提供了 `is_usable` 且它返回 false → 不可用（例如分区挂载失败、
 *     需要重建）；
 *   - 其余 → 可用。
 * 返回哪些值：
 *   - true:  可以读写常驻凭据
 *   - false: 必须按"没有存储"处理（GetInfo 报 rk=false、拒绝 rk=true）
 *
 * @note 这个判断**不**用于 authenticatorReset。reset 恰恰要能在存储坏掉的
 *       时候工作——那是它唯一的用途。用可用性去挡 reset，会得到一个"回 OK
 *       却什么都没擦"的 reset，比直接报错还糟。
 */
static bool store_usable(void) {
    if (!s_has_cred_store) {
        return false;
    }
    if (s_cred_store.is_usable != NULL && !s_cred_store.is_usable(s_cred_store.ctx)) {
        return false;
    }
    return true;
}

void ctap2_set_user_presence_handler(ctap2_user_presence_fn fn) {
    s_up_fn = fn;
}

void ctap2_set_master_key_loader(ctap2_mkek_load_fn fn) {
    s_mkek_load_fn = fn;
}

void ctap2_set_credential_store(const ctap2_cred_store_t *store) {
    if (store == NULL) {
        memset(&s_cred_store, 0, sizeof(s_cred_store));
        s_has_cred_store = false;
        return;
    }
    /* 缺任何一个必选方法都当作"没注入"：一个半截的后端只会在运行期
       变成空指针调用。 */
    if (!store->alloc_slot || !store->put || !store->get ||
        !store->remove || !store->erase_all) {
        ESP_LOGE(TAG, "凭据存储后端缺少必选方法，按未注入处理");
        memset(&s_cred_store, 0, sizeof(s_cred_store));
        s_has_cred_store = false;
        return;
    }
    s_cred_store = *store;
    s_has_cred_store = true;
}

void ctap2_abort_pending(void) {
    ctap2_ga_pending_clear();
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
 *   - 0x04 options {"rk": ?, "up": true}：rk 的取值**取决于是否注入了凭据存储
 *     后端**，见 ctap2_set_credential_store() 的说明。不声明 clientPin（未实现），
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
    /* 规范序要求键递增：rk(0x72,0x6b) < up(0x75,0x70)。
       rk 如实反映能力：没有存储后端就必须报 false，否则平台会发起一份
       设备根本存不下的可发现凭据注册，最后以 KEY_STORE_FULL 收场。 */
    cbor_enc_tstr(&e, "rk"); cbor_enc_bool(&e, store_usable());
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
    const uint8_t *user_display_name;   /**< user.displayName：常驻凭据要存下来 */
    size_t         user_display_name_len;

    bool           has_client_data_hash;
    bool           has_rp_id;
    bool           has_user_id;
    bool           has_user_name;
    bool           has_user_display_name;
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
        } else if (tstr_eq(k, klen, "displayName")) {
            /* displayName 只在常驻凭据里有用：注册时存下来，登录时（allowList
               为空）原样回给平台，让账号选择器能显示"张三"而不是一串 id。 */
            if (cbor_peek(d) != CBOR_T_TSTR) return CTAP2_ERR_CBOR_UNEXPECTED_TYPE;
            if (!cbor_read_tstr(d, &p->user_display_name, &p->user_display_name_len)) {
                return CTAP2_ERR_INVALID_CBOR;
            }
            p->has_user_display_name = true;
        } else {
            /* icon */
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
 * 做哪些处理：逐个取出描述符的 id 字段，按**长度**分流到两条路径：
 *   - 93 字节 → 无状态：用主密钥解封。解封成功且 rpIdHash 相符，即说明该凭据
 *     就是本设备为同一 rp 签发的；
 *   - 16 字节 → 常驻：按 ID 里的槽位读出记录、解密，再要求记录里的 cred_id
 *     与请求逐字节相等、rpIdHash 相符。
 * 任一命中都必须返回 CREDENTIAL_EXCLUDED，否则平台会重复注册同一账号。
 * 两种都不匹配（绝大多数情况）正常跳过——那是别的认证器签发的凭据 ID。
 *
 * 常驻那一支为什么还要比较 cred_id：槽位在 reset 之后会被复用，只按槽位读
 * 会读到"另一个账号"的记录。cred_id 里那 13 字节随机正是为了这个比较。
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

                const ctap2_cred_kind_t kind = ctap2_cred_id_classify(cid, clen);

                if (kind == CTAP2_CRED_KIND_STATELESS) {
                    uint8_t priv[CTAP2_P256_SCALAR_LEN];
                    uint8_t rp_of_cred[CTAP2_SHA256_LEN];

                    if (ctap2_cred_id_open(mkek, cid, clen, priv, rp_of_cred)) {
                        bool same_rp = (memcmp(rp_of_cred, rp_hash, CTAP2_SHA256_LEN) == 0);
                        ctap2_secure_zero(priv, sizeof(priv));
                        if (same_rp) {
                            ESP_LOGI(TAG, "excludeList 命中：该 rp 的无状态凭据已存在于本设备");
                            return CTAP2_ERR_CREDENTIAL_EXCLUDED;
                        }
                    }
                    ctap2_secure_zero(priv, sizeof(priv));
                } else if (kind == CTAP2_CRED_KIND_RESIDENT && store_usable()) {
                    uint16_t slot = 0;
                    if (ctap2_resident_id_slot(cid, &slot)) {
                        ctap2_store_record_t  rec;
                        ctap2_resident_cred_t res;

                        const bool hit =
                            (s_cred_store.get(s_cred_store.ctx, slot, &rec) == CTAP2_STORE_OK) &&
                            ctap2_resident_open(mkek, rec.blob, rec.len, slot, &res) &&
                            (memcmp(res.cred_id, cid, CTAP2_RESIDENT_CRED_ID_LEN) == 0) &&
                            (memcmp(res.rp_id_hash, rp_hash, CTAP2_SHA256_LEN) == 0);

                        ctap2_secure_zero(&res, sizeof(res));
                        if (hit) {
                            ESP_LOGI(TAG, "excludeList 命中：该 rp 的常驻凭据已存在于本设备");
                            return CTAP2_ERR_CREDENTIAL_EXCLUDED;
                        }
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
    /* 按两条路径里更长的那个开：无状态的 93 字节。常驻路径只用前 16 字节。 */
    uint8_t     cred_id[CTAP2_CRED_ID_LEN];
    size_t      cred_id_len = 0;
    uint8_t     auth_data[MC_AUTH_DATA_MAX];

    uint8_t st;

    memset(mkek, 0, sizeof(mkek));
    memset(priv, 0, sizeof(priv));
    memset(cred_id, 0, sizeof(cred_id));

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
    /* 常驻凭据（rk=true）只有注入了存储后端才允许。未注入时保持与引入常驻
       凭据之前**完全相同**的行为（UNSUPPORTED_OPTION），而不是"收下请求、
       回一个成功、却没有真的存下任何东西"——后者会让平台保存一个设备上
       并不存在的凭据，直到下次登录才暴露。 */
    if (p.rk_requested && !store_usable()) {
        ESP_LOGW(TAG, "平台请求常驻凭据(rk)，但本构建未注入凭据存储，拒绝");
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
        ctap2_secure_zero(mkek, sizeof(mkek));
        return st;
    }

    /* ---- 4.5 常驻凭据的容量预检（必须在等用户按按键之前）----
       先查再等：让用户按一次键、然后换来"存储已满"，是一件完全可以避免的
       糟糕体验。顺带让 KEY_STORE_FULL 的用例能证明"根本没有调用过到场回调"。
       alloc_slot 只查询不预留；单任务执行下，从查到的这一刻到下方 put 之间
       不会有第二个请求插进来。 */
    uint16_t rk_slot = 0;
    if (p.rk_requested) {
        const ctap2_store_status_t slot_st =
            s_cred_store.alloc_slot(s_cred_store.ctx, &rk_slot);
        if (slot_st == CTAP2_STORE_FULL) {
            ESP_LOGW(TAG, "常驻凭据存储已满（上限 %u 条），拒绝签发",
                     (unsigned)CTAP2_STORE_MAX_SLOTS);
            ctap2_secure_zero(mkek, sizeof(mkek));
            return CTAP2_ERR_KEY_STORE_FULL;
        }
        if (slot_st != CTAP2_STORE_OK) {
            /* 读写失败不能伪装成"满了"：那会把排障引向"去删几条 passkey"，
               而真实原因是存储 IO。同一个底层故障在 put 路径上回的是
               PROCESSING，两条路径必须给出同一个结论。 */
            ESP_LOGE(TAG, "查询常驻凭据槽位失败（状态 %d），拒绝签发", (int)slot_st);
            ctap2_secure_zero(mkek, sizeof(mkek));
            return CTAP2_ERR_PROCESSING;
        }
    }

    /* ---- 5. 用户到场 ---- */
    /* 回调缺失时必须拒绝而不是放行：忘记注入回调的构建应当是"不可用"，
       而不是"无声地不安全"。 */
    if (!s_up_fn) {
        ctap2_secure_zero(mkek, sizeof(mkek));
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
        ctap2_secure_zero(mkek, sizeof(mkek));
        ESP_LOGW(TAG, "用户未确认，状态码 0x%02X", st);
        return st;
    }

    /* ---- 6. 生成密钥并决定凭据 ID ---- */
    uint8_t x[CTAP2_P256_SCALAR_LEN];
    uint8_t y[CTAP2_P256_SCALAR_LEN];

    if (!ctap2_p256_keygen(priv, x, y)) {
        ctap2_secure_zero(mkek, sizeof(mkek));
        return CTAP2_ERR_PROCESSING;
    }

    /* 缓冲区 cred_id / cred_id_len 在函数开头声明：两条路径共用 */

    if (p.rk_requested) {
        ctap2_resident_cred_t res;
        memset(&res, 0, sizeof(res));

        uint8_t rnd[CTAP2_RESIDENT_ID_RAND_LEN];
        if (!ctap2_random_bytes(rnd, sizeof(rnd))) {
            ctap2_secure_zero(mkek, sizeof(mkek));
            ctap2_secure_zero(priv, sizeof(priv));
            return CTAP2_ERR_PROCESSING;
        }
        ctap2_resident_id_make(rk_slot, rnd, res.cred_id);
        ctap2_secure_zero(rnd, sizeof(rnd));

        memcpy(res.priv, priv, CTAP2_P256_SCALAR_LEN);
        memcpy(res.rp_id_hash, rp_hash, CTAP2_SHA256_LEN);
        res.alg   = (int16_t)COSE_ALG_ES256;
        res.flags = CTAP2_RESIDENT_FLAG_RK;

        /* user.id 的长度已在校验阶段限到 64 字节以内 */
        res.user_id_len = (uint16_t)p.user_id_len;
        memcpy(res.user_id, p.user_id, p.user_id_len);

        /* 名字超过 64 字节就**不存**，而不是截断：截断可能切在 UTF-8 多字节
           字符中间，回给平台时就是一串非法文本。少一个显示名总比让浏览器
           解析失败好，凭据本身仍然完全可用。 */
        if (p.has_user_name) {
            if (p.user_name_len <= CTAP2_RESIDENT_STR_MAX) {
                res.has_user_name = true;
                res.user_name_len = (uint16_t)p.user_name_len;
                memcpy(res.user_name, p.user_name, p.user_name_len);
            } else {
                ESP_LOGW(TAG, "user.name 超过 %u 字节，不存入常驻凭据（凭据本身照常可用）",
                         (unsigned)CTAP2_RESIDENT_STR_MAX);
            }
        }
        if (p.has_user_display_name) {
            if (p.user_display_name_len <= CTAP2_RESIDENT_STR_MAX) {
                res.has_user_display_name = true;
                res.user_display_name_len = (uint16_t)p.user_display_name_len;
                memcpy(res.user_display_name, p.user_display_name,
                       p.user_display_name_len);
            } else {
                ESP_LOGW(TAG, "user.displayName 超过 %u 字节，不存入常驻凭据",
                         (unsigned)CTAP2_RESIDENT_STR_MAX);
            }
        }

        uint8_t blob[CTAP2_STORE_RECORD_MAX];
        size_t  blob_len = 0;

        /* seal 会清零 res.priv */
        const bool sealed = ctap2_resident_seal(mkek, rk_slot, &res,
                                                blob, sizeof(blob), &blob_len);

        ctap2_secure_zero(mkek, sizeof(mkek));
        ctap2_secure_zero(priv, sizeof(priv));

        if (!sealed) {
            ctap2_secure_zero(&res, sizeof(res));
            return CTAP2_ERR_PROCESSING;
        }

        ctap2_store_record_t rec;
        memset(&rec, 0, sizeof(rec));
        rec.slot = rk_slot;
        rec.len  = (uint16_t)blob_len;
        memcpy(rec.blob, blob, blob_len);
        ctap2_secure_zero(blob, sizeof(blob));

        const ctap2_store_status_t sst = s_cred_store.put(s_cred_store.ctx, &rec);
        const uint16_t uid_len = res.user_id_len;

        memcpy(cred_id, res.cred_id, CTAP2_RESIDENT_CRED_ID_LEN);
        cred_id_len = CTAP2_RESIDENT_CRED_ID_LEN;
        ctap2_secure_zero(&res, sizeof(res));
        ctap2_secure_zero(&rec, sizeof(rec));

        /* 写不进去就不能回成功：平台一旦收下这个 ID，就会认为设备上存着对应
           的凭据，而实际上没有——那要等到下一次登录才会暴露。 */
        if (sst != CTAP2_STORE_OK) {
            ESP_LOGE(TAG, "常驻凭据写入失败（状态 %d），不返回凭据 ID", (int)sst);
            return (sst == CTAP2_STORE_FULL) ? CTAP2_ERR_KEY_STORE_FULL
                                             : CTAP2_ERR_PROCESSING;
        }

        ESP_LOGI(TAG, "已签发常驻凭据：槽位 %u，user.id %u 字节",
                 (unsigned)rk_slot, (unsigned)uid_len);
    } else {
        /* 无状态路径：与引入常驻凭据之前逐字节一致，平台上已保存的那批
           93 字节凭据 ID 因此继续有效。 */
        const bool wrapped = ctap2_cred_id_create(mkek, priv, rp_hash, cred_id);

        ctap2_secure_zero(mkek, sizeof(mkek));
        ctap2_secure_zero(priv, sizeof(priv));

        if (!wrapped) {
            return CTAP2_ERR_PROCESSING;
        }
        cred_id_len = sizeof(cred_id);
    }

    /* ---- 7. authData 与响应 ---- */
    size_t ad_len = 0;
    st = mc_build_auth_data(rp_hash, cred_id, cred_id_len, x, y,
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
    ESP_LOGI(TAG, "已签发凭据：rp='%.*s' 凭据 ID %zu 字节%s",
             (int)p.rp_id_len, (const char *)p.rp_id, cred_id_len,
             p.rk_requested ? "（常驻）" : "（无状态）");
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
 * @brief 组装断言用的 authData
 *
 * @details
 * 传入参数：
 *   - rp_hash: [in] rpId 的 SHA-256
 *   - flags:   [in] 标志字节（bit0 UP，将来 bit2 UV）
 *   - out / cap: [out] 输出缓冲区及其容量
 *   - out_len: [out] 实际长度
 * 做哪些处理：按 CTAP2 规定依次写入 rpIdHash(32) || flags(1) || signCount(4, 大端)。
 *   断言不带凭据数据，故 AT 位必须为 0、后面也不跟 aaguid 与 COSE 公钥——
 *   公钥平台早就在注册时存下了。
 *   signCount 恒为 0。无状态凭据没有可持久化的地方（凭据 ID 由平台原样保存，
 *   认证器无法在断言时改写它）；常驻凭据虽然有地方存，但**故意不维护**：
 *   每次断言都写一次 flash 换来的只是"依赖计数器的 RP 能做克隆检测"，而同一个
 *   AAGUID 下的无状态凭据反正恒报 0，RP 早就不可能靠它做判断。WebAuthn 明确
 *   允许恒为 0（视作"该认证器不维护计数器"）。
 * 返回哪些值：
 *   - CTAP2_OK: 成功
 *   - CTAP2_ERR_PROCESSING: 缓冲区不足
 */
static uint8_t ga_build_auth_data(const uint8_t rp_hash[CTAP2_SHA256_LEN],
                                  uint8_t flags,
                                  uint8_t *out, size_t cap, size_t *out_len) {
    if (cap < CTAP2_SHA256_LEN + 1 + 4) {
        return CTAP2_ERR_PROCESSING;
    }

    size_t n = 0;
    memcpy(out + n, rp_hash, CTAP2_SHA256_LEN); n += CTAP2_SHA256_LEN;

    out[n++] = flags;
    out[n++] = 0x00;                            /* signCount = 0，大端 */
    out[n++] = 0x00;
    out[n++] = 0x00;
    out[n++] = 0x00;

    *out_len = n;
    return CTAP2_OK;
}

/** 断言响应里"选中了哪条凭据" */
typedef struct {
    bool           resident;        /**< 是否常驻（决定要不要回 user 字段） */
    uint8_t        priv[CTAP2_P256_SCALAR_LEN];
    uint8_t        cred_id[CTAP2_RESIDENT_CRED_ID_LEN]; /**< 常驻路径的 ID 存放处 */
    const uint8_t *cred_id_ptr;     /**< 两条路径统一用它：指向请求或上面的数组 */
    size_t         cred_id_len;

    /* 以下仅常驻路径有效，指针指向调用方的 ctap2_resident_cred_t */
    const uint8_t *user_id;
    uint16_t       user_id_len;
    const uint8_t *user_name;
    uint16_t       user_name_len;
    const uint8_t *user_display;
    uint16_t       user_display_len;
} ga_hit_t;

/** 组装一次断言的输入 */
typedef struct {
    const uint8_t *priv;
    const uint8_t *rp_id_hash;
    const uint8_t *client_data_hash;
    uint8_t        flags;

    const uint8_t *cred_id;
    size_t         cred_id_len;

    /* user 字段：user_id 为 NULL 表示不输出（有 allowList 的断言不带 user） */
    const uint8_t *user_id;
    uint16_t       user_id_len;
    const uint8_t *user_name;
    uint16_t       user_name_len;
    const uint8_t *user_display;
    uint16_t       user_display_len;

    /* numberOfCredentials：<= 1 时不输出（规范只为"多于一条"定义该字段） */
    int            num_credentials;
} ga_assert_t;

/**
 * @brief 组装一条断言响应并签名
 *
 * @details
 * 传入参数：
 *   - a: [in] 断言参数（见 ga_assert_t）
 *   - resp / cap: [out] 输出缓冲区及其容量
 *   - out_len: [out] 净荷长度
 * 做哪些处理：
 *   1. 组装 authData（rpIdHash || flags || signCount）；
 *   2. 对 SHA-256(authData || clientDataHash) 做 ECDSA 签名（DER 编码）；
 *   3. 按规范序输出 0x01 credential、0x02 authData、0x03 signature，
 *      以及可选的 0x04 user、0x05 numberOfCredentials。
 *
 *   user 映射内部的键序必须手工写对：id(0x62) < name(0x64) < displayName(0x6b)，
 *   这是**编码后字节**的比较结果，不是字母序也不是长度序。
 * 返回哪些值：
 *   - CTAP2_OK: 成功
 *   - CTAP2_ERR_PROCESSING: 签名失败或缓冲区不足
 */
static uint8_t ga_emit(const ga_assert_t *a, uint8_t *resp, size_t cap,
                       size_t *out_len) {
    uint8_t auth_data[GA_AUTH_DATA_MAX];
    uint8_t to_sign[GA_SIGN_INPUT_MAX];
    uint8_t digest[CTAP2_SHA256_LEN];
    uint8_t sig[CTAP2_P256_SIG_LEN];
    size_t  sig_len = 0;

    size_t ad_len = 0;
    uint8_t st = ga_build_auth_data(a->rp_id_hash, a->flags,
                                    auth_data, sizeof(auth_data), &ad_len);
    if (st != CTAP2_OK) {
        return st;
    }

    memcpy(to_sign, auth_data, ad_len);
    memcpy(to_sign + ad_len, a->client_data_hash, CTAP2_SHA256_LEN);

    const bool hashed = ctap2_sha256(to_sign, ad_len + CTAP2_SHA256_LEN, digest);
    ctap2_secure_zero(to_sign, sizeof(to_sign));
    if (!hashed) {
        return CTAP2_ERR_PROCESSING;
    }

    if (!ctap2_p256_sign(a->priv, digest, sig, &sig_len)) {
        ctap2_secure_zero(digest, sizeof(digest));
        return CTAP2_ERR_PROCESSING;
    }
    ctap2_secure_zero(digest, sizeof(digest));

    cbor_enc_t e;
    cbor_enc_init(&e, resp, cap);
    cbor_enc_map_begin(&e);

    cbor_enc_uint(&e, 0x01);                            /* credential */
    cbor_enc_map_begin(&e);
    /* 规范序按"编码后字节序"排：'id'(3 字节) 在 'type'(5 字节) 之前 */
    cbor_enc_tstr(&e, "id");   cbor_enc_bstr(&e, a->cred_id, a->cred_id_len);
    cbor_enc_tstr(&e, "type"); cbor_enc_tstr(&e, "public-key");
    cbor_enc_map_end(&e);

    cbor_enc_uint(&e, 0x02); cbor_enc_bstr(&e, auth_data, ad_len);
    cbor_enc_uint(&e, 0x03); cbor_enc_bstr(&e, sig, sig_len);

    if (a->user_id != NULL) {
        cbor_enc_uint(&e, 0x04);                        /* user */
        cbor_enc_map_begin(&e);
        cbor_enc_tstr(&e, "id");
        cbor_enc_bstr(&e, a->user_id, a->user_id_len);
        if (a->user_name_len > 0) {
            cbor_enc_tstr(&e, "name");
            cbor_enc_tstr_n(&e, a->user_name, a->user_name_len);
        }
        if (a->user_display_len > 0) {
            cbor_enc_tstr(&e, "displayName");
            cbor_enc_tstr_n(&e, a->user_display, a->user_display_len);
        }
        cbor_enc_map_end(&e);
    }

    if (a->num_credentials > 1) {
        cbor_enc_uint(&e, 0x05);
        cbor_enc_uint(&e, (uint64_t)a->num_credentials);
    }

    cbor_enc_map_end(&e);

    if (!cbor_enc_ok(&e)) {
        ESP_LOGE(TAG, "组装 GetAssertion 响应失败（缓冲区 %zu 字节）", cap);
        return CTAP2_ERR_PROCESSING;
    }

    *out_len = cbor_enc_len(&e);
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
 *   - hit: [out] 命中凭据（私钥、ID；常驻时还带用户信息）
 *   - res: [out] 常驻凭据记录的暂存区。**调用方必须保证它的生命周期覆盖 hit
 *          的使用期**：hit->user_* 指向这里。
 * 做哪些处理：按平台给出的顺序逐个取出描述符的 id，先按**长度**分流：
 *
 *   - 93 字节 → 无状态：用主密钥解封。
 *       - 解封失败：该凭据不是本设备签发的（绝大多数情况），跳过；
 *       - 解封成功但 rpIdHash 不符：是别的 rp 的凭据，跳过——这条检查正是把
 *         rpIdHash 封进凭据 ID 的意义所在，它挡住了"把 A 站的凭据 ID 拿到
 *         B 站去用"这种挪用；
 *       - 解封成功且相符：命中。
 *   - 16 字节 → 常驻：按 ID 里的槽位读记录、解密，再要求记录里的 cred_id
 *     与请求逐字节相等、rpIdHash 相符。前者挡住"reset 之后槽位被复用，
 *     旧 ID 命中新凭据"。
 *   - 其它长度或标记不符：跳过，不报错（allowList 里混着别的认证器的 ID 是常态）。
 *
 * 取第一个命中而不是最后一个，是为了让同一次请求的结果可复现。
 * 返回哪些值：
 *   - CTAP2_OK: 选中，hit 有效
 *   - CTAP2_ERR_NO_CREDENTIALS: 没有属于本设备且匹配该 rp 的凭据
 *   - 其余: 结构非法
 */
static uint8_t ga_select_credential(const uint8_t *body, size_t body_len,
                                    const ga_params_t *p,
                                    const uint8_t mkek[CTAP2_MKEK_LEN],
                                    const uint8_t rp_hash[CTAP2_SHA256_LEN],
                                    ga_hit_t *hit,
                                    ctap2_resident_cred_t *res) {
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

                const ctap2_cred_kind_t kind = ctap2_cred_id_classify(cid, clen);

                if (kind == CTAP2_CRED_KIND_STATELESS) {
                    uint8_t priv[CTAP2_P256_SCALAR_LEN];
                    uint8_t rp_of_cred[CTAP2_SHA256_LEN];

                    if (ctap2_cred_id_open(mkek, cid, clen, priv, rp_of_cred)) {
                        if (memcmp(rp_of_cred, rp_hash, CTAP2_SHA256_LEN) == 0) {
                            memset(hit, 0, sizeof(*hit));
                            hit->resident    = false;
                            hit->cred_id_ptr = cid;
                            hit->cred_id_len = clen;
                            memcpy(hit->priv, priv, CTAP2_P256_SCALAR_LEN);
                            ctap2_secure_zero(priv, sizeof(priv));
                            return CTAP2_OK;
                        }
                        ESP_LOGW(TAG, "allowList 中有本设备签发但属于其它 rp 的凭据，跳过");
                    }
                    ctap2_secure_zero(priv, sizeof(priv));
                } else if (kind == CTAP2_CRED_KIND_RESIDENT && store_usable()) {
                    uint16_t slot = 0;
                    if (!ctap2_resident_id_slot(cid, &slot)) {
                        continue;
                    }

                    ctap2_store_record_t rec;
                    if (s_cred_store.get(s_cred_store.ctx, slot, &rec) != CTAP2_STORE_OK) {
                        continue;
                    }

                    memset(res, 0, sizeof(*res));
                    if (!ctap2_resident_open(mkek, rec.blob, rec.len, slot, res)) {
                        continue;
                    }
                    /* 槽位会复用：必须确认这一格确实是平台问的那一条 */
                    if (memcmp(res->cred_id, cid, CTAP2_RESIDENT_CRED_ID_LEN) != 0) {
                        ESP_LOGW(TAG, "常驻凭据槽位 %u 的 ID 与请求不符，跳过",
                                 (unsigned)slot);
                        continue;
                    }
                    if (memcmp(res->rp_id_hash, rp_hash, CTAP2_SHA256_LEN) != 0) {
                        ESP_LOGW(TAG, "常驻凭据属于其它 rp，跳过");
                        continue;
                    }

                    memset(hit, 0, sizeof(*hit));
                    hit->resident    = true;
                    hit->cred_id_len = CTAP2_RESIDENT_CRED_ID_LEN;
                    memcpy(hit->cred_id, res->cred_id, CTAP2_RESIDENT_CRED_ID_LEN);
                    hit->cred_id_ptr = hit->cred_id;
                    memcpy(hit->priv, res->priv, CTAP2_P256_SCALAR_LEN);

                    hit->user_id       = res->user_id;
                    hit->user_id_len   = res->user_id_len;
                    hit->user_name     = res->user_name;
                    hit->user_name_len = res->has_user_name ? res->user_name_len : 0;
                    hit->user_display  = res->user_display_name;
                    hit->user_display_len =
                        res->has_user_display_name ? res->user_display_name_len : 0;
                    return CTAP2_OK;
                }
            } else {
                /* type / transports */
                if (!cbor_skip(&d)) return CTAP2_ERR_INVALID_CBOR;
            }
        }
    }

    return CTAP2_ERR_NO_CREDENTIALS;
}

/**
 * @brief 枚举该 rp 的常驻凭据，并把第一条的完整内容取出来
 *
 * @details
 * 传入参数：
 *   - mkek:  [in] 主密钥
 *   - rp_hash: [in] 本次请求 rpId 的 SHA-256
 *   - first: [out] 第一条命中凭据的完整记录（含私钥）；无命中时不改
 *   - ids:   [out] 命中凭据的 ID 列表
 *   - count: [out] 命中条数（最多 CTAP2_MAX_PENDING_ASSERTIONS）
 * 做哪些处理：
 *   1. 逐个槽位读取记录；NOT_FOUND 是正常的空槽，跳过；
 *   2. 单格读取失败或解密失败只跳过该格，**不放弃整次枚举**——否则一条坏记录
 *      会让用户彻底登录不上，而少列一条他只是找不到那个账号；
 *   3. 只收 rpIdHash 相符的记录；
 *   4. 收满 CTAP2_MAX_PENDING_ASSERTIONS 条即停止：我们只承诺给出这么多，
 *      numberOfCredentials 也就报这么多，平台不会来取第 9 条。
 *
 * 为什么 count 要按"能给出的条数"计而不是"设备里总共有多少"：规范允许
 * numberOfCredentials 只描述本次响应里可用的凭据数，而谎报更大的值会让平台
 * 账户选择器显示不存在的条目，并在用户点选时收到 NOT_ALLOWED。
 * 返回哪些值：
 *   - CTAP2_OK: 至少命中一条，first / ids / count 有效
 *   - CTAP2_ERR_NO_CREDENTIALS: 该 rp 在本设备上没有常驻凭据
 */
static uint8_t ga_scan_resident(
        const uint8_t mkek[CTAP2_MKEK_LEN],
        const uint8_t rp_hash[CTAP2_SHA256_LEN],
        ctap2_resident_cred_t *first,
        uint8_t ids[CTAP2_MAX_PENDING_ASSERTIONS][CTAP2_RESIDENT_CRED_ID_LEN],
        uint8_t *count) {
    *count = 0;

    if (!store_usable()) {
        return CTAP2_ERR_NO_CREDENTIALS;
    }

    for (uint16_t slot = 0; slot < CTAP2_STORE_MAX_SLOTS; slot++) {
        ctap2_store_record_t rec;
        const ctap2_store_status_t sst = s_cred_store.get(s_cred_store.ctx, slot, &rec);

        if (sst == CTAP2_STORE_NOT_FOUND) {
            continue;
        }
        if (sst != CTAP2_STORE_OK) {
            ESP_LOGW(TAG, "读取常驻凭据槽位 %u 失败，跳过", (unsigned)slot);
            continue;
        }

        ctap2_resident_cred_t res;
        memset(&res, 0, sizeof(res));
        if (!ctap2_resident_open(mkek, rec.blob, rec.len, slot, &res)) {
            ESP_LOGW(TAG, "常驻凭据槽位 %u 解密失败（记录损坏或主密钥已变），跳过",
                     (unsigned)slot);
            continue;
        }
        if (memcmp(res.rp_id_hash, rp_hash, CTAP2_SHA256_LEN) != 0) {
            ctap2_secure_zero(&res, sizeof(res));
            continue;
        }

        const bool is_first = (*count == 0);
        if (is_first) {
            *first = res;      /* 结构体拷贝，连私钥一起留下 */
        }
        memcpy(ids[*count], res.cred_id, CTAP2_RESIDENT_CRED_ID_LEN);
        (*count)++;
        if (!is_first) {
            ctap2_secure_zero(&res, sizeof(res));
        }

        if (*count >= CTAP2_MAX_PENDING_ASSERTIONS) {
            break;
        }
    }

    return (*count == 0) ? CTAP2_ERR_NO_CREDENTIALS : CTAP2_OK;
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
 *   4. 挑选凭据：
 *      - 有 allowList → 在其中挑一条（无状态或常驻都行）；
 *      - 无 allowList → 枚举该 rp 的常驻凭据（可发现凭据 / passkey 路径）
 *   5. 请求用户到场确认（按键），超时或拒绝即中止
 *   6. 组装 authData、签名、输出凭据与签名
 *   7. 可发现路径且多于一条时，建立 getNextAssertion 的待取状态
 *
 * 三处刻意的取舍：
 *   - options.up 显式置为 false 时返回 CTAP2_ERR_UP_REQUIRED 而不是照办。
 *     规范允许认证器不做用户到场测试，但"不按一下就能拿到签名"意味着平台上
 *     任何一个网页都能静默调用本设备。本实现从不放弃用户到场，因此选择拒绝，
 *     让平台改用 up=true 重试，而不是悄悄降级。
 *   - 有 allowList 的断言**不**返回 user 与 numberOfCredentials：规范只为
 *     可发现凭据定义这两个字段，平台此时本来就自己知道用户是谁。
 *   - 只有一条常驻凭据时不建立待取状态：平台没有"下一条"可取，建了只会让它
 *     多发一条注定失败的 getNextAssertion。
 * 返回哪些值：
 *   - CTAP2_OK: 成功
 *   - CTAP2_ERR_MISSING_PARAMETER: 缺少 rpId / clientDataHash，或有 pinProtocol 无 pinAuth
 *   - CTAP1_ERR_INVALID_PARAMETER: 字段取值超出允许范围
 *   - CTAP2_ERR_UNSUPPORTED_OPTION: 请求带 pinAuth，但本实现未声明 clientPin
 *   - CTAP2_ERR_INVALID_OPTION: 请求 uv=true
 *   - CTAP2_ERR_UP_REQUIRED: 请求 up=false，请平台改用 up=true 重试
 *   - CTAP2_ERR_NO_CREDENTIALS: 没有本设备为该 rp 签发的凭据
 *   - CTAP2_ERR_OPERATION_DENIED: 用户拒绝，或未注入到场回调
 *   - CTAP2_ERR_USER_ACTION_TIMEOUT: 等待用户到场超时
 *   - CTAP2_ERR_PROCESSING: 主密钥不可用、签名失败或编码失败
 */
static uint8_t ctap2_cmd_get_assertion(const uint8_t *body, size_t body_len,
                                       uint8_t *resp, size_t cap, size_t *out_len) {
    ga_params_t p;
    ga_hit_t    hit;
    /* 常驻记录暂存。hit.user_* 指向这里，所以它的生命周期必须覆盖 ga_emit()。 */
    ctap2_resident_cred_t res;
    uint8_t     mkek[CTAP2_MKEK_LEN];
    uint8_t     rp_hash[CTAP2_SHA256_LEN];
    uint8_t     ids[CTAP2_MAX_PENDING_ASSERTIONS][CTAP2_RESIDENT_CRED_ID_LEN];
    uint8_t     resident_count = 0;

    memset(mkek, 0, sizeof(mkek));
    memset(&hit, 0, sizeof(hit));
    memset(&res, 0, sizeof(res));
    memset(ids, 0, sizeof(ids));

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
        ctap2_secure_zero(mkek, sizeof(mkek));
        return CTAP2_ERR_PROCESSING;
    }

    /* ---- 4. 挑选凭据（同时解出私钥）---- */
    if (p.has_allow) {
        st = ga_select_credential(body, body_len, &p, mkek, rp_hash, &hit, &res);
    } else {
        st = ga_scan_resident(mkek, rp_hash, &res, ids, &resident_count);
        if (st == CTAP2_OK) {
            memset(&hit, 0, sizeof(hit));
            hit.resident     = true;
            hit.cred_id_len  = CTAP2_RESIDENT_CRED_ID_LEN;
            memcpy(hit.cred_id, res.cred_id, CTAP2_RESIDENT_CRED_ID_LEN);
            hit.cred_id_ptr  = hit.cred_id;
            memcpy(hit.priv, res.priv, CTAP2_P256_SCALAR_LEN);

            hit.user_id       = res.user_id;
            hit.user_id_len   = res.user_id_len;
            hit.user_name     = res.user_name;
            hit.user_name_len = res.has_user_name ? res.user_name_len : 0;
            hit.user_display  = res.user_display_name;
            hit.user_display_len =
                res.has_user_display_name ? res.user_display_name_len : 0;
        }
    }
    ctap2_secure_zero(mkek, sizeof(mkek));

    if (st != CTAP2_OK) {
        ctap2_secure_zero(&hit, sizeof(hit));
        ctap2_secure_zero(&res, sizeof(res));
        /* 只对"确实没有"这一种情况打这条日志：结构非法的返回码另有含义，
           混在同一句话里会让人以为请求格式没问题。 */
        if (st == CTAP2_ERR_NO_CREDENTIALS) {
            ESP_LOGW(TAG, "无可匹配凭据（%s）",
                     p.has_allow ? "allowList 中无本设备为该 rp 签发的凭据"
                                 : "该 rp 在本设备上没有常驻凭据");
        }
        return st;
    }

    /* ---- 5. 用户到场 ---- */
    /* 与 MakeCredential 同理：回调缺失必须拒绝而不是放行 */
    if (!s_up_fn) {
        ctap2_secure_zero(&hit, sizeof(hit));
        ctap2_secure_zero(&res, sizeof(res));
        ESP_LOGE(TAG, "未注入用户到场回调，拒绝签名");
        return CTAP2_ERR_OPERATION_DENIED;
    }

    ESP_LOGI(TAG, "等待用户确认（BOOT 键），最长 %d ms", CTAP2_UP_TIMEOUT_MS);
    const ctap2_up_request_t up_req = {
        .op            = CTAP2_UP_OP_GET_ASSERTION,
        .rp_id         = p.rp_id,
        .rp_id_len     = p.rp_id_len,
        /* 可发现路径下我们其实知道是哪个账号，把它显示出来：用户需要看清
           "我正在用哪个身份登录"，尤其在设备上有多个账号时。 */
        .user_name     = (!p.has_allow && hit.user_name_len > 0) ? hit.user_name : NULL,
        .user_name_len = (!p.has_allow) ? hit.user_name_len : 0,
        .timeout_ms    = CTAP2_UP_TIMEOUT_MS,
    };
    st = up_result_to_status(s_up_fn(&up_req));
    if (st != CTAP2_OK) {
        ctap2_secure_zero(&hit, sizeof(hit));
        ctap2_secure_zero(&res, sizeof(res));
        ESP_LOGW(TAG, "用户未确认，状态码 0x%02X", st);
        return st;
    }

    /* ---- 6. 组装 authData 与签名 ---- */
    ga_assert_t a;
    memset(&a, 0, sizeof(a));
    a.priv             = hit.priv;
    a.rp_id_hash       = rp_hash;
    a.client_data_hash = p.client_data_hash;
    a.flags            = 0x01;          /* 只置 UP；UV 位留给带 PIN 的阶段 */
    a.cred_id          = hit.cred_id_ptr;
    a.cred_id_len      = hit.cred_id_len;
    a.num_credentials  = -1;            /* 有 allowList 时不存在这个字段 */

    if (!p.has_allow) {
        a.user_id          = hit.user_id;
        a.user_id_len      = hit.user_id_len;
        a.user_name        = hit.user_name;
        a.user_name_len    = hit.user_name_len;
        a.user_display     = hit.user_display;
        a.user_display_len = hit.user_display_len;
        a.num_credentials  = resident_count;
    }

    st = ga_emit(&a, resp, cap, out_len);

    ctap2_secure_zero(hit.priv, sizeof(hit.priv));
    ctap2_secure_zero(&res, sizeof(res));

    if (st != CTAP2_OK) {
        return st;
    }

    /* ---- 7. 建立待取状态 ---- */
    if (!p.has_allow && resident_count > 1) {
        ctap2_ga_pending_t pend;
        memset(&pend, 0, sizeof(pend));
        pend.active = true;
        memcpy(pend.rp_id_hash, rp_hash, CTAP2_SHA256_LEN);
        memcpy(pend.client_data_hash, p.client_data_hash, CTAP2_SHA256_LEN);
        pend.flags  = a.flags;
        pend.count  = resident_count;
        pend.next   = 1;                /* 第 0 条刚刚返回过 */
        memcpy(pend.cred_ids, ids, sizeof(ids));
        ctap2_ga_pending_arm(&pend, esp_timer_get_time());
        ctap2_secure_zero(&pend, sizeof(pend));
    }

    ESP_LOGI(TAG, "已生成断言：rp='%.*s' 凭据 %zu 字节%s%s",
             (int)p.rp_id_len, (const char *)p.rp_id, hit.cred_id_len,
             hit.resident ? "（常驻）" : "（无状态）",
             (!p.has_allow && resident_count > 1) ? "，等待 getNextAssertion" : "");
    return CTAP2_OK;
}

/**
 * @brief 处理 authenticatorGetNextAssertion
 *
 * @details
 * 传入参数：
 *   - resp / cap: [out] 输出缓冲区及其容量
 *   - out_len: [out] 净荷长度
 * 做哪些处理：
 *   1. 取待取状态；没有（取尽 / 超时 / 被其它命令清除）→ NOT_ALLOWED；
 *   2. 依次取下一个 ID，读记录、解密、校验 cred_id 与 rpIdHash；
 *      遇到坏记录跳过而不是整条失败——枚举时能列出它就说明当时是好的；
 *   3. 用首条断言保存下来的 rpIdHash / clientDataHash / flags 组装并签名。
 *      **不重新等待用户到场**：用户已经为这一次登录按过键了。
 *
 * 响应里只有 credential / authData / signature 三项。规范明确 getNextAssertion
 * 不重复返回 user 与 numberOfCredentials。
 * 返回哪些值：
 *   - CTAP2_OK: 成功
 *   - CTAP2_ERR_NOT_ALLOWED: 没有可取的（含全部耗尽）
 *   - CTAP2_ERR_PROCESSING: 主密钥不可用或签名失败
 */
static uint8_t ctap2_cmd_get_next_assertion(uint8_t *resp, size_t cap,
                                            size_t *out_len) {
    const int64_t now = esp_timer_get_time();

    ctap2_ga_pending_t ctx;
    if (!ctap2_ga_pending_get(now, &ctx)) {
        ESP_LOGW(TAG, "getNextAssertion 无待取状态（已取尽、已超时，或被其它命令清除）");
        return CTAP2_ERR_NOT_ALLOWED;
    }

    if (!store_usable()) {
        ctap2_ga_pending_clear();
        return CTAP2_ERR_NOT_ALLOWED;
    }

    uint8_t mkek[CTAP2_MKEK_LEN];
    if (!s_mkek_load_fn || !s_mkek_load_fn(mkek)) {
        ctap2_ga_pending_clear();
        return CTAP2_ERR_PROCESSING;
    }

    uint8_t st = CTAP2_ERR_NOT_ALLOWED;
    uint8_t id[CTAP2_RESIDENT_CRED_ID_LEN];

    while (ctap2_ga_pending_take_next(now, id)) {
        uint16_t slot = 0;
        if (!ctap2_resident_id_slot(id, &slot)) {
            continue;
        }

        ctap2_store_record_t rec;
        if (s_cred_store.get(s_cred_store.ctx, slot, &rec) != CTAP2_STORE_OK) {
            continue;
        }

        ctap2_resident_cred_t res;
        memset(&res, 0, sizeof(res));
        if (!ctap2_resident_open(mkek, rec.blob, rec.len, slot, &res)) {
            continue;
        }
        if (memcmp(res.cred_id, id, CTAP2_RESIDENT_CRED_ID_LEN) != 0 ||
            memcmp(res.rp_id_hash, ctx.rp_id_hash, CTAP2_SHA256_LEN) != 0) {
            ctap2_secure_zero(&res, sizeof(res));
            continue;
        }

        ga_assert_t a;
        memset(&a, 0, sizeof(a));
        a.priv             = res.priv;
        a.rp_id_hash       = ctx.rp_id_hash;
        a.client_data_hash = ctx.client_data_hash;
        a.flags            = ctx.flags;
        a.cred_id          = id;
        a.cred_id_len      = CTAP2_RESIDENT_CRED_ID_LEN;
        a.user_id          = res.user_id;
        a.user_id_len      = res.user_id_len;
        a.user_name        = res.user_name;
        a.user_name_len    = res.has_user_name ? res.user_name_len : 0;
        a.user_display     = res.user_display_name;
        a.user_display_len = res.has_user_display_name ? res.user_display_name_len : 0;
        a.num_credentials  = -1;

        /* 这一条用掉就结束：一次 getNextAssertion 只返回一条断言 */
        st = ga_emit(&a, resp, cap, out_len);
        ctap2_secure_zero(&res, sizeof(res));
        break;
    }

    ctap2_secure_zero(mkek, sizeof(mkek));
    ctap2_secure_zero(&ctx, sizeof(ctx));
    ctap2_secure_zero(id, sizeof(id));
    return st;
}

/**
 * @brief 处理 authenticatorReset (0x07)
 *
 * @details
 * 传入参数：
 *   - resp / cap: [out] 不使用（本命令的响应没有净荷）
 *   - out_len: [out] 恒置 0
 * 做哪些处理：
 *   1. 要求用户到场——**必须先确认再擦除**，绝不"先擦再问"；
 *   2. 清空 getNextAssertion 的待取状态；
 *   3. 清空全部常驻凭据（若注入了存储后端）。
 *
 * **不碰 eFuse 与 MKEK**：那是不可逆的，清掉等于让设备永久报废。
 * **无状态凭据也不受影响**：它们的私钥自包含在平台保存的 93 字节 ID 里，
 * 设备这边根本没有可擦的东西。平台在收到 reset 成功后通常会按 AAGUID 删掉
 * 自己保存的凭据，但"克隆下来的旧 ID"在密码学上仍然有效——这是无状态设计
 * 的既有性质，不能假装 reset 是"全部吊销"。
 * 返回哪些值：
 *   - CTAP2_OK: 已清空
 *   - CTAP2_ERR_OPERATION_DENIED / USER_ACTION_TIMEOUT: 用户没有确认
 *   - CTAP2_ERR_PROCESSING: 存储擦除失败
 */
static uint8_t ctap2_cmd_reset(uint8_t *resp, size_t cap, size_t *out_len) {
    (void)resp;
    (void)cap;
    *out_len = 0;

    if (!s_up_fn) {
        ESP_LOGE(TAG, "未注入用户到场回调，拒绝 reset");
        return CTAP2_ERR_OPERATION_DENIED;
    }

    ESP_LOGW(TAG, "收到 authenticatorReset：等待用户确认（将清除本机全部常驻凭据）");
    const ctap2_up_request_t up_req = {
        .op            = CTAP2_UP_OP_RESET,
        .rp_id         = NULL,
        .rp_id_len     = 0,
        .user_name     = NULL,
        .user_name_len = 0,
        .timeout_ms    = CTAP2_UP_TIMEOUT_MS,
    };
    const uint8_t st = up_result_to_status(s_up_fn(&up_req));
    if (st != CTAP2_OK) {
        ESP_LOGW(TAG, "用户未确认 reset，状态码 0x%02X", st);
        return st;
    }

    ctap2_ga_pending_clear();

    /* 这里**刻意不判 store_usable()**：存储挂载失败时，设备上很可能仍躺着
       一批读不出来的常驻凭据，而 reset 正是唯一的清除手段。用可用性去挡
       它，会让平台收到"reset 成功"、删掉自己那一侧的句柄，设备上的记录
       却完好无损地留到下次启动——那些账号从此既用不了也删不掉。
       没有注入任何后端时才是真的无事可做（那种构建里也不可能存在常驻凭据）。 */
    if (s_has_cred_store &&
        s_cred_store.erase_all(s_cred_store.ctx) != CTAP2_STORE_OK) {
        ESP_LOGE(TAG, "清除常驻凭据失败");
        return CTAP2_ERR_PROCESSING;
    }

    ESP_LOGW(TAG, "reset 完成：常驻凭据已清除；eFuse 主密钥与无状态凭据不受影响");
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

    /* 除 getNextAssertion 之外的任何命令都作废待取状态：一次操作已经在做别的
       事情了，之前那次登录的"下一条断言"必须立刻失效。见 ctap2_ga_pending.h。 */
    if (cmd != CTAP2_CMD_GET_NEXT_ASSERTION) {
        ctap2_abort_pending();
    }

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

        case CTAP2_CMD_GET_NEXT_ASSERTION:
            /* 规范规定本命令无参数；与 GetInfo 一样容忍部分客户端发来的空映射 */
            if (body_len == 1 && body[0] == 0xA0) {
                body_len = 0;
            }
            if (body_len != 0) {
                return CTAP1_ERR_INVALID_LENGTH;
            }
            return ctap2_cmd_get_next_assertion(resp, resp_cap, resp_len);

        case CTAP2_CMD_RESET:
            /* authenticatorReset 同样无参数 */
            if (body_len == 1 && body[0] == 0xA0) {
                body_len = 0;
            }
            if (body_len != 0) {
                return CTAP1_ERR_INVALID_LENGTH;
            }
            return ctap2_cmd_reset(resp, resp_cap, resp_len);

        case CTAP2_CMD_CLIENT_PIN:
        case CTAP2_CMD_SELECTION:
            /* 明确不在本轮范围内 */
            return CTAP1_ERR_INVALID_COMMAND;

        default:
            return CTAP1_ERR_INVALID_COMMAND;
    }
}
