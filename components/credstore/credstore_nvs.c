/**
 * @file credstore_nvs.c
 * @brief 常驻凭据后端的 NVS 实现
 *
 * @details
 * 本文件是**唯一**认识 NVS 的地方。格式、加解密、完整性校验全在 ctap2 组件里，
 * 这里只做"槽位 ↔ 键名"的映射与错误翻译。
 *
 * 键名用 `c00` .. `c3f`（3 字符）：槽位号直接映射，读写都不需要索引表。
 */

#include "credstore/credstore.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "CREDSTORE";

static nvs_handle_t s_handle;
static bool         s_ready;

/**
 * @brief 把槽位号映射成 NVS 键名
 *
 * @details
 * 传入参数：
 *   - slot: [in] 槽位号
 *   - key:  [out] 至少 4 字节
 * 做哪些处理：写成 "c%02x"。NVS 的键名上限是 15 字符，这里用 3 个字符，
 *            留足余量。
 * 返回哪些值：无
 */
static void slot_key(uint16_t slot, char key[4]) {
    (void)snprintf(key, 4, "c%02x", (unsigned)slot);
}

esp_err_t credstore_init(void) {
    if (s_ready) {
        return ESP_OK;
    }

    esp_err_t err = nvs_flash_init_partition(CREDSTORE_PARTITION);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* **绝不在这里自动擦除**。擦掉的是用户全部的 passkey，而"分区需要
           重建"是个可以被诊断的状态，不是"顺手处理一下"的小事。用户只能通过
           主机上的 authenticatorReset 显式重建（走 credstore_erase_all）。 */
        ESP_LOGE(TAG, "常驻凭据分区需要重建(%s)。不自动擦除——那会丢掉全部"
                      "已有通行密钥；请通过 authenticatorReset 显式清除",
                 esp_err_to_name(err));
        return err;
    }
    if (err == ESP_ERR_NOT_FOUND) {
        /* 只刷了 app、没刷分区表的典型症状。名字要在日志里点明，否则下一个人
           只会看到"存储不可用"而去查 NVS 代码。 */
        ESP_LOGE(TAG, "分区表里没有 '%s'：本次固件更新是否漏刷了分区表？"
                      "常驻凭据不可用，无状态凭据不受影响",
                 CREDSTORE_PARTITION);
        return err;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "初始化常驻凭据分区失败: %s", esp_err_to_name(err));
        return err;
    }

    /* 必须用 nvs_open_from_partition：nvs_open() 永远打开默认的 "nvs" 分区，
       那是个静默写错地方的陷阱。 */
    err = nvs_open_from_partition(CREDSTORE_PARTITION, CREDSTORE_NAMESPACE,
                                  NVS_READWRITE, &s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "打开常驻凭据命名空间失败: %s", esp_err_to_name(err));
        return err;
    }

    s_ready = true;
    ESP_LOGI(TAG, "常驻凭据存储就绪（分区 %s，%u 个槽位）",
             CREDSTORE_PARTITION, (unsigned)CREDSTORE_MAX_SLOTS);
    return ESP_OK;
}

bool credstore_is_ready(void) {
    return s_ready;
}

/**
 * @brief 查询某个槽位是否已有记录
 *
 * @details
 * 传入参数：
 *   - slot: [in] 槽位号
 *   - used: [out] true 表示已占用
 * 做哪些处理：用 nvs_get_blob 的"只取长度"形式探测。
 * 返回哪些值：
 *   - ESP_OK: 查询成功
 *   - 其余: NVS 报错
 */
static esp_err_t slot_in_use(uint16_t slot, bool *used) {
    char key[4];
    slot_key(slot, key);

    size_t len = 0;
    const esp_err_t err = nvs_get_blob(s_handle, key, NULL, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND || (err == ESP_OK && len == 0)) {
        *used = false;
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    *used = true;
    return ESP_OK;
}

esp_err_t credstore_alloc_slot(uint16_t *out_slot) {
    if (!s_ready || out_slot == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    for (uint16_t slot = 0; slot < CREDSTORE_MAX_SLOTS; slot++) {
        bool used = false;
        const esp_err_t err = slot_in_use(slot, &used);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "查询槽位 %u 失败: %s", (unsigned)slot, esp_err_to_name(err));
            return err;
        }
        if (!used) {
            *out_slot = slot;
            return ESP_OK;
        }
    }

    /* 满了就是满了：绝不驱逐旧凭据。静默丢掉一个别人正在用的 passkey，
       比让用户看到"存储已满"糟糕得多。 */
    return ESP_ERR_NO_MEM;
}

