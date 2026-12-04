/**
 * @file ctap2_glue.c
 * @brief 把 CTAP2 组件接到本板的具体环境上（用户到场 + 主密钥 + 常驻凭据存储）
 * @details
 * ctap2 组件刻意不认识 NVS、也不认识 GPIO——它只暴露几组函数指针（见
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
#include "ctap2/ctap2_text.h"
#include "ctap2/ctaphid.h"

#include "hal_layer/button_hal.h"
#include "services/UIService.h"

#include "credstore/credstore.h"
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

/* 存储层与协议层对"多少条、一条多大"必须完全一致：槽位数决定了 KEY_STORE_FULL
   的边界，记录上限决定了 put 会不会把合法记录判成非法。 */
_Static_assert(CREDSTORE_MAX_SLOTS == CTAP2_ENV_MAX_SLOTS,
               "CREDSTORE_MAX_SLOTS 与 CTAP2_ENV_MAX_SLOTS 不一致");
_Static_assert(CREDSTORE_RECORD_MAX == CTAP2_ENV_RECORD_MAX,
               "CREDSTORE_RECORD_MAX 与 CTAP2_ENV_RECORD_MAX 不一致");

/* ========================================================================= */
/*                            用户到场：BOOT 按键                            */
/* ========================================================================= */

/**
 * @brief 用户到场确认回调的实现
 *
 * @details
 * 传入参数：
 *   - req: [in] 请求上下文（操作类型、rpId、用户名、超时）
 * 做哪些处理：
 *   1. 把请求净化后交给 UIService 显示确认弹窗（只置标志，不碰 lv_*）；
 *   2. 轮询按键、主机撤销、以及界面写入的决定，直到有结果；
 *   3. 结束时关闭弹窗。
 * 返回哪些值：
 *   - CTAP2_UP_CONFIRMED: 短按或界面确认
 *   - CTAP2_UP_DENIED: 长按或界面拒绝
 *   - CTAP2_UP_TIMEOUT: 超时未按下
 *   - CTAP2_UP_CANCELLED: 主机撤销
 */
