#include <stdlib.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_button.h"
#include "ui_dialog.h"

struct ui_dialog {
    lv_obj_t *backdrop;
    lv_obj_t *card;
    lv_obj_t *title;
    lv_obj_t *message;
    ui_button_t *cancel_btn;  /* destroyed with the dialog, their structs are heap allocated */
    ui_button_t *confirm_btn;
    ui_dialog_cb_t cb;
    void *user_data;
};

static void dialog_finish(ui_dialog_t *dialog, bool confirmed)
{
    if (dialog == NULL) {
        return;
    }
    ui_dialog_cb_t cb = dialog->cb;
    void *user_data = dialog->user_data;
    dialog->cb = NULL;
    ui_dialog_destroy(dialog);
    if (cb != NULL) {
        cb(confirmed, user_data);
    }
}

static void dialog_confirm_cb(ui_button_t *btn, void *user_data)
{
    (void)btn;
    dialog_finish((ui_dialog_t *)user_data, true);
}

static void dialog_cancel_cb(ui_button_t *btn, void *user_data)
{
    (void)btn;
    dialog_finish((ui_dialog_t *)user_data, false);
}

static void dialog_backdrop_cb(lv_event_t *e)
{
    ui_dialog_t *dialog = (ui_dialog_t *)lv_event_get_user_data(e);
    if (dialog == NULL || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    if (lv_event_get_target_obj(e) != dialog->backdrop) {
        return;
    }
    dialog_finish(dialog, false);
}

ui_dialog_t *ui_dialog_create(const char *title, const char *message,
                              const char *confirm_text, const char *cancel_text,
                              ui_dialog_cb_t cb, void *user_data)
{
    ui_dialog_t *dialog = calloc(1, sizeof(*dialog));
    if (dialog == NULL) {
        return NULL;
    }
    dialog->cb = cb;
    dialog->user_data = user_data;
    const ui_theme_t *th = ui_theme_get();

    dialog->backdrop = lv_obj_create(lv_layer_top());
    if (dialog->backdrop == NULL) {
        free(dialog);
        return NULL;
    }
    lv_obj_set_size(dialog->backdrop, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(dialog->backdrop, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(dialog->backdrop, LV_OPA_50, 0);
    lv_obj_set_style_border_width(dialog->backdrop, 0, 0);
    lv_obj_set_style_radius(dialog->backdrop, 0, 0);
    lv_obj_set_style_pad_all(dialog->backdrop, 0, 0);
    lv_obj_set_style_shadow_width(dialog->backdrop, 0, 0);
    lv_obj_set_scrollable(dialog->backdrop, false);
    lv_obj_add_event_cb(dialog->backdrop, dialog_backdrop_cb, LV_EVENT_CLICKED, dialog);

    dialog->card = lv_obj_create(dialog->backdrop);
    if (dialog->card == NULL) {
        lv_obj_delete(dialog->backdrop);
        free(dialog);
        return NULL;
    }
    lv_obj_add_style(dialog->card, &th->card, 0);
    lv_obj_set_scrollable(dialog->card, false);
    lv_obj_set_size(dialog->card, 520, LV_SIZE_CONTENT);
    lv_obj_center(dialog->card);
    lv_obj_set_flex_flow(dialog->card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(dialog->card, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(dialog->card, 12, 0);

    dialog->title = lv_label_create(dialog->card);
    if (dialog->title != NULL) {
        lv_obj_add_style(dialog->title, &th->text_title, 0);
        lv_label_set_text(dialog->title, title != NULL ? title : "");
    }
    dialog->message = lv_label_create(dialog->card);
    if (dialog->message != NULL) {
        lv_obj_add_style(dialog->message, &th->text_muted, 0);
        lv_obj_set_width(dialog->message, LV_PCT(100));
        lv_label_set_long_mode(dialog->message, LV_LABEL_LONG_MODE_WRAP);
        lv_label_set_text(dialog->message, message != NULL ? message : "");
    }

    lv_obj_t *row = lv_obj_create(dialog->card);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_shadow_width(row, 0, 0);
    lv_obj_set_style_radius(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 12, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(row, false);

    dialog->cancel_btn = ui_button_create(row, NULL, cancel_text != NULL ? cancel_text : "取消",
                                          UI_BUTTON_STYLE_SECONDARY, dialog_cancel_cb, dialog);
    dialog->confirm_btn = ui_button_create(row, NULL, confirm_text != NULL ? confirm_text : "确定",
                                           UI_BUTTON_STYLE_PRIMARY, dialog_confirm_cb, dialog);
    return dialog;
}

void ui_dialog_close(ui_dialog_t *dialog)
{
    ui_dialog_destroy(dialog);
}

void ui_dialog_destroy(ui_dialog_t *dialog)
{
    if (dialog == NULL) {
        return;
    }
    if (dialog->cancel_btn != NULL) {
        ui_button_destroy(dialog->cancel_btn);
        dialog->cancel_btn = NULL;
    }
    if (dialog->confirm_btn != NULL) {
        ui_button_destroy(dialog->confirm_btn);
        dialog->confirm_btn = NULL;
    }
    if (dialog->backdrop != NULL) {
        lv_obj_delete(dialog->backdrop);
        dialog->backdrop = NULL;
    }
    free(dialog);
}
