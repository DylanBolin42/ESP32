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

#include "mkek/mkek.h"

static const char *TAG = "CTAP2_GLUE";

/** 按键轮询间隔（毫秒） */
#define UP_POLL_MS 20

/** 按住超过这个时长即视为"拒绝" */
#define UP_DENY_HOLD_MS 3000

/** NVS 命名空间与键名。主密钥自本版本起由 eFuse 派生，这里的键只用于清除历史遗留的明文密钥。 */
#define CTAP2_NVS_NAMESPACE "ctap2"
#define CTAP2_NVS_KEY_MKEK  "mkek"

/* 两个组件各自定义了一份主密钥长度常量。锁住它们一致，否则 mkek_derive() 写满
   32 字节、而 ctap2 按另一个长度去读，会是运行期的静默越界。 */
_Static_assert(MKEK_LEN == CTAP2_MASTER_KEY_LEN,
               "MKEK_LEN 与 CTAP2_MASTER_KEY_LEN 不一致");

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
/*                    主密钥：eFuse 派生，清除历史明文密钥                      */
/* ========================================================================= */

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

/* ========================================================================= */
/*                                  初始化                                   */
/* ========================================================================= */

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
