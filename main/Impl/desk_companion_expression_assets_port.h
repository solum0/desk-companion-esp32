#ifndef DESK_COMPANION_EXPRESSION_ASSETS_PORT_H
#define DESK_COMPANION_EXPRESSION_ASSETS_PORT_H

#include <stddef.h>
#include "Desk_Companion_status.h"

/* 只读资源映射由页面及自检共享；成功 open 必须配对一次 close，调用方串行化。 */
desk_companion_status_t desk_expression_assets_open(const void **data, size_t *size);
void desk_expression_assets_close(void);

#endif
