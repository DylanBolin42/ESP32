/**
 * @file ctap2_core.c
 * @brief CTAP2 认证器核心实现（传输无关）
 */

#include "ctap2/ctap2.h"
#include "ctap2/cbor_min.h"

#include <string.h>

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
 *   - 0x0A algorithms [{kty:EC2, alg:ES256}]：只支持 ES256。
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
    cbor_enc_int(&e, 1); cbor_enc_int(&e, 2);   /* kty: EC2   */
    cbor_enc_int(&e, 3); cbor_enc_int(&e, -7);  /* alg: ES256 */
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
        case CTAP2_CMD_GET_ASSERTION:
            /* 尚未实现：见后续提交 */
            return CTAP1_ERR_INVALID_COMMAND;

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
