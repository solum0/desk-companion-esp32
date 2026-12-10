#ifndef DESK_COMPANION_SELF_TEST_H
#define DESK_COMPANION_SELF_TEST_H

#include "desk_companion_diagnostics_port.h"

#define DESK_SELF_TEST_DETAIL_SIZE 128

typedef enum
{
    DESK_SELF_TEST_PENDING,
    DESK_SELF_TEST_RUNNING,
    DESK_SELF_TEST_PASSED,
    DESK_SELF_TEST_FAILED,
} desk_self_test_state_t;

typedef struct
{
    desk_self_test_state_t state;
    desk_companion_status_t status;
    unsigned attempts;
    char detail[DESK_SELF_TEST_DETAIL_SIZE];
} desk_self_test_result_t;

typedef struct
{
    desk_self_test_result_t items[DESK_DIAGNOSTIC_COUNT];
    unsigned completed;
    unsigned failed;
    bool finished;
} desk_self_test_report_t;

typedef struct
{
    desk_companion_status_t (*check)(desk_diagnostic_item_t item, char *detail, size_t capacity);
    uint32_t (*now_ms)(void);
    void (*delay_ms)(uint32_t milliseconds);
    bool (*can_resume)(void);
} desk_self_test_ops_t;

typedef void (*desk_self_test_progress_t)(const desk_self_test_report_t *report,
                                          desk_diagnostic_item_t current, void *context);

/* 标准 C 流程；单项检查须自行保证 I/O 等待有界，不强制删除持有资源的任务。 */
desk_companion_status_t desk_self_test_run(desk_self_test_report_t *report,
                                          const desk_self_test_ops_t *ops,
                                          desk_self_test_progress_t progress, void *context);
const char *desk_self_test_item_name(desk_diagnostic_item_t item);
void desk_self_test_error_codes(const desk_self_test_report_t *report, char *text, size_t capacity);
void desk_self_test_error_text(const desk_self_test_report_t *report, char *text, size_t capacity);

#endif
