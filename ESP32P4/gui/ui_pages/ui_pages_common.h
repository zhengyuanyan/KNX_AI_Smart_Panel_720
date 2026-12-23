#pragma once

/* Shared building blocks and model helpers for the XML driven UI pages.
 * Every page reads its content from device_model (rooms -> devices -> fields,
 * generated from KNX_Smart_Panel_720.xml) and only this file knows how a
 * model field is rendered as text. */

#include <stdbool.h>
#include <stdint.h>
#include "lvgl.h"
#include "device_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- layout helpers ---------------- */

/* Grid / row gaps used by the tile grids and device rows of the pages. */
#define PG_GRID_GAP 12
#define PG_ROW_GAP 12

/* Width of the page content area: screen width minus the page padding, so all
 * derived sizes follow the panel and the theme metrics automatically. */
lv_coord_t pg_content_width(void);
/* Width available inside a pg_card() (page content width minus card padding). */
lv_coord_t pg_card_inner_width(void);
/* Same for a card of an explicit width (side by side cards of the home page). */
lv_coord_t pg_card_content_width(lv_coord_t card_w);
/* Width of one cell of a `cols` column grid: the cells fill `inner_w` exactly
 * with `gap` between them, whatever the screen size or column count. */
lv_coord_t pg_grid_cell_width(lv_coord_t inner_w, int cols, lv_coord_t gap);

/* Automatic positioning inside rows: the widget gets exactly the space that is
 * left next to its siblings (flex grow) and its text is elided on one line, so
 * cards and widgets can neither leave the card nor overlap when the ETS data
 * (names, descriptions, values) is longer than expected. */
void pg_label_fill(lv_obj_t *label);
/* Same for a label inside a pg_column() that was made to grow with
 * pg_column_fill(): spans the column width, single line with "...". */
void pg_label_col_fill(lv_obj_t *label);
/* Makes a pg_column() take the remaining width of its row. */
void pg_column_fill(lv_obj_t *column);

/* Full size, transparent, vertically scrollable page root. */
lv_obj_t *pg_root(lv_obj_t *parent);
/* Transparent container without padding (for custom compositions). */
lv_obj_t *pg_flat(lv_obj_t *parent);
/* Themed card (full width, content height, column layout). */
lv_obj_t *pg_card(lv_obj_t *parent);
/* Transparent full width row (space-between, centered). */
lv_obj_t *pg_row(lv_obj_t *parent);
/* Transparent full width row, children start aligned and vertically centered. */
lv_obj_t *pg_row_start(lv_obj_t *parent);
/* Transparent content sized column. */
lv_obj_t *pg_column(lv_obj_t *parent);
/* Section header: title on the left, optional muted trailing text on the right. */
lv_obj_t *pg_section(lv_obj_t *parent, const char *title, const char *trailing);
lv_obj_t *pg_divider(lv_obj_t *parent);
lv_obj_t *pg_label(lv_obj_t *parent, const lv_style_t *style, const char *text);
/* Rounded accent box with a single glyph (device / module icon). */
lv_obj_t *pg_icon_box(lv_obj_t *parent, const char *glyph, lv_color_t color, lv_coord_t size);
/* Small pill button; the active one uses the primary style. */
lv_obj_t *pg_pill(lv_obj_t *parent, const char *text, bool active, lv_event_cb_t cb, void *user_data);
void pg_pill_set_active(lv_obj_t *pill, bool active);
/* Round colour swatch button. */
lv_obj_t *pg_swatch(lv_obj_t *parent, uint32_t rgb, lv_event_cb_t cb, void *user_data);
/* Themed on/off switch (raw LVGL switch, 72x38) for inline use in custom cards. */
lv_obj_t *pg_switch(lv_obj_t *parent, bool on, lv_event_cb_t cb, void *user_data);
void pg_switch_set_on(lv_obj_t *sw, bool on);
bool pg_switch_get_on(lv_obj_t *sw);
/* Empty state card: glyph + title + hint. */
lv_obj_t *pg_empty(lv_obj_t *parent, const char *glyph, const char *title, const char *hint);

/* Header row of a device card (icon box + name + state text + optional switch
 * or chevron). Returns the state label; `switch_out` receives the inline
 * switch object (NULL when the device has no power field) if requested. The
 * switch writes the device POWER field through the device model. */
lv_obj_t *pg_device_header(lv_obj_t *parent, uint8_t device_id, lv_obj_t **switch_out);
/* Re-reads the device POWER field into the header widgets built above. */
void pg_device_refresh(uint8_t device_id, lv_obj_t *state_label, lv_obj_t *sw);

/* ---------------- model helpers ---------------- */

const char *pg_kind_glyph(dm_device_kind_t kind);
/* Display glyph of a device: the XML icon glyph when available, otherwise the
 * glyph of the device kind. */
const char *pg_device_glyph(const dm_device_t *dev);
const char *pg_kind_title(dm_device_kind_t kind);
lv_color_t pg_kind_color(dm_device_kind_t kind);
bool pg_device_has(const dm_device_t *dev, dm_field_type_t type);
/* Field id of the `index`-th field of a device, -1 when out of range. */
int pg_device_field_at(uint8_t device_id, int index);

/* Value text of a model field, e.g. "24.5 °C" / "开" / "--" when unknown. */
void pg_field_text(const dm_field_t *field, char *buf, size_t len);
/* Value text without unit (e.g. "24.5", "52"), used where the unit comes from
 * the XML (Home page items). Returns "--" when unknown. */
void pg_field_number_text(const dm_field_t *field, char *buf, size_t len);
/* Value text of a panel object (dm_system_t). */
void pg_system_text(dm_system_t id, char *buf, size_t len);
/* One line device summary, e.g. "开 · 80%" (colour follows the power state). */
void pg_device_state_text(const dm_device_t *dev, char *buf, size_t len, lv_color_t *color);
/* Name of an HVAC mode / control value (DPT 20.102 / 20.105). */
const char *pg_mode_text(const dm_field_t *field, uint8_t mode, char *buf, size_t len);
/* Selectable mode values of the field's DPT; returns the number of entries. */
int pg_mode_options(const dm_field_t *field, uint8_t *values, const char **labels, int max);
/* Converts an HSV colour into the eight RGB(W) presets offered in the UI. */
void pg_color_preset(int index, uint8_t *r, uint8_t *g, uint8_t *b, uint8_t *w);
#define PG_COLOR_PRESET_COUNT 8

/* ---------------- refresh guard ---------------- */

/* Set while widgets are updated from the model so that widget callbacks do
 * not write the value straight back into the model. */
bool pg_busy(void);
void pg_busy_set(bool busy);

#ifdef __cplusplus
}
#endif
