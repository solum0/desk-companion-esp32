"""实际提醒工作任务的提交/发布测试；模拟 NVS 故障，不测试真实闪存掉电行为。"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
from test_voice_host import STUBS

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r'''
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include "main/App/desk_companion_reminder.c"
static int64_t host_now = 1791504000LL;
static bool host_fail, host_loaded;
static unsigned host_step, host_saved, host_notified;
static desk_reminder_store_t host_disk;
static jmp_buf host_end;

desk_companion_status_t desk_reminder_port_init(void) { return DESK_COMPANION_STATUS_OK; }
void desk_reminder_port_deinit(void) { }
desk_companion_status_t desk_reminder_port_sync_start(void) { return DESK_COMPANION_STATUS_OK; }
int64_t desk_reminder_port_now(void) { return host_now; }
desk_companion_status_t desk_reminder_port_load(void *data, size_t size) {
    if (!host_loaded) return DESK_COMPANION_STATUS_NOT_FOUND;
    memcpy(data, &host_disk, size); return DESK_COMPANION_STATUS_OK;
}
desk_companion_status_t desk_reminder_port_save(const void *data, size_t size) {
    if (host_fail) return DESK_COMPANION_STATUS_IO;
    memcpy(&host_disk, data, size); ++host_saved; return DESK_COMPANION_STATUS_OK;
}
static void host_notify(void) { ++host_notified; }
static void host_suspend(void *task) { (void)task; longjmp(host_end, 1); }
static int host_receive(void *queue, void *data, unsigned wait) {
    assert(queue == s_commands && wait == 1000);
    switch (host_step++) {
    case 0:
        assert(s_store.next_id == 1);
        s_command = (reminder_command_t){.action = DESK_REMINDER_SET,
            .item = {.next_fire = host_now + 30, .text = "persist"}};
        host_fail = true; break;
    case 1:
        assert(s_command.status == DESK_COMPANION_STATUS_IO);
        assert(s_store.items[0].state == DESK_REMINDER_EMPTY && s_store.next_id == 1 && host_saved == 0);
        s_command.item.id = 0; host_fail = false; break;
    case 2:
        assert(s_command.status == DESK_COMPANION_STATUS_OK && s_store.items[0].id == 1);
        assert(s_store.items[0].state == DESK_REMINDER_ACTIVE && host_disk.items[0].state == DESK_REMINDER_ACTIVE);
        host_now += 30; host_fail = true; return pdFALSE;
    case 3:
        assert(s_store.items[0].state == DESK_REMINDER_ACTIVE && host_notified == 0);
        host_fail = false; return pdFALSE;
    case 4: {
        assert(s_store.items[0].state == DESK_REMINDER_PENDING && host_disk.items[0].state == DESK_REMINDER_PENDING);
        desk_reminder_item_t item;
        assert(desk_reminder_take_pending(&item));
        assert(!desk_reminder_take_pending(&item));
        unsigned saved = host_saved;
        desk_reminder_release_pending(item.id);
        assert(host_saved == saved && !s_claimed[0]);
        assert(desk_reminder_take_pending(&item));
        s_command = (reminder_command_t){.action = DESK_REMINDER_SNOOZE, .item = {.id = 1}, .delay_seconds = 600};
        host_fail = true; break;
    }
    case 5:
        assert(s_command.status == DESK_COMPANION_STATUS_IO && s_store.items[0].state == DESK_REMINDER_PENDING);
        assert(s_claimed[0]); host_fail = false; break;
    case 6:
        assert(s_command.status == DESK_COMPANION_STATUS_OK && s_store.items[0].state == DESK_REMINDER_ACTIVE);
        assert(s_store.items[0].snooze_until == host_now + 600 && !s_claimed[0]);
        host_now += 600; return pdFALSE;
    case 7:
        assert(desk_reminder_pending_current(1));
        s_command = (reminder_command_t){.action = DESK_REMINDER_ACK, .item = {.id = 1}};
        host_fail = true; break;
    case 8:
        assert(s_command.status == DESK_COMPANION_STATUS_IO && desk_reminder_pending_current(1));
        host_fail = false; break;
    case 9:
        assert(s_store.items[0].state == DESK_REMINDER_COMPLETED && !desk_reminder_pending_current(1));
        s_command.stop = true; break;
    default: assert(0);
    }
    *(reminder_command_t **)data = &s_command;
    return pdTRUE;
}
static int host_restore_receive(void *queue, void *data, unsigned wait) {
    (void)queue; (void)wait;
    if (host_step++ == 0) {
        assert(s_store.items[0].state == DESK_REMINDER_ACTIVE);
        return pdFALSE;
    }
    assert(s_store.items[0].state == DESK_REMINDER_MISSED);
    assert(host_disk.items[0].state == DESK_REMINDER_MISSED);
    s_command.stop = true; *(reminder_command_t **)data = &s_command; return pdTRUE;
}
int main(void) {
    s_task = s_lock = s_reply = s_commands = (void *)1;
    s_notify = host_notify; host_receive_hook = host_receive; host_suspend_hook = host_suspend;
    desk_reminder_model_init(&s_store);
    if (!setjmp(host_end)) reminder_task(NULL);
    assert(host_step == 10 && host_saved == 5);
    /* 模拟响铃未确认时重启；已过十分钟，不会补响旧事件。 */
    host_disk.items[0].state = DESK_REMINDER_PENDING;
    host_disk.items[0].snooze_until = 0;
    host_now += 601; host_loaded = true; host_step = 0;
    desk_reminder_model_init(&s_store);
    host_receive_hook = host_restore_receive;
    if (!setjmp(host_end)) reminder_task(NULL);
    puts("PASS reminder service: commit-before-publish, failed set/due/snooze/ack retry, claim once, reboot expiration");
}
'''

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]
    stubs = dict(STUBS)
    stubs["freertos/task.h"] += r'''
typedef void *TaskHandle_t;
#define pdPASS 1
static inline int xTaskCreate(void (*fn)(void *), const char *name, unsigned stack, void *arg, unsigned priority, void **task) {
    (void)fn; (void)name; (void)stack; (void)arg; (void)priority; *task = (void *)1; return pdPASS;
}
static inline void vTaskDelete(void *task) { (void)task; }
'''
    stubs["freertos/queue.h"] += r'''
static inline void *xQueueCreate(unsigned count, size_t size) { (void)count; (void)size; return (void *)1; }
'''
    with tempfile.TemporaryDirectory(prefix="reminder_service_") as directory:
        folder = Path(directory)
        for name, text in stubs.items():
            path = folder / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        source = folder / "test.c"
        source.write_text(SOURCE, encoding="utf-8")
        executable = folder / "test.exe"
        subprocess.run([args.cc, "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-O2", "-ffunction-sections",
            "-fdata-sections", "-Wl,--gc-sections", "-I", str(folder), "-I", str(ROOT),
            "-I", str(ROOT / "main/App"), "-I", str(ROOT / "main/Impl"), str(source),
            str(ROOT / "main/App/desk_companion_reminder_model.c"), "-o", str(executable)], env=env, check=True)
        subprocess.run([str(executable)], env=env, check=True, timeout=10)

if __name__ == "__main__":
    main()
