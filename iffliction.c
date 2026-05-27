/*
 * iffliction.c - implementation of the iffliction library.
 *
 * Code is consolidated from the standalone tools:
 *   - ddd-iff/{checkiff,iff2png}.c
 *   - magicwb/{mwbcheck,infopng}.c
 *   - newicons/{newiconchk,newicons2png}.c
 *   - glowicons/{glowiconchk,glowicon2png}.c
 *
 * All internal helpers are prefixed _iffliction_*. Public API is in
 * iffliction.h.
 */

#include "iffliction.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <png.h>

/* ========================================================================== */
/* Error reporting                                                            */
/* ========================================================================== */

static char _iffliction_err[512];

static void _iffliction_set_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(_iffliction_err, sizeof(_iffliction_err), fmt, ap);
    va_end(ap);
}

static void _iffliction_clear_error(void) {
    _iffliction_err[0] = 0;
}

const char *iffliction_last_error(void) {
    return _iffliction_err[0] ? _iffliction_err : NULL;
}

/* ========================================================================== */
/* Big-endian readers                                                         */
/* ========================================================================== */

static uint16_t _iffliction_be16(const uint8_t *p) {
    return (uint16_t)((p[0] << 8) | p[1]);
}
static uint32_t _iffliction_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

/* ========================================================================== */
/* File slurp                                                                 */
/* ========================================================================== */

static uint8_t *_iffliction_slurp(const char *path, long *out_size) {
    FILE *f = fopen(path, "rb");
    if (!f) { _iffliction_set_error("cannot open '%s'", path); return NULL; }
    if (fseek(f, 0, SEEK_END) != 0) {
        _iffliction_set_error("seek failed on '%s'", path);
        fclose(f); return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        _iffliction_set_error("ftell failed on '%s'", path);
        fclose(f); return NULL;
    }
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = (uint8_t *)malloc((size_t)(sz > 0 ? sz : 1));
    if (!buf) {
        _iffliction_set_error("out of memory reading '%s'", path);
        fclose(f); return NULL;
    }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        _iffliction_set_error("short read on '%s'", path);
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    *out_size = sz;
    return buf;
}

/* ========================================================================== */
/* Classic .info layout constants                                             */
/* ========================================================================== */

#define DO_HEADER_SIZE  0x4E
#define DO_MAGIC        0x00
#define DO_VERSION      0x02
#define GA_FLAGS        0x0C
#define GA_GADGETRENDER 0x12   /* per newiconchk (boolean) */
#define GA_SELECTRENDER 0x16
#define DO_TYPE         0x30
#define DO_DEFAULTTOOL  0x32
#define DO_TOOLTYPES    0x36
#define DO_DRAWERDATA   0x42

/* mwbcheck used the alternate ga_GadgetRender at 0x16; both layouts
 * point at the same image. Treat any non-zero APTR-flag at GA_GADGETRENDER
 * as "image present". */

#define IMG_HEADER_SIZE 20
#define IMG_WIDTH_OFF   0x04
#define IMG_HEIGHT_OFF  0x06
#define IMG_DEPTH_OFF   0x08
#define DRAWERDATA_SIZE 56

/* Standard MagicWB 8-color palette; pen 0 is the WB background -> transparent */
static const uint8_t _iffliction_mwb_pal[8][3] = {
    {0x95, 0x95, 0x95},
    {0x00, 0x00, 0x00},
    {0xFF, 0xFF, 0xFF},
    {0x3B, 0x67, 0xA3},
    {0x7B, 0x7B, 0x7B},
    {0xAF, 0xAF, 0xAF},
    {0xAA, 0xAA, 0xAA},
    {0x66, 0x66, 0x66},
};

/* Returns 1 if the buffer starts with a valid classic-icon magic. */
static int _iffliction_is_classic_info(const uint8_t *buf, long fsize) {
    if (fsize < DO_HEADER_SIZE) return 0;
    return _iffliction_be16(buf + DO_MAGIC) == 0xE310;
}

/* Compute the byte size of one classic planar Image (header + bitmap).
 * Returns -1 on overflow / corrupt. */
static long _iffliction_image_size(const uint8_t *buf, long fsize, long off) {
    if (off + IMG_HEADER_SIZE > fsize) return -1;
    uint32_t w = _iffliction_be16(buf + off + IMG_WIDTH_OFF);
    uint32_t h = _iffliction_be16(buf + off + IMG_HEIGHT_OFF);
    uint32_t d = _iffliction_be16(buf + off + IMG_DEPTH_OFF);
    if (w == 0 || h == 0 || d == 0 || d > 8) return -1;
    size_t bpr = (((size_t)w + 15) / 16) * 2;
    long total = IMG_HEADER_SIZE + (long)(bpr * (size_t)h * (size_t)d);
    if (off + total > fsize) return -1;
    return total;
}

/* Decode one classic planar Image at `off` into RGBA using the MagicWB
 * palette. *next_off receives the offset just past the image. */
static uint8_t *_iffliction_decode_classic_image(const uint8_t *buf, long fsize,
                                                 long off, uint32_t *w,
                                                 uint32_t *h, long *next_off) {
    if (off + IMG_HEADER_SIZE > fsize) return NULL;
    uint32_t width  = _iffliction_be16(buf + off + IMG_WIDTH_OFF);
    uint32_t height = _iffliction_be16(buf + off + IMG_HEIGHT_OFF);
    uint32_t depth  = _iffliction_be16(buf + off + IMG_DEPTH_OFF);
    if (width == 0 || height == 0 || depth == 0 || depth > 8) return NULL;
    size_t bytes_per_row   = (((size_t)width + 15) / 16) * 2;
    size_t bytes_per_plane = bytes_per_row * height;
    long   bitmap_off      = off + IMG_HEADER_SIZE;
    if (bitmap_off + (long)(bytes_per_plane * depth) > fsize) return NULL;
    const uint8_t *planes = buf + bitmap_off;
    uint8_t *rgba = (uint8_t *)malloc((size_t)width * height * 4);
    if (!rgba) return NULL;
    for (uint32_t y = 0; y < height; y++) {
        for (uint32_t x = 0; x < width; x++) {
            uint32_t index = 0;
            for (uint32_t p = 0; p < depth; p++) {
                size_t bidx = p * bytes_per_plane
                            + (size_t)y * bytes_per_row + (x >> 3);
                uint8_t bit = (planes[bidx] >> (7 - (x & 7))) & 1;
                index |= (uint32_t)bit << p;
            }
            if (index > 7) index = 7;
            uint8_t *px = rgba + ((size_t)y * width + x) * 4;
            px[0] = _iffliction_mwb_pal[index][0];
            px[1] = _iffliction_mwb_pal[index][1];
            px[2] = _iffliction_mwb_pal[index][2];
            px[3] = (index == 0) ? 0 : 255;
        }
    }
    *w = width;
    *h = height;
    *next_off = bitmap_off + (long)(bytes_per_plane * depth);
    return rgba;
}