static ctap2_up_result_t glue_user_presence(const ctap2_up_request_t *req) {
    const uint32_t timeout_ms = req->timeout_ms;

    ui_security_prompt_t ui = {0};
    switch (req->op) {
        case CTAP2_UP_OP_MAKE_CREDENTIAL:
            ui.op = UI_SECURITY_OP_MAKE_CREDENTIAL;
            break;
        case CTAP2_UP_OP_RESET:
            ui.op = UI_SECURITY_OP_RESET;
            break;
        case CTAP2_UP_OP_GET_ASSERTION:
        default:
            ui.op = UI_SECURITY_OP_GET_ASSERTION;
            break;
    }
    ctap2_display_sanitize(req->rp_id, req->rp_id_len, ui.rp_id, sizeof(ui.rp_id),
                           &ui.rp_id_truncated);
    if (req->user_name != NULL && req->user_name_len > 0) {
        /* 截断标志传 NULL 是有意的：用户名的字节上限是 64，而标签宽度
           (BOARD_LCD_WIDTH-80 = 288px) 在 Montserrat 24 下大约只放得下 20 个字符，
           LVGL 的 LV_LABEL_LONG_MODE_DOTS 一定先于字节上限触发，
           屏幕上看到的就是带省略号的截断串。rpId 不同——它就是那个窄标签之外的
           主角文本，所以它的截断要显式上报。 */
        ctap2_display_sanitize(req->user_name, req->user_name_len, ui.user_name,
                               sizeof(ui.user_name), NULL);
        ui.has_user_name = true;
    }
    ui.timeout_ms = timeout_ms;

    /* 显示失败不得让确认流程失效（spec 7.2）：弹窗起不来时 BOOT 键照常工作。 */
    if (ui_service_security_prompt_show(&ui) != ESP_OK) {
        ESP_LOGW(TAG, "安全弹窗请求失败，本次仅依靠 BOOT 键确认");
    }

    ctap2_up_result_t result = CTAP2_UP_TIMEOUT;
    uint32_t waited = 0;

    /* 提示出现时 BOOT 若已经被按住，先等它松开。
       最常见的情况是用户刚用 BOOT 把熄屏/深睡的设备唤醒；若直接进入下面的
       “等待按下”逻辑，这次唤醒键会被当成对本次请求的确认——用户还没看到
       提示，凭据就已经签了。只有提示出现后新按下的键才算数。 */
    while (button_hal_is_pressed(BUTTON_BOOT) && waited < timeout_ms) {
        if (ctaphid_cancel_requested()) {
            ESP_LOGI(TAG, "主机已撤销本次请求");
            result = CTAP2_UP_CANCELLED;
            goto done;
        }
        vTaskDelay(pdMS_TO_TICKS(UP_POLL_MS));
        waited += UP_POLL_MS;
    }

    /* 阶段一：等待按下。同时盯三件事：界面写入的决定、主机撤销、按键。 */
    while (waited < timeout_ms) {
        const ui_security_decision_t d = ui_service_security_prompt_take_decision();
        if (d == UI_SECURITY_DECISION_CONFIRM) { result = CTAP2_UP_CONFIRMED; goto done; }
        if (d == UI_SECURITY_DECISION_DENY)    { result = CTAP2_UP_DENIED;    goto done; }

        if (button_hal_is_pressed(BUTTON_BOOT)) {
            break;
        }
        if (ctaphid_cancel_requested()) {
            ESP_LOGI(TAG, "主机已撤销本次请求");
            result = CTAP2_UP_CANCELLED;
            goto done;
        }
        vTaskDelay(pdMS_TO_TICKS(UP_POLL_MS));
        waited += UP_POLL_MS;
    }

    if (ctaphid_cancel_requested()) {
        result = CTAP2_UP_CANCELLED;
        goto done;
    }

    if (!button_hal_is_pressed(BUTTON_BOOT)) {
        ESP_LOGW(TAG, "用户到场超时（等待 %u ms 未见按键）", (unsigned)timeout_ms);
        result = CTAP2_UP_TIMEOUT;
        goto done;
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
            result = CTAP2_UP_CONFIRMED;
            goto done;
        }
    }

    ESP_LOGW(TAG, "用户拒绝（按住超过 %d ms）", UP_DENY_HOLD_MS);
    result = CTAP2_UP_DENIED;

done:
    ui_service_security_prompt_dismiss();
    /* 结果反馈：确认 → 绿色对勾；用户拒绝 → 灰色拒绝手势。
       超时/主机撤销不显示结果——那两种情况下用户没有作出决定，
       显示 REJECTED 会把"没反应"错误归因成"用户拒绝"。 */
    if (result == CTAP2_UP_CONFIRMED) {
        ui_service_show_security_result(UI_RESULT_SUCCEED);
    } else if (result == CTAP2_UP_DENIED) {
        ui_service_show_security_result(UI_RESULT_REJECTED);
    }
    return result;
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
/*                    常驻凭据存储：credstore → ctap2 适配                    */
/* ========================================================================= */

/**
 * @brief 把 credstore 的 esp_err_t 翻译成 ctap2 的存储状态
 *
 * @details
 * 传入参数：
 *   - err: [in] esp_err_t
 * 做哪些处理：逐一映射。特意写成 switch 而不是"非 OK 一律 IO_ERROR"：
 *    "满了"与"读写出错"对协议层是不同的结论（前者回 KEY_STORE_FULL，
 *    后者回 PROCESSING），混成一种会让平台给出错误的提示。
 * 返回哪些值：对应的 ctap2_store_status_t
 */
