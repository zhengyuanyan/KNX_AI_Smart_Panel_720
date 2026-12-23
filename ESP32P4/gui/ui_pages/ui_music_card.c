/* Music player card of the home page, see ui_music_card.h.
 *
 * Layout:
 *   +----------------------------------+
 *   | 夜的钢琴曲                        |  title   (text_title, centered)
 *   | 石进                              |  artist  (text_small, muted)
 *   | -----------o---------             |  progress slider
 *   | 0:45                     3:18     |  times
 *   |     (prev)  ( > )  (next)         |  transport buttons
 *   |  [vol] ----------o                |  volume slider
 *   | 输出：本机扬声器 >                 |  output chip (tap = switch)
 *   +----------------------------------+ */
#include <stdio.h>
#include <string.h>
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_pages_common.h"
#include "audio_manager.h"
#include "mp3_player.h"
#include "ui_music_card.h"

#define MC_POLL_MS      500   /* position / state polling period */
#define MC_PLAY_BTN_D   58    /* round play / pause button */
#define MC_SIDE_BTN_D   44    /* previous / next button */
#define MC_SLIDER_H     UI_SLIDER_TRACK_H
#define MC_KNOB_ROOM    (UI_SLIDER_KNOB_PAD + UI_SLIDER_KNOB_SHADOW + 2)

typedef struct {
    lv_obj_t *card;
    lv_obj_t *title;
    lv_obj_t *artist;
    lv_obj_t *progress;
    lv_obj_t *elapsed;
    lv_obj_t *total;
    lv_obj_t *play_icon;
    lv_obj_t *volume;
    lv_obj_t *output;
    lv_timer_t *timer;
    uint32_t duration_s; /* range of the progress slider */
} music_card_t;

static music_card_t s_card;
static bool s_created;
static bool s_syncing; /* true while the UI writes a slider value itself */

static void fmt_time(char *buf, size_t len, uint32_t seconds)
{
    snprintf(buf, len, "%u:%02u", (unsigned)(seconds / 60u), (unsigned)(seconds % 60u));
}

/* ---------------- refresh ---------------- */

static void slider_set(lv_obj_t *slider, int32_t value)
{
    if (slider == NULL) {
        return;
    }
    s_syncing = true;
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    s_syncing = false;
}

void ui_music_card_refresh(void)
{
    if (!s_created) {
        return;
    }
    music_card_t *c = &s_card;

    mp3_track_info_t track;
    mp3_player_get_track(&track);
    bool has_track = track.path[0] != '\0';

    if (has_track) {
        lv_label_set_text(c->title, track.title);
        lv_label_set_text(c->artist, track.artist[0] != '\0' ? track.artist : "未知艺术家");
    } else {
        lv_label_set_text(c->title, mp3_player_sd_ready() ? "未选择曲目" : "未检测到 SD 卡");
        lv_label_set_text(c->artist, mp3_player_sd_ready() ? "将 MP3 文件放入 SD 卡" : "插入装有 MP3 的 SD 卡");
    }

    uint32_t dur = mp3_player_duration_s();
    uint32_t pos = mp3_player_position_s();
    /* While the finger is on the progress slider the polled position would
     * fight the drag: leave the slider (and its time) alone until released. */
    bool dragging = c->progress != NULL && lv_obj_has_state(c->progress, LV_STATE_PRESSED);
    char buf[16];
    if (!dragging) {
        fmt_time(buf, sizeof(buf), pos);
        lv_label_set_text(c->elapsed, buf);
        fmt_time(buf, sizeof(buf), dur);
        lv_label_set_text(c->total, buf);
        if (c->duration_s != dur) {
            c->duration_s = dur;
            lv_slider_set_range(c->progress, 0, dur > 0 ? (int32_t)dur : 1);
        }
        slider_set(c->progress, (int32_t)(pos > dur && dur > 0 ? dur : pos));
    } else if (c->duration_s != dur) {
        fmt_time(buf, sizeof(buf), dur);
        lv_label_set_text(c->total, buf);
    }

    mp3_player_state_t state = mp3_player_state();
    lv_label_set_text(c->play_icon, state == MP3_STATE_PLAYING ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    if (lv_slider_get_value(c->volume) != (int32_t)mp3_player_volume()) {
        lv_slider_set_value(c->volume, mp3_player_volume(), LV_ANIM_OFF);
    }

    char out_text[72];
    snprintf(out_text, sizeof(out_text), "输出：%s（点击切换）", audio_manager_output_name(audio_manager_output()));
    lv_label_set_text(c->output, out_text);
}

/* ---------------- events ---------------- */

static void poll_cb(lv_timer_t *timer)
{
    (void)timer;
    ui_music_card_refresh();
}

static void play_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    mp3_player_toggle();
    /* The state change comes back as UI_EVENT_MUSIC; refresh now as well so the
     * button reacts to the touch immediately. */
    ui_music_card_refresh();
}

static void prev_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    mp3_player_prev();
}

static void next_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    mp3_player_next();
}