/* ========================================================================== */
/* GlowIcons (FORM ICON appended to .info)                                    */
/* ========================================================================== */

static int _iffliction_find_form_icon(const uint8_t *buf, long fsize,
                                      long *form_off) {
    for (long i = DO_HEADER_SIZE; i + 12 <= fsize; i++) {
        if (memcmp(buf + i, "FORM", 4) == 0 &&
            memcmp(buf + i + 8, "ICON", 4) == 0) {
            *form_off = i;
            return 1;
        }
    }
    return 0;
}

typedef struct {
    int      have_face;
    int      width, height;
    int      n_imag;
    long     imag_off[2];
    uint32_t imag_size[2];
} _iffliction_glow_meta;

static int _iffliction_parse_glow(const uint8_t *buf, long fsize,
                                  _iffliction_glow_meta *m) {
    memset(m, 0, sizeof(*m));
    long form_off;
    if (!_iffliction_find_form_icon(buf, fsize, &form_off)) return 0;
    uint32_t form_size = _iffliction_be32(buf + form_off + 4);
    long form_end = form_off + 8 + (long)form_size;
    if (form_end > fsize) return -1;
    long off = form_off + 12;
    while (off + 8 <= form_end) {
        const uint8_t *type = buf + off;
        uint32_t csize = _iffliction_be32(buf + off + 4);
        off += 8;
        if (off + (long)csize > form_end) return -1;
        if (memcmp(type, "FACE", 4) == 0 && csize >= 6) {
            m->have_face = 1;
            m->width  = buf[off + 0] + 1;
            m->height = buf[off + 1] + 1;
        } else if (memcmp(type, "IMAG", 4) == 0 && m->n_imag < 2) {
            m->imag_off[m->n_imag]  = off;
            m->imag_size[m->n_imag] = csize;
            m->n_imag++;
        }
        off += csize;
        if (csize & 1) off++;
    }
    return (m->have_face && m->n_imag > 0) ? 1 : 0;
}

/* Byte-level PackBits (ByteRun1) decompression. */
static int _iffliction_packbits(const uint8_t *in, size_t in_len,
                                uint8_t *out, size_t out_len) {
    size_t ip = 0, op = 0;
    while (ip < in_len) {
        int n = (int8_t)in[ip++];
        if (n >= 0) {
            size_t cnt = (size_t)n + 1;
            if (ip + cnt > in_len || op + cnt > out_len) return 0;
            memcpy(out + op, in + ip, cnt);
            ip += cnt; op += cnt;
        } else if (n != -128) {
            size_t cnt = (size_t)(-n) + 1;
            if (ip >= in_len || op + cnt > out_len) return 0;
            memset(out + op, in[ip], cnt);
            ip++; op += cnt;
        }
    }
    return op == out_len;
}

/* Bit-stream RLE used inside GlowIcon IMAG image data. */
static int _iffliction_decode_rle_image(const uint8_t *in, size_t in_len,
                                        int depth, size_t npix, uint8_t *out) {
    size_t total_bits = in_len * 8;
    size_t pos = 0, op = 0;
    while (op < npix) {
        if (pos + 8 > total_bits) return 0;
        uint8_t cmd = 0;
        for (int k = 0; k < 8; k++)
            cmd = (uint8_t)((cmd << 1) |
                  ((in[(pos+k)>>3] >> (7 - ((pos+k)&7))) & 1));
        pos += 8;
        size_t cnt;
        int is_run;
        if (cmd >= 128) { is_run = 1; cnt = 257u - cmd; }
        else            { is_run = 0; cnt = (size_t)cmd + 1; }
        if (op + cnt > npix) cnt = npix - op;
        int reads = is_run ? 1 : (int)cnt;
        if (pos + (size_t)reads * depth > total_bits) return 0;
        if (is_run) {
            uint32_t v = 0;
            for (int k = 0; k < depth; k++)
                v = (v << 1) | ((in[(pos+k)>>3] >> (7-((pos+k)&7))) & 1);
            pos += depth;
            memset(out + op, (uint8_t)v, cnt);
            op += cnt;
        } else {
            for (size_t i = 0; i < cnt; i++) {
                uint32_t v = 0;
                for (int k = 0; k < depth; k++)
                    v = (v << 1) | ((in[(pos+k)>>3] >> (7-((pos+k)&7))) & 1);
                pos += depth;
                out[op++] = (uint8_t)v;
            }
        }
    }
    return 1;
}

static uint8_t *_iffliction_decode_glow_imag(const uint8_t *body, uint32_t size,
                                             int width, int height,
                                             uint8_t **shared_pal,
                                             int *shared_ncolors) {
    if (size < 10) return NULL;
    uint8_t transparent_color = body[0];
    int ncolors = body[1] + 1;
    uint8_t flags = body[2];
    uint8_t img_comp = body[3];
    uint8_t pal_comp = body[4];
    int depth = body[5];
    uint32_t img_size = (uint32_t)_iffliction_be16(body + 6) + 1;
    uint32_t pal_size = (uint32_t)_iffliction_be16(body + 8) + 1;
    if (depth < 1 || depth > 8) return NULL;
    int has_img = (flags & 0x01) ? 1 : 0;
    int has_pal = (flags & 0x02) ? 1 : 0;
    int transp  = 1;  /* the 0x04 bit is unreliable in the wild */
    if (!has_img) img_size = 0;
    if (!has_pal) pal_size = 0;
    if (10u + img_size + pal_size > size) return NULL;

    const uint8_t *img_in = body + 10;
    const uint8_t *pal_in = body + 10 + img_size;
    size_t npix = (size_t)width * height;
    uint8_t *idx = (uint8_t *)malloc(npix);
    if (!idx) return NULL;

    if (has_img) {
        if (img_comp == 1) {
            if (!_iffliction_decode_rle_image(img_in, img_size, depth,
                                              npix, idx)) {
                free(idx); return NULL;
            }
        } else if (img_comp == 0) {
            size_t total_bits = (size_t)img_size * 8;
            if (npix * (size_t)depth > total_bits) { free(idx); return NULL; }
            for (size_t i = 0; i < npix; i++) {
                size_t bp = i * (size_t)depth;
                uint32_t v = 0;
                for (int k = 0; k < depth; k++)
                    v = (v << 1) |
                        ((img_in[(bp+k)>>3] >> (7-((bp+k)&7))) & 1);
                idx[i] = (uint8_t)v;
            }
        } else { free(idx); return NULL; }
    } else memset(idx, 0, npix);

    uint8_t *pal = NULL;
    int pal_ncolors = ncolors;
    if (has_pal) {
        pal = (uint8_t *)malloc((size_t)ncolors * 3);
        if (!pal) { free(idx); return NULL; }
        if (pal_comp == 1) {
            if (!_iffliction_packbits(pal_in, pal_size, pal,
                                      (size_t)ncolors * 3)) {
                free(idx); free(pal); return NULL;
            }
        } else if (pal_comp == 0) {
            if (pal_size < (uint32_t)ncolors * 3) {
                free(idx); free(pal); return NULL;
            }
            memcpy(pal, pal_in, (size_t)ncolors * 3);
        } else { free(idx); free(pal); return NULL; }
        free(*shared_pal);
        *shared_pal = (uint8_t *)malloc((size_t)ncolors * 3);
        if (*shared_pal) {
            memcpy(*shared_pal, pal, (size_t)ncolors * 3);
            *shared_ncolors = ncolors;
        }
    } else {
        if (!*shared_pal) { free(idx); return NULL; }
        pal_ncolors = *shared_ncolors;
        pal = (uint8_t *)malloc((size_t)pal_ncolors * 3);
        if (!pal) { free(idx); return NULL; }
        memcpy(pal, *shared_pal, (size_t)pal_ncolors * 3);
    }

    uint8_t *rgba = (uint8_t *)malloc(npix * 4);
    if (!rgba) { free(idx); free(pal); return NULL; }
    for (size_t i = 0; i < npix; i++) {
        uint8_t ci = idx[i];
        if (ci >= pal_ncolors) ci = 0;
        uint8_t *px = rgba + i * 4;
        px[0] = pal[ci*3 + 0];
        px[1] = pal[ci*3 + 1];
        px[2] = pal[ci*3 + 2];
        px[3] = (transp && ci == transparent_color) ? 0 : 255;
    }
    free(idx);
    free(pal);
    return rgba;
}

