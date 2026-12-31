/*
 * flacdec - a small native FLAC frame decoder
 * Copyright (c) 2026 Sini
 * SPDX-License-Identifier: MIT
 *
 * Adapted for BiliMusic (iPod nano 7): memory-only input, no stdio/malloc,
 * errors returned to the caller, 16/24-bit stereo frames only.  The original
 * decoder's bitstream math is kept; the integration adds strict bounds checks
 * so a malformed DASH sample cannot hang the player UI or read past its buffer.
 */
#include "flacdec.h"

typedef struct {
    const uint8_t *buf;
    uint32_t size, pos;
    uint64_t bitbuf;
    int bitcnt;
    int err;
} BitReader;

static void br_init(BitReader *br, const uint8_t *buf, uint32_t size)
{
    br->buf = buf;
    br->size = size;
    br->pos = 0;
    br->bitbuf = 0;
    br->bitcnt = 0;
    br->err = 0;
}

static uint32_t br_read(BitReader *br, int n)
{
    if (n <= 0) return 0;
    if (br->err || n > 32) { br->err = 1; return 0; }
    while (br->bitcnt < n) {
        if (br->pos >= br->size) { br->err = 1; return 0; }
        br->bitbuf = (br->bitbuf << 8) | br->buf[br->pos++];
        br->bitcnt += 8;
    }
    br->bitcnt -= n;
    uint64_t mask = (n == 32) ? 0xffffffffULL : ((1ULL << n) - 1u);
    return (uint32_t)((br->bitbuf >> br->bitcnt) & mask);
}

static int32_t br_read_signed(BitReader *br, int n)
{
    if (n <= 0) return 0;
    uint32_t v = br_read(br, n);
    if (n < 32 && (v & (1u << (n - 1)))) v |= ~((1u << n) - 1u);
    return (int32_t)v;
}

static int br_unary(BitReader *br, uint32_t *out)
{
    uint32_t z = 0;
    for (;;) {
        if (br->err) return FLAC_E_EOF;
        uint32_t b = br_read(br, 1);
        if (br->err) return FLAC_E_EOF;
        if (b) break;
        z++;
        /* A legal Rice quotient is tiny for real audio; this catches corrupt
         * streams that would otherwise spend the whole frame reading zeroes. */
        if (z > 0x01000000u) { br->err = 1; return FLAC_E_RESIDUAL; }
    }
    *out = z;
    return FLAC_OK;
}

static int br_align(BitReader *br)
{
    int drop = br->bitcnt & 7;
    if (drop) br_read(br, drop);
    return br->err ? FLAC_E_EOF : FLAC_OK;
}

static int br_read_utf8(BitReader *br, uint64_t *out)
{
    uint32_t b = br_read(br, 8);
    if (br->err) return FLAC_E_EOF;
    uint64_t v;
    int extra;
    if ((b & 0x80u) == 0) { v = b; extra = 0; }
    else if ((b & 0xe0u) == 0xc0u) { v = b & 0x1fu; extra = 1; }
    else if ((b & 0xf0u) == 0xe0u) { v = b & 0x0fu; extra = 2; }
    else if ((b & 0xf8u) == 0xf0u) { v = b & 0x07u; extra = 3; }
    else if ((b & 0xfcu) == 0xf8u) { v = b & 0x03u; extra = 4; }
    else if ((b & 0xfeu) == 0xfcu) { v = b & 0x01u; extra = 5; }
    else if (b == 0xfeu) { v = 0; extra = 6; }
    else { br->err = 1; return FLAC_E_HEADER; }
    for (int i = 0; i < extra; i++) {
        uint32_t c = br_read(br, 8);
        if (br->err || (c & 0xc0u) != 0x80u) { br->err = 1; return FLAC_E_HEADER; }
        v = (v << 6) | (c & 0x3fu);
    }
    *out = v;
    return FLAC_OK;
}

