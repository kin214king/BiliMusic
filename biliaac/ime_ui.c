/*
 * ime_ui.c — 240x432 RAW-surface Chinese 9-key + iOS-style English keyboard.
 */
#include <string.h>
#include "hb_sdk.h"
#include "biligfx.h"
#include "ime_core.h"
#include "ime_ui.h"
#include "ime_globe_icon.h"

typedef struct {
    uint32_t bg;
    uint32_t key;
    uint32_t key_dim;
    uint32_t text;
    uint32_t muted;
    uint32_t accent;
    uint32_t green;
    uint32_t select;
    uint32_t line;
    uint32_t accent_fg;
} ime_colors_t;

/* Dark is the original 2026 keyboard palette.  Light follows the supplied
 * iOS-style reference: gray board, white keys, near-black glyphs and a
 * blue action key. */
static const ime_colors_t k_ime_dark = {
    0x1c1c1e, 0x3a3a3c, 0x2c2c2e, 0xf2f2f7, 0x98989f,
    0x0a84ff, 0x30d158, 0x48484a, 0x2c2c2e, 0xf2f2f7
};
static const ime_colors_t k_ime_light = {
    0xe3e5e6, 0xffffff, 0xedeff1, 0x111214, 0x6b7078,
    0x2d6fe8, 0x16713a, 0xf6f8fa, 0xc9ccd0, 0xffffff
};
static const ime_colors_t *g_ime_colors = &k_ime_dark;

#define C_BG        (g_ime_colors->bg)
#define C_KEY       (g_ime_colors->key)
#define C_KEY_DIM   (g_ime_colors->key_dim)
#define C_TEXT      (g_ime_colors->text)
#define C_MUTED     (g_ime_colors->muted)
#define C_ACCENT    (g_ime_colors->accent)
#define C_GREEN     (g_ime_colors->green)
#define C_SELECT    (g_ime_colors->select)
#define C_LINE      (g_ime_colors->line)
#define C_ACCENT_FG (g_ime_colors->accent_fg)

static void ime_select_style(const ime_ui_t *ui)
{
    g_ime_colors = (ui && ui->style == IME_STYLE_LIGHT) ? &k_ime_light : &k_ime_dark;
}

#define ZH_X0       4
#define ZH_XSTEP    47
#define ZH_W        44
#define ZH_Y0       260
#define ZH_YSTEP    43
#define ZH_H        40
#define ZH_COLS     5
#define ZH_ROWS     4

#define ZH_PINYIN_Y 217
#define ZH_PINYIN_H 18
#define ZH_CAND_Y   236
#define ZH_CAND_H   21

#define CAND_X0     4
#define CAND_W      35
#define CAND_STEP   37
#define PINYIN_X0   6
#define PINYIN_W    36
#define PINYIN_STEP 38

#define EN_X0        6
#define EN_X2        18
#define EN_KEY_W     20
#define EN_KEY_H     33
#define EN_KEY_STEP  23
#define EN_Y0        262
#define EN_YSTEP     42
#define EN_SHIFT_X   8
#define EN_SHIFT_W   30
#define EN_ROW3_X    41
#define EN_BACK_X    202
#define EN_BACK_W    30
#define EN_BOTTOM_X  8
#define EN_BOTTOM_W  30
#define EN_GLOBE_X   41
#define EN_GLOBE_W   30
#define EN_SPACE_X   74
#define EN_SPACE_W   100
#define EN_ACTION_X  177
#define EN_ACTION_W  55
#define EN_SYMBOL_X  41
#define EN_SYMBOL_W  29
#define EN_SYMBOL_STEP 32
#define PY26_CAND_X0 4
#define PY26_CAND_W  40
#define PY26_CAND_STEP 42
#define PY26_CAND_Y  222
#define PY26_CAND_H  30

static int in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void ev_clear(ime_event_t *ev)
{
    if (!ev) return;
    ev->type = IME_EVENT_NONE;
    ev->key = 0;
    ev->text[0] = 0;
}

static void ev_add_text(ime_event_t *ev, const char *text)
{
    if (!ev || !text || !*text) return;
    int n = (int)strlen(ev->text);
    int i = 0;
    while (text[i] && n < (int)sizeof(ev->text) - 1) ev->text[n++] = text[i++];
    ev->text[n] = 0;
    ev->type = IME_EVENT_TEXT;
}

/* Commit the current T9 composition (if any) and append `add`. */
static void commit_text_event(ime_ui_t *ui, const char *add, ime_event_t *ev)
{
    char tmp[64];
    tmp[0] = 0;
    if (ime_t9_composing(&ui->t9))
        ime_t9_take_first(&ui->t9, 0, tmp, sizeof tmp);
    if (tmp[0] && ev) {
        ev->type = IME_EVENT_TEXT;
        ev->text[0] = 0;
        ev_add_text(ev, tmp);
    }
    if (add && *add) ev_add_text(ev, add);
}

static void draw_globe(uint32_t *fb, int cx, int cy, int size,
                       const unsigned char *mask, uint32_t rgb)
{
    int origin = size / 2;
    for (int j = 0; j < size; j++) {
        for (int i = 0; i < size; i++) {
            unsigned a = mask[j * size + i];
            if (a) gf_px_alpha(fb, cx - origin + i, cy - origin + j, rgb, a);
        }
    }
}

static void draw_backspace(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_line(fb, cx - 8, cy, cx - 3, cy - 7, 2, rgb);
    gf_line(fb, cx - 3, cy - 7, cx + 7, cy - 7, 2, rgb);
    gf_line(fb, cx + 7, cy - 7, cx + 7, cy + 7, 2, rgb);
    gf_line(fb, cx + 7, cy + 7, cx - 3, cy + 7, 2, rgb);
    gf_line(fb, cx - 3, cy + 7, cx - 8, cy, 2, rgb);
    gf_line(fb, cx - 1, cy - 3, cx + 4, cy + 3, 2, rgb);
    gf_line(fb, cx + 4, cy - 3, cx - 1, cy + 3, 2, rgb);
}

