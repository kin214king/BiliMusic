/*
 * biligfx.h — BiliMusic raw-surface drawing helpers (240x432 XRGB8888).
 *
 * Theme tokens and the palette set are taken from Folio 7 (rn_themes.h), so
 * BiliMusic follows the same four curated themes x day/night looks:
 *   0 墨水极简 / 墨水暗夜, 1 暖纸金 / 暖纸夜, 2 iOS 6 / iOS 6夜, 3 午夜石板 / 午夜暗.
 * With thanks to Folio 7 / Reader Next (wxhwxhwxh2002/nano7-reader).
 * No LVGL and no bundled bitmap fonts: all text goes through rn_text_* with
 * bold=false.  The only 565 helper needed here is the RGB565 -> XRGB expansion.
 */
#ifndef BILIGFX_H
#define BILIGFX_H

#include "rn_platform.h"

typedef struct {
    const char *name;
    uint32_t bg;
    uint32_t paper;
    uint32_t card;
    uint32_t border;
    uint32_t ink;
    uint32_t muted;
    uint32_t accent;
    uint32_t accent_ink;
    uint32_t header_top;
    uint32_t header_bot;
    uint32_t header_ink;
    uint32_t header_muted;
    uint32_t hud_bg;
    uint32_t hud_ink;
    uint32_t hud_muted;
    uint32_t manga_bg;
    uint8_t  skeuo_header;
} bili_palette_t;

/* Same curated looks as Folio 7's k_rn_palettes[4][2]. */
static const bili_palette_t k_bili_palettes[4][2] = {
    {
        { "墨水极简", 0xF7F7F4, 0xF7F7F4, 0xFFFFFF, 0xE2E2DC, 0x141414, 0x767670,
          0xFB7299, 0xFFFFFF, 0xF7F7F4, 0xF7F7F4, 0x141414, 0x767670,
          0xF4F4F0, 0x141414, 0x6E6E68, 0x101012, 0 },
        { "墨水暗夜", 0x0E0E10, 0x0E0E10, 0x18181B, 0x2A2A30, 0xDCDCD7, 0x808088,
          0xFB7299, 0xFFFFFF, 0x0E0E10, 0x0E0E10, 0xDCDCD7, 0x808088,
          0x18181C, 0xE2E2DD, 0x888890, 0x060608, 0 }
    },
    {
        { "暖纸金",   0xFAF6EE, 0xFAF6EE, 0xF1EAE0, 0xE4DACA, 0x1E1B18, 0x7E7568,
          0xB87333, 0xFFFFFF, 0xFAF6EE, 0xFAF6EE, 0x1E1B18, 0x7E7568,
          0xF6EFE4, 0x1E1B18, 0x786E60, 0x121110, 0 },
        { "暖纸夜",   0x151311, 0x151311, 0x201D1A, 0x302B26, 0xE2DACF, 0x8E8579,
          0xD49553, 0x151311, 0x151311, 0x151311, 0xE2DACF, 0x8E8579,
          0x201D1A, 0xE6DED4, 0x948A7E, 0x080808, 0 }
    },
    {
        { "iOS 6",    0xF4F1EA, 0xF8F4EC, 0xFFFFFF, 0xD5CFC3, 0x1C1C1E, 0x6E6B64,
          0x2D6CDF, 0xFFFFFF, 0x3F4856, 0x22272F, 0xF5F7FA, 0xAAB4C5,
          0x262B34, 0xF5F7FA, 0xA4AEBF, 0x101216, 1 },
        { "iOS 6夜",  0x181A1F, 0x181A1F, 0x22262E, 0x343A46, 0xE5E7EB, 0x939AA8,
          0x5A94F8, 0xFFFFFF, 0x2A303B, 0x171A20, 0xF0F3F8, 0x8C96A8,
          0x1C2028, 0xF0F3F8, 0x909AAC, 0x08090C, 1 }
    },
    {
        { "午夜石板", 0xF3F5F9, 0xF7F8FB, 0xFFFFFF, 0xDFE5F0, 0x171C26, 0x697489,
          0x4A72E8, 0xFFFFFF, 0xF3F5F9, 0xF3F5F9, 0x171C26, 0x697489,
          0xFFFFFF, 0x171C26, 0x697489, 0x090B10, 0 },
        { "午夜暗",   0x111520, 0x111520, 0x1A2030, 0x283147, 0xE6ECF8, 0x8592AD,
          0x6893FF, 0x0C111C, 0x111520, 0x111520, 0xE6ECF8, 0x8592AD,
          0x181E2D, 0xE8EEF8, 0x8B98B3, 0x06080D, 0 }
    }
};

