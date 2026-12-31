/*
 * imepad — standalone demo host for the reusable NanoApps IME module.
 *
 * It only owns a text buffer and a small input card; the actual 9-key Chinese
 * engine / drawing / hit-testing lives in ../biliaac/ime_core.c + ime_ui.c.
 * This is the same module BiliMusic uses, so both apps exercise the same
 * dictionary index and touch layout.
 */
#include <string.h>
#include <stdint.h>
#include "hb_sdk.h"
#include "hb_raw_surface.h"
#include "../biliaac/rn_platform.h"
#include "../biliaac/biligfx.h"
#include "../biliaac/ime_ui.h"

#define TEXT_MAX 256
#define VIEW_LINES 6
#define LINE_CAP 80
#define TEST_MARKER "/Data/IMELab/.selftest"
#define TEST_LOG    "/Data/IMELab/selftest.log"
#define ZH_X0_DEMO 4

static const bili_palette_t P = {
    "IME Demo", 0x000000, 0x000000, 0x1c1c1e, 0x3a3a3c, 0xf2f2f7, 0x8e8e93,
    0x0a84ff, 0xffffff, 0x000000, 0x000000, 0xf2f2f7, 0x8e8e93,
    0x1c1c1e, 0xf2f2f7, 0x8e8e93, 0x000000, 0
};

static ime_ui_t s_ui;
static char s_text[TEXT_MAX + 1];
static int s_dirty = 1;
static int s_prev_down;
static int s_press_x, s_press_y, s_moved;
static int s_test_active, s_test_step, s_test_shot_pending;
static uint32_t s_test_wait_until;
static char s_test_first484[16], s_test_py484[16], s_test_first64426[16];
static int s_test_c484, s_test_c64426;
static int s_test_shift_ok, s_test_page123_ok, s_test_symbols_ok, s_test_abc_ok;
static int s_test_zh26_ok, s_test_zh26_commit_ok;

static void demo_clear(void)
{
    s_text[0] = 0;
    ime_ui_reset_composition(&s_ui);
    s_dirty = 1;
}

static void demo_append_utf8(const char *s)
{
    if (!s || !*s) return;
    int n = (int)strlen(s_text);
    int a = (int)strlen(s);
    if (n + a > TEXT_MAX) a = TEXT_MAX - n;
    if (a <= 0) return;
    memcpy(s_text + n, s, (size_t)a);
    s_text[n + a] = 0;
    s_dirty = 1;
}

static void demo_backspace(void)
{
    int n = (int)strlen(s_text);
    if (n <= 0) return;
    int k = n - 1;
    while (k > 0 && ((unsigned char)s_text[k] & 0xC0) == 0x80) k--;
    s_text[k] = 0;
    s_dirty = 1;
}

static void demo_key(int key)
{
    if (key == IME_KEY_BACKSPACE) { demo_backspace(); return; }
    if (key == IME_KEY_CLEAR) { demo_clear(); return; }
    if (key == IME_KEY_ACTION) { demo_append_utf8("\n"); return; }
    if (key >= 32 && key < 127) {
        char one[2] = { (char)key, 0 };
        demo_append_utf8(one);
    }
}

static void demo_event(const ime_event_t *ev)
{
    if (ev->type == IME_EVENT_TEXT || ev->type == IME_EVENT_ACTION ||
        ev->type == IME_EVENT_LANG) {
        if (ev->text[0]) demo_append_utf8(ev->text);
    }
    if (ev->type == IME_EVENT_BACKSPACE) demo_backspace();
    if (ev->type == IME_EVENT_KEY) demo_key(ev->key);
    if (ev->type == IME_EVENT_ACTION) demo_append_utf8("\n");
    s_dirty = 1;
}