static void draw_shift(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_line(fb, cx, cy - 8, cx - 7, cy - 1, 2, rgb);
    gf_line(fb, cx, cy - 8, cx + 7, cy - 1, 2, rgb);
    gf_line(fb, cx - 7, cy - 1, cx - 3, cy - 1, 2, rgb);
    gf_line(fb, cx + 7, cy - 1, cx + 3, cy - 1, 2, rgb);
    gf_line(fb, cx - 3, cy - 1, cx - 3, cy + 7, 2, rgb);
    gf_line(fb, cx + 3, cy - 1, cx + 3, cy + 7, 2, rgb);
    gf_line(fb, cx - 3, cy + 7, cx + 3, cy + 7, 2, rgb);
}

static void draw_arrow_up(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_line(fb, cx, cy + 8, cx, cy - 7, 2, rgb);
    gf_line(fb, cx, cy - 7, cx - 5, cy - 2, 2, rgb);
    gf_line(fb, cx, cy - 7, cx + 5, cy - 2, 2, rgb);
}

static void draw_chevron_right(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_line(fb, cx - 3, cy - 6, cx + 3, cy, 2, rgb);
    gf_line(fb, cx + 3, cy, cx - 3, cy + 6, 2, rgb);
}

static void draw_chevron_down(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_line(fb, cx - 5, cy - 2, cx, cy + 3, 2, rgb);
    gf_line(fb, cx, cy + 3, cx + 5, cy - 2, 2, rgb);
}

static void draw_chevron_left(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_line(fb, cx + 3, cy - 6, cx - 3, cy, 2, rgb);
    gf_line(fb, cx - 3, cy, cx + 3, cy + 6, 2, rgb);
}

static void draw_key(uint32_t *fb, int x, int y, int w, int h, const char *label,
                     rn_font_size_t font, uint32_t fill, uint32_t fg)
{
    gf_rrect(fb, x, y, w, h, 7, fill, 0, 0);
    if (label && *label) gf_text_mid(fb, x + 1, y, w - 2, h, label, font, fg);
}

static void draw_letter_key_font(uint32_t *fb, int col, int row, const char *label,
                                 rn_font_size_t font)
{
    int x = ZH_X0 + col * ZH_XSTEP;
    int y = ZH_Y0 + row * ZH_YSTEP;
    draw_key(fb, x, y, ZH_W, ZH_H, label, font, C_KEY, C_TEXT);
}

static void draw_letter_key(uint32_t *fb, int col, int row, const char *label)
{
    draw_letter_key_font(fb, col, row, label, RN_FONT_MD);
}

static void draw_lang_key(uint32_t *fb, int col, int row)
{
    int x = ZH_X0 + col * ZH_XSTEP;
    int y = ZH_Y0 + row * ZH_YSTEP;
    int cx = x + ZH_W / 2;
    int cy = y + ZH_H / 2;
    gf_rrect(fb, x, y, ZH_W, ZH_H, 7, C_KEY, 0, 0);
    draw_globe(fb, cx, cy, IME_GLOBE_ZH_SIZE, ime_globe_zh_alpha, C_TEXT);
}

static int pinyin_window(const ime_t9_state_t *s)
{
    if (s->opt_count <= 6) return 0;
    int win = (s->opt_sel >= 0 ? (int)s->opt_sel : 0) - 2;
    if (win < 0) win = 0;
    if (win > s->opt_count - 6) win = s->opt_count - 6;
    return win;
}

static void panel_background(uint32_t *fb, int top)
{
    int h = RN_SCREEN_H - top;
    gf_rrect(fb, 0, top, RN_SCREEN_W, h, 14, C_BG, 0, 0);
    gf_rect(fb, 0, RN_SCREEN_H - 14, RN_SCREEN_W, 14, C_BG);
}

/* iOS-style punctuation bar for the nine-key Chinese keyboard.  It replaces
 * the pinyin/candidate rows while open and never commits anything until the
 * user picks an item. */
static const char *const k_punct_full0[10] = {
    "。", "?", "!", "……", "~", "#", "半", "：", "、", "'"
};
static const char *const k_punct_half0[10] = {
    ".", "?", "!", "...", "~", "#", "全", ":", ",", "'"
};
static const char *const k_punct_full1[10] = {
    "，", "；", "“", "”", "（", "）", "《", "》", "【", "】"
};
static const char *const k_punct_half1[10] = {
    ",", ";", "\"", "\"", "(", ")", "<", ">", "[", "]"
};

static const char *const *punct_items(const ime_ui_t *ui)
{
    if (ui->punct_page == 0)
        return ui->punct_half ? k_punct_half0 : k_punct_full0;
    return ui->punct_half ? k_punct_half1 : k_punct_full1;
}

static int punct_slot_w(int i) { return i == 3 ? 26 : 20; }

static int punct_item_x(int i)
{
    int x = 6;
    for (int j = 0; j < i; j++) x += punct_slot_w(j);
    return x;
}

static void draw_punct_bar(ime_ui_t *ui, uint32_t *fb)
{
    const char *const *items = punct_items(ui);
    for (int i = 0; i < 10; i++) {
        rn_font_size_t font = (i == 3 && ui->punct_page == 0) ? RN_FONT_SM : RN_FONT_MD;
        gf_text_mid(fb, punct_item_x(i), 216, punct_slot_w(i), 40, items[i], font, C_TEXT);
    }
    if (ui->punct_page == 0) draw_chevron_down(fb, 223, 236, C_TEXT);
    else draw_chevron_left(fb, 223, 236, C_TEXT);
}

static void tap_punct_bar(ime_ui_t *ui, int x, ime_event_t *ev)
{
    if (x >= 212) {
        ui->punct_page = ui->punct_page ? 0 : 1;
        return;
    }
    for (int i = 0; i < 10; i++) {
        int sx = punct_item_x(i);
        if (x < sx || x >= sx + punct_slot_w(i)) continue;
        if (ui->punct_page == 0 && i == 6) {
            ui->punct_half = !ui->punct_half;
            return;
        }
        const char *text = punct_items(ui)[i];
        commit_text_event(ui, text, ev);
        ui->punct_open = 0;
        ui->punct_page = 0;
        ui->punct_half = 0;
        return;
    }
}

