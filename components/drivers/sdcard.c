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

#include <stdlib.h>
#include <sys/unistd.h>
#include <sys/stat.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"

static const char *TAG = "SDCARD";

/**
 * @brief 挂载失败后直接读扇区 0，记录卡里到底是什么文件系统
 *
 * @details
 * 传入参数：无
 * 做哪些处理：
 *   - 重新初始化 SDMMC 主机与卡（`esp_vfs_fat_sdmmc_mount()` 失败时已
 *     反初始化主机并释放卡句柄）；
 *   - 读物理扇区 0，打印引导签名、OEM 名字（exFAT/NTFS 直接在这里现形）、
 *     MBR 分区表项的类型与起始 LBA；若是 MBR，再读该分区首扇区并打印
 *     FAT12/16/32 卷标位置。
 *
 * FATFS 挂载返回 13（FR_NO_FILESYSTEM）时，只靠错误码分不清「卡是 exFAT /
 * NTFS」「GPT 分区表」「根本没格式化」——三者要的处置完全不同，所以直接把
 * 证据取回来打日志，而不是让用户猜。
 * 返回哪些值：无（只写日志，失败也不影响上层继续降级运行）
 */
static void log_card_layout(void)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = {
        .clk = BOARD_SD_CLK_PIN,
        .cmd = BOARD_SD_CMD_PIN,
        .d0  = BOARD_SD_D0_PIN,
        .d1 = GPIO_NUM_NC, .d2 = GPIO_NUM_NC, .d3 = GPIO_NUM_NC,
        .d4 = GPIO_NUM_NC, .d5 = GPIO_NUM_NC, .d6 = GPIO_NUM_NC, .d7 = GPIO_NUM_NC,
        .cd = SDMMC_SLOT_NO_CD,
        .wp = SDMMC_SLOT_NO_WP,
        .width = 1,
        .flags = 0,
    };

    uint8_t *sector = (uint8_t *)heap_caps_malloc(512, MALLOC_CAP_DMA);
    sdmmc_card_t *card = (sdmmc_card_t *)calloc(1, sizeof(sdmmc_card_t));
    if (sector == NULL || card == NULL) {
        ESP_LOGW(TAG, "诊断：内存不足，跳过卡布局读取");
        free(sector);
        free(card);
        return;
    }

    esp_err_t err = sdmmc_host_init();
    const bool host_inited = (err == ESP_OK);
    if (host_inited) {
        err = sdmmc_host_init_slot(host.slot, &slot);
    }
    if (err == ESP_OK) {
        err = sdmmc_card_init(&host, card);
    }
    if (err == ESP_OK) {
        err = sdmmc_read_sectors(card, sector, 0, 1);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "诊断：重新读卡失败（%s），无法判断分区格式", esp_err_to_name(err));
        if (host_inited) {
            sdmmc_host_deinit();
        }
        free(sector);
        free(card);
        return;
    }

    const bool boot_sig = (sector[510] == 0x55 && sector[511] == 0xAA);
    const bool jump_ok  = (sector[0] == 0xEB || sector[0] == 0xE9);
    ESP_LOGI(TAG, "诊断：扇区0 前3字节=%02X %02X %02X，OEM='%.8s'，引导签名=%s",
             sector[0], sector[1], sector[2], (const char *)&sector[3],
             boot_sig ? "0x55AA" : "无");

    /* MBR 分区表固定位于 446 起，四项各 16 字节；type=0xEE 表示 GPT 保护分区。 */
    for (int i = 0; i < 4; i++) {
        const uint8_t *entry = &sector[446 + i * 16];
        const uint8_t type = entry[4];
        const uint32_t lba = (uint32_t)entry[8] | ((uint32_t)entry[9] << 8) |
                             ((uint32_t)entry[10] << 16) | ((uint32_t)entry[11] << 24);
        const uint32_t count = (uint32_t)entry[12] | ((uint32_t)entry[13] << 8) |
                               ((uint32_t)entry[14] << 16) | ((uint32_t)entry[15] << 24);
        if (type != 0) {
            ESP_LOGI(TAG, "诊断：MBR 分区%d type=0x%02X start_lba=%u sectors=%u",
                     i, type, (unsigned)lba, (unsigned)count);
        }
    }

    /* 分区首扇区：FAT12/16 的卷标在 0x36，FAT32 在 0x52。 */
    uint8_t *boot = (uint8_t *)heap_caps_malloc(512, MALLOC_CAP_DMA);
    if (boot != NULL && jump_ok) {
        /* 扇区 0 以 0xEB/0xE9 开头 = 无分区表的超级软盘，引导扇区就在 LBA 0。 */
        if (sdmmc_read_sectors(card, boot, 0, 1) == ESP_OK) {
            ESP_LOGI(TAG, "诊断：卷标 FAT16@0x36='%.8s' FAT32@0x52='%.8s'",
                     (const char *)&boot[0x36], (const char *)&boot[0x52]);
        }
    } else if (boot != NULL) {
        /* 有 MBR：取第一个非空分区的首扇区看卷标。 */
        for (int i = 0; i < 4; i++) {
            const uint8_t *entry = &sector[446 + i * 16];
            const uint32_t lba = (uint32_t)entry[8] | ((uint32_t)entry[9] << 8) |
                                 ((uint32_t)entry[10] << 16) | ((uint32_t)entry[11] << 24);
            if (entry[4] == 0 || lba == 0 || lba > 0x7FFFFFFFu) {
                continue;
            }
            if (sdmmc_read_sectors(card, boot, lba, 1) == ESP_OK) {
                ESP_LOGI(TAG, "诊断：分区%d 首扇区 OEM='%.8s' FAT16@0x36='%.8s' FAT32@0x52='%.8s'",
                         i, (const char *)&boot[3],
                         (const char *)&boot[0x36], (const char *)&boot[0x52]);
            }
            break;
        }
    }
    free(boot);

    sdmmc_host_deinit();
    free(sector);
    free(card);
}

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
        /* 只有文件系统层失败（ESP_FAIL）才值得读卡排查；没插卡是 ESP_ERR_TIMEOUT，
           再初始化一次只会多等一轮超时。 */
        if (err == ESP_FAIL) {
            log_card_layout();
        }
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
