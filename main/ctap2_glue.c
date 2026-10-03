/**
 * @file ctap2_glue.c
 * @brief 把 CTAP2 组件接到本板的具体环境上（用户到场 + 主密钥存储）
 * @details
 * ctap2 组件刻意不认识 NVS、也不认识 GPIO——它只暴露两个函数指针（见
 * ctap2/ctap2_env.h）。本文件就是那个"认识硬件"的地方，也是分层约束里
 * 允许认识两侧的唯一位置：它是组装点，不是某一层。
 *
 * 用户到场的交互约定（板上目前只有一颗 BOOT 键，故必须用时长区分意图）：
 *   - 在超时内**短按**（按下后在 3 秒内松开）  → 确认
 *   - 按下并**长按超过 3 秒**                  → 拒绝
 *   - 全程未按下                               → 超时
 *   - 主机撤销了这次请求（浏览器里点了取消）   → 立即放弃
 * 长按作为"拒绝"是刻意选的：拒绝是一个需要更有意识才能做出的动作，
 * 误触不会导致误确认，而误触导致误拒绝只是让用户重试一次。
 */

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

static const char *TAG = "CTAP2_GLUE";

/** 按键轮询间隔（毫秒） */
#define UP_POLL_MS 20

/** 按住超过这个时长即视为"拒绝" */
#define UP_DENY_HOLD_MS 3000

/** NVS 命名空间与键名 */
#define CTAP2_NVS_NAMESPACE "ctap2"
#define CTAP2_NVS_KEY_MKEK  "mkek"

/* ========================================================================= */
/*                            用户到场：BOOT 按键                            */
/* ========================================================================= */

/**
 * @brief 用户到场确认回调的实现
 *
 * @details
 * 传入参数：
 *   - timeout_ms: [in] 等待用户按下的最长时间
 * 做哪些处理：
 *   1. 以 UP_POLL_MS 为间隔轮询按键，直到超时或检测到按下
 *   2. 检测到按下后继续轮询，直到松开（记为确认）或按住超过 UP_DENY_HOLD_MS（记为拒绝）
 * 返回哪些值：
 *   - CTAP2_UP_CONFIRMED: 短按
 *   - CTAP2_UP_DENIED: 长按
 *   - CTAP2_UP_TIMEOUT: 超时未按下
 */
static ctap2_up_result_t glue_user_presence(uint32_t timeout_ms) {
    uint32_t waited = 0;

    /* 阶段一：等待按下。
       循环里同时盯主机的撤销：用户一点浏览器上的"取消"，主机就发
       CTAPHID_CANCEL，CTAPHID 任务把它记进标志位。若不理会，用户会看着一个
       已经取消的对话框再等满 30 秒，随后浏览器报的是超时——把"用户主动取消"
       说成"设备没反应"，是错误归因。 */
    while (waited < timeout_ms) {
        if (button_hal_is_pressed(BUTTON_BOOT)) {
            break;
        }
        if (ctaphid_cancel_requested()) {
            ESP_LOGI(TAG, "主机已撤销本次请求");
            return CTAP2_UP_CANCELLED;
        }
        vTaskDelay(pdMS_TO_TICKS(UP_POLL_MS));
        waited += UP_POLL_MS;
    }

    if (ctaphid_cancel_requested()) {
        return CTAP2_UP_CANCELLED;
    }

    if (!button_hal_is_pressed(BUTTON_BOOT)) {
        ESP_LOGW(TAG, "用户到场超时（等待 %u ms 未见按键）", (unsigned)timeout_ms);
        return CTAP2_UP_TIMEOUT;
    }

    /* 阶段二：等待松开，同时判断是否长按 */
    ESP_LOGI(TAG, "检测到 BOOT 键按下：松开为确认，按住超过 %d ms 为拒绝",
             UP_DENY_HOLD_MS);

    uint32_t held = 0;
    while (held < UP_DENY_HOLD_MS) {
        vTaskDelay(pdMS_TO_TICKS(UP_POLL_MS));
        held += UP_POLL_MS;
        if (!button_hal_is_pressed(BUTTON_BOOT)) {
            ESP_LOGI(TAG, "用户确认（按住 %u ms）", (unsigned)held);
            return CTAP2_UP_CONFIRMED;
        }
    }

    ESP_LOGW(TAG, "用户拒绝（按住超过 %d ms）", UP_DENY_HOLD_MS);
    return CTAP2_UP_DENIED;
}

