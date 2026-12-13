// Reassemblage des images et decodage vers le framebuffer.
// Aucun appel a la 3DS ici : le meme code est teste sur ordinateur (tests/).
#pragma once
#include <stddef.h>
#include <turbojpeg.h>
#include "protocol.h"

#define SCREEN_W 400
#define SCREEN_H 240
#define MAX_CHUNKS ((S3_MAX_FRAME + S3_CHUNK - 1) / S3_CHUNK)
#define MAX_BLOCKS 400

typedef struct {
    uint32_t id;
    uint16_t count, got;
    uint32_t len;
    uint8_t have[MAX_CHUNKS];
    uint8_t data[S3_MAX_FRAME];
} Reasm;

// Ajoute un datagramme MSG_FRAME. Retourne 1 quand l'image vient d'etre completee.
int reasm_add(Reasm *r, const uint8_t *pkt, int n);

typedef struct {
    const uint8_t *idx, *jpg;
    uint32_t jpgLen;
    int nblocks, cols;
} Part;

typedef struct {
    int imgW, imgH, scale, nparts;
    Part part[2];
} Frame;

int frame_parse(const uint8_t *data, uint32_t len, Frame *f);

typedef struct {
    tjhandle tj;
    uint8_t *plane[3];
} Decoder;

int decoder_init(Decoder *d);
void decoder_free(Decoder *d);
// fb : framebuffer RGB565 "3DS" (colonnes de bas en haut) : pixel(x,y) = fb[x*240 + 239-y]
int decode_part(Decoder *d, const Frame *f, const Part *p, uint16_t *fb);
void codec_init_tables(void);
