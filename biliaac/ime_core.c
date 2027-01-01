/*
 * ime_core.c — compact Chinese T9/pinyin engine for NanoApps.
 *
 * Design notes (inspired by DeepKey's state machine model, implemented from
 * scratch for the iPod's small C runtime):
 *   - digits 2..9 represent pinyin letters; legal Mandarin syllables come from
 *     the device's own dictionary, not from a bundled GPL data set;
 *   - locks consume a prefix of the raw digits and pin the chosen pinyin;
 *   - "选拼音" cycles/highlights an option, "分隔" locks one, and backspace
 *     unwinds locks before digits;
 *   - candidates are exact T9 signatures in dictionary order, filtered by any
 *     locked/highlighted pinyin prefix;
 *   - /Data/Dict/dict.txt is read once into a packed hash index.  Typing never
 *     touches the filesystem.
 */
#include <string.h>
#include "hb_sdk.h"
#include "rn_platform.h"
#include "ime_core.h"
#include "ime_syllables.h"

#define IME_IDX_MAX_ENTRIES 7200
#define IME_IDX_WORD_POOL   46000
#define IME_IDX_HASH_SIZE   4096

/* Packed pinyin: low 4 bits = letter count, then 12 x 5 bits (a..z = 0..25).
 * The dictionary contains no pinyin longer than 12 letters for the selected
 * single characters / words. */
static uint64_t s_py_packed[IME_IDX_MAX_ENTRIES];
static uint16_t s_word_off[IME_IDX_MAX_ENTRIES];
static int16_t  s_next[IME_IDX_MAX_ENTRIES];
static int16_t  s_head[IME_IDX_HASH_SIZE];
static int16_t  s_tail[IME_IDX_HASH_SIZE];
static char     s_word_pool[IME_IDX_WORD_POOL];
static int      s_entries;
static int      s_word_used;
static int      s_index_state;       /* 0 = not built, 1 = ready */
static int      s_index_build_ms;

static int16_t  s_syl_beg[26];
static int16_t  s_syl_cnt[26];
static int      s_syl_ready;

static int digit_of_letter(char c)
{
    if (c <= 'c') return '2';
    if (c <= 'f') return '3';
    if (c <= 'i') return '4';
    if (c <= 'l') return '5';
    if (c <= 'o') return '6';
    if (c <= 's') return '7';
    if (c <= 'v') return '8';
    return '9';
}

static int hash_sig(uint64_t sig)
{
    uint64_t x = sig ^ (sig >> 33);
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (int)(x & (uint64_t)(IME_IDX_HASH_SIZE - 1));
}

static uint64_t sig_from_packed(uint64_t p)
{
    int len = (int)(p & 0xfu);
    uint64_t sig = 0;
    for (int i = 0; i < len; i++) {
        int c = (int)((p >> (4 + i * 5)) & 0x1fu);
        sig = sig * 10u + (uint64_t)(digit_of_letter((char)('a' + c)) - '0');
    }
    return sig;
}

static uint64_t sig_from_digits(const char *raw, int len)
{
    uint64_t sig = 0;
    for (int i = 0; i < len; i++) sig = sig * 10u + (uint64_t)(raw[i] - '0');
    return sig;
}

static int unpack_pinyin(uint64_t p, char *out)
{
    int len = (int)(p & 0xfu);
    if (len > 12) len = 12;
    for (int i = 0; i < len; i++)
        out[i] = (char)('a' + (int)((p >> (4 + i * 5)) & 0x1fu));
    out[len] = 0;
    return len;
}

static int pack_pinyin(const char *key, int len, uint64_t *out)
{
    if (len < 1 || len > 12) return 0;
    uint64_t p = (uint64_t)len;
    for (int i = 0; i < len; i++) {
        if (key[i] < 'a' || key[i] > 'z') return 0;
        p |= (uint64_t)(key[i] - 'a') << (4 + i * 5);
    }
    *out = p;
    return 1;
}