static inline uint32_t gf_rgb565_to_xrgb(uint16_t c)
{
    uint32_t r = (c >> 11) & 31u, g = (c >> 5) & 63u, b = c & 31u;
    r = (r << 3) | (r >> 2);
    g = (g << 2) | (g >> 4);
    b = (b << 3) | (b >> 2);
    return 0xff000000u | (r << 16) | (g << 8) | b;
}

static inline uint32_t gf_lerp(uint32_t a, uint32_t b, int num, int den)
{
    if (den <= 0 || num <= 0) return a;
    if (num >= den) return b;
    int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    int br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    int r = ar + ((br - ar) * num) / den;
    int g = ag + ((bg - ag) * num) / den;
    int bl = ab + ((bb - ab) * num) / den;
    if (r < 0) r = 0; if (r > 255) r = 255;
    if (g < 0) g = 0; if (g > 255) g = 255;
    if (bl < 0) bl = 0; if (bl > 255) bl = 255;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

/* Percentage blend helper: gf_mix(a, b, 25) = 25% a, 75% b. */
static inline uint32_t gf_mix(uint32_t a, uint32_t b, int pct)
{
    return gf_lerp(a, b, pct, 100);
}

static inline void gf_px(uint32_t *fb, int x, int y, uint32_t rgb)
{
    if ((unsigned)x < RN_SCREEN_W && (unsigned)y < RN_SCREEN_H)
        fb[y * RN_SCREEN_W + x] = 0xff000000u | rgb;
}

static inline void gf_px_alpha(uint32_t *fb, int x, int y, uint32_t rgb, uint32_t a)
{
    if ((unsigned)x >= RN_SCREEN_W || (unsigned)y >= RN_SCREEN_H || a == 0) return;
    if (a >= 252u) { fb[y * RN_SCREEN_W + x] = 0xff000000u | rgb; return; }
    uint32_t bg = fb[y * RN_SCREEN_W + x];
    uint32_t ia = 255u - a;
    uint32_t r = (((rgb >> 16) & 255u) * a + ((bg >> 16) & 255u) * ia + 128u) >> 8;
    uint32_t g = (((rgb >>  8) & 255u) * a + ((bg >>  8) & 255u) * ia + 128u) >> 8;
    uint32_t b = (( rgb        & 255u) * a + ( bg        & 255u) * ia + 128u) >> 8;
    fb[y * RN_SCREEN_W + x] = 0xff000000u | (r << 16) | (g << 8) | b;
}

static void gf_rect(uint32_t *fb, int x, int y, int w, int h, uint32_t rgb)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > RN_SCREEN_W) w = RN_SCREEN_W - x;
    if (y + h > RN_SCREEN_H) h = RN_SCREEN_H - y;
    if (w <= 0 || h <= 0) return;
    uint32_t px = 0xff000000u | rgb;
    for (int yy = y; yy < y + h; yy++) {
        uint32_t *row = fb + yy * RN_SCREEN_W + x;
        for (int xx = 0; xx < w; xx++) row[xx] = px;
    }
}

static void gf_rect_alpha(uint32_t *fb, int x, int y, int w, int h, uint32_t rgb, uint32_t a)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > RN_SCREEN_W) w = RN_SCREEN_W - x;
    if (y + h > RN_SCREEN_H) h = RN_SCREEN_H - y;
    if (w <= 0 || h <= 0) return;
    if (a >= 252u) { gf_rect(fb, x, y, w, h, rgb); return; }
    for (int yy = y; yy < y + h; yy++)
        for (int xx = x; xx < x + w; xx++)
            gf_px_alpha(fb, xx, yy, rgb, a);
}

