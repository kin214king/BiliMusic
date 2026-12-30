/*
 * BiliMusic for iPod nano 7 — RAW_SURFACE full-screen rewrite.
 *
 *   NanoNET req_http -> Bilibili 推荐 (ranking) / 热门 (popular) -> cover JPEG
 *   playurl (DASH audio) -> range-chunked fMP4 -> Helix AAC -> NanoNCM SFX ring
 *
 * Everything on screen is drawn by BiliMusic itself into the raw XRGB8888
 * framebuffer; text uses solely the RetailOS native font engine (rn_text_*,
 * regular weight, no LVGL, no bundled bitmap fonts).  Theme tokens and the
 * curated palettes follow Folio 7.
 *
 * Acknowledgements: with sincere thanks to Folio 7 / Reader Next
 * (wxhwxhwxh2002/nano7-reader) for the RAW_SURFACE drawing architecture,
 * native text rendering approach and theme system, and to NanoNCM
 * (NGF-ME/NanoNCM) for the NetEase Cloud Music client's design, UI and
 * interaction patterns that inspired much of this project.
 *
 * Playback is genuinely streamed: the first 96 KB byte-range (init + first
 * fragments) is enough to start decoding and feeding the audio queue while the
 * next ranges are still downloading.  The decoder is advanced in small
 * frame-paced slices, so the UI stays responsive; no worker thread and no
 * whole-file decode pass.
 */
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include "hb_sdk.h"
#include "hb_raw_surface.h"
#include "hb_heap.h"
#include "nanonet_client.h"
#include "aacdec.h"
#include "audio_out.h"
#include "rn_platform.h"
#include "rn_img_jpeg.h"
#include "biligfx.h"
#include "bili_icon_assets.h"
#include "bili_level_assets.h"
#include "bili_wbi.h"
#include "qrgen.h"

/* ---- heap/time shims for Helix + NanoNET client (SDK libc has no malloc) ---- */
void *malloc(size_t n) { return hb_os_alloc((uint32_t)n); }
void free(void *p) { if (p) hb_os_free(p); }
void *helix_malloc(int n) { return hb_os_alloc((uint32_t)n); }
void helix_free(void *p) { if (p) hb_os_free(p); }
int printf(const char *fmt, ...) { (void)fmt; return 0; }

/* NanoNET's heartbeat uses the free-running microsecond counter at 0x3c700484;
 * nano_ms/nano_sleep_ms must use the same clock and a blocking delay. */
#define HWTIMER_US (*(volatile uint32_t *)0x3c700484u)
uint32_t nano_ms(void) { return HWTIMER_US / 1000u; }
void nano_sleep_ms(uint32_t ms)
{
    if (ms == 0) ms = 1;
    ((void (*)(uint32_t, uint32_t))(0x0842b1dcu | 1u))(ms, 0);
}
void nano_malloc_release_all(void) { }

char *strstr(const char *h, const char *n)
{
    size_t nl = strlen(n);
    if (!nl) return (char *)h;
    for (; *h; h++) {
        size_t i = 0;
        while (i < nl && h[i] == n[i]) i++;
        if (i == nl) return (char *)h;
    }
    return NULL;
}

unsigned long strtoul(const char *s, char **end, int base)
{
    unsigned long v = 0;
    const char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p == '+') p++;
    if (base == 16 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;
    for (;; p++) {
        int d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * (unsigned long)base + (unsigned long)d;
    }
    if (end) *end = (char *)p;
    return v;
}

void nano_log_attach(nano_log_ring_t *ring) { (void)ring; }
void nano_log(const char *fmt, ...) { (void)fmt; }

/* ------------------------------------------------------------------------- */
#define APP_DIR        "/Data/BiliMusic"
#define COVER_DIR      "/Data/BiliMusic/covers"
#define PREFS_PATH     "/Data/BiliMusic/theme.bin"
#define AUTH_PATH      "/Data/BiliMusic/auth.txt"
#define FAV_PATH       "/Data/BiliMusic/favs.bin"
#define LOG_PATH       "/Data/BiliMusic/session.log"
#define TEST_MARKER    "/Data/BiliMusic/.selftest"
#define TEST2_MARKER   "/Data/BiliMusic/.selftest2"

#define RN_SCREEN_PIX  (RN_SCREEN_W * RN_SCREEN_H)
#define COVER_W        216
#define COVER_H        122
#define PLAYER_COVER   208
#define CARD_X         12
#define CARD_W         216
#define CARD_H         204
#define CARD_GAP       10
#define CARD_COVER_H   122
#define CARD_TITLE_Y   129
#define CARD_META_Y    174
#define LIST_TOP       90
#define MINI_H         44
#define FOOTER_H       48
#define MAX_ITEMS      32
#define FEED_REC       0
#define FEED_HOT       1
#define FEED_CAT       2
#define FEED_FAV       3
#define FEED_SEARCH    4
#define NUM_FEEDS      5
#define NORMAL_CACHE_SLOTS 3

#define CHUNK_BYTES    (96u * 1024u)
#define STREAM_CAP     (CHUNK_BYTES * 3u + 8192u)
#define MAX_CAND       4
#define CAND_LEN       1000
#define MAX_FRAG_SAMPLES 1024

#define PERSIST_DATA __attribute__((section(".data")))
#define DIAG_CAP       8192

enum { V_HOME = 0, V_PLAYER, V_LOGIN, V_THEMES, V_CHANNEL, V_SEARCH, V_COMMENTS, V_USER, V_COMMENT_EDIT };
enum { CK_NONE = 0, CK_CARD, CK_PLAYER };
enum {
    PS_IDLE = 0, PS_PLAYURL, PS_BUFFERING, PS_PLAYING,
    PS_PAUSED, PS_ENDED, PS_ERROR
};
enum { QR_IDLE = 0, QR_LOADING, QR_WAIT, QR_SCANNED, QR_EXPIRED, QR_ERROR, QR_OK };

typedef struct {
    char bvid[16];
    char cid[24];
    char aid[24];
    char title[140];
    char title1[148];
    char title2[148];
    char owner[48];
    char owner_mid[24];
    char pic[260];
    uint32_t duration;
    uint32_t view;
    uint8_t wrapped;
} bitem_t;

typedef struct {
    char bvid[16];
    char cid[24];
    char aid[24];
    char title[140];
    char owner[48];
    char owner_mid[24];
    char pic[260];
    uint32_t duration;
    uint32_t view;
} fav_disk_t;

typedef struct {
    const char *name;
    int rid;
    const char *query;      /* non-NULL: use Bilibili video search */
} bili_cat_t;

static const bili_cat_t k_cats[15] = {
    { "动画", 1, 0 },   { "音乐", 3, 0 },    { "ASMR", 0, "ASMR" },
    { "游戏", 4, 0 },   { "知识", 36, 0 },   { "科技", 188, 0 },
    { "生活", 160, 0 }, { "影视", 181, 0 },  { "娱乐", 5, 0 },
    { "鬼畜", 119, 0 }, { "舞蹈", 129, 0 },  { "美食", 211, 0 },
    { "纪录片", 177, 0 }, { "电影", 23, 0 }, { "电视剧", 11, 0 },
};

typedef struct {
    bitem_t items[MAX_ITEMS];
    int count;
    int page;
    int loaded;
    int loading;
    int has_more;
    int scroll;
    int vel;
    int req_id;
    int req_more;
    uint32_t req_t0;
    int err;
    char errmsg[72];
    uint32_t retry_at;
    int fallback;       /* ranking failed/empty -> use newlist */
    int rank_mode;      /* current request is legacy ranking */
} feed_t;

typedef struct {
    int active;
    int state;
    bitem_t item;
    int feed;
    int index;

    int playurl_req;
    uint32_t playurl_t0;
    int cid_req;
    uint32_t cid_t0;

    char cand[MAX_CAND][CAND_LEN];
    int ncand;
    int ci;

    int audio_req;
    uint32_t audio_req_start;
    uint32_t audio_req_t0;
    int audio_fails;             /* consecutive transient range failures */
    uint32_t audio_retry_at;
    uint32_t bytes_req;          /* next byte range / total requested */
    uint32_t bytes_loaded;       /* bytes appended to the stream buffer */
    int eof;
    int fail_retry;

    uint32_t buf_len;
    uint32_t bytes_consumed;

    int asc_ok;
    int ch, sr, aot;
    int ao_opened;

    int frag_ready;
    int frag_samples;
    uint32_t frag_sizes[MAX_FRAG_SAMPLES];
    uint32_t frag_total;

    int mdat_active;
    uint32_t mdat_box_len;
    uint32_t mdat_payload_len;
    uint32_t mdat_pos;
    int frag_idx;

    int dec_end;
    uint32_t submitted_frames;
    uint32_t start_ms;
    uint32_t paused_elapsed_ms;
    uint32_t last_log_ms;
    uint32_t buffering_since;
    int logged_start;

    char errmsg[64];
    /* interactive seek / likes / toast */
    uint32_t base_ms;
    int seek_phase;          /* 0 normal, 1 fetching init, 2 fetching audio at seek_off */
    uint32_t seek_off;
    uint32_t seek_init_len;
    uint32_t seek_target_ms;
    int liked;
    int like_known;
    int like_req;
    int like_pending;        /* desired state while a like request is in flight */
    int like_t0;
    /* coin (投币): state check + one 15 s grace window before committing */
    int coin_multiply;       /* 0..2 coins already given (archive/coins) */
    int coin_known;          /* state query completed successfully */
    int coin_state_req;      /* GET archive/coins in flight */
    uint32_t coin_state_t0;
    int coin_req;            /* POST coin/add in flight */
    uint32_t coin_req_t0;
    int coin_pending;        /* armed; POST is sent only after the grace window */
    uint32_t coin_deadline;
    uint32_t coin_last_tick; /* frame heartbeat: a gap cancels the pending coin */
    char coin_bvid[16];
    char coin_aid[24];
    char toast[48];
    uint32_t toast_until;
} player_t;

typedef struct {
    char bvid[16];
    uint8_t valid;
    uint16_t px[COVER_W * COVER_H];
    uint32_t avg;
} card_slot_t;

/* ---- app state ---- */
static int s_view = V_HOME;
static feed_t s_feeds[NUM_FEEDS];
static int s_tab = 0;
static int s_channel_cat = 0;
static int s_theme = 0, s_night = 0;
static int s_online = 0;
static int s_net_checked = 0;
static uint32_t s_net_t0;
static int s_force_redraw = 1;
static uint32_t s_last_paint_ms;
static int s_prev_down;
static int s_press_x, s_press_y, s_moved, s_drag_mode;
static int s_last_x, s_last_y;
static uint32_t s_last_move_ms;
static int s_move_vel;
static int s_prev_online;
static int s_pending_load;
static int s_cover_deferred_ms;

static uint32_t s_slot_lru[NORMAL_CACHE_SLOTS];
static uint32_t s_lru_clock;
static char s_cov_fail[8][16];
static int s_cov_nfail;
static int s_cov_kind;
static int s_cov_req;
static char s_cov_bvid[16];
static int s_cov_slot;
static uint32_t s_cov_t0;

static char s_player_bvid[16];
static uint8_t s_player_cover_ok;
static uint8_t s_player_cover_bad;
static uint32_t s_player_avg;
static uint16_t s_player_px[PLAYER_COVER * PLAYER_COVER];

static int s_logged_in;
static char s_cookie[768];
static char s_uname[48];
static char s_uid[24];
static int s_my_coins;
static int s_my_level;
static char s_buvid3[80];
static char s_buvid4[80];
static int s_buvid_req;
static uint32_t s_buvid_t0;

static int s_qr_state = QR_IDLE;
static char s_qr_url[320];
static char s_qr_key[80];
static int s_qr_size;
static uint32_t s_qr_next_poll;
static int s_qr_generate_req;
static int s_qr_poll_req;
static int s_nav_req;
static uint32_t s_qr_t0;
static int s_qr_poll_count;
/* WBI keys from nav + server clock (click/now) for signed comment posting */
static char s_wbi_mixin[40];
static unsigned long long s_wbi_epoch;
static uint32_t s_wbi_epoch_ms;
static int s_wbi_time_req;
static uint32_t s_wbi_time_t0;

static player_t s_player;
static int s_selftest_active;
static int s_selftest_done;
static int s_return_view = V_HOME;       /* player back target */
static int s_search_return = V_HOME;     /* search back target (independent of player) */

/* search + keyboard */
static char s_search_input[64];
static char s_search_query[64];
static int s_search_editing;
#define SEARCH_CAND_MAX 64
static char s_cands[SEARCH_CAND_MAX][24];
static int s_ncands;
static int s_cand_off;          /* paging offset: 20 candidates per page */
static char s_cand_for[32];
static char s_kb_key[8];

/* seek: sidx segment table of the current audio m4s */
#define MAX_SIDX_SEGS 8192
static uint32_t s_seg_off[MAX_SIDX_SEGS];
static uint32_t s_seg_ms[MAX_SIDX_SEGS];
static int s_seg_count;
static int s_sidx_ok;
static uint32_t s_sidx_timescale;
static int s_seek_dragging;
static uint32_t s_seek_preview_ms;

/* Bilibili favourites folder sync */
static char s_csrf[128];
static char s_fav_fid[24];
static int s_fav_folder_req;
static int s_fav_list_req;
static int s_fav_deal_req;
static uint32_t s_fav_t0;
static uint32_t s_fav_list_t0;
static uint32_t s_fav_deal_t0;
static char s_fav_err[72];
static int s_fav_deal_want;       /* 1 add, 0 remove while in flight */
static int s_fav_synced;
static int s_fav_folder_state;    /* 1 listing folders, 2 creating folder */
static uint32_t s_fav_retry_at;
static char s_fav_deal_bvid[16];
static bitem_t s_fav_deal_item;

/* comments */
#define MAX_COMMENTS 20
#define COMMENT_LINES 4
typedef struct {
    char user[28];
    char mid[24];
    char avatar[140];
    char lines[COMMENT_LINES][64];
    int nlines;
    int level;           /* -1 unknown, 0..7 */
    int av_state;        /* 0 none, 1 loading, 2 ready, 3 failed */
    uint32_t likes;
    uint32_t ctime;
    char rpid[24];       /* top-level comment id, used to post a reply */
} comment_t;
static comment_t s_comments[MAX_COMMENTS];
static int s_ncomments;
static int s_comment_scroll;
static int s_comment_vel;
static int s_comment_req;
static int s_comment_loaded;
static int s_comment_loading;
static uint32_t s_comment_t0;
static char s_comment_err[64];
static char s_comment_bvid[16];
static char s_comment_aid[24];
static char s_comment_up_mid[24];
static uint32_t s_comment_total;
static char s_comment_notice[64];
static uint32_t s_comment_notice_until;

/* comment composer (posting a top-level comment or replying to one) */
#define COMMENT_EDIT_MAX      400
#define COMMENT_PINYIN_MAX    24
#define COMMENT_EDIT_LINES    8
#define COMMENT_EDIT_LINE_CAP 96
static char s_cedit_text[COMMENT_EDIT_MAX + 1];
static char s_cedit_pinyin[COMMENT_PINYIN_MAX + 1];
static char s_cedit_cands[5][20];
static int s_cedit_ncands;
static char s_cedit_reply_rpid[24];
static char s_cedit_reply_user[28];
static int s_cedit_sending;
static int s_cedit_req;
static uint32_t s_cedit_t0;
static char s_cedit_err[96];
static char s_cedit_display[COMMENT_EDIT_MAX + COMMENT_PINYIN_MAX + 8];

#define AVATAR_PX 32
static uint16_t s_avatar_px[MAX_COMMENTS][AVATAR_PX * AVATAR_PX];
static int s_avatar_req;
static int s_avatar_cur = -1;
static uint32_t s_avatar_t0;

/* user profiles: own "我的" page, other users' home pages, uploaded videos */
#define MAX_UPLOADS      12
#define UPL_ROW_H        74
#define USER_BANNER_H    96
#define USER_AVATAR_X    16
#define USER_AVATAR_Y    60
#define USER_AVATAR_SZ   64
#define USER_STATS_Y     140
#define USER_BTN_Y       184
#define USER_LIST_TOP    244
#define UPL_COVER_W      88
#define UPL_COVER_H      50
#define UPL_SLOTS        4
typedef struct {
    char bvid[16];
    char aid[24];
    char title[96];
    char pic[220];
    char owner[48];
    uint32_t duration;
    uint32_t view;
    uint32_t danmaku;
    uint32_t created;
} upload_t;
static upload_t s_uploads[MAX_UPLOADS];
static int s_nuploads;
static int s_upl_state;        /* 0 none, 1 loading, 2 ready, 3 error */
static int s_upl_scroll;
static int s_upl_retry;
static char s_prof_mid[24];
static int s_prof_self;
static int s_prof_state;       /* 0 none, 1 loading, 2 ready, 3 error */
static int s_prof_req;
static uint32_t s_prof_t0;
static char s_prof_name[64], s_prof_sign[200], s_prof_avatar[220], s_prof_banner[220];
static int s_prof_level;
static long s_prof_att, s_prof_fans, s_prof_likes, s_prof_archives;
static int s_prof_vip, s_prof_vip_type, s_prof_following, s_prof_verified;
static char s_prof_err[48];
static int s_prof_img_req, s_prof_img_kind;
static uint32_t s_prof_img_t0;
static int s_prof_av_state, s_prof_bn_state;
static uint16_t s_prof_av_px[USER_AVATAR_SZ * USER_AVATAR_SZ];
static uint16_t s_prof_bn_px[RN_SCREEN_W * USER_BANNER_H];
static int s_prof_upl_req;
static uint32_t s_prof_upl_t0;
static int s_prof_follow_req, s_prof_follow_want;
static uint32_t s_prof_follow_t0;
static char s_prof_msg[40];
static uint32_t s_prof_msg_until;
static int s_user_return_view = V_HOME;
static int s_themes_return = V_HOME;
static uint16_t s_upl_px[UPL_SLOTS][UPL_COVER_W * UPL_COVER_H];
static char s_upl_slot_bvid[UPL_SLOTS][16];
static uint8_t s_upl_slot_ok[UPL_SLOTS];
static uint32_t s_upl_slot_lru[UPL_SLOTS];
static uint32_t s_upl_clock;
static int s_upl_cov_req, s_upl_cov_idx;
static uint32_t s_upl_cov_t0;
/* level of the current video's uploader (player page badge) */
static int s_up_req;
static uint32_t s_up_t0;
static char s_up_mid[24];
static int s_up_level = -1;

/* static buffers (BSS is cleared by the RAW runtime at every launch) */
static uint8_t s_stream[STREAM_CAP] __attribute__((aligned(8)));
static int16_t s_pcm[4096] __attribute__((aligned(8)));
static rn_jpg_dec_t s_jpg_dec;
static uint8_t s_qr_buf[qrcodegen_BUFFER_LEN_FOR_VERSION(12)];
static uint8_t s_qr_tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(12)];
static card_slot_t s_slots[NORMAL_CACHE_SLOTS];
static char s_diag[DIAG_CAP];
static int s_diag_len;
static char s_hdr_tmp[1600];
static char s_hdr_range[1600];
static char s_cand_tmp[CAND_LEN];
static char s_auth_buf[1400];
static char s_ck_tmp[2048];
static uint8_t s_fav_buf[8 + MAX_ITEMS * sizeof(fav_disk_t)];
static fav_disk_t s_fav_rec;

/* A Helix decoder owns OS-heap blocks.  Keep its pointer in .data so a cached
 * relaunch (which zeroes .bss) can still free the previous decoder. */
static HAACDecoder s_dec PERSIST_DATA = 0;

static nanonet_api_t *s_net;
static char s_net_err[96];

static int home_list_bottom(void);
static void feed_start_load(int kind, int more);
static int active_feed(void);
static void fav_poll(uint32_t now);
static void fav_cancel_reqs(void);
static void fav_start_sync(uint32_t now);
/* user profiles (implemented after the comments section) */
static void profile_cancel_reqs(void);
static void profile_on_logout(void);
static void profile_open_self(void);
static void profile_retry(void);
static void open_user(const char *mid, int self, int from_view);
static void up_level_start(const char *mid);
static void play_upload(int idx, int keep_log);
static void comment_post_reset(void);

static int tab_to_feed(int tab)
{
    if (tab == 0) return FEED_REC;
    if (tab == 1) return FEED_HOT;
    if (tab == 3) return FEED_FAV;
    return -1;
}
static int active_feed(void)
{
    if (s_view == V_HOME) return tab_to_feed(s_tab);
    if (s_view == V_CHANNEL) return FEED_CAT;
    if (s_view == V_SEARCH) return s_search_editing ? -1 : FEED_SEARCH;
    return -1;
}

/* ======================================================================== */
/* small utilities                                                          */
/* ======================================================================== */
static int gf_str_len(const char *s) { int n = 0; while (s && s[n]) n++; return n; }
static int gf_min(int a, int b) { return a < b ? a : b; }
static int gf_clamp(int v, int lo, int hi) { if (v < lo) return lo; if (v > hi) return hi; return v; }
static int gf_abs(int v) { return v < 0 ? -v : v; }

/* ======================================================================== */
/* diagnostic log to /Data/BiliMusic/session.log                            */
/* ======================================================================== */
static void diag_flush(void)
{
    if (s_diag_len > 0) hb_fs_write(LOG_PATH, s_diag, (uint32_t)s_diag_len);
}
static void diag_reset(void)
{
    s_diag_len = 0;
    s_diag[0] = 0;
}
static void diag_begin(const char *tag)
{
    if (s_diag_len > DIAG_CAP - 260) diag_reset();
    gf_append_u32(s_diag, DIAG_CAP, hb_time_uptime_ms());
    gf_append(s_diag, DIAG_CAP, " ");
    gf_append(s_diag, DIAG_CAP, tag);
    s_diag_len = gf_str_len(s_diag);
}
static void diag_kv(const char *k, uint32_t v)
{
    gf_append(s_diag, DIAG_CAP, " ");
    gf_append(s_diag, DIAG_CAP, k);
    gf_append(s_diag, DIAG_CAP, "=");
    gf_append_u32(s_diag, DIAG_CAP, v);
    s_diag_len = gf_str_len(s_diag);
}
static void diag_ks(const char *k, const char *v)
{
    gf_append(s_diag, DIAG_CAP, " ");
    gf_append(s_diag, DIAG_CAP, k);
    gf_append(s_diag, DIAG_CAP, "=");
    gf_append(s_diag, DIAG_CAP, v ? v : "");
    s_diag_len = gf_str_len(s_diag);
}
static void diag_end(void)
{
    if (s_diag_len < DIAG_CAP - 2) { s_diag[s_diag_len++] = '\n'; s_diag[s_diag_len] = 0; }
    diag_flush();
}
static void diag1(const char *tag, const char *a, uint32_t v)
{
    diag_begin(tag); if (a) diag_ks(a, ""); diag_kv("v", v); diag_end();
}

/* ======================================================================== */
/* filesystem / prefs / auth                                                */
/* ======================================================================== */
static void ensure_dirs(void)
{
    hb_fs_mkdir("/Data");
    hb_fs_mkdir(APP_DIR);
    hb_fs_mkdir(COVER_DIR);
}

static void prefs_save(void)
{
    uint8_t b[8];
    b[0] = 'B'; b[1] = 'M'; b[2] = 'T'; b[3] = 'H';
    b[4] = (uint8_t)s_theme;
    b[5] = (uint8_t)s_night;
    b[6] = 1; b[7] = 0;
    hb_fs_write(PREFS_PATH, b, 8);
}
static void prefs_load(void)
{
    uint8_t b[8];
    uint32_t n = hb_fs_read(PREFS_PATH, b, 8);
    if (n == 8 && b[0] == 'B' && b[1] == 'M' && b[2] == 'T' && b[3] == 'H') {
        if (b[4] < 4) s_theme = b[4];
        if (b[5] <= 1) s_night = b[5];
    }
    if (s_theme < 0 || s_theme > 3) s_theme = 0;
    if (s_night < 0 || s_night > 1) s_night = 0;
}
static inline const bili_palette_t *pal(void)
{
    return &k_bili_palettes[s_theme < 4 ? s_theme : 0][s_night ? 1 : 0];
}

/* Verified S5L watchdog reset (same register sequence as tools/device_reboot.py).
 * Used ONLY by the one-shot self-test after all screenshots/logs are flushed, so
 * the test device comes back to Home with USB mass storage mounted. */
__attribute__((noreturn, noinline))
static void board_watchdog_reset(void)
{
    __asm__ volatile(
        "cpsid if\n\t"
        "mov.w r0, #0x3c800000\n\t"
        "mov.w r1, #0x100000\n\t"
        "str r1, [r0]\n\t"
        "dsb sy\n\t"
        "1: b 1b\n\t"
    );
    __builtin_unreachable();
}

static void auth_clear_files(void)
{
    char b[1] = { 0 };
    hb_fs_write(AUTH_PATH, b, 0);
    hb_fs_remove(AUTH_PATH);
}
static void auth_save(void)
{
    char *buf = s_auth_buf;
    buf[0] = 0;
    gf_append(buf, sizeof s_auth_buf, "cookie="); gf_append(buf, sizeof s_auth_buf, s_cookie); gf_append(buf, sizeof s_auth_buf, "\n");
    gf_append(buf, sizeof s_auth_buf, "uname="); gf_append(buf, sizeof s_auth_buf, s_uname); gf_append(buf, sizeof s_auth_buf, "\n");
    gf_append(buf, sizeof s_auth_buf, "uid="); gf_append(buf, sizeof s_auth_buf, s_uid); gf_append(buf, sizeof s_auth_buf, "\n");
    hb_fs_write(AUTH_PATH, buf, (uint32_t)gf_str_len(buf));
}

/* Extract name=value from a Cookie header string ("a=1; b=2"). */
static int cookie_get_value(const char *cookie, const char *key, char *out, int cap)
{
    out[0] = 0;
    if (!cookie || !cookie[0]) return 0;
    int kl = gf_str_len(key);
    const char *p = cookie;
    while (*p) {
        while (*p == ' ' || *p == ';' || *p == '\\t') p++;
        if (p + kl < p + gf_str_len(p) && !strncmp(p, key, (size_t)kl) && p[kl] == '=') {
            p += kl + 1;
            int k = 0;
            while (*p && *p != ';' && k < cap - 1) out[k++] = *p++;
            out[k] = 0;
            return k > 0;
        }
        const char *semi = strchr(p, ';');
        if (!semi) break;
        p = semi + 1;
    }
    return 0;
}

static void auth_load(void)
{
    char *buf = s_auth_buf;
    uint32_t n = hb_fs_exists(AUTH_PATH) ? hb_fs_read(AUTH_PATH, buf, sizeof s_auth_buf - 1) : 0;
    if (!n) { s_logged_in = 0; return; }
    buf[n] = 0;
    int i = 0;
    while (i < (int)n) {
        int j = i;
        while (j < (int)n && buf[j] != '\n') j++;
        int len = j - i;
        if (len > 0 && buf[i + len - 1] == '\r') len--;
        if (len > 7 && !strncmp(buf + i, "cookie=", 7)) {
            gf_copy(s_cookie, sizeof s_cookie, ""); int k = 0;
            for (int p = i + 7; p < i + len && k < (int)sizeof s_cookie - 1; p++) s_cookie[k++] = buf[p];
            s_cookie[k] = 0;
        } else if (len > 6 && !strncmp(buf + i, "uname=", 6)) {
            int k = 0; for (int p = i + 6; p < i + len && k < (int)sizeof s_uname - 1; p++) s_uname[k++] = buf[p];
            s_uname[k] = 0;
        } else if (len > 4 && !strncmp(buf + i, "uid=", 4)) {
            int k = 0; for (int p = i + 4; p < i + len && k < (int)sizeof s_uid - 1; p++) s_uid[k++] = buf[p];
            s_uid[k] = 0;
        }
        i = j + 1;
    }
    s_logged_in = (s_cookie[0] != 0);
    if (s_logged_in && !s_uname[0]) gf_copy(s_uname, sizeof s_uname, "B 站用户");
    cookie_get_value(s_cookie, "bili_jct", s_csrf, sizeof s_csrf);
}

/* ======================================================================== */
/* request headers and NanoNET discovery                                    */
/* ======================================================================== */
static const char *HDR_UA =
    "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36\r\n";

static const char *build_headers_ref(char *out, int cap, const char *extra, const char *referer)
{
    out[0] = 0;
    gf_append(out, cap, "Referer: ");
    gf_append(out, cap, referer && referer[0] ? referer : "https://www.bilibili.com/");
    gf_append(out, cap, "\r\n");
    gf_append(out, cap, HDR_UA);
    if (s_cookie[0] && s_logged_in) {
        gf_append(out, cap, "Cookie: ");
        gf_append(out, cap, s_cookie);
        if (s_buvid3[0]) { gf_append(out, cap, "; buvid3="); gf_append(out, cap, s_buvid3); }
        if (s_buvid4[0]) { gf_append(out, cap, "; buvid4="); gf_append(out, cap, s_buvid4); }
        gf_append(out, cap, "\r\n");
    } else if (s_buvid3[0]) {
        gf_append(out, cap, "Cookie: buvid3=");
        gf_append(out, cap, s_buvid3);
        if (s_buvid4[0]) { gf_append(out, cap, "; buvid4="); gf_append(out, cap, s_buvid4); }
        gf_append(out, cap, "\r\n");
    }
    if (extra && extra[0]) gf_append(out, cap, extra);
    return out;
}
static const char *build_headers(char *out, int cap, const char *extra)
{
    return build_headers_ref(out, cap, extra, "https://www.bilibili.com/");
}
static const char *req_headers(void) { return build_headers(s_hdr_tmp, sizeof s_hdr_tmp, NULL); }

static nanonet_api_t *find_live_service(void)
{
    char buf[48];
    uint32_t n = hb_fs_exists(NANONET_LOC_PATH) ? hb_fs_read(NANONET_LOC_PATH, buf, sizeof buf - 1) : 0;
    if (!n) return NULL;
    buf[n] = 0;
    char *end;
    uint32_t addr = (uint32_t)strtoul(buf, &end, 16);
    uint32_t nonce = (uint32_t)strtoul(end, NULL, 16);
    if (addr < 0x08000000u || addr >= 0x0c000000u - sizeof(nanonet_api_t) || (addr & 3u)) return NULL;
    nanonet_api_t *a = (nanonet_api_t *)(uintptr_t)addr;
    if (a->magic != NANONET_MAGIC || a->self != a || a->nonce != nonce) return NULL;
    if (a->version < NANONET_VERSION || a->size < sizeof(nanonet_api_t)) return NULL;
    /* Wait longer than the old 150 ms so a busy service is never mistaken for
     * a dead one (loading a second NanoNET would restart Bluetooth). */
    for (int i = 0; i < 8; i++) {
        uint32_t a1 = a->alive_ms;
        nano_sleep_ms(120);
        uint32_t a2 = a->alive_ms;
        if (a1 != a2) return a;
    }
    return NULL;
}

static int net_try_connect(void)
{
    if (s_net) return 1;
    const char *err = NULL;
    s_net_err[0] = 0;
    s_net = find_live_service();
    if (!s_net) s_net = nanonet_connect(&err);
    if (!s_net) {
        gf_copy(s_net_err, sizeof s_net_err, err ? err : "NanoNET 不可用");
        return 0;
    }
    nano_log_attach(s_net->log);
    s_net->bt_auto_connect();
    s_net_checked = 0;
    diag_begin("NET_INIT"); diag_kv("net_ver", s_net->version); diag_end();
    return 1;
}

static void net_poll_status(uint32_t now)
{
    if (!s_net) return;
    if (!s_net_checked || now - s_net_t0 >= 800u) {
        s_net_t0 = now;
        s_net_checked = 1;
        nn_bt_status_t st;
        memset(&st, 0, sizeof st);
        s_net->bt_get_status(&st);
        int on = (st.state == NN_BT_ONLINE) ? 1 : 0;
        if (on != s_online) {
            s_online = on;
            diag_begin("NET"); diag_kv("online", (uint32_t)on); diag_kv("state", (uint32_t)st.state); diag_end();
            if (on) s_pending_load = 1;
            s_force_redraw = 1;
        }
        int act = active_feed();
        if (on && s_pending_load && act >= 0 && !s_feeds[act].loading) {
            s_pending_load = 0;
            if (act != FEED_FAV && !s_feeds[act].loaded && !s_feeds[act].err)
                feed_start_load(act, 0);
        }
    }
}

/* ======================================================================== */
/* tiny JSON helpers (bounded searches + UTF-8 escapes)                     */
/* ======================================================================== */
static const char *jr_in(const char *a, const char *b, const char *needle)
{
    const char *p = strstr(a, needle);
    return (p && p < b) ? p : NULL;
}

/* Decode a JSON string; supports \" \\ \/ \b \f \n \r \t and BMP \uXXXX. */
static int json_decode_string(const char **pq, char *out, int outsz)
{
    const char *u = *pq;
    if (*u != '"') return 0;
    u++;
    int k = 0;
    while (*u && *u != '"') {
        if (*u == '\\') {
            u++;
            if (*u == 'u' || *u == 'U') {
                int cp = 0, ok = 1;
                for (int i = 1; i <= 4; i++) {
                    int c = u[i], d;
                    if (c >= '0' && c <= '9') d = c - '0';
                    else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
                    else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
                    else { ok = 0; break; }
                    cp = cp * 16 + d;
                }
                if (ok) {
                    u += 5;
                    if (cp == 0) continue;
                    if (cp < 0x80) { if (k < outsz - 1) out[k++] = (char)cp; }
                    else if (cp < 0x800) {
                        if (k < outsz - 2) {
                            out[k++] = (char)(0xC0 | (cp >> 6));
                            out[k++] = (char)(0x80 | (cp & 0x3F));
                        }
                    } else {
                        if (k < outsz - 3) {
                            out[k++] = (char)(0xE0 | (cp >> 12));
                            out[k++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                            out[k++] = (char)(0x80 | (cp & 0x3F));
                        }
                    }
                    continue;
                }
            }
            if (*u == '"' || *u == '\\' || *u == '/') {
                if (k < outsz - 1) out[k++] = *u;
                u++;
                continue;
            }
            if (*u == 'b') { if (k < outsz - 1) out[k++] = '\b'; u++; continue; }
            if (*u == 'f') { if (k < outsz - 1) out[k++] = '\f'; u++; continue; }
            if (*u == 'n') { if (k < outsz - 1) out[k++] = '\n'; u++; continue; }
            if (*u == 'r') { if (k < outsz - 1) out[k++] = '\r'; u++; continue; }
            if (*u == 't') { if (k < outsz - 1) out[k++] = '\t'; u++; continue; }
            if (*u) { if (k < outsz - 1) out[k++] = *u; u++; }
            continue;
        }
        if (k < outsz - 1) out[k++] = *u;
        u++;
    }
    out[k] = 0;
    if (*u == '"') u++;
    *pq = u;
    return k;
}

static int jr_str(const char *a, const char *b, const char *key, char *out, int outsz)
{
    char needle[40];
    needle[0] = 0;
    gf_append(needle, sizeof needle, "\"");
    gf_append(needle, sizeof needle, key);
    gf_append(needle, sizeof needle, "\":\"");
    const char *p = jr_in(a, b, needle);
    if (!p) { if (outsz) out[0] = 0; return 0; }
    p += gf_str_len(needle) - 1;
    return json_decode_string(&p, out, outsz) > 0;
}

static long jr_num(const char *a, const char *b, const char *key)
{
    char needle[40];
    needle[0] = 0;
    gf_append(needle, sizeof needle, "\"");
    gf_append(needle, sizeof needle, key);
    gf_append(needle, sizeof needle, "\":");
    const char *p = jr_in(a, b, needle);
    if (!p) return -1;
    p += gf_str_len(needle);
    while (*p == ' ') p++;
    char *end;
    unsigned long v = strtoul(p, &end, 10);
    if (end == p) return -1;
    return (long)v;
}

/* ======================================================================== */
/* feed parsing and requests                                                */
/* ======================================================================== */
static void wrap_item(bitem_t *it)
{
    if (it->wrapped) return;
    it->wrapped = 1;
    it->title1[0] = 0;
    it->title2[0] = 0;
    if (!it->title[0]) gf_copy(it->title, sizeof it->title, "（无标题）");
    const int maxw = CARD_W - 22;
    int fullw = 0;
    rn_text_measure(it->title, RN_FONT_LG, false, &fullw, 0);
    if (fullw <= maxw) {
        gf_copy(it->title1, sizeof it->title1, it->title);
        return;
    }
    int len = gf_str_len(it->title);
    int ncp = 0;
    /* Byte offsets of each codepoint. */
    static uint8_t cp_off[192];
    ncp = 0;
    for (int i = 0; i < len && ncp < 190; i++) {
        if (((unsigned char)it->title[i] & 0xC0) != 0x80) cp_off[ncp++] = (uint8_t)i;
    }
    cp_off[ncp] = (uint8_t)len;
    int lo = 1, hi = ncp - 1, best = 0;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        int cut = cp_off[mid];
        char tmp[156];
        int n = cut < 152 ? cut : 152;
        memcpy(tmp, it->title, (size_t)n); tmp[n] = 0;
        int w = 0;
        rn_text_measure(tmp, RN_FONT_LG, false, &w, 0);
        if (w <= maxw) { best = mid; lo = mid + 1; } else hi = mid - 1;
    }
    if (best < 1) best = 1;
    int cut = cp_off[best];
    while (cut > 0 && it->title[cut - 1] == ' ') cut--;
    if (cut > (int)sizeof it->title1 - 1) cut = (int)sizeof it->title1 - 1;
    memcpy(it->title1, it->title, (size_t)cut); it->title1[cut] = 0;
    const char *rest = it->title + cut;
    while (*rest == ' ') rest++;
    if (*rest) rn_utf8_fit_ellipsis(rest, RN_FONT_LG, false, maxw, it->title2);
}

/* Numeric JSON field (or a number encoded as a decimal string) inside [s,e). */
static int extract_num_field(const char *s, const char *e, const char *key, char *out, int cap)
{
    char needle[32];
    needle[0] = 0;
    gf_append(needle, sizeof needle, "\"");
    gf_append(needle, sizeof needle, key);
    gf_append(needle, sizeof needle, "\":");
    const char *p = jr_in(s, e, needle);
    if (!p) { if (cap) out[0] = 0; return 0; }
    p += gf_str_len(needle);
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '"') p++;
    int k = 0;
    while (*p >= '0' && *p <= '9' && k < cap - 1 && p < e) out[k++] = *p++;
    out[k] = 0;
    return k > 0;
}

static uint32_t parse_duration_text(const char *s)
{
    uint32_t parts[3] = { 0, 0, 0 };
    int n = 0;
    while (*s && n < 3) {
        if (*s >= '0' && *s <= '9') {
            uint32_t v = 0;
            while (*s >= '0' && *s <= '9') { v = v * 10u + (uint32_t)(*s - '0'); s++; }
            parts[n++] = v;
        } else s++;
    }
    if (n == 3) return parts[0] * 3600u + parts[1] * 60u + parts[2];
    if (n == 2) return parts[0] * 60u + parts[1];
    return n == 1 ? parts[0] : 0;
}

/* Strip search-result highlight tags and basic HTML entities in place. */
static void html_clean(char *s)
{
    char *d = s;
    int tag = 0;
    for (const char *p = s; *p; p++) {
        if (*p == '<') { tag = 1; continue; }
        if (*p == '>') { tag = 0; continue; }
        if (!tag) *d++ = *p;
    }
    *d = 0;
    /* entities: &amp; &quot; &#39; &lt; &gt; &nbsp; */
    d = s;
    for (const char *p = s; *p; ) {
        const char *rep = 0; int skip = 0;
        if (!strncmp(p, "&amp;", 5)) { rep = "&"; skip = 5; }
        else if (!strncmp(p, "&quot;", 6)) { rep = "\""; skip = 6; }
        else if (!strncmp(p, "&#39;", 5)) { rep = "'"; skip = 5; }
        else if (!strncmp(p, "&lt;", 4)) { rep = "<"; skip = 4; }
        else if (!strncmp(p, "&gt;", 4)) { rep = ">"; skip = 4; }
        else if (!strncmp(p, "&nbsp;", 6)) { rep = " "; skip = 6; }
        if (rep) { *d++ = *rep; p += skip; } else *d++ = *p++;
    }
    *d = 0;
}

static int parse_item_obj(const char *s, const char *e, bitem_t *it)
{
    memset(it, 0, sizeof *it);
    if (!jr_str(s, e, "bvid", it->bvid, sizeof it->bvid)) return 0;
    if (it->bvid[0] != 'B') return 0;
    extract_num_field(s, e, "cid", it->cid, sizeof it->cid);
    extract_num_field(s, e, "aid", it->aid, sizeof it->aid);
    jr_str(s, e, "title", it->title, sizeof it->title);
    html_clean(it->title);
    jr_str(s, e, "pic", it->pic, sizeof it->pic);
    if (!it->pic[0]) jr_str(s, e, "cover", it->pic, sizeof it->pic);
    const char *o = jr_in(s, e, "\"owner\":{");
    const char *upo = jr_in(s, e, "\"upper\":{");
    if (o) jr_str(o, e, "name", it->owner, sizeof it->owner);
    if (!it->owner[0]) jr_str(s, e, "author", it->owner, sizeof it->owner);
    if (upo) extract_num_field(upo, e, "mid", it->owner_mid, sizeof it->owner_mid);
    if (!it->owner_mid[0] && o) extract_num_field(o, e, "mid", it->owner_mid, sizeof it->owner_mid);
    if (!it->owner_mid[0]) extract_num_field(s, e, "mid", it->owner_mid, sizeof it->owner_mid);
    long du = jr_num(s, e, "duration");
    if (du > 0) it->duration = (uint32_t)du;
    else {
        char ds[16]; ds[0] = 0;
        if (jr_str(s, e, "duration", ds, sizeof ds)) it->duration = parse_duration_text(ds);
    }
    const char *st = jr_in(s, e, "\"stat\":{");
    if (st) {
        long v = jr_num(st, e, "view");
        if (v > 0) it->view = (uint32_t)v;
    }
    if (!it->view) {
        long pv = jr_num(s, e, "play");
        if (pv > 0) it->view = (uint32_t)pv;
    }
    if (!it->owner[0]) gf_copy(it->owner, sizeof it->owner, "UP 主");
    return it->title[0] != 0;
}

static int feed_has_bvid(feed_t *f, const char *bvid)
{
    for (int i = 0; i < f->count; i++) if (!strcmp(f->items[i].bvid, bvid)) return 1;
    return 0;
}

/* Parse data.list[] (popular) or data.archives[] (newlist).  Returns number
 * added, or -1 for an API-level error. */
static int parse_feed_body(feed_t *f, const char *json, int more)
{
    long code = jr_num(json, json + strlen(json), "code");
    if (code != 0) {
        char msg[64];
        msg[0] = 0;
        jr_str(json, json + strlen(json), "message", msg, sizeof msg);
        if (!msg[0]) gf_copy(msg, sizeof msg, "接口返回错误");
        if (f->errmsg[0]) { /* keep */ }
        gf_copy(f->errmsg, sizeof f->errmsg, msg);
        (void)code;
        return -1;
    }
    int is_search = (f == &s_feeds[FEED_SEARCH]) ||
                    (f == &s_feeds[FEED_CAT] && s_channel_cat >= 0 && s_channel_cat < 15 &&
                     k_cats[s_channel_cat].query != 0);
    const char *p = is_search ? strstr(json, "\"result\":[") : 0;
    if (!p) p = strstr(json, "\"archives\":[");
    if (!p) p = strstr(json, "\"list\":[");
    if (!p) return 0;
    p = strchr(p, '[') + 1;
    int added = 0;
    while (*p && f->count < MAX_ITEMS) {
        if (*p == '{') {
            const char *s = p;
            int depth = 0, instr = 0;
            while (*p) {
                char c = *p;
                if (instr) { if (c == '\\' && p[1]) p++; else if (c == '"') instr = 0; }
                else if (c == '"') instr = 1;
                else if (c == '{') depth++;
                else if (c == '}') { depth--; if (!depth) { p++; break; } }
                p++;
            }
            const char *e = p;
            bitem_t *dst = &f->items[f->count];
            if (parse_item_obj(s, e, dst)) {
                if (!feed_has_bvid(f, dst->bvid)) {
                    f->count++;
                    added++;
                }
            }
            continue;
        }
        if (*p == ']') break;
        p++;
    }
    (void)more;
    return added;
}

static void url_encode(const char *in, char *out, int cap)
{
    static const char hex[] = "0123456789ABCDEF";
    int k = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && k < cap - 4; p++) {
        unsigned char c = *p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out[k++] = (char)c;
        } else if (c == ' ') {
            out[k++] = '+';
        } else {
            out[k++] = '%';
            out[k++] = hex[c >> 4];
            out[k++] = hex[c & 15];
        }
    }
    out[k] = 0;
}

static int feed_is_search(int kind)
{
    if (kind == FEED_SEARCH) return 1;
    if (kind == FEED_CAT && s_channel_cat >= 0 && s_channel_cat < 15 && k_cats[s_channel_cat].query)
        return 1;
    return 0;
}

static void feed_start_load(int kind, int more)
{
    feed_t *f = &s_feeds[kind];
    if (kind == FEED_FAV) return;
    if (!s_net || f->loading) return;
    if (more && !f->has_more) return;
    uint32_t now = hb_time_uptime_ms();
    char url[360];
    url[0] = 0;
    int pn = more ? f->page + 1 : 1;
    int is_search = feed_is_search(kind);
    int rid = 0;
    if (kind == FEED_CAT) {
        if (s_channel_cat < 0 || s_channel_cat >= 15) s_channel_cat = 0;
        rid = k_cats[s_channel_cat].rid;
    }
    if (kind == FEED_HOT) {
        f->rank_mode = 0;
        gf_copy(url, sizeof url, "https://api.bilibili.com/x/web-interface/popular?pn=");
        gf_append_u32(url, sizeof url, (uint32_t)pn);
        gf_append(url, sizeof url, "&ps=20");
    } else if (is_search) {
        f->rank_mode = 0;
        const char *kw = (kind == FEED_CAT) ? k_cats[s_channel_cat].query : s_search_query;
        char enc[200];
        url_encode(kw ? kw : "ASMR", enc, sizeof enc);
        gf_copy(url, sizeof url, "https://api.bilibili.com/x/web-interface/wbi/search/type?search_type=video&keyword=");
        gf_append(url, sizeof url, enc);
        gf_append(url, sizeof url, "&page=");
        gf_append_u32(url, sizeof url, (uint32_t)pn);
        gf_append(url, sizeof url, "&order=totalrank&page_size=20");
    } else if (f->fallback) {
        f->rank_mode = 0;
        gf_copy(url, sizeof url, "https://api.bilibili.com/x/web-interface/newlist?rid=");
        gf_append_u32(url, sizeof url, (uint32_t)rid);
        gf_append(url, sizeof url, "&pn=");
        gf_append_u32(url, sizeof url, (uint32_t)pn);
        gf_append(url, sizeof url, "&ps=20");
    } else {
        /* Legacy ranking carries author/play and a clean 100-item list; it is
         * the closest match to Bilibili's featured feeds.  Some categories
         * return an empty list, in which case poll_feeds falls back to newlist. */
        f->rank_mode = 1;
        gf_copy(url, sizeof url, "https://api.bilibili.com/x/web-interface/ranking?rid=");
        gf_append_u32(url, sizeof url, (uint32_t)rid);
        gf_append(url, sizeof url, "&day=3&type=all");
    }
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 25000;
    o.max_body = 512u * 1024u;
    f->loading = 1;
    f->req_more = more ? 1 : 0;
    f->req_t0 = now;
    f->err = 0;
    f->errmsg[0] = 0;
    f->req_id = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
    if (f->req_id < 0) {
        f->loading = 0; f->err = -1;
        gf_copy(f->errmsg, sizeof f->errmsg, "网络请求失败");
    } else {
        diag_begin("FEED_REQ"); diag_kv("kind", (uint32_t)kind); diag_kv("more", (uint32_t)(more ? 1 : 0));
        diag_kv("rank", (uint32_t)f->rank_mode); diag_kv("id", (uint32_t)f->req_id); diag_end();
    }
    s_force_redraw = 1;
}

static void poll_feeds(uint32_t now)
{
    if (!s_net) return;
    /* Recover automatically once the Bluetooth PAN link comes online, and
     * retry failed initial list loads with a few seconds of backoff. */
    int active = -1;
    if (s_view == V_HOME) active = (s_tab == 0) ? FEED_REC : (s_tab == 1 ? FEED_HOT : (s_tab == 3 ? FEED_FAV : -1));
    else if (s_view == V_CHANNEL) active = FEED_CAT;
    else if (s_view == V_SEARCH && !s_search_editing) active = FEED_SEARCH;
    for (int k = 0; k < NUM_FEEDS; k++) {
        feed_t *f = &s_feeds[k];
        if (k == active && k != FEED_FAV && s_online && !f->loaded && !f->loading && f->req_id <= 0) {
            if (f->err && f->retry_at && now >= f->retry_at) {
                f->err = 0; f->errmsg[0] = 0; f->retry_at = 0;
                feed_start_load(k, 0);
            } else if (!f->err && !f->retry_at) {
                feed_start_load(k, 0);
            }
        }
    }
    for (int k = 0; k < NUM_FEEDS; k++) {
        feed_t *f = &s_feeds[k];
        if (f->req_id <= 0) continue;
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(f->req_id, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - f->req_t0) > 35000) {
                s_net->req_free(f->req_id); f->req_id = 0; f->loading = 0;
                if (f->rank_mode && !f->fallback) {
                    f->rank_mode = 0; f->fallback = 1;
                    feed_start_load(k, f->req_more);
                } else {
                    f->err = -1; gf_copy(f->errmsg, sizeof f->errmsg, "请求超时");
                }
                s_force_redraw = 1;
            }
            continue;
        }
        int id = f->req_id;
        f->req_id = 0;
        f->loading = 0;
        int more = f->req_more;
        int was_rank = f->rank_mode;
        if (st != NN_REQ_DONE || status != 200) {
            s_net->req_free(id);
            if (was_rank) {
                f->rank_mode = 0; f->fallback = 1; f->err = 0; f->errmsg[0] = 0;
                feed_start_load(k, more);
                continue;
            }
            if (st != NN_REQ_DONE) {
                f->err = -1;
                gf_copy(f->errmsg, sizeof f->errmsg, s_net->strerror(status));
                if (!f->errmsg[0]) gf_copy(f->errmsg, sizeof f->errmsg, "网络连接失败");
            } else {
                f->err = -2;
                gf_copy(f->errmsg, sizeof f->errmsg, "服务器返回错误");
            }
            f->retry_at = now + 3000u;
            diag_begin("FEED_FAIL"); diag_kv("kind", (uint32_t)k); diag_kv("status", (uint32_t)status); diag_end();
            s_force_redraw = 1;
            continue;
        }
        int added = parse_feed_body(f, body, more);
        s_net->req_free(id);
        if (was_rank && added <= 0) {
            /* category not ranked / risk-control: transparently use newlist */
            f->rank_mode = 0; f->fallback = 1; f->err = 0; f->errmsg[0] = 0;
            diag_begin("FEED_FALLBACK"); diag_kv("kind", (uint32_t)k); diag_kv("added", (uint32_t)(added < 0 ? 0 : added)); diag_end();
            feed_start_load(k, more);
            s_force_redraw = 1;
            continue;
        }
        if (added < 0) {
            f->err = -3;
            gf_copy(f->errmsg, sizeof f->errmsg, "接口返回错误");
            f->retry_at = now + 4000u;
            diag_begin("FEED_API"); diag_kv("kind", (uint32_t)k); diag_kv("err", 1); diag_end();
            s_force_redraw = 1;
            continue;
        }
        f->err = 0; f->errmsg[0] = 0;
        f->loaded = 1;
        if (!more) f->page = 1; else f->page++;
        f->has_more = (was_rank || k == FEED_FAV) ? 0 : ((f->count < MAX_ITEMS && added > 0) ? 1 : 0);
        if (!more) { f->scroll = 0; f->vel = 0; }
        diag_begin("FEED_OK"); diag_kv("kind", (uint32_t)k); diag_kv("count", (uint32_t)f->count);
        diag_kv("page", (uint32_t)f->page); diag_kv("rank", (uint32_t)was_rank); diag_end();
        s_force_redraw = 1;
    }
}

/* ======================================================================== */
/* local favourites (persisted in /Data/BiliMusic/favs.bin)                  */
/* ======================================================================== */
static int fav_find(const char *bvid)
{
    feed_t *f = &s_feeds[FEED_FAV];
    for (int i = 0; i < f->count; i++)
        if (!strcmp(f->items[i].bvid, bvid)) return i;
    return -1;
}

static void fav_save(void)
{
    feed_t *f = &s_feeds[FEED_FAV];
    if (!hb_fs_stream_open(FAV_PATH)) return;
    uint32_t hdr[2];
    hdr[0] = 0x46415633u;    /* 'FAV3' (adds owner_mid) */
    hdr[1] = (uint32_t)f->count;
    hb_fs_stream_write(hdr, 8);
    for (int i = 0; i < f->count; i++) {
        const bitem_t *it = &f->items[i];
        memset(&s_fav_rec, 0, sizeof s_fav_rec);
        gf_copy(s_fav_rec.bvid, sizeof s_fav_rec.bvid, it->bvid);
        gf_copy(s_fav_rec.cid, sizeof s_fav_rec.cid, it->cid);
        gf_copy(s_fav_rec.aid, sizeof s_fav_rec.aid, it->aid);
        gf_copy(s_fav_rec.title, sizeof s_fav_rec.title, it->title);
        gf_copy(s_fav_rec.owner, sizeof s_fav_rec.owner, it->owner);
        gf_copy(s_fav_rec.owner_mid, sizeof s_fav_rec.owner_mid, it->owner_mid);
        gf_copy(s_fav_rec.pic, sizeof s_fav_rec.pic, it->pic);
        s_fav_rec.duration = it->duration;
        s_fav_rec.view = it->view;
        hb_fs_stream_write(&s_fav_rec, (uint32_t)sizeof s_fav_rec);
    }
    hb_fs_stream_close();
}

static void fav_load(void)
{
    feed_t *f = &s_feeds[FEED_FAV];
    f->count = 0;
    f->loaded = 1;
    f->has_more = 0;
    f->err = 0;
    f->errmsg[0] = 0;
    if (!hb_fs_exists(FAV_PATH)) return;
    uint32_t n = hb_fs_read(FAV_PATH, s_fav_buf, (uint32_t)sizeof s_fav_buf);
    if (n < 8) return;
    uint32_t hdr[2];
    memcpy(hdr, s_fav_buf, 8);
    if (hdr[0] != 0x46415633u) return;
    uint32_t cnt = hdr[1];
    if (cnt > MAX_ITEMS) cnt = MAX_ITEMS;
    if (8u + cnt * (uint32_t)sizeof(fav_disk_t) > n) cnt = (n - 8u) / (uint32_t)sizeof(fav_disk_t);
    for (uint32_t i = 0; i < cnt; i++) {
        const fav_disk_t *d = (const fav_disk_t *)(s_fav_buf + 8 + i * sizeof(fav_disk_t));
        if (!d->bvid[0]) continue;
        bitem_t *it = &f->items[f->count];
        memset(it, 0, sizeof *it);
        gf_copy(it->bvid, sizeof it->bvid, d->bvid);
        gf_copy(it->cid, sizeof it->cid, d->cid);
        gf_copy(it->aid, sizeof it->aid, d->aid);
        gf_copy(it->title, sizeof it->title, d->title);
        gf_copy(it->owner, sizeof it->owner, d->owner);
        gf_copy(it->owner_mid, sizeof it->owner_mid, d->owner_mid);
        gf_copy(it->pic, sizeof it->pic, d->pic);
        it->duration = d->duration;
        it->view = d->view;
        f->count++;
    }
    diag_begin("FAV_LOAD"); diag_kv("count", (uint32_t)f->count); diag_end();
}

static void fav_add_item(const bitem_t *it)
{
    feed_t *f = &s_feeds[FEED_FAV];
    if (fav_find(it->bvid) >= 0) return;
    if (f->count >= MAX_ITEMS) {
        memmove(&f->items[0], &f->items[1], (size_t)(MAX_ITEMS - 1) * sizeof(bitem_t));
        f->count = MAX_ITEMS - 1;
    }
    f->items[f->count] = *it;
    f->items[f->count].wrapped = 0;
    f->count++;
    f->loaded = 1;
    f->has_more = 0;
    fav_save();
}

static void fav_remove_idx(int idx)
{
    feed_t *f = &s_feeds[FEED_FAV];
    if (idx < 0 || idx >= f->count) return;
    if (idx + 1 < f->count)
        memmove(&f->items[idx], &f->items[idx + 1], (size_t)(f->count - idx - 1) * sizeof(bitem_t));
    f->count--;
    if (s_player.feed == FEED_FAV) {
        if (s_player.index == idx) {
            if (s_player.index >= f->count) s_player.index = f->count - 1;
        } else if (s_player.index > idx) {
            s_player.index--;
        }
    }
    fav_save();
}

static void player_toast(const char *msg)
{
    if (!s_player.active) return;
    gf_copy(s_player.toast, sizeof s_player.toast, msg);
    s_player.toast_until = hb_time_uptime_ms() + 1900u;
    s_force_redraw = 1;
}

/* ---------- Bilibili official favourite folder ("iPod") ---------- */
static void fav_cancel_reqs(void)
{
    if (!s_net) return;
    if (s_fav_folder_req > 0) { s_net->req_free(s_fav_folder_req); s_fav_folder_req = 0; }
    if (s_fav_list_req > 0) { s_net->req_free(s_fav_list_req); s_fav_list_req = 0; }
    if (s_fav_deal_req > 0) { s_net->req_free(s_fav_deal_req); s_fav_deal_req = 0; }
    s_fav_folder_state = 0;
}

static void fav_start_list(uint32_t now)
{
    if (!s_net || !s_fav_fid[0] || s_fav_list_req > 0) return;
    char url[280];
    gf_copy(url, sizeof url, "https://api.bilibili.com/x/v3/fav/resource/list?media_id=");
    gf_append(url, sizeof url, s_fav_fid);
    gf_append(url, sizeof url, "&pn=1&ps=20&platform=web&order=mtime");
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 30000;
    o.max_body = 256u * 1024u;
    s_fav_list_t0 = now;
    s_fav_list_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
    if (s_fav_list_req <= 0) {
        s_fav_list_req = 0;
        gf_copy(s_fav_err, sizeof s_fav_err, "读取收藏夹失败，请稍后重试");
        s_fav_retry_at = now + 12000u;
    } else {
        diag_begin("FAV_LIST_REQ"); diag_ks("fid", s_fav_fid); diag_end();
    }
}

static void fav_start_sync(uint32_t now)
{
    if (!s_net || !s_online || !s_logged_in || !s_uid[0]) return;
    if (s_fav_folder_req > 0 || s_fav_list_req > 0) return;
    if (s_fav_fid[0]) { fav_start_list(now); return; }
    char url[220];
    gf_copy(url, sizeof url, "https://api.bilibili.com/x/v3/fav/folder/created/list-all?up_mid=");
    gf_append(url, sizeof url, s_uid);
    gf_append(url, sizeof url, "&type=0");
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 20000;
    o.max_body = 128u * 1024u;
    s_fav_t0 = now;
    s_fav_folder_state = 1;
    s_fav_folder_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
    if (s_fav_folder_req <= 0) {
        s_fav_folder_req = 0; s_fav_folder_state = 0;
        gf_copy(s_fav_err, sizeof s_fav_err, "读取收藏夹失败，请稍后重试");
        s_fav_retry_at = now + 12000u;
    } else {
        diag_begin("FAV_FOLDER_REQ"); diag_ks("uid", s_uid); diag_end();
    }
}

static void fav_start_create(uint32_t now)
{
    if (!s_net || s_fav_folder_req > 0) return;
    const char *extra = "Content-Type: application/x-www-form-urlencoded\r\nOrigin: https://www.bilibili.com\r\n";
    char *hdr = (char *)build_headers(s_hdr_tmp, sizeof s_hdr_tmp, extra);
    char body[220];
    gf_copy(body, sizeof body, "title=iPod&intro=BiliMusic+on+iPod+nano+7&privacy=0&csrf=");
    gf_append(body, sizeof body, s_csrf);
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 20000;
    o.max_body = 32u * 1024u;
    s_fav_t0 = now;
    s_fav_folder_state = 2;
    s_fav_folder_req = s_net->req_http("POST", "https://api.bilibili.com/x/v3/fav/folder/add",
                                       hdr, body, (uint32_t)gf_str_len(body), &o);
    if (s_fav_folder_req <= 0) {
        s_fav_folder_req = 0; s_fav_folder_state = 0;
        gf_copy(s_fav_err, sizeof s_fav_err, "无法创建「iPod」收藏夹，请在 B 站 App 创建后重试");
        s_fav_retry_at = now + 15000u;
    } else {
        diag_begin("FAV_CREATE_REQ"); diag_kv("csrf_len", (uint32_t)gf_str_len(s_csrf)); diag_end();
    }
}

static int find_folder_in_json(const char *body, uint32_t len, const char *want, char *id_out, int cap)
{
    const char *p = strstr(body, "\"list\":[");
    if (!p) return 0;
    p = strchr(p, '[') + 1;
    const char *end = body + len;
    while (p < end) {
        if (*p == '{') {
            const char *s = p;
            int depth = 0, instr = 0;
            while (p < end) {
                char c = *p;
                if (instr) { if (c == '\\' && p + 1 < end) p++; else if (c == '"') instr = 0; }
                else if (c == '"') instr = 1;
                else if (c == '{') depth++;
                else if (c == '}') { depth--; if (!depth) { p++; break; } }
                p++;
            }
            const char *e = p;
            char title[64]; title[0] = 0;
            jr_str(s, e, "title", title, sizeof title);
            if (!strcmp(title, want)) {
                char ids[24]; ids[0] = 0;
                if (!extract_num_field(s, e, "id", ids, sizeof ids))
                    extract_num_field(s, e, "fid", ids, sizeof ids);
                if (ids[0]) {
                    gf_copy(id_out, cap, ids);
                    return 1;
                }
            }
            continue;
        }
        if (*p == ']') break;
        p++;
    }
    return 0;
}

static int parse_fav_medias(const char *body, uint32_t len)
{
    feed_t *f = &s_feeds[FEED_FAV];
    f->count = 0;
    f->loaded = 1;
    f->has_more = 0;
    f->err = 0;
    f->errmsg[0] = 0;
    f->scroll = 0;
    f->vel = 0;
    const char *p = strstr(body, "\"medias\":[");
    if (!p) return 0;
    p = strchr(p, '[') + 1;
    const char *end = body + len;
    while (p < end && f->count < MAX_ITEMS) {
        if (*p == '{') {
            const char *s = p;
            int depth = 0, instr = 0;
            while (p < end) {
                char c = *p;
                if (instr) { if (c == '\\' && p + 1 < end) p++; else if (c == '"') instr = 0; }
                else if (c == '"') instr = 1;
                else if (c == '{') depth++;
                else if (c == '}') { depth--; if (!depth) { p++; break; } }
                p++;
            }
            const char *e = p;
            bitem_t *it = &f->items[f->count];
            memset(it, 0, sizeof *it);
            if (jr_str(s, e, "bvid", it->bvid, sizeof it->bvid) && it->bvid[0] == 'B') {
                extract_num_field(s, e, "id", it->aid, sizeof it->aid);
                jr_str(s, e, "title", it->title, sizeof it->title);
                html_clean(it->title);
                jr_str(s, e, "cover", it->pic, sizeof it->pic);
                const char *up = jr_in(s, e, "\"upper\":{");
                if (up) {
                    jr_str(up, e, "name", it->owner, sizeof it->owner);
                    extract_num_field(up, e, "mid", it->owner_mid, sizeof it->owner_mid);
                }
                long du = jr_num(s, e, "duration");
                if (du > 0) it->duration = (uint32_t)du;
                const char *ci = jr_in(s, e, "\"cnt_info\":{");
                if (ci) {
                    long pv = jr_num(ci, e, "play");
                    if (pv > 0) it->view = (uint32_t)pv;
                }
                if (!it->owner[0]) gf_copy(it->owner, sizeof it->owner, "UP 主");
                if (it->title[0]) f->count++;
            }
            continue;
        }
        if (*p == ']') break;
        p++;
    }
    return f->count;
}

static void fav_update_local(int want_add, const char *bvid)
{
    if (want_add) {
        fav_add_item(&s_fav_deal_item);
    } else {
        int idx = fav_find(bvid);
        if (idx >= 0) fav_remove_idx(idx);
    }
}

static void fav_start_deal(int want_add)
{
    if (!s_net || !s_fav_fid[0] || s_fav_deal_req > 0) return;
    if (!s_player.item.aid[0]) { player_toast("缺少视频 ID，无法收藏"); return; }
    char body[360];
    gf_copy(body, sizeof body, "rid=");
    gf_append(body, sizeof body, s_player.item.aid);
    gf_append(body, sizeof body, "&type=2&add_media_ids=");
    if (want_add) gf_append(body, sizeof body, s_fav_fid);
    gf_append(body, sizeof body, "&del_media_ids=");
    if (!want_add) gf_append(body, sizeof body, s_fav_fid);
    gf_append(body, sizeof body, "&csrf=");
    gf_append(body, sizeof body, s_csrf);
    const char *extra = "Content-Type: application/x-www-form-urlencoded\r\nOrigin: https://www.bilibili.com\r\n";
    char *hdr = (char *)build_headers(s_hdr_tmp, sizeof s_hdr_tmp, extra);
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 20000;
    o.max_body = 32u * 1024u;
    s_fav_deal_want = want_add ? 1 : 0;
    gf_copy(s_fav_deal_bvid, sizeof s_fav_deal_bvid, s_player.item.bvid);
    s_fav_deal_item = s_player.item;
    s_fav_deal_t0 = hb_time_uptime_ms();
    s_fav_deal_req = s_net->req_http("POST", "https://api.bilibili.com/x/v3/fav/resource/deal",
                                     hdr, body, (uint32_t)gf_str_len(body), &o);
    if (s_fav_deal_req <= 0) {
        s_fav_deal_req = 0;
        player_toast("收藏请求失败，请稍后重试");
        return;
    }
    diag_begin("FAV_DEAL_REQ"); diag_kv("add", (uint32_t)(want_add ? 1 : 0)); diag_ks("bvid", s_player.item.bvid); diag_end();
}

static void fav_toggle_current(void)
{
    if (!s_player.active || !s_player.item.bvid[0]) return;
    if (!s_logged_in) { player_toast("请先登录，再收藏到 B 站「iPod」"); return; }
    if (s_fav_deal_req > 0) { player_toast("正在同步收藏…"); return; }
    if (!s_fav_fid[0]) {
        if (s_fav_err[0]) player_toast(s_fav_err);
        else { player_toast("正在读取「iPod」收藏夹…"); fav_start_sync(hb_time_uptime_ms()); }
        return;
    }
    int idx = fav_find(s_player.item.bvid);
    fav_start_deal(idx < 0 ? 1 : 0);
}

static void fav_poll(uint32_t now)
{
    if (!s_net) return;
    /* Auto-resolve / sync the official folder once online and logged in. */
    if (s_logged_in && s_online && !s_fav_synced && s_fav_folder_req <= 0 && s_fav_list_req <= 0) {
        if (!s_fav_retry_at || (int32_t)(now - s_fav_retry_at) >= 0) {
            s_fav_retry_at = 0;
            fav_start_sync(now);
        }
    }
    if (s_fav_folder_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(s_fav_folder_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - s_fav_t0) > 20000) {
                s_net->req_free(s_fav_folder_req); s_fav_folder_req = 0; s_fav_folder_state = 0;
                gf_copy(s_fav_err, sizeof s_fav_err, "读取收藏夹超时，请稍后重试");
                s_fav_retry_at = now + 12000u; s_force_redraw = 1;
            }
            return;
        }
        int id = s_fav_folder_req; s_fav_folder_req = 0;
        int state = s_fav_folder_state; s_fav_folder_state = 0;
        int okhttp = (st == NN_REQ_DONE && status == 200 && body);
        long code = okhttp ? jr_num(body, body + len, "code") : -1;
        if (state == 1) {
            if (!okhttp || code != 0) {
                s_net->req_free(id);
                gf_copy(s_fav_err, sizeof s_fav_err, "读取「iPod」收藏夹失败，请稍后重试");
                s_fav_retry_at = now + 12000u;
                diag_begin("FAV_FOLDER_FAIL"); diag_kv("status", (uint32_t)status); diag_kv("code", (uint32_t)code); diag_end();
                s_force_redraw = 1;
                return;
            }
            char fid[24]; fid[0] = 0;
            int found = find_folder_in_json(body, len, "iPod", fid, sizeof fid);
            s_net->req_free(id);
            if (found && fid[0]) {
                gf_copy(s_fav_fid, sizeof s_fav_fid, fid);
                diag_begin("FAV_FOLDER"); diag_ks("fid", s_fav_fid); diag_kv("created", 0); diag_end();
                fav_start_list(now);
            } else {
                fav_start_create(now);
            }
        } else if (state == 2) {
            char ids[24]; ids[0] = 0;
            if (okhttp && code == 0 && body) {
                const char *data = strstr(body, "\"data\":{");
                if (data) {
                    if (!extract_num_field(data, body + len, "id", ids, sizeof ids))
                        extract_num_field(data, body + len, "fid", ids, sizeof ids);
                }
            }
            s_net->req_free(id);
            if (ids[0]) {
                gf_copy(s_fav_fid, sizeof s_fav_fid, ids);
                s_fav_err[0] = 0;
                diag_begin("FAV_FOLDER"); diag_ks("fid", s_fav_fid); diag_kv("created", 1); diag_end();
                fav_start_list(now);
            } else {
                gf_copy(s_fav_err, sizeof s_fav_err, "无法创建「iPod」收藏夹，请在 B 站 App 创建后重试");
                s_fav_retry_at = now + 20000u;
                diag_begin("FAV_CREATE_FAIL"); diag_kv("status", (uint32_t)status); diag_kv("code", (uint32_t)code); diag_end();
                if (s_player.active) player_toast(s_fav_err);
                s_force_redraw = 1;
            }
        }
        return;
    }
    if (s_fav_list_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(s_fav_list_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - s_fav_list_t0) > 20000) {
                s_net->req_free(s_fav_list_req); s_fav_list_req = 0;
                gf_copy(s_fav_err, sizeof s_fav_err, "读取收藏夹超时，请稍后重试");
                s_fav_retry_at = now + 12000u; s_force_redraw = 1;
            }
            return;
        }
        int id = s_fav_list_req; s_fav_list_req = 0;
        int okhttp = (st == NN_REQ_DONE && status == 200 && body);
        long code = okhttp ? jr_num(body, body + len, "code") : -1;
        int n = (okhttp && code == 0) ? parse_fav_medias(body, len) : -1;
        s_net->req_free(id);
        if (n >= 0) {
            s_fav_synced = 1;
            s_fav_err[0] = 0;
            fav_save();
            diag_begin("FAV_SYNC"); diag_kv("count", (uint32_t)n); diag_end();
        } else {
            gf_copy(s_fav_err, sizeof s_fav_err, "同步「iPod」收藏夹失败，请稍后重试");
            s_fav_retry_at = now + 12000u;
            diag_begin("FAV_SYNC_FAIL"); diag_kv("code", (uint32_t)code); diag_end();
        }
        s_force_redraw = 1;
        return;
    }
    if (s_fav_deal_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(s_fav_deal_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - s_fav_deal_t0) > 20000) {
                s_net->req_free(s_fav_deal_req); s_fav_deal_req = 0;
                player_toast("收藏超时，请稍后重试"); s_force_redraw = 1;
            }
            return;
        }
        int id = s_fav_deal_req; s_fav_deal_req = 0;
        int want = s_fav_deal_want;
        int okhttp = (st == NN_REQ_DONE && status == 200 && body);
        long code = okhttp ? jr_num(body, body + len, "code") : -1;
        s_net->req_free(id);
        if (okhttp && code == 0) {
            fav_update_local(want, s_fav_deal_bvid);
            player_toast(want ? "已收藏到 B 站「iPod」" : "已取消收藏");
            diag_begin("FAV_DEAL_OK"); diag_kv("add", (uint32_t)want); diag_kv("count", (uint32_t)s_feeds[FEED_FAV].count); diag_end();
        } else {
            if (code == -101) player_toast("登录已过期，请重新登录");
            else player_toast(want ? "收藏失败，请稍后重试" : "取消收藏失败，请稍后重试");
            diag_begin("FAV_DEAL_FAIL"); diag_kv("add", (uint32_t)want); diag_kv("status", (uint32_t)status); diag_kv("code", (uint32_t)code); diag_end();
            if (code == -101 || code == -111 || code == 11010) { s_fav_fid[0] = 0; s_fav_synced = 0; s_fav_retry_at = now + 3000u; }
        }
        s_force_redraw = 1;
    }
}

/* ======================================================================== */
/* cover fetch + JPEG decode                                                */
/* ======================================================================== */
static void make_cover_url(char *out, int cap, const char *pic, int player)
{
    out[0] = 0;
    if (!pic || !pic[0]) return;
    const char *p = pic;
    if (!strncmp(p, "http://", 7)) {
        gf_append(out, cap, "https://");
        p += 7;
    } else if (!strncmp(p, "https://", 8)) {
        gf_append(out, cap, "https://");
        p += 8;
    } else if (p[0] == '/' && p[1] == '/') {
        gf_append(out, cap, "https://");
        p += 2;
    } else {
        gf_append(out, cap, "https://");
    }
    while (*p && *p != '@' && *p != '?' && *p != '#') {
        int n = gf_str_len(out);
        if (n >= cap - 1) break;
        out[n] = *p; out[n + 1] = 0;
        p++;
    }
    if (player) gf_append(out, cap, "@208w_208h_1c.jpg");
    else gf_append(out, cap, "@216w_122h_1c.jpg");
}

static void cover_path(char *out, int cap, const char *bvid, int player)
{
    out[0] = 0;
    gf_append(out, cap, COVER_DIR "/");
    gf_append(out, cap, bvid);
    gf_append(out, cap, player ? "_p.jpg" : "_c.jpg");
}

static int cover_is_failed(const char *bvid)
{
    for (int i = 0; i < s_cov_nfail; i++) if (!strcmp(s_cov_fail[i], bvid)) return 1;
    return 0;
}
static void cover_mark_failed(const char *bvid)
{
    if (cover_is_failed(bvid)) return;
    if (s_cov_nfail < 8) {
        gf_copy(s_cov_fail[s_cov_nfail], 16, bvid);
        s_cov_nfail++;
    }
}

typedef struct {
    uint16_t *dst;
    int w, h;
    uint32_t sr, sg, sb, cnt;
} jpeg_ctx_t;

static void jpeg_mcu_cb(void *user, int x, int y, int w, int h, const uint8_t *rgb)
{
    jpeg_ctx_t *c = (jpeg_ctx_t *)user;
    for (int yy = 0; yy < h; yy++) {
        int dy = y + yy;
        if (dy < 0 || dy >= c->h) continue;
        for (int xx = 0; xx < w; xx++) {
            int dx = x + xx;
            if (dx < 0 || dx >= c->w) continue;
            uint8_t r = rgb[(yy * w + xx) * 3 + 0];
            uint8_t g = rgb[(yy * w + xx) * 3 + 1];
            uint8_t b = rgb[(yy * w + xx) * 3 + 2];
            c->dst[dy * c->w + dx] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
            c->sr += r; c->sg += g; c->sb += b; c->cnt++;
        }
    }
}

static int decode_cover_file(const char *path, uint16_t *dst, int w, int h, uint32_t *avg_out)
{
    rn_file_t f;
    if (!rn_file_open(&f, path)) return 0;
    memset(&s_jpg_dec, 0, sizeof s_jpg_dec);
    if (!rn_jpg_prepare(&s_jpg_dec, &f)) { rn_file_close(&f); return 0; }
    int got_h = s_jpg_dec.height;
    if (s_jpg_dec.width != w || got_h < h - 1 || got_h > h) {
        diag_begin("COVER_DIM"); diag_kv("wantw", (uint32_t)w); diag_kv("wanth", (uint32_t)h);
        diag_kv("gotw", (uint32_t)s_jpg_dec.width); diag_kv("goth", (uint32_t)s_jpg_dec.height); diag_end();
        rn_file_close(&f);
        return 0;
    }
    jpeg_ctx_t ctx;
    ctx.dst = dst; ctx.w = w; ctx.h = h; ctx.sr = ctx.sg = ctx.sb = ctx.cnt = 0;
    rn_jpg_begin(&s_jpg_dec, 0);
    int rc = rn_jpg_step(&s_jpg_dec, s_jpg_dec.mcu_rows + 1, jpeg_mcu_cb, NULL, &ctx, NULL);
    rn_file_close(&f);
    if (rc != 1 || ctx.cnt == 0) return 0;
    if (got_h == h - 1) {
        for (int x = 0; x < w; x++) dst[(h - 1) * w + x] = dst[(h - 2) * w + x];
    }
    uint32_t cr = ctx.sr / ctx.cnt, cg = ctx.sg / ctx.cnt, cb = ctx.sb / ctx.cnt;
    if (avg_out) *avg_out = (cr << 16) | (cg << 8) | cb;
    return 1;
}

static int slot_find(const char *bvid)
{
    for (int i = 0; i < NORMAL_CACHE_SLOTS; i++)
        if (s_slots[i].valid && !strcmp(s_slots[i].bvid, bvid)) {
            s_slots[i].avg = s_slots[i].avg;
            s_slot_lru[i] = ++s_lru_clock;
            return i;
        }
    return -1;
}
static int slot_pick_victim(void)
{
    int best = 0;
    uint32_t best_lru = 0xffffffffu;
    for (int i = 0; i < NORMAL_CACHE_SLOTS; i++) {
        if (!s_slots[i].valid) return i;
        if (s_slot_lru[i] < best_lru) { best_lru = s_slot_lru[i]; best = i; }
    }
    return best;
}

static void cover_start(int kind, const char *bvid, int slot, uint32_t now)
{
    if (!s_net || !s_online) return;
    char path[120];
    cover_path(path, sizeof path, bvid, kind == CK_PLAYER);
    uint32_t sz = hb_fs_exists(path) ? hb_fs_size(path) : 0;
    if (sz > 100) {
        /* cached from an earlier session: decode directly */
        uint16_t *dst = (kind == CK_PLAYER) ? s_player_px : s_slots[slot].px;
        int w = (kind == CK_PLAYER) ? PLAYER_COVER : COVER_W;
        int h = (kind == CK_PLAYER) ? PLAYER_COVER : COVER_H;
        uint32_t avg = 0;
        if (decode_cover_file(path, dst, w, h, &avg)) {
            if (kind == CK_PLAYER) {
                gf_copy(s_player_bvid, sizeof s_player_bvid, bvid);
                s_player_cover_ok = 1; s_player_cover_bad = 0; s_player_avg = avg;
            } else {
                gf_copy(s_slots[slot].bvid, sizeof s_slots[slot].bvid, bvid);
                s_slots[slot].valid = 1; s_slots[slot].avg = avg; s_slot_lru[slot] = ++s_lru_clock;
            }
            diag_begin("COVER_CACHE"); diag_ks("bvid", bvid); diag_kv("kind", (uint32_t)kind); diag_end();
            s_force_redraw = 1;
            return;
        }
        hb_fs_remove(path);
    }
    if (!bvid[0]) return;
    char url[360];
    const bitem_t *it = NULL;
    if (kind == CK_PLAYER) it = &s_player.item;
    else {
        for (int k = 0; k < NUM_FEEDS && !it; k++)
            for (int i = 0; i < s_feeds[k].count; i++)
                if (!strcmp(s_feeds[k].items[i].bvid, bvid)) { it = &s_feeds[k].items[i]; break; }
    }
    if (!it || !it->pic[0]) { cover_mark_failed(bvid); return; }
    make_cover_url(url, sizeof url, it->pic, kind == CK_PLAYER);
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 20000;
    o.max_body = 64u * 1024u;
    s_cov_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
    s_cov_kind = kind;
    s_cov_slot = slot;
    gf_copy(s_cov_bvid, sizeof s_cov_bvid, bvid);
    s_cov_t0 = now;
    if (s_cov_req <= 0) {
        s_cov_kind = CK_NONE;
        s_cov_req = 0;
        if (kind == CK_PLAYER) { gf_copy(s_player_bvid, sizeof s_player_bvid, bvid); s_player_cover_bad = 1; }
        else cover_mark_failed(bvid);
    }
}

/* Keep visible cover art populated with at most one JPEG request in flight.
 * Cards and the player artwork have separate destination buffers. */
static void cover_ensure(uint32_t now)
{
    if (s_cov_req > 0 || s_cov_kind != CK_NONE || !s_net || !s_online) return;
    if (s_cover_deferred_ms && now < (uint32_t)s_cover_deferred_ms) return;
    for (int guard = 0; guard < 5; guard++) {
        if (s_cov_req > 0 || s_cov_kind != CK_NONE) return;
        if (s_view == V_PLAYER && s_player.active && !s_player_cover_ok && !s_player_cover_bad) {
            const char *bv = s_player.item.bvid;
            if (!cover_is_failed(bv)) {
                cover_start(CK_PLAYER, bv, 0, now);
                return;
            } else {
                gf_copy(s_player_bvid, sizeof s_player_bvid, bv);
                s_player_cover_bad = 1;
            }
        }
        int act = active_feed();
        if (act < 0) return;
        feed_t *f = &s_feeds[act];
        if (f->count <= 0) return;
        int bottom = home_list_bottom();
        int y = LIST_TOP - f->scroll;
        int started = 0;
        for (int i = 0; i < f->count; i++) {
            if (y + CARD_H > LIST_TOP && y < bottom) {
                bitem_t *it = &f->items[i];
                if (slot_find(it->bvid) < 0 && !cover_is_failed(it->bvid)) {
                    int victim = slot_pick_victim();
                    cover_start(CK_CARD, it->bvid, victim, now);
                    started = 1;
                    break;
                }
            }
            y += CARD_H + CARD_GAP;
        }
        if (started) return;
        return;
    }
}

static void poll_cover(uint32_t now)
{
    if (s_cov_req <= 0 || !s_net) return;
    const char *body = NULL; uint32_t len = 0; int status = 0;
    nn_req_state_t st = s_net->req_poll(s_cov_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) {
        if ((int32_t)(now - s_cov_t0) > 25000) {
            s_net->req_free(s_cov_req); s_cov_req = 0; s_cov_kind = CK_NONE;
            s_cover_deferred_ms = (int)(now + 3000u);
        }
        return;
    }
    int id = s_cov_req; s_cov_req = 0;
    int kind = s_cov_kind; int slot = s_cov_slot;
    char bvid[16]; gf_copy(bvid, sizeof bvid, s_cov_bvid);
    s_cov_kind = CK_NONE;
    if (st != NN_REQ_DONE || status != 200 || !body || len < 100) {
        s_net->req_free(id);
        diag_begin("COVER_FAIL"); diag_ks("bvid", bvid); diag_kv("kind", (uint32_t)kind); diag_kv("status", (uint32_t)status); diag_kv("len", len); diag_end();
        if (kind == CK_PLAYER) {
            gf_copy(s_player_bvid, sizeof s_player_bvid, bvid);
            s_player_cover_bad = 1;
        } else if (st == NN_REQ_DONE && (status == 403 || status == 404 || status == 410)) cover_mark_failed(bvid);
        else s_cover_deferred_ms = (int)(now + 2500u);
        s_force_redraw = 1;
        return;
    }
    char path[120];
    cover_path(path, sizeof path, bvid, kind == CK_PLAYER);
    hb_fs_write(path, body, len);
    s_net->req_free(id);
    uint16_t *dst = (kind == CK_PLAYER) ? s_player_px : s_slots[slot].px;
    int w = (kind == CK_PLAYER) ? PLAYER_COVER : COVER_W;
    int h = (kind == CK_PLAYER) ? PLAYER_COVER : COVER_H;
    uint32_t avg = 0;
    if (decode_cover_file(path, dst, w, h, &avg)) {
        if (kind == CK_PLAYER) {
            gf_copy(s_player_bvid, sizeof s_player_bvid, bvid);
            s_player_cover_ok = 1; s_player_cover_bad = 0; s_player_avg = avg;
        } else {
            gf_copy(s_slots[slot].bvid, sizeof s_slots[slot].bvid, bvid);
            s_slots[slot].valid = 1; s_slots[slot].avg = avg; s_slot_lru[slot] = ++s_lru_clock;
        }
        diag_begin("COVER_OK"); diag_ks("bvid", bvid); diag_kv("kind", (uint32_t)kind); diag_kv("bytes", len); diag_end();
    } else {
        if (kind == CK_PLAYER) { gf_copy(s_player_bvid, sizeof s_player_bvid, bvid); s_player_cover_bad = 1; }
        else cover_mark_failed(bvid);
        diag_begin("COVER_DECODE_FAIL"); diag_ks("bvid", bvid); diag_kv("bytes", len); diag_end();
    }
    s_force_redraw = 1;
}

/* ======================================================================== */
/* QR login                                                                 */
/* ======================================================================== */
static int url_param(const char *url, const char *key, char *out, int cap)
{
    out[0] = 0;
    int kl = gf_str_len(key);
    const char *p = url;
    while ((p = strstr(p, key)) != NULL) {
        if (p == url || p[-1] == '?' || p[-1] == '&') {
            const char *q = p + kl;
            if (*q == '=') {
                q++;
                int k = 0;
                while (*q && *q != '&' && *q != '#' && *q != '"' && k < cap - 1) out[k++] = *q++;
                out[k] = 0;
                return k > 0;
            }
        }
        p += kl;
    }
    return 0;
}

static void login_cancel(void)
{
    if (s_net) {
        if (s_qr_generate_req > 0) { s_net->req_free(s_qr_generate_req); s_qr_generate_req = 0; }
        if (s_qr_poll_req > 0) { s_net->req_free(s_qr_poll_req); s_qr_poll_req = 0; }
    }
    s_qr_generate_req = 0;
    s_qr_poll_req = 0;
}
static void qr_forget(void)
{
    login_cancel();
    s_qr_state = QR_IDLE;
    s_qr_size = 0;
    s_qr_key[0] = 0;
    s_qr_url[0] = 0;
}

static void login_start(void)
{
    if (!s_net) { s_qr_state = QR_ERROR; gf_copy(s_qr_url, sizeof s_qr_url, "NanoNET 不可用"); s_qr_size = 0; s_force_redraw = 1; return; }
    login_cancel();
    s_qr_size = 0;
    s_qr_key[0] = 0;
    s_qr_url[0] = 0;
    s_qr_state = QR_LOADING;
    s_qr_t0 = hb_time_uptime_ms();
    s_qr_poll_count = 0;
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 15000;
    o.max_body = 16u * 1024u;
    s_qr_generate_req = s_net->req_http("GET",
        "https://passport.bilibili.com/x/passport-login/web/qrcode/generate",
        req_headers(), NULL, 0, &o);
    if (s_qr_generate_req <= 0) {
        s_qr_state = QR_ERROR;
        gf_copy(s_qr_url, sizeof s_qr_url, "无法获取二维码");
    }
    s_force_redraw = 1;
}

static void qr_make_image(void)
{
    int maxv = 12;
    if (!qrcodegen_encodeText(s_qr_url, s_qr_tmp, s_qr_buf, qrcodegen_Ecc_LOW,
                              1, maxv, qrcodegen_Mask_AUTO, true)) {
        s_qr_size = 0;
        s_qr_state = QR_ERROR;
        gf_copy(s_qr_url, sizeof s_qr_url, "二维码生成失败");
        return;
    }
    s_qr_size = qrcodegen_getSize(s_qr_buf);
}

/* One name=value pair from a joined Set-Cookie header (lines separated by \n). */
static int set_cookie_value(const char *raw, const char *key, char *out, int cap)
{
    out[0] = 0;
    if (!raw || !raw[0]) return 0;
    int kl = gf_str_len(key);
    const char *p = raw;
    while (*p) {
        const char *nl = strchr(p, '\n');
        const char *line_end = nl ? nl : p + gf_str_len(p);
        const char *semi = strchr(p, ';');
        if (!semi || semi > line_end) semi = line_end;
        while (p < semi && (*p == ' ' || *p == '\t')) p++;
        if (p + kl < semi && !strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1;
            int k = 0;
            while (v < semi && k < cap - 1) out[k++] = *v++;
            out[k] = 0;
            return k > 0;
        }
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}

/* Bilibili's web QR login moved its credentials to Set-Cookie in Aug 2026;
 * older responses carry them in data.url instead.  Accept both. */
static int auth_from_login(const char *url, const char *setcookie)
{
    char sess[420], jct[128], uid[32], md5[80], sid[80], b3[128], b4[128];
    sess[0] = jct[0] = uid[0] = md5[0] = sid[0] = b3[0] = b4[0] = 0;
    set_cookie_value(setcookie, "SESSDATA", sess, sizeof sess);
    set_cookie_value(setcookie, "bili_jct", jct, sizeof jct);
    set_cookie_value(setcookie, "DedeUserID", uid, sizeof uid);
    set_cookie_value(setcookie, "DedeUserID__ckMd5", md5, sizeof md5);
    set_cookie_value(setcookie, "sid", sid, sizeof sid);
    set_cookie_value(setcookie, "buvid3", b3, sizeof b3);
    set_cookie_value(setcookie, "buvid4", b4, sizeof b4);
    if (!sess[0] && url) {
        url_param(url, "SESSDATA", sess, sizeof sess);
        url_param(url, "bili_jct", jct, sizeof jct);
        url_param(url, "DedeUserID", uid, sizeof uid);
        url_param(url, "DedeUserID__ckMd5", md5, sizeof md5);
        url_param(url, "sid", sid, sizeof sid);
    }
    if (!sess[0]) return 0;
    char ck[768];
    ck[0] = 0;
    gf_append(ck, sizeof ck, "SESSDATA="); gf_append(ck, sizeof ck, sess);
    if (jct[0]) { gf_append(ck, sizeof ck, "; bili_jct="); gf_append(ck, sizeof ck, jct); }
    if (uid[0]) { gf_append(ck, sizeof ck, "; DedeUserID="); gf_append(ck, sizeof ck, uid); }
    if (md5[0]) { gf_append(ck, sizeof ck, "; DedeUserID__ckMd5="); gf_append(ck, sizeof ck, md5); }
    if (sid[0]) { gf_append(ck, sizeof ck, "; sid="); gf_append(ck, sizeof ck, sid); }
    if (b3[0]) { gf_append(ck, sizeof ck, "; buvid3="); gf_append(ck, sizeof ck, b3); }
    if (b4[0]) { gf_append(ck, sizeof ck, "; buvid4="); gf_append(ck, sizeof ck, b4); }
    gf_copy(s_cookie, sizeof s_cookie, ck);
    cookie_get_value(s_cookie, "bili_jct", s_csrf, sizeof s_csrf);
    if (!s_uname[0]) gf_copy(s_uname, sizeof s_uname, "B 站用户");
    if (uid[0]) gf_copy(s_uid, sizeof s_uid, uid);
    s_logged_in = 1;
    s_fav_fid[0] = 0;
    s_fav_synced = 0;
    s_fav_err[0] = 0;
    s_fav_retry_at = 0;
    auth_save();
    diag_begin("LOGIN_OK"); diag_kv("uid", (uint32_t)strtoul(uid, NULL, 10));
    diag_kv("cookie_len", (uint32_t)gf_str_len(s_cookie)); diag_kv("via", (uint32_t)(setcookie && setcookie[0] ? 1 : 2)); diag_end();
    return 1;
}

/* Parse the two 32-char WBI keys out of nav.data.wbi_img and build the
 * 32-char mixin key.  nav is requested on login and again before posting. */
static int wbi_key_from_url(const char *url, char *out, int cap)
{
    if (!url || !out || cap < 2) return 0;
    const char *base = url;
    for (const char *p = url; *p; p++) if (*p == '/') base = p + 1;
    int n = 0;
    while (*base && *base != '.' && *base != '?' && *base != '&' && n < cap - 1) out[n++] = *base++;
    out[n] = 0;
    return n;
}

static void wbi_set_from_nav(const char *data, const char *end)
{
    const char *wi = jr_in(data, end, "\"wbi_img\":{");
    if (!wi) return;
    char img[160], sub[160], ik[64], sk[64], raw[136];
    img[0] = sub[0] = 0;
    jr_str(wi, end, "img_url", img, sizeof img);
    jr_str(wi, end, "sub_url", sub, sizeof sub);
    int ni = wbi_key_from_url(img, ik, sizeof ik);
    int ns = wbi_key_from_url(sub, sk, sizeof sk);
    if (ni + ns < 64 || ni + ns >= (int)sizeof raw) return;
    memcpy(raw, ik, (size_t)ni);
    memcpy(raw + ni, sk, (size_t)ns);
    raw[ni + ns] = 0;
    static const uint8_t tab[64] = {
        46,47,18,2,53,8,23,32,15,50,10,31,58,3,45,35,27,43,5,49,33,9,42,19,29,28,14,39,
        12,38,41,13,37,48,7,16,24,55,40,61,26,17,0,1,60,51,30,4,22,25,54,21,56,59,6,
        63,57,62,11,36,20,34,44,52
    };
    for (int i = 0; i < 32; i++) s_wbi_mixin[i] = raw[tab[i]];
    s_wbi_mixin[32] = 0;
}

static void nav_start(void)
{
    if (!s_net || s_nav_req > 0 || !s_logged_in) return;
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 15000;
    o.max_body = 24u * 1024u;
    s_nav_req = s_net->req_http("GET", "https://api.bilibili.com/x/web-interface/nav",
                                req_headers(), NULL, 0, &o);
    if (s_nav_req <= 0) s_nav_req = 0;
}
static void poll_nav(void)
{
    if (s_nav_req <= 0 || !s_net) return;
    const char *body = NULL; uint32_t len = 0; int status = 0;
    nn_req_state_t st = s_net->req_poll(s_nav_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) return;
    int id = s_nav_req; s_nav_req = 0;
    if (st == NN_REQ_DONE && status == 200 && body) {
        long code = jr_num(body, body + len, "code");
        const char *data = strstr(body, "\"data\":{");
        if (code == 0 && data) {
            wbi_set_from_nav(data, body + len);
            char uname[48]; uname[0] = 0;
            jr_str(data, body + len, "uname", uname, sizeof uname);
            long uid = jr_num(data, body + len, "mid");
            {
                long money = jr_num(data, body + len, "money");
                if (money >= 0) s_my_coins = (int)money;
                const char *li = jr_in(data, body + len, "\"level_info\":{");
                if (li) { long lv = jr_num(li, body + len, "current_level"); if (lv >= 0 && lv <= 7) s_my_level = (int)lv; }
            }
            if (uname[0]) {
                gf_copy(s_uname, sizeof s_uname, uname);
                if (uid > 0) { s_uid[0] = 0; gf_append_u32(s_uid, sizeof s_uid, (uint32_t)uid); }
                auth_save();
                s_force_redraw = 1;
            }
        } else if (code == -101) {
            /* login expired */
            s_logged_in = 0; s_cookie[0] = 0; s_uname[0] = 0; s_uid[0] = 0;
            auth_clear_files();
            diag1("NAV", "expired", 1);
            s_force_redraw = 1;
        }
    }
    s_net->req_free(id);
}

static void wbi_time_start(void)
{
    if (!s_net || s_wbi_time_req > 0) return;
    s_wbi_epoch = 0;   /* the clock is being refreshed; don't sign with a stale wts */
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 15000;
    o.max_body = 4u * 1024u;
    s_wbi_time_t0 = hb_time_uptime_ms();
    s_wbi_time_req = s_net->req_http("GET", "https://api.bilibili.com/x/report/click/now",
                                     req_headers(), NULL, 0, &o);
    if (s_wbi_time_req <= 0) s_wbi_time_req = 0;
}

static void wbi_time_poll(uint32_t now)
{
    if (s_wbi_time_req <= 0 || !s_net) return;
    const char *body = NULL; uint32_t len = 0; int status = 0;
    nn_req_state_t st = s_net->req_poll(s_wbi_time_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) {
        if ((int32_t)(now - s_wbi_time_t0) > 16000u) {
            s_net->req_free(s_wbi_time_req); s_wbi_time_req = 0;
        }
        return;
    }
    int id = s_wbi_time_req; s_wbi_time_req = 0;
    if (st == NN_REQ_DONE && status == 200 && body) {
        long code = jr_num(body, body + len, "code");
        long nowts = code == 0 ? jr_num(body, body + len, "now") : 0;
        if (nowts > 1700000000L) {
            s_wbi_epoch = (unsigned long long)nowts;
            s_wbi_epoch_ms = now;
        }
    }
    s_net->req_free(id);
}

static void wbi_prepare(void)
{
    if (!s_wbi_mixin[0]) nav_start();
    if (!s_wbi_epoch) wbi_time_start();
}

static int wbi_ready(void)
{
    return s_wbi_mixin[0] && s_wbi_epoch != 0;
}

static uint32_t wbi_now_ts(uint32_t now)
{
    if (!s_wbi_epoch) return 0;
    return (uint32_t)s_wbi_epoch + (now - s_wbi_epoch_ms) / 1000u;
}

/* Poll with NanoNET's blocking stream API: it is the only public interface
 * that exposes the response's Set-Cookie headers, now required by Bilibili's
 * web QR login.  Called on the UI task only while the QR screen is open. */
static void qr_poll_blocking(uint32_t now)
{
    if (!s_net || !s_net->http_open) { s_qr_next_poll = now + 3000u; return; }
    char url[240];
    url[0] = 0;
    gf_copy(url, sizeof url, "https://passport.bilibili.com/x/passport-login/web/qrcode/poll?qrcode_key=");
    gf_append(url, sizeof url, s_qr_key);
    gf_append(url, sizeof url, "&source=main-fe-header");
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 9000;
    o.max_body = 16u * 1024u;
    int err = 0;
    uint32_t t0 = hb_time_uptime_ms();
    nn_http_t *h = s_net->http_open("GET", url, req_headers(), NULL, 0, &o, &err);
    s_qr_poll_count++;
    if (!h) {
        diag1("QR_POLL_ERR", "err", (uint32_t)err);
        s_qr_next_poll = now + 2500u;
        s_force_redraw = 1;
        return;
    }
    s_ck_tmp[0] = 0;
    if (h->set_cookie) gf_copy(s_ck_tmp, sizeof s_ck_tmp, h->set_cookie);
    int status = h->status;
    uint32_t len = 0;
    int rerr = 0;
    char *body = s_net->http_read_all(h, 16u * 1024u, &len, &rerr);
    s_net->http_close(h);
    diag_begin("QR_POLL"); diag_kv("status", (uint32_t)status); diag_kv("body", len);
    diag_kv("set_cookie", (uint32_t)gf_str_len(s_ck_tmp)); diag_kv("ms", hb_time_uptime_ms() - t0); diag_end();
    if (!body || status != 200) {
        if (body) s_net->mem_free(body);
        s_qr_next_poll = now + 2500u;
        s_force_redraw = 1;
        return;
    }
    const char *data = strstr(body, "\"data\":{");
    long code = data ? jr_num(data, body + len, "code") : -1;
    char link[768];
    link[0] = 0;
    if (data) jr_str(data, body + len, "url", link, sizeof link);
    if (code == 0) {
        int ok = auth_from_login(link, s_ck_tmp);
        s_net->mem_free(body);
        if (ok) {
            qr_forget();
            s_qr_state = QR_OK;
            nav_start();
            profile_open_self();
            diag1("LOGIN_QR", "success", 1);
        } else {
            s_qr_state = QR_ERROR;
            gf_copy(s_qr_url, sizeof s_qr_url, "登录成功但未收到 Cookie，请重试");
            diag_begin("LOGIN_NO_COOKIE"); diag_kv("set_cookie", (uint32_t)gf_str_len(s_ck_tmp));
            diag_kv("url", (uint32_t)gf_str_len(link)); diag_end();
        }
        s_force_redraw = 1;
        return;
    }
    s_net->mem_free(body);
    if (code == 86090) {
        s_qr_state = QR_SCANNED; s_qr_next_poll = now + 1500u;
        diag1("LOGIN_QR", "scanned", 1);
    } else if (code == 86038) {
        s_qr_state = QR_EXPIRED;
        diag1("LOGIN_QR", "expired", 1);
    } else if (code == 86101) {
        s_qr_state = QR_WAIT; s_qr_next_poll = now + 1800u;
    } else {
        s_qr_state = QR_ERROR;
        gf_copy(s_qr_url, sizeof s_qr_url, "登录状态异常，请刷新重试");
        s_qr_next_poll = now + 3000u;
        diag1("LOGIN_QR", "code", (uint32_t)code);
    }
    s_force_redraw = 1;
}

static void poll_login(uint32_t now)
{
    if (!s_net || s_view != V_LOGIN || s_logged_in) return;
    if (s_qr_generate_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(s_qr_generate_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - s_qr_t0) > 20000) {
                s_net->req_free(s_qr_generate_req); s_qr_generate_req = 0;
                s_qr_state = QR_ERROR; gf_copy(s_qr_url, sizeof s_qr_url, "获取二维码超时");
                s_force_redraw = 1;
            }
            return;
        }
        int id = s_qr_generate_req; s_qr_generate_req = 0;
        if (st != NN_REQ_DONE || status != 200 || !body) {
            s_net->req_free(id);
            s_qr_state = QR_ERROR; gf_copy(s_qr_url, sizeof s_qr_url, "网络错误，无法获取二维码");
            diag1("QR_GEN_FAIL", "status", (uint32_t)status);
            s_force_redraw = 1;
            return;
        }
        long code = jr_num(body, body + len, "code");
        if (code != 0) {
            s_net->req_free(id);
            s_qr_state = QR_ERROR; gf_copy(s_qr_url, sizeof s_qr_url, "登录服务暂时不可用");
            s_force_redraw = 1;
            return;
        }
        char url[320], key[80];
        url[0] = key[0] = 0;
        const char *data = strstr(body, "\"data\":{");
        if (data) {
            jr_str(data, body + len, "url", url, sizeof url);
            jr_str(data, body + len, "qrcode_key", key, sizeof key);
        }
        s_net->req_free(id);
        if (!url[0] || !key[0]) {
            s_qr_state = QR_ERROR; gf_copy(s_qr_url, sizeof s_qr_url, "二维码数据异常");
            s_force_redraw = 1;
            return;
        }
        gf_copy(s_qr_url, sizeof s_qr_url, url);
        gf_copy(s_qr_key, sizeof s_qr_key, key);
        qr_make_image();
        if (s_qr_size > 0) {
            s_qr_state = QR_WAIT;
            s_qr_next_poll = now + 1600u;
            diag_begin("QR_READY"); diag_kv("url_len", (uint32_t)gf_str_len(url)); diag_kv("modules", (uint32_t)s_qr_size); diag_end();
        } else {
            diag1("QR_ENCODE_FAIL", "len", (uint32_t)gf_str_len(url));
        }
        s_force_redraw = 1;
        return;
    }
    if ((s_qr_state == QR_WAIT || s_qr_state == QR_SCANNED) && now >= s_qr_next_poll) {
        qr_poll_blocking(now);
    }
}

static void logout(void)
{
    login_cancel();
    fav_cancel_reqs();
    if (s_net) {
        if (s_player.coin_state_req > 0) { s_net->req_free(s_player.coin_state_req); s_player.coin_state_req = 0; }
        if (s_player.coin_req > 0) { s_net->req_free(s_player.coin_req); s_player.coin_req = 0; }
    }
    s_player.coin_pending = 0;
    s_player.coin_deadline = 0;
    s_player.coin_multiply = 0;
    s_player.coin_known = 0;
    s_logged_in = 0;
    s_cookie[0] = 0; s_uname[0] = 0; s_uid[0] = 0;
    auth_clear_files();
    s_qr_state = QR_IDLE;
    qr_forget();
    s_fav_fid[0] = 0;
    s_fav_synced = 0;
    s_fav_err[0] = 0;
    s_fav_retry_at = 0;
    comment_post_reset();
    profile_on_logout();
    diag1("LOGOUT", "", 1);
    login_start();
    s_force_redraw = 1;
}

/* ======================================================================== */
/* search input, pinyin candidates + raw keyboard                           */
/* ======================================================================== */
static const char *k_quick[] = { "ASMR", "音乐", "助眠", "白噪音", "原神", "周杰伦", "游戏", "知识" };

static void pinyin_refresh(void)
{
    s_ncands = 0;
    s_cand_off = 0;
    s_cands[0][0] = 0;
    s_cand_for[0] = 0;
    /* Only the trailing lowercase run is the syllable being composed.  Earlier
     * commits may already contain Chinese, digits or spaces: search used to
     * demand that the ENTIRE box was [a-z], which made it impossible to type a
     * second Chinese word after picking a candidate. */
    int ilen = gf_str_len(s_search_input);
    int start = ilen;
    while (start > 0) {
        char c = s_search_input[start - 1];
        if (c >= 'a' && c <= 'z') start--;
        else break;
    }
    int plen = ilen - start;
    if (plen < 2 || plen >= (int)sizeof s_cand_for) return;
    for (int i = 0; i < plen; i++) s_cand_for[i] = s_search_input[start + i];
    s_cand_for[plen] = 0;
    if (!hb_fs_exists("/Data/Dict/dict.txt")) return;
    rn_file_t f;
    if (!rn_file_open(&f, "/Data/Dict/dict.txt")) return;
    static char line[192];
    int ll = 0;
    uint8_t rbuf[512];
    int done = 0;
    for (int guard = 0; guard < 2000 && !done && s_ncands < SEARCH_CAND_MAX; guard++) {
        uint32_t n = rn_file_read(&f, rbuf, sizeof rbuf);
        if (n == 0) done = 1;
        for (uint32_t bi = 0; bi < n && s_ncands < SEARCH_CAND_MAX; bi++) {
            char c = (char)rbuf[bi];
            if (c == '\r') continue;
            if (c == '\n' || ll >= (int)sizeof line - 1) {
                line[ll] = 0;
                ll = 0;
                char *tab = strchr(line, '\t');
                if (tab && (int)(tab - line) == plen && !strncmp(line, s_cand_for, (size_t)plen)) {
                    const char *def = tab + 1;
                    while (*def == ' ') def++;
                    if ((unsigned char)def[0] >= 0xE0) {
                        char cand[24]; int cn = 0, cps = 0;
                        while (*def && (unsigned char)*def >= 0x80 && cn < 20 && cps < 7) {
                            unsigned char u = (unsigned char)*def;
                            int nb = (u & 0xE0) == 0xC0 ? 2 : ((u & 0xF0) == 0xE0 ? 3 : 4);
                            if (cn + nb >= (int)sizeof cand) break;
                            for (int q = 0; q < nb && def[q]; q++) cand[cn++] = *def++;
                            cps++;
                        }
                        cand[cn] = 0;
                        int dup = 0;
                        for (int q = 0; q < s_ncands; q++) if (!strcmp(s_cands[q], cand)) { dup = 1; break; }
                        if (cn >= 3 && !dup) gf_copy(s_cands[s_ncands++], 24, cand);
                    }
                }
                if (n == 0) break;
                continue;
            }
            line[ll++] = c;
        }
        if (n == 0) break;
    }
    rn_file_close(&f);
}

static void search_input_changed(void)
{
    pinyin_refresh();
    s_force_redraw = 1;
}

static void search_submit(void)
{
    while (s_search_input[0] == ' ') {
        memmove(s_search_input, s_search_input + 1, strlen(s_search_input));
    }
    gf_copy(s_search_query, sizeof s_search_query, s_search_input);
    int n = gf_str_len(s_search_query);
    while (n > 0 && s_search_query[n - 1] == ' ') s_search_query[--n] = 0;
    if (!s_search_query[0]) return;
    s_search_editing = 0;
    s_ncands = 0;
    s_cand_off = 0;
    memset(&s_feeds[FEED_SEARCH], 0, sizeof(feed_t));
    diag_begin("SEARCH"); diag_ks("q", s_search_query); diag_end();
    feed_start_load(FEED_SEARCH, 0);
    s_force_redraw = 1;
}

static void open_search(void)
{
    s_search_return = (s_view == V_CHANNEL) ? V_CHANNEL : V_HOME;
    s_view = V_SEARCH;
    s_search_editing = 1;
    s_search_input[0] = 0;
    s_search_query[0] = 0;
    s_ncands = 0;
    s_cand_off = 0;
    memset(&s_feeds[FEED_SEARCH], 0, sizeof(feed_t));
    s_force_redraw = 1;
}

/* 0 = none, letters/space, 0x08 backspace, 0x01 clear, 0x02 submit */
static int search_key_hit(int x, int y)
{
    /* Same 4-row layout as the comment keyboard: digits, qwerty, asdf, zxcv. */
    static const char *rows[4] = { "1234567890", "qwertyuiop", "asdfghjkl,", "zxcvbnm" };
    if (y >= 398 && y < 432) {
        if (x >= 4 && x < 84) return ' ';
        if (x >= 86 && x < 138) return 0x01;
        if (x >= 140 && x < 234) return 0x02;
        return 0;
    }
    if (y < 260) return 0;
    int row = (y - 260) / 34;
    if (row < 0 || row > 3) return 0;
    int ky = 260 + row * 34;
    if (y >= ky + 30) return 0;
    int len = (int)strlen(rows[row]);
    for (int c = 0; c < len; c++) {
        int kx = 4 + c * 23;
        if (x >= kx && x < kx + 22) return (unsigned char)rows[row][c];
    }
    if (row == 3 && x >= 166 && x < 232) return 0x08;
    return 0;
}

static void search_key_press(int ch)
{
    int n = gf_str_len(s_search_input);
    if (ch == 0x02) { search_submit(); return; }
    if (ch == 0x01) { s_search_input[0] = 0; search_input_changed(); return; }
    if (ch == 0x08) {
        if (n == 0) return;
        int k = n - 1;
        while (k > 0 && ((unsigned char)s_search_input[k] & 0xC0) == 0x80) k--;
        s_search_input[k] = 0;
        search_input_changed();
        return;
    }
    if (ch == ' ') {
        if (!n || s_search_input[n - 1] == ' ') return;
    }
    if (n < (int)sizeof s_search_input - 2) {
        s_search_input[n] = (char)ch;
        s_search_input[n + 1] = 0;
        search_input_changed();
    }
}

/* ======================================================================== */
/* streaming player: playurl -> range chunks -> incremental fMP4 -> Helix   */
/* ======================================================================== */
static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static const uint8_t *s_asc;
static int s_asc_found_len;

static void scan_descs(const uint8_t *p, const uint8_t *end)
{
    while (p < end && !s_asc) {
        int tag = *p++;
        int len = 0, b;
        do {
            if (p >= end) return;
            b = *p++;
            len = (len << 7) | (b & 0x7f);
        } while (b & 0x80);
        if (p + len > end) return;
        if (tag == 0x03) {
            const uint8_t *q = p;
            if (q + 3 > p + len) return;
            q += 2;
            uint8_t fl = *q++;
            if (fl & 0x80) q += 2;
            if (fl & 0x40) { if (q < p + len) q += 1 + *q; }
            if (fl & 0x20) q += 2;
            if (q < p + len) scan_descs(q, p + len);
            if (s_asc) return;
        } else if (tag == 0x04) {
            if (len >= 13) scan_descs(p + 13, p + len);
            if (s_asc) return;
        } else if (tag == 0x05) {
            s_asc = p;
            s_asc_found_len = len;
            return;
        }
        p += len;
    }
}

static int find_esds_asc(const uint8_t *d, uint32_t n)
{
    s_asc = NULL;
    s_asc_found_len = 0;
    for (uint32_t i = 4; i + 12 < n; i++) {
        if (d[i] != 'e' || d[i + 1] != 's' || d[i + 2] != 'd' || d[i + 3] != 's') continue;
        uint32_t boxoff = i - 4;
        uint32_t sz = rd32(d + boxoff);
        if (sz < 16 || boxoff + sz > n) continue;
        scan_descs(d + i + 8, d + boxoff + sz);
        if (s_asc) return s_asc_found_len;
    }
    return 0;
}

static void player_free_decoder(void)
{
    if (s_dec) {
        AACFreeDecoder(s_dec);
        s_dec = 0;
    }
}

static void player_stop(void)
{
    if (s_net) {
        if (s_player.playurl_req > 0) { s_net->req_free(s_player.playurl_req); s_player.playurl_req = 0; }
        if (s_player.cid_req > 0) { s_net->req_free(s_player.cid_req); s_player.cid_req = 0; }
        if (s_player.audio_req > 0) { s_net->req_free(s_player.audio_req); s_player.audio_req = 0; }
        if (s_player.like_req > 0) { s_net->req_free(s_player.like_req); s_player.like_req = 0; }
        if (s_player.coin_state_req > 0) { s_net->req_free(s_player.coin_state_req); s_player.coin_state_req = 0; }
        if (s_player.coin_req > 0) { s_net->req_free(s_player.coin_req); s_player.coin_req = 0; }
        if (s_up_req > 0) { s_net->req_free(s_up_req); s_up_req = 0; }
    }
    s_up_req = 0;
    s_player.playurl_req = 0;
    s_player.cid_req = 0;
    s_player.audio_req = 0;
    s_player.like_req = 0;
    if (s_player.coin_pending) {
        diag_begin("COIN_CANCEL"); diag_ks("reason", "stop"); diag_ks("bvid", s_player.coin_bvid); diag_end();
    }
    s_player.coin_state_req = 0;
    s_player.coin_req = 0;
    s_player.coin_pending = 0;
    s_player.coin_deadline = 0;
    if (s_player.ao_opened) {
        const audio_out_t *ao = ao_sfx();
        if (ao) { ao->flush(); ao->pause(false); }
        s_player.ao_opened = 0;
    }
    player_free_decoder();
    s_player.frag_ready = 0;
    s_player.mdat_active = 0;
    s_player.buf_len = 0;
    s_player.dec_end = 0;
    s_player.fail_retry = 0;
}

static void player_fail(const char *msg, int code)
{
    gf_copy(s_player.errmsg, sizeof s_player.errmsg, msg ? msg : "播放失败");
    s_player.state = PS_ERROR;
    s_player.fail_retry = code;
    if (s_player.ao_opened) {
        const audio_out_t *ao = ao_sfx();
        if (ao) { ao->flush(); ao->pause(false); }
        s_player.ao_opened = 0;
    }
    player_free_decoder();
    if (s_net) {
        if (s_player.playurl_req > 0) { s_net->req_free(s_player.playurl_req); s_player.playurl_req = 0; }
        if (s_player.cid_req > 0) { s_net->req_free(s_player.cid_req); s_player.cid_req = 0; }
        if (s_player.audio_req > 0) { s_net->req_free(s_player.audio_req); s_player.audio_req = 0; }
    }
    diag_begin("PLAY_FAIL"); diag_ks("msg", s_player.errmsg); diag_kv("code", (uint32_t)code);
    diag_kv("loaded", s_player.bytes_loaded); diag_kv("consumed", s_player.bytes_consumed); diag_end();
    s_force_redraw = 1;
}

/* Collect baseUrl + backupUrl of the first audio object only: backups of the
 * same quality are byte-identical, while other qualities are different streams
 * and must never be spliced into a half-downloaded range. */
static int collect_audio_candidates(const char *json)
{
    s_player.ncand = 0;
    s_player.ci = 0;
    const char *q = strstr(json, "\"audio\":");
    if (!q) return 0;
    q = strchr(q, '[');
    if (!q) return 0;
    q++;
    while (*q == ' ' || *q == '\n' || *q == '\r' || *q == '\t') q++;
    if (*q != '{') return 0;
    const char *start = q;
    int depth = 0, instr = 0;
    while (*q) {
        char c = *q;
        if (instr) { if (c == '\\' && q[1]) q++; else if (c == '"') instr = 0; }
        else if (c == '"') instr = 1;
        else if (c == '{') depth++;
        else if (c == '}') { depth--; if (!depth) { q++; break; } }
        q++;
    }
    const char *end = q;
    const char *p = start;
    while (p < end && s_player.ncand < MAX_CAND) {
        if (*p == '"') {
            char *tmp = s_cand_tmp;
            json_decode_string(&p, tmp, CAND_LEN);
            if (!strncmp(tmp, "http", 4)) {
                int dup = 0;
                for (int i = 0; i < s_player.ncand; i++) if (!strcmp(s_player.cand[i], tmp)) { dup = 1; break; }
                if (!dup && gf_str_len(tmp) < CAND_LEN) {
                    gf_copy(s_player.cand[s_player.ncand], CAND_LEN, tmp);
                    s_player.ncand++;
                }
            }
            continue;
        }
        p++;
    }
    return s_player.ncand;
}

static void player_init_playback_state(void)
{
    player_t *pl = &s_player;
    pl->playurl_req = 0;
    pl->cid_req = 0;
    pl->cid_t0 = 0;
    pl->audio_req = 0;
    pl->seek_phase = 0;
    pl->seek_off = 0;
    pl->seek_init_len = 0;
    pl->base_ms = 0;
    pl->liked = 0;
    pl->like_known = 0;
    pl->like_req = 0;
    pl->like_pending = -1;
    pl->coin_multiply = 0;
    pl->coin_known = 0;
    pl->coin_state_req = 0;
    pl->coin_state_t0 = 0;
    pl->coin_req = 0;
    pl->coin_req_t0 = 0;
    pl->coin_pending = 0;
    pl->coin_deadline = 0;
    pl->coin_last_tick = 0;
    pl->coin_bvid[0] = 0;
    pl->coin_aid[0] = 0;
    pl->toast[0] = 0;
    pl->toast_until = 0;
    pl->audio_req_start = 0;
    pl->audio_fails = 0;
    pl->audio_retry_at = 0;
    pl->bytes_req = 0;
    pl->bytes_loaded = 0;
    pl->eof = 0;
    pl->buf_len = 0;
    pl->bytes_consumed = 0;
    pl->asc_ok = 0;
    pl->ch = pl->sr = pl->aot = 0;
    pl->ao_opened = 0;
    pl->frag_ready = 0;
    pl->frag_samples = 0;
    pl->frag_total = 0;
    pl->mdat_active = 0;
    pl->mdat_box_len = 0;
    pl->mdat_payload_len = 0;
    pl->mdat_pos = 0;
    pl->frag_idx = 0;
    pl->dec_end = 0;
    pl->submitted_frames = 0;
    pl->start_ms = 0;
    pl->paused_elapsed_ms = 0;
    pl->last_log_ms = 0;
    pl->buffering_since = hb_time_uptime_ms();
    pl->logged_start = 0;
    pl->errmsg[0] = 0;
    s_seg_count = 0;
    s_sidx_ok = 0;
    s_sidx_timescale = 0;
    s_seek_dragging = 0;
    s_seek_preview_ms = 0;
    pl->fail_retry = 0;
    pl->ci = 0;
    pl->ncand = 0;
}

static void like_start_check(void)
{
    player_t *pl = &s_player;
    if (!s_net || !s_logged_in || !pl->item.bvid[0]) return;
    char url[180];
    gf_copy(url, sizeof url, "https://api.bilibili.com/x/web-interface/archive/has/like?bvid=");
    gf_append(url, sizeof url, pl->item.bvid);
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 12000;
    o.max_body = 8u * 1024u;
    pl->like_t0 = hb_time_uptime_ms();
    pl->like_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
    if (pl->like_req > 0) pl->like_req |= 0;   /* request active; sign in like_pending */
    else pl->like_req = 0;
}

static void like_poll(uint32_t now)
{
    player_t *pl = &s_player;
    if (pl->like_req <= 0 || !s_net) return;
    const char *body = NULL; uint32_t len = 0; int status = 0;
    nn_req_state_t st = s_net->req_poll(pl->like_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) {
        if ((int32_t)(now - pl->like_t0) > 15000) {
            s_net->req_free(pl->like_req); pl->like_req = 0;
            if (pl->like_pending >= 0) player_toast("点赞超时，请稍后重试");
        }
        return;
    }
    int id = pl->like_req; pl->like_req = 0;
    int want = pl->like_pending; pl->like_pending = -1;
    int okhttp = (st == NN_REQ_DONE && status == 200 && body);
    long code = okhttp ? jr_num(body, body + len, "code") : -1;
    if (want < 0) {
        /* state check (archive/has/like): data is 0/1 */
        if (okhttp && code == 0) {
            long dv = jr_num(body, body + len, "data");
            pl->liked = dv > 0 ? 1 : 0;
            pl->like_known = 1;
            diag_begin("LIKE_STATE"); diag_kv("liked", (uint32_t)pl->liked); diag_end();
        } else if (code == -101) {
            pl->liked = 0; pl->like_known = 1;
        }
    } else if (okhttp && code == 0) {
        pl->liked = want ? 1 : 0;
        pl->like_known = 1;
        player_toast(want ? "已点赞" : "已取消点赞");
        diag_begin("LIKE_OK"); diag_kv("liked", (uint32_t)pl->liked); diag_end();
    } else {
        if (code == -101) player_toast("登录已过期，请重新登录");
        else if (code == 65006) { pl->liked = 1; pl->like_known = 1; player_toast("已经点过赞了"); }
        else player_toast(want ? "点赞失败，请稍后重试" : "取消点赞失败，请稍后重试");
        diag_begin("LIKE_FAIL"); diag_kv("want", (uint32_t)want); diag_kv("status", (uint32_t)status); diag_kv("code", (uint32_t)code); diag_end();
    }
    s_net->req_free(id);
    s_force_redraw = 1;
}

static void player_toggle_like(void)
{
    player_t *pl = &s_player;
    if (!pl->active || !pl->item.bvid[0]) return;
    if (!s_logged_in) { player_toast("请先登录后点赞"); return; }
    if (pl->like_req > 0) { player_toast("正在处理…"); return; }
    if (!pl->item.aid[0]) { player_toast("缺少视频 ID，无法点赞"); return; }
    int want = pl->liked ? 0 : 1;
    char body[260];
    gf_copy(body, sizeof body, "bvid=");
    gf_append(body, sizeof body, pl->item.bvid);
    gf_append(body, sizeof body, "&like=");
    gf_append(body, sizeof body, want ? "1" : "2");
    gf_append(body, sizeof body, "&csrf=");
    gf_append(body, sizeof body, s_csrf);
    const char *extra = "Content-Type: application/x-www-form-urlencoded\r\nOrigin: https://www.bilibili.com\r\n";
    char *hdr = (char *)build_headers(s_hdr_tmp, sizeof s_hdr_tmp, extra);
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 15000;
    o.max_body = 16u * 1024u;
    pl->like_pending = want;
    pl->like_t0 = hb_time_uptime_ms();
    pl->like_req = s_net->req_http("POST", "https://api.bilibili.com/x/web-interface/archive/like",
                                   hdr, body, (uint32_t)gf_str_len(body), &o);
    if (pl->like_req <= 0) {
        pl->like_req = 0; pl->like_pending = -1;
        player_toast("点赞请求失败，请稍后重试");
    }
}

/* ---------- coin (投币) ----------
 * Tapping 投币 only ARMS it.  The real POST /x/web-interface/coin/add is sent
 * after 15 s.  The arming is cancelled immediately if the user taps 投币 again,
 * the network drops, login/video/player state changes, or the app stops being
 * serviced (frame heartbeat gap: Home/sleep/freeze).  No coin is spent until
 * the delayed POST is actually sent. */
#define COIN_DELAY_MS 15000u
#define COIN_STALL_MS 1200u

static void coin_cancel_pending(const char *reason)
{
    player_t *pl = &s_player;
    if (!pl->coin_pending) return;
    pl->coin_pending = 0;
    pl->coin_deadline = 0;
    diag_begin("COIN_CANCEL"); diag_ks("reason", reason); diag_ks("bvid", pl->coin_bvid); diag_end();
    s_force_redraw = 1;
}

static void coin_start_check(void)
{
    player_t *pl = &s_player;
    if (pl->coin_state_req > 0 && s_net) { s_net->req_free(pl->coin_state_req); pl->coin_state_req = 0; }
    pl->coin_multiply = 0;
    pl->coin_known = 0;
    if (!s_net || !s_logged_in || !pl->item.bvid[0]) return;
    char url[200];
    url[0] = 0;
    gf_append(url, sizeof url, "https://api.bilibili.com/x/web-interface/archive/coins?bvid=");
    gf_append(url, sizeof url, pl->item.bvid);
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 12000;
    o.max_body = 8u * 1024u;
    pl->coin_state_t0 = hb_time_uptime_ms();
    pl->coin_state_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
    if (pl->coin_state_req <= 0) pl->coin_state_req = 0;
}

static void coin_send(uint32_t now)
{
    player_t *pl = &s_player;
    if (!s_net || !s_logged_in || !s_csrf[0] || !s_online) {
        player_toast("网络或登录状态异常，已取消投币");
        diag_begin("COIN_CANCEL"); diag_ks("reason", "send_state"); diag_ks("bvid", pl->coin_bvid); diag_end();
        return;
    }
    if (!pl->coin_aid[0] && !pl->coin_bvid[0]) return;
    char body[280];
    body[0] = 0;
    if (pl->coin_aid[0]) {
        gf_append(body, sizeof body, "aid=");
        gf_append(body, sizeof body, pl->coin_aid);
    } else {
        gf_append(body, sizeof body, "bvid=");
        gf_append(body, sizeof body, pl->coin_bvid);
    }
    gf_append(body, sizeof body, "&multiply=1&select_like=0&csrf=");
    gf_append(body, sizeof body, s_csrf);

    char ref[96];
    ref[0] = 0;
    gf_append(ref, sizeof ref, "https://www.bilibili.com/video/");
    gf_append(ref, sizeof ref, pl->coin_bvid);
    gf_append(ref, sizeof ref, "/");
    const char *extra = "Content-Type: application/x-www-form-urlencoded\r\nOrigin: https://www.bilibili.com\r\n";
    char *hdr = (char *)build_headers_ref(s_hdr_tmp, sizeof s_hdr_tmp, extra, ref);
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 20000;
    o.max_body = 16u * 1024u;
    pl->coin_req_t0 = now;
    pl->coin_req = s_net->req_http("POST", "https://api.bilibili.com/x/web-interface/coin/add",
                                   hdr, body, (uint32_t)gf_str_len(body), &o);
    if (pl->coin_req <= 0) {
        pl->coin_req = 0;
        player_toast("投币请求失败，请稍后重试");
        diag_begin("COIN_SEND_FAIL"); diag_end();
    } else {
        player_toast("正在投币…");
        diag_begin("COIN_SEND"); diag_ks("bvid", pl->coin_bvid); diag_kv("multiply", 1); diag_end();
    }
    s_force_redraw = 1;
}

static void player_toggle_coin(uint32_t now)
{
    player_t *pl = &s_player;
    if (!pl->active || (!pl->item.bvid[0] && !pl->item.aid[0])) return;
    if (pl->coin_pending) {
        coin_cancel_pending("tap");
        player_toast("已取消投币");
        return;
    }
    if (pl->coin_req > 0) { player_toast("正在投币，请稍候"); return; }
    if (!s_logged_in) { player_toast("请先登录后投币"); return; }
    if (!s_net || !s_online) { player_toast("网络未连接，无法投币"); return; }
    if (pl->coin_known && pl->coin_multiply > 0) { player_toast("已投过币"); return; }
    if (!pl->coin_known && pl->coin_state_req <= 0) coin_start_check();
    gf_copy(pl->coin_bvid, sizeof pl->coin_bvid, pl->item.bvid);
    gf_copy(pl->coin_aid, sizeof pl->coin_aid, pl->item.aid);
    pl->coin_deadline = now + COIN_DELAY_MS;
    pl->coin_pending = 1;
    pl->coin_last_tick = now;
    pl->toast[0] = 0;
    diag_begin("COIN_ARM"); diag_ks("bvid", pl->coin_bvid); diag_kv("delay_ms", COIN_DELAY_MS); diag_end();
    s_force_redraw = 1;
}

static void coin_poll(uint32_t now)
{
    player_t *pl = &s_player;
    if (!s_net) return;

    if (pl->coin_state_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(pl->coin_state_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - pl->coin_state_t0) > 15000) {
                s_net->req_free(pl->coin_state_req); pl->coin_state_req = 0;
                diag_begin("COIN_STATE_FAIL"); diag_ks("reason", "timeout"); diag_end();
            }
        } else {
            int id = pl->coin_state_req; pl->coin_state_req = 0;
            int okhttp = (st == NN_REQ_DONE && status == 200 && body);
            long code = okhttp ? jr_num(body, body + len, "code") : -1;
            if (okhttp && code == 0) {
                long m = jr_num(body, body + len, "multiply");
                if (m < 0) m = 0;
                if (m > 2) m = 2;
                pl->coin_multiply = (int)m;
                pl->coin_known = 1;
                diag_begin("COIN_STATE"); diag_kv("multiply", (uint32_t)m); diag_end();
            } else {
                diag_begin("COIN_STATE_FAIL"); diag_kv("status", (uint32_t)status); diag_kv("code", (uint32_t)code); diag_end();
            }
            s_net->req_free(id);
            s_force_redraw = 1;
        }
    }

    if (pl->coin_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(pl->coin_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - pl->coin_req_t0) > 20000) {
                s_net->req_free(pl->coin_req); pl->coin_req = 0;
                player_toast("投币结果未知，请稍后确认");
                diag_begin("COIN_FAIL"); diag_ks("reason", "timeout"); diag_end();
                coin_start_check();
            }
        } else {
            int id = pl->coin_req; pl->coin_req = 0;
            int okhttp = (st == NN_REQ_DONE && status == 200 && body);
            long code = okhttp ? jr_num(body, body + len, "code") : -1;
            if (okhttp && code == 0) {
                pl->coin_multiply = 1;
                pl->coin_known = 1;
                player_toast("已投币");
                diag_begin("COIN_OK"); diag_ks("bvid", pl->coin_bvid); diag_end();
            } else {
                const char *msg = "投币失败，请稍后重试";
                if (code == -101) msg = "登录已过期，请重新登录";
                else if (code == -102) msg = "账号状态异常，无法投币";
                else if (code == -104) msg = "硬币不足，无法投币";
                else if (code == -111) msg = "登录校验失败，请重新登录";
                else if (code == -400) msg = "投币请求错误，请稍后重试";
                else if (code == 10003) msg = "视频不存在，无法投币";
                else if (code == 34002) msg = "不能给自己投币";
                else if (code == 34003) msg = "投币数量异常";
                else if (code == 34004) msg = "投币间隔太短，请稍后重试";
                else if (code == 34005) { msg = "超过投币上限"; pl->coin_multiply = 2; pl->coin_known = 1; }
                player_toast(msg);
                diag_begin("COIN_FAIL"); diag_kv("status", (uint32_t)status); diag_kv("code", (uint32_t)code); diag_end();
                if (code != -101 && code != -102 && code != -111 && code != 34005) coin_start_check();
            }
            s_net->req_free(id);
            s_force_redraw = 1;
        }
    }

    if (pl->coin_pending) {
        if (pl->coin_last_tick && (int32_t)(now - pl->coin_last_tick) > (int32_t)COIN_STALL_MS) {
            coin_cancel_pending("gap");
            if (s_view == V_PLAYER) player_toast("设备状态异常，已取消投币");
        } else if (!s_net || !s_online) {
            coin_cancel_pending("offline");
            if (s_view == V_PLAYER) player_toast("网络断开，已取消投币");
        } else if (!s_logged_in || !s_csrf[0]) {
            coin_cancel_pending("login");
            if (s_view == V_PLAYER) player_toast("登录状态异常，已取消投币");
        } else if (s_view != V_PLAYER) {
            coin_cancel_pending("view");
        } else if (!pl->active || strcmp(pl->item.bvid, pl->coin_bvid) != 0 ||
                   (pl->coin_aid[0] && strcmp(pl->item.aid, pl->coin_aid) != 0)) {
            coin_cancel_pending("video");
        } else if (pl->coin_known && pl->coin_multiply > 0) {
            coin_cancel_pending("already");
            player_toast("已投过币");
        } else if (pl->state == PS_ERROR) {
            coin_cancel_pending("player_error");
            player_toast("播放异常，已取消投币");
        } else if ((int32_t)(now - pl->coin_deadline) >= 0) {
            if (!pl->coin_known) {
                coin_cancel_pending("unknown_state");
                player_toast("无法确认投币状态，已取消投币");
            } else {
                pl->coin_pending = 0;
                pl->coin_deadline = 0;
                coin_send(now);
            }
        }
    }
    pl->coin_last_tick = now;
}

/* ---------- comments ---------- */
static int wrap_comment_lines(const char *text, char out[COMMENT_LINES][64])
{
    char clean[420];
    int cl = 0;
    int last_sp = 0;
    for (const char *p = text; *p && cl < (int)sizeof clean - 2; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        if (c == ' ') { if (cl == 0 || clean[cl - 1] == ' ') continue; last_sp = cl; }
        (void)last_sp;
        clean[cl++] = (char)c;
    }
    while (cl > 0 && clean[cl - 1] == ' ') cl--;
    clean[cl] = 0;
    if (!cl) { gf_copy(out[0], 64, "（空评论）"); return 1; }
    const int maxw = 170;
    int pos = 0;
    int nl = 0;
    while (pos < cl && nl < COMMENT_LINES) {
        while (pos < cl && clean[pos] == ' ') pos++;
        if (pos >= cl) break;
        int fullw = 0;
        rn_text_measure(clean + pos, RN_FONT_SM, false, &fullw, 0);
        if (fullw <= maxw || nl == COMMENT_LINES - 1) {
            char tmp[192];
            rn_utf8_fit_ellipsis(clean + pos, RN_FONT_SM, false, maxw, tmp);
            gf_copy(out[nl], 64, tmp);
            nl++;
            break;
        }
        int len = gf_str_len(clean + pos);
        static uint8_t cp[192];
        int ncp = 0;
        for (int i = 0; i < len && ncp < 190; i++)
            if (((unsigned char)clean[pos + i] & 0xC0) != 0x80) cp[ncp++] = (uint8_t)i;
        cp[ncp] = (uint8_t)len;
        int lo = 1, hi = ncp - 1, best = 1;
        while (lo <= hi) {
            int mid = (lo + hi) >> 1;
            int cut = cp[mid];
            char tmp[192];
            int n = cut < 180 ? cut : 180;
            memcpy(tmp, clean + pos, (size_t)n); tmp[n] = 0;
            int w = 0;
            rn_text_measure(tmp, RN_FONT_SM, false, &w, 0);
            if (w <= maxw) { best = mid; lo = mid + 1; } else hi = mid - 1;
        }
        int cut = cp[best];
        while (cut > 0 && clean[pos + cut - 1] == ' ') cut--;
        if (cut < 1) cut = cp[1] > 0 ? cp[1] : 1;
        char tmp[192];
        int n = cut < 180 ? cut : 180;
        memcpy(tmp, clean + pos, (size_t)n); tmp[n] = 0;
        gf_copy(out[nl], 64, tmp);
        nl++;
        pos += cut;
    }
    return nl ? nl : 1;
}

static void make_avatar_url(char *out, int cap, const char *u)
{
    out[0] = 0;
    if (!u || !u[0]) return;
    const char *p = u;
    if (!strncmp(p, "http://", 7)) { gf_append(out, cap, "https://"); p += 7; }
    else if (!strncmp(p, "https://", 8)) { gf_append(out, cap, "https://"); p += 8; }
    else if (p[0] == '/' && p[1] == '/') { gf_append(out, cap, "https://"); p += 2; }
    else gf_append(out, cap, "https://");
    while (*p && *p != '@' && *p != '?' && *p != '#') {
        int n = gf_str_len(out);
        if (n >= cap - 1) break;
        out[n] = *p; out[n + 1] = 0;
        p++;
    }
    gf_append(out, cap, "@32w_32h_1c.jpg");
}

static void avatars_cancel(void)
{
    if (s_net && s_avatar_req > 0) { s_net->req_free(s_avatar_req); s_avatar_req = 0; }
    s_avatar_req = 0;
    if (s_avatar_cur >= 0 && s_avatar_cur < MAX_COMMENTS) s_comments[s_avatar_cur].av_state = 0;
    s_avatar_cur = -1;
}

/* Fetch comment avatars one at a time (32x32 JPEG) while the comments view is
 * open.  Decoding reuses the proven file-based JPEG path via a temp file. */
static void avatars_poll(uint32_t now)
{
    if (!s_net) return;
    if (s_view != V_COMMENTS) { if (s_avatar_req > 0) avatars_cancel(); return; }
    if (s_avatar_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(s_avatar_req, &body, &len, &status);
        int idx = s_avatar_cur;
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - s_avatar_t0) > 12000) {
                s_net->req_free(s_avatar_req); s_avatar_req = 0; s_avatar_cur = -1;
                if (idx >= 0 && idx < MAX_COMMENTS) s_comments[idx].av_state = 3;
                diag1("AVATAR_FAIL", "idx", (uint32_t)idx);
            }
            return;
        }
        int id = s_avatar_req; s_avatar_req = 0; s_avatar_cur = -1;
        int ok = (st == NN_REQ_DONE && status == 200 && body && len > 16 && len < 24000u);
        if (ok && idx >= 0 && idx < MAX_COMMENTS) {
            static const char avtmp[] = "/Data/BiliMusic/covers/.avtmp.jpg";
            hb_fs_write(avtmp, body, len);
            if (decode_cover_file(avtmp, s_avatar_px[idx], AVATAR_PX, AVATAR_PX, NULL)) {
                s_comments[idx].av_state = 2;
                diag_begin("AVATAR_OK"); diag_kv("idx", (uint32_t)idx); diag_kv("len", len); diag_end();
            } else {
                s_comments[idx].av_state = 3;
                diag_begin("AVATAR_DECODE_FAIL"); diag_kv("idx", (uint32_t)idx); diag_kv("len", len); diag_end();
            }
        } else if (idx >= 0 && idx < MAX_COMMENTS) {
            s_comments[idx].av_state = 3;
            diag_begin("AVATAR_FAIL"); diag_kv("idx", (uint32_t)idx); diag_kv("status", (uint32_t)status); diag_end();
        }
        s_net->req_free(id);
        s_force_redraw = 1;
        return;
    }
    for (int i = 0; i < s_ncomments; i++) {
        if (s_comments[i].av_state == 0 && s_comments[i].avatar[0]) {
            char url[240];
            make_avatar_url(url, sizeof url, s_comments[i].avatar);
            nn_http_opts_t o;
            memset(&o, 0, sizeof o);
            o.timeout_ms = 12000;
            o.max_body = 48u * 1024u;
            s_avatar_cur = i;
            s_comments[i].av_state = 1;
            s_avatar_t0 = now;
            s_avatar_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
            if (s_avatar_req <= 0) { s_avatar_req = 0; s_comments[i].av_state = 3; s_avatar_cur = -1; }
            return;
        }
    }
}

static void comments_cancel(void)
{
    avatars_cancel();
    if (s_net && s_comment_req > 0) { s_net->req_free(s_comment_req); s_comment_req = 0; }
    s_comment_req = 0;
    s_comment_loading = 0;
}

static void comments_start(void)
{
    if (!s_player.active || !s_player.item.aid[0]) {
        gf_copy(s_comment_err, sizeof s_comment_err, "缺少视频信息，无法加载评论");
        s_comment_loaded = 1; s_ncomments = 0; s_comment_loading = 0;
        s_view = V_COMMENTS;
        s_force_redraw = 1;
        return;
    }
    comments_cancel();
    s_comment_notice[0] = 0;
    s_comment_notice_until = 0;
    gf_copy(s_comment_bvid, sizeof s_comment_bvid, s_player.item.bvid);
    gf_copy(s_comment_aid, sizeof s_comment_aid, s_player.item.aid);
    s_ncomments = 0;
    s_comment_total = 0;
    s_comment_up_mid[0] = 0;
    for (int i = 0; i < MAX_COMMENTS; i++) {
        s_comments[i].av_state = 0;
        s_comments[i].avatar[0] = 0;
    }
    s_comment_scroll = 0;
    s_comment_vel = 0;
    s_comment_err[0] = 0;
    s_comment_loaded = 0;
    s_comment_loading = 1;
    s_comment_t0 = hb_time_uptime_ms();
    s_view = V_COMMENTS;
    wbi_prepare();
    s_force_redraw = 1;
    char url[220];
    gf_copy(url, sizeof url, "https://api.bilibili.com/x/v2/reply/main?type=1&oid=");
    gf_append(url, sizeof url, s_comment_aid);
    gf_append(url, sizeof url, "&mode=3&next=0&ps=20");
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 20000;
    o.max_body = 256u * 1024u;
    s_comment_req = s_net ? s_net->req_http("GET", url, req_headers(), NULL, 0, &o) : 0;
    if (s_comment_req <= 0) {
        s_comment_req = 0; s_comment_loading = 0; s_comment_loaded = 1;
        gf_copy(s_comment_err, sizeof s_comment_err, "评论加载失败，轻触重试");
    } else {
        diag_begin("COMMENTS_REQ"); diag_ks("aid", s_comment_aid); diag_end();
    }
}

static void close_comments(void)
{
    comments_cancel();
    avatars_cancel();
    s_view = V_PLAYER;
    s_force_redraw = 1;
}

static int comment_card_h(int idx)
{
    return 54 + s_comments[idx].nlines * 17;   /* + a reply pill row */
}
static int comments_total_h(void)
{
    int h = 0;
    for (int i = 0; i < s_ncomments; i++) h += comment_card_h(i) + 8;
    if (s_comment_total > (uint32_t)s_ncomments) h += 32;
    return h;
}
static void comments_clamp_scroll(void)
{
    int view = RN_SCREEN_H - 50;
    int maxs = comments_total_h() - view;
    if (maxs < 0) maxs = 0;
    if (s_comment_scroll < 0) s_comment_scroll = 0;
    if (s_comment_scroll > maxs) s_comment_scroll = maxs;
}

static int comment_index_at(int y)
{
    int yy = 50 - s_comment_scroll;
    for (int i = 0; i < s_ncomments; i++) {
        int ch = comment_card_h(i);
        if (y >= yy && y < yy + ch) return i;
        yy += ch + 8;
    }
    return -1;
}

static void comments_poll(uint32_t now)
{
    if (s_comment_req <= 0 || !s_net) return;
    const char *body = NULL; uint32_t len = 0; int status = 0;
    nn_req_state_t st = s_net->req_poll(s_comment_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) {
        if ((int32_t)(now - s_comment_t0) > 32000) {
            s_net->req_free(s_comment_req); s_comment_req = 0;
            s_comment_loading = 0; s_comment_loaded = 1;
            gf_copy(s_comment_err, sizeof s_comment_err, "评论加载超时，轻触重试");
            s_force_redraw = 1;
        }
        return;
    }
    int id = s_comment_req; s_comment_req = 0;
    s_comment_loading = 0;
    s_comment_loaded = 1;
    if (st != NN_REQ_DONE || status != 200 || !body) {
        s_net->req_free(id);
        gf_copy(s_comment_err, sizeof s_comment_err, "评论加载失败，轻触重试");
        s_force_redraw = 1;
        return;
    }
    long code = jr_num(body, body + len, "code");
    if (code != 0) {
        s_net->req_free(id);
        gf_copy(s_comment_err, sizeof s_comment_err, code == -101 ? "请先登录后查看评论" : "评论加载失败，轻触重试");
        diag1("COMMENTS_FAIL", "code", (uint32_t)code);
        s_force_redraw = 1;
        return;
    }
    s_ncomments = 0;
    {
        const char *up = jr_in(body, body + len, "\"upper\":{");
        if (up) extract_num_field(up, body + len, "mid", s_comment_up_mid, sizeof s_comment_up_mid);
    }
    const char *p = strstr(body, "\"replies\":[");
    const char *end = body + len;
    if (p) {
        p = strchr(p, '[') + 1;
        while (p < end && s_ncomments < MAX_COMMENTS) {
            if (*p == '{') {
                const char *s = p;
                int depth = 0, instr = 0;
                while (p < end) {
                    char c = *p;
                    if (instr) { if (c == '\\' && p + 1 < end) p++; else if (c == '"') instr = 0; }
                    else if (c == '"') instr = 1;
                    else if (c == '{') depth++;
                    else if (c == '}') { depth--; if (!depth) { p++; break; } }
                    p++;
                }
                const char *e = p;
                comment_t *cm = &s_comments[s_ncomments];
                memset(cm, 0, sizeof *cm);
                cm->level = -1;
                const char *mem = jr_in(s, e, "\"member\":{");
                if (mem) {
                    jr_str(mem, e, "uname", cm->user, sizeof cm->user);
                    jr_str(mem, e, "avatar", cm->avatar, sizeof cm->avatar);
                    extract_num_field(mem, e, "mid", cm->mid, sizeof cm->mid);
                    const char *li = jr_in(mem, e, "\"level_info\":{");
                    if (li) { long lv = jr_num(li, e, "current_level"); if (lv >= 0 && lv <= 7) cm->level = (int)lv; }
                }
                if (!cm->user[0]) gf_copy(cm->user, sizeof cm->user, "B 站用户");
                extract_num_field(s, e, "rpid", cm->rpid, sizeof cm->rpid);
                const char *ct = jr_in(s, e, "\"content\":{");
                char msg[512]; msg[0] = 0;
                if (ct) jr_str(ct, e, "message", msg, sizeof msg);
                html_clean(msg);
                cm->nlines = wrap_comment_lines(msg, cm->lines);
                long lk = jr_num(s, e, "like");
                cm->likes = lk > 0 ? (uint32_t)lk : 0;
                long ctime = jr_num(s, e, "ctime");
                cm->ctime = ctime > 0 ? (uint32_t)ctime : 0;
                if (cm->lines[0][0]) s_ncomments++;
                continue;
            }
            if (*p == ']') break;
            p++;
        }
    }
    s_net->req_free(id);
    {
        long ac = jr_num(body, end, "all_count");
        s_comment_total = ac > 0 ? (uint32_t)ac : (uint32_t)s_ncomments;
    }
    s_comment_scroll = 0;
    s_comment_err[0] = 0;
    comments_clamp_scroll();
    diag_begin("COMMENTS_OK"); diag_kv("count", (uint32_t)s_ncomments); diag_kv("total", s_comment_total); diag_end();
    s_force_redraw = 1;
}

/* ---------- comment composer: text, pinyin candidates, WBI-signed POST ---------- */
static void comment_notice(const char *m)
{
    gf_copy(s_comment_notice, sizeof s_comment_notice, m);
    s_comment_notice_until = hb_time_uptime_ms() + 2600u;
    s_force_redraw = 1;
}

static void cedit_error(const char *m)
{
    gf_copy(s_cedit_err, sizeof s_cedit_err, m);
    s_force_redraw = 1;
}

/* Look up the pinyin dict for the pending uncommitted syllable.  Same file and
 * format as the search pinyin helper, but operates on the trailing token of the
 * comment instead of the whole search box. */
static void cedit_pinyin_refresh(void)
{
    s_cedit_ncands = 0;
    s_cedit_cands[0][0] = 0;
    int ilen = gf_str_len(s_cedit_pinyin);
    if (ilen < 2 || ilen > COMMENT_PINYIN_MAX) return;
    for (int i = 0; i < ilen; i++) {
        char c = s_cedit_pinyin[i];
        if (c < 'a' || c > 'z') return;
    }
    if (!hb_fs_exists("/Data/Dict/dict.txt")) return;
    rn_file_t f;
    if (!rn_file_open(&f, "/Data/Dict/dict.txt")) return;
    static char line[192];
    int ll = 0;
    uint8_t rbuf[512];
    int done = 0;
    for (int guard = 0; guard < 2000 && !done && s_cedit_ncands < 5; guard++) {
        uint32_t n = rn_file_read(&f, rbuf, sizeof rbuf);
        if (n == 0) done = 1;
        for (uint32_t bi = 0; bi < n && s_cedit_ncands < 5; bi++) {
            char c = (char)rbuf[bi];
            if (c == '\r') continue;
            if (c == '\n' || ll >= (int)sizeof line - 1) {
                line[ll] = 0;
                ll = 0;
                char *tab = strchr(line, '\t');
                if (tab && (int)(tab - line) == ilen && !strncmp(line, s_cedit_pinyin, (size_t)ilen)) {
                    const char *def = tab + 1;
                    while (*def == ' ') def++;
                    if ((unsigned char)def[0] >= 0xE0) {
                        char cand[20]; int cn = 0, cps = 0;
                        while (*def && (unsigned char)*def >= 0x80 && cn < 16 && cps < 4) {
                            unsigned char u = (unsigned char)*def;
                            int nb = (u & 0xE0) == 0xC0 ? 2 : ((u & 0xF0) == 0xE0 ? 3 : 4);
                            if (cn + nb >= (int)sizeof cand) break;
                            for (int q = 0; q < nb && def[q]; q++) cand[cn++] = *def++;
                            cps++;
                        }
                        cand[cn] = 0;
                        int dup = 0;
                        for (int q = 0; q < s_cedit_ncands; q++) if (!strcmp(s_cedit_cands[q], cand)) { dup = 1; break; }
                        if (cn >= 3 && !dup) gf_copy(s_cedit_cands[s_cedit_ncands++], 20, cand);
                    }
                }
                if (n == 0) break;
                continue;
            }
            line[ll++] = c;
        }
        if (n == 0) break;
    }
    rn_file_close(&f);
}

static int cedit_append(const char *add)
{
    int n = gf_str_len(s_cedit_text);
    int a = gf_str_len(add);
    if (n + a > COMMENT_EDIT_MAX) return 0;
    memcpy(s_cedit_text + n, add, (size_t)a + 1);
    return 1;
}

static int cedit_commit_pending(int add_space)
{
    if (!s_cedit_pinyin[0]) return 1;
    if (!cedit_append(s_cedit_pinyin)) return 0;
    s_cedit_pinyin[0] = 0;
    s_cedit_ncands = 0;
    if (add_space) {
        int n = gf_str_len(s_cedit_text);
        if (n > 0 && s_cedit_text[n - 1] != ' ' && n < COMMENT_EDIT_MAX) {
            s_cedit_text[n] = ' '; s_cedit_text[n + 1] = 0;
        }
    }
    return 1;
}

static void cedit_trim(void)
{
    char *p = s_cedit_text;
    while (*p == ' ') p++;
    if (p != s_cedit_text) memmove(s_cedit_text, p, strlen(p) + 1);
    int n = gf_str_len(s_cedit_text);
    while (n > 0 && s_cedit_text[n - 1] == ' ') s_cedit_text[--n] = 0;
}

static void comment_edit_open(const comment_t *reply)
{
    if (s_cedit_req > 0) return;
    if (!s_logged_in) { comment_notice("请先在首页右上角登录"); return; }
    if (!s_player.active || !s_comment_aid[0] || !s_player.item.bvid[0]) {
        comment_notice("缺少视频信息，无法发评论"); return;
    }
    if (!s_comment_loaded || s_comment_loading) { comment_notice("评论正在加载，请稍候再试"); return; }
    if (s_comment_err[0] && s_ncomments == 0) { comment_notice("评论加载失败，请稍后重试"); return; }
    if (reply) {
        if (!reply->rpid[0]) { comment_notice("这条评论暂时无法回复"); return; }
        gf_copy(s_cedit_reply_rpid, sizeof s_cedit_reply_rpid, reply->rpid);
        gf_copy(s_cedit_reply_user, sizeof s_cedit_reply_user, reply->user);
    } else {
        s_cedit_reply_rpid[0] = 0;
        s_cedit_reply_user[0] = 0;
    }
    s_cedit_text[0] = 0;
    s_cedit_pinyin[0] = 0;
    s_cedit_ncands = 0;
    s_cedit_err[0] = 0;
    s_cedit_sending = 0;
    s_comment_notice[0] = 0;
    s_view = V_COMMENT_EDIT;
    wbi_time_start();   /* opening the editor refreshes wts even after a long idle */
    wbi_prepare();
    diag_begin("COMMENT_EDIT"); diag_kv("reply", (uint32_t)(s_cedit_reply_rpid[0] ? 1 : 0)); diag_end();
    s_force_redraw = 1;
}

static void comment_edit_close(void)
{
    if (s_cedit_sending) { cedit_error("评论正在发送，请稍候"); return; }
    s_cedit_req = 0;
    s_cedit_text[0] = 0;
    s_cedit_pinyin[0] = 0;
    s_cedit_ncands = 0;
    s_cedit_err[0] = 0;
    s_cedit_reply_rpid[0] = 0;
    s_cedit_reply_user[0] = 0;
    s_view = V_COMMENTS;
    s_force_redraw = 1;
}

static void comment_edit_key(int ch, uint32_t now)
{
    if (ch == 0x01) {
        s_cedit_text[0] = 0; s_cedit_pinyin[0] = 0; s_cedit_ncands = 0; s_cedit_err[0] = 0;
        s_force_redraw = 1; return;
    }
    if (ch == 0x08) {
        s_cedit_err[0] = 0;
        if (s_cedit_pinyin[0]) {
            int n = gf_str_len(s_cedit_pinyin);
            s_cedit_pinyin[n > 0 ? n - 1 : 0] = 0;
            cedit_pinyin_refresh();
        } else {
            int n = gf_str_len(s_cedit_text);
            if (n > 0) {
                int k = n - 1;
                while (k > 0 && ((unsigned char)s_cedit_text[k] & 0xC0) == 0x80) k--;
                s_cedit_text[k] = 0;
            }
        }
        s_force_redraw = 1; return;
    }
    if (ch == ' ') {
        if (s_cedit_pinyin[0]) {
            if (!cedit_commit_pending(1)) { cedit_error("评论太长"); return; }
        } else {
            int n = gf_str_len(s_cedit_text);
            if (n > 0 && s_cedit_text[n - 1] != ' ' && n < COMMENT_EDIT_MAX) {
                s_cedit_text[n] = ' '; s_cedit_text[n + 1] = 0;
            }
        }
        s_cedit_err[0] = 0;
        s_force_redraw = 1; return;
    }
    if (ch >= 'a' && ch <= 'z') {
        int n = gf_str_len(s_cedit_pinyin);
        if (n < COMMENT_PINYIN_MAX) { s_cedit_pinyin[n] = (char)ch; s_cedit_pinyin[n + 1] = 0; }
        cedit_pinyin_refresh();
        s_cedit_err[0] = 0;
        s_force_redraw = 1; return;
    }
    s_cedit_err[0] = 0;
    if (s_cedit_pinyin[0] && !cedit_commit_pending(0)) { cedit_error("评论太长"); return; }
    char one[2] = { (char)ch, 0 };
    if (!cedit_append(one)) { cedit_error("评论太长"); return; }
    s_force_redraw = 1;
    (void)now;
}

static void comment_edit_candidate(int idx)
{
    if (idx < 0 || idx >= s_cedit_ncands) return;
    s_cedit_err[0] = 0;
    if (!cedit_append(s_cedit_cands[idx])) { cedit_error("评论太长"); return; }
    s_cedit_pinyin[0] = 0;
    s_cedit_ncands = 0;
    s_force_redraw = 1;
}

static void comment_post_cancel(void)
{
    if (s_net && s_cedit_req > 0) s_net->req_free(s_cedit_req);
    s_cedit_req = 0;
}

static void comment_post_reset(void)
{
    comment_post_cancel();
    s_cedit_sending = 0;
    s_cedit_text[0] = 0;
    s_cedit_pinyin[0] = 0;
    s_cedit_ncands = 0;
    s_cedit_err[0] = 0;
    s_cedit_reply_rpid[0] = 0;
    s_cedit_reply_user[0] = 0;
    if (s_view == V_COMMENT_EDIT) s_view = V_COMMENTS;
}

static void comment_edit_submit(uint32_t now)
{
    if (s_cedit_sending) return;
    if (!s_net) { cedit_error("网络不可用"); return; }
    if (!s_logged_in || !s_csrf[0]) { cedit_error("请先登录后再发评论"); return; }
    if (!s_comment_aid[0] || !s_player.item.bvid[0]) { cedit_error("缺少视频信息"); return; }
    if (!cedit_commit_pending(0)) { cedit_error("评论太长"); return; }
    cedit_trim();
    if (!s_cedit_text[0]) { cedit_error("评论不能为空"); return; }
    if (!wbi_ready()) {
        wbi_prepare();
        cedit_error("正在准备发送环境，请稍候再按发送");
        return;
    }
    uint32_t wts = wbi_now_ts(now);
    if (!wts) { wbi_prepare(); cedit_error("正在同步时间，请稍候再试"); return; }
    const char *root = s_cedit_reply_rpid[0] ? s_cedit_reply_rpid : NULL;
    char wrid[33];
    if (!bili_wbi_sign(s_csrf, s_comment_aid, s_cedit_text, root, root, wts,
                       s_wbi_mixin, wrid)) {
        cedit_error("发送签名失败，请重试");
        return;
    }
    char url[160];
    url[0] = 0;
    gf_append(url, sizeof url, "https://api.bilibili.com/x/v2/reply/add?w_rid=");
    gf_append(url, sizeof url, wrid);
    gf_append(url, sizeof url, "&wts=");
    gf_append_u32(url, sizeof url, wts);

    static char body[1600];
    static char enc[1500];
    url_encode(s_cedit_text, enc, sizeof enc);
    body[0] = 0;
    gf_append(body, sizeof body, "type=1&oid=");
    gf_append(body, sizeof body, s_comment_aid);
    gf_append(body, sizeof body, "&message=");
    gf_append(body, sizeof body, enc);
    gf_append(body, sizeof body, "&plat=1&csrf=");
    gf_append(body, sizeof body, s_csrf);
    if (root) {
        gf_append(body, sizeof body, "&root=");
        gf_append(body, sizeof body, root);
        gf_append(body, sizeof body, "&parent=");
        gf_append(body, sizeof body, root);
    }

    char ref[96];
    ref[0] = 0;
    gf_append(ref, sizeof ref, "https://www.bilibili.com/video/");
    gf_append(ref, sizeof ref, s_player.item.bvid);
    gf_append(ref, sizeof ref, "/");
    const char *extra = "Content-Type: application/x-www-form-urlencoded; charset=utf-8\r\nOrigin: https://www.bilibili.com\r\n";
    char *hdr = (char *)build_headers_ref(s_hdr_tmp, sizeof s_hdr_tmp, extra, ref);
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 30000;
    o.max_body = 16u * 1024u;
    s_cedit_err[0] = 0;
    s_cedit_sending = 1;
    s_cedit_t0 = now;
    s_cedit_req = s_net->req_http("POST", url, hdr, body, (uint32_t)gf_str_len(body), &o);
    if (s_cedit_req <= 0) {
        s_cedit_req = 0; s_cedit_sending = 0;
        cedit_error("评论发送失败，请稍后重试");
        diag1("COMMENT_SEND_REQ_FAIL", "aid", (uint32_t)(s_comment_aid[0] ? 1 : 0));
    } else {
        diag_begin("COMMENT_SEND_REQ"); diag_ks("aid", s_comment_aid);
        diag_kv("chars", (uint32_t)gf_str_len(s_cedit_text));
        diag_kv("reply", (uint32_t)(root ? 1 : 0)); diag_kv("wbi", (uint32_t)(wrid[0] ? 1 : 0)); diag_end();
    }
    s_force_redraw = 1;
}

static void comment_post_poll(uint32_t now)
{
    if (s_cedit_req <= 0 || !s_net) return;
    const char *body = NULL; uint32_t len = 0; int status = 0;
    nn_req_state_t st = s_net->req_poll(s_cedit_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) {
        if ((int32_t)(now - s_cedit_t0) > 30000u) {
            s_net->req_free(s_cedit_req); s_cedit_req = 0; s_cedit_sending = 0;
            cedit_error("发送超时，请先确认评论是否已出现，避免重复发送");
            diag1("COMMENT_SEND", "timeout", 1);
        }
        return;
    }
    int id = s_cedit_req; s_cedit_req = 0;
    int okhttp = (st == NN_REQ_DONE && status == 200 && body);
    long code = okhttp ? jr_num(body, body + len, "code") : -1;
    int was_reply = s_cedit_reply_rpid[0] ? 1 : 0;
    char rpid[24]; rpid[0] = 0;
    if (okhttp && code == 0) {
        extract_num_field(body, body + len, "rpid", rpid, sizeof rpid);
        if (!rpid[0]) extract_num_field(body, body + len, "rpid_str", rpid, sizeof rpid);
        s_net->req_free(id);
        s_cedit_sending = 0;
        s_cedit_req = 0;
        s_cedit_err[0] = 0;
        /* Reload the list from the server and show a clear receipt.  Newly
         * posted comments may not land in the first hot page, so we do not
         * fabricate a local row. */
        comments_start();
        gf_copy(s_comment_notice, sizeof s_comment_notice, was_reply ? "回复已发送" : "评论已发送");
        s_comment_notice_until = now + 4000u;
        diag_begin("COMMENT_SEND_OK"); diag_ks("rpid", rpid);
        diag_kv("reply", (uint32_t)was_reply); diag_end();
        s_force_redraw = 1;
        return;
    }
    if (okhttp) {
        char sm[80]; sm[0] = 0;
        jr_str(body, body + len, "message", sm, sizeof sm);
        if (code == -101) gf_copy(sm, sizeof sm, "登录已过期，请重新登录");
        else if (code == -111) gf_copy(sm, sizeof sm, "登录校验失败，请重新登录");
        else if (code == -352 || code == -412 || code == -509) gf_copy(sm, sizeof sm, "B 站风控限制，请稍后再试");
        else if (code == 12002) gf_copy(sm, sizeof sm, "评论太快了，请稍后再试");
        else if (code == 12006) gf_copy(sm, sizeof sm, "评论被系统拦截");
        else if (code == 12008) gf_copy(sm, sizeof sm, "今日评论已达上限");
        else if (code == 12015) gf_copy(sm, sizeof sm, "需要评论验证码，请到 B 站 App 完成验证");
        else if (!sm[0]) gf_copy(sm, sizeof sm, "评论发送失败，请稍后再试");
        cedit_error(sm);
        diag_begin("COMMENT_SEND_FAIL"); diag_kv("code", (uint32_t)code);
        diag_kv("status", (uint32_t)status); diag_end();
    } else {
        cedit_error("评论发送失败或网络中断，请确认是否已发布后再试");
        diag_begin("COMMENT_SEND_FAIL"); diag_kv("status", (uint32_t)status);
        diag_kv("code", (uint32_t)code); diag_end();
    }
    s_net->req_free(id);
    s_cedit_sending = 0;
    s_force_redraw = 1;
}

/* ======================================================================== */
/* user profiles ("我的" page, other users' home pages), uploads, follow     */
/* ======================================================================== */

static void profile_msg(const char *m)
{
    gf_copy(s_prof_msg, sizeof s_prof_msg, m);
    s_prof_msg_until = hb_time_uptime_ms() + 1900u;
    s_force_redraw = 1;
}

static void img_url_with(char *out, int cap, const char *raw, const char *suffix)
{
    out[0] = 0;
    if (!raw || !raw[0]) return;
    const char *p = raw;
    if (!strncmp(p, "http://", 7)) { gf_append(out, cap, "https://"); p += 7; }
    else if (!strncmp(p, "https://", 8)) { gf_append(out, cap, "https://"); p += 8; }
    else if (p[0] == '/' && p[1] == '/') { gf_append(out, cap, "https://"); p += 2; }
    else gf_append(out, cap, "https://");
    while (*p && *p != '@' && *p != '?' && *p != '#') {
        int n = gf_str_len(out);
        if (n >= cap - 1) break;
        out[n] = *p; out[n + 1] = 0;
        p++;
    }
    gf_append(out, cap, suffix);
}

/* buvid3/buvid4 from finger/spi: the space/arc/search API expects them. */
static void buvid_poll(uint32_t now)
{
    if (!s_net) return;
    if (s_buvid_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(s_buvid_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - s_buvid_t0) > 12000) { s_net->req_free(s_buvid_req); s_buvid_req = 0; }
            return;
        }
        int id = s_buvid_req; s_buvid_req = 0;
        if (st == NN_REQ_DONE && status == 200 && body) {
            long code = jr_num(body, body + len, "code");
            const char *data = strstr(body, "\"data\":{");
            if (code == 0 && data) {
                jr_str(data, body + len, "b_3", s_buvid3, sizeof s_buvid3);
                jr_str(data, body + len, "b_4", s_buvid4, sizeof s_buvid4);
                if (s_buvid3[0]) { diag_begin("BUVID_OK"); diag_kv("b3_len", (uint32_t)gf_str_len(s_buvid3));
                    diag_kv("b4_len", (uint32_t)gf_str_len(s_buvid4)); diag_end(); }
            }
        }
        s_net->req_free(id);
        return;
    }
    if (!s_buvid3[0] && s_online) {
        nn_http_opts_t o;
        memset(&o, 0, sizeof o);
        o.timeout_ms = 12000;
        o.max_body = 8u * 1024u;
        s_buvid_t0 = now;
        s_buvid_req = s_net->req_http("GET", "https://api.bilibili.com/x/frontend/finger/spi", req_headers(), NULL, 0, &o);
        if (s_buvid_req <= 0) s_buvid_req = 0;
    }
}

static void profile_cancel_reqs(void)
{
    if (s_net) {
        if (s_prof_req > 0) { s_net->req_free(s_prof_req); s_prof_req = 0; }
        if (s_prof_img_req > 0) { s_net->req_free(s_prof_img_req); s_prof_img_req = 0; }
        if (s_prof_upl_req > 0) { s_net->req_free(s_prof_upl_req); s_prof_upl_req = 0; }
        if (s_prof_follow_req > 0) { s_net->req_free(s_prof_follow_req); s_prof_follow_req = 0; }
        if (s_upl_cov_req > 0) { s_net->req_free(s_upl_cov_req); s_upl_cov_req = 0; }
    }
    s_prof_req = s_prof_img_req = s_prof_upl_req = s_prof_follow_req = s_upl_cov_req = 0;
    s_upl_cov_idx = -1;
}

static void profile_on_logout(void)
{
    profile_cancel_reqs();
    s_prof_mid[0] = 0; s_prof_self = 0; s_prof_state = 0;
    s_prof_name[0] = s_prof_sign[0] = s_prof_avatar[0] = s_prof_banner[0] = 0;
    s_prof_level = -1; s_prof_att = s_prof_fans = s_prof_likes = s_prof_archives = 0;
    s_prof_vip = s_prof_vip_type = s_prof_following = s_prof_verified = 0;
    s_prof_av_state = s_prof_bn_state = 0; s_prof_img_kind = 0;
    s_nuploads = 0; s_upl_state = 0; s_upl_scroll = 0; s_upl_retry = 0;
    s_prof_msg[0] = 0; s_prof_msg_until = 0;
    s_my_coins = 0; s_my_level = -1;
    for (int i = 0; i < UPL_SLOTS; i++) { s_upl_slot_bvid[i][0] = 0; s_upl_slot_ok[i] = 0; s_upl_slot_lru[i] = 0; }
}

static void profile_begin_fetch(const char *mid, int self)
{
    profile_cancel_reqs();
    s_prof_mid[0] = 0;
    gf_copy(s_prof_mid, sizeof s_prof_mid, mid);
    s_prof_self = self ? 1 : 0;
    s_prof_state = 1;
    s_prof_name[0] = s_prof_sign[0] = s_prof_avatar[0] = s_prof_banner[0] = 0;
    s_prof_err[0] = 0;
    s_prof_level = -1; s_prof_att = s_prof_fans = s_prof_likes = s_prof_archives = 0;
    s_prof_vip = s_prof_vip_type = s_prof_following = s_prof_verified = 0;
    s_prof_av_state = s_prof_bn_state = 0; s_prof_img_kind = 0;
    s_nuploads = 0; s_upl_state = 0; s_upl_scroll = 0; s_upl_retry = 0;
    s_prof_msg[0] = 0; s_prof_msg_until = 0;
    for (int i = 0; i < UPL_SLOTS; i++) { s_upl_slot_bvid[i][0] = 0; s_upl_slot_ok[i] = 0; s_upl_slot_lru[i] = 0; }
    if (!s_net) {
        s_prof_state = 3;
        gf_copy(s_prof_err, sizeof s_prof_err, "NanoNET 不可用");
        gf_copy(s_prof_name, sizeof s_prof_name, self && s_uname[0] ? s_uname : "B 站用户");
        return;
    }
    char url[240];
    gf_copy(url, sizeof url, "https://api.bilibili.com/x/web-interface/card?mid=");
    gf_append(url, sizeof url, mid);
    gf_append(url, sizeof url, "&photo=true");
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 15000;
    o.max_body = 64u * 1024u;
    s_prof_t0 = hb_time_uptime_ms();
    s_prof_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
    if (s_prof_req <= 0) {
        s_prof_req = 0;
        s_prof_state = 3;
        gf_copy(s_prof_err, sizeof s_prof_err, "主页请求失败");
    } else {
        diag_begin("PROFILE_REQ"); diag_ks("mid", mid); diag_kv("self", (uint32_t)(self ? 1 : 0)); diag_end();
    }
}

static void profile_open_self(void)
{
    if (!s_logged_in || !s_uid[0]) return;
    if (s_prof_self && s_prof_state != 0 && !strcmp(s_prof_mid, s_uid)) {
        if (s_prof_state == 2 && s_prof_level >= 0) s_my_level = s_prof_level;
        return;
    }
    profile_begin_fetch(s_uid, 1);
}

static void profile_retry(void)
{
    if (s_prof_mid[0]) profile_begin_fetch(s_prof_mid, s_prof_self);
}

static void open_user(const char *mid, int self, int from_view)
{
    if (!mid || !mid[0]) return;
    if (s_view != V_USER) s_user_return_view = from_view;
    if (!strcmp(mid, s_prof_mid) && s_prof_state == 2 && s_prof_self == (self ? 1 : 0)) {
        s_view = V_USER; s_upl_scroll = 0; s_force_redraw = 1; return;
    }
    s_upl_scroll = 0;
    s_view = V_USER;
    profile_begin_fetch(mid, self);
    s_force_redraw = 1;
}

static void profile_poll(uint32_t now)
{
    if (s_prof_req <= 0 || !s_net) return;
    const char *body = NULL; uint32_t len = 0; int status = 0;
    nn_req_state_t st = s_net->req_poll(s_prof_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) {
        if ((int32_t)(now - s_prof_t0) > 15000) {
            s_net->req_free(s_prof_req); s_prof_req = 0;
            s_prof_state = 3;
            gf_copy(s_prof_err, sizeof s_prof_err, "主页请求超时");
            s_force_redraw = 1;
        }
        return;
    }
    int id = s_prof_req; s_prof_req = 0;
    int okhttp = (st == NN_REQ_DONE && status == 200 && body);
    long code = okhttp ? jr_num(body, body + len, "code") : -1;
    if (!okhttp || code != 0) {
        s_net->req_free(id);
        s_prof_state = 3;
        gf_copy(s_prof_err, sizeof s_prof_err, code == -404 ? "用户不存在" : (code == -101 ? "请先登录" : "主页加载失败"));
        diag_begin("PROFILE_FAIL"); diag_kv("code", (uint32_t)code); diag_kv("status", (uint32_t)status); diag_end();
        s_force_redraw = 1;
        return;
    }
    const char *end = body + len;
    const char *card = strstr(body, "\"card\":{");
    if (card) {
        jr_str(card, end, "name", s_prof_name, sizeof s_prof_name);
        jr_str(card, end, "face", s_prof_avatar, sizeof s_prof_avatar);
        jr_str(card, end, "sign", s_prof_sign, sizeof s_prof_sign);
        const char *li = jr_in(card, end, "\"level_info\":{");
        if (li) { long lv = jr_num(li, end, "current_level"); if (lv >= 0 && lv <= 7) s_prof_level = (int)lv; }
        const char *vip = jr_in(card, end, "\"vip\":{");
        if (vip) {
            long vs = jr_num(vip, end, "status");
            s_prof_vip = vs == 1 ? 1 : 0;
            long vt = jr_num(vip, end, "type");
            s_prof_vip_type = (int)vt;
        }
        long att = jr_num(card, end, "attention");
        if (att >= 0) s_prof_att = att;
        const char *ov = jr_in(card, end, "\"official_verify\":{");
        if (ov) { long vt = jr_num(ov, end, "type"); s_prof_verified = vt >= 0 ? 1 : 0; }
    }
    if (!s_prof_name[0]) gf_copy(s_prof_name, sizeof s_prof_name, s_prof_self && s_uname[0] ? s_uname : "B 站用户");
    {
        long fl = jr_num(body, end, "follower"); if (fl >= 0) s_prof_fans = fl;
        long lk = jr_num(body, end, "like_num"); if (lk >= 0) s_prof_likes = lk;
        long ac = jr_num(body, end, "archive_count"); if (ac >= 0) s_prof_archives = ac;
        const char *fol = jr_in(body, end, "\"following\":");
        s_prof_following = (fol && fol + 16 <= end && !strncmp(fol + 12, "true", 4)) ? 1 : 0;
        const char *sp = jr_in(body, end, "\"space\":{");
        if (sp) jr_str(sp, end, "l_img", s_prof_banner, sizeof s_prof_banner);
    }
    s_net->req_free(id);
    s_prof_state = 2;
    s_prof_err[0] = 0;
    if (s_prof_self && s_prof_level >= 0) s_my_level = s_prof_level;
    if (s_up_mid[0] && !strcmp(s_up_mid, s_prof_mid) && s_prof_level >= 0) s_up_level = s_prof_level;
    diag_begin("PROFILE_OK"); diag_ks("mid", s_prof_mid); diag_kv("level", (uint32_t)(s_prof_level < 0 ? 0 : s_prof_level));
    diag_kv("fans", (uint32_t)s_prof_fans); diag_kv("arch", (uint32_t)s_prof_archives);
    diag_kv("follow", (uint32_t)s_prof_following); diag_end();
    s_force_redraw = 1;
}

static void profile_img_poll(uint32_t now)
{
    if (!s_net || s_prof_state != 2) return;
    if (s_prof_img_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(s_prof_img_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - s_prof_img_t0) > 12000) {
                s_net->req_free(s_prof_img_req); s_prof_img_req = 0;
                if (s_prof_img_kind == 1) s_prof_av_state = 3; else s_prof_bn_state = 3;
            }
            return;
        }
        int id = s_prof_img_req; s_prof_img_req = 0;
        int kind = s_prof_img_kind;
        int ok = (st == NN_REQ_DONE && status == 200 && body && len > 16 && len < 120000u);
        if (ok) {
            static const char pimg[] = "/Data/BiliMusic/covers/.pimg.jpg";
            hb_fs_write(pimg, body, len);
            if (kind == 1) {
                if (decode_cover_file(pimg, s_prof_av_px, USER_AVATAR_SZ, USER_AVATAR_SZ, NULL)) s_prof_av_state = 2;
                else { s_prof_av_state = 3; diag_begin("PROFILE_AV_DIM"); diag_kv("len", len); diag_end(); }
            } else if (kind == 2) {
                if (decode_cover_file(pimg, s_prof_bn_px, RN_SCREEN_W, USER_BANNER_H, NULL)) s_prof_bn_state = 2;
                else { s_prof_bn_state = 3; diag_begin("PROFILE_BN_DIM"); diag_kv("len", len); diag_end(); }
            }
        } else {
            if (kind == 1) s_prof_av_state = 3; else s_prof_bn_state = 3;
        }
        s_net->req_free(id);
        s_force_redraw = 1;
        return;
    }
    if (s_view != V_USER && s_view != V_LOGIN) return;
    if (s_prof_av_state == 0 && s_prof_avatar[0]) {
        char url[320];
        img_url_with(url, sizeof url, s_prof_avatar, "@64w_64h_1c.jpg");
        nn_http_opts_t o; memset(&o, 0, sizeof o);
        o.timeout_ms = 12000; o.max_body = 32u * 1024u;
        s_prof_img_kind = 1; s_prof_av_state = 1; s_prof_img_t0 = now;
        s_prof_img_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
        if (s_prof_img_req <= 0) { s_prof_img_req = 0; s_prof_av_state = 3; }
        return;
    }
    if (s_prof_bn_state == 0 && s_prof_banner[0]) {
        char url[320];
        img_url_with(url, sizeof url, s_prof_banner, "@240w_96h_1c.jpg");
        nn_http_opts_t o; memset(&o, 0, sizeof o);
        o.timeout_ms = 12000; o.max_body = 120u * 1024u;
        s_prof_img_kind = 2; s_prof_bn_state = 1; s_prof_img_t0 = now;
        s_prof_img_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
        if (s_prof_img_req <= 0) { s_prof_img_req = 0; s_prof_bn_state = 3; }
    }
}

static void profile_upl_poll(uint32_t now)
{
    if (!s_net || s_prof_state != 2) return;
    if (s_prof_upl_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(s_prof_upl_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - s_prof_upl_t0) > 25000) {
                s_net->req_free(s_prof_upl_req); s_prof_upl_req = 0;
                s_upl_state = 3;
                s_force_redraw = 1;
            }
            return;
        }
        int id = s_prof_upl_req; s_prof_upl_req = 0;
        int okhttp = (st == NN_REQ_DONE && status == 200 && body);
        long code = okhttp ? jr_num(body, body + len, "code") : -1;
        if (okhttp && code == 0) {
            const char *end = body + len;
            s_nuploads = 0;
            const char *vp = strstr(body, "\"vlist\":[");
            if (vp) {
                const char *p = strchr(vp, '[') + 1;
                while (p < end && s_nuploads < MAX_UPLOADS) {
                    if (*p == '{') {
                        const char *os = p;
                        int depth = 0, instr = 0;
                        while (p < end) {
                            char c = *p;
                            if (instr) { if (c == '\\' && p + 1 < end) p++; else if (c == '"') instr = 0; }
                            else if (c == '"') instr = 1;
                            else if (c == '{') depth++;
                            else if (c == '}') { depth--; if (!depth) { p++; break; } }
                            p++;
                        }
                        const char *oe = p;
                        upload_t *u = &s_uploads[s_nuploads];
                        memset(u, 0, sizeof *u);
                        jr_str(os, oe, "bvid", u->bvid, sizeof u->bvid);
                        extract_num_field(os, oe, "aid", u->aid, sizeof u->aid);
                        jr_str(os, oe, "title", u->title, sizeof u->title);
                        html_clean(u->title);
                        jr_str(os, oe, "pic", u->pic, sizeof u->pic);
                        jr_str(os, oe, "author", u->owner, sizeof u->owner);
                        char lb[20]; lb[0] = 0;
                        if (jr_str(os, oe, "length", lb, sizeof lb)) u->duration = parse_duration_text(lb);
                        long pv = jr_num(os, oe, "play"); if (pv > 0) u->view = (uint32_t)pv;
                        long vr = jr_num(os, oe, "video_review"); if (vr > 0) u->danmaku = (uint32_t)vr;
                        long cr = jr_num(os, oe, "created"); if (cr > 0) u->created = (uint32_t)cr;
                        if (u->bvid[0] == 'B' && u->title[0]) s_nuploads++;
                        continue;
                    }
                    if (*p == ']') break;
                    p++;
                }
            }
            s_upl_state = 2;
            s_upl_scroll = 0;
            diag_begin("UPLOADS_OK"); diag_kv("count", (uint32_t)s_nuploads); diag_end();
        } else {
            s_upl_state = 3;
            diag_begin("UPLOADS_FAIL"); diag_kv("code", (uint32_t)code); diag_kv("status", (uint32_t)status); diag_end();
        }
        s_net->req_free(id);
        s_force_redraw = 1;
        return;
    }
    if (s_view != V_USER) return;
    if (s_upl_state == 3 && !s_upl_retry && s_buvid3[0]) {
        /* the first attempt may race buvid; retry once automatically */
        s_upl_retry = 1;
        s_upl_state = 0;
        return;
    }
    if (s_upl_state == 0) {
        char url[320];
        gf_copy(url, sizeof url, "https://api.bilibili.com/x/space/arc/search?mid=");
        gf_append(url, sizeof url, s_prof_mid);
        gf_append(url, sizeof url, "&pn=1&ps=12&tid=0&keyword=&order=pubdate&jsonp=jsonp");
        nn_http_opts_t o; memset(&o, 0, sizeof o);
        o.timeout_ms = 25000; o.max_body = 160u * 1024u;
        s_upl_state = 1;
        s_prof_upl_t0 = now;
        s_prof_upl_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
        if (s_prof_upl_req <= 0) { s_prof_upl_req = 0; s_upl_state = 3; }
        diag_begin("UPLOADS_REQ"); diag_ks("mid", s_prof_mid); diag_end();
    }
}

static int upl_slot_find(const char *bvid)
{
    for (int i = 0; i < UPL_SLOTS; i++)
        if (s_upl_slot_bvid[i][0] && !strcmp(s_upl_slot_bvid[i], bvid)) return i;
    return -1;
}

static int upl_slot_pick(void)
{
    int best = 0; uint32_t bl = 0xffffffffu;
    for (int i = 0; i < UPL_SLOTS; i++) {
        if (!s_upl_slot_bvid[i][0]) return i;
        if (s_upl_slot_lru[i] < bl) { bl = s_upl_slot_lru[i]; best = i; }
    }
    return best;
}

static int user_list_bottom(void)
{
    return RN_SCREEN_H - (s_player.active ? MINI_H : 0);
}
static int user_content_view(void)
{
    int v = user_list_bottom() - USER_LIST_TOP;
    return v > 0 ? v : 0;
}
static void upl_clamp_scroll(void)
{
    int view = user_content_view();
    int maxs = s_nuploads * UPL_ROW_H - view;
    if (maxs < 0) maxs = 0;
    if (s_upl_scroll < 0) s_upl_scroll = 0;
    if (s_upl_scroll > maxs) s_upl_scroll = maxs;
}

static void upl_cover_poll(uint32_t now)
{
    if (!s_net) return;
    if (s_upl_cov_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(s_upl_cov_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - s_upl_cov_t0) > 12000) {
                s_net->req_free(s_upl_cov_req); s_upl_cov_req = 0; s_upl_cov_idx = -1;
            }
            return;
        }
        int id = s_upl_cov_req; s_upl_cov_req = 0;
        int idx = s_upl_cov_idx; s_upl_cov_idx = -1;
        int ok = (st == NN_REQ_DONE && status == 200 && body && len > 500 && len < 90000u);
        if (ok && idx >= 0 && idx < s_nuploads) {
            int slot = upl_slot_find(s_uploads[idx].bvid);
            if (slot >= 0) {
                static const char uimg[] = "/Data/BiliMusic/covers/.uimg.jpg";
                hb_fs_write(uimg, body, len);
                if (decode_cover_file(uimg, s_upl_px[slot], UPL_COVER_W, UPL_COVER_H, NULL)) {
                    s_upl_slot_ok[slot] = 1;
                    s_upl_slot_lru[slot] = ++s_upl_clock;
                }
            }
        }
        s_net->req_free(id);
        s_force_redraw = 1;
        return;
    }
    if (s_view != V_USER || s_prof_state != 2 || s_upl_state != 2) return;
    int first = s_upl_scroll / UPL_ROW_H;
    int vis = (user_content_view() + UPL_ROW_H - 1) / UPL_ROW_H;
    if (vis < 1) vis = 1;
    for (int i = first; i < s_nuploads && i < first + vis + 1; i++) {
        if (!s_uploads[i].pic[0]) continue;
        if (upl_slot_find(s_uploads[i].bvid) >= 0) continue;
        int slot = upl_slot_pick();
        gf_copy(s_upl_slot_bvid[slot], sizeof s_upl_slot_bvid[slot], s_uploads[i].bvid);
        s_upl_slot_ok[slot] = 0;
        s_upl_slot_lru[slot] = ++s_upl_clock;
        char url[360];
        img_url_with(url, sizeof url, s_uploads[i].pic, "@88w_50h_1c.jpg");
        nn_http_opts_t o; memset(&o, 0, sizeof o);
        o.timeout_ms = 12000; o.max_body = 48u * 1024u;
        s_upl_cov_idx = i; s_upl_cov_t0 = now;
        s_upl_cov_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
        if (s_upl_cov_req <= 0) { s_upl_cov_req = 0; s_upl_cov_idx = -1; }
        return;
    }
}

static void profile_follow_toggle(void)
{
    if (s_prof_self || s_prof_state != 2) return;
    if (!s_logged_in) { profile_msg("请先在「我的」页登录"); return; }
    if (s_prof_follow_req > 0) return;
    if (!s_csrf[0]) { profile_msg("登录信息缺少 CSRF"); return; }
    int want = !s_prof_following;
    char body[200];
    gf_copy(body, sizeof body, "fid=");
    gf_append(body, sizeof body, s_prof_mid);
    gf_append(body, sizeof body, "&act=");
    gf_append(body, sizeof body, want ? "1" : "2");
    gf_append(body, sizeof body, "&re_source=web&csrf=");
    gf_append(body, sizeof body, s_csrf);
    const char *extra = "Content-Type: application/x-www-form-urlencoded\r\nOrigin: https://www.bilibili.com\r\n";
    char *hdr = (char *)build_headers(s_hdr_tmp, sizeof s_hdr_tmp, extra);
    nn_http_opts_t o; memset(&o, 0, sizeof o);
    o.timeout_ms = 12000; o.max_body = 16u * 1024u;
    s_prof_follow_want = want;
    s_prof_follow_t0 = hb_time_uptime_ms();
    s_prof_follow_req = s_net->req_http("POST", "https://api.bilibili.com/x/relation/modify", hdr, body, (uint32_t)gf_str_len(body), &o);
    if (s_prof_follow_req <= 0) { s_prof_follow_req = 0; profile_msg("关注请求失败"); }
    else { diag_begin("FOLLOW_REQ"); diag_kv("act", (uint32_t)(want ? 1 : 2)); diag_ks("mid", s_prof_mid); diag_end(); }
}

static void profile_follow_poll(uint32_t now)
{
    if (s_prof_follow_req <= 0 || !s_net) return;
    const char *body = NULL; uint32_t len = 0; int status = 0;
    nn_req_state_t st = s_net->req_poll(s_prof_follow_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) {
        if ((int32_t)(now - s_prof_follow_t0) > 12000) {
            s_net->req_free(s_prof_follow_req); s_prof_follow_req = 0;
            profile_msg("关注请求超时");
        }
        return;
    }
    int id = s_prof_follow_req; s_prof_follow_req = 0;
    int okhttp = (st == NN_REQ_DONE && status == 200 && body);
    long code = okhttp ? jr_num(body, body + len, "code") : -1;
    if (okhttp && code == 0) {
        s_prof_following = s_prof_follow_want;
        profile_msg(s_prof_following ? "已关注" : "已取消关注");
        diag_begin("FOLLOW_OK"); diag_kv("following", (uint32_t)s_prof_following); diag_end();
    } else {
        if (code == -101) profile_msg("登录已过期，请重新登录");
        else profile_msg(s_prof_follow_want ? "关注失败，请稍后重试" : "取消关注失败");
        diag_begin("FOLLOW_FAIL"); diag_kv("code", (uint32_t)code); diag_kv("status", (uint32_t)status); diag_end();
    }
    s_net->req_free(id);
    s_force_redraw = 1;
}

static void up_level_start(const char *mid)
{
    if (s_up_req > 0 && s_net) { s_net->req_free(s_up_req); s_up_req = 0; }
    s_up_req = 0;
    s_up_mid[0] = 0;
    s_up_level = -1;
    if (!s_net || !mid || !mid[0]) return;
    gf_copy(s_up_mid, sizeof s_up_mid, mid);
    char url[240];
    gf_copy(url, sizeof url, "https://api.bilibili.com/x/web-interface/card?mid=");
    gf_append(url, sizeof url, mid);
    gf_append(url, sizeof url, "&photo=true");
    nn_http_opts_t o; memset(&o, 0, sizeof o);
    o.timeout_ms = 12000; o.max_body = 32u * 1024u;
    s_up_t0 = hb_time_uptime_ms();
    s_up_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
    if (s_up_req <= 0) s_up_req = 0;
}

static void up_level_poll(uint32_t now)
{
    if (s_up_req <= 0 || !s_net) return;
    const char *body = NULL; uint32_t len = 0; int status = 0;
    nn_req_state_t st = s_net->req_poll(s_up_req, &body, &len, &status);
    if (st == NN_REQ_PENDING) {
        if ((int32_t)(now - s_up_t0) > 12000) { s_net->req_free(s_up_req); s_up_req = 0; }
        return;
    }
    int id = s_up_req; s_up_req = 0;
    if (st == NN_REQ_DONE && status == 200 && body) {
        long code = jr_num(body, body + len, "code");
        const char *li = strstr(body, "\"level_info\":{");
        if (code == 0 && li) {
            long lv = jr_num(li, body + len, "current_level");
            if (lv >= 0 && lv <= 7) {
                s_up_level = (int)lv;
                diag_begin("UP_LEVEL"); diag_ks("mid", s_up_mid); diag_kv("level", (uint32_t)lv); diag_end();
            }
        }
    }
    s_net->req_free(id);
    s_force_redraw = 1;
}

static void fmt_count(char *out, int cap, long v)
{
    out[0] = 0;
    if (v < 0) v = 0;
    if (v >= 100000000L) {
        long a = v / 10000000L;
        gf_append_u32(out, cap, (uint32_t)(a / 10));
        if (a % 10) { gf_append(out, cap, "."); gf_append_u32(out, cap, (uint32_t)(a % 10)); }
        gf_append(out, cap, "亿");
    } else if (v >= 10000L) {
        long a = v / 1000L;
        gf_append_u32(out, cap, (uint32_t)(a / 10));
        if (a % 10) { gf_append(out, cap, "."); gf_append_u32(out, cap, (uint32_t)(a % 10)); }
        gf_append(out, cap, "万");
    } else {
        gf_append_u32(out, cap, (uint32_t)v);
    }
}

/* Wrap a title into at most two lines of RN_FONT_SM at maxw pixels. */
static int wrap_text_2lines(const char *text, int maxw, char *o1, int c1, char *o2, int c2)
{
    o1[0] = 0; o2[0] = 0;
    int fullw = 0;
    rn_text_measure(text, RN_FONT_SM, false, &fullw, 0);
    if (fullw <= maxw) {
        rn_utf8_fit_ellipsis(text, RN_FONT_SM, false, maxw, o1);
        return 1;
    }
    int len = gf_str_len(text);
    int cp[128];
    int ncp = 0;
    for (int i = 0; i < len && ncp < 126;) {
        cp[ncp++] = i;
        unsigned char c = (unsigned char)text[i];
        i += c < 0x80 ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
    }
    cp[ncp] = len;
    int lo = 1, hi = ncp - 1, best = 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        int cut = cp[mid];
        char tmp[160];
        int n = cut < 150 ? cut : 150;
        memcpy(tmp, text, (size_t)n); tmp[n] = 0;
        int w = 0;
        rn_text_measure(tmp, RN_FONT_SM, false, &w, 0);
        if (w <= maxw) { best = mid; lo = mid + 1; } else hi = mid - 1;
    }
    int cut = cp[best];
    while (cut > 0 && text[cut - 1] == ' ') cut--;
    if (cut > c1 - 1) cut = c1 - 1;
    memcpy(o1, text, (size_t)cut); o1[cut] = 0;
    const char *rest = text + cut;
    while (*rest == ' ') rest++;
    rn_utf8_fit_ellipsis(rest, RN_FONT_SM, false, maxw, o2);
    return 2;
}

static void player_start_playurl(uint32_t now)
{
    player_t *pl = &s_player;
    char url[320];
    url[0] = 0;
    gf_copy(url, sizeof url, "https://api.bilibili.com/x/player/playurl?bvid=");
    gf_append(url, sizeof url, pl->item.bvid);
    gf_append(url, sizeof url, "&cid=");
    gf_append(url, sizeof url, pl->item.cid);
    gf_append(url, sizeof url, "&qn=64&fnval=16&fourk=1");
    if (!s_net) { player_fail("NanoNET 不可用", -1); return; }
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 25000;
    o.max_body = 512u * 1024u;
    pl->playurl_t0 = now;
    pl->playurl_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
    if (pl->playurl_req <= 0) { pl->playurl_req = 0; player_fail("播放地址请求失败", -2); return; }
    diag_begin("PLAYURL_REQ"); diag_ks("bvid", pl->item.bvid); diag_ks("cid", pl->item.cid); diag_end();
}

static void play_item(const bitem_t *it, int feed, int index, int keep_log)
{
    if (!it || !it->bvid[0]) return;
    if (s_view != V_PLAYER) s_return_view = s_view;
    player_stop();
    comments_cancel();
    fav_cancel_reqs();
    if (!keep_log) diag_reset();
    player_init_playback_state();
    s_player.active = 1;
    s_player.state = PS_PLAYURL;
    s_player.item = *it;
    s_player.feed = feed;
    s_player.index = index;
    up_level_start(s_player.item.owner_mid);
    s_view = V_PLAYER;
    s_player_cover_ok = 0;
    s_player_cover_bad = 0;
    s_player_bvid[0] = 0;
    s_force_redraw = 1;
    diag_begin("PLAY_START"); diag_ks("bvid", it->bvid); diag_kv("dur", it->duration);
    diag_kv("feed", (uint32_t)feed); diag_kv("idx", (uint32_t)index); diag_end();
    if (!s_net) { player_fail("NanoNET 不可用", -1); return; }
    like_start_check();
    coin_start_check();
    if (s_player.item.cid[0]) {
        player_start_playurl(hb_time_uptime_ms());
    } else {
        /* search / favourites items don't carry cid: resolve it lazily */
        char url[180];
        gf_copy(url, sizeof url, "https://api.bilibili.com/x/player/pagelist?bvid=");
        gf_append(url, sizeof url, s_player.item.bvid);
        nn_http_opts_t o;
        memset(&o, 0, sizeof o);
        o.timeout_ms = 15000;
        o.max_body = 32u * 1024u;
        s_player.cid_t0 = hb_time_uptime_ms();
        s_player.cid_req = s_net->req_http("GET", url, req_headers(), NULL, 0, &o);
        if (s_player.cid_req <= 0) { s_player.cid_req = 0; player_fail("获取视频信息失败", -3); return; }
        diag_begin("CID_REQ"); diag_ks("bvid", s_player.item.bvid); diag_end();
    }
}

static void player_retry(void)
{
    int f = s_player.feed, idx = s_player.index;
    play_item(&s_player.item, f, idx, 1);
}

/* Play an entry from the profile page's upload list (feed = -1). */
static void play_upload(int idx, int keep_log)
{
    if (idx < 0 || idx >= s_nuploads) return;
    const upload_t *u = &s_uploads[idx];
    bitem_t it;
    memset(&it, 0, sizeof it);
    gf_copy(it.bvid, sizeof it.bvid, u->bvid);
    gf_copy(it.aid, sizeof it.aid, u->aid);
    gf_copy(it.title, sizeof it.title, u->title);
    gf_copy(it.owner, sizeof it.owner, u->owner[0] ? u->owner : s_prof_name);
    gf_copy(it.owner_mid, sizeof it.owner_mid, s_prof_mid);
    gf_copy(it.pic, sizeof it.pic, u->pic);
    it.duration = u->duration;
    it.view = u->view;
    play_item(&it, -1, idx, keep_log);
}

static void player_toggle(void)
{
    player_t *pl = &s_player;
    if (pl->state == PS_PLAYING) {
        if (pl->ao_opened) {
            /* Freeze the displayed position before pausing the sink. */
            uint32_t sub = pl->base_ms;
            if (pl->sr > 0) sub += (pl->submitted_frames * 1000u) / (uint32_t)pl->sr;
            const audio_out_t *ao = ao_sfx();
            uint32_t q = ao ? ao->queued_ms() : 0;
            pl->paused_elapsed_ms = sub > q ? sub - q : 0;
            if (ao) ao->pause(true);
        }
        pl->state = PS_PAUSED;
        diag_begin("PAUSE"); diag_kv("elapsed", pl->paused_elapsed_ms); diag_kv("loaded", pl->bytes_loaded); diag_kv("consumed", pl->bytes_consumed); diag_end();
    } else if (pl->state == PS_PAUSED) {
        if (pl->ao_opened) { const audio_out_t *ao = ao_sfx(); if (ao) ao->pause(false); }
        pl->state = PS_PLAYING;
        diag_begin("RESUME"); diag_kv("loaded", pl->bytes_loaded); diag_kv("consumed", pl->bytes_consumed); diag_end();
    } else if (pl->state == PS_ENDED || pl->state == PS_ERROR) {
        player_retry();
        return;
    }
    s_force_redraw = 1;
}

static void player_next_prev(int dir)
{
    player_t *pl = &s_player;
    if (!pl->active) return;
    if (pl->feed < 0 || pl->feed >= NUM_FEEDS) {
        /* playing an upload from a user profile: walk the profile's uploads */
        if (s_view != V_PLAYER || s_nuploads <= 0) return;
        int ni = pl->index + dir;
        if (ni < 0) ni = s_nuploads - 1;
        if (ni >= s_nuploads) ni = 0;
        diag_begin(dir > 0 ? "NEXT" : "PREV"); diag_kv("upload", (uint32_t)ni); diag_end();
        play_upload(ni, 1);
        return;
    }
    feed_t *f = &s_feeds[pl->feed];
    if (f->count <= 0) return;
    if (dir < 0 && pl->state == PS_PLAYING && pl->index >= 0 && pl->index < f->count) {
        uint32_t el = pl->base_ms;
        if (pl->ao_opened && pl->sr > 0) {
            uint32_t sub = pl->base_ms + (pl->submitted_frames * 1000u) / (uint32_t)pl->sr;
            const audio_out_t *ao = ao_sfx();
            uint32_t q = ao ? ao->queued_ms() : 0;
            el = sub > q ? sub - q : pl->base_ms;
        }
        if (el > 3000u) { player_retry(); return; }
    }
    int ni;
    if (pl->index < 0 || pl->index >= f->count) ni = (dir > 0) ? 0 : f->count - 1;
    else {
        ni = pl->index + dir;
        if (ni < 0) ni = f->count - 1;
        if (ni >= f->count) ni = 0;
    }
    diag_begin(dir > 0 ? "NEXT" : "PREV"); diag_kv("idx", (uint32_t)ni); diag_end();
    play_item(&f->items[ni], pl->feed, ni, 1);
}

/* ---- incremental MP4 box processing ---- */
static void stream_consume(uint32_t n)
{
    player_t *pl = &s_player;
    if (n >= pl->buf_len) {
        pl->bytes_consumed += pl->buf_len;
        pl->buf_len = 0;
    } else {
        memmove(s_stream, s_stream + n, pl->buf_len - n);
        pl->buf_len -= n;
        pl->bytes_consumed += n;
    }
}

static int parse_asc_box(const uint8_t *buf, uint32_t sz)
{
    player_t *pl = &s_player;
    int alen = find_esds_asc(buf, sz);
    if (!alen || !s_asc || alen < 2) return 0;
    if (alen > 8) alen = 8;
    const uint8_t *a = s_asc;
    int aot = (a[0] >> 3) & 0x1F;
    int sf = ((a[0] & 7) << 1) | (a[1] >> 7);
    int ch = (a[1] >> 3) & 0x0F;
    static const uint32_t sr_tab[13] = { 96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                         22050, 16000, 12000, 11025, 8000, 7350 };
    if (aot != 2 || sf > 12 || ch != 2) {
        diag_begin("AAC_BAD_ASC"); diag_kv("aot", (uint32_t)aot); diag_kv("sf", (uint32_t)sf); diag_kv("ch", (uint32_t)ch); diag_end();
        return 0;
    }
    pl->aot = aot; pl->ch = ch; pl->sr = sr_tab[sf]; pl->asc_ok = 1;
    diag_begin("AAC_ASC"); diag_kv("aot", (uint32_t)aot); diag_kv("ch", (uint32_t)ch); diag_kv("sr", (uint32_t)pl->sr); diag_kv("alen", (uint32_t)alen); diag_end();
    return 1;
}

static void parse_moof(const uint8_t *buf, uint32_t sz)
{
    player_t *pl = &s_player;
    pl->frag_samples = 0;
    pl->frag_total = 0;
    pl->frag_ready = 0;
    uint32_t default_size = 0;
    uint32_t p = 8;
    while (p + 8 <= sz) {
        uint32_t bs = rd32(buf + p);
        if (bs < 8 || p + bs > sz) break;
        if (!memcmp(buf + p + 4, "traf", 4)) {
            uint32_t q = p + 8;
            while (q + 8 <= p + bs) {
                uint32_t ts = rd32(buf + q);
                if (ts < 8 || q + ts > p + bs) break;
                if (!memcmp(buf + q + 4, "tfhd", 4)) {
                    if (ts >= 16) {
                        uint32_t fl = ((uint32_t)buf[q + 9] << 16) | ((uint32_t)buf[q + 10] << 8) | buf[q + 11];
                        uint32_t r = q + 16;
                        uint32_t lim = q + ts;
                        if (fl & 0x000001) r += 8;
                        if (fl & 0x000002) r += 4;
                        if (fl & 0x000008) r += 4;
                        if ((fl & 0x000010) && r + 4 <= lim) { default_size = rd32(buf + r); r += 4; }
                    }
                } else if (!memcmp(buf + q + 4, "trun", 4)) {
                    if (ts >= 20) {
                        uint32_t fl = ((uint32_t)buf[q + 9] << 16) | ((uint32_t)buf[q + 10] << 8) | buf[q + 11];
                        uint32_t r = q + 12;
                        uint32_t lim = q + ts;
                        uint32_t sc = rd32(buf + r); r += 4;
                        if (fl & 0x000001) r += 4;
                        if (fl & 0x000004) r += 4;
                        for (uint32_t k = 0; k < sc && r < lim; k++) {
                            if (fl & 0x000100) r += 4;
                            uint32_t ssize = default_size;
                            if (fl & 0x000200) { if (r + 4 > lim) break; ssize = rd32(buf + r); r += 4; }
                            if (fl & 0x000400) r += 4;
                            if (fl & 0x000800) r += 4;
                            if (!ssize) break;
                            if (pl->frag_samples < MAX_FRAG_SAMPLES) {
                                pl->frag_sizes[pl->frag_samples++] = ssize;
                                pl->frag_total += ssize;
                            }
                        }
                    }
                }
                q += ts;
            }
        }
        p += bs;
    }
    if (pl->frag_samples > 0 && pl->frag_total > 0) {
        pl->frag_ready = 1;
        pl->frag_idx = 0;
    }
}

/* Parse the sidx box at absolute file offset abs_off into the segment table.
 * Each reference describes one moof+mdat fragment; a seek jumps to a fragment
 * boundary, then the player fetches the init segment (ftyp/moov/sidx) again. */
static void parse_sidx_box(const uint8_t *buf, uint32_t sz, uint32_t abs_off)
{
    s_seg_count = 0;
    s_sidx_ok = 0;
    if (sz < 44) return;
    int version = buf[8];
    uint32_t p;
    uint64_t first_off;
    if (version == 0) {
        p = 28;
        first_off = rd32(buf + 24);
    } else if (version == 1) {
        p = 36;
        first_off = ((uint64_t)rd32(buf + 28) << 32) | rd32(buf + 32);
    } else {
        return;
    }
    uint32_t timescale = rd32(buf + 16);
    if (!timescale) return;
    if (p + 4 > sz) return;
    int nrefs = ((int)buf[p + 2] << 8) | buf[p + 3];
    p += 4;
    if (nrefs <= 0) return;
    if (nrefs > MAX_SIDX_SEGS) nrefs = MAX_SIDX_SEGS;
    uint64_t off = (uint64_t)abs_off + sz + first_off;
    uint64_t ms = 0;
    int n = 0;
    for (int i = 0; i < nrefs && p + 12 <= sz; i++, p += 12) {
        uint32_t rsize = rd32(buf + p) & 0x7fffffffu;
        uint32_t dur = rd32(buf + p + 4);
        if (s_seg_off[n] == 0 && n == 0) { /* mark first */ }
        if (off > 0xffffffffu) break;
        s_seg_off[n] = (uint32_t)off;
        s_seg_ms[n] = (ms > 0xffffffffu) ? 0xffffffffu : (uint32_t)ms;
        n++;
        off += rsize;
        ms += ((uint64_t)dur * 1000u) / (uint64_t)timescale;
    }
    if (n > 0) {
        s_seg_count = n;
        s_sidx_ok = 1;
        s_sidx_timescale = timescale;
        diag_begin("SIDX_OK"); diag_kv("segs", (uint32_t)n); diag_kv("timescale", timescale);
        diag_kv("first_off", s_seg_off[0]); diag_kv("end_ms", s_seg_ms[n - 1]); diag_end();
    }
}

static void player_process_stream(void)
{
    player_t *pl = &s_player;
    while (pl->buf_len >= 8 && !pl->mdat_active) {
        uint32_t sz = rd32(s_stream);
        if (sz < 8) { player_fail("音频容器格式错误", -200); return; }
        if (sz > STREAM_CAP) { player_fail("音频分片过大", -201); return; }
        if (pl->buf_len < sz) {
            if (pl->eof) stream_consume(pl->buf_len);   /* trailing truncated box */
            return;
        }
        const char *typ = (const char *)(s_stream + 4);
        if (!memcmp(typ, "moov", 4)) {
            parse_asc_box(s_stream, sz);
            stream_consume(sz);
            continue;
        }
        if (!memcmp(typ, "moof", 4)) {
            parse_moof(s_stream, sz);
            stream_consume(sz);
            continue;
        }
        if (!memcmp(typ, "sidx", 4)) {
            /* Only trust the sidx of the original stream: after a seek the same
             * box is re-read at file offset 0 and must not overwrite the table. */
            if (pl->seek_phase == 0) parse_sidx_box(s_stream, sz, pl->bytes_consumed);
            stream_consume(sz);
            continue;
        }
        if (!memcmp(typ, "mdat", 4)) {
            if (pl->frag_ready && pl->frag_samples > 0 && pl->frag_total > 0) {
                if (sz - 8 < pl->frag_total) { player_fail("音频分片数据不完整", -202); return; }
                pl->mdat_active = 1;
                pl->mdat_box_len = sz;
                pl->mdat_payload_len = sz - 8;
                pl->mdat_pos = 0;
                pl->frag_idx = 0;
                return;
            }
            stream_consume(sz);
            continue;
        }
        stream_consume(sz);
    }
}

static void player_finish_source(void)
{
    player_t *pl = &s_player;
    if (pl->dec_end) return;
    if (pl->submitted_frames == 0) {
        if (pl->base_ms > 0) {
            /* A seek landed at/after the last decodable frame: treat as ended. */
            pl->dec_end = 1;
            if (pl->ao_opened) {
                const audio_out_t *ao = ao_sfx();
                if (ao) ao->close();
            }
            diag_begin("STREAM_EOF"); diag_kv("base_ms", pl->base_ms); diag_kv("loaded", pl->bytes_loaded); diag_end();
            return;
        }
        player_fail("音频流为空", -240);
        return;
    }
    pl->dec_end = 1;
    if (pl->ao_opened) {
        const audio_out_t *ao = ao_sfx();
        if (ao) ao->close();
    }
    diag_begin("STREAM_EOF"); diag_kv("loaded", pl->bytes_loaded); diag_kv("consumed", pl->bytes_consumed);
    diag_kv("submitted_ms", pl->sr ? (pl->submitted_frames * 1000u) / (uint32_t)pl->sr : 0); diag_end();
}

static int player_ensure_decoder(void)
{
    player_t *pl = &s_player;
    if (pl->ao_opened) return 1;
    if (!pl->asc_ok) return 0;
    const audio_out_t *ao = ao_sfx();
    if (!ao) { player_fail("音频输出不可用", -300); return 0; }
    if (ao->open((uint32_t)pl->sr) != 0) { player_fail("无法打开音频输出", -301); return 0; }
    HAACDecoder h = AACInitDecoder();
    if (!h) { player_fail("解码器内存不足", -302); return 0; }
    AACFrameInfo fi;
    memset(&fi, 0, sizeof fi);
    fi.nChans = pl->ch;
    fi.sampRateCore = pl->sr;
    fi.sampRateOut = pl->sr;
    fi.bitsPerSample = 16;
    fi.outputSamps = 1024 * pl->ch;
    fi.profile = AAC_PROFILE_LC;
    int rc = AACSetRawBlockParams(h, 0, &fi);
    if (rc) { AACFreeDecoder(h); player_fail("AAC 参数设置失败", rc); return 0; }
    s_dec = h;
    pl->ao_opened = 1;
    pl->buffering_since = hb_time_uptime_ms();
    return 1;
}

/* Returns 1 if progress was made (a sample decoded or an mdat consumed), 0 on
 * error, -1 if there is nothing ready to decode yet. */
static int player_decode_one(void)
{
    player_t *pl = &s_player;
    if (pl->mdat_active) {
        if (pl->frag_idx >= pl->frag_samples) {
            stream_consume(pl->mdat_box_len);
            pl->mdat_active = 0;
            pl->frag_ready = 0;
            return 1;
        }
        if (!s_dec) { player_fail("解码器未初始化", -303); return 0; }
        uint32_t need = pl->frag_sizes[pl->frag_idx];
        if (pl->mdat_pos + need > pl->mdat_payload_len) { player_fail("音频样本越界", -203); return 0; }
        const audio_out_t *ao = ao_sfx();
        if (ao && ao->queued_ms() >= 560u) return -1;
        unsigned char *in = (unsigned char *)(s_stream + 8 + pl->mdat_pos);
        int left = (int)need;
        int rr = AACDecode(s_dec, &in, &left, s_pcm);
        if (rr != 0) { player_fail("AAC 解码失败", rr); return 0; }
        AACFrameInfo of;
        memset(&of, 0, sizeof of);
        AACGetLastFrameInfo(s_dec, &of);
        int out_samps = of.outputSamps;
        if (out_samps <= 0 || out_samps > 4096 || (out_samps % pl->ch) != 0) {
            player_fail("AAC 输出长度异常", -304); return 0;
        }
        uint32_t frames = (uint32_t)(out_samps / pl->ch);
        if (ao) ao->write(s_pcm, frames);
        pl->submitted_frames += frames;
        pl->mdat_pos += need;
        pl->frag_idx++;
        if (pl->state == PS_BUFFERING) {
            pl->state = PS_PLAYING;
            pl->start_ms = hb_time_uptime_ms();
            pl->last_log_ms = pl->start_ms;
            if (!pl->logged_start) {
                pl->logged_start = 1;
                diag_begin("PLAYBACK_START"); diag_kv("bytes_loaded", pl->bytes_loaded); diag_kv("bytes_consumed", pl->bytes_consumed);
                diag_kv("chunks_requested", pl->bytes_req / CHUNK_BYTES); diag_kv("sr", (uint32_t)pl->sr);
                diag_kv("elapsed_since_playurl_ms", pl->start_ms - pl->playurl_t0);
                diag_kv("heap_free", hb_os_heap_free()); diag_end();
            }
            s_force_redraw = 1;
        }
        return 1;
    }
    return -1;
}

static void player_request_audio(uint32_t now)
{
    player_t *pl = &s_player;
    if (!s_net || !pl->active || pl->audio_req > 0) return;
    if (pl->audio_retry_at && (int32_t)(now - pl->audio_retry_at) < 0) return;
    if (pl->state == PS_PLAYURL || pl->state == PS_ERROR || pl->state == PS_IDLE || pl->state == PS_ENDED) return;
    if (pl->state == PS_PAUSED) return;
    if (pl->eof) return;
    if (pl->ci >= pl->ncand) return;
    /* Bound read-ahead: at most two chunks beyond what has been consumed. */
    if (pl->bytes_loaded > pl->bytes_consumed &&
        pl->bytes_loaded - pl->bytes_consumed >= CHUNK_BYTES * 2u) return;
    if (STREAM_CAP - pl->buf_len < CHUNK_BYTES) return;
    uint32_t start = pl->bytes_req;
    uint32_t end = start + CHUNK_BYTES - 1u;
    if (pl->seek_phase == 1) {              /* re-fetch ftyp/moov/sidx only */
        start = 0;
        end = pl->seek_init_len > 0 ? pl->seek_init_len - 1u : 0u;
    } else if (pl->seek_phase == 2) {       /* first audio range at the fragment */
        start = pl->seek_off;
        end = start + CHUNK_BYTES - 1u;
    }
    char extra[64];
    extra[0] = 0;
    gf_copy(extra, sizeof extra, "Range: bytes=");
    gf_append_u32(extra, sizeof extra, start);
    gf_append(extra, sizeof extra, "-");
    gf_append_u32(extra, sizeof extra, end);
    gf_append(extra, sizeof extra, "\r\n");
    build_headers(s_hdr_range, sizeof s_hdr_range, extra);
    nn_http_opts_t o;
    memset(&o, 0, sizeof o);
    o.timeout_ms = 30000;
    o.max_body = (pl->seek_phase == 1) ? STREAM_CAP : (CHUNK_BYTES + 8192u);
    pl->audio_req_start = start;
    pl->audio_req_t0 = now;
    pl->audio_retry_at = 0;
    pl->audio_req = s_net->req_http("GET", pl->cand[pl->ci], s_hdr_range, NULL, 0, &o);
    if (pl->audio_req <= 0) {
        pl->audio_req = 0;
        player_fail("音频请求发送失败", -210);
        return;
    }
    diag_begin("RANGE_REQ"); diag_kv("start", start); diag_kv("end", end); diag_kv("cand", (uint32_t)pl->ci);
    diag_kv("id", (uint32_t)pl->audio_req); diag_kv("loaded", pl->bytes_loaded); diag_end();
}

static void player_seek_to(uint32_t target_ms, uint32_t now)
{
    player_t *pl = &s_player;
    if (!pl->active || !s_net) return;
    if (pl->state == PS_PLAYURL || pl->state == PS_ERROR || pl->state == PS_IDLE) {
        player_toast("正在准备播放，请稍后再拖动");
        return;
    }
    if (!s_sidx_ok || s_seg_count <= 0) {
        player_toast("当前音频暂不支持拖动");
        return;
    }
    uint32_t dur = pl->item.duration * 1000u;
    if (dur > 1500u && target_ms > dur - 1200u) target_ms = dur - 1200u;
    if (target_ms > dur) target_ms = dur;
    int seg = 0;
    for (int i = 0; i < s_seg_count; i++) {
        if (s_seg_ms[i] <= target_ms) seg = i;
        else break;
    }
    if (pl->audio_req > 0) { s_net->req_free(pl->audio_req); pl->audio_req = 0; }
    {
        const audio_out_t *ao = ao_sfx();
        if (ao) { ao->flush(); ao->pause(false); }
    }
    pl->ao_opened = 0;
    player_free_decoder();
    pl->buf_len = 0;
    pl->bytes_loaded = 0;
    pl->bytes_consumed = 0;
    pl->bytes_req = 0;
    pl->eof = 0;
    pl->asc_ok = 0;
    pl->ch = pl->sr = pl->aot = 0;
    pl->frag_ready = 0;
    pl->frag_samples = 0;
    pl->frag_total = 0;
    pl->mdat_active = 0;
    pl->mdat_box_len = 0;
    pl->mdat_payload_len = 0;
    pl->mdat_pos = 0;
    pl->frag_idx = 0;
    pl->dec_end = 0;
    pl->submitted_frames = 0;
    pl->base_ms = s_seg_ms[seg];
    pl->seek_target_ms = target_ms;
    pl->seek_off = s_seg_off[seg];
    pl->seek_init_len = s_seg_off[0];
    pl->seek_phase = 1;
    pl->state = PS_BUFFERING;
    pl->buffering_since = now;
    pl->start_ms = 0;
    pl->paused_elapsed_ms = target_ms;
    pl->logged_start = 0;
    diag_begin("SEEK"); diag_kv("target_ms", target_ms); diag_kv("seg", (uint32_t)seg);
    diag_kv("off", pl->seek_off); diag_kv("base_ms", pl->base_ms); diag_kv("segs", (uint32_t)s_seg_count); diag_end();
    s_force_redraw = 1;
    player_request_audio(now);
}

static void poll_player(uint32_t now)
{
    player_t *pl = &s_player;
    if (!pl->active || !s_net) return;
    if (pl->cid_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(pl->cid_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - pl->cid_t0) > 15000) {
                s_net->req_free(pl->cid_req); pl->cid_req = 0;
                player_fail("获取视频信息超时", -224);
            }
            return;
        }
        int id = pl->cid_req; pl->cid_req = 0;
        if (st != NN_REQ_DONE || status != 200 || !body) {
            s_net->req_free(id);
            player_fail("获取视频信息失败", -225);
            return;
        }
        char cid[24]; cid[0] = 0;
        extract_num_field(body, body + len, "cid", cid, sizeof cid);
        s_net->req_free(id);
        if (!cid[0]) { player_fail("未找到视频 CID", -226); return; }
        gf_copy(pl->item.cid, sizeof pl->item.cid, cid);
        diag_begin("CID_OK"); diag_ks("cid", cid); diag_end();
        player_start_playurl(now);
        return;
    }
    if (pl->playurl_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(pl->playurl_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            /* play_item() runs during input handling, after this frame's `now`
             * was sampled, so playurl_t0 can legitimately be a few ms ahead. */
            if ((int32_t)(now - pl->playurl_t0) > 25000) {
                s_net->req_free(pl->playurl_req); pl->playurl_req = 0;
                player_fail("播放地址请求超时", -220);
            }
            return;
        }
        int id = pl->playurl_req; pl->playurl_req = 0;
        if (st != NN_REQ_DONE || status != 200 || !body) {
            s_net->req_free(id);
            player_fail("播放地址获取失败", -221);
            return;
        }
        long code = jr_num(body, body + len, "code");
        if (code != 0) {
            s_net->req_free(id);
            player_fail("视频暂不可播放", -222);
            return;
        }
        int nc = collect_audio_candidates(body);
        s_net->req_free(id);
        if (nc <= 0) { player_fail("未找到音频流", -223); return; }
        pl->state = PS_BUFFERING;
        pl->buffering_since = now;
        diag_begin("PLAYURL_OK"); diag_kv("cand", (uint32_t)nc); diag_kv("json", len);
        diag_kv("chunk", CHUNK_BYTES); diag_end();
        player_request_audio(now);
        s_force_redraw = 1;
    }
    if (pl->audio_req > 0) {
        const char *body = NULL; uint32_t len = 0; int status = 0;
        nn_req_state_t st = s_net->req_poll(pl->audio_req, &body, &len, &status);
        if (st == NN_REQ_PENDING) {
            if ((int32_t)(now - pl->audio_req_t0) > 30000) {
                s_net->req_free(pl->audio_req); pl->audio_req = 0;
                if (pl->audio_fails < 2) {
                    pl->audio_fails++;
                    pl->audio_retry_at = now + 400u * (uint32_t)pl->audio_fails;
                    diag_begin("RANGE_RETRY"); diag_kv("reason", (uint32_t)1);
                    diag_kv("attempt", (uint32_t)pl->audio_fails); diag_end();
                    s_force_redraw = 1;
                } else if (pl->seek_phase == 0 && pl->ci + 1 < pl->ncand) {
                    pl->ci++;
                    pl->audio_fails = 0;
                    pl->audio_retry_at = now + 300u;
                    diag_begin("RANGE_RETRY"); diag_kv("reason", (uint32_t)2);
                    diag_kv("cand", (uint32_t)pl->ci); diag_end();
                    s_force_redraw = 1;
                } else {
                    player_fail("音频分片下载超时", -230);
                }
            }
            return;
        }
        int id = pl->audio_req; pl->audio_req = 0;
        uint32_t started = pl->audio_req_start;
        int ok = (st == NN_REQ_DONE && (status == 200 || status == 206) && body && len > 0);
        if (!ok) {
            s_net->req_free(id);
            if (status == 416 && started > 0 && pl->seek_phase == 0) {
                pl->eof = 1;
                diag_begin("RANGE_EOF"); diag_kv("start", started); diag_end();
                s_force_redraw = 1;
                return;
            }
            diag_begin("RANGE_FAIL"); diag_kv("start", started); diag_kv("status", (uint32_t)status); diag_kv("len", len);
            diag_kv("seek_phase", (uint32_t)pl->seek_phase); diag_end();
            if (((st != NN_REQ_DONE) || status == 0 || status >= 500) && pl->audio_fails < 2) {
                pl->audio_fails++;
                pl->audio_retry_at = now + 400u * (uint32_t)pl->audio_fails;
                diag_begin("RANGE_RETRY"); diag_kv("reason", (uint32_t)3);
                diag_kv("status", (uint32_t)status); diag_kv("attempt", (uint32_t)pl->audio_fails); diag_end();
                s_force_redraw = 1;
                return;
            }
            if (pl->seek_phase == 0 && pl->ci + 1 < pl->ncand) {
                pl->ci++;
                pl->audio_fails = 0;
                pl->audio_retry_at = 0;
                s_force_redraw = 1;
                player_request_audio(now);
                return;
            }
            player_fail(pl->seek_phase ? "跳转失败，请重试" : "音频下载失败", -231);
            return;
        }
        if (len > (pl->seek_phase == 1 ? STREAM_CAP : (CHUNK_BYTES + 4096u))) {
            /* Should not happen with a bounded Range; never splice it mid-stream. */
            s_net->req_free(id);
            player_fail("音频响应过大", -233);
            return;
        }
        if (pl->seek_phase == 1) {
            /* Init segment only (ftyp/moov/sidx): buffer it, then fetch target. */
            if (pl->buf_len + len > STREAM_CAP) {
                s_net->req_free(id);
                player_fail("音频缓冲溢出", -232);
                return;
            }
            memcpy(s_stream + pl->buf_len, body, len);
            pl->buf_len += len;
            pl->bytes_loaded = len;
            pl->bytes_req = pl->seek_init_len;
            pl->seek_phase = 2;
            diag_begin("SEEK_INIT_OK"); diag_kv("len", len); diag_kv("init_len", pl->seek_init_len); diag_end();
            s_net->req_free(id);
            s_force_redraw = 1;
            player_request_audio(now);
            return;
        }
        if (pl->buf_len + len > STREAM_CAP) {
            s_net->req_free(id);
            player_fail("音频缓冲溢出", -232);
            return;
        }
        memcpy(s_stream + pl->buf_len, body, len);
        pl->buf_len += len;
        pl->bytes_loaded += len;
        pl->bytes_req = started + len;
        if (pl->seek_phase == 2) {
            pl->seek_phase = 0;
            diag_begin("SEEK_AUDIO_OK"); diag_kv("start", started); diag_kv("len", len); diag_kv("base_ms", pl->base_ms); diag_end();
        }
        if (len < CHUNK_BYTES) pl->eof = 1;
        pl->audio_fails = 0;
        pl->audio_retry_at = 0;
        diag_begin("RANGE_OK"); diag_kv("start", started); diag_kv("status", (uint32_t)status);
        diag_kv("len", len); diag_kv("loaded", pl->bytes_loaded); diag_kv("eof", (uint32_t)pl->eof); diag_end();
        s_net->req_free(id);
        s_force_redraw = 1;
        player_request_audio(now);
    }
}

static uint32_t player_elapsed_ms(void)
{
    player_t *pl = &s_player;
    if (!pl->active) return 0;
    if (pl->state == PS_PAUSED) return pl->paused_elapsed_ms;
    if (pl->state == PS_ENDED) return pl->item.duration * 1000u;
    if (pl->sr <= 0 || !pl->ao_opened) return pl->base_ms;
    uint32_t sub = pl->base_ms + (pl->submitted_frames * 1000u) / (uint32_t)pl->sr;
    const audio_out_t *ao = ao_sfx();
    uint32_t q = ao ? ao->queued_ms() : 0;
    if (sub > q) return sub - q;
    return pl->base_ms;
}

static void pump_player(uint32_t now)
{
    player_t *pl = &s_player;
    if (!pl->active || !s_net) return;
    if (pl->state == PS_ERROR || pl->state == PS_ENDED || pl->state == PS_IDLE || pl->state == PS_PLAYURL) return;
    if (pl->state == PS_PAUSED) return;
    const audio_out_t *ao = ao_sfx();
    if (pl->dec_end) {
        if (ao && ao->queued_ms() == 0) {
            pl->state = PS_ENDED;
            pl->paused_elapsed_ms = pl->item.duration * 1000u;
            player_free_decoder();
            diag_begin("TRACK_END"); diag_kv("elapsed_ms", pl->paused_elapsed_ms); diag_kv("loaded", pl->bytes_loaded);
            diag_kv("consumed", pl->bytes_consumed); diag_end();
            s_force_redraw = 1;
        }
        return;
    }
    if (!pl->asc_ok) {
        player_process_stream();
        if (pl->state == PS_ERROR) return;
        if (pl->asc_ok) {
            if (!player_ensure_decoder()) return;
        }
    }
    int budget = 6;
    while (budget-- > 0 && pl->state != PS_ERROR && !pl->dec_end) {
        if (ao && ao->queued_ms() >= 560u) break;
        if (pl->mdat_active) {
            int r = player_decode_one();
            if (r == 0) break;
            if (r < 0) break;
            continue;
        }
        player_process_stream();
        if (pl->state == PS_ERROR) break;
        if (pl->mdat_active) continue;
        if (pl->eof && pl->buf_len < 8) {
            player_finish_source();
            break;
        }
        if (pl->buf_len >= 8) continue;   /* skipped a non-media box; parse again */
        break;
    }
    if (pl->dec_end) {
        if (ao && ao->queued_ms() == 0) {
            pl->state = PS_ENDED;
            pl->paused_elapsed_ms = pl->item.duration * 1000u;
            player_free_decoder();
            diag_begin("TRACK_END"); diag_kv("elapsed_ms", pl->paused_elapsed_ms); diag_kv("loaded", pl->bytes_loaded);
            diag_kv("consumed", pl->bytes_consumed); diag_end();
            s_force_redraw = 1;
        }
        return;
    }
    player_request_audio(now);
    if (pl->state == PS_PLAYING && pl->start_ms && now - pl->last_log_ms >= 2500u) {
        pl->last_log_ms = now;
        diag_begin("STREAM_TICK"); diag_kv("elapsed_ms", player_elapsed_ms()); diag_kv("loaded", pl->bytes_loaded);
        diag_kv("consumed", pl->bytes_consumed); diag_kv("queued_ms", ao ? ao->queued_ms() : 0);
        diag_kv("submitted", pl->submitted_frames); diag_end();
    }
}

/* ======================================================================== */
/* painting                                                                 */
/* ======================================================================== */
static void draw_cover_placeholder(uint32_t *fb, int x, int y, int w, int h, int r,
                                   const bili_palette_t *p, const char *bvid, int spinner)
{
    uint32_t hash = 2166136261u;
    for (const char *q = bvid; q && *q; q++) { hash ^= (uint8_t)*q; hash *= 16777619u; }
    uint32_t c1 = gf_mix(p->accent, p->bg, 55);
    uint32_t c1b = gf_mix(c1, p->ink, 15);
    uint32_t c2b = gf_mix(p->card, p->accent, 14);
    if (hash & 1u) { uint32_t t = c1b; c1b = c2b; c2b = t; }
    gf_rounded_fill(fb, x, y, w, h, r, c2b);
    gf_circle_alpha(fb, x + w / 2, y + h / 2, gf_min(w, h) / 3, c1b, 90);
    /* brand-ish TV outline */
    int cx = x + w / 2, cy = y + h / 2;
    uint32_t ic = gf_mix(p->ink, c1, 30);
    int tw = gf_min(46, w / 3), th = tw * 3 / 4;
    gf_rrect(fb, cx - tw / 2, cy - th / 2, tw, th, 6, c2b, 1, ic);
    gf_line(fb, cx - tw / 6, cy - th / 2 - 1, cx - tw / 4, cy - th / 2 - 6, 2, ic);
    gf_line(fb, cx + tw / 6, cy - th / 2 - 1, cx + tw / 4, cy - th / 2 - 6, 2, ic);
    gf_icon_play(fb, cx + 1, cy, gf_min(8, tw / 4), p->accent);
    if (spinner) {
        gf_spinner(fb, cx, cy + th / 2 + 12, (hb_time_uptime_ms() / 90u) & 7u, 0xFFFFFF, c2b);
    }
}

static void blit_scaled_cover(uint32_t *fb, int x, int y, int dw, int dh,
                              const uint16_t *src, int sw, int sh, int r)
{
    if (!src || dw <= 0 || dh <= 0) return;
    for (int yy = 0; yy < dh; yy++) {
        int sy = (yy * sh) / dh;
        for (int xx = 0; xx < dw; xx++) {
            int sx = (xx * sw) / dw;
            int in_corner = 0, lx = 0, ly = 0;
            if (xx < r && yy < r) { in_corner = 1; lx = xx; ly = yy; }
            else if (xx >= dw - r && yy < r) { in_corner = 1; lx = dw - 1 - xx; ly = yy; }
            else if (xx < r && yy >= dh - r) { in_corner = 1; lx = xx; ly = dh - 1 - yy; }
            else if (xx >= dw - r && yy >= dh - r) { in_corner = 1; lx = dw - 1 - xx; ly = dh - 1 - yy; }
            if (in_corner) {
                int ox = r - 1 - lx, oy = r - 1 - ly;
                if (ox * ox + oy * oy > r * r) continue;
            }
            gf_px(fb, x + xx, y + yy, gf_rgb565_to_xrgb(src[sy * sw + sx]));
        }
    }
}

static void draw_header_chrome(uint32_t *fb, const bili_palette_t *p, int now, int show_tabs)
{
    gf_rect(fb, 0, 0, RN_SCREEN_W, show_tabs ? 90 : 48, p->bg);
    if (p->skeuo_header) {
        gf_vgrad(fb, 0, 0, RN_SCREEN_W, show_tabs ? 86 : 48, p->header_top, p->header_bot);
    }
    if (show_tabs) {
        /* soft brand mark */
        gf_rounded_fill(fb, 12, 11, 26, 26, 8, p->accent);
        gf_icon_play(fb, 26, 24, 6, p->accent_ink);
        gf_text(fb, 45, 12, 110, "BiliMusic", RN_FONT_XL, p->header_ink, false);

        /* search button */
        gf_circle(fb, 150, 25, 15, p->card);
        gf_circle(fb, 150, 25, 16, p->border);
        gf_circle(fb, 150, 25, 15, p->card);
        gf_icon_search(fb, 150, 25, p->header_muted, p->card);

        /* account button */
        gf_circle(fb, 185, 25, 15, p->card);
        gf_circle(fb, 185, 25, 16, p->border);
        gf_circle(fb, 185, 25, 15, p->card);
        if (s_logged_in) {
            char one[8]; one[0] = 0;
            if (s_uname[0]) {
                int n = 1;
                if (((unsigned char)s_uname[0] & 0xE0) == 0xC0) n = 2;
                else if (((unsigned char)s_uname[0] & 0xF0) == 0xE0) n = 3;
                else if (((unsigned char)s_uname[0] & 0xF8) == 0xF0) n = 4;
                for (int i = 0; i < n; i++) one[i] = s_uname[i];
                one[n] = 0;
            }
            gf_text_mid(fb, 170, 10, 30, 30, one, RN_FONT_MD, p->accent);
            gf_circle(fb, 196, 34, 4, p->bg);
            gf_circle(fb, 196, 34, 3, 0x34C759);
        } else {
            gf_icon_person(fb, 185, 25, p->header_muted);
        }
        /* theme sliders button */
        gf_circle(fb, 219, 25, 15, p->card);
        gf_circle(fb, 219, 25, 16, p->border);
        gf_circle(fb, 219, 25, 15, p->card);
        gf_icon_sliders(fb, 219, 25, p->header_muted, p->accent);

        /* tabs 推荐 / 热门 / 分区 / 收藏 */
        const char *tabs[4] = { "推荐", "热门", "分区", "收藏" };
        int cx[4] = { 32, 90, 148, 206 };
        for (int i = 0; i < 4; i++) {
            int sel = (s_tab == i);
            gf_text_mid(fb, cx[i] - 26, 48, 52, 28, tabs[i], RN_FONT_LG, sel ? p->accent : p->header_muted);
            if (sel) gf_rrect(fb, cx[i] - 11, 77, 22, 3, 1, p->accent, 0, 0);
        }
        gf_rect(fb, 12, 85, RN_SCREEN_W - 24, 1, gf_mix(p->bg, p->border, 80));
    } else {
        gf_icon_back(fb, 24, 24, p->header_ink);
    }
}

static void draw_card(uint32_t *fb, const bili_palette_t *p, bitem_t *it, int card_y, int list_bot, uint32_t now)
{
    (void)now;
    int x = CARD_X, w = CARD_W;
    gf_rrect(fb, x, card_y, w, CARD_H, 12, p->card, 1, p->border);
    int cy = card_y;
    int slot = slot_find(it->bvid);
    if (slot >= 0 && s_slots[slot].valid) {
        gf_blit_cover(fb, x, cy, COVER_W, CARD_COVER_H, s_slots[slot].px, 12, 0);
    } else {
        int loading = (s_cov_kind == CK_CARD && !strcmp(s_cov_bvid, it->bvid));
        draw_cover_placeholder(fb, x, cy, COVER_W, CARD_COVER_H, 12, p, it->bvid, loading);
    }
    /* duration pill over the cover, bottom-right */
    char durbuf[24];
    gf_fmt_time(durbuf, sizeof durbuf, it->duration);
    int durw = 8 + gf_str_len(durbuf) * 6;
    gf_rrect_alpha(fb, x + COVER_W - durw - 8, cy + CARD_COVER_H - 25, durw, 19, 9, 0x000000, 168);
    gf_text_mid(fb, x + COVER_W - durw - 8, cy + CARD_COVER_H - 25, durw, 19, durbuf, RN_FONT_XS, 0xFFFFFF);

    wrap_item(it);
    gf_text(fb, x + 11, card_y + CARD_TITLE_Y, CARD_W - 22, it->title1, RN_FONT_LG, p->ink, false);
    if (it->title2[0])
        gf_text(fb, x + 11, card_y + CARD_TITLE_Y + 21, CARD_W - 22, it->title2, RN_FONT_LG, p->ink, false);

    int my = card_y + CARD_META_Y;
    /* UP badge */
    gf_rrect(fb, x + 11, my + 2, 20, 15, 4, gf_mix(p->accent, p->card, 78), 0, 0);
    gf_text_mid(fb, x + 11, my + 2, 20, 15, "UP", RN_FONT_XS, p->accent);
    char views[32];
    gf_fmt_views(views, sizeof views, it->view);
    char vstr[48];
    vstr[0] = 0;
    gf_append(vstr, sizeof vstr, views);
    gf_append(vstr, sizeof vstr, "播放");
    gf_text_right(fb, x + 112, my, 94, 19, vstr, RN_FONT_XS, p->muted);
    gf_text_vmid(fb, x + 35, my, 76, 19, it->owner, RN_FONT_SM, p->muted);
    (void)list_bot;
}

static int home_list_bottom(void)
{
    return s_player.active ? (RN_SCREEN_H - MINI_H) : RN_SCREEN_H;
}

static int feed_content_h(feed_t *f)
{
    if (f->count <= 0) return 0;
    return f->count * (CARD_H + CARD_GAP) - CARD_GAP + FOOTER_H;
}
static void feed_clamp_scroll(feed_t *f)
{
    int view = home_list_bottom() - LIST_TOP;
    int maxs = feed_content_h(f) - view;
    if (maxs < 0) maxs = 0;
    if (f->scroll < 0) { f->scroll = 0; f->vel = 0; }
    if (f->scroll > maxs) { f->scroll = maxs; f->vel = 0; }
}

static void draw_mini_player(uint32_t *fb, const bili_palette_t *p, uint32_t now)
{
    if (!s_player.active) return;
    int y = RN_SCREEN_H - MINI_H;
    gf_rect(fb, 0, y, RN_SCREEN_W, MINI_H, p->card);
    gf_rect(fb, 0, y, RN_SCREEN_W, 1, p->border);
    uint32_t el = player_elapsed_ms();
    uint32_t dur = s_player.item.duration * 1000u;
    int pct = dur ? (int)((uint64_t)el * 100u / dur) : 0;
    if (pct > 100) pct = 100;
    gf_rect(fb, 0, y, (RN_SCREEN_W * pct) / 100, 2, p->accent);
    if (s_player_cover_ok && !strcmp(s_player_bvid, s_player.item.bvid)) {
        blit_scaled_cover(fb, 12, y + 7, 30, 30, s_player_px, PLAYER_COVER, PLAYER_COVER, 6);
    } else {
        gf_rounded_fill(fb, 12, y + 7, 30, 30, 6, gf_mix(p->accent, p->card, 70));
        gf_icon_play(fb, 28, y + 22, 6, p->accent_ink);
    }
    gf_text_vmid(fb, 50, y, 154, MINI_H, s_player.item.title[0] ? s_player.item.title : "正在播放", RN_FONT_SM, p->ink);
    if (s_player.state == PS_PLAYING) {
        for (int i = 0; i < 3; i++) {
            int hh = 5 + (int)(((now / 140u + (uint32_t)i * 2u) % 5u));
            gf_rounded_fill(fb, 214 + i * 5, y + 28 - hh, 3, hh, 1, p->accent);
        }
        gf_icon_pause(fb, 229, y + 22, 5, p->accent);
    } else {
        gf_icon_play(fb, 224, y + 22, 7, p->accent);
    }
    (void)now;
}

static void draw_skeleton_card(uint32_t *fb, const bili_palette_t *p, int card_y, uint32_t phase)
{
    int x = CARD_X, w = CARD_W;
    gf_rrect(fb, x, card_y, w, CARD_H, 12, p->card, 1, p->border);
    uint32_t c1 = gf_mix(p->card, p->border, 65);
    uint32_t c2 = gf_mix(p->card, p->bg, 70);
    uint32_t pulse = 18u + (phase & 1u) * 12u;
    gf_rrect(fb, x + 1, card_y + 1, COVER_W - 2, CARD_COVER_H - 1, 11, gf_mix(c1, c2, 100), 0, 0);
    gf_rect_alpha(fb, x + 1, card_y + 12, COVER_W - 2, CARD_COVER_H - 24, p->bg, pulse);
    gf_rounded_fill(fb, x + 12, card_y + CARD_TITLE_Y + 2, 150, 15, 5, gf_mix(p->card, p->border, 100));
    gf_rounded_fill(fb, x + 12, card_y + CARD_TITLE_Y + 24, 110, 14, 5, gf_mix(p->card, p->border, 80));
    gf_rounded_fill(fb, x + 12, card_y + CARD_META_Y + 2, 66, 13, 5, gf_mix(p->card, p->border, 70));
    gf_rounded_fill(fb, x + 140, card_y + CARD_META_Y + 2, 60, 13, 5, gf_mix(p->card, p->border, 70));
}

static void draw_feed_list(uint32_t *fb, const bili_palette_t *p, feed_t *f, uint32_t now, const char *tabname)
{
    int bottom = home_list_bottom();
    feed_clamp_scroll(f);

    if (f == &s_feeds[FEED_FAV] && f->count <= 0) {
        int gy = 126;
        uint32_t soft = gf_mix(p->accent, p->bg, 82);
        gf_circle(fb, 120, gy + 28, 40, soft);
        bili_icon_star_big(fb, 120, gy + 28, p->accent);
        int syncing = s_logged_in && (s_fav_folder_req > 0 || s_fav_list_req > 0 || !s_fav_synced);
        if (syncing && !s_fav_err[0]) {
            gf_spinner(fb, 120, gy + 108, (now / 80u) & 7u, p->accent, p->bg);
            gf_text_mid(fb, 20, gy + 132, 200, 24, "正在同步 B 站「iPod」收藏夹…", RN_FONT_MD, p->ink);
            gf_text_mid(fb, 20, gy + 162, 200, 20, "首次使用会自动创建同名收藏夹", RN_FONT_XS, p->muted);
            return;
        }
        gf_text_mid(fb, 20, gy + 84, 200, 26, s_logged_in ? "还没有收藏的视频" : "登录后同步收藏", RN_FONT_LG, p->ink);
        gf_text_mid(fb, 20, gy + 114, 200, 22, s_logged_in ? "在播放页点 ★ 收藏到「iPod」" : "收藏夹与 B 站「iPod」自动同步", RN_FONT_SM, p->muted);
        gf_text_mid(fb, 20, gy + 138, 200, 20, s_logged_in ? "与 B 站「iPod」收藏夹自动同步" : "在播放页右上角点 ★ 即可收藏", RN_FONT_XS, p->muted);
        if (s_fav_err[0])
            gf_text_mid(fb, 14, gy + 164, 212, 20, s_fav_err, RN_FONT_XS, p->accent);
        return;
    }
    if (f == &s_feeds[FEED_SEARCH] && f->loaded && f->count <= 0 && !f->loading && !f->err) {
        int gy = 150;
        uint32_t soft = gf_mix(p->accent, p->bg, 82);
        gf_circle(fb, 120, gy + 28, 38, soft);
        gf_icon_search(fb, 120, gy + 28, p->accent, soft);
        gf_text_mid(fb, 20, gy + 82, 200, 26, "没有找到相关视频", RN_FONT_LG, p->ink);
        gf_text_mid(fb, 20, gy + 112, 200, 22, "换个关键词再试试", RN_FONT_SM, p->muted);
        return;
    }

    if (f->count <= 0) {
        if (f->loading) {
            draw_skeleton_card(fb, p, 100, now / 500u);
            draw_skeleton_card(fb, p, 100 + CARD_H + CARD_GAP, now / 500u);
            gf_spinner(fb, 120, 188, (now / 80u) & 7u, p->accent, p->bg);
            char msg[64]; msg[0] = 0;
            gf_append(msg, sizeof msg, "正在加载");
            gf_append(msg, sizeof msg, tabname);
            gf_append(msg, sizeof msg, "…");
            gf_text_mid(fb, 40, 202, 160, 24, msg, RN_FONT_MD, p->muted);
        } else {
            /* waiting or error panel */
            int gy = 128;
            uint32_t soft = gf_mix(p->accent, p->bg, 75);
            gf_circle(fb, 120, gy + 18, 34, soft);
            if (f->err) {
                gf_text_mid(fb, 112, gy + 4, 16, 28, "!", RN_FONT_XL, p->accent);
            } else {
                gf_spinner(fb, 120, gy + 18, (now / 80u) & 7u, p->accent, soft);
            }
            const char *title = f->err ? "加载失败" : (s_net ? "正在连接网络…" : "NanoNET 不可用");
            gf_text_mid(fb, 20, gy + 64, 200, 26, title, RN_FONT_LG, p->ink);
            const char *sub = f->err ? f->errmsg : (s_net ? "蓝牙网络就绪后会自动加载" : "请先在 BT PAN 中连接蓝牙网络");
            gf_text_mid(fb, 16, gy + 92, 208, 22, sub, RN_FONT_SM, p->muted);
            if (f->err || !s_net) {
                gf_rrect(fb, 72, gy + 130, 96, 34, 17, p->accent, 0, 0);
                gf_text_mid(fb, 72, gy + 130, 96, 34, f->err ? "轻触重试" : "重新检测", RN_FONT_MD, p->accent_ink);
            } else {
                gf_spinner(fb, 120, gy + 140, (now / 90u) & 7u, p->muted, p->bg);
            }
        }
        return;
    }

    int y = LIST_TOP - f->scroll;
    for (int i = 0; i < f->count; i++) {
        if (y + CARD_H > LIST_TOP && y < bottom) {
            draw_card(fb, p, &f->items[i], y, bottom, now);
        }
        y += CARD_H + CARD_GAP;
    }
    /* footer / load more */
    int fy = y + 2;
    if (fy < bottom && fy + 36 > LIST_TOP) {
        if (f->loading) {
            gf_spinner(fb, 98, fy + 16, (now / 80u) & 7u, p->muted, p->bg);
            gf_text_vmid(fb, 112, fy, 80, 32, "加载中…", RN_FONT_SM, p->muted);
        } else if (f->err) {
            gf_rrect(fb, 68, fy, 104, 34, 17, p->card, 1, p->border);
            gf_text_mid(fb, 68, fy, 104, 34, "加载失败 · 重试", RN_FONT_SM, p->accent);
        } else if (f->has_more) {
            gf_rrect(fb, 68, fy, 104, 34, 17, p->card, 1, p->border);
            gf_text_mid(fb, 68, fy, 104, 34, "加载更多", RN_FONT_SM, p->ink);
        } else {
            gf_text_mid(fb, 40, fy, 160, 26, "已经到底了", RN_FONT_XS, p->muted);
        }
    }
    /* thin scroll indicator */
    int view = bottom - LIST_TOP;
    int content = feed_content_h(f);
    if (content > view + 4) {
        int thumb = (view * view) / content;
        if (thumb < 18) thumb = 18;
        int track = view - thumb;
        int thumb_y = LIST_TOP + (track > 0 ? (f->scroll * track) / (content - view) : 0);
        gf_rrect(fb, 234, thumb_y + 6, 2, thumb - 6, 1, p->border, 0, 0);
    }
}

static void draw_cat_grid(uint32_t *fb, const bili_palette_t *p, uint32_t now)
{
    (void)now;
    int bottom = home_list_bottom();
    for (int i = 0; i < 15; i++) {
        int col = i % 3, row = i / 3;
        int x = 8 + col * 76;
        int y = 98 + row * 58;
        int w = 72, h = 52;
        if (y + h > bottom - 2) break;
        uint32_t tint = gf_mix(p->card, p->accent, 6 + (i % 4) * 5);
        gf_rrect(fb, x, y, w, h, 12, tint, 1, p->border);
        gf_circle(fb, x + 11, y + 12, 3, p->accent);
        gf_text_mid(fb, x, y, w, h, k_cats[i].name, RN_FONT_MD, p->ink);
    }
    if (!s_net && bottom > 388) {
        gf_text_mid(fb, 20, 394, 200, 18, "连接蓝牙网络后可浏览分区", RN_FONT_XS, p->muted);
    }
}

static void draw_home(uint32_t *fb, uint32_t now)
{
    const bili_palette_t *p = pal();
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);
    if (s_tab == 2) {
        draw_cat_grid(fb, p, now);
    } else {
        int fi = tab_to_feed(s_tab);
        feed_t *f = &s_feeds[fi >= 0 ? fi : 0];
        const char *tn = s_tab == 0 ? "推荐" : (s_tab == 1 ? "热门" : "收藏");
        draw_feed_list(fb, p, f, now, tn);
    }
    draw_header_chrome(fb, p, (int)now, 1);
    draw_mini_player(fb, p, now);
}

static void draw_channel(uint32_t *fb, uint32_t now)
{
    const bili_palette_t *p = pal();
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);
    feed_t *f = &s_feeds[FEED_CAT];
    const char *cname = k_cats[s_channel_cat].name;
    draw_feed_list(fb, p, f, now, cname);

    gf_rect(fb, 0, 0, RN_SCREEN_W, 90, p->bg);
    if (p->skeuo_header) gf_vgrad(fb, 0, 0, RN_SCREEN_W, 86, p->header_top, p->header_bot);
    gf_icon_back(fb, 24, 24, p->header_ink);
    gf_text(fb, 48, 12, 150, cname, RN_FONT_XL, p->header_ink, false);
    gf_text(fb, 48, 42, 146, "B 站分区 · 最新投稿", RN_FONT_XS, p->header_muted, false);
    gf_circle(fb, 216, 24, 14, p->card);
    gf_circle(fb, 216, 24, 15, p->border);
    gf_circle(fb, 216, 24, 14, p->card);
    gf_icon_search(fb, 216, 24, p->header_muted, p->card);
    gf_rect(fb, 12, 85, RN_SCREEN_W - 24, 1, gf_mix(p->bg, p->border, 80));
    draw_mini_player(fb, p, now);
}

/* ======================================================================== */
/* player title marquee                                                     */
/* ======================================================================== */
#define PLAYER_TITLE_X       18
#define PLAYER_TITLE_Y       268
#define PLAYER_TITLE_W       134
#define PLAYER_TITLE_FONT    RN_FONT_XL
#define MQ_SPEED_PX_S        18
#define MQ_PAUSE_MS          1200
#define MQ_MAX_BYTES         144
#define MQ_MAX_CP            140

static char s_mq_title[MQ_MAX_BYTES];
static uint8_t s_mq_off[MQ_MAX_CP + 1];
static int s_mq_pre[MQ_MAX_CP + 1];
static int s_mq_n;
static int s_mq_fullw;
static int s_mq_vieww;
static uint32_t s_mq_t0;
static int s_player_title_scrolling;

/* Re-fill a rectangle with the player's vertical gradient (tint -> bg over
 * y=0..299), exactly as gf_vgrad() painted it.  The background is uniform
 * across x, so repainting the strips outside the title viewport clips the
 * scrolling text without needing an off-screen buffer. */
static void player_bg_fill(uint32_t *fb, int x, int y, int w, int h, uint32_t tint, uint32_t bg)
{
    if (w <= 0 || h <= 0) return;
    for (int i = 0; i < h; i++)
        gf_rect(fb, x, y + i, w, 1, gf_lerp(tint, bg, y + i, 299));
}

/* Draw the player title.  When it is wider than the viewport it scrolls
 * horizontally (ping-pong) instead of being ellipsized, leaving the action
 * icons their own space.  Per-code-point widths are cached per title. */
static void draw_player_title(uint32_t *fb, const bili_palette_t *p,
                              const char *title, uint32_t tint, uint32_t now)
{
    const int x = PLAYER_TITLE_X, y = PLAYER_TITLE_Y, vw = PLAYER_TITLE_W;
    if (!title || !title[0]) title = "";

    if (strcmp(title, s_mq_title) != 0 || s_mq_vieww != vw) {
        gf_copy(s_mq_title, sizeof s_mq_title, title);
        s_mq_vieww = vw;
        s_mq_t0 = now;
        int fw = 0;
        rn_text_measure(title, PLAYER_TITLE_FONT, false, &fw, 0);
        s_mq_fullw = fw;
        int len = gf_str_len(s_mq_title);
        int n = 0, off = 0, prefix = 0;
        while (off < len && n < MQ_MAX_CP) {
            s_mq_off[n] = (uint8_t)off;
            s_mq_pre[n] = prefix;
            unsigned char c = (unsigned char)s_mq_title[off];
            int step = (c < 0x80u) ? 1 : ((c & 0xE0u) == 0xC0u ? 2 :
                       ((c & 0xF0u) == 0xE0u ? 3 : 4));
            if (step > len - off) step = len - off;
            if (step < 1) step = 1;
            char ch[8];
            for (int k = 0; k < step; k++) ch[k] = s_mq_title[off + k];
            ch[step] = 0;
            int cw = 0;
            rn_text_measure(ch, PLAYER_TITLE_FONT, false, &cw, 0);
            prefix += cw;
            off += step;
            n++;
        }
        s_mq_off[n] = (uint8_t)off;
        s_mq_pre[n] = prefix;
        s_mq_n = n;
        if (s_mq_fullw <= 0) s_mq_fullw = prefix;
    }

    if (s_mq_fullw <= vw) {
        s_player_title_scrolling = 0;
        rn_text_paint(fb, RN_SCREEN_W, RN_SCREEN_H, x, y, vw, 0, title,
                      PLAYER_TITLE_FONT, false, p->ink, false);
        return;
    }

    s_player_title_scrolling = 1;
    int maxoff = s_mq_fullw - vw;
    int travel = (maxoff * 1000) / MQ_SPEED_PX_S;
    if (travel < 600) travel = 600;
    uint32_t cycle = 2u * ((uint32_t)MQ_PAUSE_MS + (uint32_t)travel);
    uint32_t t = (uint32_t)(now - s_mq_t0) % cycle;
    int off;
    if (t < (uint32_t)MQ_PAUSE_MS) {
        off = 0;
    } else if (t < (uint32_t)(MQ_PAUSE_MS + travel)) {
        off = (int)((uint64_t)(t - MQ_PAUSE_MS) * (uint32_t)maxoff / (uint32_t)travel);
    } else if (t < (uint32_t)(2 * MQ_PAUSE_MS + travel)) {
        off = maxoff;
    } else {
        uint32_t back = t - (uint32_t)(2 * MQ_PAUSE_MS + travel);
        off = maxoff - (int)((uint64_t)back * (uint32_t)maxoff / (uint32_t)travel);
    }
    if (off < 0) off = 0;
    if (off > maxoff) off = maxoff;

    int i = 0;
    while (i + 1 < s_mq_n && s_mq_pre[i + 1] <= off) i++;
    int shift = off - s_mq_pre[i];
    if (shift < 0) shift = 0;
    rn_text_paint(fb, RN_SCREEN_W, RN_SCREEN_H, x - shift, y, RN_TXT_SCRATCH_W, 0,
                  s_mq_title + s_mq_off[i], PLAYER_TITLE_FONT, false, p->ink, false);

    /* Clip the marquee at both sides of the title viewport.  Rows 262..294
     * are pure gradient here; the action icons are drawn afterwards. */
    player_bg_fill(fb, 0, 262, x, 33, tint, p->bg);
    player_bg_fill(fb, x + vw, 262, RN_SCREEN_W - (x + vw), 33, tint, p->bg);
}

static void draw_player(uint32_t *fb, uint32_t now)
{
    const bili_palette_t *p = pal();
    player_t *pl = &s_player;
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);
    uint32_t tint = s_player_cover_ok && !strcmp(s_player_bvid, pl->item.bvid)
        ? gf_mix(p->bg, s_player_avg, 76)
        : gf_mix(p->bg, p->accent, 88);
    gf_vgrad(fb, 0, 0, RN_SCREEN_W, 300, tint, p->bg);

    /* top bar */
    gf_icon_back(fb, 24, 24, p->ink);
    gf_text_mid(fb, 54, 12, 106, 24, "正在播放", RN_FONT_SM, p->ink);
    gf_icon_comment(fb, 220, 24, p->ink, tint);   /* comment: alone in the top-right */

    /* artwork */
    int cx0 = (RN_SCREEN_W - PLAYER_COVER) / 2;
    int cy0 = 52;
    gf_rrect_alpha(fb, cx0 + 2, cy0 + 5, PLAYER_COVER, PLAYER_COVER, 14, 0x000000, 42);
    if (s_player_cover_ok && !strcmp(s_player_bvid, pl->item.bvid)) {
        gf_blit_cover(fb, cx0, cy0, PLAYER_COVER, PLAYER_COVER, s_player_px, 14, 1);
    } else {
        int loading = (s_cov_kind == CK_PLAYER && !strcmp(s_cov_bvid, pl->item.bvid));
        draw_cover_placeholder(fb, cx0, cy0, PLAYER_COVER, PLAYER_COVER, 14, p, pl->item.bvid, loading);
    }

    /* title + UP */
    const char *t = pl->item.title[0] ? pl->item.title : "BiliMusic";
    draw_player_title(fb, p, t, tint, now);
    {
        const char *own = pl->item.owner[0] ? pl->item.owner : "B 站 UP 主";
        char onm[60];
        rn_utf8_fit_ellipsis(own, RN_FONT_MD, false, 150, onm);
        int ow = 0;
        rn_text_measure(onm, RN_FONT_MD, false, &ow, 0);
        gf_text(fb, 18, 295, 150, onm, RN_FONT_MD, p->muted, true);
        if (s_up_level >= 0 && pl->item.owner_mid[0] && !strcmp(s_up_mid, pl->item.owner_mid) && 18 + ow + 5 + 28 <= 234)
            bili_level_badge(fb, 18 + ow + 5, 296, s_up_level, 1);
    }
    /* action row: like, coin, favourite side by side on the old star row */
    int fav = fav_find(pl->item.bvid) >= 0;
    bili_icon_like(fb, 167, 281, p->ink, p->accent, pl->liked);
    /* coin: the 15 s arming also shows in accent; committed state stays accent */
    bili_icon_coin(fb, 194, 281, p->ink, p->accent, pl->coin_multiply > 0 || pl->coin_pending);
    bili_icon_star(fb, 221, 281, p->ink, p->accent, fav);

    /* progress (dragging shows the pending seek target) */
    uint32_t el = s_seek_dragging ? s_seek_preview_ms : player_elapsed_ms();
    uint32_t dur = pl->item.duration * 1000u;
    int pct = dur ? (int)((uint64_t)el * 100u / dur) : 0;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (pl->state == PS_ENDED) pct = 100;
    int barx = 18, bary = 328, barw = RN_SCREEN_W - 36, barh = 5;
    gf_rrect(fb, barx, bary, barw, barh, 3, gf_mix(p->bg, p->border, 95), 0, 0);
    int fw = (barw * pct + 50) / 100;
    if (fw > 0) gf_rrect(fb, barx, bary, fw, barh, 3, p->accent, 0, 0);
    int kx = barx + fw;
    if (kx > barx + barw - 4) kx = barx + barw - 4;
    int kr = s_seek_dragging ? 8 : 5;
    if (s_seek_dragging) {
        gf_circle(fb, kx, bary + 2, kr + 2, gf_mix(p->accent, p->bg, 55));
        gf_circle(fb, kx, bary + 2, kr, p->bg);
        gf_circle(fb, kx, bary + 2, kr - 2, p->accent);
    } else {
        gf_circle(fb, kx, bary + 2, kr, p->bg);
        gf_circle(fb, kx, bary + 2, kr - 1, p->accent);
    }

    char tb[24];
    uint32_t secs_el = el / 1000u;
    uint32_t secs_dur = pl->item.duration;
    if (secs_el > secs_dur) secs_el = secs_dur;
    gf_fmt_time(tb, sizeof tb, secs_el);
    gf_text_vmid(fb, 18, 338, 70, 16, tb, RN_FONT_XS, p->muted);
    uint32_t rem = secs_dur > secs_el ? secs_dur - secs_el : 0;
    tb[0] = '-'; tb[1] = 0;
    char rt[20];
    gf_fmt_time(rt, sizeof rt, rem);
    gf_append(tb, sizeof tb, rt);
    gf_text_right(fb, 150, 338, 72, 16, tb, RN_FONT_XS, p->muted);

    /* controls */
    int ccy = 386;
    gf_icon_prev(fb, 56, ccy, p->ink);
    gf_icon_next(fb, 184, ccy, p->ink);
    gf_circle_alpha(fb, 120, ccy + 2, 29, 0x000000, 46);
    gf_circle(fb, 120, ccy, 27, p->accent);
    if (pl->state == PS_PLAYURL || (pl->state == PS_BUFFERING && !pl->ao_opened) ||
        (pl->state == PS_BUFFERING && pl->ao_opened)) {
        gf_spinner(fb, 120, ccy, (now / 80u) & 7u, p->accent_ink, p->accent);
    } else if (pl->state == PS_PLAYING) {
        gf_icon_pause(fb, 120, ccy, 10, p->accent_ink);
    } else {
        gf_icon_play(fb, 120, ccy, 10, p->accent_ink);
    }

    /* bottom status */
    const char *st = "";
    if (pl->state == PS_PLAYURL) st = "正在获取播放地址…";
    else if (pl->state == PS_BUFFERING) st = "正在缓冲首个音频分片…";
    else if (pl->state == PS_PLAYING) st = "流式播放中 · 边下边播";
    else if (pl->state == PS_PAUSED) st = "已暂停";
    else if (pl->state == PS_ENDED) st = "播放结束 · 轻触播放重新开始";
    else if (pl->state == PS_ERROR) st = pl->errmsg[0] ? pl->errmsg : "播放失败 · 轻触重试";
    if (s_seek_dragging) {
        char sb[40]; sb[0] = 0;
        gf_copy(sb, sizeof sb, "松开跳转到 ");
        gf_fmt_time(tb, sizeof tb, el / 1000u);
        gf_append(sb, sizeof sb, tb);
        gf_text_mid(fb, 16, 412, RN_SCREEN_W - 32, 17, sb, RN_FONT_XS, p->accent);
    } else if (pl->coin_pending) {
        char cb[64]; cb[0] = 0;
        uint32_t rem_ms = pl->coin_deadline - now;
        if ((int32_t)rem_ms < 0) rem_ms = 0;
        uint32_t remain = (rem_ms + 999u) / 1000u;
        if (remain > COIN_DELAY_MS / 1000u) remain = COIN_DELAY_MS / 1000u;
        gf_append(cb, sizeof cb, "投币将在 ");
        gf_append_u32(cb, sizeof cb, remain);
        gf_append(cb, sizeof cb, " 秒后提交 · 再点取消");
        gf_text_mid(fb, 16, 412, RN_SCREEN_W - 32, 17, cb, RN_FONT_XS, p->accent);
    } else if (pl->toast[0] && (int32_t)(pl->toast_until - now) > 0)
        gf_text_mid(fb, 16, 412, RN_SCREEN_W - 32, 17, pl->toast, RN_FONT_XS, p->accent);
    else
        gf_text_mid(fb, 16, 412, RN_SCREEN_W - 32, 17, st, RN_FONT_XS, p->muted);
}

static void draw_login_qr(uint32_t *fb, const bili_palette_t *p, uint32_t now)
{
    int cardx = 8, cardy = 92, cardw = 224, cardh = 224;
    gf_rrect_alpha(fb, cardx + 2, cardy + 5, cardw, cardh, 17, 0x000000, 34);
    gf_rrect(fb, cardx, cardy, cardw, cardh, 16, 0xFFFFFF, 0, 0);
    int shown = (s_qr_size > 0 && (s_qr_state == QR_WAIT || s_qr_state == QR_SCANNED || s_qr_state == QR_EXPIRED));
    if (shown) {
        int n = s_qr_size;
        int mod = 4, quiet = 3;
        if (n * mod + quiet * 2 * mod > cardw - 4) { mod = 3; }
        int qrpx = n * mod;
        int total = qrpx + quiet * 2 * mod;
        int ox = (RN_SCREEN_W - total) / 2 + quiet * mod;
        int oy = cardy + (cardh - total) / 2 + quiet * mod;
        for (int yy = 0; yy < n; yy++) {
            for (int xx = 0; xx < n; xx++) {
                if (qrcodegen_getModule(s_qr_buf, xx, yy))
                    gf_rect(fb, ox + xx * mod, oy + yy * mod, mod, mod, 0x101010);
            }
        }
        if (s_qr_state == QR_EXPIRED) {
            gf_rrect_alpha(fb, cardx + 1, cardy + 1, cardw - 2, cardh - 2, 15, 0xFFFFFF, 214);
            gf_text_mid(fb, cardx + 20, cardy + 92, cardw - 40, 26, "二维码已过期", RN_FONT_LG, 0x303038);
            gf_text_mid(fb, cardx + 20, cardy + 122, cardw - 40, 20, "轻触下方按钮刷新", RN_FONT_SM, 0x797985);
        } else if (s_qr_state == QR_SCANNED) {
            gf_rrect_alpha(fb, cardx + 40, cardy + cardh - 42, cardw - 80, 26, 13, 0x101014, 220);
            gf_text_mid(fb, cardx + 40, cardy + cardh - 42, cardw - 80, 26, "已扫码，请确认", RN_FONT_SM, 0xFFFFFF);
        }
    } else if (s_qr_state == QR_LOADING || s_qr_state == QR_IDLE) {
        gf_spinner(fb, 120, cardy + 100, (now / 80u) & 7u, gf_lerp(p->accent, 0xFFFFFF, 20, 100), 0xFFFFFF);
        gf_text_mid(fb, 40, cardy + 122, 160, 24, "正在获取二维码…", RN_FONT_SM, 0x60606A);
    } else {
        uint32_t soft = gf_lerp(p->accent, 0xFFFFFF, 80, 100);
        gf_circle(fb, 120, cardy + 94, 34, soft);
        gf_text_mid(fb, 110, cardy + 80, 20, 28, "!", RN_FONT_XL, p->accent);
        const char *em = s_qr_state == QR_ERROR && s_qr_url[0] ? s_qr_url : "二维码获取失败";
        gf_text_mid(fb, cardx + 20, cardy + 142, cardw - 40, 24, em, RN_FONT_SM, 0x50505C);
    }
}

/* ======================================================================== */
/* "我的" page and user profile page painting                                */
/* ======================================================================== */
static void draw_profile_banner(uint32_t *fb, const bili_palette_t *p)
{
    if (s_prof_state == 2 && s_prof_bn_state == 2) {
        gf_blit_cover(fb, 0, 0, RN_SCREEN_W, USER_BANNER_H, s_prof_bn_px, 0, 0);
        for (int i = 0; i < 26; i++)
            gf_rect_alpha(fb, 0, USER_BANNER_H - 26 + i, RN_SCREEN_W, 1, p->bg, (uint32_t)i * 9u);
        for (int i = 0; i < 34; i++) {
            int a = 80 - i * 2;
            if (a > 0) gf_rect_alpha(fb, 0, i, RN_SCREEN_W, 1, 0x000000, (uint32_t)a);
        }
    } else {
        gf_vgrad(fb, 0, 0, RN_SCREEN_W, USER_BANNER_H, gf_mix(p->accent, p->bg, 45), p->bg);
        gf_rect_alpha(fb, 0, 0, RN_SCREEN_W, 44, 0x000000, 36);
    }
    gf_circle_alpha(fb, 24, 24, 16, 0x000000, 96);
    gf_icon_back(fb, 24, 24, 0xFFFFFF);
}

static void draw_profile_avatar(uint32_t *fb, const bili_palette_t *p)
{
    int x = USER_AVATAR_X, y = USER_AVATAR_Y, sz = USER_AVATAR_SZ, r = sz / 2;
    gf_circle(fb, x + r, y + r, r + 2, p->bg);
    if (s_prof_state == 2 && s_prof_av_state == 2) {
        gf_blit_cover(fb, x, y, sz, sz, s_prof_av_px, r, 1);
    } else {
        uint32_t soft = gf_mix(p->accent, p->card, 78);
        gf_circle(fb, x + r, y + r, r, soft);
        const char *nm = s_prof_name[0] ? s_prof_name : (s_prof_self && s_uname[0] ? s_uname : "B");
        char one[8]; one[0] = 0;
        unsigned char u0 = (unsigned char)nm[0];
        int nb = (u0 & 0xE0) == 0xC0 ? 2 : ((u0 & 0xF0) == 0xE0 ? 3 : 4);
        int q = 0;
        for (; q < nb && nm[q] && q < 4; q++) one[q] = nm[q];
        one[q] = 0;
        gf_text_mid(fb, x, y, sz, sz, one, RN_FONT_XL, p->accent_ink);
    }
}

static void draw_stat_col(uint32_t *fb, const bili_palette_t *p, int cx, int y, const char *label, long val, int known)
{
    char nb[24]; nb[0] = 0;
    if (known) fmt_count(nb, sizeof nb, val);
    else gf_copy(nb, sizeof nb, "--");
    gf_text_mid(fb, cx - 40, y, 80, 20, nb, RN_FONT_MD, p->ink);
    gf_text_mid(fb, cx - 40, y + 19, 80, 16, label, RN_FONT_XS, p->muted);
}

static void draw_pill_filled(uint32_t *fb, int x, int y, int w, int h, const char *label, uint32_t bg, uint32_t ink)
{
    gf_rrect(fb, x, y, w, h, h / 2, bg, 0, 0);
    gf_text_mid(fb, x, y, w, h, label, RN_FONT_MD, ink);
}

static void draw_pill_outline(uint32_t *fb, const bili_palette_t *p, int x, int y, int w, int h, const char *label, uint32_t ink)
{
    gf_rrect(fb, x, y, w, h, h / 2, p->card, 1, p->border);
    gf_text_mid(fb, x, y, w, h, label, RN_FONT_MD, ink);
}

/* Banner + circular avatar + name + large LV badge + member pill (+ sign). */
static void draw_profile_header(uint32_t *fb, const bili_palette_t *p, int show_sign)
{
    draw_profile_banner(fb, p);
    draw_profile_avatar(fb, p);
    int ready = (s_prof_state == 2);
    const char *nm = ready && s_prof_name[0] ? s_prof_name
                     : (s_prof_self && s_uname[0] ? s_uname : (s_prof_name[0] ? s_prof_name : "B 站用户"));
    char nms[64];
    rn_utf8_fit_ellipsis(nm, RN_FONT_LG, false, 100, nms);
    int nw = 0;
    rn_text_measure(nms, RN_FONT_LG, false, &nw, 0);
    gf_text(fb, 88, 62, 110, nms, RN_FONT_LG, p->ink, false);
    int lvl = ready ? s_prof_level : (s_prof_self ? s_my_level : -1);
    if (lvl >= 0 && 88 + nw + 6 + 32 <= 234) bili_level_badge(fb, 88 + nw + 6, 64, lvl, 2);
    if (s_prof_self) {
        gf_rrect(fb, 88, 86, 58, 18, 9, p->card, 1, p->accent);
        gf_text_mid(fb, 88, 86, 58, 18, "正式会员", RN_FONT_XS, p->accent);
    } else if (ready && s_prof_vip) {
        gf_rrect(fb, 88, 86, 54, 18, 9, p->accent, 0, 0);
        gf_text_mid(fb, 88, 86, 54, 18, "大会员", RN_FONT_XS, p->accent_ink);
    } else if (ready && s_prof_level >= 1) {
        gf_rrect(fb, 88, 86, 58, 18, 9, p->card, 1, p->accent);
        gf_text_mid(fb, 88, 86, 58, 18, "正式会员", RN_FONT_XS, p->accent);
    }
    if (show_sign && ready && s_prof_sign[0]) {
        char sg[120];
        rn_utf8_fit_ellipsis(s_prof_sign, RN_FONT_XS, false, 142, sg);
        gf_text(fb, 88, 108, 146, sg, RN_FONT_XS, p->muted, false);
    }
}

static void draw_upload_row(uint32_t *fb, const bili_palette_t *p, const upload_t *u, int y)
{
    int slot = upl_slot_find(u->bvid);
    if (slot >= 0 && s_upl_slot_ok[slot]) {
        gf_blit_cover(fb, 10, y + 8, UPL_COVER_W, UPL_COVER_H, s_upl_px[slot], 8, 1);
    } else {
        gf_rrect(fb, 10, y + 8, UPL_COVER_W, UPL_COVER_H, 8, gf_mix(p->accent, p->card, 18), 0, 0);
        gf_icon_play(fb, 54, y + 33, 8, p->accent_ink);
    }
    char db[16]; db[0] = 0;
    gf_fmt_time(db, sizeof db, u->duration);
    gf_rrect_alpha(fb, 10 + UPL_COVER_W - 42, y + 8 + UPL_COVER_H - 19, 38, 16, 5, 0x000000, 160);
    gf_text_mid(fb, 10 + UPL_COVER_W - 42, y + 8 + UPL_COVER_H - 19, 38, 16, db, RN_FONT_XS, 0xFFFFFF);
    char t1[80], t2[80];
    int nl = wrap_text_2lines(u->title, 122, t1, sizeof t1, t2, sizeof t2);
    gf_text(fb, 106, y + 6, 126, t1, RN_FONT_SM, p->ink, false);
    if (nl > 1 && t2[0]) gf_text(fb, 106, y + 23, 126, t2, RN_FONT_SM, p->ink, false);
    char mc[56], nb[24];
    nb[0] = 0; mc[0] = 0;
    fmt_count(nb, sizeof nb, (long)u->view);
    gf_append(mc, sizeof mc, nb);
    gf_append(mc, sizeof mc, "播放 · ");
    nb[0] = 0;
    fmt_count(nb, sizeof nb, (long)u->danmaku);
    gf_append(mc, sizeof mc, nb);
    gf_append(mc, sizeof mc, "弹幕");
    gf_text(fb, 106, y + 45, 126, mc, RN_FONT_XS, p->muted, false);
    gf_rect(fb, 10, y + UPL_ROW_H - 1, 220, 1, gf_mix(p->bg, p->border, 85));
}

static void draw_user(uint32_t *fb, uint32_t now)
{
    const bili_palette_t *p = pal();
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);
    draw_profile_header(fb, p, 1);
    if (s_prof_state == 1) {
        gf_spinner(fb, 120, 190, (now / 80u) & 7u, p->accent, p->bg);
        gf_text_mid(fb, 40, 210, 160, 22, "正在加载主页…", RN_FONT_MD, p->muted);
        if (s_player.active) draw_mini_player(fb, p, now);
        return;
    }
    if (s_prof_state != 2) {
        gf_text_mid(fb, 20, 176, 200, 24, "主页加载失败", RN_FONT_LG, p->ink);
        if (s_prof_err[0]) gf_text_mid(fb, 20, 204, 200, 20, s_prof_err, RN_FONT_SM, p->muted);
        gf_text_mid(fb, 20, 238, 200, 20, "轻触重试", RN_FONT_SM, p->accent);
        if (s_player.active) draw_mini_player(fb, p, now);
        return;
    }
    gf_rect(fb, 16, 132, RN_SCREEN_W - 32, 1, gf_mix(p->bg, p->border, 80));
    draw_stat_col(fb, p, 48, 138, "关注", s_prof_att, 1);
    draw_stat_col(fb, p, 120, 138, "粉丝", s_prof_fans, 1);
    draw_stat_col(fb, p, 192, 138, "获赞", s_prof_likes, 1);
    if (s_prof_self) {
        draw_pill_outline(fb, p, 16, USER_BTN_Y, 100, 32, "我的收藏", p->accent);
        draw_pill_outline(fb, p, 124, USER_BTN_Y, 100, 32, "主题与外观", p->accent);
    } else if (s_prof_following) {
        draw_pill_outline(fb, p, 16, USER_BTN_Y, 208, 32, "已关注", p->muted);
    } else {
        draw_pill_filled(fb, 16, USER_BTN_Y, 208, 32, "＋ 关注", p->accent, p->accent_ink);
    }
    char st[40]; st[0] = 0;
    gf_append(st, sizeof st, "投稿 ");
    gf_append_u32(st, sizeof st, (uint32_t)(s_prof_archives > 0 ? s_prof_archives : (long)s_nuploads));
    gf_text(fb, 14, 224, 150, st, RN_FONT_MD, p->ink, false);
    gf_text_right(fb, 160, 226, 66, 18, "最新发布", RN_FONT_XS, p->muted);
    int top = USER_LIST_TOP;
    int bottom = user_list_bottom();
    upl_clamp_scroll();
    if (s_upl_state == 1 && s_nuploads == 0) {
        gf_spinner(fb, 120, 300, (now / 80u) & 7u, p->accent, p->bg);
        gf_text_mid(fb, 40, 320, 160, 22, "正在加载投稿…", RN_FONT_MD, p->muted);
    } else if (s_upl_state == 3 && s_nuploads == 0) {
        gf_text_mid(fb, 20, 300, 200, 22, "投稿加载失败", RN_FONT_MD, p->muted);
        gf_text_mid(fb, 20, 326, 200, 20, "轻触重试", RN_FONT_SM, p->accent);
    } else if (s_upl_state == 2 && s_nuploads == 0) {
        gf_text_mid(fb, 20, 300, 200, 22, "还没有投稿", RN_FONT_MD, p->muted);
    } else {
        int y = top - s_upl_scroll;
        for (int i = 0; i < s_nuploads; i++) {
            if (y + UPL_ROW_H > top && y < bottom) draw_upload_row(fb, p, &s_uploads[i], y);
            y += UPL_ROW_H;
        }
        int total = s_nuploads * UPL_ROW_H;
        int view = user_content_view();
        if (total > view + 4) {
            int thumb = (view * view) / total;
            if (thumb < 18) thumb = 18;
            int track = view - thumb;
            int ty = top + (track > 0 ? (s_upl_scroll * track) / (total - view) : 0);
            gf_rrect(fb, 234, ty + 6, 2, thumb - 6, 1, p->border, 0, 0);
        }
    }
    if (s_prof_msg[0] && (int32_t)(s_prof_msg_until - now) > 0) {
        int my = s_player.active ? 346 : 392;
        gf_rrect(fb, 46, my, 148, 30, 15, p->card, 1, p->border);
        gf_text_mid(fb, 46, my, 148, 30, s_prof_msg, RN_FONT_SM, p->accent);
    }
    if (s_player.active) draw_mini_player(fb, p, now);
}

static void draw_login(uint32_t *fb, uint32_t now)
{
    const bili_palette_t *p = pal();
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);
    if (!s_logged_in) {
        if (p->skeuo_header) gf_vgrad(fb, 0, 0, RN_SCREEN_W, 48, p->header_top, p->header_bot);
        gf_icon_back(fb, 24, 24, p->header_ink);
        gf_text(fb, 48, 12, 170, "扫码登录", RN_FONT_XL, p->header_ink, false);
        gf_text_mid(fb, 16, 56, 208, 22, "打开哔哩哔哩 App 扫一扫", RN_FONT_MD, p->muted);
        draw_login_qr(fb, p, now);
        const char *st = "";
        uint32_t stcol = p->muted;
        switch (s_qr_state) {
            case QR_LOADING: case QR_IDLE: st = "正在获取登录二维码…"; break;
            case QR_WAIT: st = "请使用哔哩哔哩 App 扫码登录"; break;
            case QR_SCANNED: st = "已扫码，请在手机上确认登录"; stcol = p->accent; break;
            case QR_EXPIRED: st = "二维码已过期，请刷新后重试"; break;
            case QR_ERROR: st = s_qr_url[0] ? s_qr_url : "登录服务异常，请重试"; break;
            default: break;
        }
        gf_text_mid(fb, 12, 324, RN_SCREEN_W - 24, 22, st, RN_FONT_SM, stcol);
        int primary = (s_qr_state == QR_EXPIRED || s_qr_state == QR_ERROR);
        gf_rrect(fb, 56, 358, 128, 38, 19, primary ? p->accent : p->card, primary ? 0 : 1, p->border);
        gf_text_mid(fb, 56, 358, 128, 38, s_qr_state == QR_LOADING ? "获取中…" : (s_qr_state == QR_ERROR ? "重试" : "刷新二维码"),
                    RN_FONT_MD, primary ? p->accent_ink : p->accent);
        gf_text_mid(fb, 24, 408, 192, 17, "Cookie 仅保存在本机", RN_FONT_XS, p->muted);
        return;
    }
    /* ---- 我的 ---- */
    draw_profile_header(fb, p, 0);
    int ready = (s_prof_state == 2 && s_prof_self && !strcmp(s_prof_mid, s_uid));
    char sb[72]; sb[0] = 0;
    gf_append(sb, sizeof sb, "硬币 ");
    gf_append_u32(sb, sizeof sb, (uint32_t)(s_my_coins > 0 ? s_my_coins : 0));
    gf_append(sb, sizeof sb, " · UID ");
    gf_append(sb, sizeof sb, s_uid);
    char sg[72];
    rn_utf8_fit_ellipsis(sb, RN_FONT_XS, false, 142, sg);
    gf_text(fb, 88, 108, 146, sg, RN_FONT_XS, p->muted, false);
    gf_rect(fb, 16, 132, RN_SCREEN_W - 32, 1, gf_mix(p->bg, p->border, 80));
    draw_stat_col(fb, p, 48, 138, "关注", s_prof_att, ready);
    draw_stat_col(fb, p, 120, 138, "粉丝", s_prof_fans, ready);
    draw_stat_col(fb, p, 192, 138, "获赞", s_prof_likes, ready);
    if (!ready && s_prof_state == 1) {
        gf_spinner(fb, 226, 158, (now / 80u) & 7u, p->accent, p->bg);
        gf_text_mid(fb, 20, 168, 180, 16, "正在加载资料…", RN_FONT_XS, p->muted);
    } else if (!ready && s_prof_state == 3) {
        gf_text_mid(fb, 20, 166, 200, 16, "资料加载失败 · 轻触顶部重试", RN_FONT_XS, p->accent);
    }
    static const char *labels[4] = { "我的主页 · 投稿", "我的收藏", "主题与外观", "退出登录" };
    for (int i = 0; i < 4; i++) {
        int y = 200 + i * 44;
        gf_rrect(fb, 12, y, 216, 38, 11, p->card, 1, p->border);
        gf_text_vmid(fb, 28, y, 170, 38, labels[i], RN_FONT_MD, i == 3 ? p->accent : p->ink);
        if (i < 3) {
            gf_line(fb, 212, y + 14, 217, y + 19, 2, p->muted);
            gf_line(fb, 217, y + 19, 212, y + 24, 2, p->muted);
        }
    }
    gf_text_mid(fb, 20, 392, 200, 18, "登录信息仅保存在这台 iPod 上", RN_FONT_XS, p->muted);
}

static void draw_theme_tile(uint32_t *fb, const bili_palette_t *t, int x, int y, int idx, int selected, int night)
{
    int w = 100, h = 96;
    const bili_palette_t *cur = pal();
    if (selected) {
        gf_rrect(fb, x, y, w, h, 12, cur->accent, 0, 0);
        gf_rrect(fb, x + 2, y + 2, w - 4, h - 4, 10, t->bg, 0, 0);
    } else {
        gf_rrect(fb, x, y, w, h, 12, t->bg, 1, t->border);
    }
    (void)night;
    /* mini card preview */
    gf_rrect(fb, x + 8, y + 8, w - 16, 38, 7, t->card, 1, t->border);
    gf_rrect(fb, x + 13, y + 13, 28, 28, 6, t->accent, 0, 0);
    gf_icon_play(fb, x + 28, y + 27, 6, t->accent_ink);
    gf_rounded_fill(fb, x + 47, y + 15, 34, 5, 2, t->ink);
    gf_rounded_fill(fb, x + 47, y + 25, 26, 4, 2, t->muted);
    gf_rounded_fill(fb, x + 47, y + 34, 18, 4, 2, t->accent);
    gf_text(fb, x + 10, y + 54, w - 20, t->name, RN_FONT_MD, t->ink, false);
    if (selected) {
        gf_circle(fb, x + w - 11, y + 11, 9, cur->accent);
        gf_icon_check(fb, x + w - 11, y + 11, cur->accent_ink);
    }
    (void)idx;
}

static void draw_themes(uint32_t *fb, uint32_t now)
{
    const bili_palette_t *p = pal();
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);
    if (p->skeuo_header) gf_vgrad(fb, 0, 0, RN_SCREEN_W, 48, p->header_top, p->header_bot);
    gf_icon_back(fb, 24, 24, p->header_ink);
    gf_text(fb, 48, 12, 170, "外观", RN_FONT_XL, p->header_ink, false);
    gf_text_mid(fb, 16, 54, 208, 20, "Folio 主题 · 四套配色、日夜随心", RN_FONT_XS, p->muted);

    for (int i = 0; i < 4; i++) {
        int tx = 16 + (i & 1) * 108;
        int ty = 86 + (i >> 1) * 108;
        draw_theme_tile(fb, &k_bili_palettes[i][s_night ? 1 : 0], tx, ty, i, s_theme == i, s_night);
    }
    gf_text(fb, 20, 302, 160, "外观模式", RN_FONT_MD, p->ink, false);
    /* segmented control */
    gf_rrect(fb, 20, 330, 200, 38, 11, p->card, 1, p->border);
    if (!s_night) gf_rrect(fb, 22, 332, 96, 34, 9, p->accent, 0, 0);
    if (s_night) gf_rrect(fb, 122, 332, 96, 34, 9, p->accent, 0, 0);
    gf_text_mid(fb, 22, 332, 96, 34, "日间", RN_FONT_MD, s_night ? p->ink : p->accent_ink);
    gf_text_mid(fb, 122, 332, 96, 34, "夜间", RN_FONT_MD, s_night ? p->accent_ink : p->ink);
    gf_text_mid(fb, 20, 380, 200, 20, "选择后立即生效，并自动保存", RN_FONT_XS, p->muted);
    if (s_night) gf_circle(fb, 214, 66, 5, p->accent);
}

static void draw_search_header(uint32_t *fb, const bili_palette_t *p, uint32_t now)
{
    gf_rect(fb, 0, 0, RN_SCREEN_W, 90, p->bg);
    if (p->skeuo_header) gf_vgrad(fb, 0, 0, RN_SCREEN_W, 48, p->header_top, p->header_bot);
    gf_icon_back(fb, 24, 24, p->header_ink);
    gf_text(fb, 48, 12, 170, "搜索", RN_FONT_XL, p->header_ink, false);
    gf_rrect(fb, 10, 52, 220, 36, 18, p->card, 1, s_search_editing ? p->accent : p->border);
    gf_icon_search(fb, 29, 70, s_search_editing ? p->accent : p->muted, p->card);
    if (!s_search_input[0]) {
        gf_text_vmid(fb, 43, 52, 152, 36, "搜索视频 / UP 主", RN_FONT_MD, p->muted);
    } else {
        char disp[72];
        gf_copy(disp, sizeof disp, s_search_input);
        if (s_search_editing && ((now / 450u) & 1u)) gf_append(disp, sizeof disp, "|");
        gf_text_vmid(fb, 43, 52, 152, 36, disp, RN_FONT_MD, p->ink);
    }
    if (s_search_input[0]) {
        gf_line(fb, 210, 64, 220, 76, 2, p->muted);
        gf_line(fb, 220, 64, 210, 76, 2, p->muted);
    }
    gf_rect(fb, 12, 88, RN_SCREEN_W - 24, 1, gf_mix(p->bg, p->border, 80));
}

static void draw_keyboard(uint32_t *fb, const bili_palette_t *p, uint32_t now)
{
    (void)now;
    static const char *rows[4] = { "1234567890", "qwertyuiop", "asdfghjkl,", "zxcvbnm" };
    gf_rect(fb, 0, 256, RN_SCREEN_W, RN_SCREEN_H - 256, p->bg);
    gf_rect(fb, 0, 254, RN_SCREEN_W, 1, gf_mix(p->bg, p->border, 85));
    for (int r = 0; r < 4; r++) {
        int len = (int)strlen(rows[r]);
        int ky = 260 + r * 34;
        for (int c = 0; c < len; c++) {
            int kx = 4 + c * 23;
            gf_rrect(fb, kx, ky, 22, 30, 6, p->card, 1, p->border);
            char lb[2] = { rows[r][c], 0 };
            gf_text_mid(fb, kx, ky, 22, 30, lb, RN_FONT_MD, p->ink);
        }
        if (r == 3) {
            gf_rrect(fb, 166, ky, 66, 30, 6, p->card, 1, p->border);
            gf_text_mid(fb, 166, ky, 66, 30, "退格", RN_FONT_XS, p->ink);
        }
    }
    int ky = 398;
    gf_rrect(fb, 4, ky, 80, 30, 6, p->card, 1, p->border);
    gf_text_mid(fb, 4, ky, 80, 30, "空格", RN_FONT_MD, p->ink);
    gf_rrect(fb, 86, ky, 52, 30, 6, p->card, 1, p->border);
    gf_text_mid(fb, 86, ky, 52, 30, "清空", RN_FONT_SM, p->ink);
    gf_rrect(fb, 140, ky, 94, 30, 6, p->accent, 0, 0);
    gf_text_mid(fb, 140, ky, 94, 30, "搜索", RN_FONT_SM, p->accent_ink);
}

static void draw_search(uint32_t *fb, uint32_t now)
{
    const bili_palette_t *p = pal();
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);
    if (s_search_editing) {
        if (s_ncands > 0) {
            /* 4x4 grid, 16 candidates per page.  The old UI could only show the
             * first five; shi alone has 38 entries (式 is #23), which made whole
             * words impossible to pick.  Paging exposes all of them. */
            int pages = (s_ncands + 15) / 16;
            int page = s_cand_off / 16;
            if (page >= pages) page = pages - 1;
            if (page < 0) page = 0;
            for (int row = 0; row < 4; row++) {
                for (int col = 0; col < 4; col++) {
                    int idx = page * 16 + row * 4 + col;
                    if (idx >= s_ncands) break;
                    int x = 8 + col * 58;
                    int y = 96 + row * 32;
                    gf_rrect(fb, x, y, 54, 28, 8, gf_mix(p->card, p->accent, 22), 1, p->border);
                    char fit[24];
                    rn_utf8_fit_ellipsis(s_cands[idx], RN_FONT_SM, false, 48, fit);
                    gf_text_mid(fb, x, y, 54, 28, fit, RN_FONT_SM, p->ink);
                }
            }
            if (pages > 1) {
                gf_rrect(fb, 8, 226, 68, 28, 8, p->card, 1, p->border);
                gf_text_mid(fb, 8, 226, 68, 28, "上页", RN_FONT_SM, p->ink);
                char pg[16]; pg[0] = 0;
                gf_append_u32(pg, sizeof pg, (uint32_t)(page + 1));
                gf_append(pg, sizeof pg, "/");
                gf_append_u32(pg, sizeof pg, (uint32_t)pages);
                gf_text_mid(fb, 80, 226, 84, 28, pg, RN_FONT_SM, p->muted);
                gf_rrect(fb, 164, 226, 68, 28, 8, p->card, 1, p->border);
                gf_text_mid(fb, 164, 226, 68, 28, "下页", RN_FONT_SM, p->ink);
            } else {
                gf_text_mid(fb, 12, 232, 216, 16, "点候选上屏 · 整词可输 fangshi", RN_FONT_XS, p->muted);
            }
        } else {
            int qy = 116;
            gf_text(fb, 16, qy, 120, "试试搜", RN_FONT_MD, p->ink, false);
            gf_text_right(fb, 140, qy, 84, 19, "点一下就能搜", RN_FONT_XS, p->muted);
            for (int i = 0; i < 8; i++) {
                int col = i % 4, row = i / 4;
                int x = 10 + col * 58;
                int y = qy + 26 + row * 38;
                gf_rrect(fb, x, y, 54, 30, 15, p->card, 1, p->border);
                gf_text_mid(fb, x, y, 54, 30, k_quick[i], RN_FONT_SM, p->ink);
            }
            gf_text_mid(fb, 16, qy + 102, 208, 18, "英文 / 拼音 / 中文都可以搜", RN_FONT_XS, p->muted);
            gf_text_mid(fb, 16, qy + 120, 208, 18, "拼音候选在输入框下方，点选上屏", RN_FONT_XS, p->muted);
        }
        draw_keyboard(fb, p, now);
    } else {
        draw_feed_list(fb, p, &s_feeds[FEED_SEARCH], now, "搜索");
    }
    draw_search_header(fb, p, now);
    if (!s_search_editing) draw_mini_player(fb, p, now);
}

/* ======================================================================== */
/* comment composer screen                                                  */
/* ======================================================================== */
static int cedit_wrap(const char *text, char out[COMMENT_EDIT_LINES][COMMENT_EDIT_LINE_CAP], int maxw)
{
    char ring[COMMENT_EDIT_LINES][COMMENT_EDIT_LINE_CAP];
    char cur[COMMENT_EDIT_LINE_CAP];
    cur[0] = 0;
    int curlen = 0, total = 0;
    const char *p = text;
    while (*p) {
        const unsigned char c = (unsigned char)*p;
        int nb = (c & 0x80) == 0 ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
        if (nb == 1 && (c == '\n' || c == '\r' || c == '\t')) nb = 1;
        char one[8];
        if (nb > 1) {
            for (int i = 0; i < nb; i++) one[i] = p[i] ? p[i] : 0;
            for (int i = 0; i < nb; i++) if (!one[i]) { one[i] = 0; nb = i; break; }
            one[nb] = 0;
            if (nb < 1) nb = 1;
        } else {
            one[0] = (c == '\n' || c == '\r' || c == '\t') ? ' ' : (char)c;
            one[1] = 0;
        }
        if (curlen + nb >= COMMENT_EDIT_LINE_CAP - 1) {
            if (curlen > 0) {
                gf_copy(ring[total % COMMENT_EDIT_LINES], COMMENT_EDIT_LINE_CAP, cur);
                total++;
                cur[0] = 0; curlen = 0;
            }
        }
        char tmp[COMMENT_EDIT_LINE_CAP];
        memcpy(tmp, cur, (size_t)curlen);
        memcpy(tmp + curlen, one, (size_t)nb);
        tmp[curlen + nb] = 0;
        int w = 0;
        rn_text_measure(tmp, RN_FONT_SM, false, &w, 0);
        if (w > maxw && curlen > 0) {
            while (curlen > 0 && cur[curlen - 1] == ' ') cur[--curlen] = 0;
            gf_copy(ring[total % COMMENT_EDIT_LINES], COMMENT_EDIT_LINE_CAP, cur);
            total++;
            cur[0] = 0; curlen = 0;
        }
        memcpy(cur + curlen, one, (size_t)nb);
        curlen += nb;
        cur[curlen] = 0;
        p += nb;
    }
    if (curlen > 0) {
        while (curlen > 0 && cur[curlen - 1] == ' ') cur[--curlen] = 0;
        if (curlen > 0) {
            gf_copy(ring[total % COMMENT_EDIT_LINES], COMMENT_EDIT_LINE_CAP, cur);
            total++;
        }
    }
    int n = total < COMMENT_EDIT_LINES ? total : COMMENT_EDIT_LINES;
    for (int i = 0; i < n; i++)
        gf_copy(out[i], COMMENT_EDIT_LINE_CAP, ring[(total - n + i) % COMMENT_EDIT_LINES]);
    return n;
}

static void draw_comment_edit(uint32_t *fb, uint32_t now)
{
    const bili_palette_t *p = pal();
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);
    if (p->skeuo_header) gf_vgrad(fb, 0, 0, RN_SCREEN_W, 48, p->header_top, p->header_bot);
    gf_icon_back(fb, 24, 24, p->header_ink);
    gf_text(fb, 48, 12, 150, s_cedit_reply_rpid[0] ? "回复评论" : "写评论", RN_FONT_XL, p->header_ink, false);

    /* input card: 54..204; candidate chips 208..236; hint 240; keyboard 254..432 */
    gf_rrect(fb, 10, 54, 220, 150, 12, p->card, 1, p->border);
    int text_top = 63, text_bottom = 198;
    if (s_cedit_reply_rpid[0]) {
        char who[64];
        who[0] = 0;
        gf_append(who, sizeof who, "回复 @");
        gf_append(who, sizeof who, s_cedit_reply_user[0] ? s_cedit_reply_user : "UP");
        char fit[64];
        rn_utf8_fit_ellipsis(who, RN_FONT_SM, false, 196, fit);
        gf_text(fb, 20, 60, 200, fit, RN_FONT_SM, p->accent, false);
        text_top = 80;
    }
    int has_input = s_cedit_text[0] != 0 || s_cedit_pinyin[0] != 0;
    if (!has_input) {
        gf_text(fb, 20, text_top + 2, 200, "写点什么…", RN_FONT_SM, p->muted, false);
    } else {
        s_cedit_display[0] = 0;
        gf_copy(s_cedit_display, sizeof s_cedit_display, s_cedit_text);
        gf_append(s_cedit_display, sizeof s_cedit_display, s_cedit_pinyin);
        if ((now / 450u) & 1u) gf_append(s_cedit_display, sizeof s_cedit_display, "|");
        char lines[COMMENT_EDIT_LINES][COMMENT_EDIT_LINE_CAP];
        int nl = cedit_wrap(s_cedit_display, lines, 198);
        int maxshow = s_cedit_reply_rpid[0] ? 6 : 7;
        if (maxshow < 1) maxshow = 1;
        int show = nl < maxshow ? nl : maxshow;
        for (int i = 0; i < show; i++) {
            int y = text_bottom - (show - i) * 18;
            gf_text(fb, 20, y, 200, lines[nl - show + i], RN_FONT_SM, p->ink, false);
        }
    }

    /* pinyin candidates */
    if (s_cedit_ncands > 0) {
        for (int i = 0; i < s_cedit_ncands; i++) {
            int x = 8 + i * 45;
            gf_rrect(fb, x, 207, 43, 28, 8, gf_mix(p->card, p->accent, 22), 1, p->border);
            char fit[20];
            rn_utf8_fit_ellipsis(s_cedit_cands[i], RN_FONT_SM, false, 38, fit);
            gf_text_mid(fb, x, 207, 43, 28, fit, RN_FONT_SM, p->ink);
        }
    }
    /* one status/hint line.  A real error takes priority over the typing hint. */
    const char *hint;
    uint32_t hint_ink = p->muted;
    if (s_cedit_err[0]) { hint = s_cedit_err; hint_ink = p->accent; }
    else if (s_cedit_sending) hint = "正在发送，请稍候…";
    else if (!wbi_ready()) hint = "正在准备发送环境…";
    else if (s_cedit_pinyin[0] && s_cedit_ncands == 0) hint = "无候选：按空格上屏字母";
    else if (s_cedit_pinyin[0]) hint = "点候选上屏，或按空格保留字母";
    else hint = "数字 / 英文 / 拼音点候选上屏";
    char hfit[96];
    rn_utf8_fit_ellipsis(hint, RN_FONT_XS, false, 216, hfit);
    gf_text_mid(fb, 12, 240, 216, 14, hfit, RN_FONT_XS, hint_ink);

    /* keyboard: 4 rows of 30px keys + a bottom action row */
    gf_rect(fb, 0, 256, RN_SCREEN_W, RN_SCREEN_H - 256, p->bg);
    gf_rect(fb, 0, 254, RN_SCREEN_W, 1, gf_mix(p->bg, p->border, 85));
    static const char *rows[4] = { "1234567890", "qwertyuiop", "asdfghjkl,", "zxcvbnm" };
    for (int r = 0; r < 4; r++) {
        int len = (int)strlen(rows[r]);
        int ky = 260 + r * 34;
        for (int c = 0; c < len; c++) {
            int kx = 4 + c * 23;
            gf_rrect(fb, kx, ky, 22, 30, 6, p->card, 1, p->border);
            char lb[2] = { rows[r][c], 0 };
            gf_text_mid(fb, kx, ky, 22, 30, lb, RN_FONT_MD, p->ink);
        }
        if (r == 3) {
            gf_rrect(fb, 166, ky, 66, 30, 6, p->card, 1, p->border);
            gf_text_mid(fb, 166, ky, 66, 30, "退格", RN_FONT_XS, p->ink);
        }
    }
    int ky = 398;
    gf_rrect(fb, 4, ky, 80, 30, 6, p->card, 1, p->border);
    gf_text_mid(fb, 4, ky, 80, 30, "空格", RN_FONT_MD, p->ink);
    gf_rrect(fb, 86, ky, 52, 30, 6, p->card, 1, p->border);
    gf_text_mid(fb, 86, ky, 52, 30, "清空", RN_FONT_SM, p->ink);
    int send_ready = !s_cedit_sending && wbi_ready();
    gf_rrect(fb, 140, ky, 94, 30, 6,
             send_ready ? p->accent : gf_mix(p->card, p->accent, 25), 0, 0);
    const char *send_lb = s_cedit_sending ? "发送中…" : (wbi_ready() ? "发送" : "准备中…");
    gf_text_mid(fb, 140, ky, 94, 30, send_lb, RN_FONT_SM, send_ready ? p->accent_ink : p->muted);
}

static void draw_comments(uint32_t *fb, uint32_t now)
{
    const bili_palette_t *p = pal();
    gf_rect(fb, 0, 0, RN_SCREEN_W, RN_SCREEN_H, p->bg);
    int top = 50;
    comments_clamp_scroll();

    if (s_comment_loading && s_ncomments == 0) {
        gf_spinner(fb, 120, 176, (now / 80u) & 7u, p->accent, p->bg);
        gf_text_mid(fb, 40, 196, 160, 24, "正在加载评论…", RN_FONT_MD, p->muted);
    } else if (s_comment_err[0] && s_ncomments == 0) {
        uint32_t soft = gf_mix(p->accent, p->bg, 82);
        gf_circle(fb, 120, 172, 34, soft);
        gf_icon_comment(fb, 120, 172, p->accent, soft);
        gf_text_mid(fb, 20, 222, 200, 24, s_comment_err, RN_FONT_MD, p->muted);
        gf_text_mid(fb, 20, 252, 200, 20, "轻触重试", RN_FONT_SM, p->accent);
    } else if (s_comment_loaded && s_ncomments == 0) {
        uint32_t soft = gf_mix(p->accent, p->bg, 82);
        gf_circle(fb, 120, 172, 34, soft);
        gf_icon_comment(fb, 120, 172, p->accent, soft);
        gf_text_mid(fb, 20, 222, 200, 24, "还没有评论", RN_FONT_LG, p->ink);
        gf_text_mid(fb, 20, 252, 200, 20, "等第一条精彩的评论出现吧", RN_FONT_SM, p->muted);
    } else {
        int y = top - s_comment_scroll;
        for (int i = 0; i < s_ncomments; i++) {
            int ch = comment_card_h(i);
            if (y + ch > top && y < RN_SCREEN_H) {
                gf_rrect(fb, 8, y, 224, ch, 11, p->card, 1, p->border);
                if (s_comments[i].av_state == 2) {
                    gf_blit_cover(fb, 14, y + 8, 32, 32, s_avatar_px[i], 16, 1);
                } else {
                    uint32_t soft = gf_mix(p->accent, p->card, 78);
                    gf_circle(fb, 30, y + 24, 16, soft);
                    char one[8]; one[0] = 0;
                    const char *un = s_comments[i].user;
                    if (un[0]) {
                        unsigned char u0 = (unsigned char)un[0];
                        int nb = (u0 & 0xE0) == 0xC0 ? 2 : ((u0 & 0xF0) == 0xE0 ? 3 : 4);
                        int q = 0;
                        for (; q < nb && un[q] && q < 4; q++) one[q] = un[q];
                        one[q] = 0;
                    }
                    if (one[0]) gf_text_mid(fb, 14, y + 8, 32, 32, one, RN_FONT_XS, p->accent_ink);
                    else gf_icon_person(fb, 30, y + 24, p->accent_ink);
                }
                {
                    int has_up = (s_comment_up_mid[0] && !strcmp(s_comments[i].mid, s_comment_up_mid));
                    int has_lv = (s_comments[i].level >= 0);
                    int reserve = (has_lv ? 27 : 0) + (has_up ? 27 : 0);
                    int nmax = 104 - reserve;
                    if (nmax < 24) nmax = 24;
                    char nm[48];
                    rn_utf8_fit_ellipsis(s_comments[i].user, RN_FONT_SM, false, nmax, nm);
                    int nw = 0;
                    rn_text_measure(nm, RN_FONT_SM, false, &nw, 0);
                    gf_text_vmid(fb, 52, y + 7, nw + 2, 17, nm, RN_FONT_SM, p->accent);
                    int bx = 52 + nw + 3;
                    if (has_lv) { bili_level_badge(fb, bx, y + 9, s_comments[i].level, 0); bx += 27; }
                    if (has_up) {
                        gf_rrect(fb, bx, y + 8, 24, 13, 4, p->accent, 0, 0);
                        gf_text_mid(fb, bx, y + 8, 24, 13, "UP", RN_FONT_XS, p->accent_ink);
                    }
                }
                char lb[32]; lb[0] = 0;
                gf_append(lb, sizeof lb, "赞 ");
                gf_append_u32(lb, sizeof lb, s_comments[i].likes);
                gf_text_right(fb, 164, y + 7, 58, 17, lb, RN_FONT_XS, p->muted);
                for (int l = 0; l < s_comments[i].nlines; l++)
                    gf_text(fb, 52, y + 29 + l * 17, 170, s_comments[i].lines[l], RN_FONT_SM, p->ink, false);
                {
                    int ry = y + 30 + s_comments[i].nlines * 17;
                    gf_rrect(fb, 184, ry, 40, 18, 9, gf_mix(p->card, p->accent, 16), 1, p->border);
                    gf_text_mid(fb, 184, ry, 40, 18, "回复", RN_FONT_XS, p->accent);
                }
            }
            y += ch + 8;
        }
        if (s_comment_total > (uint32_t)s_ncomments) {
            char fb2[64]; fb2[0] = 0;
            gf_append(fb2, sizeof fb2, "仅显示前 ");
            gf_append_u32(fb2, sizeof fb2, (uint32_t)s_ncomments);
            gf_append(fb2, sizeof fb2, " 条 · 共 ");
            gf_append_u32(fb2, sizeof fb2, s_comment_total);
            gf_append(fb2, sizeof fb2, " 条");
            gf_text_mid(fb, 16, y + 6, 208, 18, fb2, RN_FONT_XS, p->muted);
        }
        int total = comments_total_h();
        int view = RN_SCREEN_H - top;
        if (total > view + 4) {
            int thumb = (view * view) / total;
            if (thumb < 18) thumb = 18;
            int track = view - thumb;
            int ty = top + (track > 0 ? (s_comment_scroll * track) / (total - view) : 0);
            gf_rrect(fb, 234, ty + 6, 2, thumb - 6, 1, p->border, 0, 0);
        }
    }

    /* header on top of scrolling cards */
    gf_rect(fb, 0, 0, RN_SCREEN_W, 48, p->bg);
    if (p->skeuo_header) gf_vgrad(fb, 0, 0, RN_SCREEN_W, 48, p->header_top, p->header_bot);
    gf_icon_back(fb, 24, 24, p->header_ink);
    gf_text(fb, 48, 12, 52, "评论", RN_FONT_XL, p->header_ink, false);
    if (s_comment_loaded && s_ncomments > 0) {
        char cb[40]; cb[0] = 0;
        gf_append(cb, sizeof cb, "共 ");
        gf_append_u32(cb, sizeof cb, s_comment_total ? s_comment_total : (uint32_t)s_ncomments);
        gf_append(cb, sizeof cb, " 条");
        gf_text_right(fb, 92, 14, 66, 22, cb, RN_FONT_XS, p->muted);
    }
    gf_rrect(fb, 170, 10, 64, 28, 14, p->accent, 0, 0);
    gf_text_mid(fb, 170, 10, 64, 28, "写评论", RN_FONT_SM, p->accent_ink);
    gf_rect(fb, 0, 48, RN_SCREEN_W, 1, gf_mix(p->bg, p->border, 85));
    if (s_comment_notice[0] && (int32_t)(s_comment_notice_until - now) > 0) {
        gf_rrect_alpha(fb, 46, 402, 148, 24, 12, 0x000000, 50);
        gf_rrect(fb, 44, 400, 152, 24, 12, p->accent, 0, 0);
        gf_text_mid(fb, 44, 400, 152, 24, s_comment_notice, RN_FONT_XS, p->accent_ink);
    }
}

static void draw_current(uint32_t *fb, uint32_t now)
{
    switch (s_view) {
        case V_PLAYER: draw_player(fb, now); break;
        case V_LOGIN:  draw_login(fb, now); break;
        case V_THEMES: draw_themes(fb, now); break;
        case V_CHANNEL: draw_channel(fb, now); break;
        case V_SEARCH: draw_search(fb, now); break;
        case V_COMMENTS: draw_comments(fb, now); break;
        case V_COMMENT_EDIT: draw_comment_edit(fb, now); break;
        case V_USER:   draw_user(fb, now); break;
        default:       draw_home(fb, now); break;
    }
}

/* ======================================================================== */
/* input                                                                    */
/* ======================================================================== */
static void switch_tab(int t)
{
    if (t < 0 || t > 3 || s_tab == t) return;
    s_tab = t;
    int fi = tab_to_feed(t);
    if (fi >= 0) {
        s_feeds[fi].vel = 0;
        if (fi != FEED_FAV && !s_feeds[fi].loaded && !s_feeds[fi].loading && !s_feeds[fi].err)
            feed_start_load(fi, 0);
    }
    s_force_redraw = 1;
}

static void open_account(void)
{
    s_view = V_LOGIN;
    if (!s_logged_in) {
        if (s_qr_state != QR_WAIT && s_qr_state != QR_SCANNED && s_qr_state != QR_LOADING)
            login_start();
    } else {
        qr_forget();
        profile_open_self();    /* own card: level, fans, likes, banner, avatar */
        nav_start();            /* refresh coins / level */
    }
    s_force_redraw = 1;
}

static void leave_login(void)
{
    if (!s_logged_in) { qr_forget(); } else { login_cancel(); }
    s_view = V_HOME;
    s_force_redraw = 1;
}

static void open_channel(int cat)
{
    if (cat < 0 || cat >= 15) return;
    s_channel_cat = cat;
    feed_t *f = &s_feeds[FEED_CAT];
    memset(f, 0, sizeof *f);
    s_view = V_CHANNEL;
    s_force_redraw = 1;
    feed_start_load(FEED_CAT, 0);
}

static void handle_feed_tap(int x, int y)
{
    (void)x;
    int fi = active_feed();
    if (fi < 0) return;
    feed_t *f = &s_feeds[fi];
    if (f->count <= 0) {
        if (fi == FEED_FAV) {
            if (s_logged_in) {
                s_fav_err[0] = 0;
                s_fav_synced = 0;
                s_fav_retry_at = 0;
                fav_start_sync(hb_time_uptime_ms());
            } else {
                open_account();
            }
            return;
        }
        if (f->err || !s_net) {
            if (!s_net) { if (!net_try_connect()) return; }
            f->err = 0; f->errmsg[0] = 0; f->retry_at = 0;
            feed_start_load(fi, 0);
        }
        return;
    }
    int ry = y - LIST_TOP + f->scroll;
    int cell = CARD_H + CARD_GAP;
    int idx = ry / cell;
    int off = ry % cell;
    if (idx >= 0 && idx < f->count && off < CARD_H) {
        play_item(&f->items[idx], fi, idx, s_selftest_active ? 1 : 0);
        return;
    }
    if (ry >= f->count * cell - CARD_GAP) {
        if (f->has_more || f->err) {
            if (f->err) { f->err = 0; f->errmsg[0] = 0; }
            feed_start_load(fi, f->count > 0);
        }
    }
}

static void handle_search_tap(int x, int y, uint32_t now)
{
    if (y < 48 && x < 56) {
        s_search_editing = 0;
        s_view = s_search_return;
        s_force_redraw = 1;
        return;
    }
    if (y >= 50 && y < 90 && x >= 8 && x <= 232) {
        if (x >= 202 && s_search_input[0]) {
            s_search_input[0] = 0;
            search_input_changed();
            return;
        }
        if (!s_search_editing) {
            s_search_editing = 1;
            pinyin_refresh();
            s_force_redraw = 1;
        }
        return;
    }
    if (s_search_editing) {
        if (y >= 256) {
            int ch = search_key_hit(x, y);
            if (ch) search_key_press(ch);
            return;
        }
        if (s_ncands > 0) {
            int pages = (s_ncands + 15) / 16;
            if (y >= 96 && y < 220 && x >= 8 && x < 236) {
                int row = (y - 96) / 32;
                int ky = 96 + row * 32;
                int col = (x - 8) / 58;
                int kx = 8 + col * 58;
                if (row >= 0 && row < 4 && col >= 0 && col < 4 &&
                    y < ky + 28 && x < kx + 54) {
                    int ci = s_cand_off + row * 4 + col;
                    if (ci >= 0 && ci < s_ncands) {
                        int n = gf_str_len(s_search_input);
                        int start = n;
                        while (start > 0) {
                            char c = s_search_input[start - 1];
                            if (c >= 'a' && c <= 'z') start--;
                            else break;
                        }
                        int cl = gf_str_len(s_cands[ci]);
                        if (start + cl < (int)sizeof s_search_input) {
                            memcpy(s_search_input + start, s_cands[ci], (size_t)cl + 1);
                        }
                        search_input_changed();
                    }
                }
                return;
            }
            if (pages > 1 && y >= 226 && y <= 254) {
                if (x >= 8 && x <= 76) {
                    s_cand_off -= 16; if (s_cand_off < 0) s_cand_off = 0;
                    s_force_redraw = 1;
                } else if (x >= 164 && x <= 232) {
                    int maxoff = (pages - 1) * 16;
                    s_cand_off += 16; if (s_cand_off > maxoff) s_cand_off = maxoff;
                    s_force_redraw = 1;
                }
                return;
            }
            return;
        }
        int qy = s_ncands > 0 ? 136 : 116;
        for (int i = 0; i < 8; i++) {
            int col = i % 4, row = i / 4;
            int cx = 10 + col * 58, cy = qy + 26 + row * 38;
            if (x >= cx && x < cx + 54 && y >= cy && y < cy + 30) {
                gf_copy(s_search_input, sizeof s_search_input, k_quick[i]);
                s_ncands = 0;
                s_cand_off = 0;
                search_submit();
                return;
            }
        }
        return;
    }
    if (s_player.active && y >= RN_SCREEN_H - MINI_H) {
        s_return_view = V_SEARCH;
        s_view = V_PLAYER;
        s_force_redraw = 1;
        return;
    }
    if (y >= LIST_TOP) handle_feed_tap(x, y);
    (void)now;
}

static void comment_edit_tap(int x, int y, uint32_t now)
{
    if (y < 48 && x < 56) { comment_edit_close(); return; }
    if (s_cedit_sending) return;
    if (s_cedit_ncands > 0 && y >= 206 && y <= 236 && x >= 8 && x <= 232) {
        int ci = (x - 8) / 45;
        if (ci >= 0 && ci < s_cedit_ncands) comment_edit_candidate(ci);
        return;
    }
    if (y >= 260 && y < 394) {
        int row = (y - 260) / 34;
        int ky = 260 + row * 34;
        if (row < 0 || row >= 4 || y >= ky + 30) return;
        if (row == 3) {
            if (x >= 166 && x <= 232) { comment_edit_key(0x08, now); return; }
        }
        static const char *rows[4] = { "1234567890", "qwertyuiop", "asdfghjkl,", "zxcvbnm" };
        int len = (int)strlen(rows[row]);
        for (int c = 0; c < len; c++) {
            int kx = 4 + c * 23;
            if (x >= kx && x < kx + 23) { comment_edit_key((unsigned char)rows[row][c], now); return; }
        }
        return;
    }
    if (y >= 397 && y <= 429) {
        if (x >= 4 && x <= 84) comment_edit_key(' ', now);
        else if (x >= 86 && x <= 138) comment_edit_key(0x01, now);
        else if (x >= 140 && x <= 234) {
            if (!wbi_ready()) {
                wbi_prepare();
                cedit_error("正在准备发送环境，请稍候再试");
            } else {
                comment_edit_submit(now);
            }
        }
    }
}

static void handle_tap(int x, int y, uint32_t now)
{
    if (!s_rn_txt.ok) return;
    switch (s_view) {
        case V_HOME: {
            if (y < 46 && x >= 132 && x <= 166) { open_search(); return; }
            if (y < 46 && x >= 168 && x <= 202) { open_account(); return; }
            if (y < 46 && x >= 204 && x <= 238) { s_themes_return = V_HOME; s_view = V_THEMES; s_force_redraw = 1; return; }
            if (y >= 46 && y < 90) {
                int t = (x < 60) ? 0 : (x < 118 ? 1 : (x < 176 ? 2 : 3));
                switch_tab(t);
                return;
            }
            if (s_player.active && y >= RN_SCREEN_H - MINI_H) { s_return_view = V_HOME; s_view = V_PLAYER; s_force_redraw = 1; return; }
            if (s_tab == 2) {
                for (int i = 0; i < 15; i++) {
                    int tx = 8 + (i % 3) * 76;
                    int ty = 98 + (i / 3) * 58;
                    if (x >= tx && x < tx + 72 && y >= ty && y < ty + 52) { open_channel(i); return; }
                }
                return;
            }
            if (y >= LIST_TOP) handle_feed_tap(x, y);
            break;
        }
        case V_CHANNEL: {
            if (y < 48 && x < 56) { s_view = V_HOME; s_force_redraw = 1; return; }
            if (y < 48 && x >= 196) { open_search(); return; }
            if (s_player.active && y >= RN_SCREEN_H - MINI_H) { s_return_view = V_CHANNEL; s_view = V_PLAYER; s_force_redraw = 1; return; }
            if (y >= LIST_TOP) handle_feed_tap(x, y);
            break;
        }
        case V_PLAYER: {
            if (y < 48 && x < 56) { s_view = s_return_view; s_force_redraw = 1; return; }
            if (y < 46 && x >= 204 && x <= 236) { comments_start(); return; }
            if (y >= 262 && y <= 292) {
                if (x >= 150 && x <= 180) { player_toggle_like(); return; }
                if (x > 180 && x <= 208) { player_toggle_coin(now); return; }
                if (x > 208 && x <= 236) { fav_toggle_current(); return; }
            }
            if (y >= 294 && y <= 313 && x >= 14 && x <= 190) {
                if (s_player.item.owner_mid[0]) open_user(s_player.item.owner_mid, 0, V_PLAYER);
                return;
            }
            if (y >= 348 && y <= 426) {
                if (x >= 24 && x <= 86) { player_next_prev(-1); return; }
                if (x >= 88 && x <= 152) { player_toggle(); return; }
                if (x >= 154 && x <= 216) { player_next_prev(1); return; }
            }
            break;
        }
        case V_COMMENT_EDIT: {
            comment_edit_tap(x, y, now);
            break;
        }
        case V_SEARCH: {
            handle_search_tap(x, y, now);
            break;
        }
        case V_LOGIN: {
            if (y < 48 && x < 56) { leave_login(); return; }
            if (s_logged_in) {
                if (y >= 48 && y <= 130) {          /* avatar / name: retry if failed */
                    if (s_prof_state == 3) profile_retry();
                    else if (s_prof_state == 0) profile_open_self();
                    return;
                }
                if (y >= 200 && y < 376) {
                    int i = (y - 200) / 44;
                    int off = (y - 200) % 44;
                    if (i >= 0 && i < 4 && off < 38) {
                        if (i == 0) { open_user(s_uid, 1, V_LOGIN); return; }
                        if (i == 1) {
                            s_view = V_HOME; s_tab = 3;
                            if (s_logged_in && !s_fav_synced) { s_fav_retry_at = 0; fav_start_sync(hb_time_uptime_ms()); }
                            s_force_redraw = 1; return;
                        }
                        if (i == 2) { s_themes_return = V_LOGIN; s_view = V_THEMES; s_force_redraw = 1; return; }
                        if (i == 3) { logout(); return; }
                    }
                    return;
                }
            } else {
                if (y >= 350 && y <= 406 && x >= 44 && x <= 196) { login_start(); return; }
            }
            break;
        }
        case V_THEMES: {
            if (y < 48 && x < 56) { s_view = s_themes_return; s_force_redraw = 1; return; }
            for (int i = 0; i < 4; i++) {
                int tx = 16 + (i & 1) * 108;
                int ty = 86 + (i >> 1) * 108;
                if (x >= tx && x < tx + 100 && y >= ty && y < ty + 96) {
                    s_theme = i;
                    prefs_save();
                    s_force_redraw = 1;
                    return;
                }
            }
            if (y >= 326 && y <= 372) {
                if (x >= 20 && x < 120) { s_night = 0; prefs_save(); s_force_redraw = 1; return; }
                if (x >= 120 && x <= 220) { s_night = 1; prefs_save(); s_force_redraw = 1; return; }
            }
            break;
        }
        default: break;
    }
    (void)now;
}

static void home_scroll_tick(uint32_t now)
{
    (void)now;
    if (s_prev_down) return;
    int fi = active_feed();
    if (fi < 0) return;
    feed_t *f = &s_feeds[fi];
    if (f->vel != 0) {
        f->scroll += f->vel;
        f->vel = (f->vel * 7) / 8;
        if (gf_abs(f->vel) < 1) f->vel = 0;
        feed_clamp_scroll(f);
        s_force_redraw = 1;
    }
}

static uint32_t seek_x_to_ms(int x)
{
    uint32_t dur = s_player.item.duration * 1000u;
    int barw = RN_SCREEN_W - 36;
    int rel = x - 18;
    if (rel < 0) rel = 0;
    if (rel > barw) rel = barw;
    return (uint32_t)(((uint64_t)dur * (uint64_t)(uint32_t)rel) / (uint64_t)barw);
}

static void handle_pointer(int x, int y, int down, uint32_t now)
{
    if (s_view == V_PLAYER && s_prev_down && s_drag_mode == 2 && s_seek_dragging) {
        if (down) {
            s_seek_preview_ms = seek_x_to_ms(x);
        } else {
            s_seek_dragging = 0;
            s_drag_mode = 0;
            player_seek_to(s_seek_preview_ms, now);
        }
        s_prev_down = down;
        s_force_redraw = 1;
        return;
    }
    if (s_view == V_PLAYER && down && !s_prev_down && y >= 314 && y <= 350 &&
        x >= 8 && x <= 234 && s_sidx_ok && s_player.item.duration > 0 &&
        s_player.state != PS_PLAYURL && s_player.state != PS_ERROR && s_player.state != PS_IDLE) {
        s_press_x = x; s_press_y = y; s_moved = 0; s_drag_mode = 2; s_seek_dragging = 1;
        s_seek_preview_ms = seek_x_to_ms(x);
        s_force_redraw = 1;
        s_prev_down = down;
        return;
    }
    if (s_view == V_COMMENT_EDIT) {
        if (down && !s_prev_down) {
            s_press_x = x; s_press_y = y; s_moved = 0; s_drag_mode = 0;
            s_force_redraw = 1;
        } else if (down && s_prev_down) {
            int dx = x - s_press_x, dy = y - s_press_y;
            int d = gf_abs(dx) > gf_abs(dy) ? gf_abs(dx) : gf_abs(dy);
            if (d > s_moved) s_moved = d;
        } else if (!down && s_prev_down) {
            if (s_moved <= 10) handle_tap(s_press_x, s_press_y, now);
            s_force_redraw = 1;
        }
        s_prev_down = down;
        return;
    }
    if (s_view == V_COMMENTS) {
        if (down && !s_prev_down) {
            s_press_x = x; s_press_y = y; s_moved = 0; s_drag_mode = 0; s_last_y = y;
            s_force_redraw = 1;
        } else if (down && s_prev_down) {
            int dy = y - s_press_y;
            int ady = gf_abs(dy);
            if (ady > s_moved) s_moved = ady;
            if (s_moved > 8) {
                s_comment_scroll -= (y - s_last_y);
                comments_clamp_scroll();
                s_drag_mode = 1;
                s_force_redraw = 1;
            }
            s_last_y = y;
        } else if (!down && s_prev_down) {
            if (s_moved <= 10 && !s_drag_mode) {
                if (s_press_y < 48 && s_press_x < 56) close_comments();
                else if (s_press_y < 44 && s_press_x >= 162) comment_edit_open(NULL);
                else if (s_comment_err[0]) comments_start();
                else {
                    int ci = comment_index_at(s_press_y);
                    if (ci >= 0 && s_comments[ci].mid[0]) {
                        int cy = 50 - s_comment_scroll;
                        for (int k = 0; k < ci; k++) cy += comment_card_h(k) + 8;
                        int ax = s_press_x, ay = s_press_y;
                        int ry = cy + 30 + s_comments[ci].nlines * 17;
                        if (ax >= 178 && ax <= 228 && ay >= ry - 3 && ay <= ry + 22)
                            comment_edit_open(&s_comments[ci]);
                        else if ((ax >= 12 && ax <= 48 && ay >= cy + 6 && ay <= cy + 42) ||
                                 (ax >= 50 && ax <= 158 && ay >= cy + 5 && ay <= cy + 25))
                            open_user(s_comments[ci].mid, 0, V_COMMENTS);
                    }
                }
            }
            s_drag_mode = 0;
            s_force_redraw = 1;
        }
        s_prev_down = down;
        return;
    }
    if (s_view == V_USER) {
        int bottom = user_list_bottom();
        if (down && !s_prev_down) {
            s_press_x = x; s_press_y = y; s_moved = 0; s_drag_mode = 0; s_last_y = y;
            s_force_redraw = 1;
        } else if (down && s_prev_down) {
            int dy = y - s_press_y, ady = gf_abs(dy);
            if (ady > s_moved) s_moved = ady;
            if (s_moved > 8 && s_press_y >= USER_LIST_TOP && s_press_y < bottom) {
                s_upl_scroll -= (y - s_last_y);
                upl_clamp_scroll();
                s_drag_mode = 1;
                s_force_redraw = 1;
            }
            s_last_y = y;
        } else if (!down && s_prev_down) {
            if (s_moved <= 10 && !s_drag_mode) {
                if (s_press_y < 48 && s_press_x < 56) { s_view = s_user_return_view; s_force_redraw = 1; }
                else if (s_prof_state == 3) { profile_retry(); }
                else if (s_prof_state == 2) {
                    if (s_player.active && s_press_y >= bottom) { s_return_view = V_USER; s_view = V_PLAYER; s_force_redraw = 1; }
                    else if (s_press_y >= USER_BTN_Y && s_press_y <= USER_BTN_Y + 34) {
                        if (s_prof_self) {
                            if (s_press_x <= 118) {
                                s_view = V_HOME; s_tab = 3;
                                if (s_logged_in && !s_fav_synced) { s_fav_retry_at = 0; fav_start_sync(hb_time_uptime_ms()); }
                            } else {
                                s_themes_return = V_USER;
                                s_view = V_THEMES;
                            }
                            s_force_redraw = 1;
                        } else {
                            profile_follow_toggle();
                        }
                    } else if (s_press_y >= USER_LIST_TOP && s_press_y < bottom) {
                        if (s_upl_state == 3 && s_nuploads == 0) { s_upl_retry = 1; s_upl_state = 0; s_force_redraw = 1; }
                        else if (s_upl_state == 2) {
                            int idx = (s_press_y - USER_LIST_TOP + s_upl_scroll) / UPL_ROW_H;
                            if (idx >= 0 && idx < s_nuploads) play_upload(idx, 0);
                        }
                    }
                }
            }
            s_drag_mode = 0;
            s_force_redraw = 1;
        }
        s_prev_down = down;
        return;
    }
    if (down && !s_prev_down) {
        s_press_x = x; s_press_y = y; s_moved = 0; s_drag_mode = 0;
        s_last_x = x; s_last_y = y; s_last_move_ms = now; s_move_vel = 0;
        int fi = active_feed();
        if (fi >= 0) s_feeds[fi].vel = 0;
        s_force_redraw = 1;
    } else if (down && s_prev_down) {
        int dx = x - s_press_x, dy = y - s_press_y;
        int adx = gf_abs(dx), ady = gf_abs(dy);
        int md = adx > ady ? adx : ady;
        if (md > s_moved) s_moved = md;
        int fi = active_feed();
        if (fi >= 0 && s_moved > 8 && s_press_y >= LIST_TOP) {
            int bottom = home_list_bottom();
            if (s_press_y < bottom) {
                feed_t *f = &s_feeds[fi];
                if (f->count > 0) {
                    int d = y - s_last_y;
                    f->scroll -= d;
                    feed_clamp_scroll(f);
                    if (gf_abs(d) > 0) s_move_vel = -d;
                    s_drag_mode = 1;
                    s_force_redraw = 1;
                }
            }
        }
        s_last_x = x; s_last_y = y; s_last_move_ms = now;
    } else if (!down && s_prev_down) {
        if (s_moved <= 10 && !s_drag_mode) {
            handle_tap(s_press_x, s_press_y, now);
        } else if (s_drag_mode) {
            int fi = active_feed();
            if (fi >= 0) {
                feed_t *f = &s_feeds[fi];
                if (now - s_last_move_ms < 100u && gf_abs(s_move_vel) > 5)
                    f->vel = gf_clamp(s_move_vel, -34, 34);
                else f->vel = 0;
            }
        }
        s_drag_mode = 0;
        s_force_redraw = 1;
    }
    s_prev_down = down;
}

/* ======================================================================== */
/* in-app self-test (one-shot, only when /Data/BiliMusic/.selftest exists)  */
/* ======================================================================== */
/* Reset the OS idle clock like a physical touch so the screen does not auto-dim
 * during a scripted self-test (scripted input never reaches the touch driver).
 * Same OS singleton calls as hb_wake_lock(), but that helper is tied to LVGL
 * timers and this is a RAW_SURFACE app. */
static uint32_t s_wake_poke_ms;
static void self_test_wake_poke(void)
{
    typedef void *(*gi_t)(void);
    typedef void  (*se_t)(void *, int);
    void *m = ((gi_t)(0x0842ae80u | 1u))();
    if (m) ((se_t)(0x084069d8u | 1u))(m, 4);   /* kEvent touch-activity */
}

typedef struct {
    int step;
    int tap_phase;
    int tap_x, tap_y;
    uint32_t t0;
    uint32_t start_ms;
    uint32_t wait_until;
    int wait_kind;
    int fails;
    int started;
    int shot_pending;
    char shot_name[24];
    int drag_phase;
    int drag_i, drag_steps;
    int drag_x1, drag_y1, drag_x2, drag_y2;
    int like_initial;
    uint32_t seek_target;
    int fav_added;
    int tail_mode;       /* short focused run (.selftest2) */
    int last_logged_step;
    int follow_initial;
    int follow_toggled;
} selftest_t;
static selftest_t s_test;

enum {
    TS_WAIT_FEED = 1, TS_WAIT_PLAYER, TS_WAIT_PAUSE, TS_WAIT_RESUME,
    TS_WAIT_NEXT, TS_WAIT_QR, TS_WAIT_MS, TS_WAIT_FAV, TS_WAIT_LIKE,
    TS_WAIT_DEAL, TS_WAIT_COMMENTS, TS_WAIT_SEEK, TS_WAIT_FOLLOW, TS_WAIT_PROFILE
};

static void test_shot(const char *name)
{
    diag_begin("SHOT"); diag_ks("name", name); diag_kv("view", (uint32_t)s_view); diag_kv("state", (uint32_t)s_player.state); diag_end();
    /* The resident presents the framebuffer after hb_raw_frame returns, so
     * capture at the start of the next frame, once the shot is on the LCD. */
    s_test.shot_pending = 1;
    gf_copy(s_test.shot_name, sizeof s_test.shot_name, name);
}

static void selftest_tap(int x, int y)
{
    s_test.tap_x = x; s_test.tap_y = y; s_test.tap_phase = 1;
}

static void selftest_drag(int x1, int y1, int x2, int y2, int steps)
{
    s_test.drag_x1 = x1; s_test.drag_y1 = y1;
    s_test.drag_x2 = x2; s_test.drag_y2 = y2;
    s_test.drag_steps = steps > 0 ? steps : 6;
    s_test.drag_i = 0;
    s_test.drag_phase = 1;
}

static int selftest_feed_ready(int kind)
{
    feed_t *f = &s_feeds[kind];
    if (!f->loaded || f->count <= 0) return 0;
    int need = f->count < 2 ? f->count : 2;
    for (int i = 0; i < need; i++) {
        bitem_t *it = &f->items[i];
        if (slot_find(it->bvid) >= 0) continue;
        if (cover_is_failed(it->bvid)) continue;
        return 0;
    }
    return 1;
}

static int selftest_avatars_ready(void)
{
    int n = 0;
    for (int i = 0; i < s_ncomments; i++) if (s_comments[i].av_state == 2) n++;
    return n;
}

static void selftest_tick(uint32_t now, int *x, int *y, int *down)
{
    if (!s_selftest_active || s_test.step < 0) return;
    {
        uint32_t limit = s_test.tail_mode ? 240000u : 360000u;
        int last = s_test.tail_mode ? 42 : 74;
        if (s_test.started && s_test.start_ms && now - s_test.start_ms > limit && s_test.step < last) {
            diag_begin("SELFTEST_TIMEOUT"); diag_kv("step", (uint32_t)s_test.step); diag_kv("fails", (uint32_t)s_test.fails);
            diag_kv("tail", (uint32_t)s_test.tail_mode); diag_end();
            hb_fs_remove(TEST_MARKER);
            hb_fs_remove(TEST2_MARKER);
            board_watchdog_reset();
        }
    }
    /* The self-test owns the touchscreen while it runs: real touches must not
     * interfere with the scripted taps/drags. */
    *x = 0; *y = 0; *down = 0;
    if (s_test.drag_phase == 1) {
        int steps = s_test.drag_steps > 0 ? s_test.drag_steps : 6;
        int i = s_test.drag_i;
        if (i <= steps) {
            *x = s_test.drag_x1 + (s_test.drag_x2 - s_test.drag_x1) * i / steps;
            *y = s_test.drag_y1 + (s_test.drag_y2 - s_test.drag_y1) * i / steps;
            *down = 1;
            s_test.drag_i++;
        } else {
            *x = s_test.drag_x2; *y = s_test.drag_y2; *down = 0;
            s_test.drag_phase = 0;
            s_test.wait_until = now + 250;
        }
        return;
    }
    if (s_test.tap_phase == 1) {
        *x = s_test.tap_x; *y = s_test.tap_y; *down = 1;
        s_test.tap_phase = 2;
        return;
    }
    if (s_test.tap_phase == 2) {
        *x = s_test.tap_x; *y = s_test.tap_y; *down = 0;
        s_test.tap_phase = 0;
        s_test.wait_until = now + 160;
        return;
    }
    if (now < s_test.wait_until) return;

    if (s_test.step != s_test.last_logged_step) {
        s_test.last_logged_step = s_test.step;
        diag_begin(s_test.tail_mode ? "T2_STEP" : "STEP"); diag_kv("step", (uint32_t)s_test.step);
        diag_kv("view", (uint32_t)s_view); diag_end();
    }

    if (s_test.tail_mode) {
        switch (s_test.step) {
            case 0:
                if (s_test.wait_kind == TS_WAIT_FEED) {
                    if (selftest_feed_ready(FEED_REC) || now - s_test.t0 > 30000u) {
                        if (!selftest_feed_ready(FEED_REC)) { s_test.fails++; diag1("T2_FAIL", "step", 0); }
                        draw_current(rn_fb(), now);
                        test_shot("t01_home");
                        s_test.step = 1; s_test.wait_until = now + 550u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_FEED; s_test.t0 = now;
                break;
            case 1:
                selftest_tap(150, 25);          /* search */
                s_test.step = 2; s_test.wait_until = now + 480u;
                break;
            case 2:
                selftest_tap(37, 157);          /* quick chip: ASMR */
                s_test.step = 3; s_test.wait_kind = 0;
                break;
            case 3:
                if (s_test.wait_kind == TS_WAIT_FEED) {
                    if (selftest_feed_ready(FEED_SEARCH) || now - s_test.t0 > 30000u) {
                        if (!selftest_feed_ready(FEED_SEARCH)) { s_test.fails++; diag1("T2_FAIL", "step", 3); }
                        draw_current(rn_fb(), now);
                        test_shot("t02_search_results");
                        s_test.step = 4; s_test.wait_until = now + 550u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_FEED; s_test.t0 = now;
                break;
            case 4:
                selftest_tap(26, 24);           /* back from search results -> home */
                s_test.step = 5; s_test.wait_until = now + 650u;
                break;
            case 5:
                if (s_view != V_HOME) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 5); diag_kv("view", (uint32_t)s_view); diag_end(); }
                diag1("T2_SEARCH_BACK", "view", (uint32_t)s_view);
                draw_current(rn_fb(), now);
                test_shot("t03_home_after_search_back");
                s_test.step = 6; s_test.wait_until = now + 500u;
                break;
            case 6:
                selftest_tap(148, 68);          /* 分区 */
                s_test.step = 7; s_test.wait_until = now + 500u;
                break;
            case 7:
                selftest_tap(196, 124);         /* ASMR tile */
                s_test.step = 8; s_test.wait_kind = 0;
                break;
            case 8:
                if (s_test.wait_kind == TS_WAIT_FEED) {
                    if (selftest_feed_ready(FEED_CAT) || now - s_test.t0 > 35000u) {
                        if (!selftest_feed_ready(FEED_CAT) || s_view != V_CHANNEL) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 8); diag_kv("view", (uint32_t)s_view); diag_end(); }
                        diag_begin("T2_ASMR_CHANNEL"); diag_kv("cat", (uint32_t)s_channel_cat); diag_kv("count", (uint32_t)s_feeds[FEED_CAT].count); diag_end();
                        draw_current(rn_fb(), now);
                        test_shot("t04_asmr_channel");
                        s_test.step = 9; s_test.wait_until = now + 600u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_FEED; s_test.t0 = now;
                break;
            case 9:
                selftest_tap(120, 220);         /* first ASMR item */
                s_test.step = 10; s_test.wait_kind = 0;
                break;
            case 10:
                if (s_test.wait_kind == TS_WAIT_PLAYER) {
                    uint32_t el = player_elapsed_ms();
                    if ((s_player.state == PS_PLAYING && el >= 1000u && (s_player_cover_ok || s_player_cover_bad)) || now - s_test.t0 > 50000u) {
                        if (s_player.state != PS_PLAYING) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 10); diag_kv("pstate", (uint32_t)s_player.state); diag_end(); }
                        diag_begin("T2_PLAY"); diag_ks("bvid", s_player.item.bvid); diag_kv("dur", s_player.item.duration);
                        diag_kv("segs", (uint32_t)s_seg_count); diag_kv("elapsed", el); diag_end();
                        draw_current(rn_fb(), now);
                        test_shot("t05_asmr_player");
                        s_test.step = 11; s_test.wait_until = now + 650u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_PLAYER; s_test.t0 = now;
                break;
            case 11:
                s_test.seek_target = seek_x_to_ms(150);
                diag1("T2_SEEK_START", "target_ms", s_test.seek_target);
                selftest_drag(60, 330, 150, 330, 9);
                s_test.step = 12; s_test.wait_kind = 0; s_test.t0 = now;
                break;
            case 12:
                if (s_test.wait_kind == TS_WAIT_SEEK) {
                    int ok = (s_player.state == PS_PLAYING && s_player.base_ms > 0 &&
                              s_player.base_ms <= s_test.seek_target + 500u &&
                              s_player.base_ms + 12000u >= s_test.seek_target);
                    if (ok || now - s_test.t0 > 30000u) {
                        if (!ok) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 12); diag_kv("pstate", (uint32_t)s_player.state); diag_kv("base", s_player.base_ms); diag_kv("target", s_test.seek_target); diag_end(); }
                        diag_begin("T2_SEEK_DONE"); diag_kv("target_ms", s_test.seek_target); diag_kv("base_ms", s_player.base_ms);
                        diag_kv("elapsed_ms", player_elapsed_ms()); diag_kv("dur", s_player.item.duration); diag_kv("segs", (uint32_t)s_seg_count); diag_end();
                        draw_current(rn_fb(), now);
                        test_shot("t06_asmr_seeked");
                        s_test.step = 13; s_test.wait_until = now + 650u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_SEEK; s_test.t0 = now;
                break;
            case 13:
                selftest_tap(80, 303);          /* UP name -> uploader's profile */
                s_test.step = 14; s_test.wait_kind = 0; s_test.t0 = 0;
                break;
            case 14:
                if (s_test.wait_kind == TS_WAIT_PROFILE) {
                    if ((s_view == V_USER && s_prof_state == 2 && s_upl_state == 2) || now - s_test.t0 > 20000u) {
                        if (s_view != V_USER || s_prof_state != 2) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 14); diag_kv("view", (uint32_t)s_view); diag_kv("pstate", (uint32_t)s_prof_state); diag_end(); }
                        else if (s_upl_state != 2) { s_test.fails++; diag1("T2_FAIL", "step", 14); }
                        diag_begin("T2_UP_PROFILE"); diag_ks("mid", s_prof_mid); diag_kv("level", (uint32_t)(s_prof_level < 0 ? 0 : s_prof_level));
                        diag_kv("fans", (uint32_t)s_prof_fans); diag_kv("arch", (uint32_t)s_prof_archives); diag_kv("uploads", (uint32_t)s_nuploads);
                        diag_kv("following", (uint32_t)s_prof_following); diag_kv("upl_state", (uint32_t)s_upl_state); diag_end();
                        draw_current(rn_fb(), now);
                        test_shot("t07_up_profile");
                        s_test.step = 15; s_test.wait_until = now + 800u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_PROFILE; s_test.t0 = now;
                break;
            case 15:
                s_test.follow_initial = s_prof_following;
                s_test.follow_toggled = 0;
                if (!s_prof_following) {
                    selftest_tap(120, 200);     /* follow button */
                    s_test.step = 16; s_test.wait_kind = 0; s_test.t0 = now;
                } else {
                    draw_current(rn_fb(), now);
                    test_shot("t08_up_followed");
                    s_test.step = 17; s_test.wait_until = now + 700u;
                }
                break;
            case 16:
                if (s_test.wait_kind == TS_WAIT_FOLLOW) {
                    if ((s_prof_follow_req == 0 && s_prof_following == 1) || now - s_test.t0 > 12000u) {
                        if (s_prof_following != 1) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 16); diag_kv("following", (uint32_t)s_prof_following); diag_end(); }
                        else s_test.follow_toggled = 1;
                        diag_begin("T2_FOLLOW"); diag_kv("following", (uint32_t)s_prof_following); diag_end();
                        draw_current(rn_fb(), now);
                        test_shot("t08_up_followed");
                        s_test.step = 17; s_test.wait_until = now + 900u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_FOLLOW; s_test.t0 = now;
                break;
            case 17:
                if (s_test.follow_toggled) {
                    selftest_tap(120, 200);     /* unfollow: restore */
                    s_test.step = 18; s_test.wait_kind = 0; s_test.t0 = now;
                } else {
                    s_test.step = 19; s_test.wait_until = now + 300u;
                }
                break;
            case 18:
                if (s_test.wait_kind == TS_WAIT_FOLLOW) {
                    if ((s_prof_follow_req == 0 && s_prof_following == s_test.follow_initial) || now - s_test.t0 > 12000u) {
                        if (s_prof_following != s_test.follow_initial) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 18); diag_kv("following", (uint32_t)s_prof_following); diag_end(); }
                        diag1("T2_FOLLOW_RESTORED", "following", (uint32_t)s_prof_following);
                        s_test.step = 19; s_test.wait_until = now + 500u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_FOLLOW; s_test.t0 = now;
                break;
            case 19:
                selftest_tap(26, 24);           /* back to player */
                s_test.step = 20; s_test.wait_until = now + 700u;
                break;
            case 20:
                if (s_view != V_PLAYER) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 20); diag_kv("view", (uint32_t)s_view); diag_end(); }
                selftest_tap(182, 24);          /* comments */
                s_test.step = 21; s_test.wait_kind = 0; s_test.t0 = 0;
                break;
            case 21:
                if (s_test.wait_kind == TS_WAIT_COMMENTS) {
                    if ((s_comment_loaded && !s_comment_loading && (selftest_avatars_ready() >= 6 || now - s_test.t0 >= 9000u)) || now - s_test.t0 > 25000u) {
                        if (s_comment_err[0]) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 21); diag_ks("err", s_comment_err); diag_end(); }
                        diag_begin("T2_COMMENTS"); diag_kv("count", (uint32_t)s_ncomments); diag_kv("avatars", (uint32_t)selftest_avatars_ready());
                        diag_kv("up_mid_len", (uint32_t)gf_str_len(s_comment_up_mid)); diag_end();
                        draw_current(rn_fb(), now);
                        test_shot("t09_comments");
                        s_test.step = 22; s_test.wait_until = now + 700u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_COMMENTS; s_test.t0 = now;
                break;
            case 22:
                selftest_tap(30, 74);           /* first commenter's avatar -> profile */
                s_test.step = 23; s_test.wait_kind = 0; s_test.t0 = 0;
                break;
            case 23:
                if (s_test.wait_kind == TS_WAIT_PROFILE) {
                    if ((s_view == V_USER && s_prof_state == 2) || now - s_test.t0 > 15000u) {
                        if (s_view != V_USER || s_prof_state != 2) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 23); diag_kv("view", (uint32_t)s_view); diag_kv("pstate", (uint32_t)s_prof_state); diag_end(); }
                        diag_begin("T2_COMMENTER_PROFILE"); diag_ks("mid", s_prof_mid); diag_kv("level", (uint32_t)(s_prof_level < 0 ? 0 : s_prof_level));
                        diag_kv("fans", (uint32_t)s_prof_fans); diag_end();
                        draw_current(rn_fb(), now);
                        test_shot("t10_commenter_profile");
                        s_test.step = 24; s_test.wait_until = now + 700u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_PROFILE; s_test.t0 = now;
                break;
            case 24:
                selftest_tap(26, 24);           /* back to comments */
                s_test.step = 25; s_test.wait_until = now + 650u;
                break;
            case 25:
                selftest_tap(26, 24);           /* close comments -> player */
                s_test.step = 26; s_test.wait_until = now + 650u;
                break;
            case 26:
                selftest_tap(26, 24);           /* player -> channel */
                s_test.step = 27; s_test.wait_until = now + 700u;
                break;
            case 27:
                selftest_tap(26, 24);           /* channel -> home (分区 grid) */
                s_test.step = 28; s_test.wait_until = now + 650u;
                break;
            case 28:
                selftest_tap(185, 25);          /* 我的 */
                s_test.step = 29; s_test.wait_kind = 0; s_test.t0 = 0;
                break;
            case 29:
                if (s_test.wait_kind == TS_WAIT_PROFILE) {
                    if ((s_view == V_LOGIN && s_logged_in && s_prof_state == 2 && s_prof_self && !strcmp(s_prof_mid, s_uid)) || now - s_test.t0 > 15000u) {
                        if (s_view != V_LOGIN || !s_logged_in || s_prof_state != 2) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 29); diag_kv("view", (uint32_t)s_view); diag_kv("pstate", (uint32_t)s_prof_state); diag_end(); }
                        diag_begin("T2_MINE"); diag_kv("level", (uint32_t)(s_prof_level < 0 ? 0 : s_prof_level)); diag_kv("coins", (uint32_t)s_my_coins);
                        diag_kv("fans", (uint32_t)s_prof_fans); diag_kv("likes", (uint32_t)s_prof_likes); diag_kv("att", (uint32_t)s_prof_att); diag_end();
                        draw_current(rn_fb(), now);
                        test_shot("t11_mine");
                        s_test.step = 30; s_test.wait_until = now + 800u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_PROFILE; s_test.t0 = now;
                break;
            case 30:
                selftest_tap(120, 219);         /* 我的主页 · 投稿 */
                s_test.step = 31; s_test.wait_kind = 0; s_test.t0 = 0;
                break;
            case 31:
                if (s_test.wait_kind == TS_WAIT_PROFILE) {
                    if ((s_view == V_USER && s_prof_state == 2 && s_upl_state == 2) || now - s_test.t0 > 15000u) {
                        if (s_view != V_USER || s_prof_state != 2) { s_test.fails++; diag_begin("T2_FAIL"); diag_kv("step", 31); diag_kv("view", (uint32_t)s_view); diag_kv("pstate", (uint32_t)s_prof_state); diag_end(); }
                        else if (s_upl_state != 2) { s_test.fails++; diag1("T2_FAIL", "step", 31); }
                        diag_begin("T2_MY_PROFILE"); diag_kv("self", (uint32_t)s_prof_self); diag_kv("uploads", (uint32_t)s_nuploads);
                        diag_kv("upl_state", (uint32_t)s_upl_state); diag_kv("arch", (uint32_t)s_prof_archives); diag_end();
                        draw_current(rn_fb(), now);
                        test_shot("t12_my_profile");
                        s_test.step = 32; s_test.wait_until = now + 800u;
                    }
                    break;
                }
                s_test.wait_kind = TS_WAIT_PROFILE; s_test.t0 = now;
                break;
            case 32:
                selftest_tap(26, 24);           /* back to 我的 */
                s_test.step = 33; s_test.wait_until = now + 650u;
                break;
            case 33:
                selftest_tap(26, 24);           /* back home */
                s_test.step = 34; s_test.wait_until = now + 550u;
                break;
            case 34:
                selftest_tap(219, 25);          /* themes */
                s_test.step = 35; s_test.wait_until = now + 500u;
                break;
            case 35:
                draw_current(rn_fb(), now);
                test_shot("t13_themes");
                s_test.step = 36; s_test.wait_until = now + 500u;
                break;
            case 36:
                selftest_tap(174, 134);         /* 暖纸金 */
                s_test.step = 37; s_test.wait_until = now + 550u;
                break;
            case 37:
                draw_current(rn_fb(), now);
                test_shot("t14_theme_warm");
                s_test.step = 38; s_test.wait_until = now + 500u;
                break;
            case 38:
                selftest_tap(170, 350);         /* night */
                s_test.step = 39; s_test.wait_until = now + 550u;
                break;
            case 39:
                draw_current(rn_fb(), now);
                test_shot("t15_theme_warm_night");
                s_test.step = 40; s_test.wait_until = now + 500u;
                break;
            case 40:
                selftest_tap(26, 24);           /* back home */
                s_test.step = 41; s_test.wait_until = now + 750u;
                break;
            case 41:
                draw_current(rn_fb(), now);
                test_shot("t16_home_themed");
                diag_begin("T2_DONE"); diag_kv("fails", (uint32_t)s_test.fails); diag_kv("theme", (uint32_t)s_theme);
                diag_kv("night", (uint32_t)s_night); diag_kv("pstate", (uint32_t)s_player.state); diag_end();
                hb_fs_remove(TEST_MARKER);
                hb_fs_remove(TEST2_MARKER);
                s_test.step = 42; s_test.wait_until = now + 2500u;
                break;
            case 42:
                if (now >= s_test.wait_until) {
                    diag1("SELFTEST_RESET", "fails", (uint32_t)s_test.fails);
                    board_watchdog_reset();
                }
                break;
            default:
                s_test.step = -1;
                break;
        }
        return;
    }

    switch (s_test.step) {
        case 0: /* 推荐 */
            if (s_test.wait_kind == TS_WAIT_FEED) {
                if (selftest_feed_ready(FEED_REC) || now - s_test.t0 > 65000u) {
                    if (!selftest_feed_ready(FEED_REC)) { s_test.fails++; diag1("TEST_FAIL", "step", 1); }
                    draw_current(rn_fb(), now);
                    test_shot("01_home_recommend");
                    s_test.step = 1; s_test.wait_until = now + 700u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_FEED; s_test.t0 = now;
            break;
        case 1:
            selftest_tap(90, 68);            /* 热门 */
            s_test.step = 2; s_test.wait_kind = 0;
            break;
        case 2:
            if (s_test.wait_kind == TS_WAIT_FEED) {
                if (selftest_feed_ready(FEED_HOT) || now - s_test.t0 > 50000u) {
                    if (!selftest_feed_ready(FEED_HOT)) { s_test.fails++; diag1("TEST_FAIL", "step", 2); }
                    draw_current(rn_fb(), now);
                    test_shot("02_home_popular");
                    s_test.step = 3; s_test.wait_until = now + 550u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_FEED; s_test.t0 = now;
            break;
        case 3:
            selftest_tap(148, 68);           /* 分区 */
            s_test.step = 4; s_test.wait_until = now + 450u;
            break;
        case 4:
            draw_current(rn_fb(), now);
            test_shot("03_partitions");
            s_test.step = 5; s_test.wait_until = now + 500u;
            break;
        case 5:
            selftest_tap(44, 124);           /* 动画 */
            s_test.step = 6; s_test.wait_kind = 0;
            break;
        case 6:
            if (s_test.wait_kind == TS_WAIT_FEED) {
                if (selftest_feed_ready(FEED_CAT) || now - s_test.t0 > 45000u) {
                    if (!selftest_feed_ready(FEED_CAT)) { s_test.fails++; diag1("TEST_FAIL", "step", 6); }
                    draw_current(rn_fb(), now);
                    test_shot("04_channel_anime");
                    s_test.step = 7; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_FEED; s_test.t0 = now;
            break;
        case 7:
            selftest_tap(26, 24);            /* back to category grid */
            s_test.step = 8; s_test.wait_until = now + 450u;
            break;
        case 8:
            selftest_tap(206, 68);           /* 收藏: trigger/await B站「iPod」sync */
            s_test.step = 9; s_test.wait_kind = 0;
            break;
        case 9:
            if (s_test.wait_kind == TS_WAIT_FAV) {
                if (s_fav_synced || s_fav_err[0] || now - s_test.t0 > 35000u) {
                    if (!s_fav_synced) {
                        s_test.fails++;
                        diag_begin("TEST_FAIL"); diag_kv("step", 9); diag_ks("fid", s_fav_fid); diag_end();
                    }
                    diag_begin("TEST_FAV"); diag_kv("synced", (uint32_t)s_fav_synced); diag_ks("fid", s_fav_fid); diag_kv("count", (uint32_t)s_feeds[FEED_FAV].count); diag_end();
                    draw_current(rn_fb(), now);
                    test_shot("05_favorites_synced");
                    s_test.step = 10; s_test.wait_until = now + 550u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_FAV; s_test.t0 = now;
            break;
        case 10:
            selftest_tap(32, 68);            /* 推荐 */
            s_test.step = 11; s_test.wait_until = now + 450u;
            break;
        case 11:
            selftest_tap(150, 25);           /* search button */
            s_test.step = 12; s_test.wait_until = now + 450u;
            break;
        case 12:
            selftest_tap(26, 341);           /* a */
            s_test.step = 13; s_test.wait_until = now + 200u;
            break;
        case 13:
            selftest_tap(49, 341);           /* s */
            s_test.step = 14; s_test.wait_until = now + 200u;
            break;
        case 14:
            selftest_tap(175, 377);          /* m */
            s_test.step = 15; s_test.wait_until = now + 200u;
            break;
        case 15:
            selftest_tap(84, 305);           /* r */
            s_test.step = 16; s_test.wait_until = now + 250u;
            break;
        case 16:
            if (strcmp(s_search_input, "asmr")) {
                s_test.fails++;
                diag_begin("TEST_FAIL"); diag_kv("step", 16); diag_ks("input", s_search_input); diag_end();
            }
            draw_current(rn_fb(), now);
            test_shot("06_search_typing");
            s_test.step = 17; s_test.wait_until = now + 500u;
            break;
        case 17:
            selftest_tap(208, 413);          /* 搜索 */
            s_test.step = 18; s_test.wait_kind = 0;
            break;
        case 18:
            if (s_test.wait_kind == TS_WAIT_FEED) {
                if (selftest_feed_ready(FEED_SEARCH) || now - s_test.t0 > 35000u) {
                    if (!selftest_feed_ready(FEED_SEARCH)) { s_test.fails++; diag1("TEST_FAIL", "step", 18); }
                    draw_current(rn_fb(), now);
                    test_shot("07_search_results");
                    s_test.step = 19; s_test.wait_until = now + 550u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_FEED; s_test.t0 = now;
            break;
        case 19:
            selftest_tap(120, 220);          /* first search result (lazy cid) */
            s_test.step = 20; s_test.wait_kind = 0;
            break;
        case 20:
            if (s_test.wait_kind == TS_WAIT_PLAYER) {
                uint32_t el = player_elapsed_ms();
                if ((s_player.state == PS_PLAYING && el >= 1200u && (s_player_cover_ok || s_player_cover_bad)) || now - s_test.t0 > 60000u) {
                    if (s_player.state != PS_PLAYING) { s_test.fails++; diag_begin("TEST_FAIL"); diag_kv("step", 20); diag_kv("pstate", (uint32_t)s_player.state); diag_end(); }
                    diag_begin("TEST_SEARCH_PLAY"); diag_ks("bvid", s_player.item.bvid); diag_ks("cid", s_player.item.cid); diag_kv("elapsed", el); diag_end();
                    draw_current(rn_fb(), now);
                    test_shot("08_search_player");
                    s_test.step = 21; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_PLAYER; s_test.t0 = now;
            break;
        case 21:
            selftest_tap(26, 24);            /* back to results */
            s_test.step = 22; s_test.wait_until = now + 650u;
            break;
        case 22:
            draw_current(rn_fb(), now);
            test_shot("09_search_results_back");
            s_test.step = 23; s_test.wait_until = now + 450u;
            break;
        case 23:
            selftest_tap(26, 24);            /* back home */
            s_test.step = 24; s_test.wait_until = now + 600u;
            break;
        case 24:
            selftest_tap(120, 220);          /* first 推荐 card */
            s_test.step = 25; s_test.wait_kind = 0;
            break;
        case 25:
            if (s_test.wait_kind == TS_WAIT_PLAYER) {
                uint32_t el = player_elapsed_ms();
                if ((s_player.state == PS_PLAYING && el >= 1600u && (s_player_cover_ok || s_player_cover_bad) && s_player.like_req == 0) || now - s_test.t0 > 65000u) {
                    if (s_player.state != PS_PLAYING) { s_test.fails++; diag_begin("TEST_FAIL"); diag_kv("step", 25); diag_kv("pstate", (uint32_t)s_player.state); diag_end(); }
                    draw_current(rn_fb(), now);
                    test_shot("10_player_playing");
                    diag_begin("STREAM_AT_SHOT"); diag_kv("loaded", s_player.bytes_loaded); diag_kv("consumed", s_player.bytes_consumed);
                    diag_kv("elapsed_ms", el); diag_kv("chunks_req", s_player.bytes_req / CHUNK_BYTES);
                    diag_kv("liked", (uint32_t)s_player.liked); diag_kv("like_known", (uint32_t)s_player.like_known); diag_end();
                    s_test.step = 26; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_PLAYER; s_test.t0 = now;
            break;
        case 26:
            s_test.like_initial = s_player.liked;
            selftest_tap(214, 24);           /* like toggle */
            s_test.step = 27; s_test.wait_kind = 0; s_test.t0 = now;
            break;
        case 27:
            if (s_test.wait_kind == TS_WAIT_LIKE) {
                if ((s_player.like_req == 0 && now - s_test.t0 >= 900u) || now - s_test.t0 > 15000u) {
                    int expect = s_test.like_initial ? 0 : 1;
                    if (s_player.liked != expect) {
                        s_test.fails++;
                        diag_begin("TEST_FAIL"); diag_kv("step", 27); diag_kv("liked", (uint32_t)s_player.liked); diag_kv("expect", (uint32_t)expect); diag_end();
                    }
                    diag_begin("TEST_LIKE"); diag_kv("initial", (uint32_t)s_test.like_initial); diag_kv("now", (uint32_t)s_player.liked); diag_end();
                    draw_current(rn_fb(), now);
                    test_shot("11_player_liked");
                    s_test.step = 28; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_LIKE; s_test.t0 = now;
            break;
        case 28:
            selftest_tap(214, 24);           /* restore like state */
            s_test.step = 29; s_test.wait_kind = 0; s_test.t0 = now;
            break;
        case 29:
            if (s_test.wait_kind == TS_WAIT_LIKE) {
                if ((s_player.like_req == 0 && now - s_test.t0 >= 900u) || now - s_test.t0 > 15000u) {
                    if (s_player.liked != s_test.like_initial) {
                        s_test.fails++;
                        diag_begin("TEST_FAIL"); diag_kv("step", 29); diag_kv("liked", (uint32_t)s_player.liked); diag_end();
                    }
                    diag1("LIKE_RESTORE", "liked", (uint32_t)s_player.liked);
                    s_test.step = 30; s_test.wait_until = now + 450u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_LIKE; s_test.t0 = now;
            break;
        case 30:
            if (fav_find(s_player.item.bvid) >= 0) {
                /* already in the folder (left over from an earlier run) */
                s_test.fav_added = 0;
                diag1("TEST_NOTE", "fav_preexisting", 1);
                draw_current(rn_fb(), now);
                test_shot("12_player_favorited");
                s_test.step = 32; s_test.wait_until = now + 650u;
                break;
            }
            s_test.fav_added = 1;
            selftest_tap(214, 281);          /* favourite star -> B站「iPod」 */
            s_test.step = 31; s_test.wait_kind = 0; s_test.t0 = now;
            break;
        case 31:
            if (s_test.wait_kind == TS_WAIT_DEAL) {
                if ((fav_find(s_player.item.bvid) >= 0 && s_fav_deal_req == 0) || now - s_test.t0 > 15000u) {
                    if (fav_find(s_player.item.bvid) < 0) {
                        s_test.fails++;
                        diag_begin("TEST_FAIL"); diag_kv("step", 31); diag_ks("fid", s_fav_fid); diag_kv("synced", (uint32_t)s_fav_synced); diag_end();
                    }
                    diag_begin("TEST_FAV_ADD"); diag_ks("bvid", s_player.item.bvid); diag_kv("count", (uint32_t)s_feeds[FEED_FAV].count); diag_end();
                    draw_current(rn_fb(), now);
                    test_shot("12_player_favorited");
                    s_test.step = 32; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_DEAL; s_test.t0 = now;
            break;
        case 32:
            selftest_tap(182, 24);           /* comments */
            s_test.step = 33; s_test.wait_kind = 0; s_test.t0 = now;
            break;
        case 33:
            if (s_test.wait_kind == TS_WAIT_COMMENTS) {
                if ((s_comment_loaded && !s_comment_loading &&
                     (selftest_avatars_ready() >= 8 || now - s_test.t0 >= 12000u)) || now - s_test.t0 > 30000u) {
                    if (s_comment_err[0]) {
                        s_test.fails++;
                        diag_begin("TEST_FAIL"); diag_kv("step", 33); diag_ks("err", s_comment_err); diag_end();
                    }
                    diag_begin("TEST_COMMENTS"); diag_kv("count", (uint32_t)s_ncomments); diag_kv("avatars", (uint32_t)selftest_avatars_ready());
                    diag_kv("loading", (uint32_t)s_comment_loading); diag_end();
                    draw_current(rn_fb(), now);
                    test_shot("13_comments");
                    s_test.step = 34; s_test.wait_until = now + 600u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_COMMENTS; s_test.t0 = now;
            break;
        case 34:
            if (s_ncomments >= 4) {
                selftest_drag(120, 372, 120, 168, 9);   /* scroll comments */
                s_test.step = 35;
            } else {
                s_test.step = 36; s_test.wait_until = now + 300u;
            }
            break;
        case 35:
            diag1("TEST_COMMENT_SCROLL", "scroll", (uint32_t)s_comment_scroll);
            draw_current(rn_fb(), now);
            test_shot("14_comments_scrolled");
            s_test.step = 36; s_test.wait_until = now + 500u;
            break;
        case 36:
            selftest_tap(26, 24);            /* back to player */
            s_test.step = 37; s_test.wait_until = now + 550u;
            break;
        case 37:
            s_test.seek_target = seek_x_to_ms(150);
            diag1("TEST_SEEK_START", "target_ms", s_test.seek_target);
            selftest_drag(60, 330, 150, 330, 9);    /* drag progress bar */
            s_test.step = 38; s_test.wait_kind = 0; s_test.t0 = now;
            break;
        case 38:
            if (s_test.wait_kind == TS_WAIT_SEEK) {
                int ok = (s_player.state == PS_PLAYING && s_player.base_ms > 0 &&
                          s_player.base_ms <= s_test.seek_target + 500u &&
                          s_player.base_ms + 12000u >= s_test.seek_target);
                if (ok || now - s_test.t0 > 25000u) {
                    if (!ok) {
                        s_test.fails++;
                        diag_begin("TEST_FAIL"); diag_kv("step", 38); diag_kv("pstate", (uint32_t)s_player.state);
                        diag_kv("base", s_player.base_ms); diag_kv("target", s_test.seek_target); diag_end();
                    }
                    diag_begin("TEST_SEEK_DONE"); diag_kv("target_ms", s_test.seek_target); diag_kv("base_ms", s_player.base_ms);
                    diag_kv("elapsed_ms", player_elapsed_ms()); diag_kv("segs", (uint32_t)s_seg_count); diag_end();
                    draw_current(rn_fb(), now);
                    test_shot("15_player_seeked");
                    s_test.step = 39; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_SEEK; s_test.t0 = now;
            break;
        case 39:
            selftest_tap(120, 386);          /* pause */
            s_test.step = 40; s_test.wait_kind = 0;
            break;
        case 40:
            if (s_test.wait_kind == TS_WAIT_PAUSE) {
                if ((s_player.state == PS_PAUSED && now - s_test.t0 >= 600u) || now - s_test.t0 > 5000u) {
                    if (s_player.state != PS_PAUSED) { s_test.fails++; diag_begin("TEST_FAIL"); diag_kv("step", 40); diag_kv("pstate", (uint32_t)s_player.state); diag_end(); }
                    draw_current(rn_fb(), now);
                    test_shot("16_player_paused");
                    s_test.step = 41; s_test.wait_until = now + 550u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_PAUSE; s_test.t0 = now;
            break;
        case 41:
            selftest_tap(120, 386);          /* resume */
            s_test.step = 42; s_test.wait_kind = 0;
            break;
        case 42:
            if (s_test.wait_kind == TS_WAIT_RESUME) {
                if ((s_player.state == PS_PLAYING && now - s_test.t0 >= 900u) || now - s_test.t0 > 6000u) {
                    if (s_player.state != PS_PLAYING) { s_test.fails++; diag1("TEST_FAIL", "step", 42); }
                    selftest_tap(184, 386);      /* next */
                    s_test.step = 43; s_test.wait_kind = 0;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_RESUME; s_test.t0 = now;
            break;
        case 43:
            if (s_test.wait_kind == TS_WAIT_NEXT) {
                if ((s_player.state == PS_PLAYING && player_elapsed_ms() >= 900u && (s_player_cover_ok || s_player_cover_bad)) || now - s_test.t0 > 45000u) {
                    if (s_player.state != PS_PLAYING) { s_test.fails++; diag_begin("TEST_FAIL"); diag_kv("step", 43); diag_kv("pstate", (uint32_t)s_player.state); diag_end(); }
                    draw_current(rn_fb(), now);
                    test_shot("17_player_next");
                    s_test.step = 44; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_NEXT; s_test.t0 = now;
            break;
        case 44:
            selftest_tap(26, 24);            /* back home, mini player */
            s_test.step = 45; s_test.wait_until = now + 700u;
            break;
        case 45:
            draw_current(rn_fb(), now);
            test_shot("18_home_mini_player");
            s_test.step = 46; s_test.wait_until = now + 550u;
            break;
        case 46:
            selftest_tap(206, 68);           /* 收藏 with the synced item */
            s_test.step = 47; s_test.wait_kind = 0; s_test.wait_until = now + 400u;
            break;
        case 47:
            if (s_test.wait_kind == TS_WAIT_FEED) {
                if ((selftest_feed_ready(FEED_FAV) && s_feeds[FEED_FAV].count > 0) || now - s_test.t0 > 12000u) {
                    if (s_feeds[FEED_FAV].count <= 0) { s_test.fails++; diag1("TEST_FAIL", "step", 47); }
                    draw_current(rn_fb(), now);
                    test_shot("19_favorites_list");
                    s_test.step = 48; s_test.wait_until = now + 550u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_FEED; s_test.t0 = now;
            break;
        case 48:
            selftest_tap(120, 220);          /* play from favourites */
            s_test.step = 49; s_test.wait_kind = 0;
            break;
        case 49:
            if (s_test.wait_kind == TS_WAIT_PLAYER) {
                unsigned el = player_elapsed_ms();
                if ((s_player.state == PS_PLAYING && el >= 1200u && (s_player_cover_ok || s_player_cover_bad)) || now - s_test.t0 > 45000u) {
                    if (s_player.state != PS_PLAYING) { s_test.fails++; diag_begin("TEST_FAIL"); diag_kv("step", 49); diag_kv("pstate", (uint32_t)s_player.state); diag_end(); }
                    draw_current(rn_fb(), now);
                    test_shot("20_favorite_player");
                    s_test.step = 50; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_PLAYER; s_test.t0 = now;
            break;
        case 50:
            if (s_test.fav_added) {
                selftest_tap(214, 281);      /* remove favourite (cleanup) */
                s_test.step = 51; s_test.wait_kind = 0; s_test.t0 = now;
            } else {
                s_test.step = 52; s_test.wait_until = now + 300u;
            }
            break;
        case 51:
            if (s_test.wait_kind == TS_WAIT_DEAL) {
                if ((fav_find(s_player.item.bvid) < 0 && s_fav_deal_req == 0) || now - s_test.t0 > 15000u) {
                    if (fav_find(s_player.item.bvid) >= 0) {
                        s_test.fails++;
                        diag_begin("TEST_FAIL"); diag_kv("step", 51); diag_kv("count", (uint32_t)s_feeds[FEED_FAV].count); diag_end();
                    }
                    diag_begin("TEST_FAV_REMOVE"); diag_kv("count", (uint32_t)s_feeds[FEED_FAV].count); diag_end();
                    draw_current(rn_fb(), now);
                    test_shot("21_favorite_removed");
                    s_test.step = 52; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_DEAL; s_test.t0 = now;
            break;
        case 52:
            selftest_tap(26, 24);            /* back to 收藏 (now empty again) */
            s_test.step = 53; s_test.wait_until = now + 750u;
            break;
        case 53:
            draw_current(rn_fb(), now);
            test_shot("22_favorites_empty_after");
            s_test.step = 54; s_test.wait_until = now + 550u;
            break;
        case 54:
            selftest_tap(148, 68);           /* 分区 */
            s_test.step = 55; s_test.wait_until = now + 500u;
            break;
        case 55:
            selftest_tap(196, 124);          /* ASMR tile */
            s_test.step = 56; s_test.wait_kind = 0;
            break;
        case 56:
            if (s_test.wait_kind == TS_WAIT_FEED) {
                if (selftest_feed_ready(FEED_CAT) || now - s_test.t0 > 40000u) {
                    if (!selftest_feed_ready(FEED_CAT)) { s_test.fails++; diag1("TEST_FAIL", "step", 56); }
                    draw_current(rn_fb(), now);
                    test_shot("23_asmr_channel");
                    s_test.step = 57; s_test.wait_until = now + 600u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_FEED; s_test.t0 = now;
            break;
        case 57:
            selftest_tap(120, 220);          /* first ASMR result (long video) */
            s_test.step = 58; s_test.wait_kind = 0;
            break;
        case 58:
            if (s_test.wait_kind == TS_WAIT_PLAYER) {
                uint32_t el = player_elapsed_ms();
                if ((s_player.state == PS_PLAYING && el >= 1000u && (s_player_cover_ok || s_player_cover_bad)) || now - s_test.t0 > 50000u) {
                    if (s_player.state != PS_PLAYING) { s_test.fails++; diag_begin("TEST_FAIL"); diag_kv("step", 58); diag_kv("pstate", (uint32_t)s_player.state); diag_end(); }
                    diag_begin("TEST_ASMR_PLAY"); diag_ks("bvid", s_player.item.bvid); diag_kv("dur", s_player.item.duration);
                    diag_kv("elapsed", el); diag_kv("segs", (uint32_t)s_seg_count); diag_end();
                    draw_current(rn_fb(), now);
                    test_shot("24_asmr_player");
                    s_test.step = 59; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_PLAYER; s_test.t0 = now;
            break;
        case 59:
            s_test.seek_target = seek_x_to_ms(150);
            diag1("TEST_ASMR_SEEK_START", "target_ms", s_test.seek_target);
            selftest_drag(60, 330, 150, 330, 9);
            s_test.step = 60; s_test.wait_kind = 0; s_test.t0 = now;
            break;
        case 60:
            if (s_test.wait_kind == TS_WAIT_SEEK) {
                int ok = (s_player.state == PS_PLAYING && s_player.base_ms > 0 &&
                          s_player.base_ms <= s_test.seek_target + 500u &&
                          s_player.base_ms + 12000u >= s_test.seek_target);
                if (ok || now - s_test.t0 > 30000u) {
                    if (!ok) {
                        s_test.fails++;
                        diag_begin("TEST_FAIL"); diag_kv("step", 60); diag_kv("pstate", (uint32_t)s_player.state);
                        diag_kv("base", s_player.base_ms); diag_kv("target", s_test.seek_target); diag_kv("segs", (uint32_t)s_seg_count); diag_end();
                    }
                    diag_begin("TEST_ASMR_SEEK_DONE"); diag_kv("target_ms", s_test.seek_target); diag_kv("base_ms", s_player.base_ms);
                    diag_kv("elapsed_ms", player_elapsed_ms()); diag_kv("segs", (uint32_t)s_seg_count); diag_kv("dur", s_player.item.duration); diag_end();
                    draw_current(rn_fb(), now);
                    test_shot("25_asmr_seeked");
                    s_test.step = 61; s_test.wait_until = now + 650u;
                }
                break;
            }
            s_test.wait_kind = TS_WAIT_SEEK; s_test.t0 = now;
            break;
        case 61:
            selftest_tap(26, 24);            /* back to ASMR channel list */
            s_test.step = 62; s_test.wait_until = now + 600u;
            break;
        case 62:
            selftest_tap(26, 24);            /* back home (分区 grid) */
            s_test.step = 63; s_test.wait_until = now + 600u;
            break;
        case 63:
            selftest_tap(185, 25);           /* 我的 */
            s_test.step = 64; s_test.wait_kind = 0; s_test.t0 = 0; s_test.wait_until = now + 550u;
            break;
        case 64:
            if (s_logged_in) {
                if (!s_test.t0) s_test.t0 = now;
                if ((s_prof_state == 2 && s_prof_self && !strcmp(s_prof_mid, s_uid)) || now - s_test.t0 > 10000u) {
                    if (s_prof_state != 2) { s_test.fails++; diag_begin("TEST_FAIL"); diag_kv("step", 64); diag_kv("pstate", (uint32_t)s_prof_state); diag_end(); }
                    draw_current(rn_fb(), now);
                    test_shot("26_account_logged_in");
                    s_test.step = 65; s_test.wait_until = now + 550u;
                }
                break;
            } else {
                if (!s_test.t0) s_test.t0 = now;
                if ((s_qr_state == QR_WAIT && s_qr_poll_count > 0) || s_qr_state == QR_ERROR || now - s_test.t0 > 30000u) {
                    if (s_qr_state != QR_WAIT) { s_test.fails++; diag_begin("TEST_FAIL"); diag_kv("step", 64); diag_kv("qr", (uint32_t)s_qr_state); diag_end(); }
                    draw_current(rn_fb(), now);
                    test_shot("26_login_qr");
                    s_test.step = 65; s_test.wait_until = now + 550u;
                }
                break;
            }
            break;
        case 65:
            selftest_tap(26, 24);            /* back home */
            s_test.step = 66; s_test.wait_until = now + 450u;
            break;
        case 66:
            selftest_tap(219, 25);           /* themes */
            s_test.step = 67; s_test.wait_until = now + 500u;
            break;
        case 67:
            draw_current(rn_fb(), now);
            test_shot("27_themes");
            s_test.step = 68; s_test.wait_until = now + 500u;
            break;
        case 68:
            selftest_tap(174, 134);          /* 暖纸金 */
            s_test.step = 69; s_test.wait_until = now + 550u;
            break;
        case 69:
            draw_current(rn_fb(), now);
            test_shot("28_theme_warm");
            s_test.step = 70; s_test.wait_until = now + 500u;
            break;
        case 70:
            selftest_tap(170, 350);          /* night */
            s_test.step = 71; s_test.wait_until = now + 550u;
            break;
        case 71:
            draw_current(rn_fb(), now);
            test_shot("29_theme_warm_night");
            s_test.step = 72; s_test.wait_until = now + 500u;
            break;
        case 72:
            selftest_tap(26, 24);            /* back home */
            s_test.step = 73; s_test.wait_until = now + 750u;
            break;
        case 73:
            draw_current(rn_fb(), now);
            test_shot("30_home_themed");
            diag_begin("SELFTEST_DONE"); diag_kv("fails", (uint32_t)s_test.fails); diag_kv("theme", (uint32_t)s_theme);
            diag_kv("night", (uint32_t)s_night); diag_kv("qr", (uint32_t)s_qr_state); diag_kv("pstate", (uint32_t)s_player.state);
            diag_kv("favs", (uint32_t)s_feeds[FEED_FAV].count); diag_ks("fav_fid", s_fav_fid);
            diag_kv("synced", (uint32_t)s_fav_synced); diag_kv("liked", (uint32_t)s_player.liked); diag_end();
            hb_fs_remove(TEST_MARKER);
            hb_fs_remove(TEST2_MARKER);
            s_test.step = 74; s_test.wait_until = now + 2500u;
            break;
        case 74:
            if (now >= s_test.wait_until) {
                diag1("SELFTEST_RESET", "fails", (uint32_t)s_test.fails);
                board_watchdog_reset();
            }
            break;
        default:
            s_test.step = -1;
            break;
    }
}

static void selftest_start(int tail)
{
    memset(&s_test, 0, sizeof s_test);
    s_selftest_active = 1;
    s_selftest_done = 0;
    s_test.started = 1;
    s_test.tail_mode = tail ? 1 : 0;
    s_test.last_logged_step = -1;
    s_test.start_ms = hb_time_uptime_ms();
    s_test.wait_until = hb_time_uptime_ms() + 800u;
    self_test_wake_poke();
    s_wake_poke_ms = hb_time_uptime_ms();
    diag_begin("SELFTEST_START"); diag_kv("theme", (uint32_t)s_theme); diag_kv("night", (uint32_t)s_night);
    diag_kv("tail", (uint32_t)s_test.tail_mode); diag_kv("batt_mv", hb_battery_voltage_mv());
    diag_kv("charging", (uint32_t)hb_battery_is_charging()); diag_end();
}

/* ======================================================================== */
/* lifecycle                                                                */
/* ======================================================================== */
static int bili_prepare_unload(void)
{
    diag1("UNLOAD", "view", (uint32_t)s_view);
    if (s_net) {
        for (int k = 0; k < NUM_FEEDS; k++)
            if (s_feeds[k].req_id > 0) { s_net->req_free(s_feeds[k].req_id); s_feeds[k].req_id = 0; s_feeds[k].loading = 0; }
        if (s_cov_req > 0) { s_net->req_free(s_cov_req); s_cov_req = 0; s_cov_kind = CK_NONE; }
        if (s_qr_generate_req > 0) { s_net->req_free(s_qr_generate_req); s_qr_generate_req = 0; }
        if (s_qr_poll_req > 0) { s_net->req_free(s_qr_poll_req); s_qr_poll_req = 0; }
        if (s_nav_req > 0) { s_net->req_free(s_nav_req); s_nav_req = 0; }
        if (s_wbi_time_req > 0) { s_net->req_free(s_wbi_time_req); s_wbi_time_req = 0; }
    }
    player_stop();
    comment_post_cancel();
    comments_cancel();      /* also cancels any in-flight comment avatar fetch */
    fav_cancel_reqs();
    profile_cancel_reqs();  /* profile card / images / uploads / follow / upload covers */
    if (s_net && s_buvid_req > 0) { s_net->req_free(s_buvid_req); s_buvid_req = 0; }
    {
        const audio_out_t *ao = ao_sfx();
        if (ao) { ao->pause(true); ao->flush(); ao->pause(false); }
    }
    nano_sleep_ms(30);
    return 1;
}

void hb_raw_init(int w, int h)
{
    (void)w; (void)h;
    nanonet_app_heap_init();
    if (s_dec) player_free_decoder();
    memset(&s_player, 0, sizeof s_player);
    memset(s_feeds, 0, sizeof s_feeds);
    memset(s_slots, 0, sizeof s_slots);
    memset(s_cov_fail, 0, sizeof s_cov_fail);
    memset(&s_test, 0, sizeof s_test);
    s_view = V_HOME; s_tab = 0; s_logged_in = 0;
    s_return_view = V_HOME;
    s_search_return = V_HOME;
    s_channel_cat = 0;
    s_cookie[0] = 0; s_uname[0] = 0; s_uid[0] = 0;
    s_qr_state = QR_IDLE; s_qr_size = 0; s_qr_key[0] = 0; s_qr_url[0] = 0;
    s_qr_generate_req = s_qr_poll_req = s_nav_req = 0;
    s_player_cover_ok = 0; s_player_cover_bad = 0; s_player_bvid[0] = 0;
    s_cov_kind = CK_NONE; s_cov_req = 0; s_cov_bvid[0] = 0;
    s_cov_nfail = 0; s_lru_clock = 1;
    for (int i = 0; i < NORMAL_CACHE_SLOTS; i++) s_slot_lru[i] = 0;
    s_online = 0; s_net_checked = 0; s_pending_load = 0; s_force_redraw = 1;
    s_prev_down = 0; s_drag_mode = 0; s_moved = 0; s_move_vel = 0;
    s_selftest_active = 0; s_selftest_done = 0;
    s_search_editing = 0; s_search_input[0] = 0; s_search_query[0] = 0; s_ncands = 0;
    s_ncomments = 0; s_comment_req = 0; s_comment_loading = 0; s_comment_loaded = 0;
    s_comment_scroll = 0; s_comment_err[0] = 0;
    s_comment_notice[0] = 0; s_comment_notice_until = 0;
    s_cedit_text[0] = 0; s_cedit_pinyin[0] = 0; s_cedit_ncands = 0;
    s_cedit_reply_rpid[0] = 0; s_cedit_reply_user[0] = 0;
    s_cedit_sending = 0; s_cedit_req = 0; s_cedit_t0 = 0; s_cedit_err[0] = 0;
    s_wbi_mixin[0] = 0; s_wbi_epoch = 0; s_wbi_epoch_ms = 0;
    s_wbi_time_req = 0; s_wbi_time_t0 = 0;
    s_avatar_req = 0; s_avatar_cur = -1; s_avatar_t0 = 0;
    s_wake_poke_ms = 0;
    s_my_coins = 0; s_my_level = -1;
    s_buvid3[0] = 0; s_buvid4[0] = 0; s_buvid_req = 0; s_buvid_t0 = 0;
    s_comment_up_mid[0] = 0;
    s_prof_mid[0] = 0; s_prof_self = 0; s_prof_state = 0; s_prof_req = 0; s_prof_img_req = 0;
    s_prof_upl_req = 0; s_prof_follow_req = 0; s_upl_cov_req = 0; s_upl_cov_idx = -1;
    s_prof_level = -1; s_prof_following = 0; s_prof_vip = 0; s_prof_av_state = 0; s_prof_bn_state = 0;
    s_prof_msg[0] = 0; s_prof_msg_until = 0; s_user_return_view = V_HOME; s_themes_return = V_HOME;
    s_nuploads = 0; s_upl_state = 0; s_upl_scroll = 0; s_upl_retry = 0; s_upl_clock = 0;
    s_up_req = 0; s_up_level = -1; s_up_mid[0] = 0;
    s_fav_folder_req = s_fav_list_req = s_fav_deal_req = 0; s_fav_fid[0] = 0;
    s_fav_synced = 0; s_fav_err[0] = 0; s_fav_retry_at = 0; s_fav_folder_state = 0;
    s_seg_count = 0; s_sidx_ok = 0; s_seek_dragging = 0; s_seek_preview_ms = 0;
    s_last_paint_ms = 0; s_cover_deferred_ms = 0;
    s_net = NULL; s_net_err[0] = 0;

    ensure_dirs();
    diag_reset();
    rn_text_init();
    prefs_load();
    auth_load();
    fav_load();

    rn_register_prepare_unload(bili_prepare_unload);

    if (!net_try_connect()) {
        diag_begin("NET"); diag_ks("error", s_net_err); diag_end();
    } else {
        diag_begin("INIT"); diag_kv("net_ver", s_net->version); diag_kv("theme", (uint32_t)s_theme); diag_kv("night", (uint32_t)s_night);
        diag_kv("logged", (uint32_t)s_logged_in); diag_kv("text_ok", (uint32_t)s_rn_txt.ok);
        diag_kv("heap_free", hb_os_heap_free()); diag_kv("heap_largest", hb_os_heap_largest());
        diag_kv("batt_mv", hb_battery_voltage_mv()); diag_kv("batt_lvl", hb_battery_level_0_to_15());
        diag_kv("charging", (uint32_t)hb_battery_is_charging()); diag_end();
        /* Kick the 推荐 request immediately; if Bluetooth is still coming up,
         * poll_feeds/net_poll_status will pick it up when online. */
        feed_start_load(FEED_REC, 0);
        if (s_logged_in) nav_start();
    }

    if (hb_fs_exists(TEST2_MARKER)) {
        /* Short focused run: ASMR partition + long-video seek + search back + themes. */
        selftest_start(1);
    } else if (hb_fs_exists(TEST_MARKER)) {
        /* Keep the marker for the whole run: if the user leaves the app early
         * (or it crashes), the next launch runs the self-test again.  It is
         * removed on normal completion / timeout. */
        selftest_start(0);
    }

    draw_current(rn_fb(), hb_time_uptime_ms());
}

void hb_raw_frame(const hb_spoint_t *touch)
{
    uint32_t now = hb_time_uptime_ms();
    if (s_comment_notice[0] && (int32_t)(s_comment_notice_until - now) <= 0) {
        s_comment_notice[0] = 0;
        s_force_redraw = 1;
    }
    if (s_selftest_active && (!s_wake_poke_ms || (int32_t)(now - s_wake_poke_ms) >= 8000)) {
        self_test_wake_poke();
        s_wake_poke_ms = now;
    }
    if (s_selftest_active && s_test.shot_pending) {
        s_test.shot_pending = 0;
        hb_screenshot_take();
    }
    int x = touch ? touch->x : 0;
    int y = touch ? touch->y : 0;
    int down = touch ? touch->down : 0;
    if (s_selftest_active) selftest_tick(now, &x, &y, &down);

    handle_pointer(x, y, down, now);

    if (s_net) {
        net_poll_status(now);
        poll_feeds(now);
        poll_cover(now);
        cover_ensure(now);
        poll_login(now);
        poll_nav();
        wbi_time_poll(now);
        fav_poll(now);
        like_poll(now);
        coin_poll(now);
        comments_poll(now);
        comment_post_poll(now);
        avatars_poll(now);
        buvid_poll(now);
        profile_poll(now);
        profile_img_poll(now);
        profile_upl_poll(now);
        profile_follow_poll(now);
        upl_cover_poll(now);
        up_level_poll(now);
        poll_player(now);
        pump_player(now);
    }

    home_scroll_tick(now);

    /* Redraw policy: on events, on scroll, and at a calm cadence while something
     * is animating (loading spinner, playback progress, cover fetch). */
    int animating = 0;
    if (s_player.active) animating = 1;
    {
        int af = active_feed();
        if (af >= 0 && (s_feeds[af].loading || s_feeds[af].count == 0 || s_feeds[af].vel != 0)) animating = 1;
    }
    if (s_view == V_LOGIN && (s_qr_state == QR_LOADING || s_qr_state == QR_WAIT || s_qr_state == QR_SCANNED)) animating = 1;
    if (s_cov_kind != CK_NONE) animating = 1;
    if (s_view == V_USER) animating = 1;
    if (s_view == V_COMMENT_EDIT) animating = 1;
    if (s_view == V_LOGIN && s_logged_in) animating = 1;
    if (s_prof_msg[0] && (int32_t)(s_prof_msg_until - now) > 0) animating = 1;
    if (s_comment_notice[0] && (int32_t)(s_comment_notice_until - now) > 0) animating = 1;
    uint32_t redraw_gap = (s_view == V_PLAYER && s_player_title_scrolling) ? 80u : 160u;
    if (animating && now - s_last_paint_ms >= redraw_gap) s_force_redraw = 1;
    if (s_force_redraw) {
        draw_current(rn_fb(), now);
        s_force_redraw = 0;
        s_last_paint_ms = now;
    }
    (void)s_prev_online;
    (void)s_cover_deferred_ms;
}