static int pinyin_has_prefix(uint64_t p, const char *prefix)
{
    int plen = (int)strlen(prefix);
    int len = (int)(p & 0xfu);
    if (plen > len) return 0;
    for (int i = 0; i < plen; i++) {
        char c = (char)('a' + (int)((p >> (4 + i * 5)) & 0x1fu));
        if (c != prefix[i]) return 0;
    }
    return 1;
}

static void setup_syllables(void)
{
    if (s_syl_ready) return;
    memset(s_syl_beg, 0, sizeof s_syl_beg);
    memset(s_syl_cnt, 0, sizeof s_syl_cnt);
    /* k_ime_syllables is sorted, so each initial occupies one contiguous range. */
    for (int i = 0; i < IME_SYLLABLE_COUNT; i++) {
        int c = k_ime_syllables[i][0] - 'a';
        if (c < 0 || c >= 26) continue;
        if (s_syl_cnt[c] == 0) s_syl_beg[c] = (int16_t)i;
        s_syl_cnt[c]++;
    }
    s_syl_ready = 1;
}

static int is_single_syllable(const char *key, int len)
{
    if (len < 1 || len > 6) return 0;
    int c = key[0] - 'a';
    if (c < 0 || c >= 26) return 0;
    for (int i = s_syl_beg[c]; i < s_syl_beg[c] + s_syl_cnt[c]; i++) {
        if ((int)strlen(k_ime_syllables[i]) == len &&
            strncmp(k_ime_syllables[i], key, (size_t)len) == 0)
            return 1;
    }
    return 0;
}

static int valid_pinyin_key(const char *key, int len)
{
    if (len < 1 || len > 12) return 0;
    uint8_t dp[13];
    memset(dp, 0, sizeof dp);
    dp[0] = 1;
    for (int i = 0; i < len; i++) {
        if (!dp[i]) continue;
        int c = key[i] - 'a';
        if (c < 0 || c >= 26) continue;
        for (int j = s_syl_beg[c]; j < s_syl_beg[c] + s_syl_cnt[c]; j++) {
            const char *sy = k_ime_syllables[j];
            int sl = (int)strlen(sy);
            if (i + sl <= len && strncmp(key + i, sy, (size_t)sl) == 0)
                dp[i + sl] = 1;
        }
    }
    return dp[len] != 0;
}

static int cjk_headword(const char *def, char *word)
{
    const char *p = def;
    int n = 0;
    while (*p && n < 4) {
        unsigned char c0 = (unsigned char)p[0];
        if (c0 < 0xe0 || c0 >= 0xf0 || !p[1] || !p[2]) break;
        uint32_t cp = ((uint32_t)(c0 & 0x0f) << 12) |
                      ((uint32_t)((unsigned char)p[1] & 0x3f) << 6) |
                      (uint32_t)((unsigned char)p[2] & 0x3f);
        if (cp < 0x4e00u || cp > 0x9fffu) break;
        memcpy(word + n * 3, p, 3);
        p += 3;
        n++;
    }
    word[n * 3] = 0;
    return n;
}

static int add_entry(const char *key, int klen, const char *word, int wbytes)
{
    if (s_entries >= IME_IDX_MAX_ENTRIES) return 0;
    if (s_word_used + wbytes + 1 > IME_IDX_WORD_POOL) return 0;
    uint64_t py;
    if (!pack_pinyin(key, klen, &py)) return 0;
    uint64_t sig = sig_from_packed(py);
    int bucket = hash_sig(sig);
    int idx = s_entries++;
    s_py_packed[idx] = py;
    s_word_off[idx] = (uint16_t)s_word_used;
    s_next[idx] = -1;
    memcpy(s_word_pool + s_word_used, word, (size_t)wbytes);
    s_word_pool[s_word_used + wbytes] = 0;
    s_word_used += wbytes + 1;
    if (s_tail[bucket] >= 0)
        s_next[(int)s_tail[bucket]] = (int16_t)idx;
    else
        s_head[bucket] = (int16_t)idx;
    s_tail[bucket] = (int16_t)idx;
    return 1;
}

