#ifndef DESK_COMPANION_WAKEWORD_H
#define DESK_COMPANION_WAKEWORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "Desk_Companion_status.h"

/* ESP-SR 私有平台 port；检测由音频采集任务串行调用，暂停期间保留模型。 */
desk_companion_status_t desk_companion_wakeword_init(size_t *samples_per_chunk);
bool desk_companion_wakeword_detect(int16_t *samples);
void desk_companion_wakeword_deinit(void);

#endif
