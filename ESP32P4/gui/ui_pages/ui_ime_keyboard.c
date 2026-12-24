/* Sogou-style on-screen keyboard of the settings dialogs, see ui_ime_keyboard.h.
 *
 * The plate holds the candidate strip of lv_ime_pinyin on top and one
 * lv_keyboard below it; the layouts differ only in their button matrix:
 *
 *   q w e r t y u i o p            (中文拼音 26 键 / English, lower case)
 *   a s d f g h j k l
 *   ⇧ z x c v b n m ⌫
 *   符 123 ABC 空格 确定              (英文时 "ABC" 变 "中", 点它切回中文)
 *
 * 中文拼音 uses LVGL's lv_ime_pinyin: it listens to LV_EVENT_VALUE_CHANGED of
 * the keyboard, composes the a..z keys into pinyin and shows the candidates
 * (ui_ime_pinyin_dict.c) in the strip above the keys. The key handler of
 * lv_keyboard itself is removed and replaced by key_event_cb(), because the
 * mode keys of this layout (符 / 123 / 中-英 / ⇧) are ours. lv_ime_pinyin adds
 * its callback after ours, so a key that must not reach the IME clears the
 * selected button first: the IME handler returns when no button is selected.
 */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "esp_log.h"
#include "lvgl.h"
#include "ui_theme.h"
#include "ui_ime_keyboard.h"
#include "ui_ime_pinyin_dict.h"

#define TAG "ui_ime_kb"

/* Candidate strip (KB_CAND_H) + four key rows. */
#define KB_CAND_H 46
#define KB_HEIGHT 322

/* Button texts that key_event_cb() acts on; every other key is typed. */
#define TXT_OK      "确定"
#define TXT_SPACE   "空格"
#define TXT_SYM     "符"
#define TXT_NUM     "123"
#define TXT_LETTERS "字母"
#define TXT_ZH      "中"
#define TXT_EN      "ABC"
#define TXT_SHIFT   LV_SYMBOL_UP
#define TXT_BKSP    LV_SYMBOL_BACKSPACE

/* Button index of the language key in the 26-key layouts: row 1 has 10 keys,
 * row 2 nine, row 3 nine (⇧ + 7 letters + ⌫), row 4 符, 123, 中/英, 空格, 确定. */
#define IDX_LANG 30

#define KEY_W(w)      ((lv_buttonmatrix_ctrl_t)(w))
#define KEY_ACTION(w) ((lv_buttonmatrix_ctrl_t)(LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG | (w)))
/* 确定 carries LV_BUTTONMATRIX_CTRL_CHECKED to be painted as the primary key. */
#define KEY_OK(w)     ((lv_buttonmatrix_ctrl_t)(LV_BUTTONMATRIX_CTRL_NO_REPEAT | LV_BUTTONMATRIX_CTRL_CLICK_TRIG | \
                                              LV_BUTTONMATRIX_CTRL_CHECKED | (w)))

/* ---------------- layouts ---------------- */

static const char *const kb_map_zh[] = {
    "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
    "a", "s", "d", "f", "g", "h", "j", "k", "l", "\n",
    TXT_SHIFT, "z", "x", "c", "v", "b", "n", "m", TXT_BKSP, "\n",
    TXT_SYM, TXT_NUM, TXT_EN, TXT_SPACE, TXT_OK, ""
};

static const char *const kb_map_en[] = {
    "q", "w", "e", "r", "t", "y", "u", "i", "o", "p", "\n",
    "a", "s", "d", "f", "g", "h", "j", "k", "l", "\n",
    TXT_SHIFT, "z", "x", "c", "v", "b", "n", "m", TXT_BKSP, "\n",
    TXT_SYM, TXT_NUM, TXT_ZH, TXT_SPACE, TXT_OK, ""
};

static const char *const kb_map_en_up[] = {
    "Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P", "\n",
    "A", "S", "D", "F", "G", "H", "J", "K", "L", "\n",
    TXT_SHIFT, "Z", "X", "C", "V", "B", "N", "M", TXT_BKSP, "\n",
    TXT_SYM, TXT_NUM, TXT_ZH, TXT_SPACE, TXT_OK, ""
};

static const char *const kb_map_num[] = {
    "1", "2", "3", TXT_BKSP, "\n",
    "4", "5", "6", "@", "\n",
    "7", "8", "9", ".", "\n",
    TXT_SYM, TXT_LETTERS, "0", TXT_SPACE, TXT_OK, ""
};

