/*
 * ime_core.h — compact offline Chinese T9/pinyin engine for NanoApps.
 *
 * The engine keeps T9 composition separate from the host's text buffer.  It
 * indexes /Data/Dict/dict.txt once at first use (pinyin syllable table + hash
 * buckets), then every digit/option/backspace update is an O(bucket) lookup in
 * memory with no file I/O on the typing path.
 *
 * Reusable by any NanoApps RAW app: include this header and compile
 * ime_core.c together with the app.  A small host-side state (ime_t9_state_t)
 * holds one input session; the host appends committed UTF-8 text itself.
 */
#ifndef IME_CORE_H
#define IME_CORE_H

#include <stdint.h>

#define IME_T9_MAX_RAW          16
#define IME_T9_MAX_LOCKS        8
#define IME_T9_MAX_LOCKPY       8
#define IME_T9_MAX_OPTS         40
#define IME_T9_MAX_CANDS        64
#define IME_T9_CAND_BYTES       16
#define IME_T9_CAND_PY_BYTES    13
#define IME_T9_PAGE_SIZE        5
#define IME_PY26_MAX_RAW        16
#define IME_PY26_PAGE_SIZE      5

typedef struct {
    char     raw[IME_T9_MAX_RAW + 1];          /* T9 digits, 2..9 only */
    uint8_t  raw_len;

    uint8_t  lock_count;
    uint8_t  lock_digits[IME_T9_MAX_LOCKS];    /* digits consumed by each lock */
    char     lock_py[IME_T9_MAX_LOCKS][IME_T9_MAX_LOCKPY];

    uint8_t  sel_active;                       /* an option highlighted but not locked */
    uint8_t  sel_digits;
    char     sel_py[IME_T9_MAX_LOCKPY];

    uint8_t  opt_count;
    char     opts[IME_T9_MAX_OPTS][IME_T9_MAX_LOCKPY];
    int8_t   opt_sel;                          /* highlighted option, -1 when none */

    uint8_t  cand_count;
    char     cands[IME_T9_MAX_CANDS][IME_T9_CAND_BYTES];
    char     cand_py[IME_T9_MAX_CANDS][IME_T9_CAND_PY_BYTES];

    uint8_t  page;
} ime_t9_state_t;

/* 26-key full-pinyin state.  It reuses the same in-memory dictionary index as
 * T9; letters are unambiguous, so there are no digit locks or option rows. */
typedef struct {
    char     raw[IME_PY26_MAX_RAW + 1];
    uint8_t  raw_len;
    uint8_t  cand_count;
    char     cands[IME_T9_MAX_CANDS][IME_T9_CAND_BYTES];
    char     cand_py[IME_T9_MAX_CANDS][IME_T9_CAND_PY_BYTES];
    uint8_t  page;
} ime_py26_state_t;

/* Build the in-memory index from /Data/Dict/dict.txt.  Safe to call more than
 * once; only the first call does work.  Call at IME UI init, not per key. */
void ime_t9_ensure_index(void);
int  ime_t9_index_ready(void);
int  ime_t9_index_entries(void);
int  ime_t9_index_word_bytes(void);
int  ime_t9_index_build_ms(void);

void ime_t9_reset(ime_t9_state_t *s);
int  ime_t9_composing(const ime_t9_state_t *s);

/* Return 1 when composition changed. */
int  ime_t9_input_digit(ime_t9_state_t *s, char digit);
int  ime_t9_backspace(ime_t9_state_t *s);
int  ime_t9_tap_option(ime_t9_state_t *s, int option_index);
int  ime_t9_cycle_option(ime_t9_state_t *s);
int  ime_t9_lock_current(ime_t9_state_t *s);

/* Candidate paging.  Return 1 when the page changed. */
int  ime_t9_next_page(ime_t9_state_t *s);
int  ime_t9_page_count(const ime_t9_state_t *s);

/* Pending visual text: pinyin letters only, never raw T9 digits.  Shows the
 * first candidate's pinyin, else the locked/selected pinyin, else the first
 * syllable option. */
void ime_t9_preview(const ime_t9_state_t *s, char *out, int cap);

/* Commit one candidate (0-based index in the current candidate array). */
int  ime_t9_take_candidate(ime_t9_state_t *s, int candidate_index,
                           char *out, int cap);

/* Commit the first candidate of the current page; if none, commit the pending
 * preview.  When there is no composition, add_space_if_empty controls whether
 * " " is returned (the 选定/确认 keys use 1).  Always clears composition when
 * something was returned. */
int  ime_t9_take_first(ime_t9_state_t *s, int add_space_if_empty,
                       char *out, int cap);

/* 26-key pinyin (letters a-z) using the same dictionary index. */
void ime_py26_reset(ime_py26_state_t *s);
int  ime_py26_composing(const ime_py26_state_t *s);
int  ime_py26_input_letter(ime_py26_state_t *s, char letter);
int  ime_py26_backspace(ime_py26_state_t *s);
int  ime_py26_next_page(ime_py26_state_t *s);
int  ime_py26_page_count(const ime_py26_state_t *s);
void ime_py26_preview(const ime_py26_state_t *s, char *out, int cap);
int  ime_py26_take_candidate(ime_py26_state_t *s, int candidate_index,
                             char *out, int cap);
int  ime_py26_take_first(ime_py26_state_t *s, int add_space_if_empty,
                         char *out, int cap);

#endif /* IME_CORE_H */