/* Wrap UTF-8 text into at most 6 visible lines, preserving the newest lines. */
static int wrap_text(const char *text, char out[VIEW_LINES][LINE_CAP], int maxw)
{
    char ring[VIEW_LINES][LINE_CAP];
    char cur[LINE_CAP];
    int curlen = 0, total = 0;
    const char *p = text;
    cur[0] = 0;
    while (*p) {
        unsigned char c = (unsigned char)*p;
        int nb = (c & 0x80) == 0 ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
        if (nb > 1) {
            for (int i = 0; i < nb; i++) if (!p[i]) { nb = i; break; }
            if (nb < 1) nb = 1;
        }
        if (nb == 1 && c == '\n') {
            if (curlen > 0) {
                gf_copy(ring[total % VIEW_LINES], LINE_CAP, cur);
                total++;
                curlen = 0; cur[0] = 0;
            }
            p++;
            continue;
        }
        char one[8];
        if (nb > 1) {
            for (int i = 0; i < nb; i++) one[i] = p[i];
            one[nb] = 0;
        } else {
            one[0] = (char)c;
            one[1] = 0;
        }
        if (curlen + nb >= LINE_CAP - 1) {
            gf_copy(ring[total % VIEW_LINES], LINE_CAP, cur);
            total++;
            curlen = 0; cur[0] = 0;
        }
        char tmp[LINE_CAP];
        memcpy(tmp, cur, (size_t)curlen);
        memcpy(tmp + curlen, one, (size_t)nb);
        tmp[curlen + nb] = 0;
        int w = 0;
        rn_text_measure(tmp, RN_FONT_SM, false, &w, 0);
        if (w > maxw && curlen > 0) {
            while (curlen > 0 && cur[curlen - 1] == ' ') cur[--curlen] = 0;
            gf_copy(ring[total % VIEW_LINES], LINE_CAP, cur);
            total++;
            curlen = 0; cur[0] = 0;
        }
        memcpy(cur + curlen, one, (size_t)nb);
        curlen += nb;
        cur[curlen] = 0;
        p += nb;
    }
    if (curlen > 0) {
        while (curlen > 0 && cur[curlen - 1] == ' ') cur[--curlen] = 0;
        gf_copy(ring[total % VIEW_LINES], LINE_CAP, cur);
        total++;
    }
    int n = total < VIEW_LINES ? total : VIEW_LINES;
    for (int i = 0; i < n; i++)
        gf_copy(out[i], LINE_CAP, ring[(total - n + i) % VIEW_LINES]);
    return n;
}

static void draw_demo(uint32_t *fb)
{
    int zh = (ime_ui_mode(&s_ui) == IME_MODE_ZH);
    int layout26 = ime_ui_zh_layout(&s_ui) == IME_ZH_LAYOUT_26;
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, P.bg);
    gf_text(fb, 16, 12, 146, zh ? (layout26 ? "26键拼音" : "九键中文") : "英文键盘",
            RN_FONT_XL, P.ink, false);
    if (zh) {
        gf_rrect(fb, 102, 12, 62, 24, 12, P.card, 1, P.border);
        gf_text_mid(fb, 102, 12, 62, 24, layout26 ? "切九键" : "切26键",
                    RN_FONT_XS, P.ink);
    }
    gf_rrect(fb, 174, 10, 56, 28, 14, P.card, 1, P.border);
    gf_text_mid(fb, 174, 10, 56, 28, "清空", RN_FONT_XS, P.ink);

    gf_rrect(fb, 10, 54, 220, 150, 12, P.card, 1, P.border);
    char pv[40];
    pv[0] = 0;
    if (zh) ime_ui_preview(&s_ui, pv, sizeof pv);
    if (!s_text[0] && !pv[0]) {
        gf_text(fb, 20, 66, 196, layout26 ? "点下方全键盘输入拼音…" : "点下方九键输入中文…",
                RN_FONT_SM, P.muted, false);
    } else {
        char display[TEXT_MAX + 56];
        gf_copy(display, sizeof display, s_text);
        if (zh && pv[0]) gf_append(display, sizeof display, pv);
        gf_append(display, sizeof display, "|");
        char lines[VIEW_LINES][LINE_CAP];
        int nl = wrap_text(display, lines, 196);
        int show = nl < VIEW_LINES ? nl : VIEW_LINES;
        for (int i = 0; i < show; i++) {
            int y = 196 - (show - i) * 18;
            gf_text(fb, 20, y, 200, lines[nl - show + i], RN_FONT_SM, P.ink, false);
        }
        if (zh && pv[0]) {
            gf_rrect(fb, 178, 58, 44, 16, 8, P.card, 1, 0x30d158);
            gf_text_mid(fb, 178, 58, 44, 16, "拼音", RN_FONT_XS, 0x30d158);
        }
    }
    if (!zh) {
        gf_text_mid(fb, 16, 222, 208, 18,
                    "点底部地球键切换中 / 英文", RN_FONT_XS, P.muted);
        ime_ui_draw_en(&s_ui, fb, 0);
    } else {
        ime_ui_draw_zh(&s_ui, fb, 0);
    }
}

static void demo_tap(int x, int y, uint32_t now)
{
    if (y < 48 && x >= 168) {
        demo_clear();
        return;
    }
    if (ime_ui_mode(&s_ui) == IME_MODE_ZH && y < 48 && x >= 100 && x < 168) {
        ime_ui_set_zh_layout(&s_ui, ime_ui_zh_layout(&s_ui) == IME_ZH_LAYOUT_26
                                      ? IME_ZH_LAYOUT_9 : IME_ZH_LAYOUT_26);
        s_dirty = 1;
        return;
    }
    if (ime_ui_mode(&s_ui) == IME_MODE_ZH) {
        if (y < IME_PANEL_Y) return;
        ime_event_t ev;
        ime_ui_tap_zh(&s_ui, x, y, now, &ev);
        demo_event(&ev);
    } else {
        if (y < 256) return;
        ime_event_t ev;
        ime_ui_tap_en(&s_ui, x, y, now, &ev);
        demo_event(&ev);
    }
    s_dirty = 1;
}