static void gf_vgrad(uint32_t *fb, int x, int y, int w, int h, uint32_t top, uint32_t bot)
{
    if (h <= 0 || w <= 0) return;
    for (int i = 0; i < h; i++) {
        uint32_t c = gf_lerp(top, bot, i, h > 1 ? h - 1 : 1);
        gf_rect(fb, x, y + i, w, 1, c);
    }
}

static void gf_rounded_fill(uint32_t *fb, int x, int y, int w, int h, int r, uint32_t rgb)
{
    if (w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    gf_rect(fb, x + r, y, w - 2 * r, h, rgb);
    gf_rect(fb, x, y + r, r, h - 2 * r, rgb);
    gf_rect(fb, x + w - r, y + r, r, h - 2 * r, rgb);
    const int radius_sq = (r * 8) * (r * 8);
    for (int dy = 0; dy < r; dy++) {
        for (int dx = 0; dx < r; dx++) {
            int sx = dx * 8 + 1, sy = dy * 8 + 1;
            if (sx * sx + sy * sy >= radius_sq) continue;
            uint32_t alpha = 255;
            if ((sx + 6) * (sx + 6) + (sy + 6) * (sy + 6) > radius_sq) {
                unsigned hits = 0;
                for (int v = sy; v < sy + 8; v += 2)
                    for (int u = sx; u < sx + 8; u += 2)
                        hits += u * u + v * v <= radius_sq;
                alpha = hits * 16u;
            }
            int left = x + r - 1 - dx, right = x + w - r + dx;
            int top = y + r - 1 - dy, bottom = y + h - r + dy;
            gf_px_alpha(fb, left, top, rgb, alpha);
            gf_px_alpha(fb, right, top, rgb, alpha);
            gf_px_alpha(fb, left, bottom, rgb, alpha);
            gf_px_alpha(fb, right, bottom, rgb, alpha);
        }
    }
}

static void gf_rrect(uint32_t *fb, int x, int y, int w, int h, int r, uint32_t fill,
                     int has_border, uint32_t border)
{
    if (has_border) {
        if (r * 2 > w) r = w / 2;
        if (r * 2 > h) r = h / 2;
        gf_rounded_fill(fb, x, y, w, h, r, border);
        gf_rounded_fill(fb, x + 1, y + 1, w - 2, h - 2, r > 0 ? r - 1 : 0, fill);
    } else {
        gf_rounded_fill(fb, x, y, w, h, r, fill);
    }
}

/* Semi-transparent rounded rectangle (used for pills over cover art). */
static void gf_rrect_alpha(uint32_t *fb, int x, int y, int w, int h, int r,
                           uint32_t rgb, uint32_t a)
{
    if (w <= 0 || h <= 0 || a == 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    gf_rect_alpha(fb, x + r, y, w - 2 * r, h, rgb, a);
    gf_rect_alpha(fb, x, y + r, r, h - 2 * r, rgb, a);
    gf_rect_alpha(fb, x + w - r, y + r, r, h - 2 * r, rgb, a);
    const int radius_sq = (r * 8) * (r * 8);
    for (int dy = 0; dy < r; dy++) {
        for (int dx = 0; dx < r; dx++) {
            int sx = dx * 8 + 1, sy = dy * 8 + 1;
            if (sx * sx + sy * sy >= radius_sq) continue;
            uint32_t alpha = 255;
            if ((sx + 6) * (sx + 6) + (sy + 6) * (sy + 6) > radius_sq) {
                unsigned hits = 0;
                for (int v = sy; v < sy + 8; v += 2)
                    for (int u = sx; u < sx + 8; u += 2)
                        hits += u * u + v * v <= radius_sq;
                alpha = hits * 16u;
            }
            uint32_t aa = (alpha * a + 127u) / 255u;
            int left = x + r - 1 - dx, right = x + w - r + dx;
            int top = y + r - 1 - dy, bottom = y + h - r + dy;
            gf_px_alpha(fb, left, top, rgb, aa);
            gf_px_alpha(fb, right, top, rgb, aa);
            gf_px_alpha(fb, left, bottom, rgb, aa);
            gf_px_alpha(fb, right, bottom, rgb, aa);
        }
    }
}

static void gf_circle(uint32_t *fb, int cx, int cy, int r, uint32_t rgb)
{
    if (r < 1) r = 1;
    int r4 = r * 4, r2 = r4 * r4;
    for (int dy = -r - 1; dy <= r + 1; dy++) {
        for (int dx = -r - 1; dx <= r + 1; dx++) {
            int hits = 0;
            for (int sy = 0; sy < 4; sy++) {
                int oy = dy * 4 + sy - 1;
                for (int sx = 0; sx < 4; sx++) {
                    int ox = dx * 4 + sx - 1;
                    if (ox * ox + oy * oy <= r2) hits++;
                }
            }
            if (hits == 16) gf_px(fb, cx + dx, cy + dy, rgb);
            else if (hits > 0) gf_px_alpha(fb, cx + dx, cy + dy, rgb, (uint32_t)(hits * 16));
        }
    }
}

static void gf_circle_alpha(uint32_t *fb, int cx, int cy, int r, uint32_t rgb, uint32_t a)
{
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r * r)
                gf_px_alpha(fb, cx + dx, cy + dy, rgb, a);
        }
    }
}

