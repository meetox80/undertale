#include "image.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../third_party/miniz.h"

#define STBI_WRITE_NO_STDIO
#define STBIW_MALLOC(n) xmalloc(n)
#define STBIW_REALLOC(p, n) xrealloc(p, n)
#define STBIW_FREE(p) free(p)
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../third_party/stb_image_write.h"

#define TB_PI 3.14159265358979323846
#define PRECISION_BITS (32 - 8 - 2)

Image* img_new(int w, int h) {
    Image* img = xmalloc(sizeof(Image));
    img->w = w;
    img->h = h;
    img->px = xcalloc((size_t)(w > 0 ? w : 1) * (size_t)(h > 0 ? h : 1), 4);
    return img;
}

void img_free(Image* img) {
    if (!img) return;
    free(img->px);
    free(img);
}

Image* img_clone(const Image* img) {
    Image* c = img_new(img->w, img->h);
    memcpy(c->px, img->px, (size_t)img->w * (size_t)img->h * 4);
    return c;
}

Image* img_crop(const Image* img, int x0, int y0, int x1, int y1) {
    int w = x1 - x0, h = y1 - y0;
    if (w < 0) w = 0;
    if (h < 0) h = 0;
    Image* out = img_new(w, h);
    for (int y = 0; y < h; y++) {
        int sy = y0 + y;
        if (sy < 0 || sy >= img->h) continue;
        for (int x = 0; x < w; x++) {
            int sx = x0 + x;
            if (sx < 0 || sx >= img->w) continue;
            memcpy(out->px + ((size_t)y * w + x) * 4, img->px + ((size_t)sy * img->w + sx) * 4, 4);
        }
    }
    return out;
}

void img_paste(Image* dst, const Image* src, int x, int y) {
    for (int j = 0; j < src->h; j++) {
        int dy = y + j;
        if (dy < 0 || dy >= dst->h) continue;
        int i0 = x < 0 ? -x : 0;
        int i1 = src->w;
        if (x + i1 > dst->w) i1 = dst->w - x;
        if (i1 <= i0) continue;
        memcpy(dst->px + ((size_t)dy * dst->w + x + i0) * 4, src->px + ((size_t)j * src->w + i0) * 4, (size_t)(i1 - i0) * 4);
    }
}

void img_fill_rect(Image* img, int x0, int y0, int x1, int y1, uint32_t rgba) {
    uint8_t c[4] = {(uint8_t)(rgba >> 24), (uint8_t)(rgba >> 16), (uint8_t)(rgba >> 8), (uint8_t)rgba};
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > img->w) x1 = img->w;
    if (y1 > img->h) y1 = img->h;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) memcpy(img->px + ((size_t)y * img->w + x) * 4, c, 4);
    }
}

#define SHIFTFORDIV255(a) ((((a) >> 8) + (a)) >> 8)

void img_alpha_composite(Image* dst, const Image* src, int x, int y) {
    const uint32_t pb = 7;
    for (int j = 0; j < src->h; j++) {
        int dy = y + j;
        if (dy < 0 || dy >= dst->h) continue;
        for (int i = 0; i < src->w; i++) {
            int dx = x + i;
            if (dx < 0 || dx >= dst->w) continue;
            const uint8_t* s = src->px + ((size_t)j * src->w + i) * 4;
            uint8_t* d = dst->px + ((size_t)dy * dst->w + dx) * 4;
            if (s[3] == 0) continue;
            uint32_t sa = s[3];
            uint32_t blend = (uint32_t)d[3] * (255 - sa);
            uint32_t outa255 = sa * 255 + blend;
            uint32_t coef1 = sa * 255 * 255 * (1u << pb) / outa255;
            uint32_t coef2 = 255 * (1u << pb) - coef1;
            uint32_t tr = s[0] * coef1 + d[0] * coef2;
            uint32_t tg = s[1] * coef1 + d[1] * coef2;
            uint32_t tbv = s[2] * coef1 + d[2] * coef2;
            d[0] = (uint8_t)(SHIFTFORDIV255(tr + (0x80u << pb)) >> pb);
            d[1] = (uint8_t)(SHIFTFORDIV255(tg + (0x80u << pb)) >> pb);
            d[2] = (uint8_t)(SHIFTFORDIV255(tbv + (0x80u << pb)) >> pb);
            d[3] = (uint8_t)SHIFTFORDIV255(outa255 + 0x80);
        }
    }
}

