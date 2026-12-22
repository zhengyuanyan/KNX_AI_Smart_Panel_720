#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "lvgl.h"
#include "ui_page.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_NAV_MAX_PAGES 16
#define UI_NAV_MAX_STACK 8

esp_err_t ui_nav_init(void);
esp_err_t ui_nav_register_page(const ui_page_desc_t *desc);

/* Switch to a page as a root page (clears the back stack). */
esp_err_t ui_nav_goto(const char *page_id, void *arg);
/* Open a sub-page and remember the current page for ui_nav_back(). */
esp_err_t ui_nav_push(const char *page_id, void *arg);
/* Open the target of a page / function link: pages of the bottom navigation bar
 * are switched to as a root page, all other pages are pushed as a sub-page. */
esp_err_t ui_nav_open_link(const char *page_id, void *arg);
esp_err_t ui_nav_back(void);
bool ui_nav_can_back(void);

const char *ui_nav_current_page(void);
lv_obj_t *ui_nav_root(void);
lv_obj_t *ui_nav_content(void);

void ui_nav_set_title(const char *title);
void ui_nav_set_time(const char *time_text, const char *date_text);
void ui_nav_set_knx_online(bool online);
void ui_nav_set_wifi(bool connected);
void ui_nav_set_wifi_on(bool on);
void ui_nav_set_bt(bool on, bool connected);

#ifdef __cplusplus
}
#endif
