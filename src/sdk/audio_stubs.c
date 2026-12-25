/*
 * Native host THP/JpegDec baseline JPEG decoder and the uncalled ADXSTM_GetNumSctIbuf
 * symbol referenced by ADXT_GetIbufRemainTime in src/dol/adx/adx_tlk.c
 * (see fzero-gx-decomp/docs/PLATFORM_BOUNDARY.md).
 */

#include "dol/thp.h"
#include "sdk/sdk_internal.h"
#include "sofdec/adx_lib.h"

#include <dolphin/os/OSCache.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

s32 ADXSTM_GetNumSctIbuf(ADXStream *stream) {
    (void)stream;
    return 0;
}

/* ---------------------------------------------------------------- Baseline JPEG Decoder */

typedef struct FzgxJpegHuff {
    u8 valid;
    u8 vals[256];
    s32 maxcode[18];
    s32 valptr[17];
    u16 num_vals;
} FzgxJpegHuff;

typedef struct FzgxJpegComp {
    u8 id;
    u8 h;
    u8 v;
    u8 tq;
    u8 dc_tab;
    u8 ac_tab;
    s32 dc_pred;
} FzgxJpegComp;

typedef struct FzgxJpegBits {
    const u8 *p;
    u32 buf;
    s32 cnt;
    int eof;
} FzgxJpegBits;

static const u8 k_jpeg_zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

static float s_idct_cos[8][8];
static int s_idct_cos_init = 0;

static void jpeg_init_idct_table(void) {
    int u, x;
    if (s_idct_cos_init) {
        return;
    }
    for (u = 0; u < 8; u++) {
        float alpha = (u == 0) ? 0.35355339059f : 0.5f; /* 1/(2*sqrt(2)) : 1/2 */
        for (x = 0; x < 8; x++) {
            s_idct_cos[u][x] = alpha * cosf((float)(2 * x + 1) * (float)u * 3.14159265358979323846f / 16.0f);
        }
    }
    s_idct_cos_init = 1;
}

static inline u16 jpeg_be16(const u8 *p) {
    return (u16)(((u16)p[0] << 8) | (u16)p[1]);
}

static inline u8 jpeg_clamp_u8(int v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (u8)v;
}

static void jpeg_huff_build(FzgxJpegHuff *h, const u8 bits[16], const u8 *vals, u16 num_vals) {
    s32 code = 0;
    s32 k = 0;
    int len;
    memset(h, 0, sizeof(*h));
    if (num_vals > 256u) {
        num_vals = 256u;
    }
    memcpy(h->vals, vals, num_vals);
    h->num_vals = num_vals;
    for (len = 1; len <= 16; len++) {
        if (bits[len - 1] == 0) {
            h->maxcode[len] = -1;
            h->valptr[len] = 0;
        } else {
            h->valptr[len] = k - code;
            k += bits[len - 1];
            code += bits[len - 1];
            h->maxcode[len] = code - 1;
        }
        code <<= 1;
    }
    h->maxcode[17] = 0x7FFFFFFF;
    h->valid = 1;
}

static void jpeg_bits_refill(FzgxJpegBits *b) {
    while (b->cnt <= 24 && !b->eof) {
        u8 byte = *b->p++;
        if (byte == 0xFFu) {
            u8 next = *b->p++;
            if (next == 0x00u) {
                b->buf = (b->buf << 8) | 0xFFu;
                b->cnt += 8;
            } else if (next >= 0xD0u && next <= 0xD7u) {
                /* Restart marker encountered mid-refill; rewind so caller handles it cleanly. */
                b->p -= 2;
                b->eof = 1;
                break;
            } else {
                b->p -= 2;
                b->eof = 1;
                break;
            }
        } else {
            b->buf = (b->buf << 8) | (u32)byte;
            b->cnt += 8;
        }
    }
}

