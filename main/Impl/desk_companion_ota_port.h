#ifndef DESK_COMPANION_OTA_PORT_H
#define DESK_COMPANION_OTA_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

#define DESK_OTA_VERSION_SIZE 32
#define DESK_OTA_URL_SIZE 384
#define DESK_OTA_REASON_SIZE 128

typedef struct
{
    char version[DESK_OTA_VERSION_SIZE];
    char url[DESK_OTA_URL_SIZE];
    char sha256[65];
    char board[32];
    char chip[16];
    uint32_t size;
    uint32_t assets_version;
    uint32_t schema;
} desk_ota_manifest_t;

typedef enum
{
    DESK_OTA_NONE,
    DESK_OTA_DOWNLOADING,
    DESK_OTA_STAGED,
    DESK_OTA_PENDING,
    DESK_OTA_SUCCESS,
    DESK_OTA_FAILED,
    DESK_OTA_ROLLED_BACK,
} desk_ota_phase_t;

typedef struct
{
    uint32_t format;
    desk_ota_phase_t phase;
    char target[DESK_OTA_VERSION_SIZE];
    char previous[DESK_OTA_VERSION_SIZE];
    char blocked[DESK_OTA_VERSION_SIZE];
    char reason[DESK_OTA_REASON_SIZE];
    bool presented;
} desk_ota_record_t;

typedef enum
{
    DESK_OTA_PROGRESS_DOWNLOAD,
    DESK_OTA_PROGRESS_VERIFY,
    DESK_OTA_PROGRESS_REBOOT,
} desk_ota_progress_stage_t;

typedef void (*desk_ota_progress_t)(desk_ota_progress_stage_t stage, unsigned percent, void *context);
typedef bool (*desk_ota_continue_t)(void *context);

const char *desk_ota_current_version(void);
const char *desk_ota_board_id(void);
const char *desk_ota_chip(void);
const char *desk_ota_service_url(void);
uint32_t desk_ota_assets_version(void);
uint32_t desk_ota_slot_size(void);
uint32_t desk_ota_now_ms(void);

desk_companion_status_t desk_ota_boot_init(void);
bool desk_ota_boot_pending(void);
bool desk_ota_boot_healthy(void);
desk_companion_status_t desk_ota_boot_complete(bool healthy, const char *reason);
void desk_ota_boot_record(desk_ota_record_t *record);
desk_companion_status_t desk_ota_result_presented(void);
bool desk_ota_version_blocked(const char *version);

/* 内部栈调用；未收到后端 ACK 的结果保留在 NVS，联网后继续重试。 */
desk_companion_status_t desk_ota_report_result(void);
bool desk_ota_report_pending(void);

/* 独立查询只读发布清单，不刷新正在使用的 MQTT/WSS 凭据。NOT_FOUND 表示没有发布。 */
desk_companion_status_t desk_ota_check_release(desk_ota_manifest_t *manifest,
                                               desk_ota_continue_t can_continue, void *context);
/* 必须独占业务资源；只写未运行的应用槽，校验和状态持久化成功后才切换启动槽。 */
desk_companion_status_t desk_ota_download(const desk_ota_manifest_t *manifest,
                                          desk_ota_progress_t progress,
                                          desk_ota_continue_t can_continue, void *context);
void desk_ota_reboot(void);

/* 平台任务栈放在 PSRAM，私有实现持有 RTOS 类型。 */
bool desk_ota_check_task_create(void (*entry)(void *), void *argument, void **handle);
void desk_ota_check_task_delete(void *handle);

#endif