static const char *const kb_map_sym[] = {
    "!", "@", "#", "$", "%", "^", "&", "*", "(", ")", "\n",
    "-", "_", "=", "+", "[", "]", "{", "}", "\\", "|", "\n",
    "~", "`", "<", ">", "/", "?", ":", ";", "\"", "'", "\n",
    TXT_NUM, TXT_LETTERS, TXT_SPACE, TXT_BKSP, TXT_OK, ""
};

/* 33 buttons: 10 letters, 9 letters, ⇧ + 7 letters + ⌫, 符 123 中/英 空格 确定 */
static const lv_buttonmatrix_ctrl_t kb_ctrl_letters[] = {
    KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1),
    KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1),
    KEY_ACTION(2), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_ACTION(2),
    KEY_ACTION(2), KEY_ACTION(2), KEY_ACTION(2), KEY_W(5), KEY_OK(3)
};

/* 17 buttons: 3 key rows of 4 (the fourth column is ⌫ / @ / .), bottom row */
static const lv_buttonmatrix_ctrl_t kb_ctrl_num[] = {
    KEY_W(2), KEY_W(2), KEY_W(2), KEY_ACTION(2),
    KEY_W(2), KEY_W(2), KEY_W(2), KEY_W(2),
    KEY_W(2), KEY_W(2), KEY_W(2), KEY_W(2),
    KEY_ACTION(2), KEY_ACTION(2), KEY_W(2), KEY_W(4), KEY_OK(3)
};

/* 35 buttons: 3 rows of 10 symbols, bottom row */
static const lv_buttonmatrix_ctrl_t kb_ctrl_sym[] = {
    KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1),
    KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1),
    KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1), KEY_W(1),
    KEY_ACTION(2), KEY_ACTION(2), KEY_W(1), KEY_ACTION(2), KEY_OK(3)
};

typedef enum {
    PG_ZH,     /* 中文拼音 26 键 (pinyin IME active) */
    PG_EN,     /* English QWERTY, lower case */
    PG_EN_UP,  /* English QWERTY, upper case */
    PG_NUM,    /* number pad */
    PG_SYM,    /* symbols */
} page_t;

typedef struct {
    lv_keyboard_mode_t mode; /* slot of lv_keyboard's own layout table */
    const char *const *map;
    const lv_buttonmatrix_ctrl_t *ctrl;
} page_def_t;

static const page_def_t s_pages[] = {
    { LV_KEYBOARD_MODE_TEXT_LOWER, kb_map_zh, kb_ctrl_letters },
    { LV_KEYBOARD_MODE_TEXT_LOWER, kb_map_en, kb_ctrl_letters },
    { LV_KEYBOARD_MODE_TEXT_UPPER, kb_map_en_up, kb_ctrl_letters },
    { LV_KEYBOARD_MODE_NUMBER, kb_map_num, kb_ctrl_num },
    { LV_KEYBOARD_MODE_SPECIAL, kb_map_sym, kb_ctrl_sym },
};

static struct {
    lv_obj_t *root;
    lv_obj_t *kb;
    lv_obj_t *ime;
    lv_obj_t *cand;
    lv_obj_t *ta;
    page_t page;
    bool chinese;
    bool busy; /* a synthetic event for the IME is in flight */
} s_kb;

/* ---------------- helpers ---------------- */

static void insert_text(const char *txt)
{
    if (s_kb.ta != NULL) {
        lv_textarea_add_text(s_kb.ta, txt);
    }
}

static void show_page(page_t page)
{
    if (s_kb.kb == NULL) {
        return;
    }
    const page_def_t *d = &s_pages[page];
    s_kb.page = page;
    /* set_map() also re-applies the layout, which is what switches between the
     * two layouts sharing LV_KEYBOARD_MODE_TEXT_LOWER (中文 / English). */
    lv_keyboard_set_map(s_kb.kb, d->mode, d->map, d->ctrl);
    lv_keyboard_set_mode(s_kb.kb, d->mode);
    lv_buttonmatrix_set_selected_button(s_kb.kb, LV_BUTTONMATRIX_BUTTON_NONE);
}

/* K26 makes the IME compose a..z into pinyin; any other mode of the IME makes
 * it ignore letter keys, which is how English is typed. */
static void ime_set_chinese(bool chinese)
{
    if (s_kb.ime != NULL) {
        lv_ime_pinyin_set_mode(s_kb.ime, chinese ? LV_IME_PINYIN_MODE_K26 : LV_IME_PINYIN_MODE_K9_NUMBER);
    }
}

