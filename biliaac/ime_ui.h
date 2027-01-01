/*
 * ime_ui.h — 240x432 RAW-surface Chinese 9-key + iOS-style English keyboard.
 *
 * ime_core owns Chinese composition; this module owns layout, drawing and
 * hit-testing.  It emits small events so a host app can keep its own text
 * buffer and its existing English-keyboard logic:
 *
 *   IME_EVENT_TEXT      append utf8 text to the host text buffer
 *   IME_EVENT_KEY       one host key code (English QWERTY modes)
 *   IME_EVENT_BACKSPACE delete the previous UTF-8 character
 *   IME_EVENT_ACTION    append optional text, then run the host's 确认 action
 *   IME_EVENT_LANG      language was toggled; append optional text
 *
 * English uses the iOS-style three-row letters layout (10/9/7 keys) with
 * Shift, backspace, a 123 symbol page, globe, space and a blue return key.
 * The host key codes stay the same (printable ASCII, 0x08 backspace, 0x01
 * clear, 0x02 confirm), so BiliMusic's legacy lowercase pinyin candidate logic
 * continues to work unchanged.
 */
#ifndef IME_UI_H
#define IME_UI_H

#include <stdint.h>
#include "ime_core.h"

#define IME_MODE_ZH 0
#define IME_MODE_EN 1
#define IME_ZH_LAYOUT_9  0
#define IME_ZH_LAYOUT_26 1
#define IME_STYLE_DARK   0
#define IME_STYLE_LIGHT  1

#define IME_EVENT_NONE      0
#define IME_EVENT_TEXT      1
#define IME_EVENT_KEY       2
#define IME_EVENT_BACKSPACE 3
#define IME_EVENT_ACTION    4
#define IME_EVENT_LANG      5

/* Host key codes shared with the existing BiliMusic keyboards. */
#define IME_KEY_BACKSPACE   0x08
#define IME_KEY_CLEAR       0x01
#define IME_KEY_ACTION      0x02

/* The panel occupies the bottom of the 240x432 screen. */
#define IME_PANEL_Y         214
#define IME_EN_TOP          254

typedef struct {
    int type;
    int key;
    char text[80];
} ime_event_t;

typedef struct {
    ime_t9_state_t t9;
    ime_py26_state_t py26;
    int style;                /* IME_STYLE_DARK or IME_STYLE_LIGHT */
    int mode;                 /* IME_MODE_ZH or IME_MODE_EN */
    int zh_layout;            /* IME_ZH_LAYOUT_9 or IME_ZH_LAYOUT_26 */
    int zh_page;              /* 0 letters, 1 numbers, 2 more symbols */
    int q_page;               /* QWERTY pages: 0 letters, 1 numbers/symbols, 2 more */
    int q_shift;              /* one-shot uppercase for the QWERTY letter page */
    int punct_i;              /* ，。？！ cycle */
    int hash_i;               /* # @ ¥ cycle */
    int ascii_punct_i;        /* . , : cycle */
    int punct_open;           /* 9-key Chinese punctuation picker is open */
    int punct_page;           /* 0 = primary row, 1 = more punctuation */
    int punct_half;           /* 1 = half-width punctuation forms */
    uint32_t punct_t0;
    uint32_t hash_t0;
    uint32_t ascii_punct_t0;
    char en_action[16];       /* label for the blue English action key */
} ime_ui_t;

void ime_ui_init(ime_ui_t *ui, int mode);
int  ime_ui_style(const ime_ui_t *ui);
void ime_ui_set_style(ime_ui_t *ui, int style);
int  ime_ui_mode(const ime_ui_t *ui);
void ime_ui_set_mode(ime_ui_t *ui, int mode);
int  ime_ui_zh_layout(const ime_ui_t *ui);
void ime_ui_set_zh_layout(ime_ui_t *ui, int layout);
void ime_ui_set_action_label(ime_ui_t *ui, const char *label);
void ime_ui_reset_composition(ime_ui_t *ui);
int  ime_ui_composing(const ime_ui_t *ui);
void ime_ui_preview(const ime_ui_t *ui, char *out, int cap);

void ime_ui_draw_zh(ime_ui_t *ui, uint32_t *fb, uint32_t now);
void ime_ui_draw_zh_strip(ime_ui_t *ui, uint32_t *fb);
void ime_ui_draw_en(ime_ui_t *ui, uint32_t *fb, uint32_t now);
void ime_ui_tap_zh(ime_ui_t *ui, int x, int y, uint32_t now, ime_event_t *ev);
void ime_ui_tap_en(ime_ui_t *ui, int x, int y, uint32_t now, ime_event_t *ev);

#endif /* IME_UI_H */
