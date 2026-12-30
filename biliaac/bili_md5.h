/* Compact RFC 1321 MD5, used only for Bilibili WBI request signatures.
 * One-shot; the inputs are tiny (a few hundred bytes). */
#ifndef BILI_MD5_H
#define BILI_MD5_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

static uint32_t bili_md5_rotl(uint32_t x, uint32_t n)
{
    return (x << n) | (x >> (32u - n));
}

static void bili_md5_block(uint32_t h[4], const uint8_t *p)
{
    static const uint32_t K[64] = {
        0xd76aa478u, 0xe8c7b756u, 0x242070dbu, 0xc1bdceeeu,
        0xf57c0fafu, 0x4787c62au, 0xa8304613u, 0xfd469501u,
        0x698098d8u, 0x8b44f7afu, 0xffff5bb1u, 0x895cd7beu,
        0x6b901122u, 0xfd987193u, 0xa679438eu, 0x49b40821u,
        0xf61e2562u, 0xc040b340u, 0x265e5a51u, 0xe9b6c7aau,
        0xd62f105du, 0x02441453u, 0xd8a1e681u, 0xe7d3fbc8u,
        0x21e1cde6u, 0xc33707d6u, 0xf4d50d87u, 0x455a14edu,
        0xa9e3e905u, 0xfcefa3f8u, 0x676f02d9u, 0x8d2a4c8au,
        0xfffa3942u, 0x8771f681u, 0x6d9d6122u, 0xfde5380cu,
        0xa4beea44u, 0x4bdecfa9u, 0xf6bb4b60u, 0xbebfbc70u,
        0x289b7ec6u, 0xeaa127fau, 0xd4ef3085u, 0x04881d05u,
        0xd9d4d039u, 0xe6db99e5u, 0x1fa27cf8u, 0xc4ac5665u,
        0xf4292244u, 0x432aff97u, 0xab9423a7u, 0xfc93a039u,
        0x655b59c3u, 0x8f0ccc92u, 0xffeff47du, 0x85845dd1u,
        0x6fa87e4fu, 0xfe2ce6e0u, 0xa3014314u, 0x4e0811a1u,
        0xf7537e82u, 0xbd3af235u, 0x2ad7d2bbu, 0xeb86d391u
    };
    static const uint8_t S[64] = {
        7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
        5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
        4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
        6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21
    };
    uint32_t m[16];
    for (int i = 0; i < 16; i++)
        m[i] = (uint32_t)p[i * 4] | ((uint32_t)p[i * 4 + 1] << 8) |
               ((uint32_t)p[i * 4 + 2] << 16) | ((uint32_t)p[i * 4 + 3] << 24);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f, g;
        if (i < 16) { f = (b & c) | (~b & d); g = (uint32_t)i; }
        else if (i < 32) { f = (d & b) | (~d & c); g = (5u * (uint32_t)i + 1u) & 15u; }
        else if (i < 48) { f = b ^ c ^ d; g = (3u * (uint32_t)i + 5u) & 15u; }
        else { f = c ^ (b | ~d); g = (7u * (uint32_t)i) & 15u; }
        uint32_t tmp = d;
        d = c;
        c = b;
        b = b + bili_md5_rotl(a + f + K[i] + m[g], S[i]);
        a = tmp;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
}

static void bili_md5_hex(const uint8_t *data, uint32_t len, char out[33])
{
    uint32_t h[4] = { 0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u };
    uint32_t i = 0;
    while (i + 64u <= len) {
        bili_md5_block(h, data + i);
        i += 64u;
    }
    uint8_t tail[128];
    uint32_t rem = len - i;
    if (rem) memcpy(tail, data + i, rem);
    tail[rem++] = 0x80;
    uint32_t padded = rem <= 56u ? 64u : 128u;
    while (rem < padded - 8u) tail[rem++] = 0;
    uint64_t bits = (uint64_t)len * 8u;
    for (int q = 0; q < 8; q++) tail[rem++] = (uint8_t)(bits >> (q * 8));
    bili_md5_block(h, tail);
    if (padded == 128u) bili_md5_block(h, tail + 64);
    static const char hex[] = "0123456789abcdef";
    uint8_t digest[16];
    for (int q = 0; q < 4; q++) {
        digest[q * 4] = (uint8_t)h[q];
        digest[q * 4 + 1] = (uint8_t)(h[q] >> 8);
        digest[q * 4 + 2] = (uint8_t)(h[q] >> 16);
        digest[q * 4 + 3] = (uint8_t)(h[q] >> 24);
    }
    for (int q = 0; q < 16; q++) {
        out[q * 2] = hex[digest[q] >> 4];
        out[q * 2 + 1] = hex[digest[q] & 15];
    }
    out[32] = 0;
}

#endif