static void process_dict_line(char *line)
{
    char *tab = 0;
    for (char *p = line; *p; p++) {
        if (*p == '\t') { tab = p; break; }
    }
    if (!tab) return;
    int klen = (int)(tab - line);
    if (klen < 1 || klen > 12) return;
    for (int i = 0; i < klen; i++) {
        if (line[i] < 'a' || line[i] > 'z') return;
    }
    const char *def = tab + 1;
    while (*def == ' ') def++;
    char word[16];
    int wn = cjk_headword(def, word);
    if (wn < 1) return;
    int single = is_single_syllable(line, klen);
    if (single) {
        if (wn != 1) return;           /* skip "a -> 第一个字母"-style glosses */
    } else {
        if (wn < 2) return;            /* a real pinyin word */
        if (!valid_pinyin_key(line, klen)) return;
    }
    add_entry(line, klen, word, wn * 3);
}

static void build_index(void)
{
    setup_syllables();
    memset(s_head, 0xff, sizeof s_head);
    memset(s_tail, 0xff, sizeof s_tail);
    s_entries = 0;
    s_word_used = 0;
    uint32_t t0 = hb_time_uptime_ms();

    if (hb_fs_exists("/Data/Dict/dict.txt")) {
        rn_file_t f;
        if (rn_file_open(&f, "/Data/Dict/dict.txt")) {
            uint8_t buf[512];
            char line[192];
            int ll = 0;
            for (;;) {
                uint32_t n = rn_file_read(&f, buf, sizeof buf);
                if (n == 0) break;
                for (uint32_t i = 0; i < n; i++) {
                    char c = (char)buf[i];
                    if (c == '\r') continue;
                    if (c == '\n') {
                        line[ll] = 0;
                        if (ll > 0) process_dict_line(line);
                        ll = 0;
                    } else if (ll < (int)sizeof(line) - 1) {
                        line[ll++] = c;
                    }
                }
            }
            if (ll > 0) {
                line[ll] = 0;
                process_dict_line(line);
            }
            rn_file_close(&f);
        }
    }
    s_index_build_ms = (int)(hb_time_uptime_ms() - t0);
    s_index_state = 1;
}

void ime_t9_ensure_index(void)
{
    if (s_index_state == 0) build_index();
}

int ime_t9_index_ready(void) { return s_index_state == 1 && s_entries > 0; }
int ime_t9_index_entries(void) { return s_entries; }
int ime_t9_index_word_bytes(void) { return s_word_used; }
int ime_t9_index_build_ms(void) { return s_index_build_ms; }

void ime_t9_reset(ime_t9_state_t *s)
{
    memset(s, 0, sizeof *s);
    s->opt_sel = -1;
}

static int lock_digits_total(const ime_t9_state_t *s)
{
    int total = 0;
    for (int i = 0; i < s->lock_count; i++) total += s->lock_digits[i];
    return total;
}

/* Pinyin chosen so far: every locked syllable, then the highlighted option
 * for the segment currently being edited.  `consumed` receives the number of
 * raw T9 digits those letters cover. */
static int resolved_prefix(const ime_t9_state_t *s, char *out, int cap,
                           int *consumed)
{
    int used = 0;
    int digits = 0;
    if (cap <= 0) {
        if (consumed) *consumed = 0;
        return 0;
    }
    for (int i = 0; i < s->lock_count; i++) {
        const char *py = s->lock_py[i];
        while (*py && used < cap - 1) out[used++] = *py++;
        digits += s->lock_digits[i];
    }
    if (s->sel_active) {
        const char *py = s->sel_py;
        while (*py && used < cap - 1) out[used++] = *py++;
        digits += s->sel_digits;
    }
    out[used] = 0;
    if (consumed) *consumed = digits;
    return used;
}