static void set_chinese(bool chinese)
{
    s_kb.chinese = chinese;
    ime_set_chinese(chinese);
    show_page(chinese ? PG_ZH : PG_EN);
}

/* Drops a pending pinyin composition: lv_ime_pinyin clears its state when it
 * sees one of its control texts ("abc", "ABC", "1#", OK) on the pressed key,
 * and the language key of the Chinese layout carries "ABC" - so press that key
 * through a synthetic event. The letters already typed stay in the text area
 * (the pinyin is committed as it is, like other IMEs do on a mode switch). */
static void ime_reset(void)
{
    if (s_kb.ime == NULL || s_kb.page != PG_ZH || s_kb.kb == NULL) {
        return;
    }
    s_kb.busy = true;
    lv_buttonmatrix_set_selected_button(s_kb.kb, IDX_LANG);
    lv_obj_send_event(s_kb.kb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_buttonmatrix_set_selected_button(s_kb.kb, LV_BUTTONMATRIX_BUTTON_NONE);
    s_kb.busy = false;
}

static bool is_lower_letter(const char *txt)
{
    return txt != NULL && txt[0] >= 'a' && txt[0] <= 'z' && txt[1] == '\0';
}

/* ---------------- key handler ---------------- */

static void key_event_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED || s_kb.busy || s_kb.kb == NULL) {
        return;
    }
    lv_obj_t *kb = s_kb.kb;
    uint32_t id = lv_buttonmatrix_get_selected_button(kb);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE) {
        return;
    }
    const char *txt = lv_buttonmatrix_get_button_text(kb, id);
    if (txt == NULL) {
        return;
    }

    if (strcmp(txt, TXT_OK) == 0) {
        ime_reset();
        lv_buttonmatrix_set_selected_button(kb, LV_BUTTONMATRIX_BUTTON_NONE);
        lv_obj_send_event(kb, LV_EVENT_READY, NULL);
        return;
    }
    if (strcmp(txt, TXT_EN) == 0) { /* "ABC": 中文 -> English */
        ime_reset();
        set_chinese(false);
        return;
    }
    if (strcmp(txt, TXT_ZH) == 0) { /* "中": -> 中文拼音 */
        set_chinese(true);
        return;
    }
    if (strcmp(txt, TXT_SHIFT) == 0) {
        bool to_upper = s_kb.page != PG_EN_UP;
        if (s_kb.page == PG_ZH) { /* upper case is English */
            ime_reset();
            ime_set_chinese(false);
        }
        show_page(to_upper ? PG_EN_UP : PG_EN);
        return;
    }
    if (strcmp(txt, TXT_SYM) == 0) {
        ime_reset();
        show_page(PG_SYM);
        return;
    }
    if (strcmp(txt, TXT_NUM) == 0) {
        ime_reset();
        show_page(PG_NUM);
        return;
    }
    if (strcmp(txt, TXT_LETTERS) == 0) {
        show_page(s_kb.chinese ? PG_ZH : PG_EN);
        return;
    }

    if (strcmp(txt, TXT_SPACE) == 0) {
        ime_reset();
        insert_text(" ");
        return;
    }
    if (strcmp(txt, TXT_BKSP) == 0) {
        if (s_kb.ta != NULL) {
            lv_textarea_delete_char(s_kb.ta);
        }
        /* In Chinese the IME also has to drop one pinyin letter. */
        if (s_kb.page != PG_ZH) {
            lv_buttonmatrix_set_selected_button(kb, LV_BUTTONMATRIX_BUTTON_NONE);
        }
        return;
    }

    insert_text(txt);
    /* A letter typed in the Chinese layout is composed by the IME (it reads
     * the same event), anything else is done and must not reach it. */
    if (!(s_kb.page == PG_ZH && is_lower_letter(txt))) {
        lv_buttonmatrix_set_selected_button(kb, LV_BUTTONMATRIX_BUTTON_NONE);
    }
}

static void root_deleted_cb(lv_event_t *e)
{
    (void)e;
    memset(&s_kb, 0, sizeof(s_kb));
}

/* ---------------- look ---------------- */

