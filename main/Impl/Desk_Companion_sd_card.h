#ifndef DESK_COMPANION_SD_CARD_H
#define DESK_COMPANION_SD_CARD_H

#include "Desk_Companion_status.h"

/** @brief 以 SDMMC 1 位模式只读使用 FAT 卡；不会自动格式化。 */
desk_companion_status_t sd_card_mount(void);
void sd_card_unmount(void);

#define SD_CARD_MOUNT_POINT "/sdcard"

#endif
