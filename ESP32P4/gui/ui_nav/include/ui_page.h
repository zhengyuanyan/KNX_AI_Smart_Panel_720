#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"
#include "ui_event.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_page ui_page_t;

/* Page interface: every page is built on demand inside the navigation content
 * area and destroyed when it is left, so temporary widgets do not accumulate. */
typedef struct {
    const char *id;       /* unique page id, e.g. "home" */
    const char *title;    /* page title shown in the status bar / bottom nav */
    const char *icon;     /* LV_SYMBOL_xxx shown in the bottom nav (optional) */
    bool show_in_nav;     /* add a quick-switch entry to the bottom navigation bar */
    bool hide_nav_bar;    /* page fills the screen: the bottom bar is hidden */

    /* Build the page UI inside parent and return its root object (or NULL). */
    lv_obj_t *(*create)(ui_page_t *page, lv_obj_t *parent);
    /* Optional cleanup before the root object is deleted. */
    void (*destroy)(ui_page_t *page);
    void (*on_show)(ui_page_t *page);
    void (*on_hide)(ui_page_t *page);
    /* Optional application events (device state updates, KNX status, ...). */
    void (*on_event)(ui_page_t *page, const ui_event_t *evt);
} ui_page_desc_t;

struct ui_page {
    const ui_page_desc_t *desc;
    lv_obj_t *root;
    void *arg;      /* argument passed to ui_nav_goto()/ui_nav_push() */
    bool visible;
};

#ifdef __cplusplus
}
#endif