static void style_keyboard(lv_obj_t *kb, const ui_theme_t *th)
{
    lv_obj_set_style_bg_color(kb, th->color.bg, 0);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(kb, 0, 0);
    lv_obj_set_style_shadow_width(kb, 0, 0);
    lv_obj_set_style_radius(kb, th->metrics.card_radius, 0);
    /* the top band holds the candidate strip */
    lv_obj_set_style_pad_top(kb, KB_CAND_H + 4, 0);
    lv_obj_set_style_pad_hor(kb, 4, 0);
    lv_obj_set_style_pad_bottom(kb, 4, 0);
    lv_obj_set_style_pad_row(kb, 5, 0);
    lv_obj_set_style_pad_column(kb, 5, 0);
    lv_obj_set_style_text_font(kb, th->font.body, 0);
    lv_obj_set_style_text_color(kb, th->color.text, 0);

    lv_obj_set_style_bg_color(kb, th->color.surface_alt, LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_radius(kb, th->metrics.small_radius, LV_PART_ITEMS);
    lv_obj_set_style_border_width(kb, 0, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(kb, 0, LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, th->color.text, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, th->color.surface_pressed, LV_PART_ITEMS | LV_STATE_PRESSED);
    /* 确定 */
    lv_obj_set_style_bg_color(kb, th->color.primary, LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(kb, th->color.on_primary, LV_PART_ITEMS | LV_STATE_CHECKED);
}

static void style_cand_panel(lv_obj_t *cand, const ui_theme_t *th)
{
    lv_obj_set_size(cand, LV_PCT(100), KB_CAND_H);
    lv_obj_align(cand, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_color(cand, th->color.surface, 0);
    lv_obj_set_style_bg_opa(cand, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(cand, 0, 0);
    lv_obj_set_style_radius(cand, th->metrics.small_radius, 0);
    lv_obj_set_style_pad_hor(cand, 8, 0);
    lv_obj_set_style_pad_ver(cand, 4, 0);
    lv_obj_set_style_pad_column(cand, 4, 0);
    lv_obj_set_style_text_font(cand, th->font.body, 0);
    lv_obj_set_style_text_color(cand, th->color.text, 0);

    lv_obj_set_style_bg_opa(cand, LV_OPA_TRANSP, LV_PART_ITEMS);
    lv_obj_set_style_border_width(cand, 0, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(cand, 0, LV_PART_ITEMS);
    lv_obj_set_style_radius(cand, th->metrics.small_radius, LV_PART_ITEMS);
    lv_obj_set_style_text_color(cand, th->color.text, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(cand, th->color.surface_pressed, LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(cand, LV_OPA_COVER, LV_PART_ITEMS | LV_STATE_PRESSED);
}

/* ---------------- public API ---------------- */

lv_obj_t *ui_ime_keyboard_create(lv_obj_t *parent, lv_obj_t *ta, bool chinese)
{
    if (parent == NULL || ta == NULL) {
        return NULL;
    }
    const ui_theme_t *th = ui_theme_get();
    memset(&s_kb, 0, sizeof(s_kb));

    lv_obj_t *root = lv_obj_create(parent);
    if (root == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), KB_HEIGHT);
    lv_obj_set_scrollable(root, false);
    lv_obj_add_event_cb(root, root_deleted_cb, LV_EVENT_DELETE, NULL);

    lv_obj_t *kb = lv_keyboard_create(root);
    if (kb == NULL) {
        lv_obj_delete(root);
        return NULL;
    }
    lv_obj_set_size(kb, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_event_cb(kb, lv_keyboard_def_event_cb);
    lv_obj_add_event_cb(kb, key_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_keyboard_set_textarea(kb, ta);
    style_keyboard(kb, th);

    lv_obj_t *ime = lv_ime_pinyin_create(root);
    lv_obj_t *cand = NULL;
    if (ime != NULL) {
        lv_ime_pinyin_set_dict(ime, ui_ime_pinyin_dict());
        lv_ime_pinyin_set_keyboard(ime, kb);
        cand = lv_ime_pinyin_get_cand_panel(ime);
        if (cand != NULL) {
            style_cand_panel(cand, th);
        }
    } else {
        ESP_LOGW(TAG, "pinyin IME not created: Chinese input unavailable");
    }

    s_kb.root = root;
    s_kb.kb = kb;
    s_kb.ime = ime;
    s_kb.cand = cand;
    s_kb.ta = ta;
    set_chinese(chinese);
    ESP_LOGI(TAG, "keyboard ready: %s initial layout, pinyin IME %s", chinese ? "中文拼音" : "English QWERTY",
             ime != NULL ? "on" : "off");
    return kb;
}
