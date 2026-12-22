/* Network section of the settings sheet.
 *
 * Wi-Fi and Bluetooth both live on the ESP32-PICO-D4 co-processor, which the
 * ESP32-P4 keeps powered off until one of them is switched on. The rows here
 * power it up/down, list nearby access points (with an on-screen keyboard for
 * the password) and list pairable Bluetooth speakers. */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Builds the 网络 section inside `parent` (the settings sheet content). */
void ui_network_build(lv_obj_t *parent);

/* Called once per second while the sheet is visible; refreshes the labels. */
void ui_network_tick(void);

/* Removes timers and closes any open dialog; called when the sheet is
 * detached. */
void ui_network_detach(void);

/* Modals (also used from the other network callbacks). */
void ui_network_ap_open(void);
void ui_network_ap_close(void);
void ui_network_kb_open(const char *ssid);
void ui_network_kb_submit(void);
void ui_network_kb_close(void);
void ui_network_bt_open(void);
void ui_network_bt_close(void);

#ifdef __cplusplus
}
#endif