/* ========================================================================= */
/*                          主密钥存储：NVS 单键                              */
/* ========================================================================= */

/**
 * @brief 从 NVS 读出主密钥
 *
 * @details
 * 传入参数：
 *   - out: [out] 32 字节输出
 * 做哪些处理：以只读方式打开命名空间并读取定长 blob，长度不符即视为未供给。
 * 返回哪些值：
 *   - true: 成功读出 32 字节
 *   - false: 命名空间/键不存在，或长度不符
 */
static bool glue_mkek_load(uint8_t out[CTAP2_MASTER_KEY_LEN]) {
    nvs_handle_t h;
    if (nvs_open(CTAP2_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }

    size_t    len = CTAP2_MASTER_KEY_LEN;
    esp_err_t err = nvs_get_blob(h, CTAP2_NVS_KEY_MKEK, out, &len);
    nvs_close(h);

    if (err != ESP_OK || len != CTAP2_MASTER_KEY_LEN) {
        return false;
    }
    return true;
}

/**
 * @brief 把主密钥写进 NVS
 *
 * @details
 * 传入参数：
 *   - key: [in] 32 字节主密钥
 * 做哪些处理：打开读写句柄、写入 blob、提交。
 * @note 当前直接以明文存放在 NVS 中。ESP-IDF 的 NVS 加密（nvs_sec_provider）
 *       与 eFuse HMAC 块方案都还没有接上，属于已知的待加固项：能物理读取
 *       flash 的人可以拿走主密钥。这不影响功能正确性，但影响安全等级，
 *       因此在此显式记录，避免被误当成"已经做好了"。
 * 返回哪些值：
 *   - true: 写入并提交成功
 *   - false: 打开、写入或提交失败
 */
static bool glue_mkek_save(const uint8_t key[CTAP2_MASTER_KEY_LEN]) {
    nvs_handle_t h;
    esp_err_t err = nvs_open(CTAP2_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "打开 NVS 命名空间失败: %s", esp_err_to_name(err));
        return false;
    }

    err = nvs_set_blob(h, CTAP2_NVS_KEY_MKEK, key, CTAP2_MASTER_KEY_LEN);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "写入主密钥失败: %s", esp_err_to_name(err));
        return false;
    }
    return true;
}

/* ========================================================================= */
/*                                  初始化                                   */
/* ========================================================================= */

/**
 * @brief 初始化 CTAP2 子系统并将其接到本板环境
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   1. 初始化 NVS（必要时擦除并重建，这是 IDF 的标准做法）
 *   2. 初始化 CTAP2 的密码学子系统
 *   3. 注入用户到场与主密钥载入两个回调
 *   4. 若 NVS 中尚无主密钥，生成一枚并持久化（首次启动供给）
 * 返回哪些值：
 *   - ESP_OK: 就绪
 *   - ESP_FAIL: NVS 或密码学初始化失败；此时 CTAP2 会拒绝签发凭据，
 *               不会退化成使用假密钥
 */
esp_err_t ctap2_glue_init(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS 分区需要重建: %s", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NVS 初始化失败: %s", esp_err_to_name(err));
        return ESP_FAIL;
    }

    if (!ctap2_init()) {
        ESP_LOGE(TAG, "CTAP2 密码学初始化失败");
        return ESP_FAIL;
    }

    ctap2_set_user_presence_handler(glue_user_presence);
    ctap2_set_master_key_loader(glue_mkek_load);

    uint8_t mkek[CTAP2_MASTER_KEY_LEN];
    if (glue_mkek_load(mkek)) {
        ESP_LOGI(TAG, "已载入既有主密钥");
    } else {
        ESP_LOGW(TAG, "首次启动：生成新的主密钥");
        if (!ctap2_provision_master_key(mkek)) {
            ESP_LOGE(TAG, "生成主密钥失败");
            return ESP_FAIL;
        }
        if (!glue_mkek_save(mkek)) {
            ESP_LOGE(TAG, "持久化主密钥失败");
            memset(mkek, 0, sizeof(mkek));
            return ESP_FAIL;
        }
    }
    memset(mkek, 0, sizeof(mkek));

    ESP_LOGI(TAG, "CTAP2 已接入本板环境（用户到场=BOOT 键，主密钥=NVS）");
    return ESP_OK;
}