static void test_digit(int d, uint32_t now)
{
    int row, col;
    if (d == 2) { row = 0; col = 2; }
    else if (d == 3) { row = 0; col = 3; }
    else if (d >= 4 && d <= 6) { row = 1; col = d - 3; }
    else if (d >= 7 && d <= 9) { row = 2; col = d - 6; }
    else return;
    demo_tap(ZH_X0_DEMO + col * 47 + 22, 260 + row * 43 + 20, now);
}

static void test_capture_first484(void)
{
    s_test_c484 = s_ui.t9.cand_count;
    if (s_test_c484 > 0) {
        gf_copy(s_test_first484, sizeof s_test_first484, s_ui.t9.cands[0]);
        gf_copy(s_test_py484, sizeof s_test_py484, s_ui.t9.cand_py[0]);
    }
}

static void test_finish(void)
{
    char log[320];
    log[0] = 0;
    int ok = strcmp(s_test_first484, "会") == 0 &&
             strcmp(s_test_py484, "hui") == 0 &&
             strcmp(s_test_first64426, "你好") == 0 &&
             strcmp(s_text, "你好asmr") == 0 &&
             ime_ui_mode(&s_ui) == IME_MODE_ZH &&
             s_test_shift_ok && s_test_page123_ok &&
             s_test_symbols_ok && s_test_abc_ok &&
             s_test_zh26_ok && s_test_zh26_commit_ok;
    gf_append(log, sizeof log, "IME_TEST ok=");
    gf_append_u32(log, sizeof log, (uint32_t)ok);
    gf_append(log, sizeof log, " entries=");
    gf_append_u32(log, sizeof log, (uint32_t)ime_t9_index_entries());
    gf_append(log, sizeof log, " wbytes=");
    gf_append_u32(log, sizeof log, (uint32_t)ime_t9_index_word_bytes());
    gf_append(log, sizeof log, " idx_ms=");
    gf_append_u32(log, sizeof log, (uint32_t)ime_t9_index_build_ms());
    gf_append(log, sizeof log, " c484=");
    gf_append_u32(log, sizeof log, (uint32_t)s_test_c484);
    gf_append(log, sizeof log, " first484=");
    gf_append(log, sizeof log, s_test_first484);
    gf_append(log, sizeof log, " py484=");
    gf_append(log, sizeof log, s_test_py484);
    gf_append(log, sizeof log, " c64426=");
    gf_append_u32(log, sizeof log, (uint32_t)s_test_c64426);
    gf_append(log, sizeof log, " first64426=");
    gf_append(log, sizeof log, s_test_first64426);
    gf_append(log, sizeof log, " final=");
    for (const char *p = s_text; *p && *p != '\n'; p++)
        gf_append(log, sizeof log, (char[2]){ *p, 0 });
    gf_append(log, sizeof log, " shift=");
    gf_append_u32(log, sizeof log, (uint32_t)s_test_shift_ok);
    gf_append(log, sizeof log, " p123=");
    gf_append_u32(log, sizeof log, (uint32_t)s_test_page123_ok);
    gf_append(log, sizeof log, " sym=");
    gf_append_u32(log, sizeof log, (uint32_t)s_test_symbols_ok);
    gf_append(log, sizeof log, " abc=");
    gf_append_u32(log, sizeof log, (uint32_t)s_test_abc_ok);
    gf_append(log, sizeof log, " z26=");
    gf_append_u32(log, sizeof log, (uint32_t)s_test_zh26_ok);
    gf_append(log, sizeof log, " z26c=");
    gf_append_u32(log, sizeof log, (uint32_t)s_test_zh26_commit_ok);
    gf_append(log, sizeof log, "\n");
    hb_fs_write(TEST_LOG, log, (uint32_t)strlen(log));
    hb_fs_remove(TEST_MARKER);
    s_test_active = 0;
    s_dirty = 1;
}