static inline u32 jpeg_bits_get(FzgxJpegBits *b, int n) {
    u32 v;
    if (n == 0) {
        return 0;
    }
    if (b->cnt < n) {
        jpeg_bits_refill(b);
    }
    if (b->cnt < n) {
        int shift = n - b->cnt;
        v = (b->cnt > 0) ? ((b->buf & ((1u << b->cnt) - 1u)) << shift) : 0u;
        b->cnt = 0;
        return v;
    }
    b->cnt -= n;
    v = (b->buf >> b->cnt) & ((1u << n) - 1u);
    return v;
}

static int jpeg_huff_decode(FzgxJpegBits *b, const FzgxJpegHuff *h) {
    s32 code = 0;
    int len;
    if (!h->valid) {
        return 0;
    }
    for (len = 1; len <= 16; len++) {
        code = (code << 1) | (s32)jpeg_bits_get(b, 1);
        if (code <= h->maxcode[len]) {
            s32 idx = code + h->valptr[len];
            if (idx >= 0 && idx < (s32)h->num_vals) {
                return (int)h->vals[idx];
            }
            return 0;
        }
    }
    return 0;
}

static inline s32 jpeg_extend(u32 v, int n) {
    if (n == 0) {
        return 0;
    }
    if (v < (1u << (n - 1))) {
        return (s32)v - (s32)((1u << n) - 1u);
    }
    return (s32)v;
}

static void jpeg_decode_block(FzgxJpegBits *b,
                              const FzgxJpegHuff *dc_huff,
                              const FzgxJpegHuff *ac_huff,
                              const u16 quant[64],
                              s32 *dc_pred,
                              u8 out[64]) {
    float coeff[64];
    float tmp[64];
    int s, k, y, x, u;

    memset(coeff, 0, sizeof(coeff));

    /* DC coefficient */
    s = jpeg_huff_decode(b, dc_huff);
    if (s > 0 && s <= 15) {
        *dc_pred += jpeg_extend(jpeg_bits_get(b, s), s);
    }
    coeff[0] = (float)(*dc_pred * (s32)quant[0]);

    /* AC coefficients */
    k = 1;
    while (k < 64) {
        int rs = jpeg_huff_decode(b, ac_huff);
        int run = (rs >> 4) & 0x0F;
        int size = rs & 0x0F;
        if (size == 0) {
            if (run == 15) {
                k += 16;
            } else {
                break; /* EOB */
            }
        } else {
            k += run;
            if (k >= 64) {
                break;
            }
            {
                s32 val = jpeg_extend(jpeg_bits_get(b, size), size);
                coeff[k_jpeg_zigzag[k]] = (float)(val * (s32)quant[k]);
            }
            k++;
        }
    }

    /* Separable 2D 8x8 IDCT: rows then columns */
    for (y = 0; y < 8; y++) {
        const float *row = &coeff[y * 8];
        for (x = 0; x < 8; x++) {
            float sum = 0.0f;
            for (u = 0; u < 8; u++) {
                sum += row[u] * s_idct_cos[u][x];
            }
            tmp[y * 8 + x] = sum;
        }
    }
    for (x = 0; x < 8; x++) {
        for (y = 0; y < 8; y++) {
            float sum = 0.0f;
            for (u = 0; u < 8; u++) {
                sum += tmp[u * 8 + x] * s_idct_cos[u][y];
            }
            out[y * 8 + x] = jpeg_clamp_u8((int)lroundf(sum + 128.0f));
        }
    }
}

typedef struct FzgxDecodedYCbCr {
    u32 width;
    u32 height;
    u8 *y_plane;
    u8 *cb_plane;
    u8 *cr_plane;
} FzgxDecodedYCbCr;

static void jpeg_free_decoded(FzgxDecodedYCbCr *img) {
    free(img->y_plane);
    free(img->cb_plane);
    free(img->cr_plane);
    memset(img, 0, sizeof(*img));
}