/* ========================================================================== */
/* NewIcons (image data inside ToolTypes "IM1=" / "IM2=" lines)               */
/* ========================================================================== */

#define IFFLICTION_NEW_MAX_LINES 512

typedef struct {
    const uint8_t *ptr;
    size_t         len;
} _iffliction_line;

typedef struct {
    _iffliction_line lines[IFFLICTION_NEW_MAX_LINES];
    int count;
} _iffliction_lineset;

typedef struct {
    uint8_t bits[16384];
    size_t  nbits;
    size_t  pos;
} _iffliction_bs;

static void _iffliction_bs_reset(_iffliction_bs *bs) { bs->nbits = 0; bs->pos = 0; }

static int _iffliction_bs_push7(_iffliction_bs *bs, uint8_t val) {
    if (bs->nbits + 7 > sizeof(bs->bits)) return 0;
    for (int i = 6; i >= 0; i--) bs->bits[bs->nbits++] = (val >> i) & 1;
    return 1;
}
static int _iffliction_bs_push_zeros(_iffliction_bs *bs, size_t n) {
    if (bs->nbits + n > sizeof(bs->bits)) return 0;
    while (n--) bs->bits[bs->nbits++] = 0;
    return 1;
}
static long _iffliction_bs_read(_iffliction_bs *bs, int k) {
    if (bs->pos + (size_t)k > bs->nbits) return -1;
    long v = 0;
    for (int i = 0; i < k; i++) v = (v << 1) | bs->bits[bs->pos++];
    return v;
}

static int _iffliction_decode_newicons_line(_iffliction_bs *bs,
                                            const uint8_t *line, size_t len) {
    _iffliction_bs_reset(bs);
    for (size_t i = 0; i < len; i++) {
        uint8_t c = line[i];
        if (c >= 0x20 && c <= 0x6F) {
            if (!_iffliction_bs_push7(bs, (uint8_t)(c - 0x20))) return 0;
        } else if (c >= 0xA1 && c <= 0xD0) {
            if (!_iffliction_bs_push7(bs, (uint8_t)(c - 0xA1 + 0x50))) return 0;
        } else if (c >= 0xD1) {
            size_t runs = (size_t)(c - 0xD1 + 1);
            if (!_iffliction_bs_push_zeros(bs, runs * 7)) return 0;
        } else break;
    }
    return 1;
}

static uint8_t *_iffliction_decode_newicon(const _iffliction_line *lines,
                                           int nlines, uint32_t *out_w,
                                           uint32_t *out_h) {
    if (nlines < 1 || lines[0].len < 5) return NULL;
    const uint8_t *h = lines[0].ptr;
    int transparent = (h[0] == 'B');
    uint32_t width  = (uint32_t)(h[1] - 0x21);
    uint32_t height = (uint32_t)(h[2] - 0x21);
    uint32_t colors = (uint32_t)(((h[3] - 0x21) << 6) + (h[4] - 0x21));
    if (width == 0 || width > 256 || height == 0 || height > 256 ||
        colors == 0 || colors > 256) return NULL;

    _iffliction_bs bs;
    if (!_iffliction_decode_newicons_line(&bs, lines[0].ptr + 5,
                                          lines[0].len - 5)) return NULL;

    uint8_t *pal = (uint8_t *)malloc((size_t)colors * 3);
    if (!pal) return NULL;
    int line_idx = 0;
    size_t need = (size_t)colors * 3, got = 0;
    while (got < need) {
        long v = _iffliction_bs_read(&bs, 8);
        if (v < 0) {
            line_idx++;
            if (line_idx >= nlines) { free(pal); return NULL; }
            if (!_iffliction_decode_newicons_line(&bs, lines[line_idx].ptr,
                                                  lines[line_idx].len)) {
                free(pal); return NULL;
            }
            continue;
        }
        pal[got++] = (uint8_t)v;
    }

    int bpp = 1;
    while ((1u << bpp) < colors) bpp++;

    size_t npix = (size_t)width * height;
    uint8_t *idx = (uint8_t *)malloc(npix);
    if (!idx) { free(pal); return NULL; }

    line_idx++;
    if (line_idx >= nlines) { free(pal); free(idx); return NULL; }
    if (!_iffliction_decode_newicons_line(&bs, lines[line_idx].ptr,
                                          lines[line_idx].len)) {
        free(pal); free(idx); return NULL;
    }
    size_t p = 0;
    while (p < npix) {
        long v = _iffliction_bs_read(&bs, bpp);
        if (v < 0) {
            line_idx++;
            if (line_idx >= nlines) { free(pal); free(idx); return NULL; }
            if (!_iffliction_decode_newicons_line(&bs, lines[line_idx].ptr,
                                                  lines[line_idx].len)) {
                free(pal); free(idx); return NULL;
            }
            continue;
        }
        idx[p++] = (uint8_t)((v >= (long)colors) ? 0 : v);
    }

    uint8_t *rgba = (uint8_t *)malloc(npix * 4);
    if (!rgba) { free(pal); free(idx); return NULL; }
    for (size_t i = 0; i < npix; i++) {
        uint8_t ci = idx[i];
        uint8_t *px = rgba + i * 4;
        px[0] = pal[ci*3 + 0];
        px[1] = pal[ci*3 + 1];
        px[2] = pal[ci*3 + 2];
        px[3] = (transparent && ci == 0) ? 0 : 255;
    }
    free(pal);
    free(idx);
    *out_w = width;
    *out_h = height;
    return rgba;
}