static void draw_cn_strip(ime_ui_t *ui, uint32_t *fb)
{
    ime_t9_state_t *s = &ui->t9;
    if (ui->zh_page != 0) return;
    if (ui->punct_open) {
        draw_punct_bar(ui, fb);
        return;
    }

    if (s->opt_count > 0) {
        int win = pinyin_window(s);
        for (int i = 0; i < 6 && win + i < s->opt_count; i++) {
            int idx = win + i;
            int x = PINYIN_X0 + i * PINYIN_STEP;
            char fit[20];
            rn_utf8_fit_ellipsis(s->opts[idx], RN_FONT_XS, false, PINYIN_W - 2, fit);
            int selected = (idx == s->opt_sel);
            gf_text_mid(fb, x, ZH_PINYIN_Y, PINYIN_W, ZH_PINYIN_H, fit,
                        RN_FONT_XS, selected ? C_GREEN : C_TEXT);
            if (selected) gf_rect(fb, x + 8, ZH_PINYIN_Y + ZH_PINYIN_H - 1,
                                  PINYIN_W - 16, 1, C_GREEN);
        }
    }

    if (s->cand_count > 0) {
        int start = (int)s->page * IME_T9_PAGE_SIZE;
        for (int i = 0; i < IME_T9_PAGE_SIZE && start + i < s->cand_count; i++) {
            int x = CAND_X0 + i * CAND_STEP;
            int selected = (i == 0);
            if (selected)
                gf_rrect(fb, x - 1, ZH_CAND_Y, CAND_W + 2, ZH_CAND_H, 6, C_SELECT, 0, 0);
            char fit[20];
            rn_utf8_fit_ellipsis(s->cands[start + i], RN_FONT_SM, false,
                                 CAND_W - 3, fit);
            gf_text_mid(fb, x, ZH_CAND_Y, CAND_W, ZH_CAND_H, fit,
                        RN_FONT_SM, C_TEXT);
        }
        if (ime_t9_page_count(s) > 1)
            draw_chevron_right(fb, 216, ZH_CAND_Y + ZH_CAND_H / 2, C_TEXT);
    }
}

static void draw_zh_letters(ime_ui_t *ui, uint32_t *fb)
{
    (void)ui;
    draw_letter_key(fb, 0, 0, "123");
    draw_letter_key_font(fb, 1, 0, ",。?!", RN_FONT_XS);
    draw_letter_key(fb, 2, 0, "ABC");
    draw_letter_key(fb, 3, 0, "DEF");
    {
        int x = ZH_X0 + 4 * ZH_XSTEP, y = ZH_Y0;
        gf_rrect(fb, x, y, ZH_W, ZH_H, 7, C_KEY, 0, 0);
        draw_backspace(fb, x + ZH_W / 2, y + ZH_H / 2, C_TEXT);
    }

    draw_letter_key_font(fb, 0, 1, "#@¥", RN_FONT_XS);
    draw_letter_key(fb, 1, 1, "GHI");
    draw_letter_key(fb, 2, 1, "JKL");
    draw_letter_key(fb, 3, 1, "MNO");
    draw_letter_key(fb, 4, 1, "分隔");

    draw_letter_key(fb, 0, 2, "ABC");
    draw_letter_key_font(fb, 1, 2, "PQRS", RN_FONT_XS);
    draw_letter_key(fb, 2, 2, "TUV");
    draw_letter_key_font(fb, 3, 2, "WXYZ", RN_FONT_XS);
    {
        int x = ZH_X0 + 4 * ZH_XSTEP;
        int y = ZH_Y0 + 2 * ZH_YSTEP;
        int h = ZH_H + ZH_YSTEP;
        draw_key(fb, x, y, ZH_W, h, "搜索", RN_FONT_MD, C_KEY_DIM, C_TEXT);
    }

    draw_lang_key(fb, 0, 3);
    draw_letter_key_font(fb, 1, 3, "选拼音", RN_FONT_XS);
    {
        int x = ZH_X0 + 2 * ZH_XSTEP;
        int y = ZH_Y0 + 3 * ZH_YSTEP;
        int w = ZH_W * 2 + (ZH_XSTEP - ZH_W);
        draw_key(fb, x, y, w, ZH_H, "选定", RN_FONT_MD, C_KEY, C_TEXT);
    }
}

static void draw_zh_numbers(ime_ui_t *ui, uint32_t *fb)
{
    (void)ui;
    draw_letter_key(fb, 0, 0, "拼音");
    draw_letter_key(fb, 1, 0, "1");
    draw_letter_key(fb, 2, 0, "2");
    draw_letter_key(fb, 3, 0, "3");
    {
        int x = ZH_X0 + 4 * ZH_XSTEP, y = ZH_Y0;
        gf_rrect(fb, x, y, ZH_W, ZH_H, 7, C_KEY, 0, 0);
        draw_backspace(fb, x + ZH_W / 2, y + ZH_H / 2, C_TEXT);
    }

    draw_letter_key_font(fb, 0, 1, "#@¥", RN_FONT_XS);
    draw_letter_key(fb, 1, 1, "4");
    draw_letter_key(fb, 2, 1, "5");
    draw_letter_key(fb, 3, 1, "6");
    draw_letter_key(fb, 4, 1, "更多");

    draw_letter_key(fb, 0, 2, "ABC");
    draw_letter_key(fb, 1, 2, "7");
    draw_letter_key(fb, 2, 2, "8");
    draw_letter_key(fb, 3, 2, "9");
    {
        int x = ZH_X0 + 4 * ZH_XSTEP;
        int y = ZH_Y0 + ZH_YSTEP;
        int h = ZH_H + 2 * ZH_YSTEP;
        draw_key(fb, x, y, ZH_W, h, "搜索", RN_FONT_MD, C_ACCENT, C_ACCENT_FG);
    }

    draw_lang_key(fb, 0, 3);
    draw_letter_key(fb, 1, 3, ".,:");
    draw_letter_key(fb, 2, 3, "0");
    draw_letter_key(fb, 3, 3, "空格");
}

static const char * const k_more_keys[4][5] = {
    { "返回", "¥", "℃", "%", "" },
    { "（", "）", "《", "》", "" },
    { "“", "”", "、", "；", "" },
    { "", "？", "！", "空格", "" },
};