esp_err_t credstore_put(uint16_t slot, const uint8_t *blob, size_t len) {
    if (!s_ready || blob == NULL || slot >= CREDSTORE_MAX_SLOTS) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len == 0 || len > CREDSTORE_RECORD_MAX) {
        ESP_LOGE(TAG, "记录长度非法: %zu（上限 %u）",
                 len, (unsigned)CREDSTORE_RECORD_MAX);
        return ESP_ERR_INVALID_ARG;
    }

    char key[4];
    slot_key(slot, key);

    esp_err_t err = nvs_set_blob(s_handle, key, blob, len);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "写入槽位 %u 失败: %s", (unsigned)slot, esp_err_to_name(err));
        return err;
    }

    /* commit 是完成屏障：返回 OK 才代表这条记录真的落盘了。 */
    err = nvs_commit(s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "提交槽位 %u 失败: %s", (unsigned)slot, esp_err_to_name(err));
        return err;
    }

    return ESP_OK;
}

esp_err_t credstore_get(uint16_t slot, uint8_t *out, size_t cap, size_t *out_len) {
    if (!s_ready || out == NULL || out_len == NULL || slot >= CREDSTORE_MAX_SLOTS) {
        return ESP_ERR_INVALID_ARG;
    }

    char key[4];
    slot_key(slot, key);

    size_t len = 0;
    esp_err_t err = nvs_get_blob(s_handle, key, NULL, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取槽位 %u 长度失败: %s", (unsigned)slot, esp_err_to_name(err));
        return err;
    }
    if (len > cap) {
        /* 不做部分读取：半条记录对上层毫无意义，只会让解密失败变成"记录损坏"
           的假象。 */
        return ESP_ERR_INVALID_SIZE;
    }

    err = nvs_get_blob(s_handle, key, out, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "读取槽位 %u 失败: %s", (unsigned)slot, esp_err_to_name(err));
        return err;
    }

    *out_len = len;
    return ESP_OK;
}

esp_err_t credstore_remove(uint16_t slot) {
    if (!s_ready || slot >= CREDSTORE_MAX_SLOTS) {
        return ESP_ERR_INVALID_ARG;
    }

    char key[4];
    slot_key(slot, key);

    esp_err_t err = nvs_erase_key(s_handle, key);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "删除槽位 %u 失败: %s", (unsigned)slot, esp_err_to_name(err));
        return err;
    }

    err = nvs_commit(s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "提交槽位 %u 删除失败: %s", (unsigned)slot, esp_err_to_name(err));
        return err;
    }

    return ESP_OK;
}

esp_err_t credstore_erase_all(void) {
    /* 整分区擦除，而不是逐键 nvs_erase_key。两个理由，都不是风格问题：
       1) reset 必须**全有或全无**。逐键擦除中途失败时，已经擦掉的键留在
          NVS 的页缓存里，会被**下一次普通的 nvs_commit 顺带提交**——结果是
          一部分凭据在设备上静默消失、平台却仍持有它们的句柄；用户下次登录
          得到 NO_CREDENTIALS，只能重新注册，现场没有任何线索。
       2) 存储没能挂载时（分区需要重建 / 命名空间打不开），逐键路径压根走
          不到，而那正是 reset 唯一能救回来的场景。
       本分区只存常驻凭据（命名空间 "cred"），整块擦除不会波及别的东西。
       代价是擦 512 KiB 需要一点时间，但这是用户显式确认过的动作。 */

    if (s_ready) {
        /* 句柄与分区都必须先释放：擦完再 init 时，留着旧页表的实例会让
           NVS 对着一片刚被抹掉的区域继续读写。 */
        nvs_close(s_handle);
        s_ready = false;

        const esp_err_t derr = nvs_flash_deinit_partition(CREDSTORE_PARTITION);
        if (derr != ESP_OK) {
            ESP_LOGE(TAG, "释放常驻凭据分区失败: %s", esp_err_to_name(derr));
            return derr;
        }
    }

    ESP_LOGW(TAG, "擦除整个 %s 分区并重建（原内容全部丢失）", CREDSTORE_PARTITION);

    esp_err_t err = nvs_flash_erase_partition(CREDSTORE_PARTITION);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "擦除分区失败: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_flash_init_partition(CREDSTORE_PARTITION);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "重建分区失败: %s", esp_err_to_name(err));
        return err;
    }

    err = nvs_open_from_partition(CREDSTORE_PARTITION, CREDSTORE_NAMESPACE,
                                  NVS_READWRITE, &s_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "重新打开命名空间失败: %s", esp_err_to_name(err));
        return err;
    }

    s_ready = true;
    ESP_LOGW(TAG, "常驻凭据分区已重建，槽位全部空闲");
    return ESP_OK;
}
