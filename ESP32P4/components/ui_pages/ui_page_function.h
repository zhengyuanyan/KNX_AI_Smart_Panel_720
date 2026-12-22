#pragma once

/* XML function pages (Page module of KNX_Smart_Panel_720.xml).
 * Every page is registered with its own ui_page_desc_t whose id is "page<n>"
 * (n = 1..DM_XML_PAGE_COUNT); the callbacks below resolve the page through
 * that id. */

#include "lvgl.h"
#include "ui_page.h"

#ifdef __cplusplus
extern "C" {
#endif

lv_obj_t *ui_page_function_create(ui_page_t *page, lv_obj_t *parent);
void ui_page_function_destroy(ui_page_t *page);
void ui_page_function_on_show(ui_page_t *page);
void ui_page_function_on_event(ui_page_t *page, const ui_event_t *evt);

#ifdef __cplusplus
}
#endif
