#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_card.h"

struct ui_card {
    lv_obj_t *root;
    lv_obj_t *title;
    lv_obj_t *body;
};

ui_card_t *ui_card_create(lv_obj_t *parent, const char *title, lv_coord_t width, lv_coord_t height)
{
    if (parent == NULL) {
        return NULL;
    }
    ui_card_t *card = calloc(1, sizeof(*card));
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
    lv_obj_set_size(card->root, width, height);
    lv_obj_set_flex_flow(card->root, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(card->root, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);

    if (title != NULL) {
        card->title = lv_label_create(card->root);
        if (card->title != NULL) {
            lv_obj_add_style(card->title, &th->text_title, 0);
            lv_label_set_text(card->title, title);
        }
    }

    card->body = lv_obj_create(card->root);
    if (card->body != NULL) {
        lv_obj_set_width(card->body, LV_PCT(100));
        /* A content-sized card needs a content-sized body too; only fixed-height
         * cards let the body grow into the remaining space. */
        if (height == LV_SIZE_CONTENT) {
            lv_obj_set_height(card->body, LV_SIZE_CONTENT);
        } else {
            lv_obj_set_flex_grow(card->body, 1);
        }
        lv_obj_set_flex_flow(card->body, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_bg_opa(card->body, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(card->body, 0, 0);
        lv_obj_set_style_shadow_width(card->body, 0, 0);
        lv_obj_set_style_radius(card->body, 0, 0);
        lv_obj_set_style_pad_all(card->body, 0, 0);
        lv_obj_set_style_pad_row(card->body, 10, 0);
        lv_obj_set_scrollable(card->body, false);
    }
    return card;
}

lv_obj_t *ui_card_obj(ui_card_t *card)
{
    return card != NULL ? card->root : NULL;
}

lv_obj_t *ui_card_body(ui_card_t *card)
{
    return card != NULL ? card->body : NULL;
}

void ui_card_set_title(ui_card_t *card, const char *title)
{
    if (card == NULL || card->root == NULL || title == NULL) {
        return;
    }
    if (card->title == NULL) {
        const ui_theme_t *th = ui_theme_get();
        card->title = lv_label_create(card->root);
        if (card->title == NULL) {
            return;
        }
        lv_obj_add_style(card->title, &th->text_title, 0);
        lv_obj_move_to_index(card->title, 0);
    }
    lv_label_set_text(card->title, title);
}

void ui_card_destroy(ui_card_t *card)
{
    if (card == NULL) {
        return;
    }
    if (card->root != NULL) {
        lv_obj_delete(card->root);
    }
    free(card);
}