static void draw_zh_more(ime_ui_t *ui, uint32_t *fb)
{
    (void)ui;
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            if (!k_more_keys[r][c][0]) continue;
            draw_letter_key(fb, c, r, k_more_keys[r][c]);
        }
    }
    {
        int x = ZH_X0 + 4 * ZH_XSTEP, y = ZH_Y0;
        gf_rrect(fb, x, y, ZH_W, ZH_H, 7, C_KEY, 0, 0);
        draw_backspace(fb, x + ZH_W / 2, y + ZH_H / 2, C_TEXT);
    }
    draw_lang_key(fb, 0, 3);
    {
        int x = ZH_X0 + 3 * ZH_XSTEP;
        int y = ZH_Y0 + 3 * ZH_YSTEP;
        draw_key(fb, x, y, ZH_W, ZH_H, "空格", RN_FONT_MD, C_KEY, C_TEXT);
    }
    {
        int x = ZH_X0 + 4 * ZH_XSTEP;
        int y = ZH_Y0 + 2 * ZH_YSTEP;
        int h = ZH_H + ZH_YSTEP;
        draw_key(fb, x, y, ZH_W, h, "搜索", RN_FONT_MD, C_ACCENT, C_ACCENT_FG);
    }
}

static void draw_py26_strip(ime_ui_t *ui, uint32_t *fb);
static void draw_en_letters(ime_ui_t *ui, uint32_t *fb, int pinyin);
static void draw_en_symbols(ime_ui_t *ui, uint32_t *fb, int pinyin);

void ime_ui_draw_zh(ime_ui_t *ui, uint32_t *fb, uint32_t now)
{
    (void)now;
    ime_select_style(ui);
    if (ui->zh_layout == IME_ZH_LAYOUT_26) {
        panel_background(fb, IME_PANEL_Y);
        if (ui->q_page == 0) draw_py26_strip(ui, fb);
        gf_rect(fb, 0, ZH_Y0 - 3, RN_SCREEN_W, 1, C_LINE);
        if (ui->q_page == 0) draw_en_letters(ui, fb, 1);
        else draw_en_symbols(ui, fb, 1);
        return;
    }
    panel_background(fb, IME_PANEL_Y);
    draw_cn_strip(ui, fb);
    gf_rect(fb, 0, ZH_Y0 - 3, RN_SCREEN_W, 1, C_LINE);
    if (ui->zh_page == 0) draw_zh_letters(ui, fb);
    else if (ui->zh_page == 1) draw_zh_numbers(ui, fb);
    else draw_zh_more(ui, fb);
}

/* Repaint only the candidate strip at the top of the Chinese panel.  Used by
 * hosts that keep the static key grid on screen and only update the text /
 * candidate row after a key press.  The rounded top corners and the keys below
 * ZH_Y0 are deliberately left untouched. */
void ime_ui_draw_zh_strip(ime_ui_t *ui, uint32_t *fb)
{
    ime_select_style(ui);
    int h = ZH_Y0 - IME_PANEL_Y;
    gf_rect(fb, 14, IME_PANEL_Y, RN_SCREEN_W - 28, 14, C_BG);
    gf_rect(fb, 0, IME_PANEL_Y + 14, RN_SCREEN_W, h - 14, C_BG);
    if (ui->zh_layout == IME_ZH_LAYOUT_26) {
        if (ui->q_page == 0) draw_py26_strip(ui, fb);
    } else if (ui->zh_page == 0) {
        draw_cn_strip(ui, fb);
    }
    gf_rect(fb, 0, ZH_Y0 - 3, RN_SCREEN_W, 1, C_LINE);
}

static void draw_py26_strip(ime_ui_t *ui, uint32_t *fb)
{
    ime_py26_state_t *s = &ui->py26;
    if (s->cand_count == 0) return;
    int start = (int)s->page * IME_PY26_PAGE_SIZE;
    for (int i = 0; i < IME_PY26_PAGE_SIZE && start + i < s->cand_count; i++) {
        int x = PY26_CAND_X0 + i * PY26_CAND_STEP;
        if (i == 0)
            gf_rrect(fb, x - 1, PY26_CAND_Y, PY26_CAND_W + 2, PY26_CAND_H, 9,
                     C_SELECT, 0, 0);
        char fit[20];
        rn_utf8_fit_ellipsis(s->cands[start + i], RN_FONT_SM, false,
                             PY26_CAND_W - 4, fit);
        gf_text_mid(fb, x, PY26_CAND_Y, PY26_CAND_W, PY26_CAND_H, fit,
                    RN_FONT_SM, C_TEXT);
    }
    if (ime_py26_page_count(s) > 1)
        draw_chevron_down(fb, 225, PY26_CAND_Y + PY26_CAND_H / 2, C_TEXT);
}

static void draw_en_bottom(ime_ui_t *ui, uint32_t *fb, int pinyin)
{
    int y = EN_Y0 + 3 * EN_YSTEP;
    const char *left = ui->q_page == 0 ? "123" : (pinyin ? "拼音" : "ABC");
    draw_key(fb, EN_BOTTOM_X, y, EN_BOTTOM_W, EN_KEY_H,
             left, ui->q_page != 0 ? RN_FONT_XS : RN_FONT_SM,
             C_KEY, C_TEXT);
    gf_rrect(fb, EN_GLOBE_X, y, EN_GLOBE_W, EN_KEY_H, 7, C_KEY, 0, 0);
    draw_globe(fb, EN_GLOBE_X + EN_GLOBE_W / 2, y + EN_KEY_H / 2,
               IME_GLOBE_EN_SIZE, ime_globe_en_alpha, C_TEXT);
    gf_rrect(fb, EN_SPACE_X, y, EN_SPACE_W, EN_KEY_H, 7, C_KEY, 0, 0);
    gf_text_right(fb, EN_SPACE_X, y + EN_KEY_H - 13, EN_SPACE_W - 5, 12,
                  pinyin ? "拼" : "A", RN_FONT_XS, C_MUTED);
    gf_rrect(fb, EN_ACTION_X, y, EN_ACTION_W, EN_KEY_H, 7, C_ACCENT, 0, 0);
    draw_arrow_up(fb, EN_ACTION_X + EN_ACTION_W / 2, y + EN_KEY_H / 2, C_ACCENT_FG);
}

