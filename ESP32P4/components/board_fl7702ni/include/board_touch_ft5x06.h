#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int16_t x;
    int16_t y;
    bool pressed;
    uint8_t points;
} board_touch_state_t;

esp_err_t board_touch_init(void);
bool board_touch_is_available(void);
void board_touch_get_state(board_touch_state_t *state);

#ifdef __cplusplus
}
#endif
