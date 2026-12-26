#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "lvgl.h"
#include "ui_core.h"
#include "ui_event.h"
#include "ui_theme.h"
#include "ui_status_bar.h"
#include "ui_navigation.h"
#include "ui_nav.h"

static const char *TAG = "ui_nav";

typedef struct {
    const ui_page_desc_t *desc;
    void *arg;
} nav_stack_entry_t;

static lv_obj_t *s_root;
static lv_obj_t *s_content;
static ui_status_bar_t *s_status;
static ui_navigation_t *s_navbar;

static const ui_page_desc_t *s_pages[UI_NAV_MAX_PAGES];
static size_t s_page_count;

static ui_page_t s_current;
static bool s_has_current;
static nav_stack_entry_t s_stack[UI_NAV_MAX_STACK];
static size_t s_stack_len;

static char s_time_text[16] = "--:--";
static char s_date_text[24] = "";
static bool s_knx_online;
static bool s_wifi_on;
static bool s_wifi_connected;
static bool s_bt_on;
static bool s_bt_connected;
/* Which radio was switched on last: its icon goes in front of the icon group. */
static int s_last_radio_on;
static char s_title_override[48];
static bool s_initialized;

static const ui_page_desc_t *find_page(const char *id);
static void root_build(void);
static void page_load(const ui_page_desc_t *desc, void *arg);
static void update_status(void);
static void update_navbar_active(void);
static esp_err_t do_goto(const char *page_id, void *arg, bool push);

static void emit_page_changed(void)
{
    ui_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = UI_EVENT_PAGE_CHANGED;
    evt.id = s_current.desc != NULL ? (uint32_t)(uintptr_t)s_current.desc : 0;
    if (s_current.desc != NULL && s_current.desc->id != NULL) {
        snprintf(evt.text, sizeof(evt.text), "%s", s_current.desc->id);
    }
    ui_event_post(&evt);
}

static void update_status(void)
{
    if (s_status == NULL) {
        return;
    }
    const char *title = "";
    if (s_title_override[0] != '\0') {
        title = s_title_override;
    } else if (s_current.desc != NULL && s_current.desc->title != NULL) {
        title = s_current.desc->title;
    }
    ui_status_bar_set_title(s_status, title);
    ui_status_bar_set_back_visible(s_status, s_stack_len > 0);
    ui_status_bar_set_time(s_status, s_time_text, s_date_text);
    ui_status_bar_set_knx(s_status, s_knx_online);
    /* Radio icons, phone style: the icon switched on last is applied last so it
     * ends up in front of the group (this also restores the order when the
     * status bar was rebuilt, e.g. after a theme change). */
    if (s_wifi_on && s_bt_on && s_last_radio_on == 1) {
        ui_status_bar_set_bt(s_status, s_bt_on, s_bt_connected);
        ui_status_bar_set_wifi(s_status, s_wifi_on, s_wifi_connected);
    } else {
        ui_status_bar_set_wifi(s_status, s_wifi_on, s_wifi_connected);
        ui_status_bar_set_bt(s_status, s_bt_on, s_bt_connected);
    }
}

static void update_navbar_active(void)
{
    if (s_navbar == NULL) {
        return;
    }
    int nav_index = 0;
    int active = -1;
    for (size_t i = 0; i < s_page_count; i++) {
        if (!s_pages[i]->show_in_nav) {
            continue;
        }
        if (s_has_current && s_current.desc == s_pages[i]) {
            active = nav_index;
        }
        nav_index++;
    }
    if (active >= 0) {
        ui_navigation_set_active(s_navbar, active);
    }
}

static void page_unload(void)
{
    if (!s_has_current) {
        return;
    }
    ui_page_t *page = &s_current;
    if (page->desc != NULL) {
        if (page->desc->on_hide != NULL) {
            page->desc->on_hide(page);
        }
        if (page->desc->destroy != NULL) {
            page->desc->destroy(page);
        }
    }
    if (page->root != NULL) {
        lv_obj_delete(page->root);
    }
    memset(&s_current, 0, sizeof(s_current));
    s_has_current = false;
}

static void page_load(const ui_page_desc_t *desc, void *arg)
{
    page_unload();
    memset(&s_current, 0, sizeof(s_current));
    s_current.desc = desc;
    s_current.arg = arg;
    if (desc->create != NULL) {
        s_current.root = desc->create(&s_current, s_content);
    }
    s_current.visible = true;
    s_has_current = true;
    if (s_navbar != NULL) {
        /* Pages without a bottom bar entry use the whole screen instead. */
        ui_navigation_set_visible(s_navbar, !desc->hide_nav_bar);
    }
    if (desc->on_show != NULL) {
        desc->on_show(&s_current);
    }
}

static void status_back_cb(void *user_data)
{
    (void)user_data;
    ui_nav_back();
}

static void nav_bar_cb(int index, void *user_data)
{
    (void)user_data;
    int nav_index = 0;
    for (size_t i = 0; i < s_page_count; i++) {
        if (!s_pages[i]->show_in_nav) {
            continue;
        }
        if (nav_index == index) {
            do_goto(s_pages[i]->id, NULL, false);
            return;
        }
        nav_index++;
    }
}