void img_premultiply(Image* img) {
    size_t n = (size_t)img->w * (size_t)img->h;
    for (size_t i = 0; i < n; i++) {
        uint8_t* p = img->px + i * 4;
        unsigned a = p[3];
        for (int c = 0; c < 3; c++) {
            unsigned t = p[c] * a + 128;
            p[c] = (uint8_t)(((t >> 8) + t) >> 8);
        }
    }
}

typedef struct {
    double (*fn)(double);
    double support;
} FilterDef;

static double box_filter(double x) {
    if (x > -0.5 && x <= 0.5) return 1.0;
    return 0.0;
}

static double sinc_filter(double x) {
    if (x == 0.0) return 1.0;
    x = x * TB_PI;
    return sin(x) / x;
}

static double lanczos_filter(double x) {
    if (-3.0 <= x && x < 3.0) return sinc_filter(x) * sinc_filter(x / 3);
    return 0.0;
}

static const FilterDef FILTERS[2] = {{box_filter, 0.5}, {lanczos_filter, 3.0}};

static int precompute_coeffs(int in_size, float in0, float in1, int out_size, const FilterDef* f, int** boundsp, double** kkp) {
    double scale, filterscale;
    filterscale = scale = (double)(in1 - in0) / out_size;
    if (filterscale < 1.0) filterscale = 1.0;
    double support = f->support * filterscale;
    int ksize = (int)ceil(support) * 2 + 1;
    double* kk = xmalloc((size_t)out_size * (size_t)ksize * sizeof(double));
    int* bounds = xmalloc((size_t)out_size * 2 * sizeof(int));
    for (int xx = 0; xx < out_size; xx++) {
        double center = in0 + (xx + 0.5) * scale;
        double ww = 0.0;
        double ss = 1.0 / filterscale;
        int xmin = (int)(center - support + 0.5);
        if (xmin < 0) xmin = 0;
        int xmax = (int)(center + support + 0.5);
        if (xmax > in_size) xmax = in_size;
        xmax -= xmin;
        double* k = &kk[(size_t)xx * ksize];
        int x;
        for (x = 0; x < xmax; x++) {
            double w = f->fn((x + xmin - center + 0.5) * ss);
            k[x] = w;
            ww += w;
        }
        for (x = 0; x < xmax; x++) {
            if (ww != 0.0) k[x] /= ww;
        }
        for (; x < ksize; x++) k[x] = 0;
        bounds[xx * 2 + 0] = xmin;
        bounds[xx * 2 + 1] = xmax;
    }
    *boundsp = bounds;
    *kkp = kk;
    return ksize;
}

static int32_t* normalize_coeffs(int out_size, int ksize, const double* prekk) {
    size_t n = (size_t)out_size * (size_t)ksize;
    int32_t* kk = xmalloc(n * sizeof(int32_t));
    for (size_t x = 0; x < n; x++) {
        if (prekk[x] < 0) kk[x] = (int32_t)(-0.5 + prekk[x] * (1 << PRECISION_BITS));
        else kk[x] = (int32_t)(0.5 + prekk[x] * (1 << PRECISION_BITS));
    }
    return kk;
}

