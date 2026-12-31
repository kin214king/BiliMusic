/* Bilibili WBI signing for POST /x/v2/reply/add and GET player/playurl.
 *
 * The parameters are sorted by name, filtered like the web client, then
 * URL-encoded with encodeURIComponent semantics (space -> %20) and MD5'd with
 * the nav wbi_img mixin key.  Pure helper so it can be tested on the host.
 */
#ifndef BILI_WBI_H
#define BILI_WBI_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "bili_md5.h"

static void bwbi_append(char *out, int cap, const char *s)
{
    int n = (int)strlen(out);
    while (*s && n < cap - 1) out[n++] = *s++;
    out[n] = 0;
}

static void bwbi_pct_append(char *out, int cap, const char *s)
{
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        /* WBI's clean() removes these before encodeURIComponent. */
        if (c == '!' || c == '\'' || c == '(' || c == ')' || c == '*') continue;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            int n = (int)strlen(out);
            if (n >= cap - 2) break;
            out[n] = (char)c;
            out[n + 1] = 0;
        } else {
            int n = (int)strlen(out);
            if (n >= cap - 4) break;
            out[n++] = '%';
            out[n++] = hex[c >> 4];
            out[n++] = hex[c & 15];
            out[n] = 0;
        }
    }
}

static void bwbi_param(char *q, int cap, int *first, const char *key, const char *val)
{
    if (!*first) bwbi_append(q, cap, "&");
    *first = 0;
    bwbi_append(q, cap, key);
    bwbi_append(q, cap, "=");
    bwbi_pct_append(q, cap, val);
}

static int bili_wbi_sign(const char *csrf, const char *aid, const char *message,
                         const char *root, const char *parent, uint32_t wts,
                         const char *mixin_key, char out_hex[33])
{
    if (!csrf || !csrf[0] || !aid || !aid[0] || !message || !mixin_key || strlen(mixin_key) < 32)
        return 0;
    char q[1792];
    q[0] = 0;
    int first = 1;
    char ts[16];
    int tn = 0;
    uint32_t v = wts;
    char rev[16];
    do { rev[tn++] = (char)('0' + (v % 10u)); v /= 10u; } while (v && tn < 15);
    int n = 0;
    while (tn > 0) ts[n++] = rev[--tn];
    ts[n] = 0;

    /* Lexicographic order: csrf, message, oid, parent, plat, root, type, wts. */
    bwbi_param(q, sizeof q, &first, "csrf", csrf);
    bwbi_param(q, sizeof q, &first, "message", message);
    bwbi_param(q, sizeof q, &first, "oid", aid);
    if (root && root[0]) bwbi_param(q, sizeof q, &first, "parent", parent && parent[0] ? parent : root);
    bwbi_param(q, sizeof q, &first, "plat", "1");
    if (root && root[0]) bwbi_param(q, sizeof q, &first, "root", root);
    bwbi_param(q, sizeof q, &first, "type", "1");
    bwbi_param(q, sizeof q, &first, "wts", ts);
    if (strlen(q) + 40u >= sizeof q) return 0;
    for (int i = 0; i < 32; i++) {
        size_t l = strlen(q);
        q[l] = mixin_key[i];
        q[l + 1] = 0;
    }
    bili_md5_hex((const uint8_t *)q, (uint32_t)strlen(q), out_hex);
    return 1;
}

/* GET /x/player/wbi/playurl.  The query parameters are emitted in
 * lexicographic order (bvid, cid, fnval, fourk, qn, wts) before the mixin key,
 * which is what the WBI spec signs. */
static int bili_wbi_sign_playurl(const char *bvid, const char *cid,
                                 const char *fnval, const char *fourk,
                                 const char *qn, uint32_t wts,
                                 const char *mixin_key, char out_hex[33])
{
    if (!bvid || !cid || !cid[0] || !fnval || !fourk || !qn ||
        !mixin_key || strlen(mixin_key) < 32)
        return 0;
    char q[512];
    q[0] = 0;
    int first = 1;
    char ts[16];
    int tn = 0;
    uint32_t v = wts;
    char rev[16];
    do { rev[tn++] = (char)('0' + (v % 10u)); v /= 10u; } while (v && tn < 15);
    int n = 0;
    while (tn > 0) ts[n++] = rev[--tn];
    ts[n] = 0;

    bwbi_param(q, sizeof q, &first, "bvid", bvid);
    bwbi_param(q, sizeof q, &first, "cid", cid);
    bwbi_param(q, sizeof q, &first, "fnval", fnval);
    bwbi_param(q, sizeof q, &first, "fourk", fourk);
    bwbi_param(q, sizeof q, &first, "qn", qn);
    bwbi_param(q, sizeof q, &first, "wts", ts);
    if (strlen(q) + 40u >= sizeof q) return 0;
    for (int i = 0; i < 32; i++) {
        size_t l = strlen(q);
        q[l] = mixin_key[i];
        q[l + 1] = 0;
    }
    bili_md5_hex((const uint8_t *)q, (uint32_t)strlen(q), out_hex);
    return 1;
}

#endif