/* Walk the .info structure, then gather IM1=/IM2= lines. */
static int _iffliction_gather_newicons(const uint8_t *buf, long fsize,
                                       _iffliction_lineset *im1,
                                       _iffliction_lineset *im2) {
    im1->count = 0;
    im2->count = 0;
    if (_iffliction_be32(buf + DO_TOOLTYPES) == 0) return 0;

    long off = DO_HEADER_SIZE;
    if (_iffliction_be32(buf + DO_DRAWERDATA) != 0) off += DRAWERDATA_SIZE;

    if (_iffliction_be32(buf + GA_GADGETRENDER) != 0) {
        long s = _iffliction_image_size(buf, fsize, off);
        if (s < 0) return -1;
        off += s;
    }
    if (_iffliction_be32(buf + GA_SELECTRENDER) != 0) {
        long s = _iffliction_image_size(buf, fsize, off);
        if (s < 0) return -1;
        off += s;
    }
    if (_iffliction_be32(buf + DO_DEFAULTTOOL) != 0) {
        if (off + 4 > fsize) return -1;
        off += 4 + (long)_iffliction_be32(buf + off);
        if (off > fsize) return -1;
    }
    if (off + 4 > fsize) return -1;
    uint32_t raw_count = _iffliction_be32(buf + off);
    off += 4;
    uint32_t entries = raw_count / 4;
    if (entries > 0) entries -= 1;

    for (uint32_t i = 0; i < entries; i++) {
        if (off + 4 > fsize) return -1;
        uint32_t len = _iffliction_be32(buf + off);
        off += 4;
        if (len == 0 || off + (long)len > fsize) return -1;
        const uint8_t *txt = buf + off;
        size_t tlen = (len > 0) ? len - 1 : 0;
        if (tlen >= 4) {
            if (memcmp(txt, "IM1=", 4) == 0 && im1->count < IFFLICTION_NEW_MAX_LINES) {
                im1->lines[im1->count].ptr = txt + 4;
                im1->lines[im1->count].len = tlen - 4;
                im1->count++;
            } else if (memcmp(txt, "IM2=", 4) == 0 &&
                       im2->count < IFFLICTION_NEW_MAX_LINES) {
                im2->lines[im2->count].ptr = txt + 4;
                im2->lines[im2->count].len = tlen - 4;
                im2->count++;
            }
        }
        off += (long)len;
    }
    return (im1->count > 0) ? 1 : 0;
}

/* ========================================================================== */
/* IFF ILBM image                                                             */
/* ========================================================================== */

#define CAMG_HAM   0x00000800UL
#define CAMG_EHB   0x00000080UL

typedef struct {
    uint16_t w, h;
    int16_t  x, y;
    uint8_t  nPlanes;
    uint8_t  masking;
    uint8_t  compression;
    uint8_t  pad;
    uint16_t transparent;
    uint8_t  xAspect, yAspect;
    int16_t  pageW, pageH;
} _iffliction_bmhd;

typedef struct {
    int has_bmhd, has_camg;
    _iffliction_bmhd bmhd;
    uint32_t camg;
    uint8_t cmap[256][3];
    int cmap_entries;
    const uint8_t *body;
    size_t body_size;
    char form_type[5];
} _iffliction_ilbm;

static int _iffliction_byterun1(const uint8_t *src, size_t src_len,
                                uint8_t *dst, size_t dst_len) {
    size_t si = 0, di = 0;
    while (si < src_len && di < dst_len) {
        signed char n = (signed char)src[si++];
        if (n >= 0) {
            int count = n + 1;
            if (si + count > src_len || di + count > dst_len) return -1;
            memcpy(dst + di, src + si, count);
            di += count; si += count;
        } else if (n != -128) {
            int count = -n + 1;
            if (si >= src_len || di + count > dst_len) return -1;
            uint8_t v = src[si++];
            memset(dst + di, v, count);
            di += count;
        }
    }
    return (di == dst_len) ? 0 : -1;
}

static int _iffliction_parse_ilbm(const uint8_t *buf, size_t len,
                                  _iffliction_ilbm *im) {
    memset(im, 0, sizeof(*im));
    if (len < 12) return -1;
    if (memcmp(buf, "FORM", 4) != 0) return -1;
    memcpy(im->form_type, buf + 8, 4);
    im->form_type[4] = 0;
    if (memcmp(buf + 8, "ILBM", 4) != 0 && memcmp(buf + 8, "PBM ", 4) != 0)
        return -1;
    size_t p = 12;
    while (p + 8 <= len) {
        char id[5] = {0};
        memcpy(id, buf + p, 4);
        uint32_t csz = _iffliction_be32(buf + p + 4);
        p += 8;
        if (p + csz > len) return -1;
        const uint8_t *cdata = buf + p;
        if (memcmp(id, "BMHD", 4) == 0 && csz >= 20) {
            im->bmhd.w           = _iffliction_be16(cdata + 0);
            im->bmhd.h           = _iffliction_be16(cdata + 2);
            im->bmhd.x           = (int16_t)_iffliction_be16(cdata + 4);
            im->bmhd.y           = (int16_t)_iffliction_be16(cdata + 6);
            im->bmhd.nPlanes     = cdata[8];
            im->bmhd.masking     = cdata[9];
            im->bmhd.compression = cdata[10];
            im->bmhd.pad         = cdata[11];
            im->bmhd.transparent = _iffliction_be16(cdata + 12);
            im->bmhd.xAspect     = cdata[14];
            im->bmhd.yAspect     = cdata[15];
            im->bmhd.pageW       = (int16_t)_iffliction_be16(cdata + 16);
            im->bmhd.pageH       = (int16_t)_iffliction_be16(cdata + 18);
            im->has_bmhd = 1;
        } else if (memcmp(id, "CMAP", 4) == 0) {
            int entries = (int)(csz / 3);
            if (entries > 256) entries = 256;
            im->cmap_entries = entries;
            for (int i = 0; i < entries; i++) {
                im->cmap[i][0] = cdata[i*3 + 0];
                im->cmap[i][1] = cdata[i*3 + 1];
                im->cmap[i][2] = cdata[i*3 + 2];
            }
        } else if (memcmp(id, "CAMG", 4) == 0 && csz >= 4) {
            im->camg = _iffliction_be32(cdata);
            im->has_camg = 1;
        } else if (memcmp(id, "BODY", 4) == 0) {
            im->body = cdata;
            im->body_size = csz;
        }
        p += csz;
        if (csz & 1) p++;
    }
    if (!im->has_bmhd || !im->body) return -1;
    return 0;
}