static inline uint8_t clip8(int32_t in) {
    int32_t v = in >> PRECISION_BITS;
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

static void resample_h(Image* out, const Image* in, int offset, int ksize, const int* bounds, const double* prekk) {
    int32_t* kk = normalize_coeffs(out->w, ksize, prekk);
    for (int yy = 0; yy < out->h; yy++) {
        const uint8_t* row = in->px + (size_t)(yy + offset) * in->w * 4;
        uint8_t* orow = out->px + (size_t)yy * out->w * 4;
        for (int xx = 0; xx < out->w; xx++) {
            int xmin = bounds[xx * 2 + 0];
            int xmax = bounds[xx * 2 + 1];
            const int32_t* k = &kk[(size_t)xx * ksize];
            int32_t s0, s1, s2, s3;
            s0 = s1 = s2 = s3 = 1 << (PRECISION_BITS - 1);
            for (int x = 0; x < xmax; x++) {
                const uint8_t* p = row + (size_t)(x + xmin) * 4;
                s0 += p[0] * k[x];
                s1 += p[1] * k[x];
                s2 += p[2] * k[x];
                s3 += p[3] * k[x];
            }
            orow[xx * 4 + 0] = clip8(s0);
            orow[xx * 4 + 1] = clip8(s1);
            orow[xx * 4 + 2] = clip8(s2);
            orow[xx * 4 + 3] = clip8(s3);
        }
    }
    free(kk);
}

static void resample_v(Image* out, const Image* in, int ksize, const int* bounds, const double* prekk) {
    int32_t* kk = normalize_coeffs(out->h, ksize, prekk);
    for (int yy = 0; yy < out->h; yy++) {
        const int32_t* k = &kk[(size_t)yy * ksize];
        int ymin = bounds[yy * 2 + 0];
        int ymax = bounds[yy * 2 + 1];
        uint8_t* orow = out->px + (size_t)yy * out->w * 4;
        for (int xx = 0; xx < out->w; xx++) {
            int32_t s0, s1, s2, s3;
            s0 = s1 = s2 = s3 = 1 << (PRECISION_BITS - 1);
            for (int y = 0; y < ymax; y++) {
                const uint8_t* p = in->px + ((size_t)(y + ymin) * in->w + xx) * 4;
                s0 += p[0] * k[y];
                s1 += p[1] * k[y];
                s2 += p[2] * k[y];
                s3 += p[3] * k[y];
            }
            orow[xx * 4 + 0] = clip8(s0);
            orow[xx * 4 + 1] = clip8(s1);
            orow[xx * 4 + 2] = clip8(s2);
            orow[xx * 4 + 3] = clip8(s3);
        }
    }
    free(kk);
}

Image* img_resize_box(const Image* img, int xsize, int ysize, Filter filter, float x0, float y0, float x1, float y1) {
    if (xsize == img->w && ysize == img->h && x0 == 0 && y0 == 0 && x1 == xsize && y1 == ysize) return img_clone(img);
    const FilterDef* f = &FILTERS[filter == FILTER_LANCZOS ? 1 : 0];
    int need_h = xsize != img->w || x0 != 0 || x1 != xsize;
    int need_v = ysize != img->h || y0 != 0 || y1 != ysize;
    int *bh, *bv;
    double *kh, *kv;
    int ksh = precompute_coeffs(img->w, x0, x1, xsize, f, &bh, &kh);
    int ksv = precompute_coeffs(img->h, y0, y1, ysize, f, &bv, &kv);
    int yfirst = bv[0];
    int ylast = bv[ysize * 2 - 2] + bv[ysize * 2 - 1];
    Image* temp = NULL;
    const Image* cur = img;
    Image* out = NULL;
    if (need_h) {
        for (int i = 0; i < ysize; i++) bv[i * 2] -= yfirst;
        temp = img_new(xsize, ylast - yfirst);
        resample_h(temp, img, yfirst, ksh, bh, kh);
        cur = temp;
        out = temp;
    }
    if (need_v) {
        out = img_new(cur->w, ysize);
        resample_v(out, cur, ksv, bv, kv);
        img_free(temp);
    }
    free(bh);
    free(kh);
    free(bv);
    free(kv);
    if (!out) out = img_clone(cur);
    return out;
}

Image* img_resize(const Image* img, int w, int h, Filter filter) {
    return img_resize_box(img, w, h, filter, 0.0f, 0.0f, (float)img->w, (float)img->h);
}

static void png_write_cb(void* ctx, void* data, int size) { buf_put((Buf*)ctx, data, (size_t)size); }

int jpeg_encode(const uint8_t* rgb, int w, int h, int quality, Buf* out) {
    return stbi_write_jpg_to_func(png_write_cb, out, w, h, 3, rgb, quality) != 0;
}

int png_encode(const Image* img, int with_alpha, Buf* out) {
    if (with_alpha) return stbi_write_png_to_func(png_write_cb, out, img->w, img->h, 4, img->px, img->w * 4) != 0;
    size_t n = (size_t)img->w * (size_t)img->h;
    uint8_t* rgb = xmalloc(n * 3);
    for (size_t i = 0; i < n; i++) memcpy(rgb + i * 3, img->px + i * 4, 3);
    int ok = stbi_write_png_to_func(png_write_cb, out, img->w, img->h, 3, rgb, img->w * 3) != 0;
    free(rgb);
    return ok;
}

typedef struct {
    uint32_t rgb;
    uint32_t count;
} ColorCount;

typedef struct {
    int lo, hi;
} ColorBox;

static int cmp_u32(const void* a, const void* b) {
    uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
    return x < y ? -1 : x > y;
}

static int g_sort_shift;

static int cmp_channel(const void* a, const void* b) {
    uint32_t p = ((const ColorCount*)a)->rgb, q = ((const ColorCount*)b)->rgb;
    int x = (int)((p >> g_sort_shift) & 255), y = (int)((q >> g_sort_shift) & 255);
    return x != y ? x - y : p < q ? -1 : p > q;
}

static int box_axis(const ColorCount* c, ColorBox b, int* range) {
    int best = 0, best_range = -1;
    for (int ch = 0; ch < 3; ch++) {
        int lo = 255, hi = 0;
        for (int i = b.lo; i < b.hi; i++) {
            int v = (int)((c[i].rgb >> (ch * 8)) & 255);
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        if (hi - lo > best_range) {
            best_range = hi - lo;
            best = ch;
        }
    }
    *range = best_range;
    return best;
}

static int build_palette(const Image* img, uint32_t* pal) {
    size_t n = (size_t)img->w * img->h;
    uint32_t* all = xmalloc(n * sizeof(uint32_t));
    for (size_t i = 0; i < n; i++) all[i] = (uint32_t)img->px[i * 4] | (uint32_t)img->px[i * 4 + 1] << 8 | (uint32_t)img->px[i * 4 + 2] << 16;
    qsort(all, n, sizeof(uint32_t), cmp_u32);
    ColorCount* cc = xmalloc(n * sizeof(ColorCount));
    int unique = 0;
    for (size_t i = 0; i < n; i++) {
        if (unique && cc[unique - 1].rgb == all[i]) cc[unique - 1].count++;
        else cc[unique++] = (ColorCount){all[i], 1};
    }
    free(all);
    int count = 0;
    if (unique <= 256) {
        for (int i = 0; i < unique; i++) pal[count++] = cc[i].rgb;
        free(cc);
        return count;
    }
    ColorBox boxes[256];
    boxes[0] = (ColorBox){0, unique};
    count = 1;
    while (count < 256) {
        int pick = -1, pick_range = 0, pick_axis = 0;
        for (int k = 0; k < count; k++) {
            if (boxes[k].hi - boxes[k].lo < 2) continue;
            int range;
            int axis = box_axis(cc, boxes[k], &range);
            if (range > pick_range) {
                pick = k;
                pick_range = range;
                pick_axis = axis;
            }
        }
        if (pick < 0) break;
        ColorBox b = boxes[pick];
        g_sort_shift = pick_axis * 8;
        qsort(cc + b.lo, (size_t)(b.hi - b.lo), sizeof(ColorCount), cmp_channel);
        uint64_t total = 0, acc = 0;
        for (int i = b.lo; i < b.hi; i++) total += cc[i].count;
        int mid = b.lo + 1;
        for (int i = b.lo; i < b.hi - 1; i++) {
            acc += cc[i].count;
            mid = i + 1;
            if (acc * 2 >= total) break;
        }
        boxes[pick] = (ColorBox){b.lo, mid};
        boxes[count++] = (ColorBox){mid, b.hi};
    }
    for (int k = 0; k < count; k++) {
        uint64_t sum[3] = {0, 0, 0}, w = 0;
        for (int i = boxes[k].lo; i < boxes[k].hi; i++) {
            for (int ch = 0; ch < 3; ch++) sum[ch] += (uint64_t)((cc[i].rgb >> (ch * 8)) & 255) * cc[i].count;
            w += cc[i].count;
        }
        pal[k] = (uint32_t)((sum[0] + w / 2) / w) | (uint32_t)((sum[1] + w / 2) / w) << 8 | (uint32_t)((sum[2] + w / 2) / w) << 16;
    }
    free(cc);
    return count;
}

static int nearest(const uint32_t* pal, int count, int r, int g, int b) {
    int best = 0, best_d = 0x7FFFFFFF;
    for (int i = 0; i < count; i++) {
        int dr = r - (int)(pal[i] & 255), dg = g - (int)((pal[i] >> 8) & 255), db = b - (int)((pal[i] >> 16) & 255);
        int d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < best_d) {
            best_d = d;
            best = i;
            if (!d) break;
        }
    }
    return best;
}

static void put_be32(Buf* b, uint32_t v) {
    uint8_t x[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v};
    buf_put(b, x, 4);
}

static void png_chunk(Buf* out, const char* type, const uint8_t* data, size_t len) {
    put_be32(out, (uint32_t)len);
    size_t start = out->len;
    buf_put(out, type, 4);
    if (len) buf_put(out, data, len);
    put_be32(out, (uint32_t)mz_crc32(MZ_CRC32_INIT, out->data + start, len + 4));
}

int png_encode_indexed(const Image* img, Buf* out) {
    uint32_t pal[256];
    int count = build_palette(img, pal);
    int w = img->w, h = img->h;
    size_t row = (size_t)w + 1;
    uint8_t* idx = xcalloc(row * (size_t)h, 1);
    float* err = xcalloc((size_t)(w + 2) * 2 * 3, sizeof(float));
    for (int y = 0; y < h; y++) {
        float* cur = err + (size_t)(y & 1) * (w + 2) * 3;
        float* nxt = err + (size_t)((y + 1) & 1) * (w + 2) * 3;
        memset(nxt, 0, (size_t)(w + 2) * 3 * sizeof(float));
        for (int x = 0; x < w; x++) {
            const uint8_t* p = img->px + ((size_t)y * w + x) * 4;
            int c[3];
            for (int ch = 0; ch < 3; ch++) {
                int v = (int)lrintf((float)p[ch] + cur[(x + 1) * 3 + ch]);
                c[ch] = v < 0 ? 0 : v > 255 ? 255 : v;
            }
            int k = nearest(pal, count, c[0], c[1], c[2]);
            idx[(size_t)y * row + 1 + x] = (uint8_t)k;
            for (int ch = 0; ch < 3; ch++) {
                float e = (float)(c[ch] - (int)((pal[k] >> (ch * 8)) & 255));
                cur[(x + 2) * 3 + ch] += e * 7.0f / 16.0f;
                nxt[x * 3 + ch] += e * 3.0f / 16.0f;
                nxt[(x + 1) * 3 + ch] += e * 5.0f / 16.0f;
                nxt[(x + 2) * 3 + ch] += e * 1.0f / 16.0f;
            }
        }
    }
    free(err);
    mz_ulong cap = mz_compressBound((mz_ulong)(row * h));
    uint8_t* z = xmalloc(cap);
    mz_ulong zlen = cap;
    int ok = mz_compress2(z, &zlen, idx, (mz_ulong)(row * h), 9) == MZ_OK;
    free(idx);
    if (ok) {
        static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
        buf_put(out, sig, 8);
        Buf ihdr = {0};
        put_be32(&ihdr, (uint32_t)w);
        put_be32(&ihdr, (uint32_t)h);
        const uint8_t tail[5] = {8, 3, 0, 0, 0};
        buf_put(&ihdr, tail, 5);
        png_chunk(out, "IHDR", ihdr.data, ihdr.len);
        buf_free(&ihdr);
        uint8_t plte[768];
        for (int i = 0; i < count; i++) {
            plte[i * 3] = (uint8_t)(pal[i] & 255);
            plte[i * 3 + 1] = (uint8_t)((pal[i] >> 8) & 255);
            plte[i * 3 + 2] = (uint8_t)((pal[i] >> 16) & 255);
        }
        png_chunk(out, "PLTE", plte, (size_t)count * 3);
        png_chunk(out, "IDAT", z, zlen);
        png_chunk(out, "IEND", NULL, 0);
    }
    free(z);
    return ok;
}
