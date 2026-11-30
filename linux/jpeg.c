/*
 * Minimal baseline JPEG decoder. See jpeg.h.
 * IDCT is the integer "islow" algorithm from the IJG reference decoder.
 */
#include "jpeg.h"

#include <stdlib.h>
#include <string.h>

static const char *g_err = "";

const char *jpeg_error(void) { return g_err; }

#define FAIL(msg) do { g_err = (msg); return -1; } while (0)

static const uint8_t zigzag[64 + 16] = {
     0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63,
    /* padding so corrupt run lengths land somewhere harmless */
    63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63,
};

/* ---- Huffman tables ---- */

#define FAST_BITS 9

typedef struct {
    uint8_t  fast_len[1 << FAST_BITS];  /* 0 = not in fast table */
    uint8_t  fast_val[1 << FAST_BITS];
    int32_t  maxcode[18];               /* largest code of each length, -1 if none */
    int32_t  valoff[17];                /* index into vals for first code of length */
    uint8_t  vals[256];
    int      present;
} huff;

static int build_huff(huff *h, const uint8_t counts[16], const uint8_t *vals, int nvals) {
    memset(h, 0, sizeof(*h));
    memcpy(h->vals, vals, (size_t)nvals);
    int code = 0, k = 0;
    for (int len = 1; len <= 16; len++) {
        h->valoff[len] = k - code;
        if (counts[len - 1]) {
            for (int i = 0; i < counts[len - 1]; i++, k++, code++) {
                if (len <= FAST_BITS) {
                    int shift = FAST_BITS - len;
                    for (int j = 0; j < (1 << shift); j++) {
                        h->fast_len[(code << shift) | j] = (uint8_t)len;
                        h->fast_val[(code << shift) | j] = vals[k];
                    }
                }
            }
            h->maxcode[len] = code - 1;
        } else {
            h->maxcode[len] = -1;
        }
        if (code > (1 << len)) return -1;
        code <<= 1;
    }
    h->maxcode[17] = 0x7fffffff;
    h->present = 1;
    return 0;
}

/* ---- Bit reader ---- */

typedef struct {
    const uint8_t *p, *end;
    uint32_t bits;   /* left-aligned bit buffer */
    int nbits;
    int marker;      /* hit a marker: feed zeros */
} bitreader;

static inline void fill(bitreader *br) {
    while (br->nbits <= 24) {
        uint32_t b = 0;
        if (!br->marker && br->p < br->end) {
            b = *br->p;
            if (b == 0xFF) {
                uint8_t n = br->p + 1 < br->end ? br->p[1] : 0xD9;
                if (n == 0x00) {
                    br->p += 2;
                } else {
                    br->marker = 1;
                    b = 0;
                }
            } else {
                br->p++;
            }
        }
        br->bits |= b << (24 - br->nbits);
        br->nbits += 8;
    }
}

static inline int getbits(bitreader *br, int n) {
    if (n == 0) return 0;
    fill(br);
    int v = (int)(br->bits >> (32 - n));
    br->bits <<= n;
    br->nbits -= n;
    return v;
}

static inline int extend(int v, int n) {
    return v < (1 << (n - 1)) ? v - (1 << n) + 1 : v;
}

static inline int decode_huff(bitreader *br, const huff *h) {
    fill(br);
    int look = (int)(br->bits >> (32 - FAST_BITS));
    int len = h->fast_len[look];
    if (len) {
        br->bits <<= len;
        br->nbits -= len;
        return h->fast_val[look];
    }
    for (len = FAST_BITS + 1; len <= 16; len++) {
        int code = (int)(br->bits >> (32 - len));
        if (code <= h->maxcode[len]) {
            br->bits <<= len;
            br->nbits -= len;
            return h->vals[(code + h->valoff[len]) & 0xFF];
        }
    }
    return -1; /* corrupt */
}

/* ---- IDCT (IJG islow) ---- */

#define CONST_BITS 13
#define PASS1_BITS 2
#define DESCALE(x, n) (((x) + (1 << ((n) - 1))) >> (n))

#define F_0_298631336 2446
#define F_0_390180644 3196
#define F_0_541196100 4433
#define F_0_765366865 6270
#define F_0_899976223 7373
#define F_1_175875602 9633
#define F_1_501321110 12299
#define F_1_847759065 15137
#define F_1_961570560 16069
#define F_2_053119869 16819
#define F_2_562915447 20995
#define F_3_072711026 25172

