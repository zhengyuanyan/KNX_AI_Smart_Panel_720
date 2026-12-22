#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_device_card.h"

struct ui_device_card {
    lv_obj_t *root;
    lv_obj_t *icon_box;
    lv_obj_t *icon;
    lv_obj_t *name;
    lv_obj_t *state;
    lv_obj_t *sw;
    ui_device_card_toggle_cb_t toggle_cb;
    ui_device_card_click_cb_t click_cb;
    void *toggle_user;
    void *click_user;
};

static void device_card_switch_cb(lv_event_t *e)
{
    ui_device_card_t *card = (ui_device_card_t *)lv_event_get_user_data(e);
    if (card == NULL || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    bool on = lv_obj_has_state(card->sw, LV_STATE_CHECKED);
    if (card->toggle_cb != NULL) {
        card->toggle_cb(card, on, card->toggle_user);
    }
}

static void device_card_click_cb(lv_event_t *e)
{
    ui_device_card_t *card = (ui_device_card_t *)lv_event_get_user_data(e);
    if (card == NULL || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    if (card->sw != NULL && lv_event_get_target_obj(e) == card->sw) {
        return;
    }
    if (card->click_cb != NULL) {
        card->click_cb(card, card->click_user);
    }
}

ui_device_card_t *ui_device_card_create(lv_obj_t *parent, const char *icon, const char *name,
                                        const char *state_text, bool on, bool with_switch)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_device_card_t *card = calloc(1, sizeof(*card));
    if (card == NULL) {
        return NULL;
    }
    const ui_theme_t *th = ui_theme_get();
    card->root = lv_obj_create(parent);
    if (card->root == NULL) {
        free(card);
        return NULL;
    }
    lv_obj_add_style(card->root, &th->card, 0);
    lv_obj_set_scrollable(card->root, false);
    lv_obj_set_size(card->root, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_min_height(card->root, 92, 0);
    lv_obj_set_style_pad_all(card->root, 14, 0);
    lv_obj_set_flex_flow(card->root, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card->root, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(card->root, 12, 0);
    lv_obj_add_event_cb(card->root, device_card_click_cb, LV_EVENT_CLICKED, card);

    lv_obj_t *left = lv_obj_create(card->root);
    lv_obj_set_size(left, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(left, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(left, 0, 0);
    lv_obj_set_style_shadow_width(left, 0, 0);
    lv_obj_set_style_radius(left, 0, 0);
    lv_obj_set_style_pad_all(left, 0, 0);
    lv_obj_set_style_pad_column(left, 14, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(left, false);

    card->icon_box = lv_obj_create(left);
    lv_obj_set_size(card->icon_box, 56, 56);
    lv_obj_add_style(card->icon_box, &th->card_alt, 0);
    lv_obj_set_style_pad_all(card->icon_box, 0, 0);
    lv_obj_set_flex_flow(card->icon_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(card->icon_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(card->icon_box, false);

    card->icon = lv_label_create(card->icon_box);
    if (card->icon != NULL) {
        lv_obj_add_style(card->icon, &th->text_icon, 0);
        lv_obj_set_style_text_color(card->icon, th->color.primary, 0);
        lv_label_set_text(card->icon, icon != NULL ? icon : LV_SYMBOL_SETTINGS);
    }

    lv_obj_t *texts = lv_obj_create(left);
    lv_obj_set_size(texts, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(texts, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(texts, 0, 0);
    lv_obj_set_style_shadow_width(texts, 0, 0);
    lv_obj_set_style_radius(texts, 0, 0);
    lv_obj_set_style_pad_all(texts, 0, 0);
    lv_obj_set_style_pad_row(texts, 2, 0);
    lv_obj_set_flex_flow(texts, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(texts, false);

    card->name = lv_label_create(texts);
    if (card->name != NULL) {
        lv_obj_add_style(card->name, &th->text, 0);
        lv_label_set_text(card->name, name != NULL ? name : "");
    }
    card->state = lv_label_create(texts);
    if (card->state != NULL) {
        lv_obj_add_style(card->state, &th->text_small, 0);
        lv_label_set_text(card->state, state_text != NULL ? state_text : "");
    }

    if (with_switch) {
        card->sw = lv_switch_create(card->root);
        if (card->sw != NULL) {
            ui_theme_style_switch(card->sw);
            if (on) {
                lv_obj_add_state(card->sw, LV_STATE_CHECKED);
            }
            lv_obj_add_event_cb(card->sw, device_card_switch_cb, LV_EVENT_VALUE_CHANGED, card);
        }
    } else {
        lv_obj_t *chevron = lv_label_create(card->root);
        if (chevron != NULL) {
            lv_obj_add_style(chevron, &th->text_icon, 0);
            lv_label_set_text(chevron, LV_SYMBOL_RIGHT);
        }
    }
    return card;
}

lv_obj_t *ui_device_card_obj(ui_device_card_t *card)
{
    return card != NULL ? card->root : NULL;
}

void ui_device_card_set_name(ui_device_card_t *card, const char *name)
{
    if (card == NULL || card->name == NULL || name == NULL) {
        return;
    }
    lv_label_set_text(card->name, name);
}

void ui_device_card_set_state(ui_device_card_t *card, const char *state_text)
{
    if (card == NULL || card->state == NULL || state_text == NULL) {
        return;
    }
    lv_label_set_text(card->state, state_text);
}

void ui_device_card_set_icon(ui_device_card_t *card, const char *symbol)
{
    if (card == NULL || card->icon == NULL || symbol == NULL) {
        return;
    }
    lv_label_set_text(card->icon, symbol);
}

void ui_device_card_set_on(ui_device_card_t *card, bool on)
{
    if (card == NULL || card->sw == NULL) {
        return;
    }
    if (on) {
        lv_obj_add_state(card->sw, LV_STATE_CHECKED);
    } else {
        lv_obj_remove_state(card->sw, LV_STATE_CHECKED);
    }
}

bool ui_device_card_get_on(const ui_device_card_t *card)
{
    if (card == NULL || card->sw == NULL) {
        return false;
    }
    return lv_obj_has_state(card->sw, LV_STATE_CHECKED);
}

void ui_device_card_set_toggle_cb(ui_device_card_t *card, ui_device_card_toggle_cb_t cb, void *user_data)
{
    if (card == NULL) {
        return;
    }
    card->toggle_cb = cb;
    card->toggle_user = user_data;
}

void ui_device_card_set_click_cb(ui_device_card_t *card, ui_device_card_click_cb_t cb, void *user_data)
{
    if (card == NULL) {
        return;
    }
    card->click_cb = cb;
    card->click_user = user_data;
}

void ui_device_card_destroy(ui_device_card_t *card)
{
    if (card == NULL) {
        return;
    }
    if (card->root != NULL) {
        lv_obj_delete(card->root);
    }
    free(card);
}
