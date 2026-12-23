#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the UI pages with ui_nav. The page structure is taken from
 * KNX_Smart_Panel_720.xml (see tools/gen_device_model.py):
 *   home       Home page: the environment items Item 1 / Item 2 of the XML
 *              "Home page" block (Display_function, description, unit) plus the
 *              navigation associated functions 1..4
 *   page<n>    one page per XML function page (Page module): either the single
 *              channel selected by Function_4 or the Icon_1..Icon_6 grid
 *              (channel 1..80 or linked page 81..95)
 *   settings   local configuration, KNX service state, model / page / object info
 *   channel    channel control page pushed from a function page
 *              (ui_nav_push("channel", device id + 1))
 * Needs knx_service_init() and device_model_load_xml() to have run before. */
esp_err_t ui_pages_init(void);

#ifdef __cplusplus
}
#endif