int flac_parse_streaminfo(const uint8_t *b, flac_streaminfo_t *out)
{
    if (!b || !out) return FLAC_E_HEADER;
    uint64_t x = 0;
    for (int i = 10; i < 18; i++) x = (x << 8) | b[i];
    uint32_t sr = (uint32_t)(x >> 44) & 0xfffffu;
    uint32_t ch = (uint32_t)(x >> 41) & 7u;
    uint32_t bps = (uint32_t)(x >> 36) & 31u;
    out->min_blocksize = ((uint32_t)b[0] << 8) | b[1];
    out->max_blocksize = ((uint32_t)b[2] << 8) | b[3];
    out->sample_rate = sr;
    out->channels = ch + 1u;
    out->bps = bps + 1u;
    out->total_samples = x & 0xfffffffffull;
    if (!sr || out->channels < 1u || out->channels > 8u ||
        out->bps < 4u || out->bps > 32u)
        return FLAC_E_HEADER;
    return FLAC_OK;
}

static const uint32_t BS_TABLE[16] = {
    0, 192, 576, 1152, 2304, 4608, 0, 0,
    256, 512, 1024, 2048, 4096, 8192, 16384, 32768
};
static const uint32_t SR_TABLE[16] = {
    0, 88200, 176400, 192000, 8000, 16000, 22050, 24000,
    32000, 44100, 48000, 96000, 0, 0, 0, 0
};

static uint32_t decode_blocksize(BitReader *br, int code)
{
    if (code == 6) return br_read(br, 8) + 1u;
    if (code == 7) return br_read(br, 16) + 1u;
    return BS_TABLE[code & 15];
}

static uint32_t decode_samplerate(BitReader *br, int code)
{
    if (code == 12) return br_read(br, 8) * 1000u;
    if (code == 13) return br_read(br, 16);
    if (code == 14) return br_read(br, 16) * 10u;
    return SR_TABLE[code & 15];
}

static int decode_residual(BitReader *br, uint32_t blocksize, uint32_t pred_order,
                           int32_t *out)
{
    uint32_t method = br_read(br, 2);
    if (br->err || method > 1u) return FLAC_E_RESIDUAL;
    int param_bits = (method == 0u) ? 4 : 5;
    uint32_t escape = (method == 0u) ? 15u : 31u;
    uint32_t partition_order = br_read(br, 4);
    if (br->err) return FLAC_E_EOF;
    uint32_t partitions = 1u << partition_order;
    uint32_t psize = blocksize >> partition_order;
    if (!psize || (psize << partition_order) != blocksize || partitions > 65536u)
        return FLAC_E_RESIDUAL;
    if (psize < pred_order) return FLAC_E_RESIDUAL;
    uint32_t idx = pred_order;
    for (uint32_t p = 0; p < partitions; p++) {
        uint32_t param = br_read(br, param_bits);
        if (br->err) return FLAC_E_EOF;
        uint32_t count = (p == 0u) ? psize - pred_order : psize;
        if (idx + count > blocksize) return FLAC_E_RESIDUAL;
        if (param == escape) {
            uint32_t nb = br_read(br, 5);
            if (br->err || nb > 31u) return FLAC_E_RESIDUAL;
            if (!nb) {
                for (uint32_t i = 0; i < count; i++) out[idx++] = 0;
            } else {
                for (uint32_t i = 0; i < count; i++) {
                    out[idx++] = br_read_signed(br, (int)nb);
                    if (br->err) return FLAC_E_EOF;
                }
            }
        } else {
            for (uint32_t i = 0; i < count; i++) {
                uint32_t q;
                int rc = br_unary(br, &q);
                if (rc) return rc;
                if (param && q > (0xffffffffu >> param)) return FLAC_E_RESIDUAL;
                uint32_t r = param ? br_read(br, (int)param) : 0;
                if (br->err) return FLAC_E_EOF;
                uint32_t u = (q << param) | r;
                int64_t v = (int64_t)(u >> 1);
                if (u & 1u) v = -v - 1;
                out[idx++] = (int32_t)v;
            }
        }
    }
    return br->err ? FLAC_E_EOF : FLAC_OK;
}

