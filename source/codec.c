#include <stdlib.h>
#include <string.h>
#include "codec.h"

#define PLANE_W 256
#define PLANE_H 416

int reasm_add(Reasm *r, const uint8_t *pkt, int n) {
    if (n <= S3_FRAME_HDR || n > S3_DATAGRAM) return 0;
    uint32_t id = get32(pkt + 4);
    uint16_t idx = get16(pkt + 8), count = get16(pkt + 10);
    int len = n - S3_FRAME_HDR;
    if (count == 0 || count > MAX_CHUNKS || idx >= count) return 0;
    if (idx < count - 1 && len != S3_CHUNK) return 0;
    if ((uint32_t)idx * S3_CHUNK + len > S3_MAX_FRAME) return 0;

    if (id != r->id || r->count != count) {
        r->id = id;
        r->count = count;
        r->got = 0;
        r->len = 0;
        memset(r->have, 0, count);
    }
    if (r->have[idx]) return 0;
    r->have[idx] = 1;
    memcpy(r->data + (uint32_t)idx * S3_CHUNK, pkt + S3_FRAME_HDR, len);
    if (idx == count - 1) r->len = (uint32_t)idx * S3_CHUNK + len;
    return ++r->got == count;
}

int frame_parse(const uint8_t *d, uint32_t len, Frame *f) {
    if (len < 8) return -1;
    f->imgW = get16(d);
    f->imgH = get16(d + 2);
    f->scale = d[4];
    f->nparts = d[5];
    if (f->imgW < 16 || f->imgW > SCREEN_W || f->imgH < 16 || f->imgH > SCREEN_H) return -1;
    if (f->scale < 1 || f->scale > 2 || f->nparts < 1 || f->nparts > 2) return -1;
    uint32_t o = 8;
    for (int i = 0; i < f->nparts; i++) {
        Part *p = &f->part[i];
        if (o + 8 > len) return -1;
        p->nblocks = get16(d + o);
        p->cols = d[o + 2];
        p->jpgLen = get32(d + o + 4);
        o += 8;
        if (p->nblocks < 1 || p->nblocks > MAX_BLOCKS || p->cols < 1 || p->cols > PLANE_W / 16) return -1;
        if (o + p->nblocks * 2u > len) return -1;
        p->idx = d + o;
        o += p->nblocks * 2;
        if (p->jpgLen > len - o) return -1;
        p->jpg = d + o;
        o += p->jpgLen;
    }
    return 0;
}

/* ---------- YUV -> RGB565 (JPEG plein intervalle, BT.601) ---------- */

static int tabRV[256], tabGU[256], tabGV[256], tabBU[256];
static uint16_t clampR[1024], clampG[1024], clampB[1024];

void codec_init_tables(void) {
    for (int i = 0; i < 256; i++) {
        int c = i - 128;
        tabRV[i] = (91881 * c) >> 16;
        tabGU[i] = (-22554 * c) >> 16;
        tabGV[i] = (-46802 * c) >> 16;
        tabBU[i] = (116130 * c) >> 16;
    }
    for (int i = 0; i < 1024; i++) {
        int v = i - 384;
        v = v < 0 ? 0 : v > 255 ? 255 : v;
        clampR[i] = (v >> 3) << 11;
        clampG[i] = (v >> 2) << 5;
        clampB[i] = v >> 3;
    }
}

static inline uint16_t rgb565(int y, int rv, int guv, int bu) {
    return clampR[384 + y + rv] | clampG[384 + y + guv] | clampB[384 + y + bu];
}

int decoder_init(Decoder *d) {
    d->tj = tjInitDecompress();
    for (int i = 0; i < 3; i++) d->plane[i] = malloc(PLANE_W * PLANE_H);
    return d->tj && d->plane[0] && d->plane[1] && d->plane[2] ? 0 : -1;
}

void decoder_free(Decoder *d) {
    if (d->tj) tjDestroy(d->tj);
    for (int i = 0; i < 3; i++) free(d->plane[i]);
}

int decode_part(Decoder *d, const Frame *f, const Part *p, uint16_t *fb) {
    int w, h, ss, cs;
    if (tjDecompressHeader3(d->tj, (unsigned char *)p->jpg, p->jpgLen, &w, &h, &ss, &cs)) return -1;
    int rows = (p->nblocks + p->cols - 1) / p->cols;
    if (w != p->cols * 16 || h != rows * 16 || h > PLANE_H) return -1;

    int sx, sy; // decalages de sous-echantillonnage de la chrominance
    if (ss == TJSAMP_420) { sx = 1; sy = 1; }
    else if (ss == TJSAMP_422) { sx = 1; sy = 0; }
    else if (ss == TJSAMP_444) { sx = 0; sy = 0; }
    else return -1;
    int cw = w >> sx;
    int strides[3] = { w, cw, cw };
    if (tjDecompressToYUVPlanes(d->tj, (unsigned char *)p->jpg, p->jpgLen, d->plane, w, strides, h,
                                TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE)) return -1;

    int sc = f->scale;
    int srcW = f->imgW / sc;
    int gridCols = (srcW + 15) / 16;
    int x0 = (SCREEN_W - f->imgW) / 2, y0 = (SCREEN_H - f->imgH) / 2;

    for (int b = 0; b < p->nblocks; b++) {
        int n = get16(p->idx + b * 2);
        int dx = x0 + (n % gridCols) * 16 * sc;
        int dy = y0 + (n / gridCols) * 16 * sc;
        int ax = (b % p->cols) * 16, ay = (b / p->cols) * 16;
        // decoupage au bord de l'image
        int maxX = x0 + f->imgW, maxY = y0 + f->imgH;
        int bw = (maxX - dx) / sc, bh = (maxY - dy) / sc;
        if (bw > 16) bw = 16;
        if (bh > 16) bh = 16;

        for (int y = 0; y < bh; y++) {
            const uint8_t *Y = d->plane[0] + (ay + y) * w + ax;
            const uint8_t *U = d->plane[1] + ((ay + y) >> sy) * cw;
            const uint8_t *V = d->plane[2] + ((ay + y) >> sy) * cw;
            uint16_t *out = fb + dx * SCREEN_H + (SCREEN_H - 1 - (dy + y * sc));
            for (int x = 0; x < bw; x++) {
                int u = U[(ax + x) >> sx], v = V[(ax + x) >> sx];
                uint16_t c = rgb565(Y[x], tabRV[v], tabGU[u] + tabGV[v], tabBU[u]);
                if (sc == 1) {
                    out[0] = c;
                    out += SCREEN_H;
                } else {
                    out[0] = c;
                    out[-1] = c;
                    out[SCREEN_H] = c;
                    out[SCREEN_H - 1] = c;
                    out += 2 * SCREEN_H;
                }
            }
        }
    }
    return 0;
}
