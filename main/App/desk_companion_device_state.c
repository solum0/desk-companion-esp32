#include "desk_companion_device_state.h"

#include <stddef.h>

void desk_device_fsm_init(desk_device_fsm_t *fsm)
{
    if (fsm != NULL)
    {
        *fsm = (desk_device_fsm_t){.activity = DESK_DEVICE_STOPPED, .dialogue = DESK_DEVICE_IDLE,
                                 .preview_dialogue = DESK_DEVICE_IDLE};
    }
}

desk_device_state_t desk_device_fsm_get_state(const desk_device_fsm_t *fsm,
                                             const desk_device_context_t *context)
{
    if (fsm == NULL || context == NULL)
    {
        return DESK_DEVICE_STOPPED;
    }
    if (fsm->activity != DESK_DEVICE_IDLE)
    {
        return fsm->activity;
    }
    if (fsm->dialogue != DESK_DEVICE_IDLE)
    {
        return fsm->dialogue;
    }
    return context->ready && context->media_released && !context->provisioning ? DESK_DEVICE_IDLE : DESK_DEVICE_CONNECTING;
}

bool desk_device_fsm_wake_pending(const desk_device_fsm_t *fsm)
{
    return fsm != NULL && fsm->dialogue == DESK_DEVICE_WAKING;
}

bool desk_device_fsm_conversation_active(const desk_device_fsm_t *fsm)
{
    return fsm != NULL && fsm->activity == DESK_DEVICE_IDLE && fsm->dialogue != DESK_DEVICE_IDLE;
}