static void add_opt(ime_t9_state_t *s, const char *opt)
{
    if (s->opt_count >= IME_T9_MAX_OPTS) return;
    int n = (int)strlen(opt);
    if (n < 1 || n >= IME_T9_MAX_LOCKPY) return;
    for (int i = 0; i < s->opt_count; i++) {
        if (strcmp(s->opts[i], opt) == 0) return;
    }
    memcpy(s->opts[s->opt_count], opt, (size_t)n + 1);
    s->opt_count++;
}

static void build_options(ime_t9_state_t *s, const char *seg, int seg_len)
{
    s->opt_count = 0;
    s->opt_sel = -1;
    if (seg_len <= 0) return;
    char first_digit = seg[0];
    int max_len = seg_len < 6 ? seg_len : 6;
    for (int n = max_len; n >= 1; n--) {
        if (n == 1) {
            for (int c = 0; c < 26; c++) {
                if (s_syl_cnt[c] == 0) continue;
                char ch = (char)('a' + c);
                if (digit_of_letter(ch) != first_digit) continue;
                char one[2] = { ch, 0 };
                add_opt(s, one);
            }
        } else {
            for (int i = 0; i < IME_SYLLABLE_COUNT; i++) {
                const char *sy = k_ime_syllables[i];
                int sl = (int)strlen(sy);
                if (sl != n) continue;
                int ok = 1;
                for (int j = 0; j < n; j++) {
                    if (digit_of_letter(sy[j]) != seg[j]) { ok = 0; break; }
                }
                if (ok) add_opt(s, sy);
            }
            if (n == 2) {
                static const char * const initials[3] = { "ch", "sh", "zh" };
                for (int k = 0; k < 3; k++) {
                    const char *sy = initials[k];
                    if (digit_of_letter(sy[0]) == seg[0] &&
                        digit_of_letter(sy[1]) == seg[1])
                        add_opt(s, sy);
                }
            }
        }
        if (s->opt_count >= IME_T9_MAX_OPTS) break;
    }
}

static int find_opt(const ime_t9_state_t *s, const char *opt)
{
    for (int i = 0; i < s->opt_count; i++) {
        if (strcmp(s->opts[i], opt) == 0) return i;
    }
    return -1;
}

static int packed_digit_prefix(uint64_t py, const char *raw, int raw_len)
{
    int len = (int)(py & 0xfu);
    if (raw_len > len) return 0;
    for (int i = 0; i < raw_len; i++) {
        char c = (char)('a' + (int)((py >> (4 + i * 5)) & 0x1fu));
        if (digit_of_letter(c) != raw[i]) return 0;
    }
    return 1;
}

static int append_index_candidate(ime_t9_state_t *s, int idx)
{
    if (s->cand_count >= IME_T9_MAX_CANDS) return 0;
    const char *word = s_word_pool + s_word_off[idx];
    for (int j = 0; j < s->cand_count; j++) {
        if (strcmp(s->cands[j], word) == 0) return 0;
    }
    int wn = (int)strlen(word);
    if (wn >= IME_T9_CAND_BYTES) return 0;
    uint64_t py = s_py_packed[idx];
    memcpy(s->cands[s->cand_count], word, (size_t)wn + 1);
    unpack_pinyin(py, s->cand_py[s->cand_count]);
    s->cand_count++;
    return 1;
}