static void draw_en_letters(ime_ui_t *ui, uint32_t *fb, int pinyin)
{
    static const char * const rows[3] = { "qwertyuiop", "asdfghjkl", "zxcvbnm" };
    for (int r = 0; r < 3; r++) {
        int x0 = r == 0 ? EN_X0 : (r == 1 ? EN_X2 : EN_ROW3_X);
        int y = EN_Y0 + r * EN_YSTEP;
        int len = (int)strlen(rows[r]);
        for (int c = 0; c < len; c++) {
            char ch = rows[r][c];
            if (ui->q_shift) ch = (char)(ch - 'a' + 'A');
            char label[2] = { ch, 0 };
            draw_key(fb, x0 + c * EN_KEY_STEP, y, EN_KEY_W, EN_KEY_H, label,
                     RN_FONT_MD, C_KEY, C_TEXT);
        }
    }
    int y = EN_Y0 + 2 * EN_YSTEP;
    gf_rrect(fb, EN_SHIFT_X, y, EN_SHIFT_W, EN_KEY_H, 7,
             ui->q_shift ? C_TEXT : C_KEY, 0, 0);
    draw_shift(fb, EN_SHIFT_X + EN_SHIFT_W / 2, y + EN_KEY_H / 2,
               ui->q_shift ? C_BG : C_TEXT);
    gf_rrect(fb, EN_BACK_X, y, EN_BACK_W, EN_KEY_H, 7, C_KEY, 0, 0);
    draw_backspace(fb, EN_BACK_X + EN_BACK_W / 2, y + EN_KEY_H / 2, C_TEXT);
    draw_en_bottom(ui, fb, pinyin);
}

static void draw_en_symbol_row(uint32_t *fb, int row, const char *keys)
{
    int y = EN_Y0 + row * EN_YSTEP;
    int len = (int)strlen(keys);
    for (int c = 0; c < len; c++) {
        char label[2] = { keys[c], 0 };
        draw_key(fb, EN_X0 + c * EN_KEY_STEP, y, EN_KEY_W, EN_KEY_H, label,
                 RN_FONT_MD, C_KEY, C_TEXT);
    }
}

static void draw_en_symbols(ime_ui_t *ui, uint32_t *fb, int pinyin)
{
    static const char * const punct = ".,?!'";
    if (ui->q_page == 1) {
        draw_en_symbol_row(fb, 0, "1234567890");
        draw_en_symbol_row(fb, 1, "-/:;()$&@\"");
    } else {
        draw_en_symbol_row(fb, 0, "[]{}#%^*+=");
        draw_en_symbol_row(fb, 1, "_\\|~<>$&@\"");
    }
    int y = EN_Y0 + 2 * EN_YSTEP;
    if (ui->q_page == 1) {
        draw_key(fb, EN_SHIFT_X, y, EN_SHIFT_W, EN_KEY_H, "#+=", RN_FONT_XS,
                 C_KEY, C_TEXT);
    } else {
        draw_key(fb, EN_SHIFT_X, y, EN_SHIFT_W, EN_KEY_H, "123", RN_FONT_SM,
                 C_KEY, C_TEXT);
    }
    for (int c = 0; c < 5; c++) {
        char label[2] = { punct[c], 0 };
        draw_key(fb, EN_SYMBOL_X + c * EN_SYMBOL_STEP, y, EN_SYMBOL_W, EN_KEY_H,
                 label, RN_FONT_MD, C_KEY, C_TEXT);
    }
    gf_rrect(fb, EN_BACK_X, y, EN_BACK_W, EN_KEY_H, 7, C_KEY, 0, 0);
    draw_backspace(fb, EN_BACK_X + EN_BACK_W / 2, y + EN_KEY_H / 2, C_TEXT);
    draw_en_bottom(ui, fb, pinyin);
}

void ime_ui_draw_en(ime_ui_t *ui, uint32_t *fb, uint32_t now)
{
    (void)now;
    ime_select_style(ui);
    panel_background(fb, IME_EN_TOP);
    if (ui->q_page == 0) draw_en_letters(ui, fb, 0);
    else draw_en_symbols(ui, fb, 0);
}

void ime_ui_init(ime_ui_t *ui, int mode)
{
    memset(ui, 0, sizeof *ui);
    ui->style = IME_STYLE_DARK;
    ui->mode = (mode == IME_MODE_EN) ? IME_MODE_EN : IME_MODE_ZH;
    ui->zh_layout = IME_ZH_LAYOUT_9;
    ui->zh_page = 0;
    ui->q_page = 0;
    ui->q_shift = 0;
    gf_copy(ui->en_action, sizeof ui->en_action, "确认");
    ime_t9_reset(&ui->t9);
    ime_py26_reset(&ui->py26);
    ime_t9_ensure_index();
}

int ime_ui_style(const ime_ui_t *ui) { return ui ? ui->style : IME_STYLE_DARK; }

void ime_ui_set_style(ime_ui_t *ui, int style)
{
    if (ui) ui->style = (style == IME_STYLE_LIGHT) ? IME_STYLE_LIGHT : IME_STYLE_DARK;
}

int ime_ui_mode(const ime_ui_t *ui) { return ui->mode; }
int ime_ui_zh_layout(const ime_ui_t *ui) { return ui->zh_layout; }

void ime_ui_set_zh_layout(ime_ui_t *ui, int layout)
{
    int layout_26 = (layout == IME_ZH_LAYOUT_26) ? IME_ZH_LAYOUT_26 : IME_ZH_LAYOUT_9;
    if (ui->zh_layout == layout_26) return;
    ui->zh_layout = layout_26;
    ui->zh_page = 0;
    ui->q_page = 0;
    ui->q_shift = 0;
    ui->punct_open = 0;
    ui->punct_page = 0;
    ui->punct_half = 0;
    ime_t9_reset(&ui->t9);
    ime_py26_reset(&ui->py26);
}

void ime_ui_set_mode(ime_ui_t *ui, int mode)
{
    int m = (mode == IME_MODE_EN) ? IME_MODE_EN : IME_MODE_ZH;
    if (ui->mode == m) return;
    ui->mode = m;
    ui->zh_page = 0;
    ui->q_page = 0;
    ui->q_shift = 0;
    ui->punct_open = 0;
    ui->punct_page = 0;
    ui->punct_half = 0;
    ime_t9_reset(&ui->t9);
    ime_py26_reset(&ui->py26);
}

