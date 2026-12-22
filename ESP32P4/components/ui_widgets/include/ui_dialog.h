#pragma once

#include <stdbool.h>
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ui_dialog ui_dialog_t;
typedef void (*ui_dialog_cb_t)(bool confirmed, void *user_data);

/* Modal confirmation dialog with cancel/confirm buttons. */
ui_dialog_t *ui_dialog_create(const char *title, const char *message,
                              const char *confirm_text, const char *cancel_text,
                              ui_dialog_cb_t cb, void *user_data);
void ui_dialog_close(ui_dialog_t *dialog);
void ui_dialog_destroy(ui_dialog_t *dialog);

#ifdef __cplusplus
}
#endif
