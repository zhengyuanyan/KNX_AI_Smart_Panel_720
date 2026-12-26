/* Page registration and application level UI bridges (clock, KNX status).
 *
 * The page set follows KNX_Smart_Panel_720.xml: the Home page and one page per
 * XML function page (Page module instances); the channel control page is
 * pushed from the function pages. Settings live in the slide-down sheet that
 * the home page opens (ui_settings_sheet). */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui_nav.h"
#include "ui_core.h"
#include "ui_navigation.h"
#include "ui_event.h"
#include "device_model.h"
#include "knx_service.h"
#include "ui_pages.h"
#include "ui_page_function.h"
#include "ui_screensaver.h"

static const char *TAG = "ui_pages";

extern const ui_page_desc_t ui_page_home_desc;
extern const ui_page_desc_t ui_page_channel_desc;

/* The bottom navigation bar holds 8 entries, one of them is 首页, so at most 7
 * function pages can be listed there (设置不在导航栏，由首页下滑呼出). A function
 * page with Show_in_bottom_menu = 0 is not listed: it is opened by a link as a
 * sub-page (with a back button) and fills the screen without the bottom bar. */
#define UI_PAGES_NAV_PAGE_MAX (UI_NAVIGATION_MAX_ITEMS - 1)
#define UI_PAGES_DYNAMIC_MAX 15

static ui_page_desc_t s_function_pages[UI_PAGES_DYNAMIC_MAX];
static char s_function_page_ids[UI_PAGES_DYNAMIC_MAX][8];
static char s_function_page_titles[UI_PAGES_DYNAMIC_MAX][24];
static bool s_task_started;

/* Status bar clock: the date / time panel objects of the XML application when
 * KNX provides them, otherwise the system clock set by SNTP (NTP,
 * ntp.aliyun.com via weather_service; local time zone set in app_main). */
#define CLOCK_TIME_VALID_SINCE 1700000000 /* 2023-11-14: below that the RTC was never set */

static void update_clock(void)
{
    static char s_last_time[12] = "";
    static char s_last_date[16] = "";
    char time_text[12] = "--:--";
    char date_text[16] = "";
    knx_value_t v;
    memset(&v, 0, sizeof(v));
    bool knx_time = false;
    if (dm_system_value(DM_SYS_TIME, &v) && v.type == KNX_VAL_TIME) {
        snprintf(time_text, sizeof(time_text), "%02u:%02u", (unsigned)v.v.time.hour,
                 (unsigned)v.v.time.minute);
        knx_time = true;
    }
    if (dm_system_value(DM_SYS_DATE, &v) && v.type == KNX_VAL_DATE) {
        snprintf(date_text, sizeof(date_text), "%02u-%02u", (unsigned)v.v.date.month,
                 (unsigned)v.v.date.day);
    }
    time_t now = time(NULL);
    if (now >= CLOCK_TIME_VALID_SINCE) {
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        if (!knx_time) {
            snprintf(time_text, sizeof(time_text), "%02u:%02u", (unsigned)tm_now.tm_hour,
                     (unsigned)tm_now.tm_min);
        }
        if (date_text[0] == '\0') {
            snprintf(date_text, sizeof(date_text), "%02u-%02u", (unsigned)(tm_now.tm_mon + 1),
                     (unsigned)tm_now.tm_mday);
        }
    }
    /* Only touch the labels when something changed (a 1 Hz redraw of the status
     * bar would cost a frame every second). */
    if (strcmp(s_last_time, time_text) == 0 && strcmp(s_last_date, date_text) == 0) {
        return;
    }
    snprintf(s_last_time, sizeof(s_last_time), "%s", time_text);
    snprintf(s_last_date, sizeof(s_last_date), "%s", date_text);
    ui_nav_set_time(time_text, date_text);
}

static void system_event_handler(const ui_event_t *evt, void *user_data)
{
    (void)user_data;
    if (evt == NULL || evt->type != UI_EVENT_SYSTEM_VALUE) {
        return;
    }
    if (evt->id == DM_SYS_TIME || evt->id == DM_SYS_DATE) {
        update_clock();
    } else if (evt->id == DM_SYS_SCREEN_ON) {
        /* 灭屏/亮屏: 亮屏 keeps the panel lit, 灭屏 hands it back to the
         * no-touch timeout (ui_core's screen_idle_cb). */
        ui_core_screen_always_on_set(evt->value != 0);
    }
}

