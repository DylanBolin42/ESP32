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