static int _iffliction_decode_ilbm(const _iffliction_ilbm *im,
                                   uint8_t **out_rgba, int *out_w, int *out_h) {
    int w = im->bmhd.w, h = im->bmhd.h;
    int nPlanes = im->bmhd.nPlanes;
    int masking = im->bmhd.masking;
    int row_bytes = ((w + 15) / 16) * 2;
    int has_mask  = (masking == 1) ? 1 : 0;
    int planes_per_row = nPlanes + has_mask;
    size_t scanline_bytes = (size_t)row_bytes * planes_per_row;
    size_t bitmap_bytes   = scanline_bytes * h;

    uint8_t *bitmap = (uint8_t *)malloc(bitmap_bytes);
    if (!bitmap) return -1;
    if (im->bmhd.compression == 0) {
        if (im->body_size < bitmap_bytes) { free(bitmap); return -1; }
        memcpy(bitmap, im->body, bitmap_bytes);
    } else if (im->bmhd.compression == 1) {
        if (_iffliction_byterun1(im->body, im->body_size,
                                 bitmap, bitmap_bytes) != 0) {
            free(bitmap); return -1;
        }
    } else { free(bitmap); return -1; }

    int is_ham   = im->has_camg && (im->camg & CAMG_HAM);
    int is_ehb   = im->has_camg && (im->camg & CAMG_EHB);
    int is_24bit = (nPlanes == 24);

    uint8_t pal[256][3];
    int pal_n = im->cmap_entries;
    memcpy(pal, im->cmap, sizeof(pal));
    if (is_ehb) {
        for (int i = 0; i < pal_n && i + pal_n < 256; i++) {
            pal[pal_n + i][0] = im->cmap[i][0] >> 1;
            pal[pal_n + i][1] = im->cmap[i][1] >> 1;
            pal[pal_n + i][2] = im->cmap[i][2] >> 1;
        }
        pal_n *= 2;
    }
    int low_all_zero = 1;
    for (int i = 0; i < im->cmap_entries; i++) {
        if ((im->cmap[i][0] & 0x0F) | (im->cmap[i][1] & 0x0F) |
            (im->cmap[i][2] & 0x0F)) { low_all_zero = 0; break; }
    }
    if (low_all_zero && im->cmap_entries > 0) {
        for (int i = 0; i < pal_n; i++) {
            pal[i][0] |= pal[i][0] >> 4;
            pal[i][1] |= pal[i][1] >> 4;
            pal[i][2] |= pal[i][2] >> 4;
        }
    }

    uint8_t *rgba = (uint8_t *)malloc((size_t)w * h * 4);
    if (!rgba) { free(bitmap); return -1; }

    for (int y = 0; y < h; y++) {
        const uint8_t *row = bitmap + (size_t)y * scanline_bytes;
        uint8_t hr = 0, hg = 0, hb = 0;
        for (int x = 0; x < w; x++) {
            int byte = x >> 3;
            int bit  = 7 - (x & 7);
            uint32_t idx = 0;
            for (int pl = 0; pl < nPlanes; pl++) {
                const uint8_t *plane_row = row + pl * row_bytes;
                if ((plane_row[byte] >> bit) & 1) idx |= (1u << pl);
            }
            uint8_t r, g, b, a = 255;
            if (is_24bit) {
                r = (idx      ) & 0xFF;
                g = (idx >>  8) & 0xFF;
                b = (idx >> 16) & 0xFF;
            } else if (is_ham) {
                int data_bits = (nPlanes >= 8) ? 6 : 4;
                uint32_t mode = idx >> data_bits;
                uint32_t data = idx & ((1u << data_bits) - 1);
                if (mode == 0) {
                    if ((int)data < pal_n) {
                        hr = pal[data][0]; hg = pal[data][1]; hb = pal[data][2];
                    }
                } else {
                    uint8_t v = (data_bits == 6) ? (uint8_t)(data << 2)
                                                 : (uint8_t)((data << 4) | data);
                    if (data_bits == 6) v |= (v >> 6);
                    if (mode == 1) hb = v;
                    else if (mode == 2) hr = v;
                    else if (mode == 3) hg = v;
                }
                r = hr; g = hg; b = hb;
            } else {
                if ((int)idx < pal_n) { r = pal[idx][0]; g = pal[idx][1]; b = pal[idx][2]; }
                else { r = g = b = 0; }
            }
            if (has_mask) {
                const uint8_t *mp = row + nPlanes * row_bytes;
                a = ((mp[byte] >> bit) & 1) ? 255 : 0;
            } else if (masking == 2 && !is_24bit && !is_ham) {
                if (idx == im->bmhd.transparent) a = 0;
            }
            uint8_t *px = rgba + ((size_t)y * w + x) * 4;
            px[0] = r; px[1] = g; px[2] = b; px[3] = a;
        }
    }
    free(bitmap);
    *out_rgba = rgba;
    *out_w = w;
    *out_h = h;
    return 0;
}

/* ========================================================================== */
/* PNG writer (libpng)                                                        */
/* ========================================================================== */

static int _iffliction_write_png(const char *path, const uint8_t *rgba,
                                 int w, int h) {
    FILE *fp = fopen(path, "wb");
    if (!fp) { _iffliction_set_error("cannot open '%s' for writing", path); return -1; }
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) { fclose(fp); _iffliction_set_error("png_create_write_struct failed"); return -1; }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_write_struct(&png, NULL); fclose(fp);
        _iffliction_set_error("png_create_info_struct failed");
        return -1;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info); fclose(fp);
        _iffliction_set_error("libpng error writing '%s'", path);
        return -1;
    }
    png_init_io(png, fp);
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_RGBA,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                 PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    png_bytep *rows = (png_bytep *)malloc(sizeof(png_bytep) * h);
    if (!rows) {
        png_destroy_write_struct(&png, &info); fclose(fp);
        _iffliction_set_error("out of memory");
        return -1;
    }
    for (int y = 0; y < h; y++) rows[y] = (png_bytep)(rgba + (size_t)y * w * 4);
    png_write_image(png, rows);
    png_write_end(png, NULL);
    free(rows);
    png_destroy_write_struct(&png, &info);
    fclose(fp);
    return 0;
}

int iffliction_save_rgba_as_png(const char *out_path, const uint8_t *rgba,
                                int w, int h) {
    _iffliction_clear_error();
    if (!out_path || !rgba || w <= 0 || h <= 0) {
        _iffliction_set_error("invalid argument to iffliction_save_rgba_as_png");
        return -1;
    }
    return _iffliction_write_png(out_path, rgba, w, h);
}

/* ========================================================================== */
/* Filename helpers                                                           */
/* ========================================================================== */

/* Returns malloc'd "prefix_N.png" string. If prefix is NULL, strips a
 * trailing ".info" from `src` and uses that. */
static char *_iffliction_make_indexed_name(const char *src, const char *prefix,
                                           int n) {
    const char *base = prefix ? prefix : src;
    size_t len = strlen(base);
    size_t cut = len;
    if (!prefix && len >= 5 && strcmp(base + len - 5, ".info") == 0) cut = len - 5;
    char *out = (char *)malloc(cut + 16);
    if (!out) return NULL;
    memcpy(out, base, cut);
    sprintf(out + cut, "_%d.png", n);
    return out;
}