static void lookup_candidates(ime_t9_state_t *s, const char *raw, int raw_len,
                              uint64_t sig, const char *prefix)
{
    s->cand_count = 0;
    if (!ime_t9_index_ready()) return;
    int bucket = hash_sig(sig);
    for (int idx = s_head[bucket]; idx >= 0; idx = s_next[idx]) {
        uint64_t py = s_py_packed[idx];
        if (sig_from_packed(py) != sig) continue;
        if (prefix[0] && !pinyin_has_prefix(py, prefix)) continue;
        append_index_candidate(s, idx);
        if (s->cand_count >= IME_T9_MAX_CANDS) break;
    }
    /* With no (or very few) exact hits, fill the strip with whole-word
     * predictions whose complete T9 signature starts with the typed digits.
     * Entries are in dictionary order, so this is a bounded linear scan only
     * on partial input and stays in memory. */
    if (s->cand_count < 8) {
        for (int idx = 0; idx < s_entries && s->cand_count < IME_T9_MAX_CANDS; idx++) {
            uint64_t py = s_py_packed[idx];
            if (!packed_digit_prefix(py, raw, raw_len)) continue;
            if (prefix[0] && !pinyin_has_prefix(py, prefix)) continue;
            append_index_candidate(s, idx);
        }
    }
    /* Once the user has locked/selected a pinyin (or started typing the next
     * syllable), the complete digit string may not match any whole-word entry
     * yet.  Keep the resolved pinyin usable in that state instead of letting
     * candidates disappear. */
    if (s->cand_count == 0 && prefix[0]) {
        for (int idx = 0; idx < s_entries && s->cand_count < IME_T9_MAX_CANDS; idx++) {
            uint64_t py = s_py_packed[idx];
            if (!pinyin_has_prefix(py, prefix)) continue;
            append_index_candidate(s, idx);
        }
    }
}

static void rebuild(ime_t9_state_t *s)
{
    s->cand_count = 0;
    s->opt_count = 0;
    s->opt_sel = -1;
    s->page = 0;
    if (s->raw_len == 0) {
        s->lock_count = 0;
        s->sel_active = 0;
        s->sel_digits = 0;
        s->sel_py[0] = 0;
        return;
    }
    int consumed = lock_digits_total(s);
    if (consumed < s->raw_len) {
        build_options(s, s->raw + consumed, s->raw_len - consumed);
    } else if (s->lock_count > 0) {
        int last = s->lock_count - 1;
        int start = consumed - s->lock_digits[last];
        build_options(s, s->raw + start, s->lock_digits[last]);
    }

    if (s->sel_active && consumed < s->raw_len &&
        consumed + s->sel_digits <= s->raw_len) {
        int idx = find_opt(s, s->sel_py);
        s->opt_sel = (int8_t)(idx >= 0 ? idx : -1);
    } else if (s->lock_count > 0 && consumed == s->raw_len) {
        int idx = find_opt(s, s->lock_py[s->lock_count - 1]);
        s->opt_sel = (int8_t)(idx >= 0 ? idx : -1);
    }

    char prefix[80];
    int prefix_digits = 0;
    resolved_prefix(s, prefix, (int)sizeof prefix, &prefix_digits);
    (void)prefix_digits;
    lookup_candidates(s, s->raw, s->raw_len,
                      sig_from_digits(s->raw, s->raw_len), prefix);
}

void ime_t9_preview(const ime_t9_state_t *s, char *out, int cap)
{
    if (cap <= 0) return;
    out[0] = 0;
    if (cap < 2 || s->raw_len == 0) return;
    /* Show the predicted word's pinyin when there is a candidate. */
    if (s->cand_count > 0) {
        const char *py = s->cand_py[0];
        int used = 0;
        while (*py && used < cap - 1) out[used++] = *py++;
        out[used] = 0;
        return;
    }
    /* No candidate yet: expose the pinyin chosen so far (locked syllables and
     * the highlighted option), never the internal T9 digit buffer.  Raw digits
     * in a pinyin field made the input look broken and prevented word lookup
     * when a syllable was split or followed by another segment. */
    int used = 0;
    for (int i = 0; i < s->lock_count; i++) {
        const char *py = s->lock_py[i];
        while (*py && used < cap - 1) out[used++] = *py++;
    }
    if (s->sel_active) {
        const char *py = s->sel_py;
        while (*py && used < cap - 1) out[used++] = *py++;
    }
    if (used == 0 && s->opt_count > 0) {
        int idx = (s->opt_sel >= 0 && s->opt_sel < s->opt_count) ? s->opt_sel : 0;
        const char *py = s->opts[idx];
        while (*py && used < cap - 1) out[used++] = *py++;
    }
    out[used] = 0;
}

int ime_t9_composing(const ime_t9_state_t *s) { return s->raw_len > 0; }