/* Crisp 1px-style ring: pixels inside radius r but outside r-t. */
static void gf_circle_outline(uint32_t *fb, int cx, int cy, int r, int t, uint32_t rgb)
{
    if (r < 1) r = 1;
    if (t < 1) t = 1;
    int ri = r - t;
    if (ri < 0) ri = 0;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            int d2 = dx * dx + dy * dy;
            if (d2 <= r * r && d2 > ri * ri)
                gf_px(fb, cx + dx, cy + dy, rgb);
        }
    }
}

/* Crisp thick line built from stamped square brushes with rounded ends. */
static void gf_line(uint32_t *fb, int x0, int y0, int x1, int y1, int t, uint32_t rgb)
{
    int dx = x1 - x0, dy = y1 - y0;
    int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    int steps = ax > ay ? ax : ay;
    if (t < 1) t = 1;
    int half = t / 2;
    if (steps == 0) { gf_circle(fb, x0, y0, (t + 1) / 2, rgb); return; }
    for (int i = 0; i <= steps; i++) {
        int x = x0 + dx * i / steps;
        int y = y0 + dy * i / steps;
        if (t <= 2) gf_rect(fb, x - half, y - half, t, t, rgb);
        else gf_circle(fb, x, y, half, rgb);
    }
}

/* Filled triangle; used for play / previous / next / TV glyphs. */
static void gf_triangle(uint32_t *fb, int x0, int y0, int x1, int y1, int x2, int y2,
                        uint32_t rgb)
{
    int miny = y0 < y1 ? y0 : y1; if (y2 < miny) miny = y2;
    int maxy = y0 > y1 ? y0 : y1; if (y2 > maxy) maxy = y2;
    if (miny < 0) miny = 0;
    if (maxy > RN_SCREEN_H - 1) maxy = RN_SCREEN_H - 1;
    for (int y = miny; y <= maxy; y++) {
        int xs[4], n = 0;
        if ((y >= y0 && y <= y1) || (y <= y0 && y >= y1)) {
            if (y1 != y0) xs[n++] = x0 + (x1 - x0) * (y - y0) / (y1 - y0);
            else if (y == y0) { xs[n++] = x0; xs[n++] = x1; }
        }
        if ((y >= y1 && y <= y2) || (y <= y1 && y >= y2)) {
            if (y2 != y1) xs[n++] = x1 + (x2 - x1) * (y - y1) / (y2 - y1);
            else if (y == y1) { xs[n++] = x1; xs[n++] = x2; }
        }
        if ((y >= y2 && y <= y0) || (y <= y2 && y >= y0)) {
            if (y0 != y2) xs[n++] = x2 + (x0 - x2) * (y - y2) / (y0 - y2);
            else if (y == y2) { xs[n++] = x2; xs[n++] = x0; }
        }
        if (n == 0) continue;
        int xmin = xs[0], xmax = xs[0];
        for (int i = 1; i < n; i++) { if (xs[i] < xmin) xmin = xs[i]; if (xs[i] > xmax) xmax = xs[i]; }
        if (xmin < 0) xmin = 0;
        if (xmax > RN_SCREEN_W - 1) xmax = RN_SCREEN_W - 1;
        if (xmax >= xmin) gf_rect(fb, xmin, y, xmax - xmin + 1, 1, rgb);
    }
}