/* Returns malloc'd path with ".png" instead of the source extension. */
static char *_iffliction_replace_ext_png(const char *src) {
    size_t len = strlen(src);
    const char *dot = strrchr(src, '.');
    const char *slash = strrchr(src, '/');
    size_t cut = len;
    if (dot && (!slash || dot > slash)) cut = (size_t)(dot - src);
    char *out = (char *)malloc(cut + 5);
    if (!out) return NULL;
    memcpy(out, src, cut);
    strcpy(out + cut, ".png");
    return out;
}

/* ========================================================================== */
/* Public TEST API                                                            */
/* ========================================================================== */

int iffliction_is_iff_image(const char *file_path) {
    _iffliction_clear_error();
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    int ok = 0;
    if (sz >= 12 && memcmp(buf, "FORM", 4) == 0 &&
        (memcmp(buf + 8, "ILBM", 4) == 0 || memcmp(buf + 8, "PBM ", 4) == 0))
        ok = 1;
    free(buf);
    return ok;
}

int iffliction_is_magicwb_icon(const char *file_path) {
    _iffliction_clear_error();
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    int ok = 0;
    if (_iffliction_is_classic_info(buf, sz)) {
        if (_iffliction_be32(buf + GA_GADGETRENDER) != 0 &&
            sz >= DO_HEADER_SIZE + IMG_HEADER_SIZE) {
            uint16_t depth = _iffliction_be16(buf + DO_HEADER_SIZE + IMG_DEPTH_OFF);
            if (depth == 3) ok = 1;
        }
    }
    free(buf);
    return ok;
}

int iffliction_is_new_icon(const char *file_path) {
    _iffliction_clear_error();
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    int ok = 0;
    if (_iffliction_is_classic_info(buf, sz)) {
        _iffliction_lineset im1, im2;
        int r = _iffliction_gather_newicons(buf, sz, &im1, &im2);
        if (r > 0) ok = 1;
    }
    free(buf);
    return ok;
}

int iffliction_is_glow_icon(const char *file_path) {
    _iffliction_clear_error();
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    int ok = 0;
    if (_iffliction_is_classic_info(buf, sz)) {
        _iffliction_glow_meta m;
        if (_iffliction_parse_glow(buf, sz, &m) > 0) ok = 1;
    }
    free(buf);
    return ok;
}

iffliction_type_t iffliction_detect_type(const char *file_path) {
    _iffliction_clear_error();
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return IFFLICTION_TYPE_UNKNOWN;
    iffliction_type_t t = IFFLICTION_TYPE_UNKNOWN;
    if (_iffliction_is_classic_info(buf, sz)) {
        _iffliction_glow_meta m;
        _iffliction_lineset im1, im2;
        if (_iffliction_parse_glow(buf, sz, &m) > 0) {
            t = IFFLICTION_TYPE_GLOW_ICON;
        } else if (_iffliction_gather_newicons(buf, sz, &im1, &im2) > 0) {
            t = IFFLICTION_TYPE_NEW_ICON;
        } else if (sz >= DO_HEADER_SIZE + IMG_HEADER_SIZE &&
                   _iffliction_be32(buf + GA_GADGETRENDER) != 0 &&
                   _iffliction_be16(buf + DO_HEADER_SIZE + IMG_DEPTH_OFF) == 3) {
            t = IFFLICTION_TYPE_MAGICWB_ICON;
        } else {
            t = IFFLICTION_TYPE_CLASSIC_ICON;
        }
    } else if (sz >= 12 && memcmp(buf, "FORM", 4) == 0 &&
               (memcmp(buf + 8, "ILBM", 4) == 0 ||
                memcmp(buf + 8, "PBM ", 4) == 0)) {
        t = IFFLICTION_TYPE_IFF_IMAGE;
    }
    free(buf);
    return t;
}

const char *iffliction_type_name(iffliction_type_t t) {
    switch (t) {
        case IFFLICTION_TYPE_IFF_IMAGE:    return "IFF image (ILBM/PBM)";
        case IFFLICTION_TYPE_CLASSIC_ICON: return "Classic .info icon";
        case IFFLICTION_TYPE_MAGICWB_ICON: return "MagicWB icon";
        case IFFLICTION_TYPE_NEW_ICON:     return "NewIcon";
        case IFFLICTION_TYPE_GLOW_ICON:    return "GlowIcon";
        default:                           return "Unknown";
    }
}

/* ========================================================================== */
/* Public INFORMATION API                                                     */
/* ========================================================================== */

int iffliction_get_iff_image_information(const char *file_path,
                                         iffliction_info_t *out) {
    _iffliction_clear_error();
    if (!out) { _iffliction_set_error("null info"); return -1; }
    memset(out, 0, sizeof(*out));
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    _iffliction_ilbm im;
    if (_iffliction_parse_ilbm(buf, sz, &im) != 0) {
        free(buf);
        _iffliction_set_error("not a valid IFF ILBM/PBM file");
        return -1;
    }
    out->type             = IFFLICTION_TYPE_IFF_IMAGE;
    out->width            = im.bmhd.w;
    out->height           = im.bmhd.h;
    out->depth            = im.bmhd.nPlanes;
    out->num_colors       = im.cmap_entries;
    out->num_images       = 1;
    out->has_transparency = (im.bmhd.masking == 1 || im.bmhd.masking == 2);
    out->camg             = im.has_camg ? im.camg : 0;
    out->is_ham           = im.has_camg && (im.camg & CAMG_HAM) ? 1 : 0;
    out->is_ehb           = im.has_camg && (im.camg & CAMG_EHB) ? 1 : 0;
    out->is_24bit         = (im.bmhd.nPlanes == 24);
    memcpy(out->form_type, im.form_type, 5);
    free(buf);
    return 0;
}

int iffliction_get_magicwb_icon_information(const char *file_path,
                                            iffliction_info_t *out) {
    _iffliction_clear_error();
    if (!out) { _iffliction_set_error("null info"); return -1; }
    memset(out, 0, sizeof(*out));
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    if (!_iffliction_is_classic_info(buf, sz)) {
        free(buf); _iffliction_set_error("not a classic .info"); return -1;
    }
    long off = DO_HEADER_SIZE;
    if (off + IMG_HEADER_SIZE > sz) {
        free(buf); _iffliction_set_error("truncated"); return -1;
    }
    uint16_t depth = _iffliction_be16(buf + off + IMG_DEPTH_OFF);
    out->type             = (depth == 3) ? IFFLICTION_TYPE_MAGICWB_ICON
                                         : IFFLICTION_TYPE_CLASSIC_ICON;
    out->width            = _iffliction_be16(buf + off + IMG_WIDTH_OFF);
    out->height           = _iffliction_be16(buf + off + IMG_HEIGHT_OFF);
    out->depth            = depth;
    out->num_colors       = depth ? (1 << depth) : 0;
    out->num_images       = (_iffliction_be32(buf + GA_SELECTRENDER) != 0) ? 2 : 1;
    out->has_transparency = 1;  /* pen 0 -> WB background -> transparent */
    out->icon_type        = buf[DO_TYPE];
    out->has_drawer_data  = (_iffliction_be32(buf + DO_DRAWERDATA) != 0);
    free(buf);
    return 0;
}

