/*
 * SD 卡挂载：SDMMC 1 位模式 + FATFS。
 * 总线与 FAT 挂载由 esp_vfs_fat 管理。
 */
#include "Desk_Companion_sd_card.h"

#include "Desk_Companion_board_pins.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

#define TAG "sd_card"

/* 非 NULL 表示当前已挂载；重复挂载直接返回 OK。 */
static sdmmc_card_t *s_card;

/**
 * @brief 挂载 FAT32 卡到 /sdcard（1 位 SDMMC，10 MHz，不自动格式化）。
 *
 * format_if_mount_failed=false：挂载失败不重格式化，避免误擦用户数据。
 */
desk_companion_status_t sd_card_mount(void)
{
    if (s_card != NULL)
    {
        return DESK_COMPANION_STATUS_OK;
    }

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.max_freq_khz = 10000;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    /* 原理图只引出 CLK/CMD/DAT0，DAT1~3 未接线，因此固定 1 位模式。 */
    slot.width = 1;
    slot.clk = BOARD_SD_CLK_GPIO;
    slot.cmd = BOARD_SD_CMD_GPIO;
    slot.d0 = BOARD_SD_DAT0_GPIO;
    slot.d1 = GPIO_NUM_NC;
    slot.d2 = GPIO_NUM_NC;
    slot.d3 = GPIO_NUM_NC;
    /* 卡座 CD 开关未接入 MCU，只能靠挂载失败判断插卡。 */
    slot.cd = SDMMC_SLOT_NO_CD;

    const esp_vfs_fat_sdmmc_mount_config_t config = {
        .format_if_mount_failed = false,
        /* 同时打开的文件数：播放器顺序读曲，4 个句柄足够（目录 + 当前文件）。 */
        .max_files = 4,
        /* 16 KB 分配单元可减少 FATFS 元数据写入次数，对大文件顺序读取更友好。 */
        .allocation_unit_size = 16 * 1024,
    };
    esp_err_t err = esp_vfs_fat_sdmmc_mount(SD_CARD_MOUNT_POINT, &host, &slot,
                                            &config, &s_card);
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(err));
        s_card = NULL;
        return DESK_COMPANION_STATUS_IO;
    }
    ESP_LOGI(TAG, "SD card mounted at %s", SD_CARD_MOUNT_POINT);
    return DESK_COMPANION_STATUS_OK;
}

/**
 * @brief 卸载文件系统（供重新扫描前调用；未挂载时为空操作）。
 */
void sd_card_unmount(void)
{
    if (s_card != NULL)
    {
        (void)esp_vfs_fat_sdcard_unmount(SD_CARD_MOUNT_POINT, s_card);
        s_card = NULL;
    }
}
