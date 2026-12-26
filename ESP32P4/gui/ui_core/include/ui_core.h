#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "lvgl.h"
#include "board_fl7702ni.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_CORE_HOR_RES 720
#define UI_CORE_VER_RES 720

esp_err_t ui_core_init(const board_fl7702ni_t *board);
void ui_core_lock(void);
void ui_core_unlock(void);
lv_display_t *ui_core_display(void);
int32_t ui_core_hor_res(void);
int32_t ui_core_ver_res(void);
bool ui_core_is_initialized(void);

/* Display backlight: `percent` is the brightness configured by the user / KNX.
 * The light theme fills the panel with bright surfaces, so it is driven at a
 * lower share of that value (see UI_LIGHT_THEME_BACKLIGHT_PCT in ui_core.c). */
void ui_core_backlight_set(uint8_t percent);
uint8_t ui_core_backlight_percent(void);
/* Re-applies the current brightness after the theme changed. */
void ui_core_backlight_refresh(void);

/* Screen off after this many seconds without touch input (0 = always on).
 * The value is stored in NVS and the panel wakes up on the next touch. */
void ui_core_screen_timeout_set(uint16_t seconds);
uint16_t ui_core_screen_timeout(void);

/* 灭屏/亮屏 (KNX object Screen_on_off): when set, the screen is kept on and the
 * no-touch timeout above is ignored (and a blanked screen wakes up); when
 * cleared the timeout applies again. */
void ui_core_screen_always_on_set(bool on);
bool ui_core_screen_always_on(void);

/* 屏保 (settings sheet -> 屏幕): while on, the panel never blanks; after the
 * no-touch timeout above the screensaver clock is shown instead (ui_screensaver).
 * Turning it on also turns 亮屏 on (`灭屏/亮屏` follows, see
 * ui_core_screen_always_on_set()), turning 灭屏 on turns the screensaver off.
 * Stored in NVS, so the panel comes back with the last choice. */
void ui_core_saver_set(bool on);
bool ui_core_saver(void);

/* True when the stack of the LVGL task lives in PSRAM (see ui_core_init()). */
bool ui_core_lvgl_stack_in_psram(void);

#ifdef __cplusplus
}
#endif