int ime_t9_input_digit(ime_t9_state_t *s, char digit)
{
    if (digit < '2' || digit > '9') return 0;
    if (s->raw_len >= IME_T9_MAX_RAW) return 0;
    if (s->sel_active) {
        int consumed = lock_digits_total(s);
        if (s->lock_count < IME_T9_MAX_LOCKS &&
            consumed + s->sel_digits <= s->raw_len) {
            int n = (int)strlen(s->sel_py);
            if (n >= IME_T9_MAX_LOCKPY) n = IME_T9_MAX_LOCKPY - 1;
            memcpy(s->lock_py[s->lock_count], s->sel_py, (size_t)n);
            s->lock_py[s->lock_count][n] = 0;
            s->lock_digits[s->lock_count] = (uint8_t)n;
            s->lock_count++;
        }
        s->sel_active = 0;
        s->sel_digits = 0;
        s->sel_py[0] = 0;
    }
    s->raw[s->raw_len++] = digit;
    s->raw[s->raw_len] = 0;
    rebuild(s);
    return 1;
}

int ime_t9_backspace(ime_t9_state_t *s)
{
    if (s->raw_len == 0) return 0;
    if (s->sel_active) {
        s->sel_active = 0;
        s->sel_digits = 0;
        s->sel_py[0] = 0;
        rebuild(s);
        return 1;
    }
    int consumed = lock_digits_total(s);
    if (s->lock_count > 0 && consumed == s->raw_len) {
        s->lock_count--;
        rebuild(s);
        return 1;
    }
    s->raw_len--;
    s->raw[s->raw_len] = 0;
    while (s->lock_count > 0 && lock_digits_total(s) > s->raw_len)
        s->lock_count--;
    rebuild(s);
    return 1;
}

int ime_t9_tap_option(ime_t9_state_t *s, int option_index)
{
    if (option_index < 0 || option_index >= s->opt_count) return 0;
    const char *opt = s->opts[option_index];
    int n = (int)strlen(opt);
    int consumed = lock_digits_total(s);

    if (s->sel_active) {
        if (n >= IME_T9_MAX_LOCKPY) return 0;
        memcpy(s->sel_py, opt, (size_t)n + 1);
        s->sel_digits = (uint8_t)n;
        rebuild(s);
        return 1;
    }

    if (consumed < s->raw_len) {
        if (s->lock_count >= IME_T9_MAX_LOCKS || n >= IME_T9_MAX_LOCKPY) return 0;
        memcpy(s->lock_py[s->lock_count], opt, (size_t)n + 1);
        s->lock_digits[s->lock_count] = (uint8_t)n;
        s->lock_count++;
        rebuild(s);
        return 1;
    }

    if (s->lock_count > 0) {
        s->lock_count--;
        if (n >= IME_T9_MAX_LOCKPY) return 0;
        memcpy(s->sel_py, opt, (size_t)n + 1);
        s->sel_digits = (uint8_t)n;
        s->sel_active = 1;
        rebuild(s);
        return 1;
    }
    return 0;
}

int ime_t9_cycle_option(ime_t9_state_t *s)
{
    if (s->opt_count == 0) return 0;
    int consumed = lock_digits_total(s);
    if (s->sel_active) {
        int cur = find_opt(s, s->sel_py);
        int next = (cur + 1) % s->opt_count;
        int n = (int)strlen(s->opts[next]);
        memcpy(s->sel_py, s->opts[next], (size_t)n + 1);
        s->sel_digits = (uint8_t)n;
        rebuild(s);
        return 1;
    }
    if (consumed < s->raw_len) {
        int n = (int)strlen(s->opts[0]);
        memcpy(s->sel_py, s->opts[0], (size_t)n + 1);
        s->sel_digits = (uint8_t)n;
        s->sel_active = 1;
        rebuild(s);
        return 1;
    }
    if (s->lock_count > 0) {
        const char *cur_py = s->lock_py[s->lock_count - 1];
        int cur = find_opt(s, cur_py);
        int next = (cur + 1) % s->opt_count;
        s->lock_count--;
        int n = (int)strlen(s->opts[next]);
        memcpy(s->sel_py, s->opts[next], (size_t)n + 1);
        s->sel_digits = (uint8_t)n;
        s->sel_active = 1;
        rebuild(s);
        return 1;
    }
    return 0;
}