static int decode_subframe(BitReader *br, uint32_t blocksize, int bps, int32_t *out)
{
    uint32_t zero = br_read(br, 1);
    uint32_t type = br_read(br, 6);
    uint32_t wasted = br_read(br, 1);
    if (br->err) return FLAC_E_EOF;
    uint32_t wbits = 0;
    if (wasted) {
        if (br_unary(br, &wbits) != FLAC_OK) return FLAC_E_SUBFRAME;
        wbits++;
    }
    if (zero != 0u) return FLAC_E_SUBFRAME;
    int eff_bps = bps - (int)wbits;
    if (eff_bps <= 0 || eff_bps > 32) return FLAC_E_SUBFRAME;

    if (type == 0u) {
        int32_t v = br_read_signed(br, eff_bps);
        for (uint32_t i = 0; i < blocksize; i++) out[i] = v;
    } else if (type == 1u) {
        for (uint32_t i = 0; i < blocksize; i++) {
            out[i] = br_read_signed(br, eff_bps);
            if (br->err) return FLAC_E_EOF;
        }
    } else if (type >= 8u && type <= 12u) {
        uint32_t order = type - 8u;
        if (order > blocksize) return FLAC_E_SUBFRAME;
        for (uint32_t i = 0; i < order; i++) {
            out[i] = br_read_signed(br, eff_bps);
            if (br->err) return FLAC_E_EOF;
        }
        int rc = decode_residual(br, blocksize, order, out);
        if (rc) return rc;
        for (uint32_t i = order; i < blocksize; i++) {
            int64_t s = 0;
            switch (order) {
                case 0: s = 0; break;
                case 1: s = out[i - 1u]; break;
                case 2: s = 2LL * out[i - 1u] - out[i - 2u]; break;
                case 3: s = 3LL * out[i - 1u] - 3LL * out[i - 2u] + out[i - 3u]; break;
                case 4: s = 4LL * out[i - 1u] - 6LL * out[i - 2u] +
                            4LL * out[i - 3u] - out[i - 4u]; break;
                default: return FLAC_E_SUBFRAME;
            }
            out[i] = (int32_t)((int64_t)out[i] + s);
        }
    } else if (type >= 32u) {
        uint32_t order = (type & 31u) + 1u;
        if (order > blocksize || order > 32u) return FLAC_E_SUBFRAME;
        for (uint32_t i = 0; i < order; i++) {
            out[i] = br_read_signed(br, eff_bps);
            if (br->err) return FLAC_E_EOF;
        }
        int qlp_prec = (int)br_read(br, 4) + 1;
        int qlp_shift = br_read_signed(br, 5);
        if (br->err) return FLAC_E_EOF;
        int32_t coef[32];
        for (uint32_t i = 0; i < order; i++) {
            coef[i] = br_read_signed(br, qlp_prec);
            if (br->err) return FLAC_E_EOF;
        }
        int rc = decode_residual(br, blocksize, order, out);
        if (rc) return rc;
        for (uint32_t i = order; i < blocksize; i++) {
            int64_t sum = 0;
            for (uint32_t j = 0; j < order; j++)
                sum += (int64_t)coef[j] * (int64_t)out[i - 1u - j];
            int64_t pred;
            if (qlp_shift >= 0) pred = sum >> qlp_shift;
            else pred = sum * ((int64_t)1 << (-qlp_shift));
            out[i] = (int32_t)((int64_t)out[i] + pred);
        }
    } else {
        return FLAC_E_SUBFRAME;
    }
    if (wbits) {
        for (uint32_t i = 0; i < blocksize; i++)
            out[i] = (int32_t)((uint32_t)out[i] << wbits);
    }
    return br->err ? FLAC_E_EOF : FLAC_OK;
}