/* Keeps the status bar and the settings page in sync with the KNX service. */
static void knx_link_task(void *arg)
{
    (void)arg;
    bool last_online = false;
    bool last_configured = false;
    bool first = true;
    uint32_t ticks = 0;
    while (true) {
        bool online = knx_service_online();
        bool configured = knx_service_configured();
        if (first || online != last_online || configured != last_configured || ticks % 5 == 0) {
            first = false;
            last_online = online;
            last_configured = configured;
            ui_event_t evt;
            memset(&evt, 0, sizeof(evt));
            evt.type = UI_EVENT_KNX_STATUS;
            evt.value = online ? 1 : 0;
            evt.aux = configured ? 1 : 0;
            ui_event_post(&evt);
        }
        ticks++;
        update_clock(); /* keeps the NTP time of the status bar current */
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static size_t register_function_pages(size_t *nav_pages_out)
{
    size_t count = 0;
    size_t nav_pages = 0;
    for (int i = 0; i < dm_ui_page_count() && i < UI_PAGES_DYNAMIC_MAX; i++) {
        const dm_ui_page_t *page = dm_ui_page(i);
        if (page == NULL || page->number == 0) {
            continue;
        }
        snprintf(s_function_page_ids[count], sizeof(s_function_page_ids[count]), "page%u",
                 (unsigned)page->number);
        snprintf(s_function_page_titles[count], sizeof(s_function_page_titles[count]), "%s", page->name);
        ui_page_desc_t *desc = &s_function_pages[count];
        memset(desc, 0, sizeof(*desc));
        desc->id = s_function_page_ids[count];
        desc->title = s_function_page_titles[count];
        desc->icon = LV_SYMBOL_LIST;
        bool in_menu = page->show_in_menu != 0;
        if (in_menu && nav_pages >= UI_PAGES_NAV_PAGE_MAX) {
            ESP_LOGW(TAG, "page %u: bottom bar is full (%d entries), shown as a sub-page only",
                     (unsigned)page->number, UI_PAGES_NAV_PAGE_MAX);
            in_menu = false;
        }
        if (in_menu) {
            nav_pages++;
        }
        desc->show_in_nav = in_menu;
        desc->hide_nav_bar = !in_menu;
        desc->create = ui_page_function_create;
        desc->destroy = ui_page_function_destroy;
        desc->on_show = ui_page_function_on_show;
        desc->on_event = ui_page_function_on_event;
        esp_err_t err = ui_nav_register_page(desc);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "register page %s failed: %s", desc->id, esp_err_to_name(err));
            if (nav_pages_out != NULL) {
                *nav_pages_out = nav_pages;
            }
            return count;
        }
        count++;
    }
    if (nav_pages_out != NULL) {
        *nav_pages_out = nav_pages;
    }
    return count;
}

esp_err_t ui_pages_init(void)
{
    esp_err_t err = ui_nav_register_page(&ui_page_home_desc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register page %s failed: %s", ui_page_home_desc.id, esp_err_to_name(err));
        return err;
    }
    size_t nav_pages = 0;
    size_t function_pages = register_function_pages(&nav_pages);
    err = ui_nav_register_page(&ui_page_channel_desc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register page %s failed: %s", ui_page_channel_desc.id, esp_err_to_name(err));
        return err;
    }

    ui_event_subscribe(UI_EVENT_SYSTEM_VALUE, system_event_handler, NULL);
    update_clock();
    /* The KNX object 灭屏/亮屏 has no value until ETS or the settings switch
     * writes it: default is 灭屏 (the no-touch timeout applies). */
    knx_value_t screen_on;
    memset(&screen_on, 0, sizeof(screen_on));
    if (dm_system_value(DM_SYS_SCREEN_ON, &screen_on)) {
        ui_core_screen_always_on_set(screen_on.v.boolean);
    }
    ui_screensaver_init();
    if (!s_task_started) {
        s_task_started = true;
        xTaskCreate(knx_link_task, "knx_link", 3072, NULL, 2, NULL);
    }
    ESP_LOGI(TAG,
             "registered pages from %s: 首页, %u function page(s) (%u in the bottom bar, %u as "
             "sub-page) (%d device(s), %d field(s), %d home item(s))",
             dm_ui_uses_ets() ? "ETS parameters" : "XML defaults", (unsigned)function_pages,
             (unsigned)nav_pages, (unsigned)(function_pages - nav_pages), dm_device_count(),
             dm_field_count(), dm_ui_home_item_count());
    return ESP_OK;
}
