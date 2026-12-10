"""编译实际业务模型，验证北京时间、周期、补响、回拨和容量边界。"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = r'''
#include "desk_companion_reminder_model.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int64_t at(const char *text)
{
    int64_t value = 0;
    assert(desk_reminder_parse_local(text, &value));
    return value;
}

int main(void)
{
    desk_reminder_store_t store;
    desk_reminder_model_init(&store);
    int64_t ignored;
    assert(!desk_reminder_parse_local("2026-02-29 12:00:00", &ignored));
    assert(!desk_reminder_parse_local("2026-10-09 24:00:00", &ignored));
    assert(!desk_reminder_parse_local("2026-1-09 08:00:00", &ignored));
    assert(at("2028-02-29 08:00:00") == 1835395200LL);
    char formatted[32];
    assert(desk_reminder_format_local(at("2099-12-31 23:59:59"), formatted, sizeof(formatted)));
    assert(strcmp(formatted, "2099-12-31 23:59:59") == 0);

    int64_t now = at("2026-10-09 08:00:00"); /* Friday */
    desk_reminder_item_t item = {.next_fire = now + 30, .alarm = 1, .text = "test"};
    assert(desk_reminder_model_set(&store, &item, 0) == -1);
    assert(desk_reminder_model_set(&store, &item, now) == 0 && item.id == 1);
    assert(!desk_reminder_model_poll(&store, now + 29));
    assert(desk_reminder_model_poll(&store, now + 30));
    assert(store.items[0].state == DESK_REMINDER_PENDING);
    assert(!desk_reminder_model_poll(&store, now + 31)); /* no duplicate */
    assert(desk_reminder_model_ack(&store.items[0], now + 31));
    assert(store.items[0].state == DESK_REMINDER_COMPLETED);
    assert(!desk_reminder_model_ack(&store.items[0], now + 32));

    item = (desk_reminder_item_t){.next_fire = now - 3600, .repeat = DESK_REMINDER_DAILY, .text = "daily"};
    assert(desk_reminder_model_set(&store, &item, now) >= 0);
    assert(item.next_fire == at("2026-10-10 07:00:00"));
    assert(desk_reminder_model_poll(&store, item.next_fire));
    desk_reminder_item_t *daily = &store.items[0];
    assert(desk_reminder_model_ack(daily, item.next_fire - 100)); /* clock rollback */
    assert(daily->next_fire == at("2026-10-11 07:00:00"));
    assert(desk_reminder_model_poll(&store, at("2026-11-20 07:05:00")));
    assert(daily->state == DESK_REMINDER_PENDING && daily->next_fire == at("2026-11-20 07:00:00"));
    daily->snooze_until = at("2026-11-20 07:15:00");
    daily->state = DESK_REMINDER_ACTIVE;
    assert(!desk_reminder_model_poll(&store, at("2026-11-20 07:14:59")));
    assert(desk_reminder_model_poll(&store, daily->snooze_until));
    assert(desk_reminder_model_ack(daily, at("2026-11-20 07:16:00")));
    assert(daily->next_fire == at("2026-11-21 07:00:00")); /* snooze preserves 7am */
    assert(desk_reminder_model_poll(&store, at("2026-11-22 07:11:00")));
    assert(daily->state == DESK_REMINDER_ACTIVE && daily->next_fire == at("2026-11-23 07:00:00"));

    assert(desk_reminder_next_repeat(now, 8 * 3600, 31) == at("2026-10-12 08:00:00"));
    assert(desk_reminder_next_repeat(now, 8 * 3600, 64) == at("2026-10-11 08:00:00"));
    item = (desk_reminder_item_t){.next_fire = at("2026-12-01 08:00:00"), .repeat = DESK_REMINDER_WEEKLY,
        .weekdays = 1, .text = "future Monday"};
    assert(desk_reminder_model_set(&store, &item, now) >= 0);
    assert(item.next_fire == at("2026-12-07 08:00:00")); /* future lower bound */
    uint32_t id = item.id;
    item.next_fire = now + 60;
    item.repeat = DESK_REMINDER_ONCE;
    assert(desk_reminder_model_set(&store, &item, now) >= 0 && item.id == id);
    assert(desk_reminder_model_poll(&store, now + 661));
    assert(store.items[1].state == DESK_REMINDER_MISSED);
    assert(desk_reminder_model_valid(&store));
    desk_reminder_store_t corrupt = store;
    corrupt.items[0].text[0] = '\0';
    assert(!desk_reminder_model_valid(&corrupt));

    desk_reminder_model_init(&store);
    for (int i = 0; i < DESK_REMINDER_CAPACITY; ++i)
    {
        item = (desk_reminder_item_t){.next_fire = now + 60 + i, .text = "capacity"};
        assert(desk_reminder_model_set(&store, &item, now) == i);
    }
    item = (desk_reminder_item_t){.next_fire = now + 60, .text = "overflow"};
    assert(desk_reminder_model_set(&store, &item, now) == -3);
    item.id = 999;
    assert(desk_reminder_model_set(&store, &item, now) == -2);
    assert(desk_reminder_model_valid(&store));
    puts("PASS: reminder model date/repeat/snooze/catch-up/rollback/capacity");
}
'''

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="reminder_test_") as directory:
        folder = Path(directory)
        source = folder / "test.c"
        source.write_text(SOURCE, encoding="utf-8")
        executable = folder / "test.exe"
        subprocess.run([args.cc, "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "main/App"), str(source),
                        str(ROOT / "main/App/desk_companion_reminder_model.c"), "-o", str(executable)], env=env, check=True)
        subprocess.run([str(executable)], env=env, check=True, timeout=10)

if __name__ == "__main__":
    main()