/* 565 cover blit.  The corner mask blends against whatever is already in the
 * framebuffer, so one helper handles both the card's top corners and the fully
 * rounded player artwork. */
static void gf_blit_cover(uint32_t *fb, int x, int y, int w, int h,
                          const uint16_t *src, int r, int round_bottom)
{
    if (!src || w <= 0 || h <= 0) return;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int yy = 0; yy < h; yy++) {
        int dy = y + yy;
        if (dy < 0 || dy >= RN_SCREEN_H) continue;
        for (int xx = 0; xx < w; xx++) {
            int dx = x + xx;
            if (dx < 0 || dx >= RN_SCREEN_W) continue;
            int in_tl = (xx < r && yy < r), in_tr = (xx >= w - r && yy < r);
            int in_bl = round_bottom && xx < r && yy >= h - r;
            int in_br = round_bottom && xx >= w - r && yy >= h - r;
            if (!in_tl && !in_tr && !in_bl && !in_br) {
                fb[dy * RN_SCREEN_W + dx] = gf_rgb565_to_xrgb(src[yy * w + xx]);
                continue;
            }
            int lx = in_tl ? xx : (in_tr ? w - 1 - xx : (in_bl ? xx : w - 1 - xx));
            int ly = (in_tl || in_tr) ? yy : (h - 1 - yy);
            int hits = 0;
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    int px = lx * 4 + sx - 1, py = ly * 4 + sy - 1;
                    int ox = r * 4 - 1 - px, oy = r * 4 - 1 - py;
                    if (ox * ox + oy * oy <= (r * 4) * (r * 4)) hits++;
                }
            }
            if (hits == 0) continue;
            uint32_t fg = gf_rgb565_to_xrgb(src[yy * w + xx]);
            if (hits == 16) fb[dy * RN_SCREEN_W + dx] = fg;
            else {
                uint32_t bg = fb[dy * RN_SCREEN_W + dx];
                fb[dy * RN_SCREEN_W + dx] = rn_blend_px(bg, fg, (uint32_t)hits * 16u);
            }
        }
    }
}

static void gf_progress(uint32_t *fb, int x, int y, int w, int h, int pct,
                        uint32_t track, uint32_t fill)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int rad = h / 2;
    gf_rrect(fb, x, y, w, h, rad, track, 0, 0);
    int fw = (w * pct + 50) / 100;
    if (pct > 0 && fw < h) fw = h;
    if (fw > w) fw = w;
    if (fw > 0) gf_rrect(fb, x, y, fw, h, rad, fill, 0, 0);
}

/* Native text wrappers: every call is regular weight (bold=false). */
static inline void gf_text(uint32_t *fb, int x, int y, int maxw, const char *s,
                           rn_font_size_t sz, uint32_t rgb, bool ellipsis)
{
    rn_text_paint(fb, RN_SCREEN_W, RN_SCREEN_H, x, y, maxw, 0, s, sz, false, rgb, ellipsis);
}

static inline void gf_text_mid(uint32_t *fb, int x, int y, int w, int h, const char *s,
                               rn_font_size_t sz, uint32_t rgb)
{
    rn_text_paint(fb, RN_SCREEN_W, RN_SCREEN_H, x, y, w, h, s, sz, false, rgb, true);
}

static inline void gf_text_vmid(uint32_t *fb, int x, int y, int w, int h, const char *s,
                                rn_font_size_t sz, uint32_t rgb)
{
    rn_text_paint(fb, RN_SCREEN_W, RN_SCREEN_H, x, y, w, -h, s, sz, false, rgb, false);
}

static inline void gf_text_right(uint32_t *fb, int x, int y, int w, int h, const char *s,
                                 rn_font_size_t sz, uint32_t rgb)
{
    rn_text_paint(fb, RN_SCREEN_W, RN_SCREEN_H, x, y, w, -(h + 1000), s, sz, false, rgb, false);
}