int iffliction_get_new_icon_information(const char *file_path,
                                        iffliction_info_t *out) {
    _iffliction_clear_error();
    if (!out) { _iffliction_set_error("null info"); return -1; }
    memset(out, 0, sizeof(*out));
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    if (!_iffliction_is_classic_info(buf, sz)) {
        free(buf); _iffliction_set_error("not a classic .info"); return -1;
    }
    _iffliction_lineset im1, im2;
    int r = _iffliction_gather_newicons(buf, sz, &im1, &im2);
    if (r <= 0) {
        free(buf); _iffliction_set_error("no NewIcons data"); return -1;
    }
    if (im1.count < 1 || im1.lines[0].len < 5) {
        free(buf); _iffliction_set_error("NewIcons IM1 too short"); return -1;
    }
    const uint8_t *h = im1.lines[0].ptr;
    out->type             = IFFLICTION_TYPE_NEW_ICON;
    out->has_transparency = (h[0] == 'B');
    out->width            = (int)(h[1] - 0x21);
    out->height           = (int)(h[2] - 0x21);
    out->num_colors       = (int)(((h[3] - 0x21) << 6) + (h[4] - 0x21));
    out->depth            = 0;
    {
        int n = out->num_colors, bpp = 1;
        while ((1 << bpp) < n) bpp++;
        out->depth = bpp;
    }
    out->num_images       = (im2.count > 0) ? 2 : 1;
    out->icon_type        = buf[DO_TYPE];
    out->has_drawer_data  = (_iffliction_be32(buf + DO_DRAWERDATA) != 0);
    free(buf);
    return 0;
}

int iffliction_get_glow_icon_information(const char *file_path,
                                         iffliction_info_t *out) {
    _iffliction_clear_error();
    if (!out) { _iffliction_set_error("null info"); return -1; }
    memset(out, 0, sizeof(*out));
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    if (!_iffliction_is_classic_info(buf, sz)) {
        free(buf); _iffliction_set_error("not a classic .info"); return -1;
    }
    _iffliction_glow_meta m;
    int r = _iffliction_parse_glow(buf, sz, &m);
    if (r <= 0) {
        free(buf); _iffliction_set_error("no GlowIcons data"); return -1;
    }
    out->type             = IFFLICTION_TYPE_GLOW_ICON;
    out->width            = m.width;
    out->height           = m.height;
    out->num_images       = m.n_imag;
    out->has_transparency = 1;
    out->icon_type        = buf[DO_TYPE];
    out->has_drawer_data  = (_iffliction_be32(buf + DO_DRAWERDATA) != 0);
    out->n_imag_chunks    = m.n_imag;
    if (m.imag_size[0] >= 10) {
        const uint8_t *body = buf + m.imag_off[0];
        out->num_colors = body[1] + 1;
        out->depth      = body[5];
    }
    free(buf);
    return 0;
}

/* ========================================================================== */
/* Public DECODE API                                                          */
/* ========================================================================== */

void iffliction_free_image(iffliction_image_t *img) {
    if (!img) return;
    free(img->pixels);
    img->pixels = NULL;
    img->width = img->height = 0;
}

int iffliction_magicwb_icon_decode(const char *file_path,
                                   iffliction_image_t *out_normal,
                                   iffliction_image_t *out_selected) {
    _iffliction_clear_error();
    if (!out_normal) { _iffliction_set_error("null out_normal"); return -1; }
    out_normal->pixels = NULL;
    if (out_selected) out_selected->pixels = NULL;
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    if (!_iffliction_is_classic_info(buf, sz)) {
        free(buf); _iffliction_set_error("not a classic .info"); return -1;
    }
    if (_iffliction_be32(buf + GA_GADGETRENDER) == 0) {
        free(buf); _iffliction_set_error("no normal image"); return -1;
    }
    uint32_t w, h; long next_off;
    uint8_t *img = _iffliction_decode_classic_image(buf, sz, DO_HEADER_SIZE,
                                                    &w, &h, &next_off);
    if (!img) {
        free(buf); _iffliction_set_error("decode normal image failed"); return -1;
    }
    out_normal->pixels = img;
    out_normal->width  = (int)w;
    out_normal->height = (int)h;
    int count = 1;
    if (out_selected && _iffliction_be32(buf + GA_SELECTRENDER) != 0) {
        uint8_t *img2 = _iffliction_decode_classic_image(buf, sz, next_off,
                                                         &w, &h, &next_off);
        if (img2) {
            out_selected->pixels = img2;
            out_selected->width  = (int)w;
            out_selected->height = (int)h;
            count = 2;
        }
    }
    free(buf);
    return count;
}

int iffliction_new_icon_decode(const char *file_path,
                               iffliction_image_t *out_normal,
                               iffliction_image_t *out_selected) {
    _iffliction_clear_error();
    if (!out_normal) { _iffliction_set_error("null out_normal"); return -1; }
    out_normal->pixels = NULL;
    if (out_selected) out_selected->pixels = NULL;
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    if (!_iffliction_is_classic_info(buf, sz)) {
        free(buf); _iffliction_set_error("not a classic .info"); return -1;
    }
    _iffliction_lineset im1, im2;
    int r = _iffliction_gather_newicons(buf, sz, &im1, &im2);
    if (r <= 0) {
        free(buf); _iffliction_set_error("no NewIcons data"); return -1;
    }
    uint32_t w, h;
    uint8_t *rgba = _iffliction_decode_newicon(im1.lines, im1.count, &w, &h);
    if (!rgba) {
        free(buf); _iffliction_set_error("decode IM1 failed"); return -1;
    }
    out_normal->pixels = rgba;
    out_normal->width  = (int)w;
    out_normal->height = (int)h;
    int count = 1;
    if (out_selected && im2.count > 0) {
        uint8_t *rgba2 = _iffliction_decode_newicon(im2.lines, im2.count,
                                                    &w, &h);
        if (rgba2) {
            out_selected->pixels = rgba2;
            out_selected->width  = (int)w;
            out_selected->height = (int)h;
            count = 2;
        }
    }
    free(buf);
    return count;
}

