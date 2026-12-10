"""编译实际自检流程，覆盖成功、故障重试、总时限和未退出任务的资源保护。"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

SOURCE = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "desk_companion_self_test.h"
static uint32_t now;
static int fail_item, fail_count, blocked_item;
static uint32_t check_duration;
static bool safe;
static unsigned calls[DESK_DIAGNOSTIC_COUNT], updates;
static uint32_t clock_ms(void) { return now; }
static void delay_ms(uint32_t ms) { now += ms; }
static bool can_resume(void) { return safe; }
static desk_companion_status_t check(desk_diagnostic_item_t item, char *detail, size_t capacity) {
    ++calls[item]; now += check_duration;
    if ((int)item == blocked_item) { safe = false; return DESK_COMPANION_STATUS_TIMEOUT; }
    if ((int)item == fail_item && (fail_count < 0 || (int)calls[item] <= fail_count)) {
        snprintf(detail, capacity, "missing OV3660"); return DESK_COMPANION_STATUS_NOT_FOUND;
    }
    snprintf(detail, capacity, "ok"); return DESK_COMPANION_STATUS_OK;
}
static void progress(const desk_self_test_report_t *r, desk_diagnostic_item_t item, void *context) {
    assert(context == &updates); ++updates;
    assert(r->completed <= DESK_DIAGNOSTIC_COUNT && r->failed <= r->completed);
    if (item == DESK_DIAGNOSTIC_COUNT) assert(r->finished);
    else assert(r->items[item].state != DESK_SELF_TEST_PENDING);
}
static void reset(void) {
    now = 0; fail_item = blocked_item = -1; fail_count = 0; safe = true;
    check_duration = 20; memset(calls, 0, sizeof(calls)); updates = 0;
}
int main(void) {
    desk_self_test_ops_t ops = {check, clock_ms, delay_ms, can_resume};
    desk_self_test_report_t r;
    reset();
    assert(desk_self_test_run(&r, &ops, progress, &updates) == DESK_COMPANION_STATUS_OK);
    assert(r.finished && r.completed == DESK_DIAGNOSTIC_COUNT && !r.failed);
    assert(updates == 2 * DESK_DIAGNOSTIC_COUNT + 1);
    for (unsigned i=0; i<DESK_DIAGNOSTIC_COUNT; ++i) assert(calls[i]==1 && r.items[i].state==DESK_SELF_TEST_PASSED);
    reset(); fail_item=DESK_DIAGNOSTIC_CAMERA; fail_count=1;
    assert(desk_self_test_run(&r,&ops,progress,&updates)==DESK_COMPANION_STATUS_OK);
    assert(r.items[fail_item].attempts==2 && !r.failed);
    reset(); fail_item=DESK_DIAGNOSTIC_CAMERA; fail_count=-1;
    assert(desk_self_test_run(&r,&ops,progress,&updates)==DESK_COMPANION_STATUS_FAILURE);
    assert(r.failed==1 && r.items[fail_item].attempts==2 && strcmp(r.items[fail_item].detail,"missing OV3660")==0);
    char codes[64]; desk_self_test_error_codes(&r,codes,sizeof(codes)); assert(!strcmp(codes,"E03"));
    char errors[128]; desk_self_test_error_text(&r,errors,sizeof(errors)); assert(!strcmp(errors,"Camera error"));
    r.items[DESK_DIAGNOSTIC_I2C].state=DESK_SELF_TEST_FAILED;
    desk_self_test_error_codes(&r,codes,sizeof(codes)); assert(!strcmp(codes,"E02 E03"));
    desk_self_test_error_text(&r,errors,sizeof(errors)); assert(!strcmp(errors,"I2C error\nCamera error"));
    char short_codes[4]={'x','x','x','x'}; desk_self_test_error_codes(&r,short_codes,sizeof(short_codes));
    assert(short_codes[3]=='\0'); desk_self_test_error_codes(&r,NULL,0);
    assert(calls[DESK_DIAGNOSTIC_STORAGE]==1);
    reset(); check_duration=45000;
    assert(desk_self_test_run(&r,&ops,progress,&updates)==DESK_COMPANION_STATUS_FAILURE);
    assert(r.failed==DESK_DIAGNOSTIC_COUNT && calls[0]==1);
    for(unsigned i=1;i<DESK_DIAGNOSTIC_COUNT;++i) assert(!calls[i] && r.items[i].status==DESK_COMPANION_STATUS_TIMEOUT);
    reset(); blocked_item=DESK_DIAGNOSTIC_AFE;
    assert(desk_self_test_run(&r,&ops,progress,&updates)==DESK_COMPANION_STATUS_FAILURE);
    assert(!safe && calls[blocked_item]==1 && !calls[DESK_DIAGNOSTIC_SPEAKER]);
    reset(); now=UINT32_MAX-10;
    assert(desk_self_test_run(&r,&ops,NULL,NULL)==DESK_COMPANION_STATUS_OK);
    assert(desk_self_test_run(NULL,&ops,NULL,NULL)==DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    ops.check=NULL;
    assert(desk_self_test_run(&r,&ops,NULL,NULL)==DESK_COMPANION_STATUS_INVALID_ARGUMENT);
    puts("PASS self-test: success, transient/permanent failure, progress, bounded retries, deadline, retained resources, clock wrap, invalid inputs");
}
'''

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", required=True)
    args = parser.parse_args()
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-self-test-") as directory:
        source = Path(directory) / "test.c"
        binary = Path(directory) / "test.exe"
        source.write_text(SOURCE, encoding="utf-8")
        subprocess.run([args.cc, "-std=c17", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "main/App"), "-I", str(ROOT / "main/Impl"),
                        str(source), str(ROOT / "main/App/desk_companion_self_test.c"),
                        "-o", str(binary)], check=True, env=env)
        subprocess.run([str(binary)], check=True, env=env)