static inline uint8_t clamp255(int v) {
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static void idct_block(const int *in, uint8_t *out, int stride) {
    int ws[64];
    int32_t tmp0, tmp1, tmp2, tmp3, tmp10, tmp11, tmp12, tmp13, z1, z2, z3, z4, z5;

    for (int c = 0; c < 8; c++) {
        const int *i = in + c;
        int *w = ws + c;
        if (!i[8] && !i[16] && !i[24] && !i[32] && !i[40] && !i[48] && !i[56]) {
            int dc = i[0] * (1 << PASS1_BITS);
            for (int r = 0; r < 8; r++) w[r * 8] = dc;
            continue;
        }
        z2 = i[16]; z3 = i[48];
        z1 = (z2 + z3) * F_0_541196100;
        tmp2 = z1 + z3 * -F_1_847759065;
        tmp3 = z1 + z2 * F_0_765366865;
        z2 = i[0]; z3 = i[32];
        tmp0 = (z2 + z3) * (1 << CONST_BITS);
        tmp1 = (z2 - z3) * (1 << CONST_BITS);
        tmp10 = tmp0 + tmp3; tmp13 = tmp0 - tmp3;
        tmp11 = tmp1 + tmp2; tmp12 = tmp1 - tmp2;

        tmp0 = i[56]; tmp1 = i[40]; tmp2 = i[24]; tmp3 = i[8];
        z1 = tmp0 + tmp3; z2 = tmp1 + tmp2; z3 = tmp0 + tmp2; z4 = tmp1 + tmp3;
        z5 = (z3 + z4) * F_1_175875602;
        tmp0 *= F_0_298631336; tmp1 *= F_2_053119869;
        tmp2 *= F_3_072711026; tmp3 *= F_1_501321110;
        z1 *= -F_0_899976223; z2 *= -F_2_562915447;
        z3 *= -F_1_961570560; z4 *= -F_0_390180644;
        z3 += z5; z4 += z5;
        tmp0 += z1 + z3; tmp1 += z2 + z4; tmp2 += z2 + z3; tmp3 += z1 + z4;

        const int sh = CONST_BITS - PASS1_BITS;
        w[0]  = DESCALE(tmp10 + tmp3, sh); w[56] = DESCALE(tmp10 - tmp3, sh);
        w[8]  = DESCALE(tmp11 + tmp2, sh); w[48] = DESCALE(tmp11 - tmp2, sh);
        w[16] = DESCALE(tmp12 + tmp1, sh); w[40] = DESCALE(tmp12 - tmp1, sh);
        w[24] = DESCALE(tmp13 + tmp0, sh); w[32] = DESCALE(tmp13 - tmp0, sh);
    }

    for (int r = 0; r < 8; r++) {
        const int *w = ws + r * 8;
        uint8_t *o = out + r * stride;
        const int sh = CONST_BITS + PASS1_BITS + 3;
        if (!w[1] && !w[2] && !w[3] && !w[4] && !w[5] && !w[6] && !w[7]) {
            uint8_t v = clamp255(DESCALE(w[0], PASS1_BITS + 3) + 128);
            memset(o, v, 8);
            continue;
        }
        z2 = w[2]; z3 = w[6];
        z1 = (z2 + z3) * F_0_541196100;
        tmp2 = z1 + z3 * -F_1_847759065;
        tmp3 = z1 + z2 * F_0_765366865;
        tmp0 = (w[0] + w[4]) * (1 << CONST_BITS);
        tmp1 = (w[0] - w[4]) * (1 << CONST_BITS);
        tmp10 = tmp0 + tmp3; tmp13 = tmp0 - tmp3;
        tmp11 = tmp1 + tmp2; tmp12 = tmp1 - tmp2;

        tmp0 = w[7]; tmp1 = w[5]; tmp2 = w[3]; tmp3 = w[1];
        z1 = tmp0 + tmp3; z2 = tmp1 + tmp2; z3 = tmp0 + tmp2; z4 = tmp1 + tmp3;
        z5 = (z3 + z4) * F_1_175875602;
        tmp0 *= F_0_298631336; tmp1 *= F_2_053119869;
        tmp2 *= F_3_072711026; tmp3 *= F_1_501321110;
        z1 *= -F_0_899976223; z2 *= -F_2_562915447;
        z3 *= -F_1_961570560; z4 *= -F_0_390180644;
        z3 += z5; z4 += z5;
        tmp0 += z1 + z3; tmp1 += z2 + z4; tmp2 += z2 + z3; tmp3 += z1 + z4;

        o[0] = clamp255(DESCALE(tmp10 + tmp3, sh) + 128);
        o[7] = clamp255(DESCALE(tmp10 - tmp3, sh) + 128);
        o[1] = clamp255(DESCALE(tmp11 + tmp2, sh) + 128);
        o[6] = clamp255(DESCALE(tmp11 - tmp2, sh) + 128);
        o[2] = clamp255(DESCALE(tmp12 + tmp1, sh) + 128);
        o[5] = clamp255(DESCALE(tmp12 - tmp1, sh) + 128);
        o[3] = clamp255(DESCALE(tmp13 + tmp0, sh) + 128);
        o[4] = clamp255(DESCALE(tmp13 - tmp0, sh) + 128);
    }
}

/* ---- Decoder ---- */

typedef struct {
    uint16_t qt[4][64];     /* quantisation tables, zigzag order */
    huff dc[4], ac[4];
    int qsel[3], id[3];
    int dcsel[3], acsel[3];
    int restart_interval;
    int have_sof;
} decoder;

static inline int be16(const uint8_t *p) { return (p[0] << 8) | p[1]; }

static int decode_block(bitreader *br, const huff *dc, const huff *ac, const uint16_t *q,
                        int *pred, int *coef) {
    memset(coef, 0, 64 * sizeof(int));
    int t = decode_huff(br, dc);
    if (t < 0 || t > 16) return -1;
    int diff = t ? extend(getbits(br, t), t) : 0;
    *pred += diff;
    coef[0] = *pred * q[0];
    for (int k = 1; k < 64;) {
        int rs = decode_huff(br, ac);
        if (rs < 0) return -1;
        int r = rs >> 4, s = rs & 15;
        if (s) {
            k += r;
            if (k > 63) return -1;
            coef[zigzag[k]] = extend(getbits(br, s), s) * q[k];
            k++;
        } else if (r == 15) {
            k += 16;
        } else {
            break; /* EOB */
        }
    }
    return 0;
}

static int ensure_planes(jpeg_image *img, int mcux, int mcuy) {
    for (int c = 0; c < img->ncomp; c++) {
        int pw = mcux * img->hs[c] * 8;
        int ph = mcuy * img->vs[c] * 8;
        size_t need = (size_t)pw * (size_t)ph;
        if (img->cap[c] < need) {
            uint8_t *p = realloc(img->plane[c], need);
            if (!p) return -1;
            img->plane[c] = p;
            img->cap[c] = need;
        }
        img->stride[c] = pw;
    }
    return 0;
}

static int decode_scan(decoder *d, jpeg_image *img, const uint8_t *p, const uint8_t *end,
                       const uint8_t **after) {
    int mcuw = img->hmax * 8, mcuh = img->vmax * 8;
    int mcux = (img->width + mcuw - 1) / mcuw;
    int mcuy = (img->height + mcuh - 1) / mcuh;
    if (ensure_planes(img, mcux, mcuy)) FAIL("out of memory");

    bitreader br = {p, end, 0, 0, 0};
    int pred[3] = {0, 0, 0};
    int coef[64];
    int restarts_left = d->restart_interval;

    for (int my = 0; my < mcuy; my++) {
        for (int mx = 0; mx < mcux; mx++) {
            if (d->restart_interval) {
                if (restarts_left == 0) {
                    /* Skip to the RSTn marker and resynchronise. */
                    const uint8_t *q = br.p;
                    while (q + 1 < end && !(q[0] == 0xFF && q[1] >= 0xD0 && q[1] <= 0xD7)) q++;
                    if (q + 1 >= end) FAIL("missing restart marker");
                    br.p = q + 2;
                    br.bits = 0; br.nbits = 0; br.marker = 0;
                    pred[0] = pred[1] = pred[2] = 0;
                    restarts_left = d->restart_interval;
                }
                restarts_left--;
            }
            for (int c = 0; c < img->ncomp; c++) {
                const huff *dc = &d->dc[d->dcsel[c]], *ac = &d->ac[d->acsel[c]];
                const uint16_t *q = d->qt[d->qsel[c]];
                for (int by = 0; by < img->vs[c]; by++) {
                    for (int bx = 0; bx < img->hs[c]; bx++) {
                        if (decode_block(&br, dc, ac, q, &pred[c], coef)) FAIL("corrupt entropy data");
                        int x = (mx * img->hs[c] + bx) * 8;
                        int y = (my * img->vs[c] + by) * 8;
                        idct_block(coef, img->plane[c] + (size_t)y * img->stride[c] + x, img->stride[c]);
                    }
                }
            }
        }
    }
    /* Find the next marker after the entropy data. */
    const uint8_t *q = br.p;
    while (q + 1 < end && !(q[0] == 0xFF && q[1] != 0x00 && !(q[1] >= 0xD0 && q[1] <= 0xD7))) q++;
    *after = q;
    return 0;
}

int jpeg_decode(const uint8_t *data, size_t len, jpeg_image *img) {
    decoder *d = calloc(1, sizeof(decoder));
    if (!d) FAIL("out of memory");
    const uint8_t *p = data, *end = data + len;
    int rc = -1, done = 0;

    if (len < 4 || p[0] != 0xFF || p[1] != 0xD8) { g_err = "not a JPEG"; goto out; }
    p += 2;

    while (!done) {
        while (p < end && *p != 0xFF) p++;       /* tolerate junk between segments */
        while (p < end && *p == 0xFF) p++;       /* fill bytes */
        if (p >= end) { g_err = "truncated"; goto out; }
        int m = *p++;
        if (m == 0xD9) break;                    /* EOI */
        if (m >= 0xD0 && m <= 0xD7) continue;    /* stray RST */
        if (p + 2 > end) { g_err = "truncated"; goto out; }
        int seglen = be16(p);
        if (seglen < 2 || p + seglen > end) { g_err = "bad segment length"; goto out; }
        const uint8_t *s = p + 2, *se = p + seglen;
        p = se;

        switch (m) {
        case 0xDB: /* DQT */
            while (s < se) {
                int pq = s[0] >> 4, tq = s[0] & 3;
                s++;
                for (int i = 0; i < 64; i++) {
                    if (pq) { d->qt[tq][i] = (uint16_t)be16(s); s += 2; }
                    else    { d->qt[tq][i] = *s++; }
                }
            }
            break;
        case 0xC4: /* DHT */
            while (s + 17 <= se) {
                int tc = s[0] >> 4, th = s[0] & 3;
                int n = 0;
                for (int i = 0; i < 16; i++) n += s[1 + i];
                if (n > 256 || s + 17 + n > se) { g_err = "bad DHT"; goto out; }
                huff *h = tc ? &d->ac[th] : &d->dc[th];
                if (build_huff(h, s + 1, s + 17, n)) { g_err = "bad huffman table"; goto out; }
                s += 17 + n;
            }
            break;
        case 0xDD: /* DRI */
            d->restart_interval = be16(s);
            break;
        case 0xC0: case 0xC1: { /* SOF0 baseline, SOF1 extended sequential */
            if (s[0] != 8) { g_err = "only 8-bit JPEG supported"; goto out; }
            img->height = be16(s + 1);
            img->width = be16(s + 3);
            img->ncomp = s[5];
            if (img->ncomp != 1 && img->ncomp != 3) { g_err = "unsupported component count"; goto out; }
            if (img->width <= 0 || img->height <= 0) { g_err = "bad dimensions"; goto out; }
            img->hmax = img->vmax = 1;
            for (int c = 0; c < img->ncomp; c++) {
                d->id[c] = s[6 + c * 3];
                img->hs[c] = s[7 + c * 3] >> 4;
                img->vs[c] = s[7 + c * 3] & 15;
                d->qsel[c] = s[8 + c * 3] & 3;
                if (img->hs[c] < 1 || img->hs[c] > 2 || img->vs[c] < 1 || img->vs[c] > 2) {
                    g_err = "unsupported sampling"; goto out;
                }
                if (img->hs[c] > img->hmax) img->hmax = img->hs[c];
                if (img->vs[c] > img->vmax) img->vmax = img->vs[c];
            }
            if (img->ncomp == 1) img->hs[0] = img->vs[0] = img->hmax = img->vmax = 1;
            d->have_sof = 1;
            break;
        }
        case 0xC2: case 0xC3: case 0xC5: case 0xC6: case 0xC7:
        case 0xC9: case 0xCA: case 0xCB: case 0xCD: case 0xCE: case 0xCF:
            g_err = "progressive/arithmetic/lossless JPEG not supported";
            goto out;
        case 0xDA: { /* SOS */
            if (!d->have_sof) { g_err = "SOS before SOF"; goto out; }
            int ns = s[0];
            if (ns != img->ncomp) { g_err = "non-interleaved scans not supported"; goto out; }
            for (int i = 0; i < ns; i++) {
                int cid = s[1 + i * 2], tables = s[2 + i * 2];
                int c = 0;
                while (c < img->ncomp && d->id[c] != cid) c++;
                if (c == img->ncomp) { g_err = "bad component id"; goto out; }
                d->dcsel[c] = tables >> 4 & 3;
                d->acsel[c] = tables & 3;
                if (!d->dc[d->dcsel[c]].present || !d->ac[d->acsel[c]].present) {
                    g_err = "missing huffman table"; goto out;
                }
            }
            const uint8_t *after;
            if (decode_scan(d, img, se, end, &after)) goto out;
            p = after;
            done = 1; /* single scan is all we support; ignore the rest */
            break;
        }
        default:
            break; /* APPn, COM, etc. */
        }
    }
    rc = d->have_sof && done ? 0 : -1;
    if (rc) g_err = "no image data";
out:
    free(d);
    return rc;
}

void jpeg_free(jpeg_image *img) {
    for (int c = 0; c < 3; c++) {
        free(img->plane[c]);
        img->plane[c] = NULL;
        img->cap[c] = 0;
    }
}