static void test_frame(uint32_t now)
{
    if (s_test_shot_pending) {
        hb_screenshot_take();
        s_test_shot_pending = 0;
        s_test_step++;
        s_test_wait_until = now + 450u;
        return;
    }
    if (now < s_test_wait_until) return;
    switch (s_test_step) {
        case 0:
            s_test_shot_pending = 1;
            break;
        case 1:
            test_digit(4, now); test_digit(8, now); test_digit(4, now);
            test_capture_first484();
            s_test_shot_pending = 1;
            break;
        case 2:
            demo_tap(20, 246, now);
            s_test_shot_pending = 1;
            break;
        case 3:
            demo_clear();
            test_digit(6, now); test_digit(4, now); test_digit(4, now);
            test_digit(2, now); test_digit(6, now);
            s_test_c64426 = s_ui.t9.cand_count;
            if (s_test_c64426 > 0)
                gf_copy(s_test_first64426, sizeof s_test_first64426, s_ui.t9.cands[0]);
            s_test_shot_pending = 1;
            break;
        case 4:
            demo_tap(20, 246, now);
            s_test_shot_pending = 1;
            break;
        case 5:
            demo_tap(26, 409, now);
            s_test_shot_pending = 1;
            break;
        case 6:
            demo_tap(28, 320, now); demo_tap(51, 320, now);
            demo_tap(188, 362, now); demo_tap(85, 278, now);
            s_test_shot_pending = 1;
            break;
        case 7:
            demo_tap(23, 362, now); demo_tap(28, 320, now);
            s_test_shift_ok = strcmp(s_text, "你好asmrA") == 0;
            s_test_shot_pending = 1;
            break;
        case 8:
            demo_tap(217, 362, now);
            demo_tap(23, 404, now);
            s_test_page123_ok = s_ui.q_page == 1;
            s_test_shot_pending = 1;
            break;
        case 9:
            demo_tap(16, 278, now); demo_tap(200, 320, now);
            s_test_symbols_ok = strcmp(s_text, "你好asmr1@") == 0;
            s_test_shot_pending = 1;
            break;
        case 10:
            demo_tap(217, 362, now); demo_tap(217, 362, now);
            demo_tap(23, 404, now);
            s_test_abc_ok = s_ui.q_page == 0;
            demo_tap(56, 404, now);
            s_test_shot_pending = 1;
            break;
        case 11:
            ime_ui_set_zh_layout(&s_ui, IME_ZH_LAYOUT_26);
            demo_tap(165, 362, now); /* n */
            demo_tap(176, 278, now); /* i */
            demo_tap(142, 320, now); /* h */
            demo_tap(28, 320, now);  /* a */
            demo_tap(199, 278, now); /* o */
            {
                char pv[40];
                ime_ui_preview(&s_ui, pv, sizeof pv);
                s_test_zh26_ok = strcmp(pv, "nihao") == 0 &&
                                 s_ui.py26.cand_count > 0 &&
                                 strcmp(s_ui.py26.cands[0], "你好") == 0 &&
                                 strcmp(s_text, "你好asmr") == 0;
            }
            s_test_shot_pending = 1;
            break;
        case 12:
            /* Let the 26-key candidate screen reach the captured frame. */
            s_test_shot_pending = 1;
            break;
        case 13:
            demo_tap(20, 237, now); /* first 26-key candidate: 你好 */
            s_test_zh26_commit_ok = strcmp(s_text, "你好asmr你好") == 0;
            demo_tap(217, 362, now);
            demo_tap(217, 362, now);
            ime_ui_set_zh_layout(&s_ui, IME_ZH_LAYOUT_9);
            test_finish();
            break;
        default:
            s_test_active = 0;
            break;
    }
}

void hb_raw_init(int w, int h)
{
    (void)w; (void)h;
    rn_text_init();
    s_text[0] = 0;
    s_prev_down = 0;
    s_moved = 0;
    s_dirty = 1;
    hb_fs_mkdir("/Data/IMELab");
    s_test_active = hb_fs_exists(TEST_MARKER) ? 1 : 0;
    s_test_step = 0;
    s_test_shot_pending = 0;
    s_test_wait_until = 0;
    s_test_shift_ok = s_test_page123_ok = s_test_symbols_ok = s_test_abc_ok = 0;
    s_test_zh26_ok = s_test_zh26_commit_ok = 0;
    ime_ui_init(&s_ui, IME_MODE_ZH);
    ime_ui_set_action_label(&s_ui, "确认");
}

void hb_raw_frame(const hb_spoint_t *t)
{
    uint32_t now = hb_time_uptime_ms();
    if (s_test_active) test_frame(now);
    int x = t ? t->x : 0, y = t ? t->y : 0;
    int down = t ? t->down : 0;
    if (down && !s_prev_down) {
        s_press_x = x; s_press_y = y; s_moved = 0;
    } else if (down && s_prev_down) {
        int dx = x - s_press_x, dy = y - s_press_y;
        int md = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
        if (md > s_moved) s_moved = md;
    } else if (!down && s_prev_down) {
        if (s_moved <= 10) demo_tap(s_press_x, s_press_y, now);
    }
    s_prev_down = down;
    if (s_dirty) {
        draw_demo(rn_fb());
        s_dirty = 0;
    }
}
