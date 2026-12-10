#include "desk_companion_self_test.h"

#include <stdio.h>
#include <string.h>

#define SELF_TEST_TOTAL_TIMEOUT_MS 45000U
#define SELF_TEST_MAX_ATTEMPTS 2U

const char *desk_self_test_item_name(desk_diagnostic_item_t item)
{
    static const char *const names[] = {
        "Display", "I2C", "Camera", "Mic", "Voice engine", "Speaker", "Assets", "Storage",
    };
    return item >= 0 && item < DESK_DIAGNOSTIC_COUNT ? names[item] : "未知项目";
}

static void self_test_format_errors(const desk_self_test_report_t *report, char *text, size_t capacity, bool codes)
{
    if (text == NULL || capacity == 0)
    {
        return;
    }
    text[0] = '\0';
    if (report == NULL)
    {
        return;
    }
    size_t used = 0;
    for (unsigned item = 0; item < DESK_DIAGNOSTIC_COUNT; ++item)
    {
        if (report->items[item].state != DESK_SELF_TEST_FAILED)
        {
            continue;
        }
        int count = codes ? snprintf(text + used, capacity - used, "%sE%02u", used == 0 ? "" : " ", item + 1) :
                    snprintf(text + used, capacity - used, "%s%s error", used == 0 ? "" : "\n", desk_self_test_item_name(item));
        if (count < 0 || (size_t)count >= capacity - used)
        {
            break;
        }
        used += (size_t)count;
    }
}

void desk_self_test_error_codes(const desk_self_test_report_t *report, char *text, size_t capacity)
{
    self_test_format_errors(report, text, capacity, true);
}

void desk_self_test_error_text(const desk_self_test_report_t *report, char *text, size_t capacity)
{
    self_test_format_errors(report, text, capacity, false);
}

desk_companion_status_t desk_self_test_run(desk_self_test_report_t *report,
                                          const desk_self_test_ops_t *ops,
                                          desk_self_test_progress_t progress, void *context)
{
    if (report == NULL || ops == NULL || ops->check == NULL || ops->now_ms == NULL ||
        ops->delay_ms == NULL || ops->can_resume == NULL)
    {
        return DESK_COMPANION_STATUS_INVALID_ARGUMENT;
    }
    memset(report, 0, sizeof(*report));
    uint32_t started = ops->now_ms();
    for (desk_diagnostic_item_t item = 0; item < DESK_DIAGNOSTIC_COUNT; ++item)
    {
        desk_self_test_result_t *result = &report->items[item];
        result->state = DESK_SELF_TEST_RUNNING;
        if (progress != NULL)
        {
            progress(report, item, context);
        }
        result->status = DESK_COMPANION_STATUS_TIMEOUT;
        for (unsigned attempt = 0; attempt < SELF_TEST_MAX_ATTEMPTS; ++attempt)
        {
            if (!ops->can_resume() || ops->now_ms() - started >= SELF_TEST_TOTAL_TIMEOUT_MS)
            {
                snprintf(result->detail, sizeof(result->detail), "自检超时或资源未释放");
                break;
            }
            ++result->attempts;
            result->detail[0] = '\0';
            result->status = ops->check(item, result->detail, sizeof(result->detail));
            result->detail[sizeof(result->detail) - 1] = '\0';
            if (ops->now_ms() - started >= SELF_TEST_TOTAL_TIMEOUT_MS &&
                result->status == DESK_COMPANION_STATUS_OK)
            {
                result->status = DESK_COMPANION_STATUS_TIMEOUT;
                snprintf(result->detail, sizeof(result->detail), "超过自检总时限");
            }
            if (result->status == DESK_COMPANION_STATUS_OK ||
                (result->status != DESK_COMPANION_STATUS_TIMEOUT &&
                 result->status != DESK_COMPANION_STATUS_IO &&
                 result->status != DESK_COMPANION_STATUS_NOT_FOUND))
            {
                break;
            }
            if (attempt + 1 < SELF_TEST_MAX_ATTEMPTS && ops->can_resume())
            {
                ops->delay_ms(150);
            }
        }
        result->state = result->status == DESK_COMPANION_STATUS_OK ?
                        DESK_SELF_TEST_PASSED : DESK_SELF_TEST_FAILED;
        ++report->completed;
        report->failed += result->state == DESK_SELF_TEST_FAILED;
        if (progress != NULL)
        {
            progress(report, item, context);
        }
    }
    report->finished = true;
    if (progress != NULL)
    {
        progress(report, DESK_DIAGNOSTIC_COUNT, context);
    }
    return report->failed == 0 ? DESK_COMPANION_STATUS_OK : DESK_COMPANION_STATUS_FAILURE;
}