int flac_decode_frame(const uint8_t *buf, uint32_t size,
                      const flac_streaminfo_t *si,
                      int32_t *ch0, int32_t *ch1,
                      uint32_t *nsamples, uint32_t *consumed)
{
    if (!buf || !si || !ch0 || !ch1 || !nsamples || !consumed || !size)
        return FLAC_E_HEADER;
    BitReader br;
    br_init(&br, buf, size);
    uint32_t sync = br_read(&br, 14);
    if (sync != 0x3ffeu) return FLAC_E_HEADER;
    br_read(&br, 1);                 /* reserved */
    uint32_t blocking = br_read(&br, 1);
    uint32_t bs_code = br_read(&br, 4);
    uint32_t sr_code = br_read(&br, 4);
    uint32_t ch_assign = br_read(&br, 4);
    uint32_t bps_code = br_read(&br, 3);
    br_read(&br, 1);                 /* reserved */
    if (br.err) return FLAC_E_EOF;
    uint64_t frame_or_sample = 0;
    if (br_read_utf8(&br, &frame_or_sample) != FLAC_OK) return FLAC_E_HEADER;
    (void)blocking; (void)frame_or_sample;

    uint32_t blocksize = decode_blocksize(&br, (int)bs_code);
    uint32_t sr = decode_samplerate(&br, (int)sr_code);
    br_read(&br, 8);                 /* header CRC8 */
    if (br.err) return FLAC_E_EOF;
    if (!blocksize || blocksize > FLAC_MAX_BLOCKSIZE) return FLAC_E_LIMIT;
    if (sr != 0u && sr != si->sample_rate) return FLAC_E_HEADER;

    int channels = (ch_assign < 8u) ? (int)ch_assign + 1 : 2;
    if (channels != 2) return FLAC_E_HEADER;
    if (ch_assign == 0u || ch_assign == 8u || ch_assign == 9u || ch_assign == 10u) {
        /* valid stereo assignments */
    } else if (ch_assign == 1u) {
        /* independent stereo */
    } else {
        return FLAC_E_HEADER;
    }

    uint32_t bps = si->bps;
    if (bps_code == 1u) bps = 8;
    else if (bps_code == 2u) bps = 12;
    else if (bps_code == 4u) bps = 16;
    else if (bps_code == 5u) bps = 20;
    else if (bps_code == 6u) bps = 24;
    else if (bps_code != 0u) return FLAC_E_HEADER;
    if (bps != si->bps || (bps != 16u && bps != 24u)) return FLAC_E_HEADER;

    int bps0 = (int)bps, bps1 = (int)bps;
    if (ch_assign == 8u) bps1++;
    else if (ch_assign == 9u) bps0++;
    else if (ch_assign == 10u) bps1++;

    int rc = decode_subframe(&br, blocksize, bps0, ch0);
    if (rc) return rc;
    rc = decode_subframe(&br, blocksize, bps1, ch1);
    if (rc) return rc;

    if (ch_assign == 8u) {
        for (uint32_t i = 0; i < blocksize; i++)
            ch1[i] = (int32_t)((int64_t)ch0[i] - (int64_t)ch1[i]);
    } else if (ch_assign == 9u) {
        for (uint32_t i = 0; i < blocksize; i++)
            ch0[i] = (int32_t)((int64_t)ch1[i] + (int64_t)ch0[i]);
    } else if (ch_assign == 10u) {
        for (uint32_t i = 0; i < blocksize; i++) {
            int64_t mid = (int64_t)ch0[i];
            int64_t side = ch1[i];
            mid = (mid << 1) | (side & 1);
            ch0[i] = (int32_t)((mid + side) >> 1);
            ch1[i] = (int32_t)((mid - side) >> 1);
        }
    }

    rc = br_align(&br);
    if (rc) return rc;
    br_read(&br, 16);                /* frame CRC16 (not validated) */
    if (br.err) return FLAC_E_EOF;
    *nsamples = blocksize;
    *consumed = br.pos;
    return FLAC_OK;
}