int ime_t9_lock_current(ime_t9_state_t *s)
{
    int consumed = lock_digits_total(s);
    if (consumed >= s->raw_len) return 0;
    if (s->sel_active) {
        int n = (int)strlen(s->sel_py);
        if (s->lock_count >= IME_T9_MAX_LOCKS || n >= IME_T9_MAX_LOCKPY) return 0;
        memcpy(s->lock_py[s->lock_count], s->sel_py, (size_t)n + 1);
        s->lock_digits[s->lock_count] = (uint8_t)n;
        s->lock_count++;
        s->sel_active = 0;
        s->sel_digits = 0;
        s->sel_py[0] = 0;
        rebuild(s);
        return 1;
    }
    if (s->opt_count == 0 || s->lock_count >= IME_T9_MAX_LOCKS) return 0;
    const char *opt = s->opts[0];
    int n = (int)strlen(opt);
    if (n >= IME_T9_MAX_LOCKPY) return 0;
    memcpy(s->lock_py[s->lock_count], opt, (size_t)n + 1);
    s->lock_digits[s->lock_count] = (uint8_t)n;
    s->lock_count++;
    rebuild(s);
    return 1;
}

int ime_t9_page_count(const ime_t9_state_t *s)
{
    return (s->cand_count + IME_T9_PAGE_SIZE - 1) / IME_T9_PAGE_SIZE;
}

int ime_t9_next_page(ime_t9_state_t *s)
{
    int pages = ime_t9_page_count(s);
    if (pages <= 1) return 0;
    s->page = (uint8_t)((s->page + 1) % pages);
    return 1;
}

int ime_t9_take_candidate(ime_t9_state_t *s, int candidate_index,
                          char *out, int cap)
{
    if (candidate_index < 0 || candidate_index >= s->cand_count) return 0;
    if (cap <= 0) return 0;
    int n = (int)strlen(s->cands[candidate_index]);
    if (n >= cap) n = cap - 1;
    memcpy(out, s->cands[candidate_index], (size_t)n);
    out[n] = 0;
    ime_t9_reset(s);
    return 1;
}

