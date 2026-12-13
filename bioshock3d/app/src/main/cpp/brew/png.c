/*
 * Minimal PNG decoder (all colour types, bit depths 1-16, no interlace
 * support needed by the game but Adam7 is handled too). Output: RGBA8888.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "png.h"

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = abs(p - a), pb = abs(p - b), pc = abs(p - c);
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

static int unfilter(uint8_t *data, int w, int h, int bpp_bits, size_t avail)
{
    size_t stride = ((size_t)w * bpp_bits + 7) / 8;
    int bpp = (bpp_bits + 7) / 8;
    if (avail < (stride + 1) * h) return -1;
    uint8_t *prev = NULL;
    for (int y = 0; y < h; y++) {
        uint8_t *row = data + y * (stride + 1);
        int ft = row[0];
        uint8_t *cur = row + 1;
        for (size_t i = 0; i < stride; i++) {
            int a = i >= (size_t)bpp ? cur[i - bpp] : 0;
            int b = prev ? prev[i] : 0;
            int c = (prev && i >= (size_t)bpp) ? prev[i - bpp] : 0;
            switch (ft) {
            case 1: cur[i] = (uint8_t)(cur[i] + a); break;
            case 2: cur[i] = (uint8_t)(cur[i] + b); break;
            case 3: cur[i] = (uint8_t)(cur[i] + ((a + b) >> 1)); break;
            case 4: cur[i] = (uint8_t)(cur[i] + paeth(a, b, c)); break;
            default: break;
            }
        }
        prev = cur;
    }
    return 0;
}

static void expand(const uint8_t *src, int w, int h, int ct, int bd,
                   const uint8_t *pal, int npal, const uint8_t *trns, int ntrns,
                   uint8_t *out, int ox, int oy, int dx, int dy, int ow)
{
    int ch = ct == 0 ? 1 : ct == 2 ? 3 : ct == 3 ? 1 : ct == 4 ? 2 : 4;
    size_t stride = ((size_t)w * ch * bd + 7) / 8;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src + y * (stride + 1) + 1;
        for (int x = 0; x < w; x++) {
            uint32_t v[4] = { 0, 0, 0, 0 };
            for (int c = 0; c < ch; c++) {
                size_t bit = ((size_t)x * ch + c) * bd;
                uint32_t s;
                if (bd == 8) s = row[bit >> 3];
                else if (bd == 16) s = row[bit >> 3];          /* use high byte */
                else s = (row[bit >> 3] >> (8 - bd - (bit & 7))) & ((1u << bd) - 1);
                v[c] = s;
            }
            uint8_t r, g, b, a = 255;
            if (ct == 3) {
                int i = (int)v[0];
                r = i < npal ? pal[i * 3] : 0; g = i < npal ? pal[i * 3 + 1] : 0; b = i < npal ? pal[i * 3 + 2] : 0;
                if (trns && i < ntrns) a = trns[i];
            } else {
                uint32_t sc = (bd < 8) ? 255 / ((1u << bd) - 1) : 1;
                if (ct == 0 || ct == 4) {
                    r = g = b = (uint8_t)(v[0] * sc);
                    if (ct == 4) a = (uint8_t)v[1];
                    else if (trns && ntrns >= 2) {
                        uint32_t tv = ((uint32_t)trns[0] << 8) | trns[1];
                        if (bd == 16 ? (tv >> 8) == v[0] : tv == v[0]) a = 0;
                    }
                } else {
                    r = (uint8_t)v[0]; g = (uint8_t)v[1]; b = (uint8_t)v[2];
                    if (ct == 6) a = (uint8_t)v[3];
                    else if (trns && ntrns >= 6) {
                        if (bd == 8 && trns[1] == r && trns[3] == g && trns[5] == b) a = 0;
                        if (bd == 16 && trns[0] == r && trns[2] == g && trns[4] == b) a = 0;
                    }
                }
            }
            uint8_t *o = out + (((size_t)(oy + y * dy)) * ow + (ox + x * dx)) * 4;
            o[0] = r; o[1] = g; o[2] = b; o[3] = a;
        }
    }
}

