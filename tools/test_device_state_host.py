"""编译实际设备状态模型，验证业务互斥、抢占恢复和全部可达状态/事件组合。"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

SOURCE = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "desk_companion_device_state.h"
static desk_device_context_t ready = {.ready = true, .media_released = true, .camera_ready = true};
static desk_device_fsm_t fsm;
static void reset(void) {
    desk_device_fsm_init(&fsm);
    assert(desk_device_fsm_get_state(&fsm, &ready) == DESK_DEVICE_STOPPED);
    assert(desk_device_fsm_dispatch(&fsm, DESK_DEVICE_EVENT_START, &ready));
}
static void step(desk_device_event_t event, desk_device_state_t expected) {
    assert(desk_device_fsm_dispatch(&fsm, event, &ready));
    assert(desk_device_fsm_get_state(&fsm, &ready) == expected);
}
static void busy(void) {
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_OTA_BEGIN, &ready));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_PROVISION_REQUEST, &ready));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_MONITOR_START, &ready));
}
static void invariant(const desk_device_fsm_t *model) {
    assert(model->activity >= DESK_DEVICE_STOPPED && model->activity < DESK_DEVICE_STATE_COUNT);
    if (model->activity == DESK_DEVICE_IDLE) {
        assert(model->dialogue >= DESK_DEVICE_IDLE && model->dialogue <= DESK_DEVICE_RESUMING);
    } else if (model->activity == DESK_DEVICE_RINGING) {
        assert(model->dialogue == DESK_DEVICE_IDLE || model->dialogue == DESK_DEVICE_WAKING);
    } else {
        assert(model->dialogue == DESK_DEVICE_IDLE);
    }
}
int main(void) {
    reset();
    step(DESK_DEVICE_EVENT_OTA_BEGIN, DESK_DEVICE_UPDATING);
    for (int event=0;event<DESK_DEVICE_EVENT_COUNT;++event) {
        if(event!=DESK_DEVICE_EVENT_OTA_END && event!=DESK_DEVICE_EVENT_STOP)
            assert(!desk_device_fsm_can(&fsm,event,&ready));
    }
    step(DESK_DEVICE_EVENT_OTA_END,DESK_DEVICE_IDLE);
    reset(); assert(desk_device_fsm_get_state(&fsm, &ready) == DESK_DEVICE_IDLE);
    assert(desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_MONITOR_START, &ready));
    assert(desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_PROVISION_REQUEST, &ready));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_TTS_START, &ready));
    desk_device_context_t offline = ready; offline.ready = false;
    assert(desk_device_fsm_get_state(&fsm, &offline) == DESK_DEVICE_CONNECTING);
    assert(desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_PROVISION_REQUEST, &offline));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_WAKE, &offline));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_MONITOR_START, &offline));
    desk_device_context_t unreleased = ready; unreleased.media_released = false;
    assert(desk_device_fsm_get_state(&fsm, &unreleased) == DESK_DEVICE_CONNECTING);
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_PROVISION_REQUEST, &unreleased));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_PREVIEW_OPEN, &unreleased));

    step(DESK_DEVICE_EVENT_WAKE, DESK_DEVICE_WAKING); busy();
    step(DESK_DEVICE_EVENT_LISTEN, DESK_DEVICE_LISTENING); busy();
    step(DESK_DEVICE_EVENT_THINK, DESK_DEVICE_THINKING); busy();
    assert(desk_device_fsm_conversation_active(&fsm));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_THINK, &ready));
    step(DESK_DEVICE_EVENT_TTS_START, DESK_DEVICE_SPEAKING); busy();
    step(DESK_DEVICE_EVENT_TTS_DRAINED, DESK_DEVICE_RESUMING); busy();
    assert(desk_device_fsm_conversation_active(&fsm));
    step(DESK_DEVICE_EVENT_LISTEN, DESK_DEVICE_LISTENING);
    step(DESK_DEVICE_EVENT_TTS_START, DESK_DEVICE_SPEAKING);
    step(DESK_DEVICE_EVENT_WAKE, DESK_DEVICE_WAKING);
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_TTS_START, &ready));
    step(DESK_DEVICE_EVENT_LISTEN, DESK_DEVICE_LISTENING);
    step(DESK_DEVICE_EVENT_DIALOGUE_END, DESK_DEVICE_IDLE);
    assert(!desk_device_fsm_conversation_active(&fsm));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_TTS_DRAINED, &ready));

    step(DESK_DEVICE_EVENT_MONITOR_START, DESK_DEVICE_MONITOR_STARTING); busy();
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_WAKE, &ready));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_PREVIEW_OPEN, &ready));
    step(DESK_DEVICE_EVENT_MONITOR_READY, DESK_DEVICE_MONITORING); busy();
    step(DESK_DEVICE_EVENT_MONITOR_STOP, DESK_DEVICE_MONITOR_STOPPING); busy();
    step(DESK_DEVICE_EVENT_AUDIO_RESET, DESK_DEVICE_MONITOR_STOPPING);
    step(DESK_DEVICE_EVENT_MONITOR_STOPPED, DESK_DEVICE_IDLE);

    step(DESK_DEVICE_EVENT_WAKE, DESK_DEVICE_WAKING);
    step(DESK_DEVICE_EVENT_LISTEN, DESK_DEVICE_LISTENING);
    step(DESK_DEVICE_EVENT_PREVIEW_OPEN, DESK_DEVICE_CAMERA_PREVIEW);
    step(DESK_DEVICE_EVENT_PREVIEW_CANCEL, DESK_DEVICE_LISTENING);
    step(DESK_DEVICE_EVENT_PREVIEW_OPEN, DESK_DEVICE_CAMERA_PREVIEW); busy();
    step(DESK_DEVICE_EVENT_AUDIO_RESET, DESK_DEVICE_CAMERA_PREVIEW);
    step(DESK_DEVICE_EVENT_RING_START, DESK_DEVICE_RINGING); busy();
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_PREVIEW_CLOSED, &ready));
    step(DESK_DEVICE_EVENT_WAKE, DESK_DEVICE_RINGING);
    assert(desk_device_fsm_wake_pending(&fsm) && !desk_device_fsm_conversation_active(&fsm));
    step(DESK_DEVICE_EVENT_AUDIO_RESET, DESK_DEVICE_RINGING);
    assert(desk_device_fsm_wake_pending(&fsm));
    step(DESK_DEVICE_EVENT_RING_END, DESK_DEVICE_WAKING);
    step(DESK_DEVICE_EVENT_LISTEN, DESK_DEVICE_LISTENING);
    step(DESK_DEVICE_EVENT_DIALOGUE_END, DESK_DEVICE_IDLE);

    step(DESK_DEVICE_EVENT_PROVISION_REQUEST, DESK_DEVICE_PROVISIONING); busy();
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_RING_START, &ready));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_WAKE, &ready));
    assert(!desk_device_fsm_can(&fsm, DESK_DEVICE_EVENT_PREVIEW_OPEN, &ready));
    step(DESK_DEVICE_EVENT_AUDIO_RESET, DESK_DEVICE_PROVISIONING);
    assert(desk_device_fsm_dispatch(&fsm, DESK_DEVICE_EVENT_PROVISION_END, &offline));
    assert(desk_device_fsm_get_state(&fsm, &offline) == DESK_DEVICE_CONNECTING);
    step(DESK_DEVICE_EVENT_STOP, DESK_DEVICE_STOPPING);
    for (int event = 0; event < DESK_DEVICE_EVENT_COUNT; ++event) {
        if (event != DESK_DEVICE_EVENT_STOP && event != DESK_DEVICE_EVENT_STOPPED)
            assert(!desk_device_fsm_can(&fsm, event, &ready));
    }
    step(DESK_DEVICE_EVENT_STOPPED, DESK_DEVICE_STOPPED);

    /* 对可达业务/对话组合遍历所有事件及 16 种资源事实，检查非法事件不改变实例。 */
    desk_device_fsm_t reachable[64]; unsigned count = 1, checks = 0;
    desk_device_fsm_init(&reachable[0]);
    for (unsigned index = 0; index < count; ++index) {
        invariant(&reachable[index]);
        for (unsigned resources = 0; resources < 16; ++resources) {
            desk_device_context_t context = {
                .ready = (resources & 1) != 0, .media_released = (resources & 2) != 0,
                .camera_ready = (resources & 4) != 0, .provisioning = (resources & 8) != 0,
            };
            for (int event = 0; event < DESK_DEVICE_EVENT_COUNT; ++event) {
                desk_device_fsm_t candidate = reachable[index], original = candidate;
                bool allowed = desk_device_fsm_can(&candidate, event, &context);
                assert(candidate.activity == original.activity && candidate.dialogue == original.dialogue &&
                       candidate.generation == original.generation);
                assert(desk_device_fsm_dispatch(&candidate, event, &context) == allowed); ++checks;
                invariant(&candidate);
                if (!allowed) {
                    assert(candidate.activity == original.activity && candidate.dialogue == original.dialogue &&
                           candidate.generation == original.generation);
                }
                bool found = false;
                for (unsigned i = 0; i < count; ++i)
                    if (candidate.activity == reachable[i].activity && candidate.dialogue == reachable[i].dialogue &&
                        candidate.preview_dialogue == reachable[i].preview_dialogue) found = true;
                if (!found) { assert(count < 64); reachable[count++] = candidate; }
            }
        }
    }
    /* 思考阶段及其相机抢占恢复快照新增两个可达组合。 */
    assert(count == 21);
    assert(!desk_device_fsm_dispatch(NULL, DESK_DEVICE_EVENT_WAKE, &ready));
    assert(!desk_device_fsm_dispatch(&fsm, DESK_DEVICE_EVENT_COUNT, &ready));
    for (int state = 0; state < DESK_DEVICE_STATE_COUNT; ++state)
        assert(strcmp(desk_device_state_name(state), "invalid"));
    printf("PASS device FSM: dialogue, wake interruption, ring handoff, preview, monitor stop acknowledgement, provisioning, shutdown; %u reachable combinations / %u event-resource checks\n", count, checks);
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=shutil.which("gcc"))
    args = parser.parse_args()
    if not args.cc:
        parser.error("需要主机 GCC，使用 --cc 指定路径")
    env = os.environ.copy()
    env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]
    with tempfile.TemporaryDirectory(prefix="desk-device-state-") as directory:
        source = Path(directory) / "state_test.c"
        source.write_text(SOURCE, encoding="utf-8")
        executable = source.with_suffix(".exe" if os.name == "nt" else "")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-O2",
                        "-I", str(ROOT / "main/App"), str(source),
                        str(ROOT / "main/App/desk_companion_device_state.c"), "-o", str(executable)], env=env, check=True)
        subprocess.run([str(executable)], env=env, check=True, timeout=10)


if __name__ == "__main__":
    main()