static int jpeg_decode_to_ycbcr(const u8 *data, FzgxDecodedYCbCr *out) {
    const u8 *p = data;
    u16 quant[4][64];
    FzgxJpegHuff dc_huff[4];
    FzgxJpegHuff ac_huff[4];
    FzgxJpegComp comps[3];
    u32 width = 0, height = 0;
    u32 num_comp = 0;
    u32 max_h = 1, max_v = 1;
    u32 rst_interval = 0;
    int got_sof = 0;
    int got_sos = 0;
    const u8 *scan_data = NULL;
    u32 c;

    memset(out, 0, sizeof(*out));
    memset(quant, 0, sizeof(quant));
    memset(dc_huff, 0, sizeof(dc_huff));
    memset(ac_huff, 0, sizeof(ac_huff));
    memset(comps, 0, sizeof(comps));

    if (p == NULL || p[0] != 0xFFu || p[1] != 0xD8u) {
        return 0;
    }
    p += 2;
    jpeg_init_idct_table();

    while (!got_sos) {
        u8 marker;
        u16 seg_len;
        while (*p != 0xFFu) {
            p++;
        }
        while (*p == 0xFFu) {
            p++;
        }
        marker = *p++;
        if (marker == 0xD9u || marker == 0x00u) {
            return 0;
        }
        if (marker == 0x01u || (marker >= 0xD0u && marker <= 0xD8u)) {
            continue;
        }
        seg_len = jpeg_be16(p);
        if (seg_len < 2u) {
            return 0;
        }
        {
            const u8 *seg = p + 2;
            const u8 *seg_end = p + seg_len;
            p = seg_end;

            if (marker == 0xDBu) { /* DQT */
                while (seg < seg_end) {
                    u8 pq_tq = *seg++;
                    u8 pq = (pq_tq >> 4) & 0x0Fu;
                    u8 tq = pq_tq & 0x0Fu;
                    int i;
                    if (tq >= 4u) {
                        return 0;
                    }
                    if (pq == 0u) {
                        if (seg + 64 > seg_end) return 0;
                        for (i = 0; i < 64; i++) {
                            quant[tq][i] = seg[i];
                        }
                        seg += 64;
                    } else {
                        if (seg + 128 > seg_end) return 0;
                        for (i = 0; i < 64; i++) {
                            quant[tq][i] = jpeg_be16(seg + i * 2);
                        }
                        seg += 128;
                    }
                }
            } else if (marker == 0xC4u) { /* DHT */
                while (seg < seg_end) {
                    u8 tc_th;
                    u8 tc, th;
                    u8 bits[16];
                    u16 total = 0;
                    int i;
                    if (seg + 17 > seg_end) return 0;
                    tc_th = *seg++;
                    tc = (tc_th >> 4) & 0x0Fu;
                    th = tc_th & 0x0Fu;
                    if (th >= 4u) return 0;
                    for (i = 0; i < 16; i++) {
                        bits[i] = seg[i];
                        total = (u16)(total + bits[i]);
                    }
                    seg += 16;
                    if (seg + total > seg_end) return 0;
                    jpeg_huff_build(tc == 0u ? &dc_huff[th] : &ac_huff[th], bits, seg, total);
                    seg += total;
                }
            } else if (marker == 0xDDu) { /* DRI */
                if (seg + 2 <= seg_end) {
                    rst_interval = jpeg_be16(seg);
                }
            } else if (marker == 0xC0u || marker == 0xC1u) { /* SOF0 / SOF1 */
                if (seg + 6 > seg_end) return 0;
                height = jpeg_be16(seg + 1);
                width = jpeg_be16(seg + 3);
                num_comp = seg[5];
                seg += 6;
                if (width == 0u || height == 0u || (num_comp != 1u && num_comp != 3u)) {
                    return 0;
                }
                if (seg + num_comp * 3u > seg_end) return 0;
                max_h = 1u;
                max_v = 1u;
                for (c = 0u; c < num_comp; c++) {
                    comps[c].id = seg[0];
                    comps[c].h = (seg[1] >> 4) & 0x0Fu;
                    comps[c].v = seg[1] & 0x0Fu;
                    comps[c].tq = seg[2] & 0x03u;
                    if (comps[c].h == 0u || comps[c].v == 0u || comps[c].h > 2u || comps[c].v > 2u) {
                        return 0;
                    }
                    if (comps[c].h > max_h) max_h = comps[c].h;
                    if (comps[c].v > max_v) max_v = comps[c].v;
                    seg += 3;
                }
                got_sof = 1;
            } else if (marker == 0xDAu) { /* SOS */
                u8 ns;
                u32 i;
                if (!got_sof || seg + 1 > seg_end) return 0;
                ns = *seg++;
                if (ns != num_comp || seg + ns * 2u > seg_end) return 0;
                for (i = 0u; i < ns; i++) {
                    u8 cs = seg[0];
                    u8 td_ta = seg[1];
                    seg += 2;
                    for (c = 0u; c < num_comp; c++) {
                        if (comps[c].id == cs) {
                            comps[c].dc_tab = (td_ta >> 4) & 0x03u;
                            comps[c].ac_tab = td_ta & 0x03u;
                            break;
                        }
                    }
                }
                scan_data = p;
                got_sos = 1;
            }
        }
    }

    {
        size_t px_count = (size_t)width * (size_t)height;
        u32 mcu_w = max_h * 8u;
        u32 mcu_h = max_v * 8u;
        u32 mcu_cols = (width + mcu_w - 1u) / mcu_w;
        u32 mcu_rows = (height + mcu_h - 1u) / mcu_h;
        u32 mcu_x, mcu_y;
        u32 mcu_done = 0u;
        FzgxJpegBits bits;

        out->width = width;
        out->height = height;
        out->y_plane = (u8 *)malloc(px_count);
        out->cb_plane = (u8 *)malloc(px_count);
        out->cr_plane = (u8 *)malloc(px_count);
        if (!out->y_plane || !out->cb_plane || !out->cr_plane) {
            jpeg_free_decoded(out);
            return 0;
        }
        memset(out->y_plane, 0, px_count);
        memset(out->cb_plane, 128, px_count);
        memset(out->cr_plane, 128, px_count);

        memset(&bits, 0, sizeof(bits));
        bits.p = scan_data;

        for (mcu_y = 0u; mcu_y < mcu_rows; mcu_y++) {
            for (mcu_x = 0u; mcu_x < mcu_cols; mcu_x++) {
                if (rst_interval != 0u && mcu_done > 0u && (mcu_done % rst_interval) == 0u) {
                    /* Align to byte boundary and skip 0xFF 0xD0..0xD7 restart marker. */
                    bits.buf = 0u;
                    bits.cnt = 0;
                    bits.eof = 0;
                    while (*bits.p == 0xFFu && bits.p[1] >= 0xD0u && bits.p[1] <= 0xD7u) {
                        bits.p += 2;
                        break;
                    }
                    for (c = 0u; c < num_comp; c++) {
                        comps[c].dc_pred = 0;
                    }
                }

                for (c = 0u; c < num_comp; c++) {
                    u8 *dst_plane = (c == 0u) ? out->y_plane : ((c == 1u) ? out->cb_plane : out->cr_plane);
                    u32 scale_x = max_h / comps[c].h;
                    u32 scale_y = max_v / comps[c].v;
                    u32 bv, bh;

                    for (bv = 0u; bv < comps[c].v; bv++) {
                        for (bh = 0u; bh < comps[c].h; bh++) {
                            u8 block[64];
                            u32 by, bx;
                            jpeg_decode_block(&bits,
                                              &dc_huff[comps[c].dc_tab],
                                              &ac_huff[comps[c].ac_tab],
                                              quant[comps[c].tq],
                                              &comps[c].dc_pred,
                                              block);

                            for (by = 0u; by < 8u; by++) {
                                u32 sy;
                                for (sy = 0u; sy < scale_y; sy++) {
                                    u32 py = mcu_y * mcu_h + (bv * 8u + by) * scale_y + sy;
                                    if (py >= height) {
                                        continue;
                                    }
                                    for (bx = 0u; bx < 8u; bx++) {
                                        u8 val = block[by * 8u + bx];
                                        u32 sx;
                                        for (sx = 0u; sx < scale_x; sx++) {
                                            u32 px = mcu_x * mcu_w + (bh * 8u + bx) * scale_x + sx;
                                            if (px < width) {
                                                dst_plane[(size_t)py * (size_t)width + (size_t)px] = val;
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
                mcu_done++;
            }
        }
    }
    return 1;
}

/* ---------------------------------------------------------------- THP / JpegDec API */

int JpegDecReadInfo(u8 *data, JpegInfo *info) {
    const u8 *p = data;
    if (info != NULL) {
        memset(info, 0, sizeof(*info));
    }
    if (p == NULL || info == NULL || p[0] != 0xFFu || p[1] != 0xD8u) {
        return 0;
    }
    p += 2;
    for (;;) {
        u8 marker;
        u16 seg_len;
        while (*p != 0xFFu) {
            p++;
        }
        while (*p == 0xFFu) {
            p++;
        }
        marker = *p++;
        if (marker == 0xD9u || marker == 0xDAu || marker == 0x00u) {
            return 0;
        }
        if (marker == 0x01u || (marker >= 0xD0u && marker <= 0xD8u)) {
            continue;
        }
        seg_len = jpeg_be16(p);
        if (seg_len < 2u) {
            return 0;
        }
        if (marker == 0xC0u || marker == 0xC1u) {
            const u8 *seg = p + 2;
            u8 num_comp;
            if (seg_len < 8u) {
                return 0;
            }
            info->height = jpeg_be16(seg + 1);
            info->width = jpeg_be16(seg + 3);
            num_comp = seg[5];
            info->format = 0u;
            if (num_comp == 3u && seg_len >= 17u) {
                u8 hv0 = seg[7];
                if (hv0 == 0x22u) {
                    info->format = 2u; /* 4:2:0 */
                } else if (hv0 == 0x21u) {
                    info->format = 1u; /* 4:2:2 */
                } else {
                    info->format = 0u; /* 4:4:4 */
                }
            }
            return (info->width > 0u && info->height > 0u) ? 1 : 0;
        }
        p += seg_len;
    }
}

int JpegDecReadHeader(JpegCtx *ctx, u8 *status, THPDecoder *work, u8 *data, JpegInfo *info) {
    JpegInfo local_info;
    if (ctx == NULL || work == NULL || data == NULL) {
        return 0;
    }
    if (info == NULL) {
        info = &local_info;
        memset(info, 0, sizeof(*info));
    }
    if (info->width == 0u || info->height == 0u) {
        if (JpegDecReadInfo(data, info) == 0) {
            return 0;
        }
    }
    memset(work, 0, sizeof(*work));
    work->ptr = data;
    work->width = info->width;
    work->height = info->height;
    work->format = (u8)info->format;
    ctx->data = data;
    ctx->dec = work;
    if (status != NULL) {
        status[0] = 0u;
    }
    return 1;
}

void JpegDecDecodeRGBA8(JpegCtx *handle, u8 *dst, u8 alpha) {
    FzgxDecodedYCbCr img;
    u32 tiles_x, tiles_y, ty, tx, py, px;

    if (handle == NULL || handle->data == NULL || dst == NULL) {
        return;
    }
    if (!jpeg_decode_to_ycbcr(handle->data, &img)) {
        return;
    }

    /* Swizzle to GameCube GX_TF_RGBA8: 4x4 tiles, 32 bytes AR + 32 bytes GB per tile. */
    tiles_x = (img.width + 3u) / 4u;
    tiles_y = (img.height + 3u) / 4u;
    for (ty = 0u; ty < tiles_y; ty++) {
        for (tx = 0u; tx < tiles_x; tx++) {
            u8 *tile_ar = dst + ((size_t)ty * (size_t)tiles_x + (size_t)tx) * 64u;
            u8 *tile_gb = tile_ar + 32u;
            for (py = 0u; py < 4u; py++) {
                u32 y_coord = ty * 4u + py;
                if (y_coord >= img.height) y_coord = img.height - 1u;
                for (px = 0u; px < 4u; px++) {
                    u32 x_coord = tx * 4u + px;
                    size_t src_idx;
                    float yf, cb, cr;
                    u8 r, g, b;
                    size_t off = (size_t)(py * 4u + px) * 2u;
                    if (x_coord >= img.width) x_coord = img.width - 1u;
                    src_idx = (size_t)y_coord * (size_t)img.width + (size_t)x_coord;
                    yf = (float)img.y_plane[src_idx];
                    cb = (float)img.cb_plane[src_idx] - 128.0f;
                    cr = (float)img.cr_plane[src_idx] - 128.0f;
                    r = jpeg_clamp_u8((int)lroundf(yf + 1.402f * cr));
                    g = jpeg_clamp_u8((int)lroundf(yf - 0.344136f * cb - 0.714136f * cr));
                    b = jpeg_clamp_u8((int)lroundf(yf + 1.772f * cb));
                    tile_ar[off + 0u] = alpha;
                    tile_ar[off + 1u] = r;
                    tile_gb[off + 0u] = g;
                    tile_gb[off + 1u] = b;
                }
            }
        }
    }

    jpeg_free_decoded(&img);
    DCStoreRange(dst, tiles_x * tiles_y * 64u);
}

static void jpeg_swizzle_i8(const u8 *src, u32 w, u32 h, u8 *dst) {
    u32 tiles_x = (w + 7u) / 8u;
    u32 tiles_y = (h + 3u) / 4u;
    u32 ty, tx, py, px;
    for (ty = 0u; ty < tiles_y; ty++) {
        for (tx = 0u; tx < tiles_x; tx++) {
            u8 *tile = dst + ((size_t)ty * (size_t)tiles_x + (size_t)tx) * 32u;
            for (py = 0u; py < 4u; py++) {
                u32 yc = ty * 4u + py;
                if (yc >= h) yc = h - 1u;
                for (px = 0u; px < 8u; px++) {
                    u32 xc = tx * 8u + px;
                    if (xc >= w) xc = w - 1u;
                    tile[py * 8u + px] = src[(size_t)yc * (size_t)w + (size_t)xc];
                }
            }
        }
    }
    DCStoreRange(dst, tiles_x * tiles_y * 32u);
}

void JpegDecDecodeYUVPlanes(JpegCtx *handle, u8 *tileY, u8 *tileU, u8 *tileV) {
    FzgxDecodedYCbCr img;
    if (handle == NULL || handle->data == NULL) {
        return;
    }
    if (!jpeg_decode_to_ycbcr(handle->data, &img)) {
        return;
    }
    if (tileY != NULL) {
        jpeg_swizzle_i8(img.y_plane, img.width, img.height, tileY);
    }
    if (tileU != NULL) {
        jpeg_swizzle_i8(img.cb_plane, img.width, img.height, tileU);
    }
    if (tileV != NULL) {
        jpeg_swizzle_i8(img.cr_plane, img.width, img.height, tileV);
    }
    jpeg_free_decoded(&img);
}

void JpegDecDecodeYUY2(JpegCtx *handle, u8 *dst, u32 width, u32 height) {
    FzgxDecodedYCbCr img;
    u32 y, x;
    if (handle == NULL || handle->data == NULL || dst == NULL) {
        return;
    }
    if (!jpeg_decode_to_ycbcr(handle->data, &img)) {
        return;
    }
    if (width == 0u) width = img.width;
    if (height == 0u) height = img.height;
    for (y = 0u; y < height && y < img.height; y++) {
        for (x = 0u; x + 1u < width && x + 1u < img.width; x += 2u) {
            size_t i0 = (size_t)y * (size_t)img.width + (size_t)x;
            size_t i1 = i0 + 1u;
            size_t out_off = ((size_t)y * (size_t)width + (size_t)x) * 2u;
            dst[out_off + 0u] = img.y_plane[i0];
            dst[out_off + 1u] = (u8)(((u32)img.cb_plane[i0] + (u32)img.cb_plane[i1]) >> 1);
            dst[out_off + 2u] = img.y_plane[i1];
            dst[out_off + 3u] = (u8)(((u32)img.cr_plane[i0] + (u32)img.cr_plane[i1]) >> 1);
        }
    }
    jpeg_free_decoded(&img);
    DCStoreRange(dst, width * height * 2u);
}
