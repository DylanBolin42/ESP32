/**
 * @file sdcard.c
 * @brief microSD 卡驱动实现（1-bit SDMMC + FATFS）
 *
 * @details
 * 引脚全部取自 board_config.h，不在这里硬编码。板上没有卡检测脚，
 * “卡在不在”只能由挂载结果回答，因此挂载失败是正常状态而不是异常。
 */

#include "sdcard.h"
#include "board_config.h"

#include <sys/unistd.h>
#include <sys/stat.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"

static const char *TAG = "SDCARD";

/* 挂载成功后的卡句柄；NULL 表示当前没有挂载。
   卸载成功后才清空，卸载失败时保留，便于调用方重试。 */
static sdmmc_card_t *s_card = NULL;

esp_err_t sdcard_mount(void) {
    /* 幂等：已挂载时直接返回成功。hal_init_all() 和上层“确保已挂载”
       的调用都可能重复触发，幂等语义让调用方不必先查询状态。 */
    if (s_card != NULL) {
        ESP_LOGD(TAG, "SD 卡已挂载在 %s，忽略重复挂载请求", BOARD_SD_MOUNT_POINT);
        return ESP_OK;
    }

    ESP_LOGI(TAG, "正在挂载 SD 卡（1-bit SDMMC，CLK=%d CMD=%d D0=%d）...",
             BOARD_SD_CLK_PIN, BOARD_SD_CMD_PIN, BOARD_SD_D0_PIN);

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();

    /* 板上只引出 D0，没有卡检测脚与写保护脚，也没有片选线（不是 SPI 接法）。
       d1~d7 必须显式置为 GPIO_NUM_NC，否则会按默认值占用其它功能的引脚。 */
    sdmmc_slot_config_t slot_config = {
        .clk = BOARD_SD_CLK_PIN,
        .cmd = BOARD_SD_CMD_PIN,
        .d0 = BOARD_SD_D0_PIN,
        .d1 = GPIO_NUM_NC,
        .d2 = GPIO_NUM_NC,
        .d3 = GPIO_NUM_NC,
        .d4 = GPIO_NUM_NC,
        .d5 = GPIO_NUM_NC,
        .d6 = GPIO_NUM_NC,
        .d7 = GPIO_NUM_NC,
        .cd = SDMMC_SLOT_NO_CD,
        .wp = SDMMC_SLOT_NO_WP,
        .width = 1,
        .flags = 0,
    };

    const esp_vfs_fat_mount_config_t mount_config = {
        /* 绝不能悄悄格式化用户卡：挂载失败通常只是“没插卡”，
           而一次误格式化会抹掉卡里属于用户的数据。 */
        .format_if_mount_failed = false,
        /* 上层文件扫描需要同时持有文件与目录遍历句柄，8 个足够用，
           又不会把 FATFS 的 FILE 结构占用太多内部 RAM。 */
        .max_files = 8,
        /* 16 KB 簇与常见 SD 卡的擦除块/簇大小匹配，减少小文件写放大。 */
        .allocation_unit_size = 16 * 1024,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };

    esp_err_t err = esp_vfs_fat_sdmmc_mount(BOARD_SD_MOUNT_POINT, &host,
                                            &slot_config, &mount_config,
                                            &s_card);
    if (err != ESP_OK) {
        /* 无卡是设备的正常状态：本机主职责是 FIDO2 认证器，
           这里只记录原因并把错误码交给调用方决定是否降级。 */
        s_card = NULL;
        ESP_LOGW(TAG, "SD 卡挂载失败（%s），可能未插卡或卡不可读",
                 esp_err_to_name(err));
        return err;
    }

    /* 用 ESP_LOGI 而不是 sdmmc_card_print_info(stdout)：USB HID 模式下没有
       串口控制台，stdout 不可靠；日志走统一日志系统才能经 CTAPHID 取回。 */
    const uint64_t capacity_bytes = (uint64_t)s_card->csd.capacity *
                                    (uint64_t)s_card->csd.sector_size;
    ESP_LOGI(TAG, "SD 卡挂载成功：名称 %s，容量 %llu MB，挂载点 %s",
             s_card->cid.name,
             (unsigned long long)(capacity_bytes / (1024ULL * 1024ULL)),
             BOARD_SD_MOUNT_POINT);
    return ESP_OK;
}

esp_err_t sdcard_unmount(void) {
    if (s_card == NULL) {
        ESP_LOGD(TAG, "SD 卡未挂载，忽略卸载请求");
        return ESP_OK;
    }

    esp_err_t err = esp_vfs_fat_sdcard_unmount(BOARD_SD_MOUNT_POINT, s_card);
    if (err != ESP_OK) {
        /* 卸载没有完成就丢掉句柄会泄漏 SDMMC 资源，下次挂载也会失败；
           保留句柄让调用方有机会重试。 */
        ESP_LOGE(TAG, "SD 卡卸载失败（%s）", esp_err_to_name(err));
        return err;
    }

    s_card = NULL;
    ESP_LOGI(TAG, "SD 卡已从 %s 卸载", BOARD_SD_MOUNT_POINT);
    return ESP_OK;
}

bool sdcard_is_mounted(void) {
    return s_card != NULL;
}

const char *sdcard_mount_point(void) {
    return BOARD_SD_MOUNT_POINT;
}