/* ---- small integer formatting helpers (no stdio) ---- */
static void gf_copy(char *d, int cap, const char *s)
{
    if (cap <= 0) return;
    int i = 0;
    while (s && s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static void gf_append(char *d, int cap, const char *s)
{
    int n = 0; while (d[n]) n++;
    int i = 0;
    while (s && s[i] && n < cap - 1) d[n++] = s[i++];
    d[n] = 0;
}

static void gf_append_u32(char *d, int cap, uint32_t v)
{
    char rev[12]; int n = 0;
    do { rev[n++] = (char)('0' + (v % 10u)); v /= 10u; } while (v && n < 11);
    int l = 0; while (d[l]) l++;
    while (n && l < cap - 1) d[l++] = rev[--n];
    d[l] = 0;
}

static void gf_fmt_views(char *out, int cap, uint32_t v)
{
    out[0] = 0;
    if (v >= 100000000u) {
        uint32_t whole = v / 100000000u;
        uint32_t dec = (v / 10000000u) % 10u;
        gf_append_u32(out, cap, whole);
        if (dec) { gf_append(out, cap, "."); gf_append_u32(out, cap, dec); }
        gf_append(out, cap, "亿");
    } else if (v >= 10000u) {
        uint32_t whole = v / 10000u;
        uint32_t dec = (v / 1000u) % 10u;
        gf_append_u32(out, cap, whole);
        if (dec) { gf_append(out, cap, "."); gf_append_u32(out, cap, dec); }
        gf_append(out, cap, "万");
    } else {
        gf_append_u32(out, cap, v);
    }
}

static void gf_fmt_time(char *out, int cap, uint32_t sec)
{
    uint32_t m = sec / 60u, s = sec % 60u;
    out[0] = 0;
    gf_append_u32(out, cap, m);
    gf_append(out, cap, ":");
    if (s < 10u) gf_append(out, cap, "0");
    gf_append_u32(out, cap, s);
}

/* ---- vector icons ---- */
static void gf_icon_back(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_line(fb, cx + 4, cy - 7, cx - 4, cy, 3, rgb);
    gf_line(fb, cx - 4, cy, cx + 4, cy + 7, 3, rgb);
}

static void gf_icon_play(uint32_t *fb, int cx, int cy, int s, uint32_t rgb)
{
    /* keep the triangle's bounding box exactly centred on the button */
    int hw = (s * 7) / 10;
    if (hw < 3) hw = 3;
    gf_triangle(fb, cx - hw, cy - s, cx - hw, cy + s, cx + hw, cy, rgb);
}

static void gf_icon_pause(uint32_t *fb, int cx, int cy, int s, uint32_t rgb)
{
    int bw = s / 2; if (bw < 3) bw = 3;
    int gap = s / 4; if (gap < 2) gap = 2;
    gf_rounded_fill(fb, cx - gap - bw, cy - s, bw, 2 * s, bw / 2, rgb);
    gf_rounded_fill(fb, cx + gap, cy - s, bw, 2 * s, bw / 2, rgb);
}

static void gf_icon_prev(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    /* two clean solid triangles pointing left (rewind), like Apple Music */
    gf_triangle(fb, cx - 2, cy - 10, cx - 2, cy + 10, cx - 12, cy, rgb);
    gf_triangle(fb, cx + 12, cy - 10, cx + 12, cy + 10, cx + 2, cy, rgb);
}

static void gf_icon_next(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    /* two clean solid triangles pointing right (fast-forward) */
    gf_triangle(fb, cx - 12, cy - 10, cx - 12, cy + 10, cx - 2, cy, rgb);
    gf_triangle(fb, cx + 2, cy - 10, cx + 2, cy + 10, cx + 12, cy, rgb);
}

static void gf_icon_person(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_circle(fb, cx, cy - 5, 4, rgb);
    gf_rounded_fill(fb, cx - 7, cy + 1, 14, 9, 5, rgb);
}

static void gf_icon_sliders(uint32_t *fb, int cx, int cy, uint32_t rgb, uint32_t accent)
{
    gf_line(fb, cx - 8, cy - 6, cx + 8, cy - 6, 2, rgb);
    gf_line(fb, cx - 8, cy, cx + 8, cy, 2, rgb);
    gf_line(fb, cx - 8, cy + 6, cx + 8, cy + 6, 2, rgb);
    gf_circle(fb, cx - 3, cy - 6, 3, accent);
    gf_circle(fb, cx + 4, cy, 3, accent);
    gf_circle(fb, cx - 4, cy + 6, 3, accent);
}

static void gf_icon_search(uint32_t *fb, int cx, int cy, uint32_t rgb, uint32_t bg)
{
    gf_circle(fb, cx - 2, cy - 2, 6, rgb);
    gf_circle(fb, cx - 2, cy - 2, 3, bg);
    gf_line(fb, cx + 2, cy + 2, cx + 7, cy + 7, 2, rgb);
}

static void gf_icon_comment(uint32_t *fb, int cx, int cy, uint32_t rgb, uint32_t bg)
{
    /* Solid speech bubble sized to match the 24x24 action icons.  The dots
     * are gone so the bar never mixes a black body with light cut-outs. */
    (void)bg;
    gf_rounded_fill(fb, cx - 10, cy - 10, 20, 15, 5, rgb);
    gf_triangle(fb, cx - 5, cy + 3, cx - 2, cy + 10, cx + 3, cy + 4, rgb);
}

/* Small download arrow used by the experimental local-audio cache button. */
static void gf_icon_download(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_line(fb, cx, cy - 7, cx, cy + 2, 2, rgb);
    gf_line(fb, cx - 5, cy - 2, cx, cy + 3, 2, rgb);
    gf_line(fb, cx + 5, cy - 2, cx, cy + 3, 2, rgb);
    gf_line(fb, cx - 8, cy + 7, cx + 8, cy + 7, 2, rgb);
}

/* Filled thumbs-up; colour (accent vs ink) conveys liked state. */
static void gf_icon_like(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_rounded_fill(fb, cx - 12, cy - 2, 5, 13, 2, rgb);
    gf_rounded_fill(fb, cx - 5, cy - 1, 14, 12, 3, rgb);
    gf_triangle(fb, cx - 5, cy, cx + 2, cy - 12, cx + 4, cy, rgb);
    gf_circle(fb, cx + 1, cy - 8, 3, rgb);
}

static void gf_icon_check(uint32_t *fb, int cx, int cy, uint32_t rgb)
{
    gf_line(fb, cx - 5, cy, cx - 1, cy + 4, 2, rgb);
    gf_line(fb, cx - 1, cy + 4, cx + 6, cy - 4, 2, rgb);
}

/* Five-point star.  `r` is the outer radius; filled for favourited, outline
 * otherwise.  Vertices are in hundredths of the radius (integer only). */
static void gf_star(uint32_t *fb, int cx, int cy, int r, uint32_t rgb, int filled)
{
    static const int8_t px[10] = { 0, 25, 95, 40, 59, 0, -59, -40, -95, -25 };
    static const int8_t py[10] = { -100, -34, -31, 13, 81, 42, 81, 13, -31, -34 };
    int vx[10], vy[10];
    for (int i = 0; i < 10; i++) {
        vx[i] = cx + ((int)px[i] * r) / 100;
        vy[i] = cy + ((int)py[i] * r) / 100;
    }
    if (filled) {
        for (int i = 0; i < 10; i++) {
            int j = (i + 1) % 10;
            gf_triangle(fb, cx, cy + 1, vx[i], vy[i] + 1, vx[j], vy[j] + 1, rgb);
        }
    } else {
        for (int i = 0; i < 10; i++) {
            int j = (i + 1) % 10;
            gf_line(fb, vx[i], vy[i], vx[j], vy[j], 2, rgb);
        }
    }
}

static void gf_spinner(uint32_t *fb, int cx, int cy, uint32_t phase, uint32_t rgb, uint32_t bg)
{
    for (int i = 0; i < 8; i++) {
        int x = cx, y = cy;
        switch (i) {
            case 0: x += 6; break;
            case 1: x += 4; y -= 4; break;
            case 2: y -= 6; break;
            case 3: x -= 4; y -= 4; break;
            case 4: x -= 6; break;
            case 5: x -= 4; y += 4; break;
            case 6: y += 6; break;
            default: x += 4; y += 4; break;
        }
        uint32_t a = 70u + (uint32_t)(((i + (int)phase) & 7) * 22);
        gf_circle_alpha(fb, x, y, 2, rgb, a);
    }
    (void)bg;
}

#endif /* BILIGFX_H */