void ime_ui_set_action_label(ime_ui_t *ui, const char *label)
{
    gf_copy(ui->en_action, sizeof ui->en_action, label && *label ? label : "确认");
}

void ime_ui_reset_composition(ime_ui_t *ui)
{
    ime_t9_reset(&ui->t9);
    ime_py26_reset(&ui->py26);
    ui->zh_page = 0;
    ui->q_page = 0;
    ui->q_shift = 0;
    ui->punct_open = 0;
    ui->punct_page = 0;
    ui->punct_half = 0;
}

int ime_ui_composing(const ime_ui_t *ui)
{
    return ui->zh_layout == IME_ZH_LAYOUT_26 ? ime_py26_composing(&ui->py26)
                                             : ime_t9_composing(&ui->t9);
}

void ime_ui_preview(const ime_ui_t *ui, char *out, int cap)
{
    if (ui->zh_layout == IME_ZH_LAYOUT_26) ime_py26_preview(&ui->py26, out, cap);
    else ime_t9_preview(&ui->t9, out, cap);
}

static void switch_to_en(ime_ui_t *ui, ime_event_t *ev)
{
    char tmp[64];
    tmp[0] = 0;
    if (ui->zh_layout == IME_ZH_LAYOUT_26) {
        if (ime_py26_composing(&ui->py26))
            ime_py26_take_first(&ui->py26, 0, tmp, sizeof tmp);
    } else if (ime_t9_composing(&ui->t9)) {
        ime_t9_take_first(&ui->t9, 0, tmp, sizeof tmp);
    }
    ui->mode = IME_MODE_EN;
    ui->zh_page = 0;
    ui->q_page = 0;
    ui->q_shift = 0;
    ui->punct_open = 0;
    ui->punct_page = 0;
    ui->punct_half = 0;
    ime_t9_reset(&ui->t9);
    ime_py26_reset(&ui->py26);
    ev->type = IME_EVENT_LANG;
    if (tmp[0]) ev_add_text(ev, tmp);
    /* ev_add_text may have changed the type to TEXT; retain LANG. */
    ev->type = IME_EVENT_LANG;
}

static void switch_to_zh(ime_ui_t *ui, ime_event_t *ev)
{
    ui->mode = IME_MODE_ZH;
    ui->zh_page = 0;
    ui->q_page = 0;
    ui->q_shift = 0;
    ui->punct_open = 0;
    ui->punct_page = 0;
    ui->punct_half = 0;
    ime_t9_reset(&ui->t9);
    ime_py26_reset(&ui->py26);
    ev->type = IME_EVENT_LANG;
}

static void tap_pinyin_row(ime_ui_t *ui, int x, int y, ime_event_t *ev)
{
    ime_t9_state_t *s = &ui->t9;
    if (y < ZH_PINYIN_Y || y >= ZH_PINYIN_Y + ZH_PINYIN_H) return;
    if (s->opt_count <= 0) return;
    int win = pinyin_window(s);
    for (int i = 0; i < 6 && win + i < s->opt_count; i++) {
        int sx = PINYIN_X0 + i * PINYIN_STEP;
        if (x >= sx && x < sx + PINYIN_W) {
            ime_t9_tap_option(s, win + i);
            (void)ev;
            return;
        }
    }
}

static void tap_candidate_row(ime_ui_t *ui, int x, int y, ime_event_t *ev)
{
    ime_t9_state_t *s = &ui->t9;
    if (y < ZH_CAND_Y || y >= ZH_CAND_Y + ZH_CAND_H) return;
    if (s->cand_count <= 0) return;
    int start = (int)s->page * IME_T9_PAGE_SIZE;
    for (int i = 0; i < IME_T9_PAGE_SIZE; i++) {
        int sx = CAND_X0 + i * CAND_STEP;
        if (x >= sx && x < sx + CAND_W) {
            int idx = start + i;
            if (idx < s->cand_count) {
                char tmp[IME_T9_CAND_BYTES];
                if (ime_t9_take_candidate(s, idx, tmp, sizeof tmp))
                    ev_add_text(ev, tmp);
            }
            return;
        }
    }
    if (x >= 196 && x < 236 && ime_t9_page_count(s) > 1)
        ime_t9_next_page(s);
}

static void tap_zh26(ime_ui_t *ui, int x, int y, ime_event_t *ev);