static ctap2_store_status_t glue_map_store_err(esp_err_t err) {
    switch (err) {
        case ESP_OK:                return CTAP2_STORE_OK;
        case ESP_ERR_NOT_FOUND:     return CTAP2_STORE_NOT_FOUND;
        case ESP_ERR_NO_MEM:        return CTAP2_STORE_FULL;
        case ESP_ERR_INVALID_ARG:
        case ESP_ERR_INVALID_SIZE:  return CTAP2_STORE_INVALID_ARG;
        default:                    return CTAP2_STORE_IO_ERROR;
    }
}

static ctap2_store_status_t glue_store_alloc_slot(void *ctx, uint16_t *out_slot) {
    (void)ctx;
    if (out_slot == NULL) {
        return CTAP2_STORE_INVALID_ARG;
    }
    return glue_map_store_err(credstore_alloc_slot(out_slot));
}

static ctap2_store_status_t glue_store_put(void *ctx, const ctap2_store_record_t *rec) {
    (void)ctx;
    if (rec == NULL) {
        return CTAP2_STORE_INVALID_ARG;
    }
    return glue_map_store_err(credstore_put(rec->slot, rec->blob, rec->len));
}

static ctap2_store_status_t glue_store_get(void *ctx, uint16_t slot,
                                           ctap2_store_record_t *out) {
    (void)ctx;
    if (out == NULL) {
        return CTAP2_STORE_INVALID_ARG;
    }

    size_t len = 0;
    const esp_err_t err = credstore_get(slot, out->blob, sizeof(out->blob), &len);
    if (err != ESP_OK) {
        return glue_map_store_err(err);
    }

    out->slot = slot;
    out->len  = (uint16_t)len;
    return CTAP2_STORE_OK;
}

static ctap2_store_status_t glue_store_remove(void *ctx, uint16_t slot) {
    (void)ctx;
    return glue_map_store_err(credstore_remove(slot));
}

static ctap2_store_status_t glue_store_erase_all(void *ctx) {
    (void)ctx;
    return glue_map_store_err(credstore_erase_all());
}

/**
 * @brief 常驻凭据存储当前是否真的能用
 *
 * @details
 * 传入参数：
 *   - ctx: [in] 未使用
 * 做哪些处理：返回 credstore 自己维护的就绪标志。
 * 返回哪些值：
 *   - true:  可以读写常驻凭据
 *   - false: 分区没挂上（需要重建 / 分区表缺项 / 初始化失败）
 * @note 这个回调是"能读能写吗"，不是"要不要接上"。后端始终接上（见下方
 *       ctap2_glue_init），好让 authenticatorReset 在存储坏掉时仍能擦掉
 *       那批读不出来的记录。
 */
static bool glue_store_is_usable(void *ctx) {
    (void)ctx;
    return credstore_is_ready();
}

/** 常驻凭据后端。credstore 是全局单例（只有一个分区），故 ctx 用不上。 */
static const ctap2_cred_store_t s_store_adapter = {
    .alloc_slot = glue_store_alloc_slot,
    .put        = glue_store_put,
    .get        = glue_store_get,
    .remove     = glue_store_remove,
    .erase_all  = glue_store_erase_all,
    .is_usable  = glue_store_is_usable,
    .ctx        = NULL,
};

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

    /* 常驻凭据存储：**无论挂载成败都接上**。可不可用由后端自己回答
       （glue_store_is_usable），协议层据此报 rk=false、拒绝 rk=true 的注册。
       这样做而不是"挂载失败就不注入"，是为了让 authenticatorReset 在存储
       坏掉时仍能到达它：那批记录读不出来，但还躺在分区里，而 reset 是唯一
       能清掉它们的手段。 */
    const esp_err_t store_err = credstore_init();
    ctap2_set_credential_store(&s_store_adapter);

    if (store_err == ESP_OK) {
        ESP_LOGI(TAG, "常驻凭据存储已接入（支持可发现凭据 / passkey）");
    } else {
        ESP_LOGW(TAG, "常驻凭据存储不可用(%s)：GetInfo 将报 rk=false，注册不会写设备；"
                      "无状态凭据不受影响，authenticatorReset 仍可清除残留记录",
                 esp_err_to_name(store_err));
    }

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
