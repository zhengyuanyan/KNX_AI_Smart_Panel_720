#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_button.h"
#include "ui_popup.h"

struct ui_popup {
    lv_obj_t *backdrop;
    lv_obj_t *card;
    lv_obj_t *title;
    lv_obj_t *message;
    ui_button_t *ok_btn; /* destroyed with the popup, its struct is heap allocated */
    lv_timer_t *timer;
};

static void popup_close_cb(lv_event_t *e)
{
    ui_popup_t *popup = (ui_popup_t *)lv_event_get_user_data(e);
    if (popup == NULL) {
        return;
    }
    if (lv_event_get_code(e) == LV_EVENT_CLICKED && popup->backdrop != NULL) {
        /* Ignore clicks inside the card, close only on backdrop taps. */
        if (lv_event_get_target_obj(e) != popup->backdrop) {
            return;
        }
    }
    ui_popup_destroy(popup);
}

static void popup_button_cb(ui_button_t *btn, void *user_data)
{
    (void)btn;
    ui_popup_destroy((ui_popup_t *)user_data);
}

static void popup_timer_cb(lv_timer_t *timer)
{
    ui_popup_t *popup = (ui_popup_t *)lv_timer_get_user_data(timer);
    if (popup != NULL) {
        ui_popup_destroy(popup);
    }
}

ui_popup_t *ui_popup_create(const char *title, const char *message)
{
    ui_popup_t *popup = calloc(1, sizeof(*popup));
    if (popup == NULL) {
        return NULL;
    }
    const ui_theme_t *th = ui_theme_get();

    popup->backdrop = lv_obj_create(lv_layer_top());
    if (popup->backdrop == NULL) {
        free(popup);
        return NULL;
    }
    lv_obj_set_size(popup->backdrop, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(popup->backdrop, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(popup->backdrop, LV_OPA_50, 0);
    lv_obj_set_style_border_width(popup->backdrop, 0, 0);
    lv_obj_set_style_radius(popup->backdrop, 0, 0);
    lv_obj_set_style_pad_all(popup->backdrop, 0, 0);
    lv_obj_set_style_shadow_width(popup->backdrop, 0, 0);
    lv_obj_set_scrollable(popup->backdrop, false);
    lv_obj_add_event_cb(popup->backdrop, popup_close_cb, LV_EVENT_CLICKED, popup);

    popup->card = lv_obj_create(popup->backdrop);
    if (popup->card == NULL) {
        lv_obj_delete(popup->backdrop);
        free(popup);
        return NULL;
    }
    lv_obj_add_style(popup->card, &th->card, 0);
    lv_obj_set_scrollable(popup->card, false);
    lv_obj_set_size(popup->card, 480, LV_SIZE_CONTENT);
    lv_obj_center(popup->card);
    lv_obj_set_flex_flow(popup->card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(popup->card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(popup->card, 12, 0);

    popup->title = lv_label_create(popup->card);
    if (popup->title != NULL) {
        lv_obj_add_style(popup->title, &th->text_title, 0);
        lv_label_set_text(popup->title, title != NULL ? title : "");
    }
    popup->message = lv_label_create(popup->card);
    if (popup->message != NULL) {
        lv_obj_add_style(popup->message, &th->text_muted, 0);
        lv_obj_set_width(popup->message, LV_PCT(100));
        lv_label_set_long_mode(popup->message, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text(popup->message, message != NULL ? message : "");
    }
    popup->ok_btn = ui_button_create(popup->card, NULL, "确定", UI_BUTTON_STYLE_PRIMARY, popup_button_cb, popup);
    return popup;
}

void ui_popup_set_title(ui_popup_t *popup, const char *title)
{
    if (popup == NULL || popup->title == NULL || title == NULL) {
        return;
    }
    lv_label_set_text(popup->title, title);
}

void ui_popup_set_message(ui_popup_t *popup, const char *message)
{
    if (popup == NULL || popup->message == NULL || message == NULL) {
        return;
    }
    lv_label_set_text(popup->message, message);
}

void ui_popup_set_timeout(ui_popup_t *popup, uint32_t timeout_ms)
{
    if (popup == NULL) {
        return;
    }
    if (popup->timer != NULL) {
        lv_timer_delete(popup->timer);
        popup->timer = NULL;
    }
    if (timeout_ms > 0) {
        popup->timer = lv_timer_create(popup_timer_cb, timeout_ms, popup);
        if (popup->timer != NULL) {
            lv_timer_set_repeat_count(popup->timer, 1);
        }
    }
}

void ui_popup_close(ui_popup_t *popup)
{
    ui_popup_destroy(popup);
}

void ui_popup_destroy(ui_popup_t *popup)
{
    if (popup == NULL) {
        return;
    }
    if (popup->timer != NULL) {
        lv_timer_delete(popup->timer);
        popup->timer = NULL;
    }
    if (popup->ok_btn != NULL) {
        ui_button_destroy(popup->ok_btn);
        popup->ok_btn = NULL;
    }
    if (popup->backdrop != NULL) {
        lv_obj_delete(popup->backdrop);
        popup->backdrop = NULL;
    }
    free(popup);
}