int png_decode(const uint8_t *buf, size_t len, PngImage *img)
{
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    memset(img, 0, sizeof *img);
    if (len < 8 || memcmp(buf, sig, 8)) return -1;
    size_t p = 8;
    int w = 0, h = 0, bd = 0, ct = 0, il = 0;
    uint8_t pal[768]; int npal = 0;
    uint8_t trns[256]; int ntrns = 0;
    uint8_t *idat = NULL; size_t nidat = 0;
    while (p + 8 <= len) {
        uint32_t clen = be32(buf + p);
        const uint8_t *type = buf + p + 4;
        const uint8_t *d = buf + p + 8;
        if (p + 12 + clen > len) break;
        if (!memcmp(type, "IHDR", 4)) {
            w = (int)be32(d); h = (int)be32(d + 4); bd = d[8]; ct = d[9]; il = d[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            npal = (int)(clen / 3); if (npal > 256) npal = 256;
            memcpy(pal, d, npal * 3);
        } else if (!memcmp(type, "tRNS", 4)) {
            ntrns = (int)(clen > 256 ? 256 : clen);
            memcpy(trns, d, ntrns);
        } else if (!memcmp(type, "IDAT", 4)) {
            idat = (uint8_t *)realloc(idat, nidat + clen);
            memcpy(idat + nidat, d, clen);
            nidat += clen;
        } else if (!memcmp(type, "IEND", 4)) break;
        p += 12 + clen;
    }
    if (!w || !h || !idat || w > 8192 || h > 8192) { free(idat); return -1; }
    int ch = ct == 0 ? 1 : ct == 2 ? 3 : ct == 3 ? 1 : ct == 4 ? 2 : 4;
    int bpp_bits = ch * bd;
    size_t rawmax = ((size_t)w * bpp_bits + 7) / 8 * h + h + 64;
    if (il) rawmax = rawmax * 2 + 1024;
    uint8_t *raw = (uint8_t *)malloc(rawmax);
    uLongf rawlen = (uLongf)rawmax;
    if (uncompress(raw, &rawlen, idat, (uLong)nidat) != Z_OK) {
        /* tolerate trailing garbage: use streaming inflate */
        z_stream zs; memset(&zs, 0, sizeof zs);
        inflateInit(&zs);
        zs.next_in = idat; zs.avail_in = (uInt)nidat;
        zs.next_out = raw; zs.avail_out = (uInt)rawmax;
        inflate(&zs, Z_FINISH);
        rawlen = zs.total_out;
        inflateEnd(&zs);
    }
    free(idat);
    img->w = w; img->h = h;
    img->rgba = (uint8_t *)calloc((size_t)w * h, 4);
    if (!il) {
        if (unfilter(raw, w, h, bpp_bits, rawlen) == 0)
            expand(raw, w, h, ct, bd, pal, npal, ntrns ? trns : NULL, ntrns, img->rgba, 0, 0, 1, 1, w);
    } else {
        static const int sx[7] = { 0, 4, 0, 2, 0, 1, 0 }, sy[7] = { 0, 0, 4, 0, 2, 0, 1 };
        static const int dx[7] = { 8, 8, 4, 4, 2, 2, 1 }, dy[7] = { 8, 8, 8, 4, 4, 2, 2 };
        size_t off = 0;
        for (int pass = 0; pass < 7; pass++) {
            int pw = (w - sx[pass] + dx[pass] - 1) / dx[pass];
            int ph = (h - sy[pass] + dy[pass] - 1) / dy[pass];
            if (pw <= 0 || ph <= 0) continue;
            size_t stride = ((size_t)pw * bpp_bits + 7) / 8;
            if (off + (stride + 1) * ph > rawlen) break;
            unfilter(raw + off, pw, ph, bpp_bits, rawlen - off);
            expand(raw + off, pw, ph, ct, bd, pal, npal, ntrns ? trns : NULL, ntrns, img->rgba, sx[pass], sy[pass], dx[pass], dy[pass], w);
            off += (stride + 1) * ph;
        }
    }
    free(raw);
    return 0;
}

void png_free(PngImage *img)
{
    free(img->rgba);
    img->rgba = NULL;
}