void ime_ui_tap_zh(ime_ui_t *ui, int x, int y, uint32_t now, ime_event_t *ev)
{
    ime_t9_state_t *s = &ui->t9;
    ev_clear(ev);
    if (ui->zh_layout == IME_ZH_LAYOUT_26) {
        tap_zh26(ui, x, y, ev);
        return;
    }
    if (y < IME_PANEL_Y) return;

    if (ui->zh_page == 0) {
        if (y < ZH_Y0) {
            if (ui->punct_open) tap_punct_bar(ui, x, ev);
            else if (y < ZH_CAND_Y) tap_pinyin_row(ui, x, y, ev);
            else tap_candidate_row(ui, x, y, ev);
            return;
        }
    }

    /* Any keyboard key below the punctuation bar closes it first.  The
     * punctuation key itself toggles: when the bar was open it only closes. */
    int punct_was_open = ui->punct_open;
    if (punct_was_open) ui->punct_open = 0;

    int in_rows = y >= ZH_Y0 && y < ZH_Y0 + 4 * ZH_YSTEP - (ZH_YSTEP - ZH_H);
    if (!in_rows) return;
    int row = (y - ZH_Y0) / ZH_YSTEP;
    int ry = ZH_Y0 + row * ZH_YSTEP;
    if (y < ry || y >= ry + ZH_H) return;
    int col = (x - ZH_X0) / ZH_XSTEP;
    int rx = ZH_X0 + col * ZH_XSTEP;
    if (col < 0 || col >= ZH_COLS || x < rx || x >= rx + ZH_W) return;

    if (ui->zh_page == 0) {
        /* right column: delete above, separator on row 1, tall 确认 on rows 2-3 */
        if (col == 4) {
            if (row == 0) {
                if (!ime_t9_backspace(s)) ev->type = IME_EVENT_BACKSPACE;
                return;
            }
            if (row == 1) {
                ime_t9_lock_current(s);
                return;
            }
            {
                char tmp[64];
                tmp[0] = 0;
                if (ime_t9_take_first(s, 0, tmp, sizeof tmp))
                    ev_add_text(ev, tmp);
                ev->type = IME_EVENT_ACTION;
                return;
            }
        }
        if (row == 3) {
            if (col == 0) { switch_to_en(ui, ev); return; }
            if (col == 1) { ime_t9_cycle_option(s); return; }
            if (col == 2 || col == 3) {
                char tmp[64];
                tmp[0] = 0;
                if (ime_t9_take_first(s, 1, tmp, sizeof tmp))
                    ev_add_text(ev, tmp);
                return;
            }
        }
        if (row == 0 && col == 0) {
            commit_text_event(ui, 0, ev);
            ui->zh_page = 1;
            return;
        }
        if (row == 0 && col == 1) {
            if (!punct_was_open) {
                ui->punct_open = 1;
                ui->punct_page = 0;
                ui->punct_half = 0;
            }
            return;
        }
        if (row == 1 && col == 0) {
            static const char * const hash[3] = { "#", "@", "¥" };
            if (now - ui->hash_t0 > 900u) ui->hash_i = 0;
            commit_text_event(ui, hash[ui->hash_i % 3], ev);
            ui->hash_i = (ui->hash_i + 1) % 3;
            ui->hash_t0 = now;
            return;
        }
        if (row == 2 && col == 0) { switch_to_en(ui, ev); return; }
        {
            static const char * const digits[3][3] = {
                { "2", "3", 0 }, { "4", "5", "6" }, { "7", "8", "9" }
            };
            if (row >= 0 && row <= 2 && col >= 1 && col <= 3) {
                char d = digits[row][col - 1] ? digits[row][col - 1][0] : 0;
                /* The top row starts with punctuation at col 1; letters 2/3 at col 2/3. */
                if (row == 0) {
                    if (col == 2) d = '2';
                    else if (col == 3) d = '3';
                    else d = 0;
                }
                if (d) ime_t9_input_digit(s, d);
            }
        }
        return;
    }

    if (ui->zh_page == 1) {
        if (col == 4) {
            if (row == 0) {
                if (!ime_t9_backspace(s)) ev->type = IME_EVENT_BACKSPACE;
                return;
            }
            if (row == 1) {
                commit_text_event(ui, 0, ev);
                ui->zh_page = 2;
                return;
            }
            {
                char tmp[64];
                tmp[0] = 0;
                if (ime_t9_take_first(s, 0, tmp, sizeof tmp))
                    ev_add_text(ev, tmp);
                ev->type = IME_EVENT_ACTION;
                return;
            }
        }
        if (row == 3 && col == 0) { switch_to_en(ui, ev); return; }
        if (row == 2 && col == 0) { switch_to_en(ui, ev); return; }
        if (row == 0 && col == 0) {
            commit_text_event(ui, 0, ev);
            ui->zh_page = 0;
            return;
        }
        if (row == 1 && col == 0) {
            static const char * const hash[3] = { "#", "@", "¥" };
            if (now - ui->hash_t0 > 900u) ui->hash_i = 0;
            commit_text_event(ui, hash[ui->hash_i % 3], ev);
            ui->hash_i = (ui->hash_i + 1) % 3;
            ui->hash_t0 = now;
            return;
        }
        if (row == 3 && col == 1) {
            static const char * const punct[3] = { ".", ",", ":" };
            if (now - ui->ascii_punct_t0 > 900u) ui->ascii_punct_i = 0;
            commit_text_event(ui, punct[ui->ascii_punct_i % 3], ev);
            ui->ascii_punct_i = (ui->ascii_punct_i + 1) % 3;
            ui->ascii_punct_t0 = now;
            return;
        }
        if (row == 3 && col == 2) { commit_text_event(ui, "0", ev); return; }
        if (row == 3 && col == 3) { commit_text_event(ui, " ", ev); return; }
        if (row >= 0 && row <= 2 && col >= 1 && col <= 3) {
            static const char * const nums[3][3] = {
                { "1", "2", "3" }, { "4", "5", "6" }, { "7", "8", "9" }
            };
            commit_text_event(ui, nums[row][col - 1], ev);
        }
        return;
    }

    /* symbols page */
    if (col == 4) {
        if (row == 0) {
            if (!ime_t9_backspace(s)) ev->type = IME_EVENT_BACKSPACE;
            return;
        }
        if (row >= 1) {
            char tmp[64];
            tmp[0] = 0;
            if (ime_t9_take_first(s, 0, tmp, sizeof tmp))
                ev_add_text(ev, tmp);
            ev->type = IME_EVENT_ACTION;
            return;
        }
        return;
    }
    if (row == 0 && col == 0) {
        commit_text_event(ui, 0, ev);
        ui->zh_page = 1;
        return;
    }
    if (row == 3 && col == 0) { switch_to_en(ui, ev); return; }
    {
        const char *key = k_more_keys[row][col];
        if (key && *key) {
            if (col == 3 && row == 3) commit_text_event(ui, " ", ev);
            else commit_text_event(ui, key, ev);
        }
    }
}

static void en_emit_key(ime_event_t *ev, char ch)
{
    ev->type = IME_EVENT_KEY;
    ev->key = (unsigned char)ch;
}

static void q_emit_char(ime_event_t *ev, char ch, int pinyin)
{
    if (pinyin) {
        char one[2] = { ch, 0 };
        ev_add_text(ev, one);
    } else {
        en_emit_key(ev, ch);
    }
}

static void q_emit_letter(ime_ui_t *ui, ime_event_t *ev, char ch, int pinyin)
{
    if (pinyin) {
        if (ui->q_shift) {
            char tmp[64];
            tmp[0] = 0;
            if (ime_py26_composing(&ui->py26))
                ime_py26_take_first(&ui->py26, 0, tmp, sizeof tmp);
            if (tmp[0]) ev_add_text(ev, tmp);
            char upper = (char)(ch - 'a' + 'A');
            char one[2] = { upper, 0 };
            ev_add_text(ev, one);
            ui->q_shift = 0;
            return;
        }
        ime_py26_input_letter(&ui->py26, ch);
        return;
    }
    if (ui->q_shift && ch >= 'a' && ch <= 'z')
        ch = (char)(ch - 'a' + 'A');
    ui->q_shift = 0;
    en_emit_key(ev, ch);
}

