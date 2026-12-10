#pragma once

typedef enum
{
    PROJECT_OK = 0,
    PROJECT_ERR_INVALID_ARG = -1,
    PROJECT_ERR_INVALID_STATE = -2,
    PROJECT_ERR_NO_MEM = -3,
    PROJECT_ERR_IO = -4,
    PROJECT_ERR_TIMEOUT = -5,
} project_status_t;