int ime_t9_take_first(ime_t9_state_t *s, int add_space_if_empty,
                      char *out, int cap)
{
    if (cap <= 0) return 0;
    if (s->cand_count > 0) {
        int idx = (int)s->page * IME_T9_PAGE_SIZE;
        if (idx >= s->cand_count) idx = 0;
        return ime_t9_take_candidate(s, idx, out, cap);
    }
    if (s->raw_len > 0) {
        ime_t9_preview(s, out, cap);
        ime_t9_reset(s);
        return out[0] != 0;
    }
    if (add_space_if_empty) {
        if (cap < 2) return 0;
        out[0] = ' ';
        out[1] = 0;
        return 1;
    }
    out[0] = 0;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* 26-key full pinyin: reuse the packed dictionary index                     */
/* ------------------------------------------------------------------------- */

static int append_py26_candidate(ime_py26_state_t *s, int idx)
{
    if (s->cand_count >= IME_T9_MAX_CANDS) return 0;
    const char *word = s_word_pool + s_word_off[idx];
    for (int j = 0; j < s->cand_count; j++) {
        if (strcmp(s->cands[j], word) == 0) return 0;
    }
    int wn = (int)strlen(word);
    if (wn >= IME_T9_CAND_BYTES) return 0;
    memcpy(s->cands[s->cand_count], word, (size_t)wn + 1);
    unpack_pinyin(s_py_packed[idx], s->cand_py[s->cand_count]);
    s->cand_count++;
    return 1;
}

static void py26_lookup(ime_py26_state_t *s)
{
    s->cand_count = 0;
    s->page = 0;
    if (s->raw_len == 0 || !ime_t9_index_ready()) return;

    uint64_t want = 0;
    int have_exact_key = (s->raw_len <= 12 &&
                          pack_pinyin(s->raw, s->raw_len, &want));
    if (have_exact_key) {
        for (int idx = 0; idx < s_entries && s->cand_count < IME_T9_MAX_CANDS; idx++) {
            if (s_py_packed[idx] == want)
                append_py26_candidate(s, idx);
        }
    }
    /* When an exact word/syllable is not enough, add words whose full pinyin
     * starts with the typed prefix, keeping dictionary order. */
    if (s->cand_count < 8 && s->raw_len < 12) {
        for (int idx = 0; idx < s_entries && s->cand_count < IME_T9_MAX_CANDS; idx++) {
            uint64_t py = s_py_packed[idx];
            if (have_exact_key && py == want) continue;
            if (pinyin_has_prefix(py, s->raw))
                append_py26_candidate(s, idx);
        }
    }
}

void ime_py26_reset(ime_py26_state_t *s)
{
    memset(s, 0, sizeof *s);
}

int ime_py26_composing(const ime_py26_state_t *s) { return s->raw_len > 0; }

int ime_py26_input_letter(ime_py26_state_t *s, char letter)
{
    if (letter >= 'A' && letter <= 'Z') letter = (char)(letter - 'A' + 'a');
    if (letter < 'a' || letter > 'z') return 0;
    if (s->raw_len >= IME_PY26_MAX_RAW) return 0;
    s->raw[s->raw_len++] = letter;
    s->raw[s->raw_len] = 0;
    py26_lookup(s);
    return 1;
}

int ime_py26_backspace(ime_py26_state_t *s)
{
    if (s->raw_len == 0) return 0;
    s->raw[--s->raw_len] = 0;
    py26_lookup(s);
    return 1;
}

int ime_py26_page_count(const ime_py26_state_t *s)
{
    return (s->cand_count + IME_PY26_PAGE_SIZE - 1) / IME_PY26_PAGE_SIZE;
}

int ime_py26_next_page(ime_py26_state_t *s)
{
    int pages = ime_py26_page_count(s);
    if (pages <= 1) return 0;
    s->page = (uint8_t)((s->page + 1) % pages);
    return 1;
}

void ime_py26_preview(const ime_py26_state_t *s, char *out, int cap)
{
    if (!out || cap <= 0) return;
    out[0] = 0;
    if (cap < 2) return;
    int n = (int)s->raw_len;
    if (n > cap - 1) n = cap - 1;
    memcpy(out, s->raw, (size_t)n);
    out[n] = 0;
}

int ime_py26_take_candidate(ime_py26_state_t *s, int candidate_index,
                            char *out, int cap)
{
    if (candidate_index < 0 || candidate_index >= s->cand_count || cap <= 0)
        return 0;
    int n = (int)strlen(s->cands[candidate_index]);
    if (n >= cap) n = cap - 1;
    memcpy(out, s->cands[candidate_index], (size_t)n);
    out[n] = 0;
    ime_py26_reset(s);
    return 1;
}

int ime_py26_take_first(ime_py26_state_t *s, int add_space_if_empty,
                        char *out, int cap)
{
    if (!out || cap <= 0) return 0;
    if (s->cand_count > 0) {
        int idx = (int)s->page * IME_PY26_PAGE_SIZE;
        if (idx >= s->cand_count) idx = 0;
        return ime_py26_take_candidate(s, idx, out, cap);
    }
    if (s->raw_len > 0) {
        ime_py26_preview(s, out, cap);
        ime_py26_reset(s);
        return out[0] != 0;
    }
    if (add_space_if_empty) {
        if (cap < 2) return 0;
        out[0] = ' ';
        out[1] = 0;
        return 1;
    }
    out[0] = 0;
    return 0;
}