bool desk_device_fsm_dispatch(desk_device_fsm_t *fsm, desk_device_event_t event,
                               const desk_device_context_t *context)
{
    if (fsm == NULL || context == NULL || event < 0 || event >= DESK_DEVICE_EVENT_COUNT)
    {
        return false;
    }
    desk_device_state_t activity = fsm->activity;
    desk_device_state_t dialogue = fsm->dialogue;
    desk_device_state_t preview_dialogue = fsm->preview_dialogue;
    bool normal = activity == DESK_DEVICE_IDLE;
    bool quiescent = normal && dialogue == DESK_DEVICE_IDLE && context->media_released && !context->provisioning;
    if (activity == DESK_DEVICE_UPDATING && event != DESK_DEVICE_EVENT_OTA_END && event != DESK_DEVICE_EVENT_STOP)
    {
        return false;
    }
    if ((activity == DESK_DEVICE_STOPPED && event != DESK_DEVICE_EVENT_START) ||
        (activity == DESK_DEVICE_STOPPING && event != DESK_DEVICE_EVENT_STOPPED && event != DESK_DEVICE_EVENT_STOP))
    {
        return false;
    }
    switch (event)
    {
        case DESK_DEVICE_EVENT_OTA_BEGIN:
            if (!quiescent || !context->ready)
            {
                return false;
            }
            activity = DESK_DEVICE_UPDATING;
            break;
        case DESK_DEVICE_EVENT_OTA_END:
            if (activity != DESK_DEVICE_UPDATING)
            {
                return false;
            }
            activity = DESK_DEVICE_IDLE;
            dialogue = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_START:
            if (activity != DESK_DEVICE_STOPPED)
            {
                return false;
            }
            activity = DESK_DEVICE_IDLE;
            dialogue = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_WAKE:
            if ((!normal && activity != DESK_DEVICE_RINGING) || !context->ready || context->provisioning ||
                (normal && !context->media_released))
            {
                return false;
            }
            dialogue = DESK_DEVICE_WAKING;
            break;
        case DESK_DEVICE_EVENT_LISTEN:
            if (!normal || !context->ready || !context->media_released || context->provisioning ||
                (dialogue != DESK_DEVICE_WAKING && dialogue != DESK_DEVICE_RESUMING))
            {
                return false;
            }
            dialogue = DESK_DEVICE_LISTENING;
            break;
        case DESK_DEVICE_EVENT_THINK:
            if (!normal || !context->ready || context->provisioning || dialogue != DESK_DEVICE_LISTENING)
            {
                return false;
            }
            dialogue = DESK_DEVICE_THINKING;
            break;
        case DESK_DEVICE_EVENT_TTS_START:
            if (!normal || !context->ready || !context->media_released || context->provisioning ||
                (dialogue != DESK_DEVICE_LISTENING && dialogue != DESK_DEVICE_THINKING && dialogue != DESK_DEVICE_SPEAKING))
            {
                return false;
            }
            dialogue = DESK_DEVICE_SPEAKING;
            break;
        case DESK_DEVICE_EVENT_TTS_DRAINED:
            if (!normal || dialogue != DESK_DEVICE_SPEAKING)
            {
                return false;
            }
            dialogue = DESK_DEVICE_RESUMING;
            break;
        case DESK_DEVICE_EVENT_DIALOGUE_END:
        case DESK_DEVICE_EVENT_AUDIO_RESET:
            /* 响铃清理/持久化完成前，保留已经检测到的唤醒请求。 */
            if (activity != DESK_DEVICE_RINGING)
            {
                dialogue = DESK_DEVICE_IDLE;
            }
            break;
        case DESK_DEVICE_EVENT_PREVIEW_OPEN:
            if ((!normal && activity != DESK_DEVICE_CAMERA_PREVIEW) || context->provisioning ||
                (normal && !context->media_released))
            {
                return false;
            }
            activity = DESK_DEVICE_CAMERA_PREVIEW;
            if (normal)
            {
                preview_dialogue = dialogue;
            }
            dialogue = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_PREVIEW_CLOSED:
            if (activity != DESK_DEVICE_CAMERA_PREVIEW)
            {
                return false;
            }
            activity = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_PREVIEW_CANCEL:
            if (activity != DESK_DEVICE_CAMERA_PREVIEW)
            {
                return false;
            }
            activity = DESK_DEVICE_IDLE;
            dialogue = preview_dialogue;
            break;
        case DESK_DEVICE_EVENT_MONITOR_START:
            if (!quiescent || !context->ready || !context->camera_ready)
            {
                return false;
            }
            activity = DESK_DEVICE_MONITOR_STARTING;
            break;
        case DESK_DEVICE_EVENT_MONITOR_READY:
            if (activity != DESK_DEVICE_MONITOR_STARTING || !context->ready)
            {
                return false;
            }
            activity = DESK_DEVICE_MONITORING;
            break;
        case DESK_DEVICE_EVENT_MONITOR_STOP:
            if (activity != DESK_DEVICE_MONITOR_STARTING && activity != DESK_DEVICE_MONITORING &&
                activity != DESK_DEVICE_MONITOR_STOPPING)
            {
                return false;
            }
            activity = DESK_DEVICE_MONITOR_STOPPING;
            break;
        case DESK_DEVICE_EVENT_MONITOR_STOPPED:
            if (activity != DESK_DEVICE_MONITOR_STOPPING)
            {
                return false;
            }
            activity = DESK_DEVICE_IDLE;
            dialogue = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_RING_START:
            if ((!normal && activity != DESK_DEVICE_CAMERA_PREVIEW && activity != DESK_DEVICE_MONITOR_STARTING &&
                 activity != DESK_DEVICE_MONITORING && activity != DESK_DEVICE_MONITOR_STOPPING) ||
                dialogue == DESK_DEVICE_WAKING || context->provisioning)
            {
                return false;
            }
            activity = DESK_DEVICE_RINGING;
            dialogue = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_RING_END:
            if (activity != DESK_DEVICE_RINGING)
            {
                return false;
            }
            activity = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_PROVISION_REQUEST:
            /* 离线但资源已空闲时也能主动配网；等待唤醒的采样不阻止准入。 */
            if (!quiescent)
            {
                return false;
            }
            activity = DESK_DEVICE_PROVISIONING;
            break;
        case DESK_DEVICE_EVENT_PROVISION_STARTED:
            if (activity == DESK_DEVICE_RINGING)
            {
                return false;
            }
            activity = DESK_DEVICE_PROVISIONING;
            dialogue = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_PROVISION_END:
            if (activity != DESK_DEVICE_PROVISIONING)
            {
                return false;
            }
            activity = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_STOP:
            activity = DESK_DEVICE_STOPPING;
            dialogue = DESK_DEVICE_IDLE;
            break;
        case DESK_DEVICE_EVENT_STOPPED:
            if (activity != DESK_DEVICE_STOPPING)
            {
                return false;
            }
            activity = DESK_DEVICE_STOPPED;
            break;
        default:
            return false;
    }
    if (activity != DESK_DEVICE_CAMERA_PREVIEW)
    {
        preview_dialogue = DESK_DEVICE_IDLE;
    }
    if (activity != fsm->activity || dialogue != fsm->dialogue || preview_dialogue != fsm->preview_dialogue)
    {
        fsm->activity = activity;
        fsm->dialogue = dialogue;
        fsm->preview_dialogue = preview_dialogue;
        fsm->generation++;
    }
    return true;
}

bool desk_device_fsm_can(const desk_device_fsm_t *fsm, desk_device_event_t event,
                         const desk_device_context_t *context)
{
    if (fsm == NULL)
    {
        return false;
    }
    desk_device_fsm_t candidate = *fsm;
    return desk_device_fsm_dispatch(&candidate, event, context);
}

const char *desk_device_state_name(desk_device_state_t state)
{
    static const char *const names[] = {
        "stopped", "connecting", "idle", "waking", "listening", "thinking", "speaking", "resuming",
        "camera_preview", "monitor_starting", "monitoring", "monitor_stopping", "ringing", "provisioning", "updating", "stopping",
    };
    return state >= 0 && state < DESK_DEVICE_STATE_COUNT ? names[state] : "invalid";
}