int iffliction_glow_icon_decode(const char *file_path,
                                iffliction_image_t *out_normal,
                                iffliction_image_t *out_selected) {
    _iffliction_clear_error();
    if (!out_normal) { _iffliction_set_error("null out_normal"); return -1; }
    out_normal->pixels = NULL;
    if (out_selected) out_selected->pixels = NULL;
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    if (!_iffliction_is_classic_info(buf, sz)) {
        free(buf); _iffliction_set_error("not a classic .info"); return -1;
    }
    _iffliction_glow_meta m;
    int r = _iffliction_parse_glow(buf, sz, &m);
    if (r <= 0) {
        free(buf); _iffliction_set_error("no GlowIcons data"); return -1;
    }
    uint8_t *shared_pal = NULL;
    int shared_n = 0;
    int count = 0;
    for (int i = 0; i < m.n_imag; i++) {
        uint8_t *rgba = _iffliction_decode_glow_imag(buf + m.imag_off[i],
                                                     m.imag_size[i],
                                                     m.width, m.height,
                                                     &shared_pal, &shared_n);
        if (!rgba) {
            _iffliction_set_error("decode IMAG #%d failed", i + 1);
            break;
        }
        if (i == 0) {
            out_normal->pixels = rgba;
            out_normal->width  = m.width;
            out_normal->height = m.height;
            count = 1;
        } else if (i == 1 && out_selected) {
            out_selected->pixels = rgba;
            out_selected->width  = m.width;
            out_selected->height = m.height;
            count = 2;
        } else {
            free(rgba);
        }
    }
    free(shared_pal);
    free(buf);
    if (count == 0) return -1;
    return count;
}

int iffliction_iff_decode(const char *file_path, iffliction_image_t *out) {
    _iffliction_clear_error();
    if (!out) { _iffliction_set_error("null out"); return -1; }
    out->pixels = NULL;
    long sz; uint8_t *buf = _iffliction_slurp(file_path, &sz);
    if (!buf) return -1;
    _iffliction_ilbm im;
    if (_iffliction_parse_ilbm(buf, sz, &im) != 0) {
        free(buf); _iffliction_set_error("not a valid IFF ILBM"); return -1;
    }
    uint8_t *rgba = NULL;
    int w = 0, h = 0;
    if (_iffliction_decode_ilbm(&im, &rgba, &w, &h) != 0) {
        free(buf); _iffliction_set_error("decode ILBM failed"); return -1;
    }
    out->pixels = rgba;
    out->width  = w;
    out->height = h;
    free(buf);
    return 0;
}

/* ========================================================================== */
/* Public SAVE_AS_PNG API                                                     */
/* ========================================================================== */

static int _iffliction_save_pair_as_png(const char *src, const char *prefix,
                                        const iffliction_image_t *a,
                                        const iffliction_image_t *b) {
    int written = 0;
    if (a && a->pixels) {
        char *name = _iffliction_make_indexed_name(src, prefix, 1);
        if (!name) return -1;
        int rc = _iffliction_write_png(name, a->pixels, a->width, a->height);
        free(name);
        if (rc != 0) return -1;
        written++;
    }
    if (b && b->pixels) {
        char *name = _iffliction_make_indexed_name(src, prefix, 2);
        if (!name) return -1;
        int rc = _iffliction_write_png(name, b->pixels, b->width, b->height);
        free(name);
        if (rc != 0) return -1;
        written++;
    }
    return written;
}

int iffliction_magicwb_icon_save_as_png(const char *file_path,
                                        const char *out_prefix) {
    iffliction_image_t a = {0}, b = {0};
    int n = iffliction_magicwb_icon_decode(file_path, &a, &b);
    if (n < 0) return -1;
    int rc = _iffliction_save_pair_as_png(file_path, out_prefix, &a, &b);
    iffliction_free_image(&a);
    iffliction_free_image(&b);
    return rc;
}

int iffliction_new_icon_save_as_png(const char *file_path,
                                    const char *out_prefix) {
    iffliction_image_t a = {0}, b = {0};
    int n = iffliction_new_icon_decode(file_path, &a, &b);
    if (n < 0) return -1;
    int rc = _iffliction_save_pair_as_png(file_path, out_prefix, &a, &b);
    iffliction_free_image(&a);
    iffliction_free_image(&b);
    return rc;
}

int iffliction_glow_icon_save_as_png(const char *file_path,
                                     const char *out_prefix) {
    iffliction_image_t a = {0}, b = {0};
    int n = iffliction_glow_icon_decode(file_path, &a, &b);
    if (n < 0) return -1;
    int rc = _iffliction_save_pair_as_png(file_path, out_prefix, &a, &b);
    iffliction_free_image(&a);
    iffliction_free_image(&b);
    return rc;
}

int iffliction_iff_save_as_png(const char *file_path, const char *out_path) {
    iffliction_image_t img = {0};
    if (iffliction_iff_decode(file_path, &img) != 0) return -1;
    char *path = out_path ? (char *)out_path : _iffliction_replace_ext_png(file_path);
    if (!path) { iffliction_free_image(&img); return -1; }
    int rc = _iffliction_write_png(path, img.pixels, img.width, img.height);
    if (path != out_path) free(path);
    iffliction_free_image(&img);
    return (rc == 0) ? 1 : -1;
}

/* ========================================================================== */
/* Public SDL API                                                             */
/* ========================================================================== */

#ifdef IFFLICTION_WITH_SDL

SDL_Surface *iffliction_rgba_to_sdl_surface(const uint8_t *rgba, int w, int h) {
    _iffliction_clear_error();
    if (!rgba || w <= 0 || h <= 0) {
        _iffliction_set_error("invalid argument");
        return NULL;
    }
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32,
                                                    SDL_PIXELFORMAT_RGBA32);
    if (!s) {
        _iffliction_set_error("SDL_CreateRGBSurfaceWithFormat: %s",
                              SDL_GetError());
        return NULL;
    }
    SDL_LockSurface(s);
    size_t row = (size_t)w * 4;
    for (int y = 0; y < h; y++) {
        memcpy((uint8_t *)s->pixels + (size_t)y * s->pitch,
               rgba + (size_t)y * row, row);
    }
    SDL_UnlockSurface(s);
    return s;
}

static SDL_Surface *_iffliction_image_to_surface_and_free(iffliction_image_t *img) {
    SDL_Surface *s = iffliction_rgba_to_sdl_surface(img->pixels,
                                                    img->width, img->height);
    iffliction_free_image(img);
    return s;
}

SDL_Surface *iffliction_magicwb_icon_convert_to_sdl_surface(const char *file_path) {
    iffliction_image_t a = {0};
    if (iffliction_magicwb_icon_decode(file_path, &a, NULL) < 0) return NULL;
    return _iffliction_image_to_surface_and_free(&a);
}

SDL_Surface *iffliction_new_icon_convert_to_sdl_surface(const char *file_path) {
    iffliction_image_t a = {0};
    if (iffliction_new_icon_decode(file_path, &a, NULL) < 0) return NULL;
    return _iffliction_image_to_surface_and_free(&a);
}

SDL_Surface *iffliction_glow_icon_convert_to_sdl_surface(const char *file_path) {
    iffliction_image_t a = {0};
    if (iffliction_glow_icon_decode(file_path, &a, NULL) < 0) return NULL;
    return _iffliction_image_to_surface_and_free(&a);
}

SDL_Surface *iffliction_iff_convert_to_sdl_surface(const char *file_path) {
    iffliction_image_t a = {0};
    if (iffliction_iff_decode(file_path, &a) != 0) return NULL;
    return _iffliction_image_to_surface_and_free(&a);
}

#endif /* IFFLICTION_WITH_SDL */