static int q_commit_py26(ime_ui_t *ui, ime_event_t *ev)
{
    char tmp[64];
    tmp[0] = 0;
    if (ime_py26_composing(&ui->py26))
        ime_py26_take_first(&ui->py26, 0, tmp, sizeof tmp);
    if (tmp[0]) ev_add_text(ev, tmp);
    return tmp[0] != 0;
}

static void tap_qwerty(ime_ui_t *ui, int x, int y, ime_event_t *ev, int pinyin)
{
    if (y < EN_Y0) return;
    int row = (y - EN_Y0) / EN_YSTEP;
    if (row < 0 || row > 3) return;
    int ry = EN_Y0 + row * EN_YSTEP;
    if (y < ry || y >= ry + EN_KEY_H) return;

    if (row == 3) {
        if (x >= EN_BOTTOM_X && x < EN_BOTTOM_X + EN_BOTTOM_W) {
            if (pinyin && ui->q_page == 0) q_commit_py26(ui, ev);
            ui->q_page = ui->q_page == 0 ? 1 : 0;
            ui->q_shift = 0;
            return;
        }
        if (x >= EN_GLOBE_X && x < EN_GLOBE_X + EN_GLOBE_W) {
            if (pinyin) switch_to_en(ui, ev);
            else switch_to_zh(ui, ev);
            return;
        }
        if (x >= EN_SPACE_X && x < EN_SPACE_X + EN_SPACE_W) {
            if (pinyin) {
                q_commit_py26(ui, ev);
                ev_add_text(ev, " ");
            } else {
                en_emit_key(ev, ' ');
            }
            return;
        }
        if (x >= EN_ACTION_X && x < EN_ACTION_X + EN_ACTION_W) {
            if (pinyin) {
                q_commit_py26(ui, ev);
                ev->type = IME_EVENT_ACTION;
            } else {
                ev->type = IME_EVENT_KEY;
                ev->key = IME_KEY_ACTION;
            }
        }
        return;
    }

    if (ui->q_page == 0) {
        if (row == 0 || row == 1) {
            const char *keys = row == 0 ? "qwertyuiop" : "asdfghjkl";
            int x0 = row == 0 ? EN_X0 : EN_X2;
            int len = (int)strlen(keys);
            for (int c = 0; c < len; c++) {
                int kx = x0 + c * EN_KEY_STEP;
                if (x >= kx && x < kx + EN_KEY_W) {
                    q_emit_letter(ui, ev, keys[c], pinyin);
                    return;
                }
            }
            return;
        }
        if (x >= EN_SHIFT_X && x < EN_SHIFT_X + EN_SHIFT_W) {
            ui->q_shift = !ui->q_shift;
            return;
        }
        if (x >= EN_BACK_X && x < EN_BACK_X + EN_BACK_W) {
            if (pinyin && ime_py26_composing(&ui->py26)) {
                ime_py26_backspace(&ui->py26);
                return;
            }
            if (pinyin) {
                ev->type = IME_EVENT_BACKSPACE;
            } else {
                ev->type = IME_EVENT_KEY;
                ev->key = IME_KEY_BACKSPACE;
            }
            return;
        }
        const char *keys = "zxcvbnm";
        for (int c = 0; c < 7; c++) {
            int kx = EN_ROW3_X + c * EN_KEY_STEP;
            if (x >= kx && x < kx + EN_KEY_W) {
                q_emit_letter(ui, ev, keys[c], pinyin);
                return;
            }
        }
        return;
    }

    const char *row0 = ui->q_page == 1 ? "1234567890" : "[]{}#%^*+=";
    const char *row1 = ui->q_page == 1 ? "-/:;()$&@\"" : "_\\|~<>$&@\"";
    if (row == 0 || row == 1) {
        const char *keys = row == 0 ? row0 : row1;
        int len = (int)strlen(keys);
        for (int c = 0; c < len; c++) {
            int kx = EN_X0 + c * EN_KEY_STEP;
            if (x >= kx && x < kx + EN_KEY_W) {
                q_emit_char(ev, keys[c], pinyin);
                return;
            }
        }
        return;
    }
    if (x >= EN_SHIFT_X && x < EN_SHIFT_X + EN_SHIFT_W) {
        ui->q_page = ui->q_page == 1 ? 2 : 1;
        ui->q_shift = 0;
        return;
    }
    if (x >= EN_BACK_X && x < EN_BACK_X + EN_BACK_W) {
        ev->type = IME_EVENT_KEY;
        ev->key = IME_KEY_BACKSPACE;
        return;
    }
    static const char punct[] = ".,?!'";
    for (int c = 0; c < 5; c++) {
        int kx = EN_SYMBOL_X + c * EN_SYMBOL_STEP;
        if (x >= kx && x < kx + EN_SYMBOL_W) {
            q_emit_char(ev, punct[c], pinyin);
            return;
        }
    }
}

void ime_ui_tap_en(ime_ui_t *ui, int x, int y, uint32_t now, ime_event_t *ev)
{
    (void)now;
    ev_clear(ev);
    tap_qwerty(ui, x, y, ev, 0);
}

static void tap_zh26(ime_ui_t *ui, int x, int y, ime_event_t *ev)
{
    if (y < IME_PANEL_Y) return;
    if (ui->q_page == 0 && y >= PY26_CAND_Y && y < PY26_CAND_Y + PY26_CAND_H) {
        ime_py26_state_t *s = &ui->py26;
        if (s->cand_count > 0) {
            int start = (int)s->page * IME_PY26_PAGE_SIZE;
            for (int i = 0; i < IME_PY26_PAGE_SIZE; i++) {
                int kx = PY26_CAND_X0 + i * PY26_CAND_STEP;
                if (x >= kx && x < kx + PY26_CAND_W) {
                    int idx = start + i;
                    if (idx < s->cand_count) {
                        char tmp[IME_T9_CAND_BYTES];
                        if (ime_py26_take_candidate(s, idx, tmp, sizeof tmp))
                            ev_add_text(ev, tmp);
                    }
                    return;
                }
            }
            if (x >= 214 && ime_py26_page_count(s) > 1)
                ime_py26_next_page(s);
        }
        return;
    }
    tap_qwerty(ui, x, y, ev, 1);
}
