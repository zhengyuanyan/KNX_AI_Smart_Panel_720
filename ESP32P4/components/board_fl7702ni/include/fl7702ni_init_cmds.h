#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t cmd;
    uint16_t params_offset;
    uint8_t param_len;
    uint16_t delay_ms;
} fl7702ni_init_cmd_t;

extern const fl7702ni_init_cmd_t fl7702ni_init_cmds[];
extern const size_t fl7702ni_init_cmds_count;

const uint8_t *fl7702ni_init_params_data(void);
