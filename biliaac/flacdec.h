/* flacdec.h — small FLAC frame decoder for BiliMusic.
 *
 * Adapted from Sini0625/flacdec (MIT).  This version has no stdio, malloc or
 * exit(); it decodes one FLAC frame from an in-memory sample and reports an
 * error instead of aborting.
 */
#ifndef BILI_FLACDEC_H
#define BILI_FLACDEC_H

#include <stdint.h>
#include <stddef.h>

/* Bilibili Hi-Res FLAC commonly uses 4096/4608-sample frames.  Keep some
 * headroom without carrying the reference decoder's 64K-sample buffers. */
#define FLAC_MAX_BLOCKSIZE 8192

typedef struct {
    uint32_t min_blocksize;
    uint32_t max_blocksize;
    uint32_t sample_rate;
    uint32_t channels;
    uint32_t bps;
    uint64_t total_samples;
} flac_streaminfo_t;

enum {
    FLAC_OK = 0,
    FLAC_E_EOF = -1,
    FLAC_E_HEADER = -2,
    FLAC_E_SUBFRAME = -3,
    FLAC_E_RESIDUAL = -4,
    FLAC_E_LIMIT = -5
};

/* Parse the 34-byte STREAMINFO payload (without the 4-byte metadata header). */
int flac_parse_streaminfo(const uint8_t *si34, flac_streaminfo_t *out);

/* Decode one frame. ch0/ch1 must each hold FLAC_MAX_BLOCKSIZE int32_t values.
 * *nsamples receives the block size and *consumed the bytes used (the header,
 * subframes and trailing CRC16). */
int flac_decode_frame(const uint8_t *buf, uint32_t size,
                      const flac_streaminfo_t *si,
                      int32_t *ch0, int32_t *ch1,
                      uint32_t *nsamples, uint32_t *consumed);

#endif
