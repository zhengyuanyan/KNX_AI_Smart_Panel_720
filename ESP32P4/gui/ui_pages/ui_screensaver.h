#pragma once

/* 屏保 (screensaver): a full screen clock shown after the no-touch timeout when
 * the 屏保 switch of the settings sheet is on (ui_core_saver()). The clock
 * theme is chosen in the settings sheet (时钟主题) and kept in NVS; touching the
 * clock closes the screensaver and returns to the home page. */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UI_SAVER_CLOCK_DARK = 0, /* 深色指针: dark dial, red second hand */
    UI_SAVER_CLOCK_WHITE,    /* 白色指针: white dial with numerals */
    UI_SAVER_CLOCK_DIGITAL,  /* 数字时钟: big digits + Chinese date */
    UI_SAVER_CLOCK_COUNT,
} ui_saver_clock_t;

/* Builds the overlay on the top layer and starts the idle timer. Must be called
 * from the main task (it takes the LVGL lock itself). */
void ui_screensaver_init(void);

/* Clock theme shown by the screensaver (persisted, NVS panel/clk_thm). */
void ui_screensaver_clock_set(ui_saver_clock_t clock);
ui_saver_clock_t ui_screensaver_clock(void);
const char *ui_screensaver_clock_name(ui_saver_clock_t clock);

/* True while the clock covers the screen. */
bool ui_screensaver_active(void);

#ifdef __cplusplus
}
#endif