static void progress_cb(lv_event_t *e)
{
    if (s_syncing || pg_busy() || lv_event_get_code(e) != LV_EVENT_RELEASED) {
        return;
    }
    lv_obj_t *slider = lv_event_get_target(e);
    mp3_player_seek((uint32_t)lv_slider_get_value(slider));
}

static void volume_cb(lv_event_t *e)
{
    if (s_syncing || lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) {
        return;
    }
    lv_obj_t *slider = lv_event_get_target(e);
    mp3_player_set_volume((uint8_t)lv_slider_get_value(slider));
}

static void output_cb(lv_event_t *e)
{
    if (pg_busy() || lv_event_get_code(e) != LV_EVENT_CLICKED) {
        return;
    }
    audio_output_t next = (audio_manager_output() == AUDIO_OUTPUT_BT) ? AUDIO_OUTPUT_LOCAL : AUDIO_OUTPUT_BT;
    if (next == AUDIO_OUTPUT_BT && !audio_manager_bt_available()) {
        /* No Bluetooth speaker: stay on the panel speaker, just say so. */
        lv_label_set_text(s_card.output, "输出：本机扬声器（未连接蓝牙音箱）");
        return;
    }
    if (audio_manager_set_output(next) == ESP_OK) {
        ui_music_card_refresh();
    }
}

/* ---------------- building blocks ---------------- */

static lv_obj_t *slider_create(lv_obj_t *parent, int32_t min, int32_t max, int32_t value)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *slider = lv_slider_create(parent);
    if (slider == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(slider);
    lv_obj_add_style(slider, &th->slider_track, LV_PART_MAIN);
    lv_obj_add_style(slider, &th->slider_indicator, LV_PART_INDICATOR);
    lv_obj_add_style(slider, &th->slider_knob, LV_PART_KNOB);
    lv_obj_set_size(slider, LV_PCT(100), MC_SLIDER_H);
    lv_obj_set_ext_click_area(slider, UI_SLIDER_KNOB_R);
    lv_slider_set_range(slider, min, max);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    return slider;
}

static lv_obj_t *icon_button(lv_obj_t *parent, lv_coord_t size, const char *symbol, lv_event_cb_t cb)
{
    const ui_theme_t *th = ui_theme_get();
    lv_obj_t *btn = lv_obj_create(parent);
    if (btn == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(btn);
    lv_obj_set_size(btn, size, size);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, th->color.surface_alt, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_clickable(btn, true);
    lv_obj_set_ext_click_area(btn, 8);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
    }
    lv_obj_t *icon = lv_label_create(btn);
    if (icon != NULL) {
        lv_obj_set_style_text_font(icon, th->font.icon, 0);
        lv_obj_set_style_text_color(icon, th->color.text, 0);
        lv_label_set_text(icon, symbol);
        lv_obj_center(icon);
    }
    return btn;
}

/* ---------------- create / destroy ---------------- */

