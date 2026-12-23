/* Channel / device control page (id "channel", opened with
 * ui_nav_push("channel", device_id + 1)). The control part is built by
 * ui_channel from the fields the XML evaluated for the channel function; the
 * second card lists the KNX group objects and DPTs of those fields. */
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_nav.h"
#include "ui_event.h"
#include "ui_widgets.h"
#include "device_model.h"
#include "knx_dpt.h"
#include "ui_pages_common.h"
#include "ui_channel.h"

typedef struct {
    ui_channel_t *channel;
    uint8_t device_id;
} channel_page_ctx_t;

static channel_page_ctx_t s_ctx;

static void build_objects(lv_obj_t *root, const dm_device_t *dev)
{
    const ui_theme_t *th = ui_theme_get();
    pg_section(root, "群组对象", "ETS 参数");
    lv_obj_t *card = pg_card(root);
    if (card == NULL) {
        return;
    }
    char buf[64];
    for (int i = 0; i < dm_field_count(); i++) {
        const dm_field_t *field = dm_field_get((uint8_t)i);
        if (field == NULL || field->device_id != dev->id) {
            continue;
        }
        lv_obj_t *row = pg_row(card);
        if (row == NULL) {
            continue;
        }
        pg_label(row, &th->text, field->name);
        char dpt_text[16];
        knx_dpt_format(&field->dpt, dpt_text, sizeof(dpt_text));
        if (field->ko_fb != 0) {
            snprintf(buf, sizeof(buf), "KO %u / %u · DPT %s", (unsigned)field->ko,
                     (unsigned)field->ko_fb, dpt_text);
        } else {
            snprintf(buf, sizeof(buf), "KO %u · DPT %s", (unsigned)field->ko, dpt_text);
        }
        pg_label(row, &th->text_small, buf);
    }
}

static lv_obj_t *channel_create(ui_page_t *page, lv_obj_t *parent)
{
    memset(&s_ctx, 0, sizeof(s_ctx));
    uint8_t device_id = (uint8_t)((uintptr_t)page->arg - 1U);
    const dm_device_t *dev = dm_device_find(device_id);
    lv_obj_t *root = pg_root(parent);
    if (root == NULL) {
        return NULL;
    }
    if (dev == NULL) {
        pg_empty(root, "?", "通道不存在", "该通道不在当前由 XML 生成的设备模型中。");
        return root;
    }
    s_ctx.device_id = dev->id;
    ui_nav_set_title(dev->name);

    lv_obj_t *card = pg_card(root);
    if (card != NULL) {
        s_ctx.channel = ui_channel_create(card, dev->id);
    }
    build_objects(root, dev);
    return root;
}

static void channel_destroy(ui_page_t *page)
{
    (void)page;
    ui_channel_destroy(s_ctx.channel);
    memset(&s_ctx, 0, sizeof(s_ctx));
}

static void channel_on_show(ui_page_t *page)
{
    (void)page;
    ui_channel_refresh(s_ctx.channel);
}

static void channel_on_event(ui_page_t *page, const ui_event_t *evt)
{
    (void)page;
    if (evt == NULL) {
        return;
    }
    if (evt->type == UI_EVENT_DEVICE_VALUE || evt->type == UI_EVENT_DEVICE_STATE) {
        ui_channel_refresh(s_ctx.channel);
    }
}

const ui_page_desc_t ui_page_channel_desc = {
    .id = "channel",
    .title = "通道",
    .icon = NULL,
    .show_in_nav = false,
    .create = channel_create,
    .destroy = channel_destroy,
    .on_show = channel_on_show,
    .on_event = channel_on_event,
};