static void root_build(void)
{
    if (s_root != NULL) {
        /* The status bar and the navigation bar own heap allocated structs (and
         * the navigation bar its timers): release them before their root goes. */
        if (s_status != NULL) {
            ui_status_bar_destroy(s_status);
            s_status = NULL;
        }
        if (s_navbar != NULL) {
            ui_navigation_destroy(s_navbar);
            s_navbar = NULL;
        }
        lv_obj_delete(s_root);
        s_root = NULL;
        s_content = NULL;
    }
    const ui_theme_t *th = ui_theme_get();

    s_root = lv_obj_create(NULL);
    if (s_root == NULL) {
        return;
    }
    lv_obj_add_style(s_root, &th->screen, 0);
    lv_obj_set_flex_flow(s_root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(s_root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scrollable(s_root, false);

    s_status = ui_status_bar_create(s_root);
    if (s_status != NULL) {
        ui_status_bar_set_back_cb(s_status, status_back_cb, NULL);
    }

    s_content = lv_obj_create(s_root);
    if (s_content != NULL) {
        lv_obj_set_width(s_content, LV_PCT(100));
        lv_obj_set_flex_grow(s_content, 1);
        lv_obj_set_style_bg_opa(s_content, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_content, 0, 0);
        lv_obj_set_style_shadow_width(s_content, 0, 0);
        lv_obj_set_style_radius(s_content, 0, 0);
        lv_obj_set_style_pad_all(s_content, 0, 0);
        lv_obj_set_scrollable(s_content, false);
    }

    s_navbar = ui_navigation_create(s_root, nav_bar_cb, NULL);
    if (s_navbar != NULL) {
        for (size_t i = 0; i < s_page_count; i++) {
            if (s_pages[i]->show_in_nav) {
                ui_navigation_add_item(s_navbar, s_pages[i]->icon, s_pages[i]->title);
            }
        }
    }
    update_status();
    update_navbar_active();
    lv_screen_load(s_root);
}

static void rebuild_all(void)
{
    const ui_page_desc_t *desc = s_current.desc;
    void *arg = s_current.arg;
    bool had_page = s_has_current;
    page_unload();
    root_build();
    if (had_page && desc != NULL) {
        page_load(desc, arg);
        update_status();
        update_navbar_active();
    }
}

static void theme_changed_cb(ui_theme_mode_t mode, void *user_data)
{
    (void)mode;
    (void)user_data;
    rebuild_all();
}

static void nav_event_handler(const ui_event_t *evt, void *user_data)
{
    (void)user_data;
    if (evt == NULL) {
        return;
    }
    if (evt->type == UI_EVENT_KNX_STATUS) {
        s_knx_online = evt->value != 0;
        update_status();
    } else if (evt->type == UI_EVENT_WIFI_STATUS) {
        bool was_on = s_wifi_on;
        s_wifi_on = (evt->value & 1) != 0;
        s_wifi_connected = (evt->value & 2) != 0;
        if (s_wifi_on && !was_on) {
            s_last_radio_on = 1;
        }
        update_status();
    } else if (evt->type == UI_EVENT_BT_STATUS) {
        bool was_on = s_bt_on;
        s_bt_on = (evt->value & 1) != 0;
        s_bt_connected = (evt->value & 2) != 0;
        if (s_bt_on && !was_on) {
            s_last_radio_on = 2;
        }
        update_status();
    }
    if (s_has_current && s_current.desc != NULL && s_current.desc->on_event != NULL) {
        s_current.desc->on_event(&s_current, evt);
    }
}

static const ui_page_desc_t *find_page(const char *id)
{
    if (id == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < s_page_count; i++) {
        if (s_pages[i]->id != NULL && strcmp(s_pages[i]->id, id) == 0) {
            return s_pages[i];
        }
    }
    return NULL;
}

static esp_err_t do_goto(const char *page_id, void *arg, bool push)
{
    const ui_page_desc_t *desc = find_page(page_id);
    if (desc == NULL) {
        ESP_LOGW(TAG, "page \"%s\" not registered", page_id != NULL ? page_id : "(null)");
        return ESP_ERR_NOT_FOUND;
    }
    if (push && s_has_current) {
        if (s_stack_len >= UI_NAV_MAX_STACK) {
            ESP_LOGW(TAG, "back stack full");
            return ESP_ERR_NO_MEM;
        }
    } else {
        s_stack_len = 0;
    }
    ui_core_lock();
    if (push && s_has_current) {
        s_stack[s_stack_len].desc = s_current.desc;
        s_stack[s_stack_len].arg = s_current.arg;
        s_stack_len++;
    }
    s_title_override[0] = '\0';
    page_load(desc, arg);
    update_status();
    update_navbar_active();
    ui_core_unlock();
    emit_page_changed();
    ESP_LOGI(TAG, "page -> %s (stack=%u)", desc->id, (unsigned)s_stack_len);
    return ESP_OK;
}

esp_err_t ui_nav_register_page(const ui_page_desc_t *desc)
{
    if (desc == NULL || desc->id == NULL || desc->create == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_page_count >= UI_NAV_MAX_PAGES) {
        ESP_LOGE(TAG, "too many pages");
        return ESP_ERR_NO_MEM;
    }
    if (find_page(desc->id) != NULL) {
        ESP_LOGW(TAG, "page \"%s\" already registered", desc->id);
        return ESP_ERR_INVALID_STATE;
    }
    s_pages[s_page_count++] = desc;
    if (s_initialized && desc->show_in_nav && s_navbar != NULL) {
        ui_core_lock();
        ui_navigation_add_item(s_navbar, desc->icon, desc->title);
        update_navbar_active();
        ui_core_unlock();
    }
    return ESP_OK;
}

esp_err_t ui_nav_goto(const char *page_id, void *arg)
{
    return do_goto(page_id, arg, false);
}

esp_err_t ui_nav_push(const char *page_id, void *arg)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    return do_goto(page_id, arg, true);
}

esp_err_t ui_nav_open_link(const char *page_id, void *arg)
{
    if (!s_initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    const ui_page_desc_t *desc = find_page(page_id);
    if (desc == NULL) {
        ESP_LOGW(TAG, "page \"%s\" not registered", page_id != NULL ? page_id : "(null)");
        return ESP_ERR_NOT_FOUND;
    }
    return do_goto(page_id, arg, !desc->show_in_nav);
}

esp_err_t ui_nav_back(void)
{
    if (!s_initialized || s_stack_len == 0) {
        return ESP_ERR_NOT_FOUND;
    }
    ui_core_lock();
    nav_stack_entry_t entry = s_stack[--s_stack_len];
    s_title_override[0] = '\0';
    page_load(entry.desc, entry.arg);
    update_status();
    update_navbar_active();
    ui_core_unlock();
    emit_page_changed();
    if (entry.desc != NULL) {
        ESP_LOGI(TAG, "page <- %s (stack=%u)", entry.desc->id, (unsigned)s_stack_len);
    }
    return ESP_OK;
}

bool ui_nav_can_back(void)
{
    return s_stack_len > 0;
}

const char *ui_nav_current_page(void)
{
    if (!s_has_current || s_current.desc == NULL) {
        return NULL;
    }
    return s_current.desc->id;
}

lv_obj_t *ui_nav_root(void)
{
    return s_root;
}

lv_obj_t *ui_nav_content(void)
{
    return s_content;
}

void ui_nav_set_title(const char *title)
{
    snprintf(s_title_override, sizeof(s_title_override), "%s", title != NULL ? title : "");
    ui_core_lock();
    update_status();
    ui_core_unlock();
}

void ui_nav_set_time(const char *time_text, const char *date_text)
{
    if (time_text != NULL) {
        snprintf(s_time_text, sizeof(s_time_text), "%s", time_text);
    }
    if (date_text != NULL) {
        snprintf(s_date_text, sizeof(s_date_text), "%s", date_text);
    }
    ui_core_lock();
    update_status();
    ui_core_unlock();
}

void ui_nav_set_knx_online(bool online)
{
    s_knx_online = online;
    ui_core_lock();
    update_status();
    ui_core_unlock();
}

void ui_nav_set_wifi(bool connected)
{
    s_wifi_connected = connected;
    ui_core_lock();
    update_status();
    ui_core_unlock();
}

void ui_nav_set_wifi_on(bool on)
{
    s_wifi_on = on;
    ui_core_lock();
    update_status();
    ui_core_unlock();
}

void ui_nav_set_bt(bool on, bool connected)
{
    s_bt_on = on;
    s_bt_connected = connected;
    ui_core_lock();
    update_status();
    ui_core_unlock();
}

esp_err_t ui_nav_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }
    ui_core_lock();
    root_build();
    ui_core_unlock();
    if (s_root == NULL) {
        return ESP_ERR_NO_MEM;
    }

    static const ui_event_type_t k_events[] = {
        UI_EVENT_KNX_STATUS, UI_EVENT_WIFI_STATUS, UI_EVENT_BT_STATUS, UI_EVENT_DEVICE_STATE,
        UI_EVENT_DEVICE_VALUE, UI_EVENT_SYSTEM_VALUE, UI_EVENT_SCENE_ACTIVATED, UI_EVENT_AUDIO_STATE,
        UI_EVENT_WEATHER, UI_EVENT_MUSIC, UI_EVENT_CUSTOM,
    };
    for (size_t i = 0; i < sizeof(k_events) / sizeof(k_events[0]); i++) {
        ui_event_subscribe(k_events[i], nav_event_handler, NULL);
    }
    ui_theme_register_listener(theme_changed_cb, NULL);
    s_initialized = true;
    ESP_LOGI(TAG, "navigation ready (pages=%u)", (unsigned)s_page_count);
    return ESP_OK;
}