lv_obj_t *ui_music_card_create(lv_obj_t *parent, lv_coord_t width)
{
    if (parent == NULL) {
        return NULL;
    }
    memset(&s_card, 0, sizeof(s_card));
    const ui_theme_t *th = ui_theme_get();
    music_card_t *c = &s_card;

    lv_obj_t *card = pg_card(parent);
    if (card == NULL) {
        return NULL;
    }
    c->card = card;
    if (width > 0) {
        lv_obj_set_width(card, width);
    }
    lv_obj_set_style_pad_row(card, 6, 0);
    /* The home page stretches the card to the height of the weather card next
     * to it: spread the rows over that height. */
    lv_obj_set_flex_align(card, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    c->title = pg_label(card, &th->text_title, "音乐播放器");
    if (c->title != NULL) {
        lv_obj_set_width(c->title, LV_PCT(100));
        lv_label_set_long_mode(c->title, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(c->title, LV_TEXT_ALIGN_CENTER, 0);
    }
    c->artist = pg_label(card, &th->text_small, "");
    if (c->artist != NULL) {
        lv_obj_set_width(c->artist, LV_PCT(100));
        lv_label_set_long_mode(c->artist, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(c->artist, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_color(c->artist, th->color.text_muted, 0);
    }

    /* Progress slider: room for knob + shadow above and below the track. */
    lv_obj_t *progress_box = pg_flat(card);
    if (progress_box != NULL) {
        lv_obj_set_size(progress_box, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_top(progress_box, MC_KNOB_ROOM, 0);
        lv_obj_set_style_pad_bottom(progress_box, MC_KNOB_ROOM, 0);
        c->progress = slider_create(progress_box, 0, 1, 0);
        if (c->progress != NULL) {
            lv_obj_center(c->progress);
            lv_obj_add_event_cb(c->progress, progress_cb, LV_EVENT_RELEASED, NULL);
        }
    }

    lv_obj_t *times = pg_row(card);
    if (times != NULL) {
        c->elapsed = pg_label(times, &th->text_small, "0:00");
        c->total = pg_label(times, &th->text_small, "0:00");
        if (c->elapsed != NULL) {
            lv_obj_set_style_text_color(c->elapsed, th->color.text_muted, 0);
        }
        if (c->total != NULL) {
            lv_obj_set_style_text_color(c->total, th->color.text_muted, 0);
        }
    }

    lv_obj_t *controls = pg_flat(card);
    if (controls != NULL) {
        lv_obj_set_size(controls, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_top(controls, 4, 0);
        lv_obj_set_style_pad_bottom(controls, 4, 0);
        lv_obj_set_style_pad_column(controls, 18, 0);
        lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

        icon_button(controls, MC_SIDE_BTN_D, LV_SYMBOL_PREV, prev_cb);

        lv_obj_t *play = lv_obj_create(controls);
        if (play != NULL) {
            lv_obj_remove_style_all(play);
            lv_obj_set_size(play, MC_PLAY_BTN_D, MC_PLAY_BTN_D);
            lv_obj_set_style_radius(play, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(play, th->color.primary, 0);
            lv_obj_set_style_bg_opa(play, LV_OPA_COVER, 0);
            lv_obj_set_style_shadow_width(play, 18, 0);
            lv_obj_set_style_shadow_color(play, th->color.shadow, 0);
            lv_obj_set_style_shadow_opa(play, LV_OPA_40, 0);
            lv_obj_set_style_shadow_offset_y(play, 4, 0);
            lv_obj_set_clickable(play, true);
            lv_obj_set_ext_click_area(play, 10);
            lv_obj_add_event_cb(play, play_cb, LV_EVENT_CLICKED, NULL);
            c->play_icon = lv_label_create(play);
            if (c->play_icon != NULL) {
                lv_obj_set_style_text_font(c->play_icon, th->font.icon, 0);
                lv_obj_set_style_text_color(c->play_icon, th->color.on_primary, 0);
                lv_label_set_text(c->play_icon, LV_SYMBOL_PLAY);
                lv_obj_center(c->play_icon);
            }
        }

        icon_button(controls, MC_SIDE_BTN_D, LV_SYMBOL_NEXT, next_cb);
    }

    /* Volume: speaker icon + slider. */
    lv_obj_t *volume_row = pg_flat(card);
    if (volume_row != NULL) {
        lv_obj_set_size(volume_row, LV_PCT(100), LV_SIZE_CONTENT);
        lv_obj_set_style_pad_column(volume_row, 8, 0);
        lv_obj_set_flex_flow(volume_row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(volume_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_t *icon = pg_label(volume_row, &th->text_icon, LV_SYMBOL_VOLUME_MAX);
        if (icon != NULL) {
            lv_obj_set_style_text_font(icon, th->font.icon, 0);
            lv_obj_set_style_text_color(icon, th->color.text_muted, 0);
        }
        lv_obj_t *box = pg_flat(volume_row);
        if (box != NULL) {
            lv_obj_set_height(box, LV_SIZE_CONTENT);
            lv_obj_set_flex_grow(box, 1);
            lv_obj_set_style_pad_top(box, MC_KNOB_ROOM, 0);
            lv_obj_set_style_pad_bottom(box, MC_KNOB_ROOM, 0);
            c->volume = slider_create(box, 0, 100, mp3_player_volume());
            if (c->volume != NULL) {
                lv_obj_center(c->volume);
                lv_obj_add_event_cb(c->volume, volume_cb, LV_EVENT_VALUE_CHANGED, NULL);
            }
        }
    }

    /* Output selector: tap toggles between the panel speaker and Bluetooth. */
    lv_obj_t *output = lv_obj_create(card);
    if (output != NULL) {
        lv_obj_remove_style_all(output);
        lv_obj_set_size(output, LV_PCT(100), 40);
        lv_obj_set_style_radius(output, th->metrics.small_radius, 0);
        lv_obj_set_style_bg_color(output, th->color.surface_alt, 0);
        lv_obj_set_style_bg_opa(output, LV_OPA_COVER, 0);
        lv_obj_set_style_pad_hor(output, 10, 0);
        lv_obj_set_flex_flow(output, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(output, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_clickable(output, true);
        lv_obj_add_event_cb(output, output_cb, LV_EVENT_CLICKED, NULL);
        c->output = lv_label_create(output);
        if (c->output != NULL) {
            lv_obj_set_style_text_font(c->output, th->font.small, 0);
            lv_obj_set_style_text_color(c->output, th->color.text_muted, 0);
            lv_label_set_long_mode(c->output, LV_LABEL_LONG_DOT);
            lv_label_set_text(c->output, "输出：本机扬声器 >");
        }
    }

    s_created = true;
    ui_music_card_refresh();
    c->timer = lv_timer_create(poll_cb, MC_POLL_MS, NULL);
    return card;
}

void ui_music_card_destroy(void)
{
    if (s_card.timer != NULL) {
        lv_timer_delete(s_card.timer);
        s_card.timer = NULL;
    }
    s_created = false;
    memset(&s_card, 0, sizeof(s_card));
}
